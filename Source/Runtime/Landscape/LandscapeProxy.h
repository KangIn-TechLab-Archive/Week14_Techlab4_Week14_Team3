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

	// 레이어 머티리얼: R=잔디, G=흙, B=바위, A=눈. 텍스처 슬롯 0 = Albedo, BaseColor = 틴트.
	// 비어 있으면 디버그 색으로 대체. LandscapeMaterial에 그래프가 있으면 블렌딩은 그래프가 맡는다
	UPROPERTY(EditAnywhere)
	UMaterialInterface* GrassLayer = nullptr;
	UPROPERTY(EditAnywhere)
	UMaterialInterface* DirtLayer = nullptr;
	UPROPERTY(EditAnywhere)
	UMaterialInterface* RockLayer = nullptr;
	UPROPERTY(EditAnywhere)
	UMaterialInterface* SnowLayer = nullptr;
	UPROPERTY(EditAnywhere)
	float LayerTileSize = 8.0f; // 레이어 텍스처 한 장이 덮는 월드 거리 (스케일 1 = 쿼드 8칸)
	UPROPERTY(EditAnywhere)
	float LayerNormalStrength = 1.0f; // 레이어 노멀맵 세기 (0 = 지형 노멀만, 1 = 텍스처 그대로)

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
private:
	void DestroyLandscapeInfo();
	void RebuildComponentReferences();
	void BuildDerivedData();
	void RebuildWeightmaps();
	void ClearLandscapeComponents();

	bool bWeightmapRebuildPending = false;
};
