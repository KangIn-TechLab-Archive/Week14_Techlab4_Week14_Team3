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
	
	TArray<uint16> HeightData;
	int32 GetNumVerts() const { return (ComponentSizeQuads + 1) * (ComponentSizeQuads + 1); }
	bool HasValidHeightData() const { return ComponentSizeQuads > 0 && HeightData.Num() == GetNumVerts(); }

	void UpdateCollisionHeightData();
	void UpdateCachedLocalBox();
	void UpdateHeightmapTexture(const TArray<uint16>& Grid, int32 SizeX, int32 SizeY, int32 BaseX, int32 BaseY);
	void MarkBoundsDirty();

	// LayerWeights로 할당과 텍스처를 다시 만든다. 전부 0인 레이어는 채널을 받지 않는다 (UE와 같은 규칙)
	void RebuildWeightmapTextures();
	void ReleaseWeightmaps();

	FLandscapeComponentLayerWeights* FindLayerWeights(const ULandscapeLayerInfoObject* LayerInfo);
	// 없으면 전부 0인 레이어를 추가한다 (LayerWeights 배열이 다시 잡힐 수 있으니 이전에 얻은 포인터는 버린다)
	int32 FindOrAddLayerWeightsIndex(ULandscapeLayerInfoObject* LayerInfo);

	// 페인트·임포트·Undo로 LayerWeights가 바뀐 뒤 부른다.
	// 채널 할당이 그대로면 웨이트맵 텍스처 내용만 고치고(붓질 중 매 프레임), 바뀌었으면 텍스처와 씬 프록시를 다시 만든다
	void UpdateWeightmapsFromLayerWeights();

	// 씬 프록시를 버리고 다시 만든다 (프록시가 생성 때 잡는 값, 예: 랜드스케이프 머티리얼이 바뀌었을 때)
	void RecreateRenderState();

	ULandscapeInfo* GetLandscapeInfo() const;
	ALandscapeProxy* GetLandscapeProxy() const;

	FBox CalcLocalBounds() const override { return CachedLocalBox; }

	FPrimitiveSceneProxy* CreateSceneProxy() override;

	using Super::Serialize;
	void Serialize(FStructuredArchive::FRecord Record) override;
	bool LineTraceComponentLocal(const FRay& LocalRay, float& OutT) override;
	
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
