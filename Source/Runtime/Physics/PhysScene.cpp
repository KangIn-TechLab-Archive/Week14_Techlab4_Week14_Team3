#include "EnginePCH.h"
#include "PhysScene.h"

#include <PxPhysics.h>
#include <PxScene.h>
#include <PxSceneDesc.h>
#include <PxSimulationEventCallback.h>
#include <PxSimulationStatistics.h>
#include <PxFiltering.h>

#include "BodyInstance.h"
#include "ClothCore.h"
#include "PhysicsCore.h"
#include "PhysicsSettings.h"
#include "PhysXConversion.h"
#include "Components/ClothComponent.h"
#include "Components/VehicleMovementComponent.h"
#include "Components/PrimitiveComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Core/Windows/WindowsPlatformTime.h"
#include "Collision/HitResult.h"
#include "GameFramework/Actor.h"

#include <PxShape.h>
#include <geometry/PxCapsuleGeometry.h>
#include <geometry/PxMeshQuery.h>
#include <geometry/PxTriangle.h>
#include <geometry/PxTriangleMeshGeometry.h>
#include <PxRigidDynamic.h>
#include <PxQueryFiltering.h>
#include <geometry/PxSphereGeometry.h>
#include <geometry/PxHeightFieldGeometry.h>
#include <geometry/PxMeshQuery.h>
#include <geometry/PxTriangle.h>
#include "Collision/Ray.h"
#include "Collision/HitResult.h"
#include "GameFramework/Actor.h"

#include <algorithm>
#include <cmath>

using namespace physx;

namespace
{
	// UE FCollisionQueryFilterCallback::PreFilterImp. single query는 touch를 버리므로 Block 반응만 결과가 된다.
	class FSceneQueryFilter final : public PxQueryFilterCallback
	{
	public:
		FSceneQueryFilter(const FCollisionFilterData& InQueryFilter, const FCollisionQueryParams& InParams, bool bInOverlap = false)
			: QueryFilter(InQueryFilter), Params(InParams), bOverlap(bInOverlap) {}

		PxQueryHitType::Enum preFilter(const PxFilterData&, const PxShape* Shape, const PxRigidActor* Actor, PxHitFlags&) override
		{
			const PxFilterData Data = Shape->getQueryFilterData();
			const FCollisionFilterData ShapeFilter{ Data.word0, Data.word1, Data.word2, Data.word3 };
			if (CalcQueryHitType(QueryFilter, ShapeFilter) != ECollisionQueryHitType::Block)
				return PxQueryHitType::eNONE;
			const auto* Body = static_cast<const FBodyInstance*>(Actor->userData);
			if (!Body || !Body->OwnerComponent || !Params.AllowsComponent(*Body->OwnerComponent))
				return PxQueryHitType::eNONE;
			// overlap은 거리 순서가 없으므로 Block 반응을 touch로 모아 eANY_HIT로 끝낸다.
			return bOverlap ? PxQueryHitType::eTOUCH : PxQueryHitType::eBLOCK;
		}

		PxQueryHitType::Enum postFilter(const PxFilterData&, const PxQueryHit&, const PxShape*, const PxRigidActor*) override
		{
			return PxQueryHitType::eNONE; // ePOSTFILTER는 사용하지 않는다.
		}

	private:
		const FCollisionFilterData& QueryFilter;
		const FCollisionQueryParams& Params;
		bool bOverlap;
	};

	template <typename HitType>
	void ConvertSceneQueryHit(const HitType& Hit, const FVector& Start, const FVector& Direction, float MaxDistance, bool bSweep, FHitResult& Result)
	{
		const auto* Body = static_cast<const FBodyInstance*>(Hit.actor->userData);
		Result.HitComponent = Body->OwnerComponent;
		if (const auto* Skeletal = Cast<USkeletalMeshComponent>(Result.HitComponent))
			if (Body->BoneIndex >= 0 && Body->BoneIndex < Skeletal->GetBones().Num())
				Result.BoneName = Skeletal->GetBones()[Body->BoneIndex].Name;

		Result.bBlockingHit = true;
		Result.bStartPenetrating = Hit.hadInitialOverlap();
		Result.Distance = std::max(Hit.distance, 0.0f);
		Result.Time = Result.Distance / MaxDistance;
		Result.Location = Start + Direction * Result.Distance;
		Result.ImpactPoint = !Result.bStartPenetrating && Hit.flags.isSet(PxHitFlag::ePOSITION) ? P2KVector(Hit.position) : Result.Location;
		Result.Normal = (bSweep || !Result.bStartPenetrating) && Hit.flags.isSet(PxHitFlag::eNORMAL) ? P2KVector(Hit.normal) : -Direction;
		Result.ImpactNormal = Result.Normal;
		Result.PenetrationDepth = bSweep && Result.bStartPenetrating ? std::max(-Hit.distance, 0.0f) : 0.0f;
		Result.FaceIndex = Hit.flags.isSet(PxHitFlag::eFACE_INDEX) && Hit.faceIndex != 0xffffffff ? static_cast<int32>(Hit.faceIndex) : INDEX_NONE;

		// Sweep 법선과 표면 법선은 가장자리에서 다르다. 경사 판정에는 실제 지형 면을 전달한다.
		const PxGeometry& Geometry = Hit.shape->getGeometry();
		if (!Result.bStartPenetrating && Result.FaceIndex != INDEX_NONE && Geometry.getType() == PxGeometryType::eHEIGHTFIELD)
		{
			PxTriangle Triangle;
			PxMeshQuery::getTriangle(static_cast<const PxHeightFieldGeometry&>(Geometry), Hit.actor->getGlobalPose() * Hit.shape->getLocalPose(), Hit.faceIndex, Triangle);
			PxVec3 FaceNormal;
			Triangle.normal(FaceNormal);
			Result.ImpactNormal = P2KVector(FaceNormal);
		}
	}
}

bool FCollisionQueryParams::AllowsComponent(const UPrimitiveComponent& Component) const
{
	const AActor* Owner = Component.GetOwner();
	return Component.IsRegistered() && Owner && Owner != IgnoreActor && Owner->GetActorEnableCollision() &&
		!IgnoredComponents.Contains(&Component);
}

bool FPhysScene::OverlapBlockingTest(const FVector& Position, float Radius, const FCollisionFilterData& QueryFilterData, const FCollisionQueryParams& Params) const
{
	if (!Scene || Radius <= 0.0f || !std::isfinite(Radius) || !K2PVector(Position).isFinite())
		return false;
	FSceneQueryFilter Filter(QueryFilterData, Params, true);
	PxQueryFilterData QueryFilter;
	QueryFilter.flags = PxQueryFlag::eSTATIC | PxQueryFlag::eDYNAMIC | PxQueryFlag::ePREFILTER | PxQueryFlag::eANY_HIT;
	PxOverlapHit Touch;
	PxOverlapBuffer Hits(&Touch, 1);
	FPhysSceneReadLock Lock(const_cast<FPhysScene*>(this));
	return Scene->overlap(PxSphereGeometry(Radius), PxTransform(K2PVector(Position)), Hits, QueryFilter, &Filter) && Hits.getNbAnyHits() > 0;
}

bool FPhysScene::SweepSingle(const FRay& Ray, float MaxDistance, float Radius, FHitResult& OutHit, const FCollisionFilterData& QueryFilterData, const FCollisionQueryParams& Params) const
{
	OutHit = FHitResult(1.0f);
	if (!Scene || MaxDistance <= 0.0f || !std::isfinite(MaxDistance) || Radius < 0.0f || !std::isfinite(Radius))
		return false;
	const PxVec3 Origin = K2PVector(Ray.Origin);
	PxVec3 Direction = K2PVector(Ray.Direction);
	if (!Origin.isFinite() || !Direction.isFinite() || Direction.magnitudeSquared() <= SMALL_NUMBER)
		return false;
	Direction.normalize();
	OutHit.TraceStart = Ray.Origin;
	OutHit.TraceEnd = Ray.Origin + P2KVector(Direction) * MaxDistance;
	FSceneQueryFilter Filter(QueryFilterData, Params);
	PxQueryFilterData QueryFilter;
	QueryFilter.flags = PxQueryFlag::eSTATIC | PxQueryFlag::eDYNAMIC | PxQueryFlag::ePREFILTER;
	FPhysSceneReadLock Lock(const_cast<FPhysScene*>(this));
	if (Radius == 0.0f)
	{
		PxRaycastBuffer Hit;
		if (!Scene->raycast(Origin, Direction, MaxDistance, Hit, PxHitFlag::eDEFAULT, QueryFilter, &Filter) || !Hit.hasBlock)
			return false;
		ConvertSceneQueryHit(Hit.block, Ray.Origin, P2KVector(Direction), MaxDistance, false, OutHit);
	}
	else
	{
		PxSweepBuffer Hit;
		if (!Scene->sweep(PxSphereGeometry(Radius), PxTransform(Origin), Direction, MaxDistance, Hit, PxHitFlag::eDEFAULT | PxHitFlag::eMTD, QueryFilter, &Filter) || !Hit.hasBlock)
			return false;
		ConvertSceneQueryHit(Hit.block, Ray.Origin, P2KVector(Direction), MaxDistance, true, OutHit);
	}
	return true;
}

namespace
{
	PxFilterFlags PhysXSimulationFilterShader(
		PxFilterObjectAttributes attributes0, PxFilterData filterData0,
		PxFilterObjectAttributes attributes1, PxFilterData filterData1,
		PxPairFlags& pairFlags, const void* constantBlock, PxU32 constantBlockSize)
	{
		// UE PhysXSimFilterShader: 각 shape의 object type이 상대의 response mask에 있는지 본다.
		const PxU32 Bit0 = 1u << filterData0.word3;
		const PxU32 Bit1 = 1u << filterData1.word3;

		// trigger는 양쪽이 서로에게 Overlap 이상일 때만 overlap event를 낸다(UE의 overlap 조건).
		if (PxFilterObjectIsTrigger(attributes0) || PxFilterObjectIsTrigger(attributes1))
		{
			const bool bOverlap = (Bit1 & (filterData0.word1 | filterData0.word2)) && (Bit0 & (filterData1.word1 | filterData1.word2));
			if (!bOverlap)
				return PxFilterFlag::eSUPPRESS;
			pairFlags = PxPairFlag::eTRIGGER_DEFAULT;
			return PxFilterFlag::eDEFAULT;
		}

		// 양쪽이 서로를 Block할 때만 접촉을 만든다. eSUPPRESS는 filter data가 바뀌면 다시 검사된다.
		if (!(Bit1 & filterData0.word1) || !(Bit0 & filterData1.word1))
			return PxFilterFlag::eSUPPRESS;

		pairFlags = PxPairFlag::eCONTACT_DEFAULT;
		pairFlags |= PxPairFlag::eNOTIFY_TOUCH_FOUND;
		pairFlags |= PxPairFlag::eNOTIFY_TOUCH_PERSISTS;
		pairFlags |= PxPairFlag::eNOTIFY_TOUCH_LOST;
		pairFlags |= PxPairFlag::eNOTIFY_CONTACT_POINTS;
		return PxFilterFlag::eDEFAULT;
	}

	class FPhysXSimulationEventCallback final : public PxSimulationEventCallback
	{
	public:
		explicit FPhysXSimulationEventCallback(FPhysScene* InScene)
			: Scene(InScene)
		{
		}

		void onContact(const PxContactPairHeader& pairHeader, const PxContactPair* pairs, PxU32 nbPairs) override
		{
			if (!Scene) return;

			if (pairHeader.flags & (PxContactPairHeaderFlag::eREMOVED_ACTOR_0 | PxContactPairHeaderFlag::eREMOVED_ACTOR_1))
			{
				return;
			}

			auto* Body0 = pairHeader.actors[0] ? static_cast<FBodyInstance*>(pairHeader.actors[0]->userData) : nullptr;
			auto* Body1 = pairHeader.actors[1] ? static_cast<FBodyInstance*>(pairHeader.actors[1]->userData) : nullptr;

			UPrimitiveComponent* Comp0 = Body0 ? Body0->OwnerComponent : nullptr;
			UPrimitiveComponent* Comp1 = Body1 ? Body1->OwnerComponent : nullptr;

			if (!Comp0 || !Comp1 || Comp0 == Comp1) return;

			bool bAddedHit = false;
			const bool bSkel0 = Body0 && Body0->BoneIndex != INDEX_NONE;
			const bool bSkel1 = Body1 && Body1->BoneIndex != INDEX_NONE;
			const PxRigidDynamic* Dyn0 = (bSkel0 || bSkel1) && pairHeader.actors[0] ? pairHeader.actors[0]->is<PxRigidDynamic>() : nullptr;
			const PxRigidDynamic* Dyn1 = (bSkel0 || bSkel1) && pairHeader.actors[1] ? pairHeader.actors[1]->is<PxRigidDynamic>() : nullptr;
			const FVector Vel0 = Dyn0 ? P2KVector(Dyn0->getLinearVelocity()) : FVector::ZeroVector;
			const FVector Vel1 = Dyn1 ? P2KVector(Dyn1->getLinearVelocity()) : FVector::ZeroVector;
			PxContactPairPoint ContactPoints[16];

			for (PxU32 i = 0; i < nbPairs; ++i)
			{
				const PxContactPair& cp = pairs[i];
				if (cp.flags & (PxContactPairFlag::eREMOVED_SHAPE_0 | PxContactPairFlag::eREMOVED_SHAPE_1))
				{
					continue;
				}

				if (!bAddedHit && (cp.events & PxPairFlag::eNOTIFY_TOUCH_FOUND))
				{
					Scene->AddPendingHit(Comp0, Comp1);
					bAddedHit = true;
				}

				if (bSkel0 || bSkel1)
				{
					const PxU32 PointCount = cp.extractContacts(ContactPoints, 16);
					if (PointCount == 0)
					{
						continue;
					}

					PxVec3 TotalImpulse(0.0f, 0.0f, 0.0f);
					PxVec3 BestPos = ContactPoints[0].position;
					PxVec3 BestNormal = ContactPoints[0].normal;
					float BestPointImpulseSq = -1.0f;
					for (PxU32 c = 0; c < PointCount; ++c)
					{
						TotalImpulse += ContactPoints[c].impulse;
						const float MagSq = ContactPoints[c].impulse.magnitudeSquared();
						if (MagSq > BestPointImpulseSq)
						{
							BestPointImpulseSq = MagSq;
							BestPos = ContactPoints[c].position;
							BestNormal = ContactPoints[c].normal;
						}
					}

					const float ImpulseMag = TotalImpulse.magnitude();
					if (ImpulseMag <= 1e-4f)
					{
						continue;
					}

					const FVector WorldPos = P2KVector(BestPos);
					const FVector WorldNormal = P2KVector(BestNormal);
					const FVector WorldImpulse = P2KVector(TotalImpulse);

					if (bSkel0)
					{
						if (USkeletalMeshComponent* SkelComp = Cast<USkeletalMeshComponent>(Comp0))
						{
							const FVector RelVel = Vel0 - Vel1;
							const FVector SlideVel = RelVel - WorldNormal * RelVel.Dot(WorldNormal);
							FPhysicsContactImpact Impact{};
							Impact.TargetComponent = SkelComp;
							Impact.HitBody = Body0;
							Impact.WorldLocation = WorldPos;
							Impact.WorldNormal = WorldNormal;
							Impact.WorldImpulse = WorldImpulse;
							Impact.WorldSlideVelocity = SlideVel;
							Impact.ImpulseMagnitude = ImpulseMag;
							Scene->QueueContactImpact(Impact);
						}
					}

					if (bSkel1)
					{
						if (USkeletalMeshComponent* SkelComp = Cast<USkeletalMeshComponent>(Comp1))
						{
							const FVector RelVel = Vel1 - Vel0;
							const FVector InvNormal = WorldNormal * -1.0f;
							const FVector SlideVel = RelVel - InvNormal * RelVel.Dot(InvNormal);
							FPhysicsContactImpact Impact{};
							Impact.TargetComponent = SkelComp;
							Impact.HitBody = Body1;
							Impact.WorldLocation = WorldPos;
							Impact.WorldNormal = InvNormal;
							Impact.WorldImpulse = WorldImpulse * -1.0f;
							Impact.WorldSlideVelocity = SlideVel;
							Impact.ImpulseMagnitude = ImpulseMag;
							Scene->QueueContactImpact(Impact);
						}
					}
				}
			}
		}

		void onTrigger(PxTriggerPair* pairs, PxU32 count) override
		{
			if (!Scene) return;

			for (PxU32 i = 0; i < count; ++i)
			{
				const PxTriggerPair& tp = pairs[i];

				if (tp.flags & (PxTriggerPairFlag::eREMOVED_SHAPE_TRIGGER | PxTriggerPairFlag::eREMOVED_SHAPE_OTHER))
				{
					continue;
				}

				auto* TriggerBody = tp.triggerActor ? static_cast<FBodyInstance*>(tp.triggerActor->userData) : nullptr;
				auto* OtherBody = tp.otherActor ? static_cast<FBodyInstance*>(tp.otherActor->userData) : nullptr;

				UPrimitiveComponent* TriggerComp = TriggerBody ? TriggerBody->OwnerComponent : nullptr;
				UPrimitiveComponent* OtherComp = OtherBody ? OtherBody->OwnerComponent : nullptr;

				if (!TriggerComp || !OtherComp || TriggerComp == OtherComp) continue;

				if (tp.status & PxPairFlag::eNOTIFY_TOUCH_FOUND)
				{
					Scene->AddPendingTrigger(TriggerComp, OtherComp, true);
				}
				else if (tp.status & PxPairFlag::eNOTIFY_TOUCH_LOST)
				{
					Scene->AddPendingTrigger(TriggerComp, OtherComp, false);
				}
			}
		}

		void onConstraintBreak(PxConstraintInfo* constraints, PxU32 count) override {}
		void onWake(PxActor** actors, PxU32 count) override {}
		void onSleep(PxActor** actors, PxU32 count) override {}
		void onAdvance(const PxRigidBody*const* bodyBuffer, const PxTransform* poseBuffer, const PxU32 count) override {}

	private:
		FPhysScene* Scene = nullptr;
	};

	class FCharacterSweepFilter final : public PxQueryFilterCallback
	{
	public:
		explicit FCharacterSweepFilter(const AActor* InIgnoreActor)
			: IgnoreActor(InIgnoreActor)
		{
		}

		PxQueryHitType::Enum preFilter(
			const PxFilterData&,
			const PxShape* Shape,
			const PxRigidActor* Actor,
			PxHitFlags&) override
		{
			if (!Actor || !Shape ||
				Shape->getFlags().isSet(PxShapeFlag::eTRIGGER_SHAPE))
			{
				return PxQueryHitType::eNONE;
			}

			const auto* Body = static_cast<const FBodyInstance*>(Actor->userData);
			const UPrimitiveComponent* Component = Body ? Body->OwnerComponent : nullptr;
			const AActor* Owner = Component ? Component->GetOwner() : nullptr;

			if (!Owner || Owner == IgnoreActor || !Owner->GetActorEnableCollision())
				return PxQueryHitType::eNONE;

			return PxQueryHitType::eBLOCK;
		}

		PxQueryHitType::Enum postFilter(
			const PxFilterData&,
			const PxQueryHit&,
			const PxShape*,
			const PxRigidActor*) override
		{
			return PxQueryHitType::eBLOCK;
		}

	private:
		const AActor* IgnoreActor;
	};

	class FGroundRaycastFilter final : public PxQueryFilterCallback
	{
	public:
		PxQueryHitType::Enum preFilter(
			const PxFilterData&, const PxShape* Shape,
			const PxRigidActor*, PxHitFlags&) override
		{
			if (!Shape || Shape->getFlags().isSet(PxShapeFlag::eTRIGGER_SHAPE))
				return PxQueryHitType::eNONE;

			const auto& GeometryType = Shape->getGeometry().getType();
			const bool bIsGroundShape = 
				GeometryType == PxGeometryType::eTRIANGLEMESH ||
				GeometryType == PxGeometryType::eHEIGHTFIELD;

			return bIsGroundShape
				? PxQueryHitType::eBLOCK
				: PxQueryHitType::eNONE;
		}

		PxQueryHitType::Enum postFilter(
			const PxFilterData&, const PxQueryHit&,
			const PxShape*, const PxRigidActor*) override
		{
			return PxQueryHitType::eBLOCK;
		}
	};
}

FPhysScene::FPhysScene(UWorld* InOwner)
	: Owner(InOwner)
{
	if (FClothCore::GetFactory())
	{
		ClothSolver = ClothBridge_CreateSolver(FClothCore::GetFactory());
	}

	PxPhysics* Physics = FPhysicsCore::GetPhysics();
	if (!Physics)
	{
		return;
	}

	SimEventCallback = std::make_unique<FPhysXSimulationEventCallback>(this);

	PxSceneDesc SceneDesc{ Physics->getTolerancesScale() };
	SceneDesc.gravity = PxVec3{ 0.0f, 0.0f, -9.81f };
	SceneDesc.cpuDispatcher = FPhysicsCore::GetCpuDispatcher();
	SceneDesc.filterShader = PhysXSimulationFilterShader;
	SceneDesc.simulationEventCallback = SimEventCallback.get();
	SceneDesc.flags |= PxSceneFlag::eENABLE_ACTIVE_ACTORS;
	SceneDesc.userData = this;

	if (!SceneDesc.isValid())
	{
		KRS_LOG(Error, "[PhysX] Invalid PxSceneDesc");
		return;
	}

	Scene = Physics->createScene(SceneDesc);
	if (!Scene)
	{
		KRS_LOG(Error, "[PhysX] Failed to create PxScene");
	}
}

FPhysScene::~FPhysScene()
{
	if (ClothSolver)
	{
		for (UClothComponent* ClothComp : ClothComponents)
		{
			if (ClothComp)
			{
				ClothBridge_RemoveClothFromSolver(ClothSolver, ClothComp->GetClothHandle());
			}
		}
		ClothComponents.Reset();
		ClothBridge_DestroySolver(ClothSolver);
		ClothSolver = nullptr;
	}
	if (Scene)
	{
		if (bPhysXSceneExecuting)
		{
			Scene->fetchResults(true);
		}
		Scene->release();
		Scene = nullptr;
	}
	SimEventCallback.reset();
	PendingHitEvents.Empty();
	PendingTriggerEvents.Empty();
	PendingContactImpacts.Empty();
}

void FPhysScene::SetUpForFrame(float DeltaSeconds, const FPhysicsSettings& Settings)
{
	assert(!bPhysXSceneExecuting);

	FrameDeltaTime = 0.0f;
	SubstepDeltaTime = 0.0f;
	NumSubsteps = 0;

	if (!Scene || DeltaSeconds <= 0.0f)
	{
		return;
	}

	const PxVec3 NewGravity(0.0f, 0.0f, Settings.DefaultGravityZ);
	if (Scene->getGravity() != NewGravity)
	{
		Scene->setGravity(NewGravity);
	}

	const double Step = Settings.FixedStepSeconds;
	if (!std::isfinite(DeltaSeconds) || !std::isfinite(Step) || Step <= 0.0 || Settings.MaxSubsteps <= 0)
	{
		return;
	}

	// Limit hitch recovery and carry the fractional step into the next frame.
	FixedStepRemainder += std::min(static_cast<double>(DeltaSeconds), Step * Settings.MaxSubsteps);
	NumSubsteps = std::min(static_cast<int32>(FixedStepRemainder / Step), Settings.MaxSubsteps);
	FixedStepRemainder -= NumSubsteps * Step;
	SubstepDeltaTime = static_cast<float>(Step);
	FrameDeltaTime = NumSubsteps * SubstepDeltaTime;
}

void FPhysScene::StartFrame()
{
	if (ClothSolver && FrameDeltaTime > 0.0f)
	{
		for (UClothComponent* ClothComp : ClothComponents)
		{
			if (ClothComp && ClothComp->IsRegistered())
			{
				ClothComp->PreClothSimulate();
			}
		}
	}

	if (!Scene || NumSubsteps == 0)
	{
		VehiclesForFrame.Reset();
		Stats.Substeps = 0;
		Stats.StepDeltaTimeMs = 0.0f;
		Stats.SimulateCallsMs = Stats.FetchResultsMs = Stats.SyncComponentsMs = Stats.DispatchEventsMs = 0.0;
		return;
	}

	SimulateCallCycles = 0;
	SimulateSubstep();
	bPhysXSceneExecuting = true;
}

void FPhysScene::SimulateSubstep()
{
	for (auto* Vehicle : VehiclesForFrame)
	{
		Vehicle->StepVehiclePhysics(SubstepDeltaTime, Scene);
	}
	const uint64 StartCycles = FPlatformTime::GetCycles64();
	Scene->simulate(SubstepDeltaTime);
	SimulateCallCycles += FPlatformTime::GetCycles64() - StartCycles;
}

void FPhysScene::EndFrame()
{
	if (!bPhysXSceneExecuting)
	{
		return;
	}

	uint64 StartCycles = FPlatformTime::GetCycles64();
	Scene->fetchResults(true);
	uint64 FetchResultCycles = FPlatformTime::GetCycles64() - StartCycles;
	for (int32 i = 1; i < NumSubsteps; ++i)
	{
		SimulateSubstep();
		StartCycles = FPlatformTime::GetCycles64();
		Scene->fetchResults(true);
		FetchResultCycles += FPlatformTime::GetCycles64() - StartCycles;
	}
	bPhysXSceneExecuting = false;
	for (auto* Vehicle : VehiclesForFrame)
	{
		Vehicle->UpdateWheelVisuals();
	}
	VehiclesForFrame.Reset();

	// PhysX 통계는 시뮬레이션 완료 후에만 조회한다. 서브스텝 카운터를 합산하지 않는다.
	PxSimulationStatistics SimulationStats;
	Scene->getSimulationStatistics(SimulationStats);
	FPhysicsSceneStats FrameStats;
	FrameStats.bHasSimulatedFrame = true;
	FrameStats.StaticBodies = SimulationStats.nbStaticBodies;
	FrameStats.DynamicBodies = SimulationStats.nbDynamicBodies;
	FrameStats.ActiveDynamicBodies = SimulationStats.nbActiveDynamicBodies;
	FrameStats.KinematicBodies = SimulationStats.nbKinematicBodies;
	FrameStats.ActiveKinematicBodies = SimulationStats.nbActiveKinematicBodies;
	for (PxU32 ShapeCount : SimulationStats.nbShapes)
	{
		FrameStats.Shapes += ShapeCount;
	}
	FrameStats.ActiveConstraints = SimulationStats.nbActiveConstraints;
	FrameStats.ContactPairs = SimulationStats.nbDiscreteContactPairsWithContacts;
	FrameStats.Substeps = NumSubsteps;
	FrameStats.StepDeltaTimeMs = SubstepDeltaTime * 1000.0f;
	FrameStats.SimulateCallsMs = FPlatformTime::ToMilliseconds64(SimulateCallCycles);
	FrameStats.FetchResultsMs = FPlatformTime::ToMilliseconds64(FetchResultCycles);

	// 1. 컴포넌트 위치 동기화
	StartCycles = FPlatformTime::GetCycles64();
	SyncComponentsToBodies();
	FrameStats.SyncComponentsMs = FPlatformTime::ToMilliseconds64(FPlatformTime::GetCycles64() - StartCycles);

	// 2. 누적된 충돌/오버랩 이벤트 디스패치
	StartCycles = FPlatformTime::GetCycles64();
	DispatchPendingEvents();
	FrameStats.DispatchEventsMs = FPlatformTime::ToMilliseconds64(FPlatformTime::GetCycles64() - StartCycles);
	Stats = FrameStats;

	if (ClothSolver && FrameDeltaTime > 0.0f && !ClothComponents.IsEmpty())
	{
		ClothBridge_StepSolver(ClothSolver, FrameDeltaTime);
		for (UClothComponent* ClothComp : ClothComponents)
		{
			if (ClothComp && ClothComp->IsRegistered())
			{
				ClothComp->PostClothSimulate();
			}
		}
	}
}

void FPhysScene::SyncComponentsToBodies()
{
	PxU32 Num = 0;
	PxActor** Actors = Scene->getActiveActors(Num);
	for (PxU32 i = 0; i < Num; ++i)
	{
		auto* Body = static_cast<FBodyInstance*>(Actors[i]->userData);
		if (Body && Body->BoneIndex == INDEX_NONE && Body->OwnerComponent)
		{
			Body->OwnerComponent->SyncComponentToRBPhysics();
		}
	}
}

void FPhysScene::AddPendingHit(UPrimitiveComponent* A, UPrimitiveComponent* B)
{
	PendingHitEvents.Add({ A, B });
}

void FPhysScene::AddPendingTrigger(UPrimitiveComponent* TriggerComp, UPrimitiveComponent* OtherComp, bool bIsBegin)
{
	PendingTriggerEvents.Add({ TriggerComp, OtherComp, bIsBegin });
}

void FPhysScene::QueueContactImpact(const FPhysicsContactImpact& Impact)
{
	PendingContactImpacts.Add(Impact);
}

void FPhysScene::RegisterClothComponent(UClothComponent* Component)
{
	if (!Component || !ClothSolver || !Component->GetClothHandle())
	{
		return;
	}
	if (!ClothComponents.Contains(Component))
	{
		ClothComponents.Add(Component);
		ClothBridge_AddClothToSolver(ClothSolver, Component->GetClothHandle());
	}
}

void FPhysScene::UnregisterClothComponent(UClothComponent* Component)
{
	if (!Component)
	{
		return;
	}
	if (ClothComponents.Contains(Component))
	{
		if (ClothSolver && Component->GetClothHandle())
		{
			ClothBridge_RemoveClothFromSolver(ClothSolver, Component->GetClothHandle());
		}
		ClothComponents.Remove(Component);
	}
}

bool FPhysScene::SweepCharacterCapsule(
	const FVector& Start,
	const FVector& Delta,
	float Radius,
	float HalfHeight,
	const AActor* IgnoreActor,
	FHitResult& OutHit)
{
	OutHit = FHitResult(1.0f);
	OutHit.Init(Start, Start + Delta);

	const float Length = Delta.Size();
	if (!Scene || !std::isfinite(Length) || Length <= SMALL_NUMBER ||
		!std::isfinite(Radius) || !std::isfinite(HalfHeight) ||
		Radius <= 0.0f || HalfHeight < Radius)
	{
		return false;
	}

	const PxVec3 Origin = K2PVector(Start);
	if (!Origin.isFinite())
		return false;

	const PxCapsuleGeometry Capsule(Radius, HalfHeight - Radius);
	const PxQuat Upright(-PxHalfPi, PxVec3(0.0f, 1.0f, 0.0f));
	const PxTransform Pose(Origin, Upright);
	const PxVec3 Direction = K2PVector(Delta / Length);

	PxQueryFilterData QueryFilter;
	QueryFilter.flags = PxQueryFlag::eSTATIC | PxQueryFlag::eDYNAMIC | PxQueryFlag::ePREFILTER;

	FCharacterSweepFilter Filter(IgnoreActor);
	PxSweepBuffer Buffer;

	FPhysSceneReadLock Lock(*this);
	if (!Scene->sweep(
		Capsule, Pose, Direction, Length, Buffer,
		PxHitFlag::eDEFAULT, QueryFilter, &Filter)
		|| !Buffer.hasBlock)
	{
		return false;
	}

	const PxSweepHit& Hit = Buffer.block;
	OutHit.bBlockingHit = true;
	OutHit.bStartPenetrating = Hit.hadInitialOverlap();
	OutHit.Distance = std::clamp(Hit.distance, 0.0f, Length);
	OutHit.Time = OutHit.Distance / Length;
	OutHit.Location = Start + Delta * OutHit.Time;
	OutHit.ImpactPoint = Hit.flags.isSet(PxHitFlag::ePOSITION)
		? P2KVector(Hit.position)
		: OutHit.Location;
	OutHit.Normal = P2KVector(Hit.normal).GetSafeNormal();
	OutHit.ImpactNormal = OutHit.Normal;
	OutHit.FaceIndex = Hit.flags.isSet(PxHitFlag::eFACE_INDEX)
		? static_cast<int32>(Hit.faceIndex)
		: INDEX_NONE;

	if (Hit.actor)
	{
		const auto* Body = static_cast<const FBodyInstance*>(Hit.actor->userData);
		OutHit.HitComponent = Body ? Body->OwnerComponent : nullptr;
	}

	if (!OutHit.bStartPenetrating && Hit.actor && Hit.shape &&
		OutHit.FaceIndex != INDEX_NONE &&
		Hit.shape->getGeometry().getType() == PxGeometryType::eTRIANGLEMESH)
	{
		const auto& Mesh = static_cast<const PxTriangleMeshGeometry&>(
			Hit.shape->getGeometry());
		const PxTransform ShapePose =
			Hit.actor->getGlobalPose() * Hit.shape->getLocalPose();

		PxTriangle Triangle;
		PxMeshQuery::getTriangle(Mesh, ShapePose, Hit.faceIndex, Triangle);

		PxVec3 TriangleNormal;
		Triangle.normal(TriangleNormal);
		const FVector SurfaceNormal = P2KVector(TriangleNormal).GetSafeNormal();

		if (SurfaceNormal.SizeSquared() > SMALL_NUMBER)
			OutHit.ImpactNormal = SurfaceNormal;
	}

	return true;
}

bool FPhysScene::RaycastGround(
	const FVector& Origin, const FVector& Direction,
	float MaxDistance, FGroundRaycastHit& OutHit)
{
	OutHit = {};
	if (!Scene || !std::isfinite(MaxDistance) || MaxDistance <= 0.0f)
		return false;

	const PxVec3 RayOrigin = K2PVector(Origin);
	PxVec3 RayDirection = K2PVector(Direction);
	const float DirectionLengthSquared = RayDirection.magnitudeSquared();
	if (!RayOrigin.isFinite()
		|| !std::isfinite(DirectionLengthSquared)
		|| DirectionLengthSquared <= 1.0e-8f)
	{
		return false;
	}

	RayDirection.normalize();

	PxQueryFilterData QueryFilter;
	QueryFilter.flags = PxQueryFlag::eSTATIC | PxQueryFlag::ePREFILTER;
	FGroundRaycastFilter Filter;
	PxRaycastBuffer Hits;

	FPhysSceneReadLock Lock(*this);
	if (!Scene->raycast(RayOrigin, RayDirection, MaxDistance, Hits,
		PxHitFlag::ePOSITION | PxHitFlag::eNORMAL, QueryFilter, &Filter)
		|| !Hits.hasBlock)
	{
		return false;
	}

	OutHit.Position = P2KVector(Hits.block.position);
	OutHit.Normal = P2KVector(Hits.block.normal);
	OutHit.Distance = Hits.block.distance;
	return true;
}

void FPhysScene::DispatchPendingEvents()
{
	// 스켈레탈 바디 접촉 충격 이벤트 전달
	TArray<FPhysicsContactImpact> Impacts = std::move(PendingContactImpacts);
	PendingContactImpacts.Empty();
	for (const FPhysicsContactImpact& Impact : Impacts)
	{
		if (Impact.TargetComponent && Impact.TargetComponent->IsRegistered())
		{
			Impact.TargetComponent->NotifyPhysicsContactImpact(Impact);
		}
	}
	// Hit 이벤트 처리
	TArray<FPendingHitEvent> Hits = std::move(PendingHitEvents);
	PendingHitEvents.Empty();

	for (const FPendingHitEvent& Hit : Hits)
	{
		if (!Hit.CompA || !Hit.CompA->IsRegistered() || !Hit.CompB || !Hit.CompB->IsRegistered())
		{
			continue;
		}

		Hit.CompA->DispatchHit(Hit.CompB);
		if (Hit.CompB->IsRegistered())
		{
			Hit.CompB->DispatchHit(Hit.CompA);
		}
	}

	// Trigger(Overlap) 이벤트 처리
	TArray<FPendingTriggerEvent> Triggers = std::move(PendingTriggerEvents);
	PendingTriggerEvents.Empty();

	for (const FPendingTriggerEvent& Trigger : Triggers)
	{
		if (!Trigger.TriggerComp || !Trigger.TriggerComp->IsRegistered() ||
			!Trigger.OtherComp || !Trigger.OtherComp->IsRegistered())
		{
			continue;
		}

		if (Trigger.bIsBegin)
		{
			Trigger.TriggerComp->BeginComponentOverlap(Trigger.OtherComp);
			if (Trigger.OtherComp->IsRegistered())
			{
				Trigger.OtherComp->BeginComponentOverlap(Trigger.TriggerComp);
			}
		}
		else
		{
			Trigger.TriggerComp->EndComponentOverlap(Trigger.OtherComp);
			if (Trigger.OtherComp->IsRegistered())
			{
				Trigger.OtherComp->EndComponentOverlap(Trigger.TriggerComp);
			}
		}
	}
}

void FPhysScene::LockRead(const char* File, uint32 Line)
{
	if (Scene)
	{
		Scene->lockRead(File, Line);
	}
}

void FPhysScene::UnlockRead()
{
	if (Scene)
	{
		Scene->unlockRead();
	}
}

void FPhysScene::LockWrite(const char* File, uint32 Line)
{
	if (Scene)
	{
		Scene->lockWrite(File, Line);
	}
}

void FPhysScene::UnlockWrite()
{
	if (Scene)
	{
		Scene->unlockWrite();
	}
}

FPhysSceneReadLock::FPhysSceneReadLock(FPhysScene* InScene, const char* InFile, uint32 InLine)
	: PhysScene(InScene)
{
	if (PhysScene)
	{
		PhysScene->LockRead(InFile, InLine);
	}
}

FPhysSceneReadLock::FPhysSceneReadLock(FPhysScene& InScene, const char* InFile, uint32 InLine)
	: PhysScene(&InScene)
{
	PhysScene->LockRead(InFile, InLine);
}

FPhysSceneReadLock::~FPhysSceneReadLock()
{
	if (PhysScene)
	{
		PhysScene->UnlockRead();
	}
}

FPhysSceneWriteLock::FPhysSceneWriteLock(FPhysScene* InScene, const char* InFile, uint32 InLine)
	: PhysScene(InScene)
{
	if (PhysScene)
	{
		PhysScene->LockWrite(InFile, InLine);
	}
}

FPhysSceneWriteLock::FPhysSceneWriteLock(FPhysScene& InScene, const char* InFile, uint32 InLine)
	: PhysScene(&InScene)
{
	PhysScene->LockWrite(InFile, InLine);
}

FPhysSceneWriteLock::~FPhysSceneWriteLock()
{
	if (PhysScene)
	{
		PhysScene->UnlockWrite();
	}
}
