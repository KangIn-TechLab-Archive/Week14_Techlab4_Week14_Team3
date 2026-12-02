#pragma once

#include "Containers/Array.h"
#include "Core/Types.h"
#include "Math/Vector.h"
#include "Navigation/NavAgentPreset.h"
#include "Navigation/NavMeshBuildDebug.h"
#include "Serialization/StructuredArchive.h"

#include <optional>
#include <array>

class UWorld;
struct FNavMeshData;
class AActor;
class ARecastNavMesh;

struct FNavMeshBake
{
	FVector Origin = FVector::ZeroVector; // Recast 좌표계
	FNavBuildSettings Settings;
	FNavAgentProperties Agent;
	TArray<TArray<uint8>> Tiles;
	FString AreaInputSignature;
};

struct FNavMeshDebugGeometry
{
	TArray<FVector> FaceVertices;
	TArray<uint8> FaceAreas;
	TArray<FVector> BoundaryVertices;
	std::array<uint64, 64> AreaPolygonCounts{};
};

enum class ENavPathStatus : uint8
{
	Success,
	NoNavMesh,
	StartProjectionFailed,
	GoalProjectionFailed,
	PartialPath,
	QueryFailed,
	InvalidAgent,
	NoCompatiblePreset,
	PresetNotBuilt,
	PresetNotFound,
	PresetDisabled,
	IncompatiblePreset,
	InvalidQueryFilter,
	StartAreaExcluded,
	GoalAreaExcluded,
};

const char* GetNavPathStatusName(ENavPathStatus Status);

struct FNavAgentSelection
{
	std::optional<FNavAgentProperties> Agent;
	// An engaged optional with an invalid GUID represents an explicit selection with no valid ID.
	std::optional<FGuid> ExplicitPreset;
	bool bRequiresAgent = false;

	bool operator==(const FNavAgentSelection&) const = default;
};

struct FNavDataResolution
{
	ENavPathStatus Status = ENavPathStatus::NoNavMesh;
	FNavDataHandle Handle;
};

struct FPathFindingQuery
{
	FVector Start = FVector::ZeroVector;
	FVector Goal = FVector::ZeroVector;
	FNavAgentSelection Selection;

	FNavQueryFilterSelection FilterSelection;
	FNavQueryFilterReference ComponentDefaultFilter;
};

struct FPathFindingResult
{
	ENavPathStatus Status = ENavPathStatus::QueryFailed;
	FNavDataHandle NavData;
	std::optional<FVector> ProjectedStart;
	std::optional<FVector> ProjectedGoal;
	TArray<FVector> Corners;
	TArray<uint64> CorridorPolygons;
	TArray<int32> CornerCorridorIndices;
	bool bHasStartCorner = false;

	FString EffectiveFilter;
	FString FilterError;
	uint64 ExcludedAreaMask = 0;
	std::optional<uint8> StartArea;
	std::optional<uint8> GoalArea;
	TArray<uint8> CorridorAreas;
};

struct FNavPathFloor
{
	uint64 Polygon = 0;
	uint8 Area = 0;
	bool bOnTargetSurface = false;
};

struct FNavResolvedQueryFilter
{
	std::array<float, 64> AreaCosts{};
	uint64 ExcludedAreaMask = 0;
	FString EffectiveFilter;
	FString Error;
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
	bool BuildNavigation(UWorld& World, bool bCaptureBuildDebug = false, FGuid CapturePreset = {});
	bool BuildNavigationForPreset(UWorld& World, const FGuid& PresetId, bool bCaptureBuildDebug = false);

	void RestoreNavigation(const UWorld& World);
	void MarkBakeInputsDirty() { bBakeInputsDirty = true; }
	void RefreshBakeInputs(const UWorld& World);
	void CopyBuildDebugFrom(const FNavigationSystem& Source);
	void UnregisterNavData(const AActor* Actor);
	void ResetNavigation();
	void ClearSceneSettings();
	void SerializeSettings(FStructuredArchive::FRecord Record);

	const FNavWorldSettings& GetSettings() const { return Settings; }
	void InitializeSettings(const UWorld& World);
	FGuid AddPreset(const UWorld& World, const FGuid& DuplicateId = {});
	bool UpdatePreset(UWorld& World, const FNavAgentPreset& Preset);
	void RemovePreset(UWorld& World, const FGuid& PresetId);
	void SetDefaultPreset(const FGuid& PresetId);
	const FNavAgentPreset* FindPreset(const FGuid& PresetId) const;
	ENavBuildState GetBuildState(const FGuid& PresetId) const;
	int32 GetTileCount(const FGuid& PresetId) const;

	const ARecastNavMesh* GetMainNavData() const { return GetNavData(Settings.DefaultPresetId); }
	const ARecastNavMesh* GetNavData(const FGuid& PresetId) const;
	bool IsNavDataCurrent(const FNavDataHandle& Handle) const;
	uint64 GetLevelGeneration() const { return LevelGeneration; }
	uint64 GetRegistryRevision() const { return RegistryRevision; }
	const FNavMeshDebugGeometry* GetDebugGeometry(const FGuid& PresetId) const;
	const FNavMeshBuildDebugCapture* GetBuildDebugData(const FGuid& PresetId) const;

	FNavDataResolution ResolveNavData(const FNavAgentSelection& Selection) const;
	FPathFindingResult FindPath(const FPathFindingQuery& Request) const;
	std::optional<FNavPathFloor> FindPathFloor(
		const FNavDataHandle& Handle, const FVector& Feet, float AgentHeight,
		uint64 PreviousPolygon, uint64 TargetPolygon, float TargetBoundaryTolerance) const;
	void SetPathDebugData(FNavPathDebugData Data);
	const FNavPathDebugData* GetPathDebugData(const FGuid& PresetId) const;
	void MarkPathBlocked(uint32 FollowerId, uint64 MoveRequestId, const FVector& Position);

	uint64 GetQueryAssetRevision() const;

	bool ResolveQueryFilter(
		const FGuid& PresetId,
		const FNavQueryFilterSelection& Selection,
		const FNavQueryFilterReference& ComponentDefault,
		FNavResolvedQueryFilter& Out) const;

private:
	struct FEntry
	{
		FGuid Id;
		ARecastNavMesh* Actor = nullptr;
		uint64 Generation = 0;
		ENavBuildState State = ENavBuildState::NeedsRebuild;
		std::optional<FNavPathDebugData> LastPath;
	};

	const FEntry* FindEntry(const FGuid& Id) const;
	FEntry& GetOrAddEntry(const FGuid& Id);
	void RegisterNavData(ARecastNavMesh& Actor);
	void InvalidatePreset(const UWorld& World, const FGuid& Id, ENavBuildState State);
	bool BuildPresets(UWorld& World, const TArray<FGuid>& PresetIds, FGuid CaptureId);

	FNavWorldSettings Settings;
	bool bHasSettings = false;
	bool bBakeInputsDirty = false;
	uint64 CheckedBakeInputRevision = 0;
	TArray<FEntry> Entries;
	uint64 LevelGeneration = 1;
	uint64 RegistryRevision = 1;
	uint64 NextMeshGeneration = 0;
	FGuid CapturedPreset;
	TUniquePtr<FNavMeshBuildDebugCapture> BuildDebugData;
};
