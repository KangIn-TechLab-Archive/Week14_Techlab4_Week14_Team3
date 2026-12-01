#pragma once

#include "Core/Types.h"
#include "Containers/Array.h"
#include "Math/Box.h"
#include "Engine/PrimitiveSceneProxy.h"
#include "Render/VertexFactory.h"
#include <vector>

class FVertexBuffer;
class FIndexBuffer;
class FConstantBuffer;
class FStructuredBuffer;
class ALandscapeProxy;
class UTexture2D;
class UMaterialInterface;
class ULandscapeComponent;
struct FWeightmapLayerAllocationInfo;
class FLandscapeSceneProxy;
enum class ELandscapeLODMethod : uint8;

namespace LandscapeRender
{
	// 전체 높이 배열을 R16_UNorm 텍스처로 올린다.
	UTexture2D* CreateHeightmapTexture(const TArray<uint16>& Heights, int32 SizeX, int32 SizeY);

	// 같은 배열에서 노멀 XY를 R8G8_UNorm 텍스처로 올린다.
	UTexture2D* CreateNormalMapTexture(const TArray<uint16>& Heights, int32 SizeX, int32 SizeY);

	// 전체 높이 배열 중 정점 사각형 [Min, Max]만 하이트맵·노멀맵 텍스처에 다시 올린다 (스컬프트). 범위는 텍스처 안으로 자른다
	void UpdateHeightmapRegion(UTexture2D* Heightmap, UTexture2D* NormalMap, const TArray<uint16>& Heights, int32 SizeX, int32 SizeY, FIntPoint Min, FIntPoint Max);

	struct FSplatAutoSettings
	{
		float HeightLow = 0.3f;
		float HeightHigh = 0.7f;
		float BlendWidth = 0.05f;
		float SlopeStartDeg = 30.0f;
		float SlopeFullDeg = 45.0f;
	};

	void BuildAutoSplatWeights(const TArray<uint16>& Heights, int32 SizeX, int32 SizeY, const FSplatAutoSettings& Settings, TArray<uint8>& OutWeights);

	bool LoadSplatWeightsFromImage(const FString& Path, int32 SizeX, int32 SizeY, TArray<uint8>& OutWeights, FString& OutError);

	// 레이어 하나의 흑백 이미지(R 채널) → 정점 SizeX × SizeY 가중치 (크기가 다르면 쌍선형 리샘플)
	bool LoadLayerWeightsFromImage(const FString& Path, int32 SizeX, int32 SizeY, TArray<uint8>& OutWeights, FString& OutError);

	// 전체 지형 RGBA 가중치(SizeX × SizeY)에서 한 섹션의 채널 하나를 정점 Size²개 배열로 꺼낸다 (Auto/PNG → 레이어별 CPU 원본)
	void ExtractSectionChannel(const TArray<uint8>& GridWeights, int32 SizeX, int32 SizeY, int32 BaseX, int32 BaseY, int32 Size, int32 Channel, TArray<uint8>& OutWeights);

	// RGBA8 픽셀(정점 Size²개) → 웨이트맵 텍스처 1장
	UTexture2D* CreateWeightmapTexture(const std::vector<uint8>& Pixels, int32 Size);
	// RGBA8 픽셀(SizeX × SizeY) → 웨이트맵 텍스처 1장 (CDLOD 전체 웨이트맵)
	UTexture2D* CreateWeightmapTexture(const std::vector<uint8>& Pixels, int32 SizeX, int32 SizeY);

	// 웨이트맵 채널 할당 + 머티리얼 그래프 레이어 이름(슬롯 순서) → 슬롯별 채널 마스크와 채널별 디버그 색 (UE LayerMask_<이름>, LayerUsageDebugColor)
	// 섹션 프록시(컴포넌트 할당)와 CDLOD 프록시(랜드스케이프 전체 할당)가 같이 쓴다. 출력은 먼저 0으로 비운다
	void BuildLayerMasks(const TArray<FWeightmapLayerAllocationInfo>& Allocations, const UMaterialInterface* Material,
		float (&OutMasks0)[LandscapeMaxGraphLayers][4], float (&OutMasks1)[LandscapeMaxGraphLayers][4],
		float (&OutChannelDebugColors)[LandscapeMaxComponentLayers][4]);
}

struct FLandscapeVertex
{
	uint8 X;
	uint8 Y;
	uint8 LOD;
	uint8 Pad;
};
static_assert(sizeof(FLandscapeVertex) == 4);

// 랜드스케이프 전체에 공통인 셰이더 파라미터 (b6). 섹션마다 다른 값은 FLandscapeSectionGPUData(t24)에 있다.
// 모든 섹션이 같은 상수 버퍼·텍스처·버텍스 팩토리를 쓰므로 섹션 드로우들이 LOD별로 인스턴싱된다
struct FLandscapeShaderParams
{
	float SectionSizeQuads = 64.0f;  // HLSL LandscapeGlobalParams.x
	float SubsectionSizeVerts = 65.0f; // HLSL LandscapeGlobalParams.y
	float SelectionOverride = 0.0f;  // HLSL LandscapeGlobalParams.z. 0: GPUScene에서 섹션을 찾는다, n > 0: 슬롯 n-1 (선택 외곽선 전용 사본)
	float DebugLODColor = 0.0f;      // HLSL LandscapeGlobalParams.w
	int32 HeightmapSizeX = 1;        // HLSL LandscapeGlobalFlags.x. 전체 하이트맵·웨이트맵 텍셀 수
	int32 HeightmapSizeY = 1;        // HLSL LandscapeGlobalFlags.y
	int32 DebugSplat = 0;            // HLSL LandscapeGlobalFlags.z
	int32 NumWeightmaps = 0;         // HLSL LandscapeGlobalFlags.w. 전체 웨이트맵 텍스처 수 (0~2)
	float LayerTileSize = 8.0f;      // HLSL LandscapeGlobalLayerParams.x (쿼드 단위)
	float GeomorphEnabled = 0.0f;    // HLSL LandscapeGlobalLayerParams.y. 1: 이웃 경계 띠에서 LOD를 모핑(Geomorph), 0: 정수 LOD만(Discrete/None)
	float LayerParamsPad[2]{};
	float LayerMapping[4]{ 1.0f, 0.0f, 0.0f, 0.0f }; // HLSL LandscapeLayerMapping. x: cos, y: sin, z: PanU, w: PanV
	// 머티리얼 그래프 레이어 슬롯(이름 순서)마다 어느 웨이트맵의 어느 채널인지: 가중치 = dot(W0, Mask0[슬롯]) + dot(W1, Mask1[슬롯])
	// UE LayerMask_<이름> 파라미터. 랜드스케이프 전체 웨이트맵의 채널 할당 기준이고, 칠해지지 않은 레이어는 0
	float LayerMasks0[LandscapeMaxGraphLayers][4]{};
	float LayerMasks1[LandscapeMaxGraphLayers][4]{};
	// 웨이트맵 채널(텍스처*4+채널)마다 레이어 디버그 색 (UE LayerUsageDebugColor)
	float ChannelDebugColors[LandscapeMaxComponentLayers][4]{};
};
static_assert(sizeof(FLandscapeShaderParams) % 16 == 0);

// 섹션 하나의 데이터 (HLSL FLandscapeSectionData, StructuredBuffer t24). 셰이더는 InstanceId → PrimitiveId → GPUScene Flags.w(슬롯)로 찾는다
struct FLandscapeSectionGPUData
{
	int32 HeightmapOffsetX = 0;  // 전체 하이트맵 안에서 이 섹션의 시작 텍셀
	int32 HeightmapOffsetY = 0;
	float SectionBaseX = 0.0f;   // 랜드스케이프 안에서 이 섹션의 시작 쿼드 (레이어 타일링 좌표)
	float SectionBaseY = 0.0f;
	float SectionLOD = 0.0f;     // 뷰마다 바뀐다. 소수 LOD (이웃 차이 ≤1로 보정됨)
	float LODPad[3]{};
	float NeighborLODs[4]{};     // -X, +X, -Y, +Y 이웃 섹션 LOD (이웃이 없으면 자기 LOD)
};
static_assert(sizeof(FLandscapeSectionGPUData) == 48);

class FLandscapeRenderSystem;

// 랜드스케이프 하나의 모든 섹션이 공유하는 버텍스 팩토리. 바인드 직전에 바뀐 섹션 데이터를 GPU에 올리고 t24에 묶는다
class FLandscapeSectionVertexFactory : public FLandscapeVertexFactory
{
public:
	void SetOwner(const FLandscapeRenderSystem* InOwner) { Owner = InOwner; }
	void Bind() const override;
private:
	const FLandscapeRenderSystem* Owner = nullptr;
};

class FLandscapeSharedBuffers
{
public:
	static TSharedPtr<FLandscapeSharedBuffers> GetOrCreate(int32 SubsectionSizeVerts);

	explicit FLandscapeSharedBuffers(int32 InSubsectionSizeVerts);
	~FLandscapeSharedBuffers();

	int32 GetNumLODs() const { return static_cast<int32>(LODIndexCounts.size()); }
	int32 GetSubsectionSizeVerts() const { return SubsectionSizeVerts; }
	FVertexBuffer* GetVertexBuffer() const { return VertexBuffer.get(); }
	FIndexBuffer* GetIndexBuffer() const { return IndexBuffer.get(); }
	uint32 GetLODFirstIndex(int32 LOD) const { return LODFirstIndices[LOD]; }
	uint32 GetLODIndexCount(int32 LOD) const { return LODIndexCounts[LOD]; }
	int32 GetLODVertexOffset(int32 LOD) const { return LODVertexOffsets[LOD]; }

private:
	int32 SubsectionSizeVerts = 0;
	TUniquePtr<FVertexBuffer> VertexBuffer;
	TUniquePtr<FIndexBuffer> IndexBuffer;
	std::vector<uint32> LODFirstIndices;
	std::vector<uint32> LODIndexCounts;
	std::vector<int32> LODVertexOffsets;
};

class FLandscapeRenderSystem
{
public:
	static TSharedPtr<FLandscapeRenderSystem> GetOrCreate(const void* LandscapeKey);

	FLandscapeRenderSystem();
	~FLandscapeRenderSystem();

	// 섹션을 등록하고 섹션 데이터 버퍼의 슬롯을 받는다. 슬롯은 프록시가 사라질 때 UnregisterSection으로 돌려준다
	int32 RegisterSection(FIntPoint SectionKey, const FLandscapeSceneProxy* Proxy);
	void UnregisterSection(FIntPoint SectionKey, const FLandscapeSceneProxy* Proxy, int32 Slot);

	// 공유 버텍스 팩토리·상수 버퍼를 (처음이면 만들고) 랜드스케이프의 현재 텍스처를 가리키게 한다. 섹션 프록시 생성자가 부른다
	void InitSharedResources(const ALandscapeProxy* Landscape, const FLandscapeSharedBuffers& SharedBuffers, int32 SectionSizeQuads);
	// 랜드스케이프 공통 파라미터(b6)를 다시 만든다. bForce가 아니면 머티리얼·전체 웨이트맵 개정 번호가 바뀌었을 때만 (매 프레임 섹션마다 불려도 O(1))
	void RefreshSharedParams(const ALandscapeProxy* Landscape, const UMaterialInterface* Material, bool bForce);
	const FLandscapeVertexFactory* GetVertexFactory() const { return &VertexFactory; }

	// 섹션 데이터 (CPU 사본). 바뀐 값은 다음 버텍스 팩토리 바인드에서 한 번에 올라간다
	void SetSectionStatic(int32 Slot, int32 HeightmapOffsetX, int32 HeightmapOffsetY, float SectionBaseX, float SectionBaseY);
	void SetSectionLODs(int32 Slot, float SectionLOD, const float (&NeighborLODs)[4]);
	float GetSectionLOD(int32 Slot) const;
	// 바뀐 섹션 데이터를 GPU 버퍼에 올린다 (FLandscapeSectionVertexFactory::Bind)
	void FlushSectionData() const;
	const FStructuredBuffer* GetSectionBuffer() const { return SectionBuffer.get(); }
	// 선택 외곽선: 공유 버텍스 팩토리를 묶은 뒤 b6을 "이 슬롯만 그리기" 사본으로 바꾼다 (다음 Bind가 원래 상수 버퍼로 되돌린다)
	void BindSelectionParams(int32 Slot) const;

	// 섹션 LOD 구가 바뀌었다 (트랜스폼·경계 갱신). 다음 UpdateLODs에서 다시 계산한다
	void MarkDirty() { bDirty = true; }

	// 뷰가 바뀌었거나 dirty일 때만 전체 섹션 LOD를 다시 계산한다. 같은 뷰로 다시 불리면 O(1)
	void UpdateLODs(const FViewContext& View);
	// 자기 LOD와 이웃 4방향(-X, +X, -Y, +Y) LOD. 없는 섹션은 Fallback
	void GetSectionLODs(FIntPoint SectionKey, float Fallback, float& OutSelfLOD, float (&OutNeighborLODs)[4]) const;
private:
	void RebuildGrid();
	int32 GridIndex(FIntPoint SectionKey) const;

	// 등록/해제(드묾)는 맵으로 받고, 매 프레임 쓰는 계산·조회는 섹션 좌표 2D 배열로 한다
	TMap<FIntPoint, const FLandscapeSceneProxy*> Sections;
	TArray<const FLandscapeSceneProxy*> GridProxies; // GridSize.X * GridSize.Y, 빈 칸은 nullptr
	TArray<float> GridLODs;                          // 빈 칸은 음수
	FIntPoint GridMin{ 0, 0 };
	FIntPoint GridSize{ 0, 0 };
	bool bGridDirty = true;

	FVector LastCameraPosition = FVector::ZeroVector;
	float LastProjectionScaleSquared = -1.0f;
	bool bDirty = true;
	bool bLastOrthographic = false;

	// ---- 모든 섹션이 공유하는 렌더 리소스 (섹션마다 따로 두면 드로우가 인스턴싱되지 않는다) ----
	FLandscapeSectionVertexFactory VertexFactory;
	TUniquePtr<FConstantBuffer> ParamsBuffer;          // b6, SelectionOverride = 0
	TUniquePtr<FConstantBuffer> SelectionParamsBuffer; // b6 사본, 선택 외곽선 전용
	FLandscapeShaderParams CachedParams{};
	uint64 CachedMaterialRevision = UINT64_MAX;
	uint64 CachedWeightmapRevision = UINT64_MAX;
	bool bSharedResourcesInitialized = false;
	bool bParamsUploaded = false;

	// ---- 섹션 데이터 (t24). 슬롯 = 섹션 프록시 하나 ----
	mutable TUniquePtr<FStructuredBuffer> SectionBuffer;
	TArray<FLandscapeSectionGPUData> SectionData;
	TArray<int32> FreeSlots;
	mutable bool bSectionDataDirty = true;
};

class FLandscapeSceneProxy : public FPrimitiveSceneProxy
{
public:
	explicit FLandscapeSceneProxy(ULandscapeComponent* InComponent);
	~FLandscapeSceneProxy() override;

	void UpdateRenderState() override;
	// UE처럼 LOD별 배치를 등록 때 한 번 만들어 캐시하고(스태틱), 매 프레임은 LOD만 고른다
	bool HasStaticRelevance() const override { return true; }
	bool HasDynamicRelevance() const override { return false; }
	void DrawStaticElements(FStaticPrimitiveDrawInterface* PDI) const override;
	// 섹션 LOD(소수)와 이웃 LOD를 계산해 섹션 데이터 버퍼의 자기 슬롯에 쓰고, 그릴 메시 LOD(정수)를 고른다
	void ComputeViewLOD(const FViewContext& View, uint8& InOutLOD) const override;
	uint32 GetLODTriangleCount(uint32 LODIndex) const override;
	void OnTransformUpdated() override;
	// 셰이더가 섹션 데이터를 찾는 슬롯 번호 (GPUScene Flags.w)
	float GetGPUSceneUserData() const override { return static_cast<float>(SectionSlot); }

	float ComputeFractionalLOD(const FViewContext& View) const;
	void DrawSectionSelection(bool bWireframe) const;
private:
	const ALandscapeProxy* GetLandscape() const;

	TSharedPtr<FLandscapeSharedBuffers> SharedBuffers;
	UMaterialInterface* Material = nullptr;
	int32 SectionSlot = 0;

	ELandscapeLODMethod LODMethod{};
	float LOD0ScreenSizeSq = 0.25f;
	float LOD1ScreenSizeSq = 0.16f;
	float LastLODScreenSizeSq = 0.0f;
	float LogLODDistributionSq = 1.0f;
	int32 LastLODIndex = 3;

	TSharedPtr<FLandscapeRenderSystem> RenderSystem;
	FIntPoint SectionKey{ 0, 0 };
};
