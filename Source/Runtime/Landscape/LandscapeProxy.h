#pragma once

#include "GameFramework/Actor.h"
#include "LandscapeProxy.generated.h"

UENUM()
enum class ELandscapeSplatSource : uint8
{
	Auto,
	Texture
};

class ULandscapeHeightfieldCollisionComponent;
class ULandscapeComponent;
class ALandscape;
class ULandscapeInfo;
class UMaterialInterface;
class ULandscapeLayerInfoObject;

UCLASS()
class ALandscapeProxy : public AActor
{
	GENERATED_BODY()

public:
	UPROPERTY(VisibleAnywhere)
	int32 ComponentSizeQuads = 63; // 2^n - 1
	UPROPERTY(VisibleAnywhere)
	int32 CollisionMipLevel = 0;
	UPROPERTY(EditAnywhere)
	UMaterialInterface* LandscapeMaterial = nullptr;
	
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

	ULandscapeInfo* LandscapeInfo = nullptr;

	virtual ALandscape* GetLandscapeActor() = 0;
	ULandscapeInfo* GetLandscapeInfo() const { return LandscapeInfo; }
	ULandscapeInfo* CreateLandscapeInfo();

	// 높이 데이터로 컴포넌트, 텍스처, 콜리전 데이터를 생성
	void Import(int32 MinX, int32 MinY, int32 MaxX, int32 MaxY, const TArray<uint16>& HeightData);

	using Super::Serialize;
	virtual void Serialize(FStructuredArchive::FRecord Record) override;

	void RegisterAllComponents() override;
	void UnregisterAllComponents() override;

	void PostEditChangeProperty(const FProperty& Property) override;
	void FlushPendingWeightmapRebuild();

	void SetSplatMap(const FString& AssetPath);

	// TargetLayers나 레이어 설정이 바뀌었을 때: 레이어 가중치·웨이트맵을 다시 만든다
	void RebuildWeightmaps();
	// 레이어 이름/디버그 색만 바뀌었을 때: 셰이더 파라미터만 다시 계산한다
	void RefreshLayerRenderState();
private:
	void DestroyLandscapeInfo();
	void RebuildComponentReferences();
	void BuildDerivedData();
	void ClearLandscapeComponents();

	bool bWeightmapRebuildPending = false;
};
