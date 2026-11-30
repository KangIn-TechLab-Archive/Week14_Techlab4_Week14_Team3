#include "EnginePCH.h"
#include "LandscapeCDLODComponent.h"

#include "LandscapeCDLODSceneProxy.h"
#include "LandscapeProxy.h"

ALandscapeProxy* ULandscapeCDLODComponent::GetLandscapeProxy() const
{
	return Cast<ALandscapeProxy>(GetOwner());
}

FPrimitiveSceneProxy* ULandscapeCDLODComponent::CreateSceneProxy()
{
	ALandscapeProxy* Landscape = GetLandscapeProxy();
	if (!Landscape || !Landscape->GetHeightMap() || Landscape->LODMethod != ELandscapeLODMethod::CDLOD)
	{
		return nullptr;
	}
	return new FLandscapeCDLODSceneProxy(this);
}

void ULandscapeCDLODComponent::RecreateRenderState()
{
	if (!IsRenderStateCreated())
	{
		return;
	}

	DestroyRenderState();
	CreateRenderState();
}
