#pragma once

#include "GameFramework/Actor.h"
#include <functional>
#include "Physics/BodyInstance.h"
#include "Core/Misc/Optional.h"
#include "LandscapeComponent.h" // FWeightmapLayerAllocationInfo
#include "LandscapeProxy.generated.h"

struct FRay;

UENUM()
enum class ELandscapeSplatSource : uint8
{
	Auto,
	Texture
};

enum class ELandscapeSculptTool : uint8
{
	Sculpt,  // 올리기 (bInvert면 내리기)
	Smooth,  // 3x3 평균 쪽으로
	Flatten  // 획을 시작한 지점의 높이 쪽으로
};

enum class ELandscapePaintTool : uint8
{
	Paint,
	Smooth,
	Flatten
};

enum class ELandscapeFalloffType : uint8
{
	Smooth,
	Linear,
	Spherical,
	Tip
};

class ULandscapeHeightfieldCollisionComponent;
class ULandscapeComponent;
class ULandscapeCDLODComponent;
class FLandscapeCDLODQuadTree;
class ALandscape;
class ULandscapeInfo;
class UMaterialInterface;
class ULandscapeLayerInfoObject;

UENUM()
enum class ELandscapeLODMethod : uint8
{
	None,
	Discrete,
	Geomorph,
	CDLOD,
};

UCLASS()
class ALandscapeProxy : public AActor
{
	GENERATED_BODY()

public:
	ALandscapeProxy();
	void PostEditChangeProperty(const FProperty& Property) override;

	UPROPERTY(EditAnywhere)
	FBodyInstance BodyInstance;
	bool bGenerateOverlapEvents = false;

	~ALandscapeProxy() override;

	UPROPERTY(VisibleAnywhere)
	int32 ComponentSizeQuads = 64; // 2^n
	UPROPERTY(VisibleAnywhere)
	int32 CollisionMipLevel = 0;
	UPROPERTY(EditAnywhere)
	UMaterialInterface* LandscapeMaterial = nullptr;
	
	UPROPERTY(EditAnywhere)
	ELandscapeLODMethod LODMethod = ELandscapeLODMethod::Discrete;
	UPROPERTY(EditAnywhere)
	float LOD0ScreenSize = 0.5f;          // 화면 크기가 이 값 이상이면 LOD0
	UPROPERTY(EditAnywhere)
	float LOD0DistributionSetting = 1.25f; // LOD0 → LOD1 경계 = LOD0ScreenSize / 이 값
	UPROPERTY(EditAnywhere)
	float LODDistributionSetting = 3.0f;   // LOD1 이후 화면 크기가 이 배수만큼 줄 때마다 LOD 
	UPROPERTY(EditAnywhere)
	bool bDebugLODColor = false;
	UPROPERTY(EditAnywhere)
	bool bDebugSplat = false;
	UPROPERTY(EditAnywhere)
	bool bLogTerrainPick = false;

	UPROPERTY(EditAnywhere)
	ELandscapeSplatSource SplatSource = ELandscapeSplatSource::Auto;
	UPROPERTY()
	FString SplatMapPath; // 디테일 패널의 Splat Map 드롭 슬롯으로만 설정 (저장은 됨)

	UPROPERTY(EditAnywhere)
	float SplatHeightLow = 0.3f; // 이 높이 근처에서 잔디 -> 흙
	UPROPERTY(EditAnywhere)
	float SplatHeightHigh = 0.7f; // 이 높이 근처에서 흙 -> 눈
	UPROPERTY(EditAnywhere)
	float SplatBlendWidth = 0.05f; // 높이 경계의 전이 폭 (+-)
	UPROPERTY(EditAnywhere)
	float SplatSlopeStart = 30.0f; // 이 경사부터 바위가 섞이기 시작
	UPROPERTY(EditAnywhere)
	float SplatSlopeFull = 45.0f; // 이 경사 이상은 바위 100%

	// UE TargetLayers: 이 랜드스케이프에 칠할 수 있는 레이어 목록. 머티리얼 그래프 Landscape 노드가 LayerName으로 찾는다.
	// Auto/PNG Splat의 R,G,B,A 채널은 앞의 4개 레이어에 들어간다. 디테일 패널의 Target Layers 섹션에서 편집
	UPROPERTY()
	TArray<ULandscapeLayerInfoObject*> TargetLayers;
	UPROPERTY(EditAnywhere)
	float LayerTileSize = 8.0f; // Landscape Layer Coords(Mapping Scale 0)의 기본 타일 크기 (쿼드)
	UPROPERTY(EditAnywhere)
	float LayerMappingRotation = 0.0f; // 레이어 UV 회전 (도). UE LandscapeLayerCoords::MappingRotation
	UPROPERTY(EditAnywhere)
	float LayerMappingPanU = 0.0f; // 레이어 UV 이동 (타일 단위). UE MappingPanU
	UPROPERTY(EditAnywhere)
	float LayerMappingPanV = 0.0f; // UE MappingPanV

	UPROPERTY()
	TArray<ULandscapeComponent*> LandscapeComponents;
	UPROPERTY()
	TArray<ULandscapeHeightfieldCollisionComponent*> CollisionComponents;
	UPROPERTY()
	ULandscapeCDLODComponent* CDLODComponent = nullptr;
	UPROPERTY(EditAnywhere)
	float CDLODLOD0Range = 0.0f;
	UPROPERTY(EditAnywhere, meta=(ClampMin=0.5, ClampMax=0.95, Delta=0.01))
	float CDLODMorphStartRatio = 0.7f;
	UPROPERTY(EditAnywhere)
	bool bCDLODDebugLevelColor = false;
	UPROPERTY(EditAnywhere)
	bool bCDLODFreezeSelection = false;

	ULandscapeInfo* LandscapeInfo = nullptr;

	virtual ALandscape* GetLandscapeActor() = 0;
	ULandscapeInfo* GetLandscapeInfo() const { return LandscapeInfo; }
	ULandscapeInfo* CreateLandscapeInfo();
	TOptional<float> GetHeightAtLocation(const FVector& WorldLocation) const;

	// 높이 데이터로 컴포넌트, 텍스처, 콜리전 데이터를 생성
	// OnlyComponentKeys가 있으면 그 칸(MinX/MinY 기준 컴포넌트 번호)만 만든다 (.r16meta로 빈 칸 복원)
	void Import(int32 MinX, int32 MinY, int32 MaxX, int32 MaxY, const TArray<uint16>& HeightData, const TArray<FIntPoint>* OnlyComponentKeys = nullptr);
	
	UTexture2D* GetHeightMap() const { return HeightmapTexture; }
	UTexture2D* GetNormalMap() const { return NormalMapTexture; }
	FIntPoint GetHeightmapOrigin() const { return HeightmapOrigin; }
	FIntPoint GetHeightmapSize() const { return HeightmapSize; }
	TSharedPtr<const FLandscapeCDLODQuadTree> GetCDLODTree() const { return CDLODTree; }
	UTexture2D* GetCDLODHoleMask() const { return CDLODHoleMaskTexture; }

	// CDLOD용 랜드스케이프 전체 웨이트맵 (하이트맵과 같은 텍셀 격자, 항상 LandscapeMaxWeightmaps장).
	// 할당 i번 레이어 = 텍스처 i/4의 채널 i%4. 할당이 바뀌면 리비전이 오른다 (프록시가 레이어 마스크를 다시 계산)
	const TArray<UTexture2D*>& GetCDLODWeightmaps() const { return CDLODWeightmapTextures; }
	const TArray<FWeightmapLayerAllocationInfo>& GetCDLODWeightmapAllocations() const { return CDLODWeightmapAllocations; }
	uint64 GetCDLODWeightmapRevision() const { return CDLODWeightmapRevision; }
	// 컴포넌트의 LayerWeights가 바뀐 뒤: 그 컴포넌트 영역만 다시 올린다. 새 레이어가 칠해졌으면 할당부터 다시 만든다
	void UpdateCDLODWeightmapRegion(const ULandscapeComponent* Component);

	void ReleaseDerivedData();

	using Super::Serialize;
	virtual void Serialize(FStructuredArchive::FRecord Record) override;

	void RegisterAllComponents() override;
	void UnregisterAllComponents() override;


	// Splat Map 슬롯에 PNG를 놓거나 비웠을 때: 굽기 원본만 바꾼다. 실제 가중치는 BakeSplatToWeightmaps가 만든다
	void SetSplatMap(const FString& AssetPath);

	// 저장된 레이어 가중치로 웨이트맵 텍스처만 다시 만든다 (가중치는 그대로)
	void RebuildWeightmaps();
	// 레이어 이름/디버그 색만 바뀌었을 때: 셰이더 파라미터만 다시 계산한다
	void RefreshLayerRenderState();

	// ---- 레이어 데이터 편집 (UE Landscape 모드의 Paint 탭과 Target Layers 메뉴) ----

	// Auto/PNG Splat(SplatSource)으로 모든 컴포넌트의 가중치를 새로 만든다. 칠해 둔 내용은 사라진다
	// R,G,B,A 채널은 TargetLayers[0..3]으로 들어간다
	void BakeSplatToWeightmaps();
	// UE Fill Layer: 이 레이어를 모든 정점 255로 칠한다 (다른 가중치 레이어는 0)
	void FillLayer(ULandscapeLayerInfoObject* Layer);
	// UE Replace/Delete Layer: From에 칠해진 가중치를 To로 옮긴다. To가 null이면 From의 가중치를 지운다
	void ReplaceLayerInfo(ULandscapeLayerInfoObject* From, ULandscapeLayerInfoObject* To);
	// UE Import Layer: 흑백 이미지(R 채널) 한 장 → 이 레이어 가중치. 다른 가중치 레이어는 남은 몫(255 - w)으로 줄인다
	bool ImportLayerWeightmap(ULandscapeLayerInfoObject* Layer, const FString& ImagePath, FString& OutError);

	// ---- 브러시 ----

	// 레이 vs 높이 (CPU 콜리전 높이 데이터). 랜드스케이프가 없는 곳이면 false
	bool RaycastLandscape(const FRay& WorldRay, FVector& OutWorldHit) const;
	// 월드 XY 바로 위/아래의 지형 높이(월드 Z). 브러시 원을 지형에 붙여 그릴 때 쓴다
	bool GetWorldHeightAt(float WorldX, float WorldY, float& OutWorldZ) const;
	// 붓질 한 번. Amount = 이번 호출에 중심에서 더할(빼기면 뺄) 가중치 비율 (0~1).
	// OnBeforeModify는 이번 호출에서 처음 바뀌는 컴포넌트마다, 바뀌기 직전에 불린다 (Undo 스냅샷용)
	void PaintLayer(ELandscapePaintTool Tool, ULandscapeLayerInfoObject* Layer, const FVector& WorldCenter, float WorldRadius,
		float Falloff, ELandscapeFalloffType FalloffType, float Amount, bool bErase, float TargetValue, const FVector& FlattenTargetWorld,
		const std::function<void(ULandscapeComponent*)>& OnBeforeModify = {});

	void SculptHeight(ELandscapeSculptTool Tool, const FVector& WorldCenter, float WorldRadius, float Falloff, ELandscapeFalloffType FalloffType,
		float Amount, bool bInvert, const FVector& FlattenTargetWorld, const std::function<void(ULandscapeComponent*)>& OnBeforeModify = {});

	void OnComponentHeightsChanged(ULandscapeComponent* Component);

	// 평평한 랜드스케이프로 새로 만든다 (기존 컴포넌트는 모두 지운다). InComponentSizeQuads = 2^n (8~128)
	void CreateFlat(int32 InComponentSizeQuads, int32 NumComponentsX, int32 NumComponentsY);
	bool HasComponentAt(const FIntPoint& Key) const;
	bool CanAddComponentAt(const FIntPoint& Key) const;
	bool AddComponentAt(const FIntPoint& Key);
	bool DeleteComponentAt(const FIntPoint& Key);
	bool FindComponentKeyUnderRay(const FRay& WorldRay, bool bForAdd, FIntPoint& OutKey) const;
	void BuildComponentOutline(const FIntPoint& Key, TArray<FVector>& OutWorldRing) const;
private:
	void DestroyLandscapeInfo();
	void RebuildComponentReferences();
	void BuildDerivedData();
	void ClearLandscapeComponents();
	void EnsureCDLODComponent();
	// 컴포넌트 박스의 Z 범위로 CDLOD 컴포넌트(랜드스케이프 전체 하나)의 위치·경계를 맞춘다
	void UpdateCDLODBounds();
	// 모든 컴포넌트의 LayerWeights로 CDLOD 웨이트맵의 레이어 할당과 전체 픽셀을 다시 만든다
	void RebuildCDLODWeightmaps();
	// 컴포넌트 하나의 가중치를 CDLOD 웨이트맵의 해당 영역에 올린다 (할당에 없는 레이어는 무시)
	void WriteCDLODWeightmapRegion(const ULandscapeComponent* Component);

	void RecreateLandscapeRenderState();

	// 로컬 좌표(쿼드)의 높이. 컴포넌트가 없는 곳이면 false
	bool GetLocalHeightAt(float LocalX, float LocalY, float& OutZ) const;

	// 랜드스케이프 정점 좌표 사각형 [DirtyMin, DirtyMax]의 높이가 바뀐 뒤:
	// 바뀐 컴포넌트의 충돌 사본·박스·씬 경계 + 그 사각형에서 1칸 안에 걸친 모든 컴포넌트의 하이트맵 텍스처
	void RefreshHeightDerivedData(const FIntPoint& DirtyMin, const FIntPoint& DirtyMax, const TArray<ULandscapeComponent*>& ChangedComponents);
	// 랜드스케이프 정점 좌표(쿼드 단위)의 높이 원본. 경계 정점은 어느 컴포넌트에서 읽어도 같다. 없으면 false (OutHeight는 그대로)
	bool GetVertexHeight(int32 X, int32 Y, uint16& OutHeight) const;
	// 정점 (X, Y)를 가진 컴포넌트 (경계 정점은 오른쪽/위 컴포넌트가 없으면 왼쪽/아래에서 찾는다). 없으면 nullptr
	const ULandscapeComponent* FindComponentForVertex(int32 X, int32 Y) const;
	// 정점 (X, Y)의 레이어 가중치. 정점은 있는데 그 레이어가 없으면 0. 정점이 없으면 false
	bool GetVertexLayerWeight(int32 X, int32 Y, const ULandscapeLayerInfoObject* Layer, uint8& OutWeight) const;
	// CDLOD 쿼드트리 리프(= 컴포넌트 한 칸)마다 컴포넌트가 있으면 1, 없으면 0. HeightmapOrigin/Size가 정해진 뒤 부른다
	void BuildCDLODLeafOccupancy(TArray<uint8>& OutOccupancy) const;
	// 전역 웨이트맵 채널 중 어느 컴포넌트에서도 칠해지지 않은 채널이 있는가 (회수할 수 있는 채널)
	bool HasUnusedCDLODAllocation() const;
	// 모든 컴포넌트를 덮는 정점 좌표 범위. 컴포넌트가 없으면 false
	bool GetVertexExtent(FIntPoint& OutMin, FIntPoint& OutMax) const;

	// 다음 BuildDerivedData에서 가중치가 없는 컴포넌트를 Auto/PNG로 채운다 (굽기, 하이트맵 임포트, 가중치가 없는 옛 씬)
	bool bBakeSplatPending = false;

	// 랜드스케이프 전체를 덮는 하이트맵 하나 (R16 높이 + R8G8 노멀). 섹션은 HeightmapOrigin 기준 오프셋으로 자기 영역을 읽는다
	UPROPERTY(VisibleAnywhere, Transient)
	UTexture2D* HeightmapTexture = nullptr;
	UPROPERTY(VisibleAnywhere, Transient)
	UTexture2D* NormalMapTexture = nullptr;
	FIntPoint HeightmapOrigin;
	FIntPoint HeightmapSize;
	// 하이트맵 텍스처의 CPU 사본 (HeightmapSize.X × HeightmapSize.Y). 스컬프트 때 바뀐 영역만 다시 올리는 데 쓴다
	TArray<uint16> HeightmapData;
	// CDLOD 프록시가 같은 객체를 잡고 있으므로 스컬프트 후에는 새로 만들지 않고 제자리에서 다시 빌드한다
	TSharedPtr<FLandscapeCDLODQuadTree> CDLODTree;
	UTexture2D* CDLODHoleMaskTexture = nullptr;

	// CDLOD는 랜드스케이프 전체를 한 번에 그리므로 컴포넌트별 웨이트맵 대신 전체 크기 웨이트맵을 쓴다 (하이트맵과 같이 만들고 지운다)
	TArray<UTexture2D*> CDLODWeightmapTextures;
	TArray<FWeightmapLayerAllocationInfo> CDLODWeightmapAllocations;
	uint64 CDLODWeightmapRevision = 0;
};
