#include "EnginePCH.h"
#include "CharacterMovementComponent.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/Character.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/CapsuleComponent.h"
#include "Components/PathFollowingComponent.h"
#include "Collision/HitResult.h"
#include "Engine/World.h"
#include "UObject/Casts.h"
#include <algorithm>
#include <cmath>

UCharacterMovementComponent::UCharacterMovementComponent()
{
	PrimaryComponentTick.bCanEverTick = true;
	Velocity = FVector::ZeroVector;
}

void UCharacterMovementComponent::InitializeComponent()
{
	Super::InitializeComponent();
}

void UCharacterMovementComponent::TickComponent(float DeltaTime)
{
	Super::TickComponent(DeltaTime);
	if (!PawnOwner || !UpdatedComponent || DeltaTime <= 0.0f) return;


	auto* Character = Cast<ACharacter>(PawnOwner);
	auto* Follower = Character ? Character->GetPathFollowingComponent() : nullptr;

	uint32 FollowerId = 0;
	std::optional<FPathMoveIntent> Intent;
	if (Follower)
	{
		FollowerId = Follower->GetUUID();
		Intent = Follower->PrepareMove(*this, DeltaTime);
	}

	if (Intent)
		AddInputVector(Intent->Direction);

	const std::optional<float> PathSpeedLimit = Intent
		? std::optional<float>{Intent->MaxSpeed}
	: std::nullopt;

	ControlledCharacterMove(ConsumeInputVector(), DeltaTime, PathSpeedLimit);

	if (Intent)
	{
		auto* CurrentFollower = Character->GetPathFollowingComponent();
		if (CurrentFollower && CurrentFollower->GetUUID() == FollowerId)
			CurrentFollower->OnMovementUpdated(*this, Intent->RequestId, DeltaTime);
	}
}

void UCharacterMovementComponent::ControlledCharacterMove(
	const FVector& InputVector,
	float DeltaTime,
	std::optional<float> PathSpeedLimit)
{
	Acceleration = ScaleInputAcceleration(ConstrainInputAcceleration(InputVector));
	PerformMovement(DeltaTime, PathSpeedLimit);
}

FVector UCharacterMovementComponent::ConstrainInputAcceleration(const FVector& InputAcceleration) const
{
	return FVector(InputAcceleration.X, InputAcceleration.Y, 0.0f);
}

FVector UCharacterMovementComponent::ScaleInputAcceleration(const FVector& InputAcceleration) const
{
	return InputAcceleration.GetClampedToMaxSize(1.0f) * (MaxAcceleration * CmToWorld);
}

void UCharacterMovementComponent::PerformMovement(
	float DeltaTime, std::optional<float> PathSpeedLimit)
{
	if (MovementMode == ECharacterMovementMode::Falling)
	{
		DiscardRootMotion();
		PhysFalling(DeltaTime);
		PhysicsRotation(DeltaTime);
		UpdateComponentVelocity();
		return;
	}

	// 루트 모션은 회전까지 직접 정하므로 PhysicsRotation을 하지 않는다
	const FVector WalkStart = UpdatedComponent->GetWorldLocation();
	const bool bRootMotion = ApplyRootMotion(DeltaTime);
	if (!bRootMotion)
		PhysWalking(DeltaTime, PathSpeedLimit);

	MaintainFloor(WalkStart);
	if (IsMovingOnGround())
		Velocity.Z = 0.0f;

	if (!bRootMotion)
		PhysicsRotation(DeltaTime);
	UpdateComponentVelocity();
}

void UCharacterMovementComponent::PhysWalking(float DeltaTime, std::optional<float> PathSpeedLimit)
{
	CalcVelocity(DeltaTime, GroundFriction, BrakingDecelerationWalking * CmToWorld);
	Velocity.Z = 0.0f;

	if (PathSpeedLimit)
		Velocity = Velocity.GetClampedToMaxSize(*PathSpeedLimit);

	const FVector Delta = Velocity * DeltaTime;
	if (Delta.SizeSquared() <= SMALL_NUMBER)
		return;

	const FRotator Rotation = UpdatedComponent->GetWorldRotation();
	if (UsesPhysXGroundMovement())
		MoveAlongGeometryFloor(Delta, Rotation);
	else
		SafeMoveWithSlide(Delta, Rotation);
}

void UCharacterMovementComponent::PhysFalling(float DeltaTime)
{
	// 수평: 입력은 AirControl 비율만 쓰고, 마찰·제동은 없다 (UE FallingLateralFriction/BrakingDecelerationFalling = 0)
	const float VerticalSpeed = Velocity.Z;
	Velocity.Z = 0.0f;
	const FVector InputAcceleration = Acceleration;
	Acceleration = InputAcceleration * AirControl;
	CalcVelocity(DeltaTime, 0.0f, 0.0f);
	Acceleration = InputAcceleration;   // 회전(bOrientRotationToMovement)은 원래 입력 방향을 쓴다

	const FRotator Rotation = UpdatedComponent->GetWorldRotation();
	const FVector Horizontal = Velocity * DeltaTime;
	const bool bUseGeometry = UsesPhysXGroundMovement();

	if (!bUseGeometry && Horizontal.SizeSquared() > SMALL_NUMBER)
		SafeMoveWithSlide(Horizontal, Rotation);   // 벽에 막히면 미끄러진다 (Velocity.Z는 아직 0)

	// 수직: 중력 적분 (사다리꼴)
	const float GravityZ = -Gravity * GravityScale;   // 월드 단위 m/s²
	const float NewVerticalSpeed = std::max(VerticalSpeed + GravityZ * DeltaTime, -TerminalVelocity * CmToWorld);
	const float DeltaZ = 0.5f * (VerticalSpeed + NewVerticalSpeed) * DeltaTime;
	Velocity.Z = NewVerticalSpeed;

	if (bUseGeometry)
	{
		MoveInAirWithGeometry(Horizontal + FVector(0.0f, 0.0f, DeltaZ), Rotation);
		return;
	}

	if (DeltaZ > 0.0f)
	{
		// 올라가는 중: 천장에 막히면 SafeMoveWithSlide가 위쪽 속도를 없앤다
		SafeMoveWithSlide(FVector(0.0f, 0.0f, DeltaZ), Rotation);
		return;
	}

	// 내려가는 중: 이번 프레임에 발이 바닥을 지나치면 바닥 위에 세우고 착지
	FHitResult Floor;
	const float FallDistance = -DeltaZ;
	if (FindFloor(FallDistance + KINDA_SMALL_NUMBER, Floor))
	{
		if (Floor.bStartPenetrating)
		{
			SafeMoveWithSlide(FVector(0, 0, DeltaZ), Rotation);
			return;
		}
		const float Gap = Floor.Distance - GetCapsuleHalfHeight();   // 발과 바닥 사이 (음수면 이미 묻힘)
		if (Gap <= FallDistance)
		{
			MoveUpdatedComponent(FVector(0.0f, 0.0f, -Gap), Rotation, false, nullptr);
			if (IsWalkableRayFloor(Floor))
			{
				ProcessLanded(Floor);
			}
			else
			{
				// 발이 면에 닿은 뒤 남은 낙하 변위만 경사면을 따라 보낸다.
				const float RemainingFall = FallDistance - std::max(Gap, 0.0f);
				const FVector Slide = ComputeSlideVector(FVector(0, 0, -RemainingFall), 1.0f, Floor.ImpactNormal, Floor);
				SafeMoveWithSlide(Slide, Rotation);
				const float IntoSurface = Velocity.Dot(Floor.ImpactNormal);
				if (IntoSurface < 0.0f)
					Velocity = ComputeSlideVector(Velocity, 1.0f, Floor.ImpactNormal, Floor);
			}
			return;
		}
	}

	MoveUpdatedComponent(FVector(0.0f, 0.0f, DeltaZ), Rotation, false, nullptr);
}

void UCharacterMovementComponent::MaintainFloor(const FVector& WalkStart)
{
	if (UsesPhysXGroundMovement())
	{
		MaintainGeometryFloor();
		return;
	}

	if (!CanUseFloor()) return;

	FHitResult Floor;
	const float ExtraDistance = MaxStepHeight * CmToWorld;
	bool bHasFloor = FindFloor(ExtraDistance, Floor);
	if (bHasFloor && !Floor.bStartPenetrating && !IsWalkableRayFloor(Floor) &&
		Floor.Distance < GetCapsuleHalfHeight() && Floor.ImpactNormal.Z > KINDA_SMALL_NUMBER)
	{
		// 구 sweep이 허용한 보행 변위 중 급경사 안쪽으로 들어간 수평 성분만 되돌린다.
		const FVector Downhill = FVector(Floor.ImpactNormal.X, Floor.ImpactNormal.Y, 0).GetSafeNormal();
		const FVector WalkDelta = UpdatedComponent->GetWorldLocation() - WalkStart;
		const float IntoSlope = WalkDelta.Dot(Downhill);
		if (IntoSlope < -KINDA_SMALL_NUMBER)
		{
			FVector Correction = Downhill * -IntoSlope;
			Correction.Z = -std::max(WalkDelta.Z, 0.0f); // 같은 이동의 slide가 만든 상승도 취소한다.
			MoveUpdatedComponent(Correction, UpdatedComponent->GetWorldRotation(), true, nullptr);
			const float InwardSpeed = Velocity.Dot(Downhill);
			if (InwardSpeed < 0.0f)
				Velocity -= Downhill * InwardSpeed;
			bHasFloor = FindFloor(ExtraDistance, Floor);
		}
	}
	if (bHasFloor && IsWalkableRayFloor(Floor))
	{
		// 경사·계단을 따라 발을 바닥에 붙인다. 묻혀 있으면 위로 올린다
		const float Gap = Floor.Distance - GetCapsuleHalfHeight();
		if (std::abs(Gap) > KINDA_SMALL_NUMBER)
			MoveUpdatedComponent(FVector(0.0f, 0.0f, -Gap), UpdatedComponent->GetWorldRotation(), false, nullptr);
		return;
	}

	// 발밑에 바닥이 없다 (절벽 끝): 떨어진다
	if (GravityScale > 0.0f)
	{
		Velocity.Z = 0.0f;
		SetMovementMode(ECharacterMovementMode::Falling);
	}
}

bool UCharacterMovementComponent::IsWalkableRayFloor(const FHitResult& Hit) const
{
	return Hit.bBlockingHit && !Hit.bStartPenetrating && Hit.ImpactNormal.Z > KINDA_SMALL_NUMBER &&
		Hit.ImpactNormal.Z >= std::clamp(WalkableFloorZ, 0.0f, 1.0f);
}

bool UCharacterMovementComponent::FindFloor(float ExtraDistance, FHitResult& OutHit) const
{
	if (!CanUseFloor()) return false;

	// 반지름 0 Sweep = PhysX 씬의 충돌 표면을 향한 아래 방향 레이
	const FVector Start = UpdatedComponent->GetWorldLocation();
	const float TraceLength = GetCapsuleHalfHeight() + std::max(ExtraDistance, 0.0f);
	// UE FindFloor처럼 capsule의 object type과 response로 바닥을 찾는다.
	FCollisionQueryParams Params;
	FCollisionResponseParams ResponseParams;
	UpdatedComponent->InitSweepCollisionParams(Params, ResponseParams);
	return GetOwner()->GetWorld()->RaycastSingle(FRay(Start, FVector(0.0f, 0.0f, -1.0f)), OutHit, TraceLength, UpdatedComponent->GetCollisionObjectType(), Params, ResponseParams);
}

float UCharacterMovementComponent::GetCapsuleHalfHeight() const
{
	if (const UCapsuleComponent* Capsule = Cast<UCapsuleComponent>(UpdatedComponent))
		return Capsule->GetScaledCapsuleHalfHeight();
	return UpdatedComponent ? UpdatedComponent->GetCollisionRadius() : 0.0f;
}

bool UCharacterMovementComponent::CanUseFloor() const
{
	const AActor* Owner = GetOwner();
	return UpdatedComponent && Owner && Owner->GetActorEnableCollision() && Owner->GetWorld();
}

void UCharacterMovementComponent::SetMovementMode(ECharacterMovementMode NewMode)
{
	MovementMode = NewMode;
}

bool UCharacterMovementComponent::DoJump()
{
	if (!IsMovingOnGround() || !CanUseFloor() || JumpZVelocity <= 0.0f)
		return false;

	Velocity.Z = JumpZVelocity * CmToWorld;
	SetMovementMode(ECharacterMovementMode::Falling);
	return true;
}

void UCharacterMovementComponent::StopJumping()
{
	if (MovementMode == ECharacterMovementMode::Falling && !bLaunchActive && Velocity.Z > 0.0f)
		Velocity.Z *= 0.5f;
}

void UCharacterMovementComponent::Launch(const FVector& LaunchVelocity)
{
	Velocity = LaunchVelocity;
	bLaunchActive = true;
	SetMovementMode(ECharacterMovementMode::Falling);
}

void UCharacterMovementComponent::StopMovementImmediately()
{
	Super::StopMovementImmediately();
	bLaunchActive = false;
}

std::optional<FNavAgentProperties> UCharacterMovementComponent::GetNavigationAgentProperties() const
{
	const auto* Capsule = Cast<UCapsuleComponent>(UpdatedComponent);
	if (!Capsule)
		return std::nullopt;

	FNavAgentProperties Agent;
	Agent.AgentRadius = Capsule->GetScaledCapsuleRadius();
	Agent.AgentHeight = 2.0f * Capsule->GetScaledCapsuleHalfHeight();
	if (!std::isfinite(Agent.AgentRadius) || Agent.AgentRadius < 0.0f ||
		!std::isfinite(Agent.AgentHeight) || Agent.AgentHeight <= 0.0f)
		return std::nullopt;

	if (UsesPhysXGroundMovement())
	{
		Agent.MaxStepHeight = GetStepHeightWorld();
		Agent.WalkbleFloorAngle = GetWalkableFloorAngle();
	}
	else
	{
		Agent.MaxStepHeight = 0.0f;
		Agent.WalkbleFloorAngle = std::isfinite(WalkableFloorZ)
			? std::acos(std::clamp(WalkableFloorZ, 0.0f, 1.0f)) * (180.0f / PI)
			: 0.0f;
	}
	return Agent;
}

std::optional<FVector> UCharacterMovementComponent::GetNavigationFeetLocation() const
{
	const auto* Capsule = Cast<UCapsuleComponent>(UpdatedComponent);
	if (!Capsule)
		return std::nullopt;

	const FVector Center = Capsule->GetWorldLocation();

	if (UsesPhysXGroundMovement() && IsMovingOnGround())
	{
		FHitResult Floor;
		if (FindGeometryFloor(Center, GetStepHeightWorld() + 0.03f, Floor))
		{
			const FVector Offset = Center - Floor.ImpactPoint;
			const FVector& N = Floor.ImpactNormal;
			const float SurfaceZ =
				Floor.ImpactPoint.Z - (N.X * Offset.X + N.Y * Offset.Y) / N.Z;

			return FVector(Center.X, Center.Y, SurfaceZ);
		}
	}

	return Center
		- FVector(0.0f, 0.0f, Capsule->GetScaledCapsuleHalfHeight());
}

void UCharacterMovementComponent::ProcessLanded(const FHitResult& Hit)
{
	Velocity.Z = 0.0f;
	bLaunchActive = false;
	SetMovementMode(ECharacterMovementMode::Walking);

	if (ACharacter* Character = Cast<ACharacter>(PawnOwner))
		Character->Landed(Hit);
}

void UCharacterMovementComponent::DiscardRootMotion()
{
	const ACharacter* Character = Cast<ACharacter>(PawnOwner);
	USkeletalMeshComponent* Mesh = Character ? Character->SkeletalMeshComponent : nullptr;
	if (Mesh && Mesh->HasPendingRootMotion())
		Mesh->ConsumeRootMotion();
}

bool UCharacterMovementComponent::ApplyRootMotion(float DeltaTime)
{
	const ACharacter* Character = Cast<ACharacter>(PawnOwner);
	USkeletalMeshComponent* Mesh = Character ? Character->SkeletalMeshComponent : nullptr;
	if (!Mesh || !Mesh->HasPendingRootMotion())
	{
		return false;
	}

	// 월드 공간 delta. 걷기 중이므로 UE처럼 수직 이동은 버린다
	const FTransform Delta = Mesh->ConsumeRootMotion();
	const FVector Move(Delta.Location.X, Delta.Location.Y, 0.0f);
	Velocity = Move * (1.0f / DeltaTime);   // 애니메이션 등에서 속도를 읽을 수 있게 남긴다

	// Root Motion의 전체 회전을 현재 회전 앞에 곱해 누적한다 (Pitch, Yaw, Roll).
	const FQuat NewQuat = (Delta.Rotation * FQuat(UpdatedComponent->GetWorldRotation())).Normalized();
	const FRotator NewRotation = NewQuat.ToFRotator();

	if (Move.SizeSquared() > SMALL_NUMBER)
	{

		if (UsesPhysXGroundMovement())
			MoveAlongGeometryFloor(Move, NewRotation);
		else
			SafeMoveWithSlide(Move, NewRotation);   // Sweep: 벽에 막힌다
	}
	else
	{
		MoveUpdatedComponent(FVector::ZeroVector, NewRotation, false, nullptr);
	}

	UpdateComponentVelocity();
	return true;
}

namespace
{
	// UE FMath::FixedTurn: Current에서 Desired로 최단 방향으로 최대 DeltaRate도까지만 돈다
	float FixedTurn(float Current, float Desired, float DeltaRate)
	{
		if (DeltaRate <= 0.0f) return Current;
		const float Delta = FMath::UnwindDegrees(Desired - Current);
		if (std::abs(Delta) <= DeltaRate) return Desired;
		return FMath::NormalizeAxis(Current + (Delta > 0.0f ? DeltaRate : -DeltaRate));
	}
}

void UCharacterMovementComponent::PhysicsRotation(float DeltaTime)
{
	if (!bOrientRotationToMovement || !UpdatedComponent) return;

	const FRotator CurrentRotation = UpdatedComponent->GetWorldRotation();
	const FRotator DesiredRotation = ComputeOrientToMovementRotation(CurrentRotation);

	// 캐릭터는 수직을 유지한다 (UE ShouldRemainVertical): Pitch/Roll은 0, Yaw만 RotationRate로 돌린다
	FRotator NewRotation(0.0f, FixedTurn(CurrentRotation.Yaw, DesiredRotation.Yaw, RotationRate.Yaw * DeltaTime), 0.0f);
	if (std::abs(FMath::UnwindDegrees(NewRotation.Yaw - CurrentRotation.Yaw)) <= KINDA_SMALL_NUMBER &&
		std::abs(CurrentRotation.Pitch) <= KINDA_SMALL_NUMBER
		&& std::abs(CurrentRotation.Roll) <= KINDA_SMALL_NUMBER)
		return;

	// 위치는 그대로, 회전만 바꾼다
	MoveUpdatedComponent(FVector::ZeroVector, NewRotation, false, nullptr);
}

FRotator UCharacterMovementComponent::ComputeOrientToMovementRotation(const FRotator& CurrentRotation) const
{
	if (Acceleration.SizeSquared() < KINDA_SMALL_NUMBER * KINDA_SMALL_NUMBER)
		return CurrentRotation;

	FRotator Result;
	Result.LookDirection(Acceleration);
	return Result;
}

void UCharacterMovementComponent::CalcVelocity(float DeltaTime, float Friction, float BrakingDeceleration)
{
	if (Acceleration.SizeSquared() > SMALL_NUMBER)
	{
		// UE와 같이 가속 방향이 아닌 속도 성분을 Friction만큼 깎아 방향 전환을 빠르게 한다
		const float Speed = Velocity.Size();
		const FVector AccelDir = Acceleration.GetSafeNormal();
		Velocity = Velocity - (Velocity - AccelDir * Speed) * std::min(DeltaTime * Friction, 1.0f);
		Velocity = Velocity + Acceleration * DeltaTime;
		Velocity = Velocity.GetClampedToMaxSize(MaxWalkSpeed * CmToWorld);
		return;
	}

	// 입력이 없으면 Friction 비율 감속 + 일정 감속. 0을 넘어 반대로 가지 않게 멈춘다
	const float Speed = Velocity.Size();
	if (Speed <= KINDA_SMALL_NUMBER)
	{
		Velocity = FVector::ZeroVector;
		return;
	}
	const float NewSpeed = std::max(Speed - (Speed * Friction + BrakingDeceleration) * DeltaTime, 0.0f);
	Velocity = Velocity * (NewSpeed / Speed);
}

FVector UCharacterMovementComponent::ComputeSlideVector(const FVector& Delta, float Time, const FVector& Normal, const FHitResult& Hit) const
{
	const FVector Slide = Super::ComputeSlideVector(Delta, Time, Normal, Hit);
	const float IntendedZ = Delta.Z * Time;
	if (!IsFalling() || Slide.Z <= 0.0f || Slide.Z <= IntendedZ + KINDA_SMALL_NUMBER)
		return Slide;

	// UE HandleSlopeBoosting: 원래 상승량만 허용하고, 남은 수평 성분은 면을 따라 보낸다.
	const FVector Limited = IntendedZ > 0.0f ? Slide * (IntendedZ / Slide.Z) : FVector::ZeroVector;
	const FVector RemainderXY(Slide.X - Limited.X, Slide.Y - Limited.Y, 0.0f);
	const FVector NormalXY = FVector(Normal.X, Normal.Y, 0.0f).GetSafeNormal();
	return Limited + Super::ComputeSlideVector(RemainderXY, 1.0f, NormalXY, Hit);
}

void UCharacterMovementComponent::SafeMoveWithSlide(const FVector& Delta, const FRotator& NewRotation)
{
	FHitResult Hit(1.0f);
	if (SafeMoveUpdatedComponent(Delta, NewRotation, Hit)) return;

	if (Hit.bStartPenetrating) return;

	HandleImpact(Hit, 0.0f, Delta);

	// 벽으로 들어가는 속도 성분을 없애고 남은 이동을 표면을 따라 한 번 더 시도한다
	const FVector Normal = Hit.Normal;
	const float VDotN = Velocity.Dot(Normal);
	if (VDotN < 0.0f)
		Velocity = IsFalling() ? ComputeSlideVector(Velocity, 1.0f, Normal, Hit) : Velocity - Normal * VDotN;

	const FVector Slide = ComputeSlideVector(Delta, 1.0f - Hit.Time, Normal, Hit);
	if (Slide.SizeSquared() > SMALL_NUMBER)
		MoveUpdatedComponent(Slide, NewRotation, true, &Hit);
}
