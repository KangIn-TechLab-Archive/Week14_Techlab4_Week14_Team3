#pragma once

#include "Engine/EngineBaseTypes.h"
#include "Collision/CollisionTypes.h"
#include "PhysicsFiltering.h"
#include "CollisionProfile.h"
#include "BodyInstance.generated.h"

class FPhysScene;
class UPrimitiveComponent;
struct FTransform;
class UBodySetup;
struct FStaticMeshData;

namespace physx
{
	class PxRigidActor;
	class PxRigidDynamic;
	class PxAggregate;
}

UENUM()
enum class ECollisionEnabled : uint8
{
	NoCollision,
	QueryOnly,
	PhysicsOnly,
	QueryAndPhysics
};

USTRUCT()
struct FBodyInstance
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere)
	bool bSimulatePhysics = false;

	UPROPERTY(EditAnywhere)
	bool bEnableGravity = true;

	UPROPERTY(EditAnywhere)
	float MassInKgOverride = 0.0f;

	UPROPERTY(EditAnywhere)
	float LinearDamping = 0.01f;

	UPROPERTY(EditAnywhere)
	float AngularDamping = 0.05f;

	UPROPERTY(EditAnywhere)
	ECollisionEnabled CollisionEnabled = ECollisionEnabled::QueryAndPhysics;

	UPROPERTY(EditAnywhere)
	bool bUseTriangleMesh = false;

	// UE FBodyInstance의 ObjectType과 CollisionResponses. shape filter data의 원본이다.
	UPROPERTY(EditAnywhere)
	ECollisionChannel ObjectType = ECollisionChannel::WorldStatic;

	UPROPERTY(EditAnywhere)
	FCollisionResponseContainer CollisionResponses;

	void InitBody(UBodySetup* InBodySetup, const FTransform& WorldTransform, UPrimitiveComponent* Owner, FPhysScene* InScene, physx::PxAggregate* Aggregate = nullptr);
	void InitStaticTriangleMeshBody(const FStaticMeshData& Mesh, const FTransform& WorldTransform, UPrimitiveComponent* Owner, FPhysScene* InScene);
	void TermBody();
	bool IsValidBodyInstance() const { return RigidActor != nullptr; }

	physx::PxRigidDynamic* GetPxRigidDynamic() const;
	bool IsDynamic() const;

	void SetBodyTransform(const FTransform& WorldTransform, ETeleportType TeleportType);
	FTransform GetUnrealWorldTransform() const;
	void SetInstanceSimulatePhysics(bool bSimulate);
	void SetCollisionEnabled(ECollisionEnabled InCollisionEnabled);
	void UpdatePhysicsFilterData();
	// profile의 CollisionEnabled, ObjectType, response를 함께 적용한다(UE SetCollisionProfileName).
	void SetCollisionProfile(ECollisionProfile Profile);
	void SetObjectType(ECollisionChannel InObjectType);
	void SetResponseToChannel(ECollisionChannel Channel, ECollisionResponse NewResponse);
	void SetResponseToAllChannels(ECollisionResponse NewResponse);
	void SetResponseToChannels(const FCollisionResponseContainer& NewResponses);
	ECollisionResponse GetResponseToChannel(ECollisionChannel Channel) const { return CollisionResponses.GetResponse(Channel); }
	FCollisionFilterData GetShapeFilterData() const { return CreateShapeFilterData(ObjectType, CollisionResponses); }
	// Block 없이 Overlap만 있으면 PhysX trigger shape가 된다(UE의 overlap 전용 profile).
	bool IsOverlapOnly() const { return IsOverlapOnlyFilter(GetShapeFilterData()); }
	void AddImpulse(const FVector& Impulse, bool bVelocityChange);
	void AddForce(const FVector& Force);
	void SetLinearVelocity(const FVector& Velocity);
	FVector GetLinearVelocity() const;

	physx::PxRigidActor* RigidActor = nullptr;
	UPrimitiveComponent* OwnerComponent = nullptr;
	UBodySetup* BodySetup = nullptr;
	FPhysScene* PhysScene = nullptr;
	FVector Scale3D = FVector(1.0f, 1.0f, 1.0f);
	int32 BoneIndex = INDEX_NONE;
};
