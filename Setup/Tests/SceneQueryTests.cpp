#include "EnginePCH.h"
#include "Engine/World.h"
#include "Components/BoxComponent.h"
#include "Collision/HitResult.h"
#include "Collision/Ray.h"
#include "Physics/PhysicsCore.h"
#include "Render/RenderDevice.h"
#include "Render/RenderCommand.h"
#include "PxPhysicsAPI.h"
#include <crtdbg.h>
#include <cstdio>
#include <cstdlib>

namespace
{
	int Checks = 0;
	void Check(bool Condition, const char* Name)
	{
		if (!Condition)
		{
			std::fprintf(stderr, "FAIL: %s\n", Name);
			std::exit(1);
		}
		++Checks;
		std::printf("PASS: %s\n", Name);
	}

	constexpr ECollisionChannel Visibility = ECollisionChannel::Visibility;

	UBoxComponent* AddBox(UWorld* World, const FVector& Location, const FVector& Extent = FVector(0.5f), bool bSimulate = false)
	{
		AActor* Actor = World->SpawnActor<AActor>();
		auto* Box = Cast<UBoxComponent>(Actor->AddComponent(UBoxComponent::StaticClass(), "QueryBox"));
		Box->UnregisterComponent();
		Box->BoxExtent = Extent;
		Box->SetCollisionProfile(ECollisionProfile::BlockAllDynamic);
		Box->BodyInstance.bSimulatePhysics = bSimulate;
		Box->UpdateBodySetup();
		Box->SetRelativeLocation(Location);
		Box->RegisterComponent();
		return Box;
	}

	void StepPhysics(UWorld* World, int32 Steps)
	{
		World->GetPhysicsScene()->SetUpForFrame(1.0f / 60.0f, FPhysicsSettings());
		for (int32 Step = 0; Step < Steps; ++Step)
		{
			World->StartPhysicsSim();
			World->FinishPhysicsSim();
		}
	}

	physx::PxShape* FirstShape(UPrimitiveComponent* Component)
	{
		physx::PxShape* Shape = nullptr;
		Component->BodyInstance.RigidActor->getShapes(&Shape, 1);
		return Shape;
	}
}

int main()
{
	_set_error_mode(_OUT_TO_STDERR);
	_CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
	_CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
	setvbuf(stdout, nullptr, _IONBF, 0);
	FRenderDevice Device;
	RenderCommand::Init(&Device);
	Check(FPhysicsCore::Init(), "PhysX initialization");
	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
	UBoxComponent* Near = AddBox(World, FVector(3.0f, 0.0f, 0.0f));
	UBoxComponent* Far = AddBox(World, FVector(6.0f, 0.0f, 0.0f));
	const FRay Ray{ FVector::ZeroVector, FVector(2.0f, 0.0f, 0.0f) };
	FHitResult Hit;

	// ---- 제외 목록과 CollisionEnabled ----
	Check(World->RaycastSingle(Ray, Hit, 10.0f, Visibility) && Hit.HitComponent == Near && std::abs(Hit.Distance - 2.5f) < 0.001f, "nearest hit and direction normalization");
	Check(World->RaycastSingle(Ray, Hit, 10.0f, Visibility, FCollisionQueryParams(Near->GetOwner())) && Hit.HitComponent == Far, "ignore actor before closest-hit selection");
	Near->GetOwner()->SetActorEnableCollision(false);
	Check(World->RaycastSingle(Ray, Hit, 10.0f, Visibility) && Hit.HitComponent == Far, "actor collision disabled");
	Near->GetOwner()->SetActorEnableCollision(true);
	Near->SetCollisionEnabled(ECollisionEnabled::PhysicsOnly);
	Check(World->RaycastSingle(Ray, Hit, 10.0f, Visibility) && Hit.HitComponent == Far, "physics-only shape excluded from queries");
	Near->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
	Check(World->RaycastSingle(Ray, Hit, 10.0f, Visibility) && Hit.HitComponent == Near, "query-only shape remains hittable");
	FCollisionQueryParams IgnoreComponent;
	IgnoreComponent.AddIgnoredComponent(Near);
	Check(World->RaycastSingle(Ray, Hit, 10.0f, Visibility, IgnoreComponent) && Hit.HitComponent == Far, "ignored component before closest hit");

	// ---- channel response (UE CalcQueryHitType) ----
	Near->SetCollisionResponseToChannel(Visibility, ECollisionResponse::Ignore);
	Check(World->RaycastSingle(Ray, Hit, 10.0f, Visibility) && Hit.HitComponent == Far, "shape Ignore response skips trace channel");
	Check(World->RaycastSingle(Ray, Hit, 10.0f, ECollisionChannel::Camera) && Hit.HitComponent == Near, "other trace channel still blocked");
	Near->SetCollisionResponseToChannel(Visibility, ECollisionResponse::Overlap);
	Check(World->RaycastSingle(Ray, Hit, 10.0f, Visibility) && Hit.HitComponent == Far, "single query drops Overlap (touch) response");
	Near->SetCollisionResponseToChannel(Visibility, ECollisionResponse::Block);
	Far->SetCollisionObjectType(ECollisionChannel::WorldStatic);
	FCollisionResponseParams IgnoreDynamic;
	IgnoreDynamic.CollisionResponse.SetResponse(ECollisionChannel::WorldDynamic, ECollisionResponse::Ignore);
	Check(World->RaycastSingle(Ray, Hit, 10.0f, Visibility, FCollisionQueryParams(), IgnoreDynamic) && Hit.HitComponent == Far, "querier response to shape object type");
	Check(World->SweepSingleByObjectType(Ray, 10.0f, 0.0f, Hit, FCollisionObjectQueryParams(ECollisionChannel::WorldStatic)) && Hit.HitComponent == Far, "object type query");
	Far->SetCollisionObjectType(ECollisionChannel::WorldDynamic);

	// ---- overlap 전용 profile = PhysX trigger shape ----
	Near->SetCollisionProfile(ECollisionProfile::Trigger);
	Check(FirstShape(Near)->getFlags().isSet(physx::PxShapeFlag::eTRIGGER_SHAPE) && !FirstShape(Near)->getFlags().isSet(physx::PxShapeFlag::eSIMULATION_SHAPE), "overlap-only profile becomes trigger shape");
	Check(World->RaycastSingle(Ray, Hit, 10.0f, ECollisionChannel::Camera) && Hit.HitComponent == Far, "trigger profile is not hit by single queries");
	Near->SetCollisionProfile(ECollisionProfile::BlockAllDynamic);
	Check(FirstShape(Near)->getFlags().isSet(physx::PxShapeFlag::eSIMULATION_SHAPE) && !FirstShape(Near)->getFlags().isSet(physx::PxShapeFlag::eTRIGGER_SHAPE), "trigger to simulation transition");
	const physx::PxFilterData NearFilter = FirstShape(Near)->getSimulationFilterData();
	Check(NearFilter.word3 == static_cast<uint32>(ECollisionChannel::WorldDynamic) && NearFilter.word1 == (1u << NumCollisionChannels) - 1u && NearFilter.word2 == 0, "shape filter data layout");

	// ---- sweep 결과와 시작 겹침 ----
	Check(World->SweepSingle(Ray, 10.0f, 0.25f, Hit, Visibility) && std::abs(Hit.Distance - 2.25f) < 0.001f && std::abs(Hit.Location.X - 2.25f) < 0.001f && std::abs(Hit.ImpactPoint.X - 2.5f) < 0.001f, "sphere sweep center versus surface point");
	Near->SetRelativeLocation(FVector(4.0f, 0.0f, 0.0f));
	Check(World->RaycastSingle(Ray, Hit, 10.0f, Visibility) && std::abs(Hit.Distance - 3.5f) < 0.001f, "kinematic target visible before simulation");
	Check(World->SweepSingle(FRay(FVector(4.0f, 0.0f, 0.0f), FVector(1, 0, 0)), 2.0f, 0.25f, Hit, Visibility) && Hit.bStartPenetrating && Hit.Time == 0.0f && Hit.PenetrationDepth > 0.0f, "initial overlap MTD");
	Check(World->RaycastSingle(FRay(FVector(4, 0, 0), FVector(1, 0, 0)), Hit, 2.0f, Visibility) && Hit.bStartPenetrating && Hit.Time == 0.0f && Hit.PenetrationDepth == 0.0f && Hit.ImpactPoint == FVector(4, 0, 0), "ray initial contact follows SDK semantics");
	Check(World->OverlapBlockingTest(FVector(4, 0, 0), 0.25f, ECollisionChannel::WorldDynamic), "overlap detects occupied correction position");
	Check(!World->OverlapBlockingTest(FVector(0, 4, 0), 0.25f, ECollisionChannel::WorldDynamic), "overlap accepts free correction position");
	Check(!World->OverlapBlockingTest(FVector(4, 0, 0), 0.25f, ECollisionChannel::WorldDynamic, FCollisionQueryParams(Near->GetOwner())), "overlap ignores moving owner");
	Near->SetCollisionResponseToChannel(ECollisionChannel::WorldDynamic, ECollisionResponse::Overlap);
	Check(!World->OverlapBlockingTest(FVector(4, 0, 0), 0.25f, ECollisionChannel::WorldDynamic), "overlap blocking test ignores Overlap response");
	Near->SetCollisionResponseToChannel(ECollisionChannel::WorldDynamic, ECollisionResponse::Block);
	Check(!World->RaycastSingle(FRay(FVector::ZeroVector, FVector::ZeroVector), Hit, 10.0f, Visibility) && !Hit.bBlockingHit, "zero direction is rejected");
	Check(!World->SweepSingle(Ray, 10.0f, -1.0f, Hit, Visibility), "negative radius is rejected");

	// ---- 이동 sweep: 자기 object type을 trace channel로 쓴다 ----
	AActor* Projectile = World->SpawnActor<AActor>();
	Projectile->GetRootComponent()->SetCollisionRadiusOverride(0.25f);
	Check(!Projectile->GetRootComponent()->MoveComponent(FVector(8, 0, 0), FRotator(), true, &Hit) && Hit.HitComponent == Near && std::abs(Projectile->GetActorLocation().X - 3.249f) < 0.001f, "bodyless projectile root uses scene sweep");
	Projectile->GetRootComponent()->SetWorldLocation(FVector::ZeroVector, false);
	Projectile->GetRootComponent()->SetCollisionObjectTypeOverride(ECollisionChannel::Weapon);
	Near->SetCollisionResponseToChannel(ECollisionChannel::Weapon, ECollisionResponse::Ignore);
	Check(!Projectile->GetRootComponent()->MoveComponent(FVector(8, 0, 0), FRotator(), true, &Hit) && Hit.HitComponent == Far, "weapon sweep passes Weapon-ignoring shape");
	Near->SetCollisionResponseToChannel(ECollisionChannel::Weapon, ECollisionResponse::Block);
	AActor* Mover = World->SpawnActor<AActor>();
	Mover->GetRootComponent()->SetCollisionRadiusOverride(0.25f);
	Mover->GetRootComponent()->SetWorldLocation(FVector(4.3f, 0.0f, 0.0f), false);
	Check(Mover->GetRootComponent()->MoveComponent(FVector(0.5f, 0, 0), FRotator(), true, &Hit) && std::abs(Mover->GetActorLocation().X - 4.8f) < 0.001f, "moving out of initial overlap is not blocked");
	Mover->GetRootComponent()->SetWorldLocation(FVector(4.3f, 0.0f, 0.0f), false);
	Check(!Mover->GetRootComponent()->MoveComponent(FVector(-0.5f, 0, 0), FRotator(), true, &Hit) && Hit.bStartPenetrating && std::abs(Mover->GetActorLocation().X - 4.3f) < 0.001f, "moving deeper into initial overlap stays blocked");

	// ---- trigger event (simulation filter의 overlap 조건) ----
	Near->SetCollisionProfile(ECollisionProfile::Trigger);
	Far->SetRelativeLocation(FVector(4.0f, 0.0f, 0.0f));
	// 이 경로는 target 적용 후 다음 simulation에서 trigger pair 변화를 통지한다.
	StepPhysics(World, 2);
	Check(Near->IsOverlappingComponent(Far), "PhysX trigger begin event retained");
	Far->SetRelativeLocation(FVector(6.0f, 0.0f, 0.0f));
	StepPhysics(World, 2);
	Check(!Near->IsOverlappingComponent(Far), "PhysX trigger end event retained");
	Far->SetCollisionResponseToChannel(ECollisionChannel::WorldDynamic, ECollisionResponse::Ignore);
	Far->SetRelativeLocation(FVector(4.0f, 0.0f, 0.0f));
	StepPhysics(World, 2);
	Check(!Near->IsOverlappingComponent(Far), "trigger pair needs both sides at least Overlap");
	Near->GetOwner()->UnregisterAllComponents();
	Far->GetOwner()->UnregisterAllComponents();

	// ---- simulation filter: 양쪽이 서로 Block일 때만 접촉 ----
	UBoxComponent* Floor = AddBox(World, FVector(20.0f, 0.0f, 0.0f), FVector(2.0f, 2.0f, 0.5f));
	UBoxComponent* Falling = AddBox(World, FVector(20.0f, 0.0f, 2.0f), FVector(0.5f), true);
	StepPhysics(World, 90);
	Check(Falling->GetWorldLocation().Z > 0.9f, "blocking pair rests on floor");
	Falling->SetWorldLocation(FVector(20.0f, 0.0f, 2.0f), false, ETeleportType::TeleportPhysics);
	Floor->SetCollisionResponseToChannel(ECollisionChannel::WorldDynamic, ECollisionResponse::Ignore);
	StepPhysics(World, 90);
	Check(Falling->GetWorldLocation().Z < -1.0f, "one-sided Ignore suppresses contact");
	Floor->GetOwner()->UnregisterAllComponents();
	Falling->GetOwner()->UnregisterAllComponents();

	// Synthetic PhysX heightfield exercises conversion only; no Landscape implementation is introduced.
	UBoxComponent* TerrainOwner = AddBox(World, FVector::ZeroVector);
	TerrainOwner->SetCollisionProfile(ECollisionProfile::BlockAll);
	TerrainOwner->BodyInstance.TermBody();
	physx::PxHeightFieldSample Samples[4]{};
	Samples[2].height = Samples[3].height = 1;
	physx::PxHeightFieldDesc Desc;
	Desc.nbRows = Desc.nbColumns = 2;
	Desc.samples.data = Samples;
	Desc.samples.stride = sizeof(Samples[0]);
	physx::PxPhysics* Physics = FPhysicsCore::GetPhysics();
	physx::PxHeightField* Heightfield = PxCreateHeightField(Desc, Physics->getPhysicsInsertionCallback());
	Check(Heightfield != nullptr, "synthetic heightfield creation");
	physx::PxRigidStatic* Actor = Physics->createRigidStatic(physx::PxTransform(physx::PxIdentity));
	physx::PxShape* TerrainShape = physx::PxRigidActorExt::createExclusiveShape(*Actor, physx::PxHeightFieldGeometry(Heightfield, physx::PxMeshGeometryFlag::eDOUBLE_SIDED, 1, 1, 1), *FPhysicsCore::GetDefaultMaterial());
	// Phase 2의 Landscape body도 UE LandscapeCollision처럼 component response로 filter data를 넣는다.
	const FCollisionFilterData TerrainFilter = TerrainOwner->BodyInstance.GetShapeFilterData();
	TerrainShape->setQueryFilterData(physx::PxFilterData(TerrainFilter.Word0, TerrainFilter.Word1, TerrainFilter.Word2, TerrainFilter.Word3));
	TerrainOwner->BodyInstance.RigidActor = Actor;
	TerrainOwner->BodyInstance.OwnerComponent = TerrainOwner;
	Actor->userData = &TerrainOwner->BodyInstance;
	World->GetPhysicsScene()->GetPxScene()->addActor(*Actor);
	const FRay Down{ FVector(0.5f, 3.0f, 0.5f), FVector(0, -1, 0) };
	Check(World->SweepSingle(Down, 5.0f, 0.1f, Hit, Visibility) && Hit.FaceIndex != INDEX_NONE && std::abs(Hit.ImpactNormal.X + 0.7071068f) < 0.001f && std::abs(Hit.ImpactNormal.Y - 0.7071068f) < 0.001f, "heightfield face normal in world space");
	Check(World->RaycastSingle(Down, Hit, 5.0f, Visibility) && std::abs(Hit.Distance - 2.5f) < 0.001f, "heightfield raycast shares hit conversion");
	TerrainOwner->UnregisterComponent();
	Heightfield->release();
	Check(!World->RaycastSingle(Down, Hit, 5.0f, Visibility), "unregister removes actor from scene queries");
	World->ClearWorld();
	delete World;

	UWorld* EditorWorld = UWorld::CreateWorld(EWorldType::Editor, false);
	UBoxComponent* EditorBox = AddBox(EditorWorld, FVector(3.0f, 0.0f, 0.0f));
	Check(!EditorBox->BodyInstance.RigidActor, "editor primitive remains bodyless");
	const FCollisionFilterData CameraFilter = CreateTraceQueryFilterData(ECollisionChannel::Camera, FCollisionResponseParams());
	Check(EditorWorld->SweepSingleInEditor(Ray, 10.0f, 0.25f, Hit, CameraFilter, FCollisionQueryParams()) && Hit.HitComponent == EditorBox && std::abs(Hit.Distance - 2.25f) < 0.001f, "editor camera CPU collision remains available");
	EditorBox->SetCollisionResponseToChannel(ECollisionChannel::Camera, ECollisionResponse::Ignore);
	Check(!EditorWorld->SweepSingleInEditor(Ray, 10.0f, 0.25f, Hit, CameraFilter, FCollisionQueryParams()), "editor CPU path uses the same response rule");
	Check(!EditorWorld->SweepSingle(Ray, 10.0f, 0.25f, Hit, Visibility), "scene query has no CPU fallback");
	EditorWorld->ClearWorld();
	delete EditorWorld;
	FPhysicsCore::Shutdown();
	std::printf("%d scene query checks passed\n", Checks);
	return 0;
}
