#include "EnginePCH.h"
#include "MovementComponent.h"
#include "GameFramework/Actor.h"
#include "Engine/World.h"

void UMovementComponent::InitializeComponent()
{
	Super::InitializeComponent();

	if (AActor* MyActor = GetOwner())
	{
		if (USceneComponent* NewUpdatedCompoent = MyActor->GetRootComponent())
		{
			SetUpdatedComponent(NewUpdatedCompoent);
		}
	}

	PrimaryComponentTick.bCanEverTick = true;
}

void UMovementComponent::BeginPlay()
{
	Super::BeginPlay();
}
  
void UMovementComponent::TickComponent(float DeltaTime)
{
	Super::TickComponent(DeltaTime);
}

void UMovementComponent::SetUpdatedComponent(USceneComponent* NewComponent)
{
	if (NewComponent == nullptr)
	{
		return;
	}

	UpdatedComponent = NewComponent;
}

void UMovementComponent::UpdateComponentVelocity()
{
	if (UpdatedComponent)
	{
		UpdatedComponent->ComponentVelocity = Velocity;
	}
}

void UMovementComponent::HandleImpact(const FHitResult& Hit, float TimeSlice, const FVector& MoveDelta)
{

}

FVector UMovementComponent::ComputeSlideVector(const FVector& Delta, const float Time, const FVector& Normal, const FHitResult& HIt) const
{
	if (!bConstrainToPlane)
	{
		return FVector::VectorPlaneProject(Delta, Normal) * Time;		
	}
	else
	{
		const FVector ProjectedNormal = ConstrainDirectionToPlane(Normal);
		return FVector::VectorPlaneProject(Delta, ProjectedNormal) * Time;
	}
}

bool UMovementComponent::MoveUpdatedComponent(const FVector& Delta, const FRotator& NewRotation, bool bSweep, FHitResult* Hit)
{
	if (UpdatedComponent)
	{
		return UpdatedComponent->MoveComponent(Delta, NewRotation, bSweep, Hit);
	}

	return false;
}

void UMovementComponent::StopMovementImmediately()
{
	Velocity = FVector::ZeroVector;
	UpdateComponentVelocity();
}

FVector UMovementComponent::ConstrainDirectionToPlane(FVector Direction) const
{
	if (bConstrainToPlane)
	{
		Direction = FVector::VectorPlaneProject(Direction, PlaneConstraintNormal);
	}

	return Direction;
}

// UE의 SafeMove처럼 보정 위치가 비어 있는지 확인한 뒤 원래 이동을 다시 시도한다.
bool UMovementComponent::SafeMoveUpdatedComponent(const FVector& Delta, const FRotator& NewRotation, FHitResult& Hit)
{
	if (MoveUpdatedComponent(Delta, NewRotation, true, &Hit))
		return true;
	if (!UpdatedComponent || !Hit.bStartPenetrating || Hit.PenetrationDepth <= 0.0f)
		return false;
	// UE ResolvePenetration처럼 이동 sweep과 같은 channel과 response로 보정 위치를 검사한다.
	FCollisionQueryParams Params;
	FCollisionResponseParams ResponseParams;
	UpdatedComponent->InitSweepCollisionParams(Params, ResponseParams);
	const FVector Adjustment = ConstrainDirectionToPlane(Hit.Normal * (Hit.PenetrationDepth + 0.001f));
	const FVector CorrectedPosition = UpdatedComponent->GetWorldLocation() + Adjustment;
	const float Radius = UpdatedComponent->GetCollisionRadius();
	if (Radius <= 0.0f || GetWorld()->OverlapBlockingTest(CorrectedPosition, Radius + 0.0001f, UpdatedComponent->GetCollisionObjectType(), Params, ResponseParams))
		return false;
	UpdatedComponent->SetWorldLocation(CorrectedPosition, false, ETeleportType::TeleportPhysics);
	return MoveUpdatedComponent(Delta, NewRotation, true, &Hit);
}
