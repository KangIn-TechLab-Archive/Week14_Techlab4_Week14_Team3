#pragma once

#include "Core/Types.h"
#include "Containers/Array.h"
#include "Math/Box.h"
#include "Math/Frustum.h"
#include "Math/IntPoint.h"
#include "Math/Matrix.h"

inline constexpr int32 LandscapeCDLODMaxLevels = 16;

struct FLandscapeCDLODNode
{
	uint16 OriginX = 0;
	uint16 OriginY = 0;
	uint16 Level = 0;
	uint16 Pad = 0;
};
static_assert(sizeof(FLandscapeCDLODNode) == 8);

struct FLandscapeCDLODSelectParams
{
	FMatrix LocalToWorld;
	FVector CameraPosition;
	const FFrustumPlanes* Frustum = nullptr;
	const float* Ranges = nullptr;
	int32 GridQuads = 0;
};

class FLandscapeCDLODQuadTree
{
public:
	void Build(const TArray<uint16>& Heights, int32 InSizeX, int32 InSizeY, int32 InLeafQuads, const TArray<uint8>* LeafOccupancy = nullptr);

	int32 GetNumLevels() const { return Levels.Num(); }
	int32 GetLeafQuads() const { return LeafQuads; }
	FIntPoint GetSize() const { return { SizeX, SizeY }; }
	int32 GetNodeQuads(int32 Level) const { return LeafQuads << Level; }

	bool GetNodeBox(int32 Level, int32 NX, int32 NY, FBox& OutBox) const;
	void ComputeRanges(const FMatrix& LocalToWorld, float LOD0Range, TArray<float>& OutRanges) const;

	void Select(const FLandscapeCDLODSelectParams& Params, TArray<FLandscapeCDLODNode>& OutNodes) const;

private:
	struct FLevel
	{
		int32 NumX = 0;
		int32 NumY = 0;
		TArray<float> MinZ;
		TArray<float> MaxZ;
		TArray<uint8> Occupancy; // 0: 컴포넌트 없음, 1: 일부만 있음, 2: 전부 있음
	};

	bool SelectNode(const FLandscapeCDLODSelectParams& Params, int32 Level, int32 NX, int32 NY, uint32 PlaneMask, TArray<FLandscapeCDLODNode>& OutNodes) const;

	void AddQuadrants(const FLandscapeCDLODSelectParams& Params, int32 Level, int32 NX, int32 NY, uint32 Mask, uint32 PlaneMask, TArray<FLandscapeCDLODNode>& OutNodes) const;

	uint8 GetOccupancy(int32 Level, int32 NX, int32 NY) const;

	TArray<FLevel> Levels;
	int32 SizeX = 0;
	int32 SizeY = 0;
	int32 LeafQuads = 0;
};
