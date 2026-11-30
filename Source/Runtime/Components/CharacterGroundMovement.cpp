#include "EnginePCH.h"
#include "Components/CharacterMovementComponent.h"

#include "Collision/HitResult.h"
#include "Components/CapsuleComponent.h"
#include "Engine/World.h"
#include "Math/EngineMath.h"
#include "Physics/PhysScene.h"
#include "UObject/Casts.h"

#include <algorithm>
#include <cmath>

namespace
{
    constexpr float SweepInset = 0.005f;
    constexpr float MoveStopDistance = 0.003f;
    constexpr float GroundClearance = 0.015f;
    constexpr float StepHeightTolerance = 0.003f;

    FVector HorizontalPart(const FVector& Value)
    {
        return FVector(Value.X, Value.Y, 0.0f);
    }

    FVector AlongFloor(const FVector& HorizontalDelta, const FVector& Normal)
    {
        return FVector(
            HorizontalDelta.X,
            HorizontalDelta.Y,
            -(Normal.X * HorizontalDelta.X + Normal.Y * HorizontalDelta.Y)
            / Normal.Z);
    }

    float FloorHeightAt(const FHitResult& Floor, const FVector& XY)
    {
        const FVector Offset = XY - Floor.ImpactPoint;
        return Floor.ImpactPoint.Z
            - (Floor.ImpactNormal.X * Offset.X + Floor.ImpactNormal.Y * Offset.Y)
            / Floor.ImpactNormal.Z;
    }
}

float UCharacterMovementComponent::GetWalkableFloorAngle() const
{
    return std::isfinite(WalkableFloorAngle)
        ? std::clamp(WalkableFloorAngle, 0.0f, 89.0f)
        : 45.0f;
}

bool UCharacterMovementComponent::IsWalkable(const FHitResult& Hit) const
{
    const float MinNormalZ = std::cos(
        FMath::DegreesToRadians(GetWalkableFloorAngle()));

    return Hit.bBlockingHit && !Hit.bStartPenetrating
        && Hit.ImpactNormal.Z > SMALL_NUMBER
        && Hit.ImpactNormal.Z + KINDA_SMALL_NUMBER >= MinNormalZ;
}

bool UCharacterMovementComponent::UsesPhysXGroundMovement() const
{
    if (!bUsePhysXGroundMovement || !CanUseFloor())
        return false;

    const auto* Capsule = Cast<UCapsuleComponent>(UpdatedComponent);
    const UWorld* World = GetWorld();
    const FPhysScene* Physics = World ? World->GetPhysicsScene() : nullptr;

    return Capsule && Capsule->GetScaledCapsuleRadius() > SweepInset
        && Physics && Physics->GetPxScene();
}

float UCharacterMovementComponent::GetStepHeightWorld() const
{
    return std::isfinite(MaxStepHeight)
        ? std::max(0.0f, MaxStepHeight * CmToWorld)
        : 0.0f;
}

bool UCharacterMovementComponent::SweepGroundCapsule(
    const FVector& Start, const FVector& Delta, FHitResult& OutHit) const
{
    const auto* Capsule = Cast<UCapsuleComponent>(UpdatedComponent);
    return GetWorld()->GetPhysicsScene()->SweepCharacterCapsule(
        Start, Delta,
        Capsule->GetScaledCapsuleRadius() - SweepInset,
        Capsule->GetScaledCapsuleHalfHeight() - SweepInset,
        GetOwner(), OutHit);
}

bool UCharacterMovementComponent::FindGeometryFloor(
    const FVector& Center, float Distance, FHitResult& OutFloor) const
{
    return SweepGroundCapsule(
        Center, FVector(0.0f, 0.0f, -Distance), OutFloor)
        && IsWalkable(OutFloor);
}

bool UCharacterMovementComponent::MoveWithGeometrySweep(
    const FVector& Delta, const FRotator& Rotation, FHitResult& OutHit)
{
    const float Length = Delta.Size();
    if (Length <= SMALL_NUMBER)
    {
        OutHit = FHitResult(1.0f);
        return true;
    }

    const FVector Start = UpdatedComponent->GetWorldLocation();
    if (!SweepGroundCapsule(Start, Delta, OutHit))
    {
        MoveUpdatedComponent(Delta, Rotation, false, nullptr);
        return true;
    }

    if (!OutHit.bStartPenetrating)
    {
        const float AllowedDistance =
            std::max(0.0f, OutHit.Distance - MoveStopDistance);

        if (AllowedDistance > SMALL_NUMBER)
        {
            MoveUpdatedComponent(
                Delta * (AllowedDistance / Length), Rotation, false, nullptr);
        }
    }

    return false;
}

bool UCharacterMovementComponent::TryGeometryStepUp(
    const FVector& RemainingHorizontal,
    const FHitResult& OldFloor,
    const FRotator& Rotation)
{
    const float StepHeight = GetStepHeightWorld();
    if (StepHeight <= SMALL_NUMBER
        || RemainingHorizontal.SizeSquared() <= SMALL_NUMBER)
    {
        return false;
    }

    const FVector Start = UpdatedComponent->GetWorldLocation();
    const FVector Up(0.0f, 0.0f, StepHeight + GroundClearance);
    FHitResult Hit;

    // 1. 위쪽 공간 확인
    if (SweepGroundCapsule(Start, Up, Hit))
        return false;

    // 2. 높인 위치에서 남은 수평 이동 확인
    const FVector Raised = Start + Up;
    if (SweepGroundCapsule(Raised, RemainingHorizontal, Hit))
        return false;

    // 3. 앞으로 이동한 위치에서 내려설 바닥 확인
    const FVector Forward = Raised + RemainingHorizontal;
    FHitResult LandingFloor;
    if (!FindGeometryFloor(
        Forward, Up.Z + GroundClearance + StepHeightTolerance, LandingFloor))
    {
        return false;
    }

    const float Rise =
        FloorHeightAt(LandingFloor, Forward) - FloorHeightAt(OldFloor, Start);
    if (Rise <= StepHeightTolerance || Rise > StepHeight + StepHeightTolerance)
        return false;

    const float Down = std::max(0.0f, LandingFloor.Distance - GroundClearance);
    const FVector Destination = Forward - FVector(0.0f, 0.0f, Down);

    // 위·앞·아래 검사가 끝난 뒤 최종 위치만 반영
    return MoveUpdatedComponent(
        Destination - Start, Rotation, false, nullptr);
}

void UCharacterMovementComponent::MoveAlongGeometryFloor(
    const FVector& HorizontalDelta, const FRotator& Rotation)
{
    if (HorizontalDelta.SizeSquared() <= SMALL_NUMBER)
        return;

    const FVector Start = UpdatedComponent->GetWorldLocation();
    FHitResult Floor;
    const bool bHasFloor = FindGeometryFloor(
        Start, GetStepHeightWorld() + GroundClearance * 2.0f, Floor);

    const FVector Delta = bHasFloor
        ? AlongFloor(HorizontalDelta, Floor.ImpactNormal)
        : HorizontalDelta;

    FHitResult Hit;
    if (MoveWithGeometrySweep(Delta, Rotation, Hit))
        return;

    if (Hit.bStartPenetrating)
        return;

    FVector Remaining = HorizontalDelta * (1.0f - Hit.Time);

    // 평면에서 램프를 처음 만난 경우, 남은 이동을 새 표면에 맞춤
    if (IsWalkable(Hit) && Remaining.SizeSquared() > SMALL_NUMBER)
    {
        const FVector RampDelta = AlongFloor(Remaining, Hit.ImpactNormal);
        if (MoveWithGeometrySweep(RampDelta, Rotation, Hit))
            return;

        if (Hit.bStartPenetrating)
            return;

        Remaining *= 1.0f - Hit.Time;
    }

    if (bHasFloor && TryGeometryStepUp(Remaining, Floor, Rotation))
        return;

    // 벽의 수평 노멀만 사용해, 미끄러지면서 가파른 면 위로 올라가는 것을 방지
    const FVector WallNormal = HorizontalPart(Hit.Normal).GetSafeNormal();
    const float InwardSpeed = Velocity.Dot(WallNormal);
    if (InwardSpeed < 0.0f)
        Velocity -= WallNormal * InwardSpeed;

    const float InwardDelta = Remaining.Dot(WallNormal);
    if (InwardDelta < 0.0f)
        Remaining -= WallNormal * InwardDelta;

    const FVector SlideDelta = bHasFloor
        ? AlongFloor(Remaining, Floor.ImpactNormal)
        : Remaining;

    FHitResult SlideHit;
    MoveWithGeometrySweep(SlideDelta, Rotation, SlideHit);
}

void UCharacterMovementComponent::MaintainGeometryFloor()
{
    const FVector Center = UpdatedComponent->GetWorldLocation();
    FHitResult Floor;

    if (!FindGeometryFloor(
        Center, GetStepHeightWorld() + GroundClearance * 2.0f, Floor))
    {
        if (GravityScale > 0.0f)
        {
            Velocity.Z = 0.0f;
            SetMovementMode(ECharacterMovementMode::Falling);
        }
        return;
    }

    const float Correction = GroundClearance - Floor.Distance;
    if (std::abs(Correction) > KINDA_SMALL_NUMBER)
    {
        FHitResult CorrectionHit;
        MoveWithGeometrySweep(
            FVector(0.0f, 0.0f, Correction),
            UpdatedComponent->GetWorldRotation(), CorrectionHit);
    }
}

void UCharacterMovementComponent::MoveInAirWithGeometry(
    const FVector& Delta, const FRotator& Rotation)
{
    FHitResult Hit;
    if (MoveWithGeometrySweep(Delta, Rotation, Hit))
        return;

    if (Delta.Z < 0.0f && Hit.Normal.Z > SMALL_NUMBER && IsWalkable(Hit))
    {
        ProcessLanded(Hit);
        return;
    }

    const float InwardSpeed = Velocity.Dot(Hit.Normal);
    if (InwardSpeed < 0.0f)
        Velocity -= Hit.Normal * InwardSpeed;

    if (Hit.bStartPenetrating)
        return;

    FVector Slide = ComputeSlideVector(Delta, 1.0f - Hit.Time, Hit.Normal, Hit);
    if (Delta.Z <= 0.0f)
        Slide.Z = std::min(0.0f, Slide.Z);

    FHitResult SlideHit;
    if (!MoveWithGeometrySweep(Slide, Rotation, SlideHit)
        && Slide.Z < 0.0f && SlideHit.Normal.Z > SMALL_NUMBER
        && IsWalkable(SlideHit))
    {
        ProcessLanded(SlideHit);
    }
}