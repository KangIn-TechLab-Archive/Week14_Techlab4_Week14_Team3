#pragma once

#include "ActorComponent.h"
#include "Containers/Array.h"
#include "Math/Vector.h"

#include <optional>

#include "PathFollowingComponent.generated.h"


class UCharacterMovementComponent;
enum class ENavPathStatus : uint8;

enum class ENavMoveState : uint8
{
	Idle,
	Following,
	Reached,
	Blocked,
	Cancelled,
};

struct FPathMoveIntent
{
	FVector Direction = FVector::ZeroVector;
	float MaxSpeed = 0.0f; // m/s
	uint64 RequestId = 0;
};

UCLASS()
class UPathFollowingComponent : public UActorComponent
{
	GENERATED_BODY()

public:
	ENavPathStatus RequestMoveTo(const FVector& Goal);
	void CancelMove();

	ENavMoveState GetMoveState() const { return MoveState; }

	std::optional<FPathMoveIntent> PrepareMove(
		UCharacterMovementComponent& Movement, float DeltaTime);

	void OnMovementUpdated(
		UCharacterMovementComponent& Movement,
		uint64 RequestId,
		float DeltaTime);

	void EndPlay() override;

protected:
	void OnUnregister() override;

private:
	struct FActivePath
	{
		TArray<FVector> Corners;
		FVector ProjectedGoal = FVector::ZeroVector;
		int32 NextCornerIndex = 0;
		uint64 NavMeshVersion = 0;
		uint64 RequestId = 0;
		float ProgressReferenceDistance = 0.0f;
		float NoProgressTime = 0.0f;

		const FVector& GetCurrentTarget() const;
		void AdvanceReachedCorners(const FVector& Feet);
	};

	UCharacterMovementComponent* ResolveCharacterMovement() const;
	void FinishMove(ENavMoveState FinalState);

	std::optional<FActivePath> ActivePath;
	ENavMoveState MoveState = ENavMoveState::Idle;
	uint64 LastRequestId = 0;
};
