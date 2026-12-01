#pragma once

#include "Components/PrimitiveComponent.h"
#include "LandscapeCDLODComponent.generated.h"

class ALandscapeProxy;

UCLASS()
class ULandscapeCDLODComponent : public UPrimitiveComponent
{
	GENERATED_BODY()

public:
	FBox CachedLocalBox;

	FBox CalcLocalBounds() const override { return CachedLocalBox; }

	FPrimitiveSceneProxy* CreateSceneProxy() override;

	bool LineTraceComponentLocal(const FRay& LocalRay, float& OutT, FVector* OutWorldNormal = nullptr) override;

	void RecreateRenderState();

	ALandscapeProxy* GetLandscapeProxy() const;
};
