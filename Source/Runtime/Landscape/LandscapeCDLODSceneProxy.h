#pragma once

#include "Core/Types.h"
#include "Containers/Array.h"
#include "Math/Matrix.h"
#include "Math/IntPoint.h"
#include "Engine/PrimitiveSceneProxy.h"
#include "Render/VertexFactory.h"
#include "LandscapeCDLODQuadTree.h"
#include <cfloat>

class FVertexBuffer;
class FConstantBuffer;
class FLandscapeSharedBuffers;
class UMaterialInterface;
class ULandscapeCDLODComponent;

struct FLandscapeCDLODParams
{
	FMatrix LocalToWorld;
	FMatrix NormalMatrix;
	float Flags[4]{};          // FPrimitiveSceneData::Flags와 같은 의미. x: bReceiveShadow, y: bReceiveDecal, z: 디버그 본(미사용), w: 레벨 디버그 색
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
	enum EPass : uint8 { Pass_Main, Pass_Shadow, Pass_Count };

	struct FPassData
	{
		TUniquePtr<FVertexBuffer> NodeBuffer;
		FLandscapeCDLODVertexFactory VertexFactory;
		TArray<FLandscapeCDLODNode> Nodes; // 마지막 선택 결과
		FVector LastCameraPosition{ FLT_MAX, FLT_MAX, FLT_MAX };
		bool bValid = false;
	};

	bool IsSelectionFrozen() const;
	void UpdateSelection(const FViewContext& View, FPassData& Pass, bool bCullFrustum) const;
	void LogSelectionStats(const TArray<FLandscapeCDLODNode>& Nodes) const;

	TSharedPtr<const FLandscapeCDLODQuadTree> Tree;
	TSharedPtr<FLandscapeSharedBuffers> SharedBuffers;
	TUniquePtr<FConstantBuffer> ParamsBuffer;
	UMaterialInterface* Material = nullptr;
	mutable FPassData Passes[Pass_Count];
	mutable TArray<float> Ranges;
	mutable uint32 DebugLastNodeCount = UINT32_MAX;

	int32 GridQuads = 0;
	int32 ComponentSizeQuads = 0;
	FIntPoint HeightmapSize{ 0, 0 };
	uint32 MaxNodes = 0;
	float LOD0Range = 0.0f;
	bool bDebugLevelColor = false;
};
