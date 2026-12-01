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

bool ULandscapeCDLODComponent::LineTraceComponentLocal(const FRay& LocalRay, float& OutT, FVector*)
{
	ALandscapeProxy* Landscape = GetLandscapeProxy();
	if (!Landscape)
	{
		return false;
	}
	const FMatrix LocalToWorld = GetWorldMatrix();
	const FRay WorldRay{ LocalToWorld.TransformPosition(LocalRay.Origin), LocalToWorld.TransformVector(LocalRay.Direction) };
	FVector WorldHit;
	if (!Landscape->RaycastLandscape(WorldRay, WorldHit))
	{
		return false;
	}
	const float DirectionLengthSq = WorldRay.Direction.Dot(WorldRay.Direction);
	if (DirectionLengthSq <= 1e-12f)
	{
		return false;
	}
	const float T = (WorldHit - WorldRay.Origin).Dot(WorldRay.Direction) / DirectionLengthSq;
	if (T < 0.0f || T >= OutT)
	{
		return false;
	}
	OutT = T;
	return true;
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
