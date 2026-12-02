#include "EnginePCh.h"
#include "Navigation/NavAreaDefinition.h"
#include "Navigation/NavGeometry.h"
#include "Navigation/NavigationSystem.h"
#include "Navigation/RecastNavMesh.h"

#include "Components/CapsuleComponent.h"
#include "Components/CharacterMovementComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "GameFramework/Actor/MyCharacter.h"
#include "GameFramework/Pawn.h"
#include "Landscape/LandscapeComponent.h"
#include "Landscape/LandscapeDataAccess.h"
#include "Landscape/LandscapeHeightfieldCollisionComponent.h"
#include "Landscape/LandscapeLayerInfoObject.h"
#include "Math/Box.h"
#include "Math/EngineMath.h"
#include "Math/IntPoint.h"
#include "Render/Mesh.h"
#include "Serialization/StructuredArchiveSlots.h"
#include "Asset/AssetManager.h"

#include <DetourAlloc.h>
#include <DetourCommon.h>
#include <DetourNavMesh.h>
#include <DetourNavMeshBuilder.h>
#include <DetourNavMeshQuery.h>
#include <Recast.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <tuple>
#include <utility>
#include <vector>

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
		const ULandscapeComponent* LandscapeRender = nullptr;

		FMatrix LocalToWorld = FMatrix::Identity;
		FMatrix WorldToLocal = FMatrix::Identity;
		FMatrix WorldToLayerLocal = FMatrix::Identity;

		FBox RecastBounds{};
		float SampleSpacing = 1.0f;
		bool bMirrored = false;
		bool bHasPaintedCustomArea = false;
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

				if (const auto* Render = Landscape->GetRenderComponent())
				{
					const FMatrix LayerToWorld = Render->GetWorldMatrix();
					const float LayerDeterminant = LayerToWorld.Determinant();
					if (IsFiniteMatrix(LayerToWorld) &&
						std::isfinite(LayerDeterminant) && LayerDeterminant != 0.0f)
					{
						const FMatrix LayerInverse = LayerToWorld.Inverse();
						if (IsFiniteMatrix(LayerInverse))
						{
							Source.LandscapeRender = Render;
							Source.WorldToLayerLocal = LayerInverse;
						}
					}
				}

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

	struct FLandscapeSliceRange
	{
		int32 X0 = 0;
		int32 Y0 = 0;
		int32 X1 = 0;
		int32 Y1 = 0;
	};

	Navigation::FRecastGeometry ConvertLandscapeSlice(
		const FNavBuildSource& Source,
		const FBox& RasterBounds,
		FLandscapeSliceRange* OutRange = nullptr)
	{
		if (OutRange)
			*OutRange = {};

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

		if (OutRange)
			*OutRange = { X0, Y0, X1, Y1 };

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

	bool IsNavigationPaintLayer(const ULandscapeLayerInfoObject* Info)
	{
		return Info &&
			(!Info->bNoWeightBlend || Info->bUseNoWeightBlendForNavigation);
	}

	bool ValidateLandscapeAreaMappings(
		TArray<FNavBuildSource>& Sources,
		const Navigation::FNavAreaRegistry& Registry)
	{
		for (FNavBuildSource& Source : Sources)
		{
			const auto* Render = Source.LandscapeRender;
			if (!Render || Render->ComponentSizeQuads <= 0)
				continue;

			const int64 Size = static_cast<int64>(Render->ComponentSizeQuads) + 1;
			const int64 VertexCount = Size * Size;

			for (const auto& Layer : Render->LayerWeights)
			{
				const auto* Info = Layer.LayerInfo;
				if (!IsNavigationPaintLayer(Info) ||
					Info->NavigationAreaId == Navigation::DefaultAreaId ||
					!std::any_of(Layer.Weights.begin(), Layer.Weights.end(),
						[](uint8 Weight) { return Weight != 0; }))
				{
					continue;
				}

				if (Layer.Weights.Num() != VertexCount ||
					!Registry.Find(Info->NavigationAreaId))
				{
					KRS_LOG(Warning,
						"Navigation: invalid painted area mapping on layer '{}' (area {}) in {}",
						Info->GetAssetPath(), Info->NavigationAreaId, Render->GetName());
					return false;
				}

				Source.bHasPaintedCustomArea = true;
			}
		}

		return true;
	}

	struct FNavBakeInputHash
	{
		uint64 Value = 14695981039346656037ull;

		void AddByte(uint8 Byte)
		{
			Value = (Value ^ Byte) * 1099511628211ull;
		}

		void Add(uint64 Number)
		{
			for (int32 Byte = 0; Byte < 8; ++Byte)
				AddByte(static_cast<uint8>(Number >> (8 * Byte)));
		}

		void AddFloat(float Number)
		{
			Add(Number == 0.0f ? 0u : std::bit_cast<uint32>(Number));
		}

		void AddMatrix(const FMatrix& Matrix)
		{
			for (const auto& Row : Matrix.M)
				for (float Number : Row)
					AddFloat(Number);
		}
	};

	FString MakeAreaInputSignature(const TArray<FNavBuildSource>& Sources,
		const Navigation::FNavAreaRegistry& Areas)
	{
		std::vector<uint64> SourceHashes;
		SourceHashes.reserve(Sources.Num());
		for (const auto& Source : Sources)
		{
			FNavBakeInputHash Hash;
			Hash.AddMatrix(Source.LocalToWorld);
			Hash.Add(Source.Landscape != nullptr);
			if (const auto* Collision = Source.Landscape)
			{
				Hash.Add(Collision->SectionBaseX);
				Hash.Add(Collision->SectionBaseY);
				Hash.Add(Collision->CollisionSizeQuads);
				Hash.AddFloat(Source.SampleSpacing);
				Hash.Add(Collision->CollisionHeightData.Num());
				for (uint16 Height : Collision->CollisionHeightData)
					Hash.Add(Height);
				if (Source.bHasPaintedCustomArea)
				{
					const auto& Render = *Source.LandscapeRender;
					Hash.Add(Render.ComponentSizeQuads);
					Hash.AddMatrix(Source.WorldToLayerLocal);
					std::vector<uint64> LayerHashes;
					for (const auto& Layer : Render.LayerWeights)
					{
						const auto* Info = Layer.LayerInfo;
						if (!IsNavigationPaintLayer(Info) || Layer.Weights.Num() != Render.GetNumVerts() ||
							!std::any_of(Layer.Weights.begin(), Layer.Weights.end(), [](uint8 Weight) { return Weight != 0; }))
							continue;
						FNavBakeInputHash LayerHash;
						LayerHash.Add(Info->NavigationAreaId);
						const auto* Area = Areas.Find(Info->NavigationAreaId);
						LayerHash.Add(Area && Area->bBakeExcluded);
						for (uint8 Weight : Layer.Weights)
							LayerHash.AddByte(Weight);
						LayerHashes.push_back(LayerHash.Value);
					}
					std::sort(LayerHashes.begin(), LayerHashes.end());
					Hash.Add(LayerHashes.size());
					for (uint64 LayerHash : LayerHashes)
						Hash.Add(LayerHash);
				}
			}
			else if (const auto* Mesh = Source.StaticLOD0)
			{
				Hash.Add(Mesh->Vertices.Num());
				for (const auto& Vertex : Mesh->Vertices)
				{
					Hash.AddFloat(Vertex.Position.X);
					Hash.AddFloat(Vertex.Position.Y);
					Hash.AddFloat(Vertex.Position.Z);
				}
				Hash.Add(Mesh->Indices.Num());
				for (uint32 Index : Mesh->Indices)
					Hash.Add(Index);
			}
			SourceHashes.push_back(Hash.Value);
		}

		std::sort(SourceHashes.begin(), SourceHashes.end());
		FNavBakeInputHash Hash;
		Hash.Add(1); // Area sampling and bake input format.
		Hash.Add(SourceHashes.size());
		for (uint64 SourceHash : SourceHashes)
			Hash.Add(SourceHash);
		return std::format("{:016X}", Hash.Value);
	}

	struct FNavCurrentBakeInputs
	{
		FString Signature;
		bool bHasPaintedCustomArea = false;
	};

	FNavCurrentBakeInputs ReadCurrentBakeInputs(const UWorld& World)
	{
		FNavCurrentBakeInputs Result;
		const auto* Areas = UAssetManager::GetNavigationQueryCatalog().GetAreas();
		if (!Areas || !World.GetPersistentLevel())
			return Result;

		TArray<FNavBuildSource> Sources;
		FBox Bounds{};
		if (CollectComponents(World, *World.GetPersistentLevel(), Sources, Bounds) &&
			ValidateLandscapeAreaMappings(Sources, *Areas))
		{
			Result.Signature = MakeAreaInputSignature(Sources, *Areas);
			Result.bHasPaintedCustomArea = std::any_of(Sources.begin(), Sources.end(),
				[](const auto& Source) { return Source.bHasPaintedCustomArea; });
		}
		return Result;
	}

	uint8 SampleDominantLandscapeArea(
		const FNavBuildSource& Source,
		const FVector& SurfacePoint)
	{
		const auto* Render = Source.LandscapeRender;
		if (!Source.bHasPaintedCustomArea || !Render)
			return Navigation::DefaultAreaId;

		const FVector Local = Source.WorldToLayerLocal.TransformPosition(
			Navigation::FromRecast(SurfacePoint));

		if (!std::isfinite(Local.X) || !std::isfinite(Local.Y))
			return Navigation::DefaultAreaId;

		const int32 Quads = Render->ComponentSizeQuads;
		const int32 Size = Quads + 1;
		const int64 VertexCount = static_cast<int64>(Size) * Size;

		const double X = std::clamp(double(Local.X), 0.0, double(Quads));
		const double Y = std::clamp(double(Local.Y), 0.0, double(Quads));
		const int32 X0 = static_cast<int32>(std::floor(X));
		const int32 Y0 = static_cast<int32>(std::floor(Y));
		const int32 X1 = std::min(X0 + 1, Quads);
		const int32 Y1 = std::min(Y0 + 1, Quads);
		const double TX = X - X0;
		const double TY = Y - Y0;

		int32 BestWeight = 0;
		int32 BestArea = Navigation::DefaultAreaId;

		for (const auto& Layer : Render->LayerWeights)
		{
			const auto* Info = Layer.LayerInfo;
			if (!IsNavigationPaintLayer(Info) || Layer.Weights.Num() != VertexCount)
				continue;

			const auto Weight = [&](int32 Column, int32 Row)
				{
					return double(Layer.Weights[Row * Size + Column]);
				};

			// 각 레이어의 4개 샘플을 bi-linear 보간하여 weight를 구하고, 가장 큰 weight를 가진 레이어의 NavigationAreaId를 반환한다.
			const double A = std::lerp(Weight(X0, Y0), Weight(X1, Y0), TX);
			const double B = std::lerp(Weight(X0, Y1), Weight(X1, Y1), TX);
			const int32 Value = static_cast<int32>(
				std::lround(std::lerp(A, B, TY) * 256.0));

			if (Value > BestWeight ||
				(Value > 0 && Value == BestWeight && Info->NavigationAreaId < BestArea))
			{
				BestWeight = Value;
				BestArea = Info->NavigationAreaId;
			}
		}

		return static_cast<uint8>(BestArea);
	}

	using FNavScratchHeightfield =
		std::unique_ptr<rcHeightfield, decltype(&rcFreeHeightField)>;

	FNavScratchHeightfield CreateNavScratchHeightfield(
		rcContext& Context, const rcConfig& Config)
	{
		FNavScratchHeightfield Field(rcAllocHeightfield(), &rcFreeHeightField);
		if (Field && !rcCreateHeightfield(
			&Context, *Field, Config.width, Config.height,
			Config.bmin, Config.bmax, Config.cs, Config.ch))
		{
			Field.reset();
		}
		return Field;
	}

	bool RasterizeNavGeometry(
		rcContext& Context,
		const rcConfig& Config,
		const Navigation::FRecastGeometry& Geometry,
		rcHeightfield& Field,
		std::vector<uint8>& OutTriangleAreas)
	{
		const int TriangleCount = Geometry.Triangles.Num() / 3;
		OutTriangleAreas.assign(TriangleCount, RC_NULL_AREA);
		if (TriangleCount == 0)
			return true;

		const int VertexCount = Geometry.Vertices.Num() / 3;
		rcMarkWalkableTriangles(&Context, Config.walkableSlopeAngle,
			Geometry.Vertices.GetData(), VertexCount,
			Geometry.Triangles.GetData(), TriangleCount, OutTriangleAreas.data());

		return rcRasterizeTriangles(&Context,
			Geometry.Vertices.GetData(), VertexCount,
			Geometry.Triangles.GetData(), OutTriangleAreas.data(), TriangleCount,
			Field, Config.walkableClimb);
	}

	template<class FVisitor>
	void VisitMatchingNavSpanTops(
		const rcHeightfield& Raster, const rcCompactHeightfield& Compact,
		FVisitor&& Visit)
	{
		for (int Z = 0; Z < Compact.height; ++Z)
		{
			for (int32 X = 0; X < Compact.width; ++X)
			{
				const int32 Column = X + Z * Compact.width;
				const auto& Cell = Compact.cells[Column];
				const rcSpan* RasterSpan = Raster.spans[Column];
				const int32 End = static_cast<int32>(Cell.index + Cell.count);

				for (int32 Index = static_cast<int32>(Cell.index);
					Index < End && RasterSpan; ++Index)
				{
					const auto Floor = Compact.spans[Index].y;
					while (RasterSpan && RasterSpan->smax < Floor)
						RasterSpan = RasterSpan->next;

					if (RasterSpan && RasterSpan->smax == Floor)
						Visit(X, Z, Index, *RasterSpan);
				}
			}
		}
	}

	using FNavClippedPolygon = std::array<FVector, 12>;

	// Recast X 또는 Z 경계로 다각형을 잘라 지정한 쪽의 정점을 남긴다.
	// 변이 경계를 가로지르면 높이까지 보간한 교차점을 추가한다.
	// 결과를 Output에 기록하고 남은 정점 수를 반환한다.
	int32 ClipNavPolygon(
		const FNavClippedPolygon& Input, int32 Count, FNavClippedPolygon& Output,
		int32 Axis, float Boundary, bool bKeepGreater)
	{
		if (Count == 0)
			return 0;

		const auto Distance = [&](const FVector& Point)
			{
				const float Value = (Axis == 0 ? Point.X : Point.Z) - Boundary;
				return bKeepGreater ? Value : -Value;
			};

		int32 OutputCount = 0;
		FVector Previous = Input[Count - 1];
		float PreviousDistance = Distance(Previous);
		for (int32 Index = 0; Index < Count; ++Index)
		{
			const FVector& Current = Input[Index];
			const float CurrentDistance = Distance(Current);
			const bool bPreviousInside = PreviousDistance >= 0.0f;
			const bool bCurrentInside = CurrentDistance >= 0.0f;

			if (bPreviousInside != bCurrentInside &&
				PreviousDistance != 0.0f && CurrentDistance != 0.0f)
			{
				const float T = PreviousDistance / (PreviousDistance - CurrentDistance);
				FVector Intersection = Previous + (Current - Previous) * T;
				(Axis == 0 ? Intersection.X : Intersection.Z) = Boundary;
				Output[OutputCount++] = Intersection;
			}
			if (bCurrentInside)
				Output[OutputCount++] = Current;

			Previous = Current;
			PreviousDistance = CurrentDistance;
		}

		return OutputCount;
	}

	double CrossNavXZ(const FVector& A, const FVector& B)
	{
		return double(A.X) * B.Z - double(A.Z) * B.X;
	}

	struct FNavTerrainSample
	{
		FVector Point = FVector::ZeroVector;
		float TopY = 0.0f;
		bool bContainsCellCenter = false;
	};

	bool TrySampleNavTriangleInCell(
		const std::array<FVector, 3>& Triangle, const rcConfig& Config,
		float MinX, float MinZ, int Floor, FNavTerrainSample& Out)
	{
		const float MaxX = MinX + Config.cs;
		const float MaxZ = MinZ + Config.cs;
		FNavClippedPolygon A;
		FNavClippedPolygon B;

		std::copy(Triangle.begin(), Triangle.end(), A.begin());

		// 셀의 XZ 경계 네 개로 지형 삼각형을 잘라 셀 내부에 놓인 표면을 구한다.
		// 셀 중심을 덮지 않는 삼각형도 겹친 표면 안에서 샘플을 고를 수 있다.
		int32 Count = ClipNavPolygon(A, 3, B, 0, MinX, true);
		Count = ClipNavPolygon(B, Count, A, 0, MaxX, false);
		Count = ClipNavPolygon(A, Count, B, 2, MinZ, true);
		Count = ClipNavPolygon(B, Count, A, 2, MaxZ, false);
		if (Count < 3)
			return false;

		double Area2 = 0.0;
		for (int32 Index = 1; Index + 1 < Count; ++Index)
			Area2 += CrossNavXZ(A[Index] - A[0], A[Index + 1] - A[0]);

		if (Area2 == 0.0)
			return false;

		float LowY = A[0].Y;
		float HighY = A[0].Y;
		FVector Center = FVector::ZeroVector;
		for (int32 Index = 0; Index < Count; ++Index)
		{
			LowY = std::min(LowY, A[Index].Y);
			HighY = std::max(HighY, A[Index].Y);
			Center += A[Index];
		}

		const float RelativeLow = std::max(0.0f, LowY - Config.bmin[1]);
		const float RelativeHigh = std::min(
			Config.bmax[1] - Config.bmin[1], HighY - Config.bmin[1]);

		if (RelativeHigh < RelativeLow)
			return false;

		const float InverseHeight = 1.0f / Config.ch;
		const int32 MinVoxel = std::clamp(
			static_cast<int32>(std::floor(RelativeLow * InverseHeight)),
			0, RC_SPAN_MAX_HEIGHT);
		if (MinVoxel >= RC_SPAN_MAX_HEIGHT)
			return false;

		const int32 MaxVoxel = std::clamp(
			static_cast<int32>(std::ceil(RelativeHigh * InverseHeight)),
			MinVoxel + 1, RC_SPAN_MAX_HEIGHT);
		if (MaxVoxel != Floor)
			return false;

		Out.Point = Center / static_cast<float>(Count);
		Out.TopY = HighY;
		Out.bContainsCellCenter = false;

		const FVector EdgeAB = Triangle[1] - Triangle[0];
		const FVector EdgeAC = Triangle[2] - Triangle[0];
		const FVector CellCenter(
			MinX + Config.cs * 0.5f, 0.0f, MinZ + Config.cs * 0.5f);
		const FVector Offset = CellCenter - Triangle[0];
		const double Denominator = CrossNavXZ(EdgeAB, EdgeAC);
		if (Denominator != 0.0)
		{
			const double U = CrossNavXZ(Offset, EdgeAC) / Denominator;
			const double V = CrossNavXZ(EdgeAB, Offset) / Denominator;
			if (U >= 0.0 && V >= 0.0 && U + V <= 1.0)
			{
				Out.Point = Triangle[0] + EdgeAB * static_cast<float>(U) +
					EdgeAC * static_cast<float>(V);
				Out.bContainsCellCenter = true;
			}
		}

		return true;
	}

	bool FindNavTerrainSample(
		const FNavBuildSource& Source, const FLandscapeSliceRange& Slice,
		const Navigation::FRecastGeometry& Geometry,
		const std::vector<unsigned char>& TriangleAreas,
		const rcConfig& Config, int32 X, int32 Z, int32 Floor,
		FNavTerrainSample& Out)
	{
		const float MinX = Config.bmin[0] + static_cast<float>(X) * Config.cs;
		const float MinZ = Config.bmin[2] + static_cast<float>(Z) * Config.cs;
		const float Y = Config.bmin[1] + static_cast<float>(Floor) * Config.ch;

		// Include the voxel containing the top and one voxel of rounding margin.
		const FBox Probe{
			FVector(MinX, Y - 2.0f * Config.ch, MinZ),
			FVector(MinX + Config.cs, Y + Config.ch, MinZ + Config.cs)
		};
		const FBox Local = FromRecastBounds(Probe).GetWorldAABB(Source.WorldToLocal);
		if (!IsValidBuildBounds(Local) || Slice.X0 >= Slice.X1 || Slice.Y0 >= Slice.Y1)
			return false;

		const double Spacing = Source.SampleSpacing;
		const auto ClampQuad = [](double Quad, int32 Min, int32 MaxExclusive)
			{
				return static_cast<int32>(
					std::clamp(Quad, double(Min), double(MaxExclusive - 1)));
			};
		const int32 X0 = ClampQuad(std::floor(Local.Min.X / Spacing) - 1,
			Slice.X0, Slice.X1);
		const int32 Y0 = ClampQuad(std::floor(Local.Min.Y / Spacing) - 1,
			Slice.Y0, Slice.Y1);
		const int32 X1 = ClampQuad(std::ceil(Local.Max.X / Spacing) + 1,
			Slice.X0, Slice.X1);
		const int32 Y1 = ClampQuad(std::ceil(Local.Max.Y / Spacing) + 1,
			Slice.Y0, Slice.Y1);

		const int32 SliceWidth = Slice.X1 - Slice.X0;
		bool bFound = false;
		for (int32 QuadY = Y0; QuadY <= Y1; ++QuadY)
		{
			for (int32 QuadX = X0; QuadX <= X1; ++QuadX)
			{
				const int32 FirstTriangle =
					2 * ((QuadY - Slice.Y0) * SliceWidth + QuadX - Slice.X0);
				for (int32 TriangleIndex = FirstTriangle;
					TriangleIndex < FirstTriangle + 2; ++TriangleIndex)
				{
					if (TriangleAreas[TriangleIndex] == RC_NULL_AREA)
						continue;

					std::array<FVector, 3> Triangle;
					for (int32 Corner = 0; Corner < 3; ++Corner)
					{
						const int32 Vertex =
							3 * Geometry.Triangles[3 * TriangleIndex + Corner];
						Triangle[Corner] = FVector(
							Geometry.Vertices[Vertex],
							Geometry.Vertices[Vertex + 1],
							Geometry.Vertices[Vertex + 2]);
					}

					FNavTerrainSample Candidate;
					if (!TrySampleNavTriangleInCell(
						Triangle, Config, MinX, MinZ, Floor, Candidate))
					{
						continue;
					}

					if (!bFound || Candidate.TopY > Out.TopY ||
						(Candidate.TopY == Out.TopY &&
							Candidate.bContainsCellCenter && !Out.bContainsCellCenter))
					{
						Out = Candidate;
						bFound = true;
					}
				}
			}
		}

		return bFound;
	}

	struct FNavSpanAreaCandidate
	{
		const AActor* Owner = nullptr;
		FIntPoint Section;
		int64 HeightRank = 0;
		uint8 AreaId = Navigation::DefaultAreaId;
		bool bHasTerrain = false;
		bool bHasStaticTop = false;
		bool bAmbiguous = false;
	};

	bool ClassifyNavLandscapeSpans(
		rcContext& Context, const rcConfig& Config, const FBox& RasterBounds,
		const TArray<const FNavBuildSource*>& Sources,
		const rcCompactHeightfield& Compact, std::vector<uint8>& OutAreas)
	{
		OutAreas.clear();
		if (!std::any_of(Sources.begin(), Sources.end(),
			[](const auto* Source) { return Source->bHasPaintedCustomArea; }))
		{
			return true;
		}

		std::vector<FNavSpanAreaCandidate> Candidates(Compact.spanCount);
		std::vector<unsigned char> TriangleAreas;

		// All static meshes share one scratch raster. Any coincident static top
		// owns the compact span conservatively, including a non-walkable top.
		{
			FNavScratchHeightfield StaticRaster(nullptr, &rcFreeHeightField);
			for (const auto* Source : Sources)
			{
				if (!Source->StaticLOD0)
					continue;

				if (!StaticRaster)
					StaticRaster = CreateNavScratchHeightfield(Context, Config);
				if (!StaticRaster)
					return false;

				const auto Geometry = Navigation::ConvertStaticMesh(
					*Source->StaticLOD0, Source->LocalToWorld);
				if (!RasterizeNavGeometry(
					Context, Config, Geometry, *StaticRaster, TriangleAreas))
				{
					return false;
				}
			}

			if (StaticRaster)
			{
				VisitMatchingNavSpanTops(*StaticRaster, Compact,
					[&](int32, int32, int32 Index, const rcSpan&)
					{
						Candidates[Index].bHasStaticTop = true;
					});
			}
		}

		// Use one scratch raster at a time. Unmapped landscapes still take
		// part in ownership selection and contribute the default Area.
		for (const auto* Source : Sources)
		{
			const auto* Landscape = Source->Landscape;
			if (!Landscape)
				continue;

			FLandscapeSliceRange Range;
			const auto Geometry = ConvertLandscapeSlice(*Source, RasterBounds, &Range);
			if (Geometry.Triangles.IsEmpty())
				continue;

			auto TerrainRaster = CreateNavScratchHeightfield(Context, Config);
			if (!TerrainRaster || !RasterizeNavGeometry(
				Context, Config, Geometry, *TerrainRaster, TriangleAreas))
			{
				return false;
			}

			const AActor* Owner = Landscape->GetOwner();
			const FIntPoint Section{ Landscape->SectionBaseX, Landscape->SectionBaseY };

			VisitMatchingNavSpanTops(*TerrainRaster, Compact,
				[&](int32 X, int32 Z, int32 Index, const rcSpan& RasterSpan)
				{
					auto& Current = Candidates[Index];
					if (Current.bHasStaticTop || RasterSpan.area == RC_NULL_AREA)
						return;

					FNavTerrainSample Sample;
					if (!FindNavTerrainSample(
						*Source, Range, Geometry, TriangleAreas, Config,
						X, Z, Compact.spans[Index].y, Sample))
					{
						return;
					}

					const int64 HeightRank = static_cast<int64>(std::llround(
						(double(Sample.TopY) - Config.bmin[1]) /
						Config.ch * 65536.0));

					if (Current.bHasTerrain && HeightRank < Current.HeightRank)
						return;

					if (Current.bHasTerrain && HeightRank == Current.HeightRank)
					{
						if (Owner != Current.Owner)
						{
							Current.bAmbiguous = true;
							return;
						}

						if (!(Section < Current.Section))
							return;
					}
					else
					{
						Current.bAmbiguous = false;
					}

					Current.Owner = Owner;
					Current.Section = Section;
					Current.HeightRank = HeightRank;
					Current.AreaId = SampleDominantLandscapeArea(*Source, Sample.Point);
					Current.bHasTerrain = true;
				});
		}

		OutAreas.assign(Compact.spanCount, Navigation::DefaultAreaId);
		for (int32 Index = 0; Index < Compact.spanCount; ++Index)
		{
			const auto& Candidate = Candidates[Index];
			if (Candidate.bHasTerrain && !Candidate.bHasStaticTop && !Candidate.bAmbiguous)
				OutAreas[Index] = Candidate.AreaId;
		}

		return true;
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
		if (const auto Agent = Movement->GetNavigationAgentProperties())
			return *Agent;

		FNavAgentProperties Agent;
		Agent.AgentRadius = Capsule->GetScaledCapsuleRadius();
		Agent.AgentHeight = 2.0f * Capsule->GetScaledCapsuleHalfHeight();
		Agent.MaxStepHeight = 0.0f;
		Agent.WalkbleFloorAngle = std::isfinite(Movement->WalkableFloorZ)
			? (std::min)(89.0f, std::acos(std::clamp(Movement->WalkableFloorZ, 0.0f, 1.0f)) * (180.0f / PI))
			: 0.0f;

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
		const Navigation::FNavAreaRegistry& AreaRegistry,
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

		std::vector<uint8> TriangleAreas;
		for (const FNavBuildSource* Source : TileSources)
		{
			const auto Geometry = Source->Landscape
				? ConvertLandscapeSlice(*Source, RasterBounds)
				: Navigation::ConvertStaticMesh(*Source->StaticLOD0, Source->LocalToWorld);

			if (!RasterizeNavGeometry(Context, Config, Geometry, *Solid, TriangleAreas))
				return Fail("rasterization");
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
		{
			return Fail("agent radius erosion");
		}

		std::vector<uint8> SpanAreaIds;
		if (!ClassifyNavLandscapeSpans(
			Context, Config, RasterBounds, TileSources, *Compact, SpanAreaIds))
		{
			return Fail("landscape area classification");
		}

		// Apply cost-area boundaries to the surviving walkable spans.
		for (int32 Index = 0; Index < static_cast<int32>(SpanAreaIds.size()); ++Index)
		{
			if (Compact->areas[Index] != RC_NULL_AREA &&
				SpanAreaIds[Index] != Navigation::DefaultAreaId)
			{
				Compact->areas[Index] = SpanAreaIds[Index];
			}
		}

		if (std::none_of(Compact->areas, Compact->areas + Compact->spanCount,
			[](uint8 Area) { return Area != RC_NULL_AREA; }))
		{
			if (Debug)
				Debug->CaptureCompact(*Compact, false);
			return ENavTileBuildResult::Empty;
		}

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

		if (!Polys ||
			!rcBuildPolyMesh(&Context, *Contours, Config.maxVertsPerPoly, *Polys))
		{
			return Fail("polygon mesh");
		}

		if (Polys->npolys == 0)
			return ENavTileBuildResult::Empty;

		if (Polys->nverts >= 0xffff || Polys->npolys > 0x7fff)
			return Fail("polygon mesh capacity");

		if (Debug) Debug->CapturePolygonMesh(*Polys);

		/* 8. 표면 높이 정밀화 */
		std::unique_ptr<rcPolyMeshDetail, decltype(&rcFreePolyMeshDetail)>
			Detail(rcAllocPolyMeshDetail(), &rcFreePolyMeshDetail);
		if (!Detail || !rcBuildPolyMeshDetail(&Context, *Polys, *Compact,
			Config.detailSampleDist, Config.detailSampleMaxError, *Detail))
		{
			return Fail("detail mesh");
		}

		static_assert(Navigation::DefaultAreaId == 0);
		static_assert(Navigation::MaxCustomAreaId < RC_WALKABLE_AREA);
		static_assert(Navigation::MaxCustomAreaId < DT_MAX_AREAS);

		constexpr uint16 WalkableFlag = 0x0001;
		for (int32 Index = 0; Index < Polys->npolys; ++Index)
		{
			const uint8 RecastArea = Polys->areas[Index];
			if (RecastArea == RC_WALKABLE_AREA)
			{
				Polys->areas[Index] =
					static_cast<uint8>(Navigation::DefaultAreaId);
			}
			else
			{
				const auto* Area = AreaRegistry.Find(RecastArea);
				if (RecastArea == RC_NULL_AREA || !Area || Area->bBakeExcluded)
					return Fail("invalid polygon area");
			}

			Polys->flags[Index] = WalkableFlag;
		}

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

	constexpr unsigned short NavWalkableFlag = 0x0001;

	class FKurisuNavQueryFilter final : public dtQueryFilter
	{
	public:
		explicit FKurisuNavQueryFilter(const FNavResolvedQueryFilter& Policy)
			: ExcludedAreaMask(Policy.ExcludedAreaMask)
		{
			static_assert(DT_MAX_AREAS == 64);
			setIncludeFlags(NavWalkableFlag);
			for (int32 Id = 0; Id < DT_MAX_AREAS; ++Id)
				setAreaCost(Id, Policy.AreaCosts[Id]);
		}

		bool passFilter(
			dtPolyRef Ref, const dtMeshTile* Tile, const dtPoly* Poly) const override
		{
			return dtQueryFilter::passFilter(Ref, Tile, Poly) &&
				(ExcludedAreaMask & (uint64{ 1 } << Poly->getArea())) == 0;
		}

	private:
		uint64 ExcludedAreaMask;
	};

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

	constexpr float FloorEdgeTolerance = 0.02f;

	struct FFloorCandidate
	{
		dtPolyRef Ref = 0;
		const dtMeshTile* Tile = nullptr;
		const dtPoly* Poly = nullptr;
		std::array<float, 3> Point{};
		float HeightError = 0.0f;
		float HorizontalErrorSquared = 0.0f;
		bool bOverPolygon = false;

		bool IsConnectedSurface(const FFloorCandidate& Other, float HeightTolerance) const
		{
			if (std::abs(Point[1] - Other.Point[1]) > HeightTolerance)
				return false;

			for (auto Index = Poly->firstLink; Index != DT_NULL_LINK; Index = Tile->links[Index].next)
			{
				if (Tile->links[Index].ref == Other.Ref)
					return true;
			}
			return false;
		}
	};

	bool SampleFloorCandidate(
		const dtNavMeshQuery& Query, const float* Feet, float HorizontalTolerance,
		float VerticalTolerance, FFloorCandidate& Candidate)
	{
		if (Candidate.Poly->getType() != DT_POLYTYPE_GROUND)
			return false;

		if (dtStatusFailed(Query.closestPointOnPoly(
			Candidate.Ref, Feet, Candidate.Point.data(), &Candidate.bOverPolygon)))
		{
			return false;
		}

		Candidate.HeightError = std::abs(Candidate.Point[1] - Feet[1]);
		const float X = Candidate.Point[0] - Feet[0];
		const float Z = Candidate.Point[2] - Feet[2];
		Candidate.HorizontalErrorSquared = X * X + Z * Z;
		return Candidate.HeightError <= VerticalTolerance &&
			Candidate.HorizontalErrorSquared <= HorizontalTolerance * HorizontalTolerance;
	}

	class FNavSurfaceQuery final : public dtPolyQuery
	{
	public:
		FNavSurfaceQuery(const dtNavMeshQuery& InQuery, const float* InPoint,
			float InHorizontalTolerance, float InVerticalTolerance)
			: Query(InQuery), Point(InPoint), HorizontalTolerance(InHorizontalTolerance),
			  VerticalTolerance(InVerticalTolerance)
		{
		}

		void process(const dtMeshTile* Tile, dtPoly** Polys, dtPolyRef* Refs, int Count) override
		{
			for (int Index = 0; Index < Count; ++Index)
			{
				FFloorCandidate Candidate{Refs[Index], Tile, Polys[Index]};
				if (SampleFloorCandidate(Query, Point, HorizontalTolerance, VerticalTolerance, Candidate))
					Candidates.Add(Candidate);
			}
		}

		TArray<FFloorCandidate> Candidates;

	private:
		const dtNavMeshQuery& Query;
		const float* Point;
		float HorizontalTolerance;
		float VerticalTolerance;
	};

	FNavProjection ProjectNavPoint(
		const dtNavMeshQuery& Query, const dtQueryFilter& Filter,
		const FVector& WorldPoint, float Horizontal, float Vertical)
	{
		const FVector RecastPoint = Navigation::ToRecast(WorldPoint);
		const float Center[] = {RecastPoint.X, RecastPoint.Y, RecastPoint.Z};
		const float Extents[] = {Horizontal, Vertical, Horizontal};
		FNavSurfaceQuery Surfaces(Query, Center, Horizontal, Vertical);
		FNavProjection Projection;
		Projection.Status = Query.queryPolygons(Center, Extents, &Filter, &Surfaces);
		if (HasDetourQueryError(Projection.Status) || Surfaces.Candidates.IsEmpty())
			return Projection;

		// Keep Detour's climb preference, but resolve ties by the actual height
		// error so overlapping floors do not depend on tile iteration order.
		const auto Score = [](const FFloorCandidate& Candidate)
		{
			const float Height = Candidate.bOverPolygon
				? std::max(0.0f, Candidate.HeightError - Candidate.Tile->header->walkableClimb)
				: Candidate.HeightError;
			return std::tuple{
				Candidate.HorizontalErrorSquared + Height * Height, Candidate.HeightError};
		};
		const auto Best = std::min_element(
			Surfaces.Candidates.begin(), Surfaces.Candidates.end(),
			[&](const FFloorCandidate& A, const FFloorCandidate& B)
			{
				return Score(A) < Score(B);
			});

		Projection.Ref = Best->Ref;
		std::copy(Best->Point.begin(), Best->Point.end(), Projection.Point);
		Projection.WorldPoint = Navigation::FromRecast(FVector(
			Projection.Point[0], Projection.Point[1], Projection.Point[2]));
		return Projection;
	}
}


namespace
{
	constexpr FGuid DefaultPresetId{ 0x6A9B7110, 0xD7DB4A7C, 0x8B15936B, 0x36837E45 };

	auto GuidOrder(const FGuid& Id)
	{
		return std::tuple(Id.A, Id.B, Id.C, Id.D);
	}

	bool FitsAgent(const FNavAgentProperties& Preset, const FNavAgentProperties& Agent)
	{
		return Preset.AgentRadius >= Agent.AgentRadius && Preset.AgentHeight >= Agent.AgentHeight &&
			Preset.MaxStepHeight <= Agent.MaxStepHeight && Preset.WalkbleFloorAngle <= Agent.WalkbleFloorAngle;
	}

	auto MatchScore(const FNavAgentPreset& Preset, const FNavAgentProperties& Agent)
	{
		const auto& P = Preset.Agent;
		const double Radius = (double(P.AgentRadius) - Agent.AgentRadius) / (std::max)(double(Agent.AgentRadius), 1e-6);
		const double Height = (double(P.AgentHeight) - Agent.AgentHeight) / Agent.AgentHeight;
		return std::tuple(P != Agent, (std::max)(Radius, Height), Radius + Height,
			-P.MaxStepHeight, -P.WalkbleFloorAngle, GuidOrder(Preset.Id));
	}

	bool IsValidAgent(const FNavAgentProperties& Agent)
	{
		return std::isfinite(Agent.AgentRadius) && Agent.AgentRadius >= 0.0f &&
			std::isfinite(Agent.AgentHeight) && Agent.AgentHeight > 0.0f &&
			std::isfinite(Agent.MaxStepHeight) && Agent.MaxStepHeight >= 0.0f &&
			std::isfinite(Agent.WalkbleFloorAngle) &&
			Agent.WalkbleFloorAngle >= 0.0f && Agent.WalkbleFloorAngle <= 90.0f;
	}

	bool IsValidBuildInput(const FNavAgentPreset& Preset)
	{
		const auto& Agent = Preset.Agent;
		const auto& Settings = Preset.Settings;
		if (!IsValidAgent(Agent) || Agent.WalkbleFloorAngle >= 90.0f ||
			!std::isfinite(Settings.CellSize) || Settings.CellSize <= 0.0f ||
			!std::isfinite(Settings.CellHeight) || Settings.CellHeight <= 0.0f ||
			Settings.TileSizeCells < 1 || Settings.TileSizeCells > 2048 ||
			12.0f / Settings.CellSize >= static_cast<float>((std::numeric_limits<int32>::max)()))
			return false;

		const float Height = std::ceil(ToVoxelUnits(Agent.AgentHeight, Settings.CellHeight));
		const float Radius = std::ceil(ToVoxelUnits(Agent.AgentRadius, Settings.CellSize));
		const float Climb = std::floor(ToVoxelUnits(Agent.MaxStepHeight, Settings.CellHeight));
		return Height >= 3 && Height <= 255 && Radius >= 0 && Radius <= 127 && Climb >= 0 && Climb <= 255;
	}

	FString NormalizePresetName(FString Name)
	{
		const auto Begin = Name.find_first_not_of(" \t\r\n");
		if (Begin == FString::npos)
			return {};
		return Name.substr(Begin, Name.find_last_not_of(" \t\r\n") - Begin + 1);
	}

	bool SamePresetName(const FString& Left, const FString& Right)
	{
		return std::equal(Left.begin(), Left.end(), Right.begin(), Right.end(),
			[](unsigned char A, unsigned char B) { return std::tolower(A) == std::tolower(B); });
	}

	TArray<ARecastNavMesh*> PersistentNavActors(const UWorld& World)
	{
		TArray<ARecastNavMesh*> Actors;
		if (const ULevel* Level = World.GetPersistentLevel())
		{
			for (AActor* Actor : Level->GetActors())
			{
				if (auto* Mesh = Cast<ARecastNavMesh>(Actor); Mesh && !World.IsPendingDestroy(Mesh))
					Actors.Add(Mesh);
			}
		}
		return Actors;
	}
}

const char* GetNavPathStatusName(ENavPathStatus Status)
{
	switch (Status)
	{
	case ENavPathStatus::Success: return "Success";
	case ENavPathStatus::NoNavMesh: return "NoNavMesh";
	case ENavPathStatus::StartProjectionFailed: return "StartProjectionFailed";
	case ENavPathStatus::GoalProjectionFailed: return "GoalProjectionFailed";
	case ENavPathStatus::PartialPath: return "PartialPath";
	case ENavPathStatus::QueryFailed: return "QueryFailed";
	case ENavPathStatus::InvalidAgent: return "InvalidAgent";
	case ENavPathStatus::NoCompatiblePreset: return "NoCompatiblePreset";
	case ENavPathStatus::PresetNotBuilt: return "PresetNotBuilt";
	case ENavPathStatus::PresetNotFound: return "PresetNotFound";
	case ENavPathStatus::PresetDisabled: return "PresetDisabled";
	case ENavPathStatus::IncompatiblePreset: return "IncompatiblePreset";
	case ENavPathStatus::InvalidQueryFilter: return "InvalidQueryFilter";
	case ENavPathStatus::StartAreaExcluded: return "StartAreaExcluded";
	case ENavPathStatus::GoalAreaExcluded: return "GoalAreaExcluded";
	}
	return "Unknown";
}

const FNavAgentPreset* FNavigationSystem::FindPreset(const FGuid& Id) const
{
	for (const auto& Preset : Settings.Presets)
		if (Preset.Id == Id)
			return &Preset;
	return nullptr;
}

const FNavigationSystem::FEntry* FNavigationSystem::FindEntry(const FGuid& Id) const
{
	for (const auto& Entry : Entries)
		if (Entry.Id == Id)
			return &Entry;
	return nullptr;
}

FNavigationSystem::FEntry& FNavigationSystem::GetOrAddEntry(const FGuid& Id)
{
	for (auto& Entry : Entries)
		if (Entry.Id == Id)
			return Entry;
	return Entries[Entries.Add(FEntry{ Id })];
}

void FNavigationSystem::InitializeSettings(const UWorld& World)
{
	if (bHasSettings || !World.GetPersistentLevel())
		return;
	bHasSettings = true;
	FNavAgentPreset Preset;
	Preset.Id = DefaultPresetId;
	Preset.Name = "Default";
	Preset.Agent = ReadBuildAgent(*World.GetPersistentLevel());
	Preset.Agent.WalkbleFloorAngle = (std::min)(Preset.Agent.WalkbleFloorAngle, 89.0f);
	Settings.DefaultPresetId = Preset.Id;
	Settings.Presets.Add(std::move(Preset));
	++RegistryRevision;
}

FGuid FNavigationSystem::AddPreset(const UWorld& World, const FGuid& DuplicateId)
{
	InitializeSettings(World);
	FNavAgentPreset NewPreset;
	if (DuplicateId.IsValid())
	{
		const auto* Source = FindPreset(DuplicateId);
		if (!Source)
			return {};
		NewPreset = *Source;
	}
	else if (const auto* Default = FindPreset(Settings.DefaultPresetId))
	{
		NewPreset.Agent = Default->Agent;
		NewPreset.Settings = Default->Settings;
	}

	const FString BaseName = DuplicateId.IsValid() ? NewPreset.Name + " Copy" : "Agent";
	NewPreset.Name = BaseName;
	for (int32 Suffix = 2; std::any_of(Settings.Presets.begin(), Settings.Presets.end(),
		[&](const FNavAgentPreset& P) { return SamePresetName(P.Name, NewPreset.Name); }); ++Suffix)
		NewPreset.Name = BaseName + " " + std::to_string(Suffix);

	do
	{
		NewPreset.Id = FGuid::NewGuid();
	} while (NewPreset.Id == DefaultPresetId || FindPreset(NewPreset.Id));
	const FGuid Id = NewPreset.Id;
	Settings.Presets.Add(std::move(NewPreset));
	++RegistryRevision;
	return Id;
}

bool FNavigationSystem::UpdatePreset(UWorld& World, const FNavAgentPreset& Preset)
{
	FNavAgentPreset Updated = Preset;
	Updated.Name = NormalizePresetName(Updated.Name);
	if (Updated.Name.empty() || !IsValidBuildInput(Updated))
		return false;

	for (const auto& Other : Settings.Presets)
		if (Other.Id != Updated.Id && SamePresetName(Other.Name, Updated.Name))
			return false;

	for (auto& Current : Settings.Presets)
	{
		if (Current.Id != Updated.Id)
			continue;
		const bool bInvalidate = Current.Agent != Updated.Agent || Current.Settings != Updated.Settings ||
			Current.bEnabled != Updated.bEnabled;
		Current = std::move(Updated);
		if (bInvalidate)
			InvalidatePreset(World, Current.Id, ENavBuildState::NeedsRebuild);
		else
			++RegistryRevision;
		return true;
	}
	return false;
}

void FNavigationSystem::RemovePreset(UWorld& World, const FGuid& Id)
{
	for (int32 Index = 0; Index < Settings.Presets.Num(); ++Index)
	{
		if (Settings.Presets[Index].Id != Id)
			continue;
		Settings.Presets.RemoveAt(Index);
		if (Settings.DefaultPresetId == Id)
			Settings.DefaultPresetId = {};
		InvalidatePreset(World, Id, ENavBuildState::NeedsRebuild);
		for (auto* Actor : PersistentNavActors(World))
			if (Actor->PresetId == Id)
				World.DestroyActor(Actor);
		for (int32 EntryIndex = 0; EntryIndex < Entries.Num(); ++EntryIndex)
		{
			if (Entries[EntryIndex].Id == Id)
			{
				Entries.RemoveAt(EntryIndex);
				break;
			}
		}
		break;
	}
}

void FNavigationSystem::SetDefaultPreset(const FGuid& Id)
{
	if ((!Id.IsValid() || FindPreset(Id)) && Id != Settings.DefaultPresetId)
	{
		Settings.DefaultPresetId = Id;
		++RegistryRevision;
	}
}

void FNavigationSystem::SerializeSettings(FStructuredArchive::FRecord Record)
{
	const bool bLoading = Record.GetUnderlyingArchive().IsLoading();
	if (bLoading)
		ClearSceneSettings();

	auto Field = Record.TryEnterField("NavigationSettings", bHasSettings);
	if (!Field)
		return;
	bHasSettings = true;

	auto Data = Field.GetValue().EnterRecord();
	FString DefaultId = bLoading ? FString{} : Settings.DefaultPresetId.ToString();
	Data << SA_VALUE("DefaultPresetId", DefaultId);
	if (bLoading)
		FNavAgentPreset::ParseId(DefaultId, Settings.DefaultPresetId);

	int32 Count = Settings.Presets.Num();
	auto Presets = Data.EnterArray("Presets", Count);
	for (int32 Index = 0; Index < Count; ++Index)
	{
		FNavAgentPreset Loaded;
		auto& Preset = bLoading ? Loaded : Settings.Presets[Index];
		FString Id = bLoading ? FString{} : Preset.Id.ToString();
		auto Item = Presets.EnterElement().EnterRecord();
		Item << SA_VALUE("Id", Id) << SA_VALUE("Name", Preset.Name) << SA_VALUE("Enabled", Preset.bEnabled)
			<< SA_VALUE("ColorR", Preset.DebugColor.X) << SA_VALUE("ColorG", Preset.DebugColor.Y)
			<< SA_VALUE("ColorB", Preset.DebugColor.Z) << SA_VALUE("ColorA", Preset.DebugColor.W)
			<< SA_VALUE("AgentRadius", Preset.Agent.AgentRadius) << SA_VALUE("AgentHeight", Preset.Agent.AgentHeight)
			<< SA_VALUE("WalkableFloorAngle", Preset.Agent.WalkbleFloorAngle) << SA_VALUE("MaxStepHeight", Preset.Agent.MaxStepHeight)
			<< SA_VALUE("CellSize", Preset.Settings.CellSize) << SA_VALUE("CellHeight", Preset.Settings.CellHeight)
			<< SA_VALUE("TileSizeCells", Preset.Settings.TileSizeCells);

		if (auto FilterField = Item.TryEnterField(
			"DefaultQueryFilter", !Preset.DefaultQueryFilter.IsEmpty()))
		{
			auto FilterRecord = FilterField.GetValue().EnterRecord();
			FilterRecord << SA_VALUE("AssetId", Preset.DefaultQueryFilter.AssetId)
				<< SA_VALUE("AssetPath", Preset.DefaultQueryFilter.AssetPath);
		}

		if (bLoading)
		{
			Preset.Name = NormalizePresetName(Preset.Name);
			if (!FNavAgentPreset::ParseId(Id, Preset.Id) || !Preset.Id.IsValid() || FindPreset(Preset.Id) || Preset.Name.empty())
			{
				KRS_LOG(Warning, "Navigation: ignored invalid or duplicate preset {}", Id);
				continue;
			}
			Settings.Presets.Add(std::move(Loaded));
		}
	}
	if (bLoading && !FindPreset(Settings.DefaultPresetId))
		Settings.DefaultPresetId = {};
}

void FNavigationSystem::ClearSceneSettings()
{
	Settings = {};
	bHasSettings = false;
	++RegistryRevision;
}

const ARecastNavMesh* FNavigationSystem::GetNavData(const FGuid& Id) const
{
	const auto* Entry = FindEntry(Id);
	return Entry ? Entry->Actor : nullptr;
}

ENavBuildState FNavigationSystem::GetBuildState(const FGuid& Id) const
{
	if (const auto* Preset = FindPreset(Id); Preset && !Preset->bEnabled)
		return ENavBuildState::Disabled;
	const auto* Entry = FindEntry(Id);
	return Entry ? Entry->State : ENavBuildState::NeedsRebuild;
}

int32 FNavigationSystem::GetTileCount(const FGuid& Id) const
{
	const auto* Actor = GetNavData(Id);
	const auto* Bake = Actor ? Actor->GetBake() : nullptr;
	return Bake ? Bake->Tiles.Num() : 0;
}

bool FNavigationSystem::IsNavDataCurrent(const FNavDataHandle& Handle) const
{
	const auto* Entry = FindEntry(Handle.PresetId);
	return Handle.LevelGeneration == LevelGeneration && Entry && Entry->Actor &&
		Entry->Generation == Handle.MeshGeneration;
}

void FNavigationSystem::RegisterNavData(ARecastNavMesh& Actor)
{
	auto& Entry = GetOrAddEntry(Actor.PresetId);
	Entry.Actor = &Actor;
	Entry.State = ENavBuildState::Ready;
	Entry.Generation = ++NextMeshGeneration;
	Entry.LastPath.reset();
	++RegistryRevision;
}

void FNavigationSystem::InvalidatePreset(const UWorld& World, const FGuid& Id, ENavBuildState State)
{
	auto& Entry = GetOrAddEntry(Id);
	Entry.Actor = nullptr;
	Entry.State = State;
	Entry.LastPath.reset();
	if (CapturedPreset == Id)
	{
		BuildDebugData.reset();
		CapturedPreset = {};
	}
	for (auto* Actor : PersistentNavActors(World))
		if (Actor->PresetId == Id)
			Actor->ClearNavMeshData();
	++RegistryRevision;
}

void FNavigationSystem::RefreshBakeInputs(const UWorld& World)
{
	const uint64 Revision = UAssetManager::GetNavigationQueryCatalog().GetBakeInputRevision();
	if (!bBakeInputsDirty && CheckedBakeInputRevision == Revision)
		return;
	bBakeInputsDirty = false;
	CheckedBakeInputRevision = Revision;
	if (World.GetCurrentLevel() != World.GetPersistentLevel() ||
		!std::any_of(Entries.begin(), Entries.end(), [](const FEntry& Entry) { return Entry.Actor != nullptr; }))
		return;

	const auto Inputs = ReadCurrentBakeInputs(World);
	for (auto& Entry : Entries)
	{
		const auto* Bake = Entry.Actor ? Entry.Actor->GetBake() : nullptr;
		if (Bake && (Inputs.Signature.empty() || Bake->AreaInputSignature != Inputs.Signature))
			InvalidatePreset(World, Entry.Id, ENavBuildState::NeedsRebuild);
	}
}

bool FNavigationSystem::BuildNavigation(UWorld& World, bool bCaptureBuildDebug, FGuid CapturePreset)
{
	InitializeSettings(World);
	TArray<FGuid> Ids;
	for (const auto& Preset : Settings.Presets)
		if (Preset.bEnabled)
			Ids.Add(Preset.Id);

	if (!Ids.Contains(CapturePreset))
		CapturePreset = Settings.DefaultPresetId;
	if (!Ids.Contains(CapturePreset) && !Ids.IsEmpty())
		CapturePreset = Ids[0];
	return BuildPresets(World, Ids, bCaptureBuildDebug ? CapturePreset : FGuid{});
}

bool FNavigationSystem::BuildNavigationForPreset(UWorld& World, const FGuid& Id, bool bCaptureBuildDebug)
{
	InitializeSettings(World);
	const auto* Preset = FindPreset(Id);
	return Preset && Preset->bEnabled && BuildPresets(World, { Id }, bCaptureBuildDebug ? Id : FGuid{});
}

bool FNavigationSystem::BuildPresets(UWorld& World, const TArray<FGuid>& Ids, FGuid CaptureId)
{
	const ULevel* Level = World.GetCurrentLevel();
	if (!Level || Level != World.GetPersistentLevel())
		return ReportNavBuildFailure("persistent level");
	if (Ids.IsEmpty())
		return ReportNavBuildFailure("no enabled agent presets");

	FString AreaError;
	if (!UAssetManager::ReloadNavigationQueryAssets(AreaError))
	{
		KRS_LOG(Warning, "Build Navigation: {}", AreaError);
		return false;
	}

	const auto* Areas = UAssetManager::GetNavigationQueryCatalog().GetAreas();
	if (!Areas)
		return ReportNavBuildFailure("navigation area settings");

	const Navigation::FNavAreaRegistry& AreaRegistry = *Areas;

	TArray<FNavBuildSource> Sources;
	FBox Bounds{};
	const bool bHasGeometry = CollectComponents(World, *Level, Sources, Bounds);
	if (bHasGeometry && !ValidateLandscapeAreaMappings(Sources, AreaRegistry))
		return ReportNavBuildFailure("landscape area mappings");
	const FString AreaInputSignature = bHasGeometry ? MakeAreaInputSignature(Sources, AreaRegistry) : FString{};

	const auto ExistingActors = PersistentNavActors(World);
	bool bAllSucceeded = true;
	for (const FGuid& Id : Ids)
	{
		const auto& Preset = *FindPreset(Id);
		const auto Start = std::chrono::steady_clock::now();
		TUniquePtr<FNavMeshBuildDebugCapture> Capture;
		if (Id == CaptureId && World.GetWorldType() == EWorldType::Editor)
			Capture = MakeUnique<FNavMeshBuildDebugCapture>();

		FNavMeshBake Bake;
		Bake.Agent = Preset.Agent;
		Bake.Settings = Preset.Settings;
		Bake.AreaInputSignature = AreaInputSignature;
		FNavTileGrid Grid;
		bool bValid = bHasGeometry && IsValidBuildInput(Preset) && MakeTileGrid(Bounds, Bake.Settings, Grid);
		if (bValid)
		{
			Bake.Origin = Grid.Origin;
			for (int32 Y = 0; bValid && Y < Grid.CountY; ++Y)
			{
				for (int32 X = 0; X < Grid.CountX; ++X)
				{
					TUniquePtr<FNavMeshBuildDebugData> TileCapture;
					if (Capture && Capture->CanCaptureTile())
						TileCapture = MakeUnique<FNavMeshBuildDebugData>();
					bool bHasCoreSpans = false;
					TArray<uint8> Bytes;
					const auto Result = BuildTile(
						Sources, Grid, X, Y, Bake.Agent, Bake.Settings, AreaRegistry,
						Bytes, TileCapture.get(), Capture ? &bHasCoreSpans : nullptr);
					if (Capture && bHasCoreSpans)
						Capture->RecordTile(X, Y, std::move(TileCapture));
					if (Result == ENavTileBuildResult::Failed)
					{
						bValid = false;
						break;
					}
					if (Result == ENavTileBuildResult::Built)
						Bake.Tiles.Add(std::move(Bytes));
				}
			}
			if (Capture && bValid)
				Capture->FinishTileScan();
		}

		ARecastNavMesh* Existing = nullptr;
		for (auto* Actor : ExistingActors)
			if (Actor->PresetId == Id && (!Existing || Actor == GetNavData(Id)))
				Existing = Actor;

		const int32 TileCount = Bake.Tiles.Num();
		ARecastNavMesh* Installed = bValid && TileCount > 0
			? ARecastNavMesh::InstallBakedNavMesh(World, Existing, Id, std::move(Bake))
			: nullptr;
		if (CapturedPreset == Id)
		{
			BuildDebugData.reset();
			CapturedPreset = {};
		}
		if (Installed)
		{
			for (auto* Actor : ExistingActors)
				if (Actor != Installed && Actor->PresetId == Id)
					Actor->ClearNavMeshData();

			RegisterNavData(*Installed);

			if (const auto* Geometry = Installed->GetDebugGeometry())
			{
				for (int32 AreaId = 0; AreaId <= Navigation::MaxCustomAreaId; ++AreaId)
				{
					const uint64 Count = Geometry->AreaPolygonCounts[AreaId];
					if (Count == 0)
						continue;

					const auto* Area = AreaRegistry.Find(AreaId);
					KRS_LOG(Info, "Navigation [{}]: Area {} ({}) - {} polygons",
						Preset.Name, AreaId, Area ? Area->Name.c_str() : "Unknown", Count);
				}
			}

			KRS_LOG(Info, "Build Navigation [{}]: {} tiles in {:.3f}s",
				Preset.Name, TileCount, std::chrono::duration<double>(std::chrono::steady_clock::now() - Start).count());
		}
		else
		{
			KRS_LOG(Warning, "Build Navigation [{}] failed: {}", Preset.Name,
				!bHasGeometry ? "no geometry" : !bValid ? "invalid build inputs or tile build failed" :
				TileCount == 0 ? "no walkable tiles" : "Detour installation failed");
			InvalidatePreset(World, Id, ENavBuildState::Failed);
			bAllSucceeded = false;
		}
		if (Capture)
		{
			BuildDebugData = std::move(Capture);
			CapturedPreset = Id;
		}
	}
	return bAllSucceeded;
}

void FNavigationSystem::RestoreNavigation(const UWorld& World)
{
	if (!World.GetPersistentLevel() || World.GetCurrentLevel() != World.GetPersistentLevel())
		return;

	auto Actors = PersistentNavActors(World);
	if (Actors.IsEmpty())
		return;
	const auto Inputs = ReadCurrentBakeInputs(World);
	CheckedBakeInputRevision = UAssetManager::GetNavigationQueryCatalog().GetBakeInputRevision();
	bBakeInputsDirty = false;
	if (!bHasSettings)
	{
		std::sort(Actors.begin(), Actors.end(), [](const ARecastNavMesh* A, const ARecastNavMesh* B)
			{
				const FString AName = A->GetName();
				const FString BName = B->GetName();
				return std::tuple(AName != "RecastNavMesh-Default", AName) <
					std::tuple(BName != "RecastNavMesh-Default", BName);
			});

		const auto LegacyCount = std::count_if(Actors.begin(), Actors.end(),
			[](const ARecastNavMesh* Actor) { return Actor->bLegacyBake; });
		if (LegacyCount > 1)
			KRS_LOG(Warning, "Navigation: found {} legacy bakes, using the first valid default", LegacyCount);

		for (auto* Actor : Actors)
		{
			if (!Actor->bLegacyBake || !Actor->InitializeFromStoredBake())
				continue;
			const auto& Bake = *Actor->GetBake();
			FNavAgentPreset Preset;
			Preset.Id = DefaultPresetId;
			Preset.Name = "Default";
			Preset.Agent = Bake.Agent;
			Preset.Settings = Bake.Settings;
			Settings.DefaultPresetId = Preset.Id;
			Settings.Presets.Add(std::move(Preset));
			bHasSettings = true;
			Actor->PresetId = DefaultPresetId;
			Actor->bLegacyBake = false;
			KRS_LOG(Info, "Navigation: restored legacy bake on {}", Actor->GetName());
			break;
		}
	}
	for (auto* Actor : Actors)
		if (Actor->bLegacyBake || (Actor->bHasStoredBake && !FindPreset(Actor->PresetId)))
			Actor->ClearNavMeshData();

	for (const auto& Preset : Settings.Presets)
	{
		ARecastNavMesh* Found = nullptr;
		bool bDuplicate = false;
		for (auto* Actor : Actors)
		{
			if (!Actor->bHasStoredBake || Actor->PresetId != Preset.Id)
				continue;
			bDuplicate = Found != nullptr;
			Found = Actor;
			if (bDuplicate)
				break;
		}

		if (!Found)
			continue;

		const auto* Bake = Found->GetBake();
		const bool bNeedsSignature = Bake && Bake->AreaInputSignature.empty();
		if (Preset.bEnabled && !bDuplicate && Bake &&
			(Inputs.Signature.empty() || (bNeedsSignature ? Inputs.bHasPaintedCustomArea
				: Bake->AreaInputSignature != Inputs.Signature)))
		{
			KRS_LOG(Info, "Navigation: area inputs for {} changed and require a rebuild", Preset.Name);
			InvalidatePreset(World, Preset.Id, ENavBuildState::NeedsRebuild);
			continue;
		}
		if (!Preset.bEnabled || bDuplicate || !Bake || Bake->Agent != Preset.Agent || Bake->Settings != Preset.Settings ||
			!Found->InitializeFromStoredBake())
		{
			auto& Entry = GetOrAddEntry(Preset.Id);
			Entry.Actor = nullptr;
			Entry.LastPath.reset();
			Entry.State = ENavBuildState::Failed;
			if (Preset.bEnabled)
				KRS_LOG(Warning, "Navigation: bake for {} is duplicate, stale or invalid", Preset.Name);
			for (auto* Actor : Actors)
				if (Actor->PresetId == Preset.Id)
					Actor->ClearNavMeshData();
			++RegistryRevision;
		}
		else
		{
			if (bNeedsSignature)
			{
				const auto& Counts = Found->GetDebugGeometry()->AreaPolygonCounts;
				if (std::any_of(Counts.begin() + 1, Counts.end(), [](uint64 Count) { return Count != 0; }))
				{
					KRS_LOG(Info, "Navigation: unversioned area polygons for {} require a rebuild", Preset.Name);
					InvalidatePreset(World, Preset.Id, ENavBuildState::NeedsRebuild);
					continue;
				}
				Found->SetAreaInputSignature(Inputs.Signature);
			}
			if (GetNavData(Preset.Id) != Found)
				RegisterNavData(*Found);
		}
	}
}

void FNavigationSystem::CopyBuildDebugFrom(const FNavigationSystem& Source)
{
	CapturedPreset = GetNavData(Source.CapturedPreset) && Source.GetNavData(Source.CapturedPreset)
		? Source.CapturedPreset : FGuid{};
	BuildDebugData = CapturedPreset.IsValid() && Source.BuildDebugData
		? Source.BuildDebugData->CloneForWorld() : nullptr;
}

void FNavigationSystem::UnregisterNavData(const AActor* Actor)
{
	for (auto& Entry : Entries)
	{
		if (!Actor || Entry.Actor != Actor)
			continue;
		Entry.Actor = nullptr;
		Entry.State = ENavBuildState::NeedsRebuild;
		Entry.LastPath.reset();
		if (CapturedPreset == Entry.Id)
		{
			BuildDebugData.reset();
			CapturedPreset = {};
		}
		++RegistryRevision;
		break;
	}
}

void FNavigationSystem::ResetNavigation()
{
	bBakeInputsDirty = false;
	CheckedBakeInputRevision = 0;
	Entries.Reset();
	BuildDebugData.reset();
	CapturedPreset = {};
	++LevelGeneration;
	++RegistryRevision;
}

const FNavMeshDebugGeometry* FNavigationSystem::GetDebugGeometry(const FGuid& Id) const
{
	const auto* Actor = GetNavData(Id);
	return Actor ? Actor->GetDebugGeometry() : nullptr;
}

const FNavMeshBuildDebugCapture* FNavigationSystem::GetBuildDebugData(const FGuid& Id) const
{
	return Id == CapturedPreset ? BuildDebugData.get() : nullptr;
}

FNavDataResolution FNavigationSystem::ResolveNavData(const FNavAgentSelection& Selection) const
{
	if ((Selection.bRequiresAgent && !Selection.Agent) || (Selection.Agent && !IsValidAgent(*Selection.Agent)))
		return { ENavPathStatus::InvalidAgent };

	const auto ResolvePreset = [&](const FNavAgentPreset& Preset) -> FNavDataResolution
		{
			if (!Preset.bEnabled)
				return { ENavPathStatus::PresetDisabled };
			if (Selection.Agent && !FitsAgent(Preset.Agent, *Selection.Agent))
				return { ENavPathStatus::IncompatiblePreset };
			const auto* Entry = FindEntry(Preset.Id);
			if (!Entry || !Entry->Actor)
				return { ENavPathStatus::PresetNotBuilt };
			return { ENavPathStatus::Success,{ Preset.Id, LevelGeneration, Entry->Generation } };
		};

	if (Selection.ExplicitPreset || !Selection.Agent)
	{
		const auto* Preset = FindPreset(Selection.ExplicitPreset.value_or(Settings.DefaultPresetId));
		if (Selection.ExplicitPreset)
			return Preset ? ResolvePreset(*Preset) : FNavDataResolution{ ENavPathStatus::PresetNotFound };
		if (Preset)
		{
			const auto Resolution = ResolvePreset(*Preset);
			if (Resolution.Status == ENavPathStatus::Success)
				return Resolution;
		}
		return { ENavPathStatus::NoNavMesh };
	}

	const FNavAgentPreset* Best = nullptr;
	bool bHasCompatiblePreset = false;
	for (const auto& Preset : Settings.Presets)
	{
		if (!Preset.bEnabled || !FitsAgent(Preset.Agent, *Selection.Agent))
			continue;
		bHasCompatiblePreset = true;
		if (GetNavData(Preset.Id) && (!Best || MatchScore(Preset, *Selection.Agent) < MatchScore(*Best, *Selection.Agent)))
			Best = &Preset;
	}
	if (Best)
		return ResolvePreset(*Best);
	return { bHasCompatiblePreset ? ENavPathStatus::PresetNotBuilt : ENavPathStatus::NoCompatiblePreset };
}

uint64 FNavigationSystem::GetQueryAssetRevision() const
{
	return UAssetManager::GetNavigationQueryCatalog().GetRevision();
}

bool FNavigationSystem::ResolveQueryFilter(
	const FGuid& PresetId,
	const FNavQueryFilterSelection& Selection,
	const FNavQueryFilterReference& ComponentDefault,
	FNavResolvedQueryFilter& Out) const
{
	Out = {};
	Out.AreaCosts.fill(1.0f);

	const auto& Catalog = UAssetManager::GetNavigationQueryCatalog();
	const auto* Areas = Catalog.GetAreas();
	if (!Areas)
	{
		Out.Error = "Project navigation area settings are unavailable";
		return false;
	}

	for (int32 Id = 0; Id < static_cast<int32>(Out.AreaCosts.size()); ++Id)
	{
		if (const auto* Area = Areas->Find(Id))
		{
			Out.AreaCosts[Id] = Area->DefaultTravelCost;
		}
		else
		{
			// Includes unknown, retired and reserved IDs in an old bake.
			Out.ExcludedAreaMask |= uint64{ 1 } << Id;
		}
	}

	const FNavQueryFilterReference* Chosen = nullptr;
	const char* Source = "Project";
	switch (Selection.Mode)
	{
	case ENavQueryFilterMode::UseAreaDefaults:
		break;

	case ENavQueryFilterMode::UseAsset:
		Chosen = &Selection.Asset;
		Source = "Request";
		if (Chosen->IsEmpty())
		{
			Out.Error = "UseAsset requires a navigation filter";
			return false;
		}
		break;

	case ENavQueryFilterMode::Inherit:
		if (!ComponentDefault.IsEmpty())
		{
			Chosen = &ComponentDefault;
			Source = "Component";
		}
		else if (const auto* Preset = FindPreset(PresetId);
			Preset && !Preset->DefaultQueryFilter.IsEmpty())
		{
			Chosen = &Preset->DefaultQueryFilter;
			Source = "Preset";
		}
		break;

	default:
		Out.Error = "Invalid navigation filter selection mode";
		return false;
	}

	if (!Chosen)
	{
		Out.EffectiveFilter = "Project Area Defaults";
		return true;
	}

	Out.EffectiveFilter = FString(Source) + " " +
		(!Chosen->AssetPath.empty() ? Chosen->AssetPath : Chosen->AssetId);

	const auto* Entry = Catalog.Resolve(*Chosen, Out.Error);
	if (!Entry)
		return false;

	Out.EffectiveFilter = FString(Source) + " " + Entry->Reference.AssetPath;
	for (const auto& Rule : Entry->Rules)
	{
		if (Rule.bOverrideTravelCost)
			Out.AreaCosts[Rule.AreaId] = Rule.TravelCost;

		if (Rule.bExcluded)
			Out.ExcludedAreaMask |= uint64{ 1 } << Rule.AreaId;
	}

	return true;
}

FPathFindingResult FNavigationSystem::FindPath(
	const FPathFindingQuery& Request) const
{
	FPathFindingResult Result;
	if (!IsFiniteNavPoint(Request.Start) || !IsFiniteNavPoint(Request.Goal))
		return Result;

	const auto Resolution = ResolveNavData(Request.Selection);
	if (Resolution.Status != ENavPathStatus::Success)
	{
		Result.Status = Resolution.Status;
		return Result;
	}

	Result.NavData = Resolution.Handle;
	const auto* NavData = GetNavData(Result.NavData.PresetId);
	const auto* Query = NavData ? NavData->GetNavMeshQuery() : nullptr;
	const auto* Bake = NavData ? NavData->GetBake() : nullptr;
	const auto* Mesh = Query ? Query->getAttachedNavMesh() : nullptr;
	if (!Query || !Bake || !Mesh)
		return Result;

	const float Horizontal = Bake->Agent.AgentRadius + 2.0f * Bake->Settings.CellSize;
	const float Vertical = Bake->Agent.MaxStepHeight + 2.0f * Bake->Settings.CellHeight;
	if (!std::isfinite(Horizontal) || !std::isfinite(Vertical))
		return Result;

	FNavResolvedQueryFilter Policy;
	const bool bFilterResolved = ResolveQueryFilter(
		Result.NavData.PresetId, Request.FilterSelection,
		Request.ComponentDefaultFilter, Policy);

	Result.EffectiveFilter = Policy.EffectiveFilter;
	Result.FilterError = Policy.Error;

	if (!bFilterResolved)
	{
		Result.Status = ENavPathStatus::InvalidQueryFilter;
		return Result;
	}

	Result.ExcludedAreaMask = Policy.ExcludedAreaMask;
	const FKurisuNavQueryFilter Filter(Policy);
	dtQueryFilter GeometryFilter;
	GeometryFilter.setIncludeFlags(NavWalkableFlag);

	const auto ProjectEndpoint = [&](
		const FVector& RequestedPoint, FNavProjection& OutProjection,
		std::optional<FVector>& OutWorldPoint, std::optional<uint8>& OutArea,
		ENavPathStatus ProjectionFailed, ENavPathStatus AreaExcluded)
		{
			OutProjection = ProjectNavPoint(
				*Query, GeometryFilter, RequestedPoint, Horizontal, Vertical);

			if (HasDetourQueryError(OutProjection.Status))
				return ENavPathStatus::QueryFailed;

			OutWorldPoint = OutProjection.WorldPoint;
			if (!OutWorldPoint)
				return ProjectionFailed;

			const dtMeshTile* Tile = nullptr;
			const dtPoly* Poly = nullptr;
			if (dtStatusFailed(Mesh->getTileAndPolyByRef(OutProjection.Ref, &Tile, &Poly)))
				return ENavPathStatus::QueryFailed;

			OutArea = Poly->getArea();
			return Filter.passFilter(OutProjection.Ref, Tile, Poly)
				? ENavPathStatus::Success : AreaExcluded;
		};

	FNavProjection Start;
	const auto StartStatus = ProjectEndpoint(
		Request.Start, Start, Result.ProjectedStart, Result.StartArea,
		ENavPathStatus::StartProjectionFailed, ENavPathStatus::StartAreaExcluded);
	if (StartStatus != ENavPathStatus::Success)
	{
		Result.Status = StartStatus;
		return Result;
	}

	FNavProjection Goal;
	const auto GoalStatus = ProjectEndpoint(
		Request.Goal, Goal, Result.ProjectedGoal, Result.GoalArea,
		ENavPathStatus::GoalProjectionFailed, ENavPathStatus::GoalAreaExcluded);
	if (GoalStatus != ENavPathStatus::Success)
	{
		Result.Status = GoalStatus;
		return Result;
	}

	constexpr int PathCapacity = 2048;
	constexpr int CornerCapacity = PathCapacity + 2;
	dtPolyRef Corridor[PathCapacity];
	int CorridorCount = 0;

	const dtStatus PathStatus = Query->findPath(
		Start.Ref, Goal.Ref, Start.Point, Goal.Point,
		&Filter, Corridor, &CorridorCount, PathCapacity);
	if (HasDetourQueryError(PathStatus) || CorridorCount == 0)
		return Result;

	Result.CorridorAreas.Reserve(CorridorCount);
	for (int Index = 0; Index < CorridorCount; ++Index)
	{
		const dtMeshTile* Tile = nullptr;
		const dtPoly* Poly = nullptr;
		if (dtStatusFailed(Mesh->getTileAndPolyByRef(Corridor[Index], &Tile, &Poly)))
			return Result;

		Result.CorridorAreas.Add(Poly->getArea());
	}

	if (dtStatusDetail(PathStatus, DT_PARTIAL_RESULT) ||
		Corridor[CorridorCount - 1] != Goal.Ref)
	{
		Result.Status = ENavPathStatus::PartialPath;
		return Result;
	}

	float StraightPoints[CornerCapacity * 3];
	uint8 StraightFlags[CornerCapacity];
	dtPolyRef StraightRefs[CornerCapacity];
	int CornerCount = 0;
	const dtStatus StraightStatus = Query->findStraightPath(
		Start.Point, Goal.Point, Corridor, CorridorCount,
		StraightPoints, StraightFlags, StraightRefs, &CornerCount, CornerCapacity);

	if (HasDetourQueryError(StraightStatus) || CornerCount == 0)
		return Result;

	if (dtStatusDetail(StraightStatus, DT_PARTIAL_RESULT))
	{
		Result.Status = ENavPathStatus::PartialPath;
		return Result;
	}

	if ((StraightFlags[CornerCount - 1] & DT_STRAIGHTPATH_END) == 0)
		return Result;

	Result.CorridorPolygons.Reserve(CorridorCount);
	for (int Index = 0; Index < CorridorCount; ++Index)
		Result.CorridorPolygons.Add(static_cast<uint64>(Corridor[Index]));

	Result.Corners.Reserve(CornerCount);
	Result.CornerCorridorIndices.Reserve(CornerCount);
	Result.bHasStartCorner = (StraightFlags[0] & DT_STRAIGHTPATH_START) != 0;
	for (int Index = 0; Index < CornerCount; ++Index)
	{
		// Detour reports ref zero for the end point.
		const int32 CorridorIndex = (StraightFlags[Index] & DT_STRAIGHTPATH_END)
			? CorridorCount - 1
			: Result.CorridorPolygons.Find(static_cast<uint64>(StraightRefs[Index]));
		if (CorridorIndex == INDEX_NONE)
			return Result;

		const float* Point = &StraightPoints[Index * 3];
		Result.Corners.Add(Navigation::FromRecast(FVector(Point[0], Point[1], Point[2])));
		Result.CornerCorridorIndices.Add(CorridorIndex);
	}

	Result.Status = ENavPathStatus::Success;
	return Result;
}

std::optional<FNavPathFloor> FNavigationSystem::FindPathFloor(
	const FNavDataHandle& Handle, const FVector& Feet, float AgentHeight,
	uint64 PreviousPolygon, uint64 TargetPolygon, float TargetBoundaryTolerance) const
{
	if (!IsNavDataCurrent(Handle) || !IsFiniteNavPoint(Feet) ||
		!std::isfinite(AgentHeight) || AgentHeight <= 0.0f)
	{
		return std::nullopt;
	}

	const auto* NavData = GetNavData(Handle.PresetId);
	const auto* Query = NavData ? NavData->GetNavMeshQuery() : nullptr;
	const auto* Bake = NavData ? NavData->GetBake() : nullptr;
	if (!Query || !Bake)
		return std::nullopt;

	const float CellHeight = Bake->Settings.CellHeight;
	// Allow voxel rounding and detail mesh error without searching through a floor's headroom.
	const float VerticalTolerance = std::min(2.0f * CellHeight + 0.05f, 0.45f * AgentHeight);
	const float SimilarHeightTolerance = std::min(std::max(0.05f, CellHeight), VerticalTolerance);
	const float HeightTieTolerance = std::min(0.05f, 0.25f * CellHeight);
	const FVector RecastFeet = Navigation::ToRecast(Feet);
	const float Center[] = {RecastFeet.X, RecastFeet.Y, RecastFeet.Z};
	const float Extents[] = {FloorEdgeTolerance, VerticalTolerance, FloorEdgeTolerance};

	dtQueryFilter Filter;
	Filter.setIncludeFlags(NavWalkableFlag);
	// Identify the physical layer before checking which polygons the active path may use.
	FNavSurfaceQuery FloorQuery(*Query, Center, FloorEdgeTolerance, VerticalTolerance);
	if (HasDetourQueryError(Query->queryPolygons(Center, Extents, &Filter, &FloorQuery)) ||
		FloorQuery.Candidates.IsEmpty())
	{
		return std::nullopt;
	}

	const auto* Closest = &*std::min_element(
		FloorQuery.Candidates.begin(), FloorQuery.Candidates.end(),
		[](const FFloorCandidate& A, const FFloorCandidate& B)
		{
			if (A.HeightError != B.HeightError)
				return A.HeightError < B.HeightError;
			return A.bOverPolygon && !B.bOverPolygon;
		});
	const float MaxTieError = Closest->HeightError + HeightTieTolerance;
	if (!Closest->bOverPolygon)
	{
		for (const auto& Candidate : FloorQuery.Candidates)
		{
			if (Candidate.bOverPolygon && Candidate.HeightError <= MaxTieError &&
				(!Closest->bOverPolygon || Candidate.HeightError < Closest->HeightError))
			{
				Closest = &Candidate;
			}
		}
	}

	const auto* Matched = Closest;
	for (const auto& Candidate : FloorQuery.Candidates)
	{
		if (Candidate.Ref == Closest->Ref || Candidate.HeightError > MaxTieError)
		{
			continue;
		}

		if (!Closest->IsConnectedSurface(Candidate, SimilarHeightTolerance))
		{
			if (Candidate.bOverPolygon == Closest->bOverPolygon)
				return std::nullopt;
			continue;
		}

		if (Candidate.Ref == PreviousPolygon)
			Matched = &Candidate;
	}

	FNavPathFloor Floor{static_cast<uint64>(Matched->Ref), Matched->Poly->getArea()};
	if (TargetPolygon == Floor.Polygon)
	{
		Floor.bOnTargetSurface = true;
	}
	else if (TargetPolygon)
	{
		const auto* Mesh = Query->getAttachedNavMesh();
		FFloorCandidate Target{static_cast<dtPolyRef>(TargetPolygon)};
		Floor.bOnTargetSurface =
			dtStatusSucceed(Mesh->getTileAndPolyByRef(Target.Ref, &Target.Tile, &Target.Poly)) &&
			SampleFloorCandidate(*Query, Center, TargetBoundaryTolerance, VerticalTolerance, Target) &&
			Matched->IsConnectedSurface(Target, SimilarHeightTolerance);
	}
	return Floor;
}

void FNavigationSystem::SetPathDebugData(FNavPathDebugData Data)
{
	if (IsNavDataCurrent(Data.Result.NavData))
		GetOrAddEntry(Data.Result.NavData.PresetId).LastPath = std::move(Data);
}

const FNavPathDebugData* FNavigationSystem::GetPathDebugData(const FGuid& Id) const
{
	const auto* Entry = FindEntry(Id);
	return Entry && Entry->LastPath && IsNavDataCurrent(Entry->LastPath->Result.NavData)
		? &*Entry->LastPath : nullptr;
}

void FNavigationSystem::MarkPathBlocked(uint32 FollowerId, uint64 MoveRequestId, const FVector& Position)
{
	for (auto& Entry : Entries)
	{
		auto& Debug = Entry.LastPath;
		if (Debug && Debug->FollowerId == FollowerId && Debug->MoveRequestId == MoveRequestId)
		{
			Debug->BlockedPosition = Position;
			break;
		}
	}
}
