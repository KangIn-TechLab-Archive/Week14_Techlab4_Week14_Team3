#pragma once

#include "Components/PrimitiveComponent.h"
#include "Render/VertexFactory.h" // LandscapeMaxWeightmaps, LandscapeMaxComponentLayers
#include "LandscapeComponent.generated.h"

class ULandscapeHeightfieldCollisionComponent;
class ULandscapeInfo;
class ALandscapeProxy;
class UTexture2D;
class ULandscapeLayerInfoObject;

// 한 컴포넌트의 레이어 하나 가중치 (CPU 원본). 정점 (ComponentSizeQuads+1)^2개, 0~255
struct FLandscapeComponentLayerWeights
{
	ULandscapeLayerInfoObject* LayerInfo = nullptr;
	TArray<uint8> Weights;
};

// UE FWeightmapLayerAllocationInfo: 레이어가 몇 번 웨이트맵 텍스처의 몇 번 채널에 들어 있는지
struct FWeightmapLayerAllocationInfo
{
	ULandscapeLayerInfoObject* LayerInfo = nullptr;
	uint8 WeightmapTextureIndex = 0;
	uint8 WeightmapTextureChannel = 0;
};

UCLASS()
class ULandscapeComponent : public UPrimitiveComponent
{
	GENERATED_BODY()

public:
	~ULandscapeComponent() override;

	UPROPERTY()
	int32 SectionBaseX = 0;
	UPROPERTY()
	int32 SectionBaseY = 0;
	UPROPERTY()
	int32 ComponentSizeQuads = 0;
	UPROPERTY()
	int32 CollisionMipLevel = 0;

	// (X,Y): UV Scale, (Z,W): UV Offset
	UPROPERTY()
	FVector4 HeightmapScaleBias = FVector4(1.0f, 1.0f, 0.0f, 0.0f);

	FBox CachedLocalBox;

	FIntPoint GetSectionBase() const { return { SectionBaseX, SectionBaseY }; }

	ULandscapeHeightfieldCollisionComponent* GetCollisionComponent() const { return CollisionComponentRef; }
	void SetCollisionComponent(ULandscapeHeightfieldCollisionComponent* InCollisionComponent) { CollisionComponentRef = InCollisionComponent; }

	UTexture2D* GetHeightmap() const { return HeightmapTexture; }
	void SetHeightmapTexture(UTexture2D* InHeightmapTexture) { HeightmapTexture = InHeightmapTexture; }

	// 레이어 가중치(CPU) → 채널 할당 + 웨이트맵 텍스처 (UE WeightmapLayerAllocations / WeightmapTextures)
	TArray<FLandscapeComponentLayerWeights> LayerWeights;
	TArray<FWeightmapLayerAllocationInfo> WeightmapLayerAllocations;
	const TArray<UTexture2D*>& GetWeightmapTextures() const { return WeightmapTextures; }
	bool HasWeightmaps() const { return bWeightmapsBuilt; }

	// LayerWeights로 할당과 텍스처를 다시 만든다. 전부 0인 레이어는 채널을 받지 않는다 (UE와 같은 규칙)
	void RebuildWeightmapTextures();
	void ReleaseWeightmaps();

	ULandscapeInfo* GetLandscapeInfo() const;
	ALandscapeProxy* GetLandscapeProxy() const;

	FBox CalcLocalBounds() const override { return CachedLocalBox; }

	FPrimitiveSceneProxy* CreateSceneProxy() override;

protected:
	void OnRegister() override;
	void OnUnregister() override;

private:
	UPROPERTY()
	ULandscapeHeightfieldCollisionComponent* CollisionComponentRef = nullptr;
	UPROPERTY(VisibleAnywhere, Transient)
	UTexture2D* HeightmapTexture = nullptr;

	TArray<UTexture2D*> WeightmapTextures;
	bool bWeightmapsBuilt = false;
};
