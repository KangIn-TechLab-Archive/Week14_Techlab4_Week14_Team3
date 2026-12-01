#pragma once

#include "Containers/Array.h"
#include "Core/Misc/Guid.h"
#include "GameFramework/Actor.h"
#include "RecastNavMesh.generated.h"

class FNavigationSystem;
class UWorld;
class dtNavMeshQuery;
struct FNavMeshData;
struct FNavMeshBake;
struct FNavMeshDebugGeometry;

UCLASS()
class ARecastNavMesh : public AActor
{
	GENERATED_BODY()

public:
	ARecastNavMesh();
	~ARecastNavMesh() override;

	using Super::Serialize;
	void Serialize(FStructuredArchive::FRecord Record) override;

	const FNavMeshDebugGeometry* GetDebugGeometry() const;
	const dtNavMeshQuery* GetNavMeshQuery() const;

private:
	friend class FNavigationSystem;

	static ARecastNavMesh* InstallBakedNavMesh(
		UWorld& World, ARecastNavMesh* ExistingNavMesh, const FGuid& PresetId, FNavMeshBake Bake);

	static TUniquePtr<FNavMeshData> CreateNavMeshData(FNavMeshBake Bake);
	bool InitializeFromStoredBake();
	const FNavMeshBake* GetBake() const;
	void SetAreaInputSignature(const FString& Signature);

	void ClearNavMeshData();

	FGuid PresetId;
	bool bLegacyBake = false;
	bool bHasStoredBake = false;
	TUniquePtr<FNavMeshData> RecastNavMeshImpl;
};
