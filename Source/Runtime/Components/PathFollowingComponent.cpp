#include "EnginePCH.h"
#include "PathFollowingComponent.h"

#include "Components/CharacterMovementComponent.h"
#include "Engine/World.h"
#include "GameFramework/Character.h"
#include "Math/EngineMath.h"
#include "Navigation/NavigationSystem.h"
#include "UObject/Casts.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace
{
	constexpr float CornerTolerance = 0.10f;
	constexpr float GoalHorizontalTolerance = 0.20f;
	constexpr float RequiredProgress = 0.05f;
	constexpr float BlockedTimeout = 0.75f;

	FVector HorizontalOffset(const FVector& From, const FVector& To)
	{
		return FVector(To.X - From.X, To.Y - From.Y, 0.0f);
	}

	bool IsWithinHorizontalTolerance(
		const FVector& Feet, const FVector& Target, float HorizontalTolerance)
	{
		return HorizontalOffset(Feet, Target).SizeSquared()
			<= HorizontalTolerance * HorizontalTolerance;
	}

	bool HasPassedCorner(
		const FVector& Feet,
		const FVector& SegmentStart,
		const FVector& Corner)
	{
		const FVector SegmentDirection =
			HorizontalOffset(SegmentStart, Corner).GetSafeNormal();

		if (SegmentDirection.SizeSquared() <= SMALL_NUMBER)
		{
			return false;
		}

		const FVector CornerToFeet = HorizontalOffset(Corner, Feet);
		const float AlongSegment = CornerToFeet.Dot(SegmentDirection);
		const FVector LateralOffset = CornerToFeet - SegmentDirection * AlongSegment;

		return AlongSegment >= 0.0f &&
			LateralOffset.SizeSquared() <= CornerTolerance * CornerTolerance;
	}
}

const FVector& UPathFollowingComponent::FActivePath::GetCurrentTarget() const
{
	if (NextCornerIndex == Corners.Num() - 1)
		return ProjectedGoal;

	return Corners[NextCornerIndex];
}

float UPathFollowingComponent::FActivePath::GetRemainingHorizontalDistance(
	const FVector& Feet) const
{
	const int32 LastCornerIndex = Corners.Num() - 1;
	float RemainingDistance = HorizontalOffset(Feet, GetCurrentTarget()).Size();

	for (int32 Index = NextCornerIndex; Index < LastCornerIndex; ++Index)
	{
		const FVector& SegmentEnd = (Index + 1 == LastCornerIndex)
			? ProjectedGoal
			: Corners[Index + 1];

		RemainingDistance += HorizontalOffset(Corners[Index], SegmentEnd).Size();
	}

	return RemainingDistance;
}

void UPathFollowingComponent::FActivePath::AdvanceReachedCorners(
	const FVector& Feet, int32 CorridorIndex)
{
	if (CorridorIndex == INDEX_NONE)
		return;

	const int32 LastCornerIndex = Corners.Num() - 1;

	while (NextCornerIndex < LastCornerIndex)
	{
		const FVector& Corner = Corners[NextCornerIndex];
		const int32 EnteringPolygonIndex = CornerCorridorIndices[NextCornerIndex];
		const bool bReached = IsWithinHorizontalTolerance(Feet, Corner, CornerTolerance);
		// Both corridor polygons bordering the portal count when the feet reach its corner.
		const bool bAtPortal = CorridorIndex == EnteringPolygonIndex ||
			CorridorIndex == EnteringPolygonIndex - 1;
		const bool bPassed = CorridorIndex == EnteringPolygonIndex && NextCornerIndex > 0 &&
			HasPassedCorner(Feet, Corners[NextCornerIndex - 1], Corner);
		if (CorridorIndex <= EnteringPolygonIndex && !(bAtPortal && bReached) && !bPassed)
			break;

		++NextCornerIndex;
	}
}

bool UPathFollowingComponent::FActivePath::UpdateLocation(
	const FNavigationSystem& System, const FVector& Feet)
{
	const int32 LastCornerIndex = Corners.Num() - 1;
	const bool bEnteringPath = bHasStartCorner && NextCornerIndex == 0 && LastCornerIndex > 0;
	const bool bNearStart = bEnteringPath &&
		IsWithinHorizontalTolerance(Feet, Corners[0], CornerTolerance);
	const bool bNearGoal = !bEnteringPath &&
		IsWithinHorizontalTolerance(Feet, ProjectedGoal, GoalHorizontalTolerance);
	uint64 TargetPolygon = 0;
	if (bNearStart)
		TargetPolygon = CorridorPolygons[0];
	else if (bNearGoal)
		TargetPolygon = CorridorPolygons.Last();

	const auto Floor = System.FindPathFloor(
		NavData, Feet, CollisionAgent->AgentHeight, LastFloorPolygon,
		TargetPolygon, bNearStart ? CornerTolerance : GoalHorizontalTolerance);
	if (!Floor)
		return false;

	LastFloorPolygon = Floor->Polygon;
	const bool bAllowedFloor = !(ExcludedAreaMask & (uint64{1} << Floor->Area));
	const int32 CorridorIndex = bAllowedFloor ? CorridorPolygons.Find(Floor->Polygon) : INDEX_NONE;
	const int32 PreviousCornerIndex = NextCornerIndex;
	if (bEnteringPath && bNearStart && Floor->bOnTargetSurface && bAllowedFloor)
		++NextCornerIndex;
	if (!bEnteringPath || NextCornerIndex != PreviousCornerIndex)
		AdvanceReachedCorners(Feet, CorridorIndex);
	if (NextCornerIndex != PreviousCornerIndex || CorridorIndex > FarthestCorridorIndex)
	{
		FarthestCorridorIndex = std::max(FarthestCorridorIndex, CorridorIndex);
		ProgressReferenceDistance = HorizontalOffset(Feet, GetCurrentTarget()).Size();
		NoProgressTime = 0.0f;
	}

	return bNearGoal && NextCornerIndex == LastCornerIndex && Floor->bOnTargetSurface && bAllowedFloor;
}

UCharacterMovementComponent*
UPathFollowingComponent::ResolveCharacterMovement() const
{
	auto* Character = Cast<ACharacter>(GetOwner());
	return Character ? Character->GetCharacterMovement() : nullptr;
}

std::optional<FNavAgentProperties> UPathFollowingComponent::GetCollisionAgent() const
{
	const auto* Movement = ResolveCharacterMovement();
	return Movement ? Movement->GetNavigationAgentProperties() : std::nullopt;
}

FNavAgentSelection UPathFollowingComponent::GetAgentSelection(
	const std::optional<FNavAgentProperties>& CollisionAgent) const
{
	FNavAgentSelection Selection;
	Selection.bRequiresAgent = true;
	Selection.Agent = CollisionAgent;
	if (Navigation.SelectionMode == ENavAgentSelectionMode::ExplicitPreset)
	{
		FGuid Id;
		FNavAgentPreset::ParseId(Navigation.PresetId, Id);
		Selection.ExplicitPreset = Id;
	}
	if (Selection.Agent && !Navigation.bUpdateWithCollision)
	{
		if (!std::isfinite(Navigation.AgentRadius) || !std::isfinite(Navigation.AgentHeight) ||
			Navigation.AgentRadius < Selection.Agent->AgentRadius ||
			Navigation.AgentHeight < Selection.Agent->AgentHeight)
		{
			Selection.Agent.reset();
		}
		else
		{
			Selection.Agent->AgentRadius = Navigation.AgentRadius;
			Selection.Agent->AgentHeight = Navigation.AgentHeight;
		}
	}
	return Selection;
}

FNavDataResolution UPathFollowingComponent::GetResolvedNavData() const
{
	const UWorld* World = GetWorld();
	if (!World)
		return {};

	const auto& System = World->GetNavigationSystem();
	const auto Selection = GetAgentSelection(GetCollisionAgent());
	if (ActivePath && ActivePath->Selection == Selection && System.IsNavDataCurrent(ActivePath->NavData))
		return {ENavPathStatus::Success, ActivePath->NavData};

	if (CachedRegistryRevision != System.GetRegistryRevision() || CachedSelection != Selection)
	{
		CachedRegistryRevision = System.GetRegistryRevision();
		CachedSelection = Selection;
		CachedResolution = System.ResolveNavData(Selection);
	}
	return CachedResolution;
}
ENavPathStatus UPathFollowingComponent::RequestMoveTo(const FVector& Goal)
{
	FNavMoveRequest Request;
	Request.Goal = Goal;
	return RequestMoveTo(Request);
}

ENavPathStatus UPathFollowingComponent::RequestMoveTo(const FNavMoveRequest& Request)
{
	// Request can refer to ActivePath, which CancelMove clears.
	const FNavMoveRequest Requested = Request;
	CancelMove();

	UWorld* World = GetWorld();
	auto* Movement = ResolveCharacterMovement();
	if (!HasBegunPlay() || !World || !Movement ||
		Movement->GetWorld() != World ||
		!Movement->IsComponentTickEnabled() ||
		World->IsPendingDestroy(GetOwner()))
	{
		return ENavPathStatus::QueryFailed;
	}

	const auto Collision = Movement->GetNavigationAgentProperties();
	const auto Selection = GetAgentSelection(Collision);
	const auto Feet = Movement->GetNavigationFeetLocation();
	if (!Feet || !Collision)
		return ENavPathStatus::InvalidAgent;

	auto& System = World->GetNavigationSystem();
	const FPathFindingQuery Query{
		*Feet, Requested.Goal, Selection,
		Requested.FilterSelection, Navigation.DefaultQueryFilter
	};

	FPathFindingResult Result = System.FindPath(Query);
	if (Result.Status == ENavPathStatus::Success &&
		(!Result.ProjectedGoal || Result.Corners.IsEmpty() || Result.CorridorPolygons.IsEmpty() ||
			Result.CornerCorridorIndices.Num() != Result.Corners.Num()))
	{
		Result.Status = ENavPathStatus::QueryFailed;
	}

	const uint64 RequestId =
		Result.Status == ENavPathStatus::Success ? ++LastRequestId : 0;
	System.SetPathDebugData({ Query, Result, GetUUID(), RequestId });
	if (Result.Status != ENavPathStatus::Success)
		return Result.Status;

	FActivePath& Path = ActivePath.emplace();
	Path.Corners = std::move(Result.Corners);
	Path.CorridorPolygons = std::move(Result.CorridorPolygons);
	Path.CornerCorridorIndices = std::move(Result.CornerCorridorIndices);
	Path.bHasStartCorner = Result.bHasStartCorner;
	Path.ProjectedGoal = *Result.ProjectedGoal;
	Path.NavData = Result.NavData;
	Path.Selection = Selection;
	Path.CollisionAgent = Collision;
	Path.Request = Requested;
	Path.ComponentFilterAtLastCheck = Query.ComponentDefaultFilter;
	Path.ExcludedAreaMask = Result.ExcludedAreaMask;
	Path.QueryAssetRevision = System.GetQueryAssetRevision();
	Path.NavRegistryRevision = System.GetRegistryRevision();
	Path.RequestId = RequestId;
	Path.ProgressReferenceDistance =
		HorizontalOffset(*Feet, Path.GetCurrentTarget()).Size();
	MoveState = ENavMoveState::Following;

	return ENavPathStatus::Success;
}

std::optional<FPathMoveIntent> UPathFollowingComponent::PrepareMove(
	UCharacterMovementComponent& Movement, float DeltaTime)
{
	if (!ActivePath || DeltaTime <= 0.0f)
		return std::nullopt;

	const UWorld* World = GetWorld();
	if (!World || World->GetNavigationSystem().GetLevelGeneration() != ActivePath->NavData.LevelGeneration)
	{
		FinishMove(ENavMoveState::Cancelled);
		return std::nullopt;
	}

	if (!Movement.IsMovingOnGround())
		return std::nullopt;

	const auto& System = World->GetNavigationSystem();
	const auto Collision = Movement.GetNavigationAgentProperties();
	const auto Selection = GetAgentSelection(Collision);

	bool bReplan = !System.IsNavDataCurrent(ActivePath->NavData) ||
		ActivePath->CollisionAgent != Collision ||
		ActivePath->Selection != Selection;

	if (!bReplan &&
		(ActivePath->QueryAssetRevision != System.GetQueryAssetRevision() ||
			ActivePath->NavRegistryRevision != System.GetRegistryRevision() ||
			ActivePath->ComponentFilterAtLastCheck != Navigation.DefaultQueryFilter))
	{
		FNavResolvedQueryFilter Policy;
		const bool bValid = System.ResolveQueryFilter(
			ActivePath->NavData.PresetId, ActivePath->Request.FilterSelection,
			Navigation.DefaultQueryFilter, Policy);

		bReplan = !bValid || Policy.ExcludedAreaMask != ActivePath->ExcludedAreaMask;

		if (!bReplan)
		{
			ActivePath->QueryAssetRevision = System.GetQueryAssetRevision();
			ActivePath->NavRegistryRevision = System.GetRegistryRevision();
			ActivePath->ComponentFilterAtLastCheck = Navigation.DefaultQueryFilter;
		}
	}

	if (bReplan)
	{
		const FNavMoveRequest Retry = ActivePath->Request;
		if (RequestMoveTo(Retry) != ENavPathStatus::Success)
			return std::nullopt;
	}

	const auto Feet = Movement.GetNavigationFeetLocation();
	if (!Feet)
	{
		FinishMove(ENavMoveState::Cancelled);
		return std::nullopt;
	}

	FActivePath& Path = *ActivePath;
	if (Path.UpdateLocation(System, *Feet))
	{
		FinishMove(ENavMoveState::Reached);
		return std::nullopt;
	}

	const FVector Offset = HorizontalOffset(*Feet, Path.GetCurrentTarget());
	const float WalkSpeed = std::max(0.0f, Movement.MaxWalkSpeed * CmToWorld);
	const float BrakingDeceleration =
		Movement.BrakingDecelerationWalking * CmToWorld;
	const bool bLastSegment = Path.NextCornerIndex == Path.Corners.Num() - 1;

	float SpeedLimit = WalkSpeed;

	if (BrakingDeceleration > 0.0f)
	{
		const float RemainingDistance = Path.GetRemainingHorizontalDistance(*Feet);
		const float BrakingSpeed =
			std::sqrt(2.0f * BrakingDeceleration * RemainingDistance);

		SpeedLimit = std::min(SpeedLimit, BrakingSpeed);
	}

	if (bLastSegment)
		SpeedLimit = std::min(SpeedLimit, Offset.Size() / DeltaTime);

	return FPathMoveIntent{ Offset.GetSafeNormal(), SpeedLimit, Path.RequestId };
}

void UPathFollowingComponent::OnMovementUpdated(
	UCharacterMovementComponent& Movement, uint64 RequestId, float DeltaTime)
{
	if (!ActivePath || ActivePath->RequestId != RequestId ||
		DeltaTime <= 0.0f || !Movement.IsMovingOnGround())
	{
		return;
	}

	UWorld* World = GetWorld();
	const auto Feet = Movement.GetNavigationFeetLocation();
	if (!World || !Feet)
	{
		FinishMove(ENavMoveState::Cancelled);
		return;
	}

	FActivePath& Path = *ActivePath;
	const int32 PreviousCorner = Path.NextCornerIndex;
	const int32 PreviousCorridorIndex = Path.FarthestCorridorIndex;
	if (Path.UpdateLocation(World->GetNavigationSystem(), *Feet))
	{
		FinishMove(ENavMoveState::Reached);
		return;
	}

	if (Path.NextCornerIndex != PreviousCorner || Path.FarthestCorridorIndex != PreviousCorridorIndex)
		return;

	const float Distance = HorizontalOffset(*Feet, Path.GetCurrentTarget()).Size();
	if (Path.ProgressReferenceDistance - Distance >= RequiredProgress)
	{
		Path.ProgressReferenceDistance = Distance;
		Path.NoProgressTime = 0.0f;
		return;
	}

	Path.NoProgressTime += DeltaTime;
	if (Path.NoProgressTime >= BlockedTimeout)
	{
		KRS_LOG(Info, "Navigation: blocked at ({}, {}, {})",
			Feet->X, Feet->Y, Feet->Z);
		World->GetNavigationSystem().MarkPathBlocked(
			GetUUID(), Path.RequestId, *Feet);
		FinishMove(ENavMoveState::Blocked);
	}
}

void UPathFollowingComponent::CancelMove()
{
	if (ActivePath)
		FinishMove(ENavMoveState::Cancelled);
}

void UPathFollowingComponent::FinishMove(ENavMoveState FinalState)
{
	ActivePath.reset();
	MoveState = FinalState;

	auto* Movement = ResolveCharacterMovement();
	if (Movement && Movement->IsRegistered() && Movement->IsMovingOnGround())
		Movement->StopMovementImmediately();
}

void UPathFollowingComponent::EndPlay()
{
	CancelMove();
	Super::EndPlay();
}

void UPathFollowingComponent::OnUnregister()
{
	CancelMove();
	CachedRegistryRevision = 0;
	Super::OnUnregister();
}
