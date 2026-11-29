#include "EnginePCH.h"
#include "LandscapeComponent.h"
#include "LandscapeRender.h"

#include "LandscapeInfo.h"
#include "LandscapeProxy.h"
#include "Render/Texture2D.h"

ULandscapeComponent::~ULandscapeComponent()
{
	// 하이트맵·웨이트맵 GPU 텍스처 해제 확인용: 레벨 전환 한 번에 섹션 수만큼(테스트 맵 1024) 늘어야 한다
	static int32 GReleasedCount = 0;
	if (HeightmapTexture && (++GReleasedCount % 256) == 0)
	{
		KRS_LOG(Info, "[Landscape] Components released (with textures): {}", GReleasedCount);
	}

	delete HeightmapTexture;
	HeightmapTexture = nullptr;
	ReleaseWeightmaps();
}

ULandscapeInfo* ULandscapeComponent::GetLandscapeInfo() const
{
	ALandscapeProxy* Proxy = GetLandscapeProxy();
	return Proxy ? Proxy->GetLandscapeInfo() : nullptr;
}

ALandscapeProxy* ULandscapeComponent::GetLandscapeProxy() const
{
	return Cast<ALandscapeProxy>(GetOwner());
}

FPrimitiveSceneProxy* ULandscapeComponent::CreateSceneProxy()
{
	if (!HeightmapTexture || ComponentSizeQuads <= 0)
	{
		return UPrimitiveComponent::CreateSceneProxy();
	}
	return new FLandscapeSceneProxy(this);
}

void ULandscapeComponent::OnRegister()
{
	Super::OnRegister();
	if (ULandscapeInfo* Info = GetLandscapeInfo())
	{
		Info->RegisterActorComponent(this);
	}
}

void ULandscapeComponent::OnUnregister()
{
	if (ULandscapeInfo* Info = GetLandscapeInfo())
	{
		Info->UnregisterActorComponent(this);
	}
	Super::OnUnregister();
}

void ULandscapeComponent::ReleaseWeightmaps()
{
	for (UTexture2D* Texture : WeightmapTextures)
	{
		delete Texture;
	}
	WeightmapTextures.Empty();
	WeightmapLayerAllocations.Empty();
	bWeightmapsBuilt = false;
}

void ULandscapeComponent::RebuildWeightmapTextures()
{
	ReleaseWeightmaps();

	const int32 Size = ComponentSizeQuads + 1;
	const int32 NumVerts = Size * Size;
	TArray<const FLandscapeComponentLayerWeights*> UsedLayers;
	for (const FLandscapeComponentLayerWeights& Layer : LayerWeights)
	{
		if (!Layer.LayerInfo || Layer.Weights.Num() != NumVerts)
		{
			continue;
		}
		const bool bPainted = std::any_of(Layer.Weights.begin(), Layer.Weights.end(), [](uint8 W) { return W != 0; });
		if (!bPainted)
		{
			continue;
		}
		if (UsedLayers.Num() >= LandscapeMaxComponentLayers)
		{
			KRS_LOG(Warning, "[Landscape] Component ({}, {}) uses more than {} layers, extra layers are dropped",
				SectionBaseX, SectionBaseY, LandscapeMaxComponentLayers);
			break;
		}
		UsedLayers.Add(&Layer);
	}

	const int32 NumTextures = (UsedLayers.Num() + 3) / 4;
	for (int32 TextureIndex = 0; TextureIndex < NumTextures; ++TextureIndex)
	{
		std::vector<uint8> Pixels(static_cast<size_t>(NumVerts) * 4, 0);
		for (int32 Channel = 0; Channel < 4; ++Channel)
		{
			const int32 LayerIndex = TextureIndex * 4 + Channel;
			if (LayerIndex >= UsedLayers.Num())
			{
				break;
			}
			const TArray<uint8>& Weights = UsedLayers[LayerIndex]->Weights;
			for (int32 i = 0; i < NumVerts; ++i)
			{
				Pixels[static_cast<size_t>(i) * 4 + Channel] = Weights[i];
			}

			FWeightmapLayerAllocationInfo& Allocation = WeightmapLayerAllocations.AddDefaulted_GetRef();
			Allocation.LayerInfo = UsedLayers[LayerIndex]->LayerInfo;
			Allocation.WeightmapTextureIndex = static_cast<uint8>(TextureIndex);
			Allocation.WeightmapTextureChannel = static_cast<uint8>(Channel);
		}
		WeightmapTextures.Add(LandscapeRender::CreateWeightmapTexture(Pixels, Size));
	}
	bWeightmapsBuilt = true;
}
