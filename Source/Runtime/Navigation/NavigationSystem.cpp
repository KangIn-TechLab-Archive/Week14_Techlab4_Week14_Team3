#include "EnginePCh.h"
#include "Navigation/NavigationSystem.h"
#include "Navigation/NavGeometry.h"
#include "Navigation/RecastNavMesh.h"

#include "Components/CapsuleComponent.h"
#include "Components/CharacterMovementComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "GameFramework/Actor/MyCharacter.h"
#include "GameFramework/Pawn.h"
#include "Math/EngineMath.h"
#include "Math/Box.h"
#include "Render/Mesh.h"
#include "Landscape/LandscapeDataAccess.h"
#include "Landscape/LandscapeHeightfieldCollisionComponent.h"

#include <DetourAlloc.h>
#include <DetourCommon.h>
#include <DetourNavMesh.h>
#include <DetourNavMeshBuilder.h>
#include <DetourNavMeshQuery.h>
#include <Recast.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <vector>
#include <utility>
#include <chrono>

namespace
{
	bool ReportNavBuildFailure(const char* Stage)
	{
		KRS_LOG(Warning, "Build Navigation failed at {}", Stage);
		return false;
	}

	bool IsAttachedToPawn(const USceneComponent& Component)
	{
		for (const USceneComponent* Node = &Component; Node; Node = Node->GetAttachParent())
		{
			if (const AActor* Owner = Node->GetOwner(); Owner && Owner->IsA<APawn>())
				return true;
		}

		return false;
	}

	struct FNavBuildSource
	{
		const FStaticMeshData* StaticLOD0 = nullptr;
		const ULandscapeHeightfieldCollisionComponent* Landscape = nullptr;
		FMatrix LocalToWorld = FMatrix::Identity;
		FMatrix WorldToLocal = FMatrix::Identity;
		FBox RecastBounds{};
		float SampleSpacing = 1.0f;
		bool bMirrored = false;
	};

	bool IsFiniteMatrix(const FMatrix& Matrix)
	{
		for (const auto& Row : Matrix.M)
		{
			for (float Value : Row)
			{
				if (!std::isfinite(Value))
					return false;
			}
		}
		return true;
	}

	bool IsValidBuildBounds(const FBox& Box)
	{
		const FVector& Min = Box.Min;
		const FVector& Max = Box.Max;
		return std::isfinite(Min.X) && std::isfinite(Min.Y) && std::isfinite(Min.Z) &&
			std::isfinite(Max.X) && std::isfinite(Max.Y) && std::isfinite(Max.Z) &&
			Min.X <= Max.X && Min.Y <= Max.Y && Min.Z <= Max.Z;
	}

	FBox ToRecastBounds(const FBox& WorldBounds)
	{
		return {
			FVector(WorldBounds.Min.X, WorldBounds.Min.Z, -WorldBounds.Max.Y),
			FVector(WorldBounds.Max.X, WorldBounds.Max.Z, -WorldBounds.Min.Y)
		};
	}

	FBox FromRecastBounds(const FBox& RecastBounds)
	{
		return {
			FVector(RecastBounds.Min.X, -RecastBounds.Max.Z, RecastBounds.Min.Y),
			FVector(RecastBounds.Max.X, -RecastBounds.Min.Z, RecastBounds.Max.Y)
		};
	}

	bool CollectComponents(
		const UWorld& World, const ULevel& Level,
		TArray<FNavBuildSource>& OutSources, FBox& OutBounds)
	{
		const auto AddSource = [&](FNavBuildSource Source, const FBox& LocalBounds)
			{
				if (!IsValidBuildBounds(LocalBounds))
					return;

				Source.RecastBounds =
					ToRecastBounds(LocalBounds.GetWorldAABB(Source.LocalToWorld));
				if (!IsValidBuildBounds(Source.RecastBounds))
					return;

				if (OutSources.IsEmpty())
					OutBounds = Source.RecastBounds;
				else
					OutBounds.Expand(Source.RecastBounds);

				OutSources.Add(std::move(Source));
			};

		constexpr int64 MaxArrayCount = (std::numeric_limits<int32>::max)();

		for (AActor* Actor : Level.GetActors())
		{
			if (!Actor || World.IsPendingDestroy(Actor))
				continue;

			for (UActorComponent* Component : Actor->GetComponents())
			{
				if (!Component || !Component->IsRegistered() ||
					Component->GetWorld() != &World)
				{
					continue;
				}

				if (const auto* Static = Cast<UStaticMeshComponent>(Component))
				{
					if (!Static->bCanEverAffectNavigation || Static->IsEditorIcon() ||
						Static->IsSimulatingPhysics() || IsAttachedToPawn(*Static))
					{
						continue;
					}

					const UStaticMesh* Mesh = Static->GetStaticMesh();
					if (!Mesh)
						continue;

					const FStaticMeshData& LOD0 = Mesh->GetLODMeshData(0);
					if (LOD0.Vertices.IsEmpty() || LOD0.Indices.Num() < 3)
						continue;

					FNavBuildSource Source;
					Source.StaticLOD0 = &LOD0;
					Source.LocalToWorld = Static->GetWorldMatrix();
					if (IsFiniteMatrix(Source.LocalToWorld))
						AddSource(std::move(Source), LOD0.AABB);
					continue;
				}

				const auto* Landscape = Cast<ULandscapeHeightfieldCollisionComponent>(Component);
				if (!Landscape || Landscape->CollisionHeightData.IsEmpty())
					continue;

				const int64 Quads = Landscape->CollisionSizeQuads;
				const int64 SamplesPerSide = Quads + 1;
				const int64 SampleCount = SamplesPerSide * SamplesPerSide;
				const float Spacing = Landscape->CollisionScale();

				if (Quads <= 0 ||
					SampleCount != Landscape->CollisionHeightData.Num() ||
					SampleCount > MaxArrayCount / 3 ||
					Quads * Quads > MaxArrayCount / 6 ||
					!std::isfinite(Spacing) || Spacing <= 0.0f)
				{
					KRS_LOG(Warning, "Navigation: invalid Ladscape samples on {}",
						Landscape->GetName());
					continue;
				}

				FNavBuildSource Source;
				Source.Landscape = Landscape;
				Source.SampleSpacing = Spacing;
				Source.LocalToWorld = Landscape->GetWorldMatrix();
				if (!IsFiniteMatrix(Source.LocalToWorld))
					continue;

				const float Determinant = Source.LocalToWorld.Determinant();
				if (!std::isfinite(Determinant) || Determinant == 0.0f)
					continue;

				Source.WorldToLocal = Source.LocalToWorld.Inverse();
				if (!IsFiniteMatrix(Source.WorldToLocal))
					continue;

				Source.bMirrored = Determinant < 0.0f;

				const auto [Lowest, Highest] = std::minmax_element(
					Landscape->CollisionHeightData.begin(),
					Landscape->CollisionHeightData.end());

				const float Width = static_cast<float>(Quads) * Spacing;
				const FBox LocalBounds{
					FVector(0.0f, 0.0f, LandscapeDataAccess::GetLocalHeight(*Lowest)),
					FVector(Width, Width, LandscapeDataAccess::GetLocalHeight(*Highest))
				};
				AddSource(std::move(Source), LocalBounds);
			}
		}

		return !OutSources.IsEmpty();
	}

	Navigation::FRecastGeometry ConvertLandscapeSlice(
		const FNavBuildSource& Source, const FBox& RasterBounds)
	{
		Navigation::FRecastGeometry Out;
		const auto& Landscape = *Source.Landscape;
		const int32 Quads = Landscape.CollisionSizeQuads;
		const int32 SampleStride = Quads + 1;
		const float Spacing = Source.SampleSpacing;
		const FBox LocalBounds =
			FromRecastBounds(RasterBounds).GetWorldAABB(Source.WorldToLocal);

		if (!IsValidBuildBounds(LocalBounds))
			return Out;

		const auto ClampCell = [Quads](double Cell)
			{
				return static_cast<int32>(
					std::clamp(Cell, 0.0, static_cast<double>(Quads)));
			};

		const int32 X0 = ClampCell(std::floor(double(LocalBounds.Min.X) / Spacing) - 1);
		const int32 Y0 = ClampCell(std::floor(double(LocalBounds.Min.Y) / Spacing) - 1);
		const int32 X1 = ClampCell(std::ceil(double(LocalBounds.Max.X) / Spacing) + 1);
		const int32 Y1 = ClampCell(std::ceil(double(LocalBounds.Max.Y) / Spacing) + 1);

		if (X0 >= X1 || Y0 >= Y1)
			return Out;

		const int32 SliceStride = X1 - X0 + 1;
		Out.Vertices.Reserve(3 * SliceStride * (Y1 - Y0 + 1));
		Out.Triangles.Reserve(6 * (X1 - X0) * (Y1 - Y0));

		for (int32 Y = Y0; Y <= Y1; ++Y)
		{
			for (int32 X = X0; X <= X1; ++X)
			{
				const uint16 Raw = Landscape.CollisionHeightData[Y * SampleStride + X];
				const FVector Local(
					X * Spacing, Y * Spacing, LandscapeDataAccess::GetLocalHeight(Raw));
				const FVector P =
					Navigation::ToRecast(Source.LocalToWorld.TransformPosition(Local));

				Out.Vertices.Add(P.X);
				Out.Vertices.Add(P.Y);
				Out.Vertices.Add(P.Z);
			}
		}

		const auto AddTriangle = [&](int32 A, int32 B, int32 C)
			{
				if (Source.bMirrored)
					std::swap(B, C);

				Out.Triangles.Add(A);
				Out.Triangles.Add(B);
				Out.Triangles.Add(C);
			};

		for (int32 Y = 0; Y < Y1 - Y0; ++Y)
		{
			for (int32 X = 0; X < X1 - X0; ++X)
			{
				const int32 I00 = Y * SliceStride + X;
				const int32 I10 = I00 + 1;
				const int32 I01 = I00 + SliceStride;
				const int32 I11 = I01 + 1;
				AddTriangle(I00, I10, I11);
				AddTriangle(I00, I11, I01);
			}
		}

		return Out;
	}

	FNavAgentProperties ReadBuildAgent(const ULevel& Level)
	{
		const ACharacter* Character = nullptr;
		const AMyCharacter* LegacyCharacter = nullptr;

		for (AActor* Actor : Level.GetActors())
		{
			const auto* Candidate = Cast<ACharacter>(Actor);
			if (!Candidate || !Candidate->GetCapsuleComponent() ||
				!Candidate->GetCharacterMovement())
			{
				continue;
			}

			if (Candidate->GetCharacterMovement()->bUsePhysXGroundMovement)
			{
				Character = Candidate;
				break;
			}

			if (!LegacyCharacter)
			{
				LegacyCharacter = Cast<AMyCharacter>(Candidate);
			}
		}

		if (!Character)
		{
			Character = LegacyCharacter;
		}

		if (!Character)
		{
			Character = AMyCharacter::StaticClass()->GetDefaultObject<AMyCharacter>();
			KRS_LOG(Info, "Build Navigation: using AMyCharacter agent");
		}

		const auto* Capsule = Character->GetCapsuleComponent();
		const auto* Movement = Character->GetCharacterMovement();

		FNavAgentProperties Agent;
		Agent.AgentRadius = Capsule->GetScaledCapsuleRadius();
		Agent.AgentHeight = 2.0f * Capsule->GetScaledCapsuleHalfHeight();
		Agent.MaxStepHeight = std::isfinite(Movement->MaxStepHeight)
			? std::max(0.0f, Movement->MaxStepHeight * CmToWorld)
			: 0.0f;
		Agent.WalkbleFloorAngle = Movement->GetWalkableFloorAngle();

		KRS_LOG(Info, "Build Navigation: radius={}, height={}, slope={}, step={}",
			Agent.AgentRadius, Agent.AgentHeight,
			Agent.WalkbleFloorAngle, Agent.MaxStepHeight);

		return Agent;
	}

	float ToVoxelUnits(float Distance, float CellSize)
	{
		const float Cells = Distance / CellSize;
		const float Nearest = std::round(Cells);

		// 0.45cm / 0.025m 처럼 정수 경계에 있는 설정값의 반올림 오차를 제거한다.
		return std::abs(Cells - Nearest) < 1e-5f ? Nearest : Cells;
	}

	static_assert(sizeof(dtPolyRef) == 8 && sizeof(dtTileRef) == 8);

	struct FNavTileGrid
	{
		FVector Origin = FVector::ZeroVector;
		float Side = 0.0f;
		int32 CountX = 0;
		int32 CountY = 0; // Recast Z 방향
	};

	bool MakeTileGrid(
		const FBox& Bounds, const FNavBuildSettings& Settings, FNavTileGrid& Out)
	{
		if (!IsValidBuildBounds(Bounds) ||
			Settings.TileSizeCells <= 0 || Settings.TileSizeCells > 2048 ||
			!std::isfinite(Settings.CellSize) || Settings.CellSize <= 0.0f ||
			!std::isfinite(Settings.CellHeight) || Settings.CellHeight <= 0.0f)
		{
			return false;
		}

		const float Side = Settings.TileSizeCells * Settings.CellSize;
		if (!std::isfinite(Side) || Side <= 0.0f)
			return false;

		const double CountX = std::max(
			1.0, std::ceil((double(Bounds.Max.X) - Bounds.Min.X) / Side));
		const double CountY = std::max(
			1.0, std::ceil((double(Bounds.Max.Z) - Bounds.Min.Z) / Side));
		constexpr int32 MaxTiles = 1 << DT_TILE_BITS;

		if (CountX > MaxTiles || CountY > MaxTiles || CountX * CountY > MaxTiles)
			return false;

		Out.Origin = Bounds.Min;
		Out.Side = Side;
		Out.CountX = static_cast<int32>(CountX);
		Out.CountY = static_cast<int32>(CountY);
		return true;
	}

	enum class ENavTileBuildResult
	{
		Empty,
		Failed,
		Built,
	};

	bool HasCoreRasterSpans(const rcHeightfield& Field, int BorderSize)
	{
		if (!Field.pools)
			return false;

		for (int Z = BorderSize; Z < Field.height - BorderSize; ++Z)
		{
			for (int X = BorderSize; X < Field.width - BorderSize; ++X)
			{
				if (Field.spans[X + Z * Field.width])
					return true;
			}
		}
		return false;
	}

	ENavTileBuildResult BuildTile(
		const TArray<FNavBuildSource>& Sources,
		const FNavTileGrid& Grid,
		int32 TileX, int32 TileY,
		const FNavAgentProperties& Agent,
		const FNavBuildSettings& Settings,
		TArray<uint8>& OutBytes,
		FNavMeshBuildDebugData* Debug,
		bool* OutHasCoreSpans)
	{
		if (OutHasCoreSpans)
			*OutHasCoreSpans = false;

		/* 1. 입력 데이터 처리 */
		// Recast 빌드 설정을 구성하고, 
		// 에이전트의 높이, 반지름, 단차를 복셀 단위로 바꾼다.
		const auto Fail = [TileX, TileY](const char* Stage)
			{
				KRS_LOG(Warning, "Build Navigation: tile ({}, {}) failed at {}",
					TileX, TileY, Stage);
				return ENavTileBuildResult::Failed;
			};

		rcContext Context(false);
		rcConfig Config{};
		Config.cs = Settings.CellSize;
		Config.ch = Settings.CellHeight;
		Config.walkableSlopeAngle = Agent.WalkbleFloorAngle;

		const float Height = std::ceil(ToVoxelUnits(Agent.AgentHeight, Config.ch));
		const float Radius = std::ceil(ToVoxelUnits(Agent.AgentRadius, Config.cs));
		const float Climb = std::floor(ToVoxelUnits(Agent.MaxStepHeight, Config.ch));
		if (!(Height >= 3 && Height <= 255 && Radius >= 0 && Radius <= 127 &&
			Climb >= 0 && Climb <= 255))
		{
			return Fail("agent voxel dimensions");
		}

		Config.walkableHeight = static_cast<int>(Height);
		Config.walkableRadius = static_cast<int>(Radius);
		Config.walkableClimb = static_cast<int>(Climb);
		Config.maxEdgeLen = static_cast<int>(12.0f / Config.cs);
		Config.maxSimplificationError = 1.4f;
		Config.minRegionArea = 8 * 8;
		Config.mergeRegionArea = 20 * 20;
		Config.maxVertsPerPoly = DT_VERTS_PER_POLYGON;
		Config.detailSampleDist = 6.0f * Config.cs;
		Config.detailSampleMaxError = Config.ch;

		Config.tileSize = Settings.TileSizeCells;
		Config.borderSize = Config.walkableRadius + 3;
		Config.width = Config.tileSize + 2 * Config.borderSize;
		Config.height = Config.width;

		const double Side = Grid.Side;
		const float Pad = Config.borderSize * Config.cs;
		const float MinX = static_cast<float>(Grid.Origin.X + TileX * Side);
		const float MaxX = static_cast<float>(Grid.Origin.X + (TileX + 1) * Side);
		const float MinZ = static_cast<float>(Grid.Origin.Z + TileY * Side);
		const float MaxZ = static_cast<float>(Grid.Origin.Z + (TileY + 1) * Side);

		Config.bmin[0] = MinX - Pad;
		Config.bmax[0] = MaxX + Pad;
		Config.bmin[2] = MinZ - Pad;
		Config.bmax[2] = MaxZ + Pad;

		if (!(Config.width <= 2048 && MinX < MaxX && MinZ < MaxZ &&
			std::isfinite(Config.bmin[0]) && std::isfinite(Config.bmax[0]) &&
			std::isfinite(Config.bmin[2]) && std::isfinite(Config.bmax[2])))
		{
			return Fail("tile bounds");
		}

		TArray<const FNavBuildSource*> TileSources;
		float InputMinY = std::numeric_limits<float>::infinity();
		float InputMaxY = -InputMinY;

		for (const FNavBuildSource& Source : Sources)
		{
			const FBox& Bounds = Source.RecastBounds;
			if (Bounds.Max.X < Config.bmin[0] || Bounds.Min.X > Config.bmax[0] ||
				Bounds.Max.Z < Config.bmin[2] || Bounds.Min.Z > Config.bmax[2])
			{
				continue;
			}

			TileSources.Add(&Source);
			InputMinY = std::min(InputMinY, Bounds.Min.Y);
			InputMaxY = std::max(InputMaxY, Bounds.Max.Y);
		}

		if (TileSources.IsEmpty())
			return ENavTileBuildResult::Empty;

		const double BottomCell = std::floor(double(InputMinY) / Config.ch) - 1;
		const double TopCell =
			std::ceil(double(InputMaxY) / Config.ch) + Config.walkableHeight + 2;
		Config.bmin[1] = static_cast<float>(BottomCell * Config.ch);
		Config.bmax[1] = static_cast<float>(TopCell * Config.ch);

		const float GridY = (Config.bmax[1] - Config.bmin[1]) / Config.ch;
		if (!(GridY > 0.0f && GridY < RC_SPAN_MAX_HEIGHT))
			return Fail("vertical voxel bounds");

		const FBox RasterBounds{
			FVector(Config.bmin[0], Config.bmin[1], Config.bmin[2]),
			FVector(Config.bmax[0], Config.bmax[1], Config.bmax[2])
		};

		/* 2. 지오메트리 복셀화 */
		// 경사 기준으로 보행 가능 면을 표시하고,
		// 장애물 면도 포함해 모든 삼각형을 복셀화한다.
		std::unique_ptr<rcHeightfield, decltype(&rcFreeHeightField)>
			Solid(rcAllocHeightfield(), &rcFreeHeightField);

		if (!Solid || !rcCreateHeightfield(
			&Context, *Solid, Config.width, Config.height,
			Config.bmin, Config.bmax, Config.cs, Config.ch))
		{
			return Fail("heightfield");
		}

		std::vector<unsigned char> Areas;
		for (const FNavBuildSource* Source : TileSources)
		{
			const auto Geometry = Source->Landscape
				? ConvertLandscapeSlice(*Source, RasterBounds)
				: Navigation::ConvertStaticMesh(*Source->StaticLOD0, Source->LocalToWorld);

			const int VertexCount = Geometry.Vertices.Num() / 3;
			const int TriangleCount = Geometry.Triangles.Num() / 3;
			if (TriangleCount == 0)
				continue;

			Areas.assign(TriangleCount, RC_NULL_AREA);
			rcMarkWalkableTriangles(&Context, Config.walkableSlopeAngle,
				Geometry.Vertices.GetData(), VertexCount,
				Geometry.Triangles.GetData(), TriangleCount, Areas.data());

			if (!rcRasterizeTriangles(&Context,
				Geometry.Vertices.GetData(), VertexCount,
				Geometry.Triangles.GetData(), Areas.data(), TriangleCount,
				*Solid, Config.walkableClimb))
			{
				return Fail("rasterization");
			}
		}

		if (OutHasCoreSpans)
		{
			*OutHasCoreSpans = HasCoreRasterSpans(*Solid, Config.borderSize);
			if (!*OutHasCoreSpans)
				Debug = nullptr;
		}

		if (Debug)
			Debug->CaptureBeforeFilter(*Solid, Config.borderSize);

		/* 3. 보행 불가능 영역 제거 */
		// 단차가 크거나 천장이 낮은 구간을 걸러낸다.
		// 압축 높이장에서는 에이전트 반지름만큼 통행 여유를 확보한다.
		rcFilterLedgeSpans(&Context,
			Config.walkableHeight, Config.walkableClimb, *Solid);
		rcFilterWalkableLowHeightSpans(&Context, Config.walkableHeight, *Solid);
		if (Debug) Debug->CaptureFiltered(*Solid);
		if (rcGetHeightFieldSpanCount(&Context, *Solid) == 0)
			return ENavTileBuildResult::Empty;

		/* 4. 보행 공간 및 연결 관계 생성 */
		std::unique_ptr<rcCompactHeightfield, decltype(&rcFreeCompactHeightfield)>
			Compact(rcAllocCompactHeightfield(), &rcFreeCompactHeightfield);

		if (!Compact || !rcBuildCompactHeightfield(&Context,
			Config.walkableHeight, Config.walkableClimb, *Solid, *Compact))
		{
			return Fail("compact heightfield");
		}
		Solid.reset();

		/* 5. 에이전트 반지름에 따른 보행 영역 침식 */
		if (!rcErodeWalkableArea(&Context, Config.walkableRadius, *Compact))
			return Fail("agent radius erosion");

		// 거리장을 계산해 남은 보행 영역을 여러 구역으로 나누고,
		// 작은 구역을 정리한다.
		if (!rcBuildDistanceField(&Context, *Compact) ||
			!rcBuildRegions(&Context, *Compact, Config.borderSize,
				Config.minRegionArea, Config.mergeRegionArea))
		{
			if (Debug) Debug->CaptureCompact(*Compact, false);
			return Fail("walkable regions");
		}
		if (Debug) Debug->CaptureCompact(*Compact, true);

		/* 6. Region 외곽선 추출 */
		std::unique_ptr<rcContourSet, decltype(&rcFreeContourSet)>
			Contours(rcAllocContourSet(), &rcFreeContourSet);
		if (!Contours || !rcBuildContours(&Context, *Compact,
			Config.maxSimplificationError, Config.maxEdgeLen, *Contours))
		{
			return Fail("contours");
		}
		if (Debug) Debug->CaptureContours(*Contours);
		if (Contours->nconts == 0)
			return ENavTileBuildResult::Empty;

		/* 7. Navigation Polygon 생성 */
		// Contour 내부를 삼각형으로 분할하고,
		// 인접한 삼각형들을 가능한 범위에서 병합해 볼록 다각형 생성
		std::unique_ptr<rcPolyMesh, decltype(&rcFreePolyMesh)>
			Polys(rcAllocPolyMesh(), &rcFreePolyMesh);
		if (!Polys || !rcBuildPolyMesh(&Context, *Contours, Config.maxVertsPerPoly, *Polys) ||
			Polys->npolys == 0 || Polys->nverts >= 0xffff)
		{
			return Fail("polygon mesh");
		}
		if (Debug) Debug->CapturePolygonMesh(*Polys);
		if (Polys->npolys == 0)
			return ENavTileBuildResult::Empty;
		if (Polys->nverts >= 0xffff || Polys->npolys > 0x7fff)
			return Fail("polygon mesh capacity");

		/* 8. 표면 높이 정밀화 */
		std::unique_ptr<rcPolyMeshDetail, decltype(&rcFreePolyMeshDetail)>
			Detail(rcAllocPolyMeshDetail(), &rcFreePolyMeshDetail);
		if (!Detail || !rcBuildPolyMeshDetail(&Context, *Polys, *Compact,
			Config.detailSampleDist, Config.detailSampleMaxError, *Detail))
		{
			return Fail("detail mesh");
		}

		// 단일 보행 영역. Detour 기본 필터가 통과할 수 있도록 플래그를 설정한다.
		// 모든 폴리곤에 보행 플래그를 부여하고, 메시를 Detour 타일 바이트로 변환해 OutBytes에 담는다.
		std::fill_n(Polys->areas, Polys->npolys, static_cast<unsigned char>(0));
		std::fill_n(Polys->flags, Polys->npolys, static_cast<unsigned short>(1));

		/* 9. Recast에서 Detour로 데이터 전달 */
		dtNavMeshCreateParams Params{};
		Params.verts = Polys->verts;
		Params.vertCount = Polys->nverts;
		Params.polys = Polys->polys;
		Params.polyAreas = Polys->areas;
		Params.polyFlags = Polys->flags;
		Params.polyCount = Polys->npolys;
		Params.nvp = Polys->nvp;
		Params.detailMeshes = Detail->meshes;
		Params.detailVerts = Detail->verts;
		Params.detailVertsCount = Detail->nverts;
		Params.detailTris = Detail->tris;
		Params.detailTriCount = Detail->ntris;
		Params.tileX = TileX;
		Params.tileY = TileY;
		Params.tileLayer = 0;
		Params.walkableHeight = Agent.AgentHeight;
		Params.walkableRadius = Agent.AgentRadius;
		Params.walkableClimb = Agent.MaxStepHeight;
		Params.cs = Config.cs;
		Params.ch = Config.ch;
		Params.buildBvTree = true;
		std::copy_n(Polys->bmin, 3, Params.bmin);
		std::copy_n(Polys->bmax, 3, Params.bmax);


		/* 10. 최종 바이너리 데이터 생성 */
		uint8* RawBytes = nullptr;
		int ByteCount = 0;
		const bool bCreated = dtCreateNavMeshData(&Params, &RawBytes, &ByteCount);
		std::unique_ptr<uint8, decltype(&dtFree)> Bytes(RawBytes, &dtFree);
		if (!bCreated || !Bytes || ByteCount <= 0)
			return Fail("Detour tile creation");

		OutBytes.SetNum(ByteCount);
		std::memcpy(OutBytes.GetData(), Bytes.get(), ByteCount);
		return ENavTileBuildResult::Built;
	}

	ARecastNavMesh* FindPersistentNavData(const UWorld& World)
	{
		const ULevel* Level = World.GetPersistentLevel();
		if (!Level || World.GetCurrentLevel() != Level)
		{
			return nullptr;
		}

		ARecastNavMesh* Result = nullptr;
		for (AActor* Actor : Level->GetActors())
		{
			auto* NavMesh = Cast<ARecastNavMesh>(Actor);
			if (!NavMesh || World.IsPendingDestroy(NavMesh))
				continue;

			if (Result)
			{
				KRS_LOG(Warning, "Navigation: multiplr RecastNavMesh actors; using {}",
					Result->GetName());
				break;
			}

			Result = NavMesh;
		}

		return Result;
	}

	struct FNavProjection
	{
		dtStatus Status = DT_FAILURE;
		dtPolyRef Ref = 0;
		float Point[3]{};
		std::optional<FVector> WorldPoint;
	};

	bool IsFiniteNavPoint(const FVector& Point)
	{
		return std::isfinite(Point.X) &&
			std::isfinite(Point.Y) &&
			std::isfinite(Point.Z);
	}

	bool HasDetourQueryError(dtStatus Status)
	{
		return !dtStatusSucceed(Status) ||
			dtStatusDetail(Status, DT_OUT_OF_NODES) ||
			dtStatusDetail(Status, DT_BUFFER_TOO_SMALL);
	}

	FNavProjection ProjectNavPoint(
		const dtNavMeshQuery& Query,
		const dtQueryFilter& Filter,
		const FVector& WorldPoint,
		float Horizontal,
		float Vertical)
	{
		FNavProjection Projection;

		const FVector RecastPoint = Navigation::ToRecast(WorldPoint);
		const float Center[] = { RecastPoint.X, RecastPoint.Y, RecastPoint.Z };
		const float Extents[] = { Horizontal, Vertical, Horizontal };

		Projection.Status = Query.findNearestPoly(
			Center, Extents, &Filter, &Projection.Ref, Projection.Point);

		if (HasDetourQueryError(Projection.Status) || Projection.Ref == 0)
		{
			return Projection;
		}

		const FVector Projected = Navigation::FromRecast(FVector(
			Projection.Point[0], Projection.Point[1], Projection.Point[2]));
		const FVector Delta = Projected - WorldPoint;

		if (std::hypot(Delta.X, Delta.Y) <= Horizontal &&
			std::abs(Delta.Z) <= Vertical)
		{
			Projection.WorldPoint = Projected;
		}

		return Projection;
	}
}


bool FNavigationSystem::BuildNavigation(UWorld& World, bool bCaptureBuildDebug)
{
	BuildDebugData.reset();

	const ULevel* Level = World.GetCurrentLevel();
	if (!Level || Level != World.GetPersistentLevel())
		return ReportNavBuildFailure("persistent level");

	const auto Start = std::chrono::steady_clock::now();
	ARecastNavMesh* ExistingNavMesh = FindPersistentNavData(World);

	const bool bCapture =
		bCaptureBuildDebug && World.GetWorldType() == EWorldType::Editor;
	TUniquePtr<FNavMeshBuildDebugCapture> Capture;
	if (bCapture)
		Capture = MakeUnique<FNavMeshBuildDebugCapture>();

	const auto FailBuild = [&]()
		{
			if (ExistingNavMesh)
				ExistingNavMesh->ClearNavMeshData();

			ResetNavigation();
			BuildDebugData = std::move(Capture);
			return false;
		};

	TArray<FNavBuildSource> Sources;
	FBox Bounds{};
	if (!CollectComponents(World, *Level, Sources, Bounds))
	{
		ReportNavBuildFailure("empty geometry");
		return FailBuild();
	}

	FNavMeshBake Bake;
	Bake.Agent = ReadBuildAgent(*Level);

	FNavTileGrid Grid;
	if (!MakeTileGrid(Bounds, Bake.Settings, Grid))
	{
		ReportNavBuildFailure("tile grid");
		return FailBuild();
	}
	Bake.Origin = Grid.Origin;

	for (int32 TileY = 0; TileY < Grid.CountY; ++TileY)
	{
		for (int32 TileX = 0; TileX < Grid.CountX; ++TileX)
		{
			TUniquePtr<FNavMeshBuildDebugData> TileCapture;
			if (Capture && Capture->CanCaptureTile())
				TileCapture = MakeUnique<FNavMeshBuildDebugData>();

			bool bHasCoreSpans = false;
			TArray<uint8> Bytes;
			const auto Result = BuildTile(
				Sources, Grid, TileX, TileY, Bake.Agent, Bake.Settings,
				Bytes, TileCapture.get(), Capture ? &bHasCoreSpans : nullptr);

			if (Capture && bHasCoreSpans)
				Capture->RecordTile(TileX, TileY, std::move(TileCapture));

			if (Result == ENavTileBuildResult::Failed)
				return FailBuild();

			if (Result == ENavTileBuildResult::Built)
				Bake.Tiles.Add(std::move(Bytes));
		}
	}

	if (Capture)
		Capture->FinishTileScan();

	if (Bake.Tiles.IsEmpty())
	{
		ReportNavBuildFailure("no walkable tiles");
		return FailBuild();
	}

	const int32 TileCount = Bake.Tiles.Num();
	ARecastNavMesh* Installed = ARecastNavMesh::InstallBakedNavMesh(
		World, ExistingNavMesh, std::move(Bake));
	if (!Installed)
	{
		ReportNavBuildFailure("Detour installation");
		return FailBuild();
	}

	MainNavData = Installed;
	++NavMeshVersion;
	BuildDebugData = std::move(Capture);

	const double Seconds = std::chrono::duration<double>(
		std::chrono::steady_clock::now() - Start).count();
	KRS_LOG(Info, "Build Navigation: {} tiles on {} x {} grid, {} seconds, version {}",
		TileCount, Grid.CountX, Grid.CountY, Seconds, NavMeshVersion);

	return true;
}

void FNavigationSystem::RestoreNavigation(const UWorld& World)
{
	ARecastNavMesh* NavMesh = FindPersistentNavData(World);
	if (!NavMesh || !NavMesh->InitializeFromStoredBake())
	{
		ResetNavigation();
		return;
	}

	if (MainNavData != NavMesh)
	{
		MainNavData = NavMesh;
		++NavMeshVersion;
		KRS_LOG(Info, "Navigation: restored baked tile on {}", NavMesh->GetName());
	}
}

void FNavigationSystem::CopyBuildDebugFrom(const FNavigationSystem& Source)
{
	BuildDebugData = MainNavData && Source.MainNavData && Source.BuildDebugData
		? Source.BuildDebugData->CloneForWorld()
		: nullptr;
}

void FNavigationSystem::UnregisterNavData(const AActor* Actor)
{
	if (Actor && MainNavData == Actor)
		ResetNavigation();
}

void FNavigationSystem::ResetNavigation()
{
	BuildDebugData.reset();

	if (MainNavData)
	{
		MainNavData = nullptr;
		++NavMeshVersion;
	}
}

const FNavMeshDebugGeometry* FNavigationSystem::GetDebugGeometry() const
{
	return MainNavData ? MainNavData->GetDebugGeometry() : nullptr;
}

FPathFindingResult FNavigationSystem::FindPath(
	const FPathFindingQuery& Request) const
{
	FPathFindingResult Result;
	Result.NavMeshVersion = GetNavMeshVersion();

	if (!IsFiniteNavPoint(Request.Start) || !IsFiniteNavPoint(Request.Goal))
	{
		return Result;
	}

	const dtNavMeshQuery* Query =
		MainNavData ? MainNavData->GetNavMeshQuery() : nullptr;

	if (!Query)
	{
		Result.Status = ENavPathStatus::NoNavMesh;
		return Result;
	}

	const FNavMeshBake* Bake = MainNavData->GetBake();
	if (!Bake)
		return Result;

	const float Horizontal =
		Bake->Agent.AgentRadius + 2.0f * Bake->Settings.CellSize;
	const float Vertical =
		Bake->Agent.MaxStepHeight + 2.0f * Bake->Settings.CellHeight;

	if (!std::isfinite(Horizontal) || !std::isfinite(Vertical))
		return Result;

	dtQueryFilter Filter;
	Filter.setIncludeFlags(1); /// 현재 베이크의 보행 플래그

	const FNavProjection Start = ProjectNavPoint(
		*Query, Filter, Request.Start, Horizontal, Vertical);
	const FNavProjection Goal = ProjectNavPoint(
		*Query, Filter, Request.Goal, Horizontal, Vertical);

	Result.ProjectedStart = Start.WorldPoint;
	Result.ProjectedGoal = Goal.WorldPoint;

	if (HasDetourQueryError(Start.Status) || HasDetourQueryError(Goal.Status))
	{
		return Result;
	}

	if (!Result.ProjectedStart)
	{
		Result.Status = ENavPathStatus::StartProjectionFailed;
		return Result;
	}

	if (!Result.ProjectedGoal)
	{
		Result.Status = ENavPathStatus::GoalProjectionFailed;
		return Result;
	}

	// 현재 Detour QUery는 노드 2048개로 초기화된다.
	constexpr int PathCapacity = 2048;
	constexpr int CornerCapacity = PathCapacity + 2;
	dtPolyRef Corridor[PathCapacity]; // 통과할 폴리곤 순서
	int CorridorCount = 0;

	// A* 알고리즘으로 경로를 찾는다.
	const dtStatus PathStatus = Query->findPath(
		Start.Ref, Goal.Ref, Start.Point, Goal.Point,
		&Filter, Corridor, &CorridorCount, PathCapacity);

	if (HasDetourQueryError(PathStatus) || CorridorCount == 0)
		return Result;

	if (dtStatusDetail(PathStatus, DT_PARTIAL_RESULT) ||
		Corridor[CorridorCount - 1] != Goal.Ref)
	{
		Result.Status = ENavPathStatus::PartialPath;
		return Result;
	}

	float StraightPoints[CornerCapacity * 3]; // 세 인덱스가 한 점을 표시
	uint8 StraightFlags[CornerCapacity];
	int CornerCount = 0;

	// Funneling 알고리즘으로 경로를 단순화해 코너를 찾는다.
	const dtStatus StraightStatus = Query->findStraightPath(
		Start.Point, Goal.Point, Corridor, CorridorCount,
		StraightPoints, StraightFlags, nullptr, &CornerCount, CornerCapacity);

	if (HasDetourQueryError(StraightStatus) || CornerCount == 0)
		return Result;

	if (dtStatusDetail(StraightStatus, DT_PARTIAL_RESULT))
	{
		Result.Status = ENavPathStatus::PartialPath;
		return Result;
	}

	if ((StraightFlags[CornerCount - 1] & DT_STRAIGHTPATH_END) == 0)
		return Result;

	Result.Corners.Reserve(CornerCount);
	for (int Index = 0; Index < CornerCount; ++Index)
	{
		const float* Point = &StraightPoints[Index * 3];
		Result.Corners.Add(Navigation::FromRecast(
			FVector(Point[0], Point[1], Point[2])));
	}

	Result.Status = ENavPathStatus::Success;
	return Result;
}

void FNavigationSystem::SetPathDebugData(FNavPathDebugData Data)
{
	LastPathDebug = std::move(Data);
}

const FNavPathDebugData* FNavigationSystem::GetPathDebugData() const
{
	if (!LastPathDebug || LastPathDebug->Result.NavMeshVersion != NavMeshVersion)
		return nullptr;

	return &*LastPathDebug;
}

void FNavigationSystem::MarkPathBlocked(
	uint32 FollowerId, uint64 MoveRequestId, const FVector& Position)
{
	if (!LastPathDebug || LastPathDebug->Result.NavMeshVersion != NavMeshVersion)
		return;

	auto& Debug = *LastPathDebug;
	if (Debug.FollowerId == FollowerId && Debug.MoveRequestId == MoveRequestId)
		Debug.BlockedPosition = Position;
}
