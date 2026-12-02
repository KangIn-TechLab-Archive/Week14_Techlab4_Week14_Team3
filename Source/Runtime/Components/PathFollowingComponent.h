#pragma once

#include "ActorComponent.h"
#include "Containers/Array.h"
#include "Math/Vector.h"
#include "Navigation/NavigationSystem.h"

#include <optional>

#include "PathFollowingComponent.generated.h"


class UCharacterMovementComponent;

UENUM()
enum class ENavAgentSelectionMode : uint8
{
	AutoMatch,
	ExplicitPreset,
};

USTRUCT()
struct FNavFollowerSettings
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere)
	ENavAgentSelectionMode SelectionMode = ENavAgentSelectionMode::AutoMatch;
	UPROPERTY(EditAnywhere)
	FString PresetId;
	UPROPERTY(EditAnywhere)
	bool bUpdateWithCollision = true;
	UPROPERTY(EditAnywhere)
	float AgentRadius = 0.50f;
	UPROPERTY(EditAnywhere)
	float AgentHeight = 2.00f;
	UPROPERTY(EditAnywhere)
	FNavQueryFilterReference DefaultQueryFilter;
};

enum class ENavMoveState : uint8
{
	Idle,
	Following,
	Reached,
	Blocked,
	Cancelled,
};

struct FNavMoveRequest
{
	FVector Goal = FVector::ZeroVector;
	FNavQueryFilterSelection FilterSelection;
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
	ENavPathStatus RequestMoveTo(const FNavMoveRequest& Request);
	void CancelMove();

	ENavMoveState GetMoveState() const { return MoveState; }
	const FNavFollowerSettings& GetNavigationSettings() const { return Navigation; }
	void SetNavigationSettings(const FNavFollowerSettings& InSettings) { Navigation = InSettings; }
	std::optional<FNavAgentProperties> GetCollisionAgent() const;
	FNavDataResolution GetResolvedNavData() const;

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
	UPROPERTY(EditAnywhere)
	FNavFollowerSettings Navigation;

	struct FActivePath
	{
		TArray<FVector> Corners;
		TArray<uint64> CorridorPolygons;
		TArray<int32> CornerCorridorIndices;
		bool bHasStartCorner = false;
		FVector ProjectedGoal = FVector::ZeroVector;
		FNavMoveRequest Request;
		FNavQueryFilterReference ComponentFilterAtLastCheck;
		uint64 ExcludedAreaMask = 0;
		uint64 QueryAssetRevision = 0;
		uint64 NavRegistryRevision = 0;
		int32 NextCornerIndex = 0;
		int32 FarthestCorridorIndex = INDEX_NONE;
		uint64 LastFloorPolygon = 0;
		FNavDataHandle NavData;
		FNavAgentSelection Selection;
		std::optional<FNavAgentProperties> CollisionAgent;
		uint64 RequestId = 0;
		float ProgressReferenceDistance = 0.0f;
		float NoProgressTime = 0.0f;

		const FVector& GetCurrentTarget() const;
		void AdvanceReachedCorners(const FVector& Feet, int32 CorridorIndex);
		bool UpdateLocation(const FNavigationSystem& System, const FVector& Feet);
		float GetRemainingHorizontalDistance(const FVector& Feet) const;
	};

	UCharacterMovementComponent* ResolveCharacterMovement() const;
	FNavAgentSelection GetAgentSelection(const std::optional<FNavAgentProperties>& CollisionAgent) const;
	void FinishMove(ENavMoveState FinalState);

	std::optional<FActivePath> ActivePath;
	ENavMoveState MoveState = ENavMoveState::Idle;
	uint64 LastRequestId = 0;
	mutable uint64 CachedRegistryRevision = 0;
	mutable FNavAgentSelection CachedSelection;
	mutable FNavDataResolution CachedResolution;
};
