#pragma once

#include "Containers/Array.h"
#include "Core/Types.h"
#include "Math/Vector.h"
#include "Render/RenderEnums.h"

class FVertexBuffer;
struct rcHeightfield;
struct rcCompactHeightfield;
struct rcContourSet;
struct rcPolyMesh;
namespace Navigation { class FNavAreaRegistry; }

struct FNavMeshBuildDebugOverlay
{
	FNavMeshBuildDebugOverlay();
	~FNavMeshBuildDebugOverlay();

	TUniquePtr<FVertexBuffer> Faces;
	TUniquePtr<FVertexBuffer> Lines;
	uint32 FaceVertexCount = 0;
	uint32 LineVertexCount = 0;
};

class FNavMeshBuildDebugData
{
public:
	void CaptureBeforeFilter(const rcHeightfield& Field, int32 BorderSize);
	void CaptureFiltered(const rcHeightfield& Field);
	void CaptureCompact(const rcCompactHeightfield& Field, bool bHasRegions);
	void CaptureContours(const rcContourSet& Contours);
	void CapturePolygonMesh(const rcPolyMesh& Polys);

	bool HasStage(ENavMeshDrawMode Mode) const;
	bool IsVoxelPreviewLimited() const;
	const FNavMeshBuildDebugOverlay& GetOverlay(ENavMeshDrawMode Mode,
		const Navigation::FNavAreaRegistry* Areas, uint64 PaletteRevision);
	TUniquePtr<FNavMeshBuildDebugData> CloneForWorld() const;

private:
	struct FGrid
	{
		FVector RecastOrigin;
		float CellSize = 0.0f;
		float CellHeight = 0.0f;
	};

	struct FRasterSpan
	{
		uint16 X;
		uint16 Z;
		uint16 Bottom;
		uint16 Top;
		bool bWalkableBeforeFilter;
		bool bWalkableAfterFilter;
	};

	struct FRasterRun
	{
		FRasterSpan Span;
		uint16 LengthX;
	};

	struct FCompactRun
	{
		uint16 StartX;
		uint16 Z;
		uint16 LengthX;
		uint16 Floor;
		uint16 Region;
		uint8 RecastArea;
	};

	struct FContour
	{
		TArray<FVector> Raw;
		TArray<FVector> Simplified;
	};

	struct FPolygon
	{
		int32 FirstIndex;
		int32 VertexCount;
		uint16 Region;
		uint8 RecastArea;
	};

	void MarkCaptured(ENavMeshDrawMode Mode);

	FGrid RasterGrid;
	FGrid CompactGrid;
	int32 TileBorderSize = 0;
	TArray<uint32> RasterWalkabilityBeforeFilter;
	TArray<FRasterSpan> RasterSingletons;
	TArray<FRasterRun> RasterRuns;
	TArray<FCompactRun> CompactRuns;
	TArray<FContour> Contours;
	TArray<FVector> PolygonVertices;
	TArray<uint16> PolygonIndices;
	TArray<FPolygon> Polygons;

	uint32 CapturedStages = 0;
	bool bVoxelCaptureTruncated = false;

	ENavMeshDrawMode CachedMode = ENavMeshDrawMode::FinalNavMesh;
	uint64 CachedPaletteRevision = 0;
	TUniquePtr<FNavMeshBuildDebugOverlay> CachedOverlay;
};

struct FNavMeshTileBuildDebug
{
	int32 TileX;
	int32 TileY;
	TUniquePtr<FNavMeshBuildDebugData> Data;
};

class FNavMeshBuildDebugCapture
{
public:
	static constexpr int32 MaxCapturedTiles = 16;

	bool CanCaptureTile() const { return Tiles.Num() < MaxCapturedTiles; }
	void RecordTile(int32 TileX, int32 TileY, TUniquePtr<FNavMeshBuildDebugData> Data);
	bool HasStage(ENavMeshDrawMode Mode) const;
	bool IsVoxelPreviewLimited() const;
	TUniquePtr<FNavMeshBuildDebugCapture> CloneForWorld() const;

	const TArray<FNavMeshTileBuildDebug>& GetTiles() const { return Tiles; }
	int32 GetTilesWithGeometry() const { return TilesWithGeometry; }
	void FinishTileScan() { bFinishedTileScan = true; }
	bool HasFinishedTileScan() const { return bFinishedTileScan; }

private:
	TArray<FNavMeshTileBuildDebug> Tiles;
	int32 TilesWithGeometry = 0;
	bool bFinishedTileScan = false;
};
