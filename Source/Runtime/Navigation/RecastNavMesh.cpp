#include "EnginePCH.h"
#include "Navigation/RecastNavMesh.h"

#include "Engine/World.h"
#include "Navigation/NavGeometry.h"
#include "Navigation/NavigationSystem.h"
#include "Serialization/StructuredArchiveSlots.h"

#include <DetourAlloc.h>
#include <DetourCommon.h>
#include <DetourNavMesh.h>
#include <DetourNavMeshQuery.h>

#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <utility>
#include <algorithm>
#include <unordered_set>

namespace
{
	constexpr int32 PresetNavMeshDataVersion = 3;
	constexpr int32 CurrentNavMeshDataVersion = 4;
	constexpr int32 MaxBakedTiles = 1 << DT_TILE_BITS;
	constexpr size_t MaxTileBytes = (std::numeric_limits<int32>::max)() / 2;

	FString EncodeTile(const TArray<uint8>& Bytes)
	{
		constexpr char Hex[] = "0123456789abcdef";

		FString Result;
		Result.reserve(static_cast<size_t>(Bytes.Num()) * 2);
		for (uint8 Byte : Bytes)
		{
			Result.push_back(Hex[Byte >> 4]);
			Result.push_back(Hex[Byte & 0x0f]);
		}
		return Result;
	}

	int DecodeHexDigit(char Digit)
	{
		if (Digit >= '0' && Digit <= '9')
			return Digit - '0';
		if (Digit >= 'a' && Digit <= 'f')
			return Digit - 'a' + 10;
		if (Digit >= 'A' && Digit <= 'F')
			return Digit - 'A' + 10;
		return -1;
	}

	bool DecodeTile(const FString& Encoded, TArray<uint8>& OutBytes)
	{
		const size_t ByteCount = Encoded.size() / 2;
		if (Encoded.size() % 2 != 0 ||
			ByteCount < sizeof(dtMeshHeader) || ByteCount > MaxTileBytes)
		{
			return false;
		}

		TArray<uint8> Bytes;
		Bytes.SetNum(static_cast<int32>(ByteCount));

		for (size_t Index = 0; Index < ByteCount; ++Index)
		{
			const int High = DecodeHexDigit(Encoded[Index * 2]);
			const int Low = DecodeHexDigit(Encoded[Index * 2 + 1]);
			if (High < 0 || Low < 0)
				return false;

			Bytes[static_cast<int32>(Index)] = static_cast<uint8>((High << 4) | Low);
		}

		OutBytes = std::move(Bytes);
		return true;
	}

	template <class T>
	T ReadTileValue(const uint8* Data, int64 Index = 0)
	{
		T Value{};
		std::memcpy(&Value, Data + Index * sizeof(T), sizeof(T));
		return Value;
	}

	bool ValidateTile(const TArray<uint8>& Bytes)
	{
		if (Bytes.Num() < static_cast<int32>(sizeof(dtMeshHeader)) ||
			static_cast<size_t>(Bytes.Num()) > MaxTileBytes)
		{
			return false;
		}

		const auto Header = ReadTileValue<dtMeshHeader>(Bytes.GetData());
		if (Header.magic != DT_NAVMESH_MAGIC ||
			Header.version != DT_NAVMESH_VERSION ||
			Header.x < 0 || Header.y < 0 || Header.layer != 0 ||
			Header.polyCount <= 0 || Header.polyCount > 0x7fff ||
			Header.vertCount < 3 || Header.vertCount >= 0xffff ||
			Header.maxLinkCount <= 0 ||
			Header.detailMeshCount != Header.polyCount ||
			Header.detailVertCount < 0 || Header.detailTriCount <= 0 ||
			Header.offMeshConCount != 0 || Header.offMeshBase != Header.polyCount ||
			(Header.bvNodeCount != 0 && Header.bvNodeCount != Header.polyCount * 2))
		{
			return false;
		}

		for (int Axis = 0; Axis < 3; ++Axis)
		{
			const float Extent = Header.bmax[Axis] - Header.bmin[Axis];
			if (!std::isfinite(Extent) || Extent < 0.0f ||
				(Axis != 1 && Extent == 0.0f))
			{
				return false;
			}
		}

		if (!std::isfinite(Header.bvQuantFactor) || Header.bvQuantFactor <= 0.0f ||
			!std::isfinite(Header.walkableHeight) || Header.walkableHeight <= 0.0f ||
			!std::isfinite(Header.walkableRadius) || Header.walkableRadius < 0.0f ||
			!std::isfinite(Header.walkableClimb) || Header.walkableClimb < 0.0f)
		{
			return false;
		}

		// Detour addTile()이 읽는 순서와 4바이트 정렬을 그대로 따른다.
		int64 Offset = 0;
		const auto TakeSection = [&](int64 Count, int64 Stride) -> const uint8*
			{
				const int64 AlignedSize = (Count * Stride + 3) & ~int64{ 3 };
				if (AlignedSize > Bytes.Num() - Offset)
					return nullptr;

				const uint8* Section = Bytes.GetData() + Offset;
				Offset += AlignedSize;
				return Section;
			};

		if (!TakeSection(1, sizeof(dtMeshHeader)))
			return false;

		const uint8* Vertices = TakeSection(Header.vertCount, 3 * sizeof(float));
		const uint8* Polys = TakeSection(Header.polyCount, sizeof(dtPoly));
		const uint8* Links = TakeSection(Header.maxLinkCount, sizeof(dtLink));
		const uint8* DetailMeshes = TakeSection(Header.detailMeshCount, sizeof(dtPolyDetail));
		const uint8* DetailVertices = TakeSection(Header.detailVertCount, 3 * sizeof(float));
		const uint8* DetailTriangles = TakeSection(Header.detailTriCount, 4 * sizeof(uint8));
		const uint8* BVNodes = TakeSection(Header.bvNodeCount, sizeof(dtBVNode));

		if (!Vertices || !Polys || !Links || !DetailMeshes ||
			!DetailVertices || !DetailTriangles || !BVNodes || Offset != Bytes.Num())
		{
			return false;
		}

		const auto AllFinite = [](const uint8* Data, int VertexCount)
			{
				for (int64 Index = 0; Index < 3LL * VertexCount; ++Index)
					if (!std::isfinite(ReadTileValue<float>(Data, Index)))
						return false;

				return true;
			};

		if (!AllFinite(Vertices, Header.vertCount) ||
			!AllFinite(DetailVertices, Header.detailVertCount))
		{
			return false;
		}

		for (int Index = 0; Index < Header.polyCount; ++Index)
		{
			const auto Poly = ReadTileValue<dtPoly>(Polys, Index);
			if (Poly.getType() != DT_POLYTYPE_GROUND ||
				Poly.vertCount < 3 || Poly.vertCount > DT_VERTS_PER_POLYGON)
			{
				return false;
			}

			for (int Edge = 0; Edge < Poly.vertCount; ++Edge)
			{
				const unsigned short Neighbor = Poly.neis[Edge];
				const bool bValidNeighbor = (Neighbor & DT_EXT_LINK)
					? (Neighbor & 0x7fff) <= 7
					: Neighbor <= Header.polyCount;

				if (Poly.verts[Edge] >= Header.vertCount || !bValidNeighbor)
					return false;
			}

			const auto Detail = ReadTileValue<dtPolyDetail>(DetailMeshes, Index);
			if (static_cast<int64>(Detail.vertBase) + Detail.vertCount > Header.detailVertCount ||
				static_cast<int64>(Detail.triBase) + Detail.triCount > Header.detailTriCount ||
				Detail.triCount == 0)
			{
				return false;
			}

			const int LocalVertexCount = Poly.vertCount + Detail.vertCount;
			for (int TriIndex = 0; TriIndex < Detail.triCount; ++TriIndex)
			{
				const uint8* Tri = DetailTriangles + 4LL * (Detail.triBase + TriIndex);
				if (Tri[0] >= LocalVertexCount ||
					Tri[1] >= LocalVertexCount ||
					Tri[2] >= LocalVertexCount)
				{
					return false;
				}
			}
		}

		for (int Index = 0; Index < Header.bvNodeCount; ++Index)
		{
			const auto Node = ReadTileValue<dtBVNode>(BVNodes, Index);
			if (Node.i >= Header.polyCount ||
				(Node.i < 0 && -static_cast<int64>(Node.i) > Header.bvNodeCount - Index))
			{
				return false;
			}
		}

		return true;
	}

	bool ValidateBakeSettings(const FNavMeshBake& Bake)
	{
		const auto& Settings = Bake.Settings;
		const auto& Agent = Bake.Agent;
		const float Side = Settings.TileSizeCells * Settings.CellSize;

		return std::isfinite(Bake.Origin.X) &&
			std::isfinite(Bake.Origin.Y) && std::isfinite(Bake.Origin.Z) &&
			Settings.TileSizeCells > 0 && Settings.TileSizeCells <= 2048 &&
			std::isfinite(Settings.CellSize) && Settings.CellSize > 0.0f &&
			std::isfinite(Settings.CellHeight) && Settings.CellHeight > 0.0f &&
			std::isfinite(Side) && Side > 0.0f &&
			std::isfinite(Agent.AgentRadius) && Agent.AgentRadius >= 0.0f &&
			std::isfinite(Agent.AgentHeight) && Agent.AgentHeight > 0.0f &&
			std::isfinite(Agent.MaxStepHeight) && Agent.MaxStepHeight >= 0.0f &&
			Agent.WalkbleFloorAngle >= 0.0f && Agent.WalkbleFloorAngle < 90.0f;
	}

	bool SerializeBake(FStructuredArchive::FRecord Record, FNavMeshBake& Bake, int32 Version)
	{
		const bool bLoading = Record.GetUnderlyingArchive().IsLoading();
		auto& Settings = Bake.Settings;
		auto& Agent = Bake.Agent;

		const auto Field = [&Record](const char* Name, auto& Value)
			{
				if (auto Slot = Record.TryEnterField(Name, true))
				{
					Slot.GetValue() << Value;
					return true;
				}
				return false;
			};

		if (!Field("OriginX", Bake.Origin.X) ||
			!Field("OriginY", Bake.Origin.Y) ||
			!Field("OriginZ", Bake.Origin.Z) ||
			!Field("CellSize", Settings.CellSize) ||
			!Field("CellHeight", Settings.CellHeight) ||
			!Field("TileSizeCells", Settings.TileSizeCells) ||
			!Field("AgentRadius", Agent.AgentRadius) ||
			!Field("AgentHeight", Agent.AgentHeight) ||
			!Field("WalkableFloorAngle", Agent.WalkbleFloorAngle) ||
			!Field("MaxStepHeight", Agent.MaxStepHeight))
		{
			return false;
		}

		if (Version >= CurrentNavMeshDataVersion &&
			(!Field("AreaInputSignature", Bake.AreaInputSignature) || Bake.AreaInputSignature.size() != 16 ||
			 Bake.AreaInputSignature.find_first_not_of("0123456789ABCDEF") != FString::npos))
			return false;

		int32 Count = bLoading ? 0 : Bake.Tiles.Num();
		auto Tiles = Record.EnterArray("Tiles", Count);
		if (Count <= 0 || Count > MaxBakedTiles)
			return false;

		if (bLoading)
			Bake.Tiles.Reserve(Count);

		bool bValid = true;
		for (int32 Index = 0; Index < Count; ++Index)
		{
			FString Encoded = bLoading ? FString{} : EncodeTile(Bake.Tiles[Index]);
			Tiles.EnterElement() << Encoded;

			if (bLoading)
			{
				TArray<uint8> Bytes;
				if (DecodeTile(Encoded, Bytes))
					Bake.Tiles.Add(std::move(Bytes));
				else
					bValid = false;
			}
		}

		return bValid;
	}

	void BuildDebugGeometry(const dtMeshTile& Tile, FNavMeshDebugGeometry& Out)
	{
		const auto ToWorld = [](const float* P)
			{
				return Navigation::FromRecast(FVector(P[0], P[1], P[2]));
			};

		for (int PolyIndex = 0; PolyIndex < Tile.header->detailMeshCount; ++PolyIndex)
		{
			const dtPoly& Poly = Tile.polys[PolyIndex];
			static_assert(DT_MAX_AREAS == 64);
			++Out.AreaPolygonCounts[Poly.getArea()];

			const dtPolyDetail& Detail = Tile.detailMeshes[PolyIndex];

			for (int TriIndex = 0; TriIndex < Detail.triCount; ++TriIndex)
			{
				Out.FaceAreas.Add(Poly.getArea());
				const unsigned char* Tri = Tile.detailTris + 4 * (Detail.triBase + TriIndex);
				const float* Positions[3];

				for (int Corner = 0; Corner < 3; ++Corner)
				{
					const int Index = Tri[Corner];
					Positions[Corner] = Index < Poly.vertCount
						? Tile.verts + 3 * Poly.verts[Index]
						: Tile.detailVerts + 3 * (Detail.vertBase + Index - Poly.vertCount);

					Out.FaceVertices.Add(ToWorld(Positions[Corner]));
				}

				for (int Edge = 0; Edge < 3; ++Edge)
				{
					if (!(dtGetDetailTriEdgeFlags(Tri[3], Edge) & DT_DETAIL_EDGE_BOUNDARY))
						continue;

					const float* A = Positions[Edge];
					const float* B = Positions[(Edge + 1) % 3];

					for (int Side = 0; Side < Poly.vertCount; ++Side)
					{
						const unsigned short Neighbor = Poly.neis[Side];
						if (Neighbor != 0 && (Neighbor & DT_EXT_LINK) == 0)
							continue;

						if ((Neighbor & DT_EXT_LINK) != 0)
						{
							bool bHasLink = false;
							for (unsigned int LinkIndex = Poly.firstLink;
								LinkIndex != DT_NULL_LINK;
								LinkIndex = Tile.links[LinkIndex].next)
							{
								const dtLink& Link = Tile.links[LinkIndex];
								if (Link.edge == Side && Link.ref != 0)
								{
									bHasLink = true;
									break;
								}
							}

							if (bHasLink)
								continue;
						}

						const float* Start = Tile.verts + 3 * Poly.verts[Side];
						const float* End = Tile.verts + 3 * Poly.verts[(Side + 1) % Poly.vertCount];

						constexpr float EdgeToleranceSquared = 1e-6f;
						float T = 0.0f;
						if (dtDistancePtSegSqr2D(A, Start, End, T) <= EdgeToleranceSquared &&
							dtDistancePtSegSqr2D(B, Start, End, T) <= EdgeToleranceSquared)
						{
							Out.BoundaryVertices.Add(ToWorld(A));
							Out.BoundaryVertices.Add(ToWorld(B));
							break;
						}
					}
				}
			}
		}
	}
}

struct FNavMeshData
{
	FNavMeshBake Bake;
	FNavMeshDebugGeometry Debug;

	std::unique_ptr<dtNavMesh, decltype(&dtFreeNavMesh)>
		Mesh{ nullptr, &dtFreeNavMesh };

	// 멤버는 역순으로 파괴되므로 Query가 Mesh보다 먼저 해제된다.
	std::unique_ptr<dtNavMeshQuery, decltype(&dtFreeNavMeshQuery)>
		Query{ nullptr, &dtFreeNavMeshQuery };
};

ARecastNavMesh::ARecastNavMesh() = default;
ARecastNavMesh::~ARecastNavMesh() = default;

void ARecastNavMesh::Serialize(FStructuredArchive::FRecord Record)
{
	Super::Serialize(Record);

	const bool bLoading = Record.GetUnderlyingArchive().IsLoading();
	const bool bWrite = !bLoading && RecastNavMeshImpl &&
		!RecastNavMeshImpl->Bake.Tiles.IsEmpty();

	int32 Version = bWrite ? (RecastNavMeshImpl->Bake.AreaInputSignature.empty()
		? PresetNavMeshDataVersion : CurrentNavMeshDataVersion) : 0;
	if (auto Field = Record.TryEnterField("NavMeshDataVersion", bWrite))
		Field.GetValue() << Version;

	if (bLoading)
	{
		RecastNavMeshImpl.reset();
		PresetId = {};
		bLegacyBake = Version == 2;
		bHasStoredBake = Version != 0;
	}

	if (Version == 0)
		return;

	if (Version >= PresetNavMeshDataVersion)
	{
		FString IdString = bLoading ? FString{} : PresetId.ToString();
		auto IdField = Record.TryEnterField("NavMeshPresetId", bWrite);
		if (IdField)
			IdField.GetValue() << IdString;
		if (bLoading && (!IdField || !FNavAgentPreset::ParseId(IdString, PresetId) || !PresetId.IsValid()))
		{
			KRS_LOG(Warning, "Navigation: invalid preset ID on {}", GetName());
			return;
		}
	}

	if (Version != 2 && Version != PresetNavMeshDataVersion && Version != CurrentNavMeshDataVersion)
	{
		KRS_LOG(Warning, "Navigation: bake version {} on {} requires a rebuild",
			Version, GetName());
		return;
	}

	auto Payload = Record.TryEnterField("NavMeshTiledData", bWrite);
	if (!Payload)
	{
		KRS_LOG(Warning, "Navigation: missing tiled bake on {}", GetName());
		return;
	}

	if (!bLoading)
	{
		SerializeBake(Payload.GetValue().EnterRecord(), RecastNavMeshImpl->Bake, Version);
		return;
	}

	auto Data = MakeUnique<FNavMeshData>();
	if (!SerializeBake(Payload.GetValue().EnterRecord(), Data->Bake, Version))
	{
		KRS_LOG(Warning, "Navigation: invalid tiled bake on {}", GetName());
		return;
	}

	// 기존 씬 로드·PIE 복제 훅에서 런타임 Detour를 생성합니다.
	RecastNavMeshImpl = std::move(Data);
}

TUniquePtr<FNavMeshData> ARecastNavMesh::CreateNavMeshData(FNavMeshBake Bake)
{
	if (!ValidateBakeSettings(Bake) ||
		Bake.Tiles.IsEmpty() || Bake.Tiles.Num() > MaxBakedTiles)
	{
		return nullptr;
	}

	const float Side = Bake.Settings.TileSizeCells * Bake.Settings.CellSize;
	const double Tolerance = Bake.Settings.CellSize * 0.25;
	int32 MaxPolys = 0;
	std::unordered_set<uint64> Coordinates;
	Coordinates.reserve(Bake.Tiles.Num());

	for (const TArray<uint8>& Bytes : Bake.Tiles)
	{
		if (!ValidateTile(Bytes))
		{
			KRS_LOG(Warning, "Navigation: rejected invalid Detour tile");
			return nullptr;
		}

		const auto Header = ReadTileValue<dtMeshHeader>(Bytes.GetData());
		const uint64 Key =
			(static_cast<uint64>(static_cast<uint32>(Header.x)) << 32) |
			static_cast<uint32>(Header.y);

		const double X = Bake.Origin.X + Header.x * double(Side);
		const double Z = Bake.Origin.Z + Header.y * double(Side);
		if (std::abs(Header.bmin[0] - X) > Tolerance ||
			std::abs(Header.bmin[2] - Z) > Tolerance ||
			std::abs(Header.bmax[0] - (X + Side)) > Tolerance ||
			std::abs(Header.bmax[2] - (Z + Side)) > Tolerance ||
			!Coordinates.insert(Key).second)
		{
			KRS_LOG(Warning, "Navigation: invalid or duplicate tile ({}, {})",
				Header.x, Header.y);
			return nullptr;
		}

		MaxPolys = std::max(MaxPolys, Header.polyCount);
	}

	auto Data = MakeUnique<FNavMeshData>();
	Data->Mesh.reset(dtAllocNavMesh());
	Data->Query.reset(dtAllocNavMeshQuery());
	if (!Data->Mesh || !Data->Query)
		return nullptr;

	dtNavMeshParams Params{};
	Params.orig[0] = Bake.Origin.X;
	Params.orig[1] = Bake.Origin.Y;
	Params.orig[2] = Bake.Origin.Z;
	Params.tileWidth = Side;
	Params.tileHeight = Side;
	Params.maxTiles = Bake.Tiles.Num();
	Params.maxPolys = MaxPolys;

	if (dtStatusFailed(Data->Mesh->init(&Params)))
		return nullptr;

	for (const TArray<uint8>& Bytes : Bake.Tiles)
	{
		std::unique_ptr<uint8, decltype(&dtFree)> RuntimeBytes(
			static_cast<uint8*>(dtAlloc(Bytes.Num(), DT_ALLOC_PERM)), &dtFree);
		if (!RuntimeBytes)
			return nullptr;

		std::memcpy(RuntimeBytes.get(), Bytes.GetData(), Bytes.Num());
		if (dtStatusFailed(Data->Mesh->addTile(
			RuntimeBytes.get(), Bytes.Num(), DT_TILE_FREE_DATA, 0, nullptr)))
		{
			const auto Header = ReadTileValue<dtMeshHeader>(Bytes.GetData());
			KRS_LOG(Warning, "Navigation: Detour rejected tile ({}, {})",
				Header.x, Header.y);
			return nullptr;
		}
		RuntimeBytes.release();
	}

	if (dtStatusFailed(Data->Query->init(Data->Mesh.get(), 2048)))
		return nullptr;

	const dtNavMesh& Mesh = *Data->Mesh;
	for (int Index = 0; Index < Mesh.getMaxTiles(); ++Index)
	{
		const dtMeshTile* Tile = Mesh.getTile(Index);
		if (Tile && Tile->header)
			BuildDebugGeometry(*Tile, Data->Debug);
	}

	if (Data->Debug.FaceVertices.IsEmpty())
		return nullptr;

	KRS_LOG(Info, "Navigation: registered {} tiles, max {} polygons per tile",
		Bake.Tiles.Num(), MaxPolys);

	Data->Bake = std::move(Bake);
	return Data;
}

ARecastNavMesh* ARecastNavMesh::InstallBakedNavMesh(
	UWorld& World, ARecastNavMesh* ExistingNavMesh, const FGuid& PresetId, FNavMeshBake Bake)
{
	auto Data = CreateNavMeshData(std::move(Bake));
	if (!Data)
		return nullptr;

	ARecastNavMesh* NavMesh = ExistingNavMesh;
	if (!NavMesh)
		NavMesh = World.SpawnActor<ARecastNavMesh>(FName(("RecastNavMesh-" + PresetId.ToString()).c_str()));

	if (NavMesh)
	{
		NavMesh->PresetId = PresetId;
		NavMesh->bHasStoredBake = true;
		NavMesh->bLegacyBake = false;
		NavMesh->RecastNavMeshImpl = std::move(Data);
	}

	return NavMesh;
}

bool ARecastNavMesh::InitializeFromStoredBake()
{
	if (!RecastNavMeshImpl || RecastNavMeshImpl->Bake.Tiles.IsEmpty())
		return false;

	if (RecastNavMeshImpl->Query)
		return true;

	auto Data = CreateNavMeshData(std::move(RecastNavMeshImpl->Bake));
	RecastNavMeshImpl = std::move(Data);
	return RecastNavMeshImpl != nullptr;
}

const FNavMeshBake* ARecastNavMesh::GetBake() const
{
	return RecastNavMeshImpl ? &RecastNavMeshImpl->Bake : nullptr;
}

void ARecastNavMesh::SetAreaInputSignature(const FString& Signature)
{
	if (RecastNavMeshImpl)
		RecastNavMeshImpl->Bake.AreaInputSignature = Signature;
}

void ARecastNavMesh::ClearNavMeshData()
{
	RecastNavMeshImpl.reset();
	bHasStoredBake = false;
	bLegacyBake = false;
}

const FNavMeshDebugGeometry* ARecastNavMesh::GetDebugGeometry() const
{
	return GetNavMeshQuery() ? &RecastNavMeshImpl->Debug : nullptr;
}

const dtNavMeshQuery* ARecastNavMesh::GetNavMeshQuery() const
{
	return RecastNavMeshImpl ? RecastNavMeshImpl->Query.get() : nullptr;
}
