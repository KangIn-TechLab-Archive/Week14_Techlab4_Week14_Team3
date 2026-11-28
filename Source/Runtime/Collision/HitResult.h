#pragma once
#include "Core/Types.h"
#include "Core/EngineString.h"
#include "Math/Vector.h"

class UPrimitiveComponent;

struct FHitResult
{
	int32 FaceIndex = INDEX_NONE; // PhysX triangle index, 없으면 INDEX_NONE

	float Time; // For swept
	float Distance = FLT_MAX;

	FVector Location = FVector(); // For swept
	FVector ImpactPoint = FVector();
	FVector Normal; //For swept
	FVector ImpactNormal;

	FVector TraceStart;
	FVector TraceEnd;

	float PenetrationDepth = 0.0f;

	bool bBlockingHit = false;
	bool bStartPenetrating = false;

	UPrimitiveComponent* HitComponent = nullptr;
	FString BoneName;

	FHitResult()
	{
		Init();
	}

	explicit FHitResult(float InTime)
	{
		Init();
		Time = InTime;
	}

	// Initailize empty hit result
	inline void Init()
	{
		Time = 1.0f;		
	}

	inline void Init(FVector Start, FVector End)
	{
		Time = 1.0f;
		TraceStart = Start;
		TraceEnd = End;
	}
};
