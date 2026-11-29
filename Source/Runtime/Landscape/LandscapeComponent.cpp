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
	delete WeightmapTexture;
	WeightmapTexture = nullptr;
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
