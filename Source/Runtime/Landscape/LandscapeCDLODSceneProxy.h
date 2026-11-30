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
	float CameraPos[4]{};      // xyz: 이 패스의 선택에 쓴 카메라 위치 (모프 거리 기준)
	float Morph[LandscapeCDLODMaxLevels][4]{}; // 레벨별 x: 모프 시작 거리 s_L, y: 1 / (e_L - s_L)

	// ---- 레이어(Splat). 이름은 섹션 경로(FLandscapeShaderParams)와 같은 HLSL 이름으로 나간다 → LandscapeLayerCommon.hlsli를 같이 쓴다 ----
	int32 LayerFlags[4]{};     // x: Splat 디버그 on/off, y: 쓰는 웨이트맵 텍스처 수 (0~2)
	float LayerParams[4]{};    // x: 기본 레이어 타일 크기(쿼드), y: 미사용, zw: 하이트맵 원점 (랜드스케이프 쿼드 좌표)
	float LayerMapping[4]{ 1.0f, 0.0f, 0.0f, 0.0f }; // x: cos, y: sin, z: PanU, w: PanV
	float LayerMasks0[LandscapeMaxGraphLayers][4]{};
	float LayerMasks1[LandscapeMaxGraphLayers][4]{};
	float ChannelDebugColors[LandscapeMaxComponentLayers][4]{};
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
		TUniquePtr<FConstantBuffer> ParamsBuffer;
		FLandscapeCDLODVertexFactory VertexFactory;
		TArray<FLandscapeCDLODNode> Nodes; // 마지막 선택 결과
		FVector LastCameraPosition{ FLT_MAX, FLT_MAX, FLT_MAX };
		bool bValid = false;
	};

	bool IsSelectionFrozen() const;
	void UpdateSelection(const FViewContext& View, const FVector& CameraPosition, FPassData& Pass) const;
	void UpdateRangesIfNeeded() const;
	void BuildMorphTable(const TArray<float>& InRanges, float (&OutMorph)[LandscapeCDLODMaxLevels][4]) const;
	// 액터 설정·전체 웨이트맵 할당·머티리얼 그래프 레이어 이름 → CachedLayerParams. bForce가 아니면 할당·머티리얼 리비전이 바뀌었을 때만 다시 계산한다
	void UpdateLayerParams(bool bForce) const;

	TSharedPtr<const FLandscapeCDLODQuadTree> Tree;
	TSharedPtr<FLandscapeSharedBuffers> SharedBuffers;
	UMaterialInterface* Material = nullptr;
	mutable FPassData Passes[Pass_Count];

	mutable TArray<float> Ranges;
	mutable float Morph[LandscapeCDLODMaxLevels][4]{};
	mutable FMatrix RangesLocalToWorld;
	mutable bool bRangesValid = false;

	// Layer* 필드만 채운 상수. 매 프레임 이것을 복사한 뒤 변환·모프 값을 덮어쓴다
	mutable FLandscapeCDLODParams CachedLayerParams{};
	mutable uint64 CachedWeightmapRevision = UINT64_MAX;
	mutable uint64 CachedMaterialRevision = UINT64_MAX;

	int32 GridQuads = 0;
	int32 ComponentSizeQuads = 0;
	FIntPoint HeightmapSize{ 0, 0 };
	uint32 MaxNodes = 0;
	float LOD0Range = 0.0f;
	float MorphStartRatio = 0.7f;
	bool bDebugLevelColor = false;
};
