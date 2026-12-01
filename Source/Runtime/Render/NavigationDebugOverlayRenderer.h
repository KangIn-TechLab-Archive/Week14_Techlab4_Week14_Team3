#pragma once

#include "Containers/Array.h"
#include "Render/Buffer.h"
#include "Render/PipelineState.h"
#include "Render/ScreenSpaceLineTypes.h"
#include "Render/Vertex.h"

class FLineBatcher;
struct FNavMeshBuildDebugOverlay;
struct FNavMeshDebugGeometry;
struct FNavPathDebugData;
namespace Navigation { class FNavAreaRegistry; }

class FNavigationDebugOverlayRenderer
{
public:
	void Init();

	void DrawNavigation(const FNavMeshDebugGeometry& Geometry, const FMatrix& ViewProjection,
		const FVector4& Color, bool bDrawFaces, float HeightOffset,
		const Navigation::FNavAreaRegistry* AreaColors = nullptr);
	void DrawNavigationBuildDebug(const FNavMeshBuildDebugOverlay& Overlay, const FMatrix& ViewProjection);
	void DrawNavigationPath(const FNavPathDebugData& Debug, const FMatrix& ViewProjection,
		uint32 ViewportWidth, uint32 ViewportHeight, float PathWidthPx, FLineBatcher* LineBatcher);

private:
	void DrawMeshBuffer(FVertexBuffer* Buffer, uint32 VertexCount, EPrimitiveTopology Topology) const;
	bool DrawThickPath(const TArray<FVector>& Points, const FMatrix& ViewProjection,
		uint32 ViewportWidth, uint32 ViewportHeight, float PathWidthPx);

	FPipelineState MeshPipelineState;
	TUniquePtr<FConstantBuffer> MeshConstants;
	TUniquePtr<FVertexBuffer> MeshBuffer;
	TArray<FLineBatchVertex> MeshVertices;

	FPipelineState PathPipelineState;
	TUniquePtr<FConstantBuffer> PathConstants;
	TUniquePtr<FVertexBuffer> PathBuffer;
	TArray<FScreenSpaceLineVertex> PathVertices;
};
