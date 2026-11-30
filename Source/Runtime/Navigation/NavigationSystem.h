#pragma once

#include "Containers/Array.h"
#include "Core/Types.h"
#include "Math/Vector.h"
#include "Navigation/NavMeshBuildDebug.h"

#include <optional>

class UWorld;
struct FNavMeshData;
class AActor;
class ARecastNavMesh;

struct FNavAgentProperties
{
	float AgentRadius = 0.50f;
	float AgentHeight = 2.00f;
	float WalkbleFloorAngle = 45.0f;
	float MaxStepHeight = 0.45f;
};

struct FNavBuildSettings
{
	float CellSize = 0.10f;
	float CellHeight = 0.025f;
	int32 TileSizeCells = 128;
};

struct FNavMeshBake
{
	FVector Origin = FVector::ZeroVector; // Recast 좌표계
	FNavBuildSettings Settings;
	FNavAgentProperties Agent;
	TArray<TArray<uint8>> Tiles;
};

struct FNavMeshDebugGeometry
{
	TArray<FVector> FaceVertices;
	TArray<FVector> BoundaryVertices;
};

enum class ENavPathStatus : uint8
{
	Success,
	NoNavMesh,
	StartProjectionFailed,
	GoalProjectionFailed,
	PartialPath,
	QueryFailed,
};

struct FPathFindingQuery
{
	FVector Start = FVector::ZeroVector;
	FVector Goal = FVector::ZeroVector;
};

struct FPathFindingResult
{
	ENavPathStatus Status = ENavPathStatus::QueryFailed;
	uint64 NavMeshVersion = 0;
	std::optional<FVector> ProjectedStart;
	std::optional<FVector> ProjectedGoal;
	TArray<FVector> Corners;
};

struct FNavPathDebugData
{
	FPathFindingQuery Query;
	FPathFindingResult Result;

	uint32 FollowerId = 0;
	uint64 MoveRequestId = 0;
	std::optional<FVector> BlockedPosition;
};

class FNavigationSystem
{
public:
	//FNavigationSystem();
	//~FNavigationSystem();

	// 월드의 현재 레벨에서 지오메트리와 에이전트 설정을 읽어 NavMesh를 빌드하고 활성화한다.
	// 빌드에 실패하면 기존 데이터도 비우고 false를 반환한다.
	bool BuildNavigation(UWorld& World, bool bCaptureBuildDebug = false);

	void RestoreNavigation(const UWorld& World);
	void CopyBuildDebugFrom(const FNavigationSystem& Source);
	void UnregisterNavData(const AActor* Actor);

	// 활성 NavMesh, 쿼리, 디버그 지오메트리를 해제한다.
	// 활성 데이터가 있었을 때만 버전을 올린다.
	void ResetNavigation();

	const ARecastNavMesh* GetMainNavData() const { return MainNavData; }
	const FNavMeshDebugGeometry* GetDebugGeometry() const;
	uint64 GetNavMeshVersion() const { return NavMeshVersion; }

	FNavMeshBuildDebugCapture* GetBuildDebugData() { return BuildDebugData.get(); }
	const FNavMeshBuildDebugCapture* GetBuildDebugData() const { return BuildDebugData.get(); }

	// 월드 스레드에서 동기 호출한다.
	FPathFindingResult FindPath(const FPathFindingQuery& Request) const;
	void SetPathDebugData(FNavPathDebugData Data);
	const FNavPathDebugData* GetPathDebugData() const;
	
	void MarkPathBlocked(uint32 FollowerId, uint64 MoveRequestId, const FVector& Position);

private:

private:
	ARecastNavMesh* MainNavData = nullptr;
	uint64 NavMeshVersion = 0;

	TUniquePtr<FNavMeshBuildDebugCapture> BuildDebugData;
	std::optional<FNavPathDebugData> LastPathDebug;
};
