#pragma once

#include "Core/Types.h"
#include "Math/Matrix.h"
#include "Math/IntPoint.h"
#include "Engine/PrimitiveSceneProxy.h"
#include "Render/VertexFactory.h"

class FVertexBuffer;
class FConstantBuffer;
class FLandscapeSharedBuffers;
class UMaterialInterface;
class ULandscapeCDLODComponent;

struct FLandscapeCDLODNode
{
	uint16 OriginX = 0; // 노드 시작 텍셀 (컴포넌트 로컬 = 하이트맵 텍셀 공간)
	uint16 OriginY = 0;
	uint16 Level = 0;
	uint16 Pad = 0;
};
static_assert(sizeof(FLandscapeCDLODNode) == 8);

struct FLandscapeCDLODParams
{
	FMatrix LocalToWorld;
	FMatrix NormalMatrix;
	float Flags[4]{};          // x: bReceiveShadow
	int32 HeightmapSize[4]{};  // xy: 하이트맵 텍셀 수
	float GridParams[4]{};     // x: 그리드 쿼드 수, y: ComponentSizeQuads
};
static_assert(sizeof(FLandscapeCDLODParams) % 16 == 0);

class FLandscapeCDLODSceneProxy : public FPrimitiveSceneProxy
{
public:
	explicit FLandscapeCDLODSceneProxy(ULandscapeCDLODComponent* InComponent);
	~FLandscapeCDLODSceneProxy() override;

	void UpdateRenderState() override;
	bool HasStaticRelevance() const override { return false; }
	bool HasDynamicRelevance() const override { return true; }
	void GetDynamicMeshElements(const FViewContext& View, FMeshElementCollector& Collector, uint32 LODIndex = 0) const override;

private:
	TSharedPtr<FLandscapeSharedBuffers> SharedBuffers;
	TUniquePtr<FVertexBuffer> NodeBuffer;
	TUniquePtr<FConstantBuffer> ParamsBuffer;
	FLandscapeCDLODVertexFactory VertexFactory;
	UMaterialInterface* Material = nullptr;

	int32 GridQuads = 0;
	int32 ComponentSizeQuads = 0;
	FIntPoint HeightmapSize{ 0, 0 };
	uint32 NumNodes = 0;
};
