#include "EnginePCH.h"
#include "Render/LineBatcher.h"
#include "World.h"
#include "Level.h"

#include "Core/EngineStatics.h"
#include "GameFramework/Actor/StaticMeshActor.h"

#include "Camera/CameraActor.h"
#include "Camera/CameraComponent.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/DefaultPawn.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/MyPlayerController.h"
#include "GameFramework/GameMode.h"
#include "GameFramework/GameHUD.h"
#include "GameFramework/SpringArmComponent.h"
#include "Input/InputSystem.h"

#include "UObject/UObjectIterator.h"

#include "Collision/Ray.h"
#include "Components/BillboardComponent.h"
#include "Components/ParticleSystemComponent.h"
#include "Components/ExponentialHeightFogComponent.h"

#include "Components/StaticMeshComponent.h"
#include "Components/SkinnedMeshComponent.h"
#include "Components/SkeletalMeshComponent.h"

#include "Math/Frustum.h"
#include "Math/BVH.h"

#include <algorithm>
#include <span>
#include <unordered_map>
#include <vector>

#include "Core/Stats/LightweightStats.h"
#include "Core/Stats/EditorStats.h"
#include "Core/Async/TaskPool.h"
#include "Render/ObjectConstants.h"

#include "UObject/UObjectGlobals.h"

#include "Script/LuaBindings.h"
#include "Physics/Collision.h"
#include "Components/ShapeComponent.h"

namespace
{
	UWorld::FOnWorldActorDestroyed GWorldActorDestroyedCallback;

	inline void WritePerObjectConstants(uint8* Dest, const FMatrix& LocalToWorld, const FMatrix& WorldToLocal, bool bReceiveShadow)
	{
		FPerObjectConstants Constants{};
		Constants.World = LocalToWorld;
		Constants.NormalMatrix = WorldToLocal.GetTransposed();
		Constants.ShadowFlags.X = bReceiveShadow ? 1.0f : 0.0f;
		std::memcpy(Dest, &Constants, sizeof(Constants));
	}
}

DECLARE_CYCLE_STAT("Actor Tick", STAT_ActorTick); // Actor 틱 측정
DECLARE_CYCLE_STAT("Update All Transforms", STAT_UpdateAllTransforms); // 각 Transform의 Update 시간 측정

UWorld::UWorld()
	: CoroutineScheduler(*this)
{
}

UWorld::~UWorld()
{
}

bool UWorld::Init()
{
	// Spawn Actor로 카메라 생성하고 세팅하기
	PersistentLevel = NewObject<ULevel>(this);

	if (!PersistentLevel)
	{
		KRS_LOG(Error, "Failed to create PersistentLevel");
		return false;
	}

	//레벨 연결
	PersistentLevel->SetWorld(this);
	Levels.Add(PersistentLevel);
	CurrentLevel = PersistentLevel;

	//카메라 생성
	CreateMainCamera();

	// 디버그 선 도구를 만든다. FLineBatcher::Init의 렌더러 인자는 쓰이지 않는다.
	LineBatcher = MakeUnique<FLineBatcher>();
	LineBatcher->Init(nullptr, this);

	CreatePhysicsScene();

	return true;
}

AActor* UWorld::DuplicateActor(AActor* Source)
{
	if (!Source || bBegunPlay) return nullptr;
	FObjectDuplicationParameters Params(Source, PersistentLevel);
	Params.DestName = MakeUniqueObjectName(PersistentLevel, Source->GetClass(), Source->GetFName());
	AActor* Copy = Cast<AActor>(StaticDuplicateObjectEx(Params));
	if (!Copy) return nullptr;
	Copy->World = this;
	Copy->Level = PersistentLevel;
	PersistentLevel->AddActor(Copy);
	Copy->RegisterAllComponents();
	return Copy;
}

AActor* UWorld::SpawnActor(UClass* Class, FName InName, const FTransform* Transform)
{
	AActor* NewActor = SpawnActorDeferred(Class, InName, Transform);
	if (NewActor) FinishSpawningActor(NewActor);
	return NewActor;
}

AActor* UWorld::SpawnActorDeferred(UClass* Class, FName InName, const FTransform* Transform)
{
	if (!Class) return nullptr;
	if (!Class->IsChildOf(AActor::StaticClass())) return nullptr;

	// 1. ObjectFactory로 Actor 생성
	AActor* NewActor = NewObject<AActor>(PersistentLevel, Class, InName);

	if (!NewActor)
	{
		KRS_LOG(Error, "SpawnActor : Failed to create Actor");
		return nullptr;
	}

	// 2. Actor에 World/Level 연결
	NewActor->World = this;
	NewActor->Level = PersistentLevel;

	// 3. Transform 적용
	const FTransform SpawnTransform = Transform ? *Transform : FTransform::Identity;

	if (NewActor->GetRootComponent())
	{
		NewActor->GetRootComponent()->SetTransform(SpawnTransform);
	}

	// 4. Level->Actors에 넣는다. 컴포넌트 등록은 FinishSpawningActor에서 한다.
	PersistentLevel->AddActor(NewActor);
	NewActor->bComponentRegistrationDeferred = true;

	return NewActor;
}

void UWorld::FinishSpawningActor(AActor* Actor)
{
	if (!Actor || !Actor->bComponentRegistrationDeferred) return;
	Actor->bComponentRegistrationDeferred = false;

	// 컴포넌트를 월드에 연결한다. 이때 바디·씬 프록시가 현재 Transform으로 만들어진다.
	Actor->RegisterAllComponents();

	// 월드가 재생 중일 때 생성된 액터만 별도 BeginPlay 대기열에 넣는다.
	if (bBegunPlay) BeginPlayList.Enqueue(Actor);
}

void UWorld::Tick(float RealDeltaTime)
{
	bIsTicking = true;

	// Hit Stop 시간 흐름
	if (HitStopTimeRemaining > 0.0f)
	{
		HitStopTimeRemaining = std::max(HitStopTimeRemaining - RealDeltaTime, 0.0f);
	}

	const float DeltaTime = RealDeltaTime * GetEffectiveTimeDilation();
	RealTimeSeconds += RealDeltaTime;
	++TickCount;

	// World 시간 흐름
	if (!bIsPaused)
	{
		TimeSeconds += DeltaTime;
	}

	// 모든 SceneComponent의 Transform 갱신
	{
		SCOPE_CYCLE_COUNTER(STAT_UpdateAllTransforms);
		Scene.UpdateAllTransforms();
	}

	NavigationSystem.RefreshBakeInputs(*this);
	if (IsGameWorld())
	{
		GameWorldTick(DeltaTime);
	}

	if (WorldType == EWorldType::Editor)
	{
		EditorWorldTick(DeltaTime);
	}

	if (WorldType == EWorldType::EditorPreview)
	{
		PreviewWorldTick(DeltaTime);
	}

	// 월드 Tick에서 변경된 변환과 바운드를 렌더링 전에 반영합니다.
	{
		SCOPE_CYCLE_COUNTER(STAT_UpdateAllTransforms);
		Scene.UpdateAllTransforms();
	}

	// Tick 안의 모든 순회(틱 함수, 오브젝트 이터레이터, 오버랩 콜백)가 끝났으므로 이제 해제해도 안전하다.
	bIsTicking = false;
	FlushPendingDestroyActors();
}

void UWorld::AddRenderedViewLocation(const FVector& ViewLocation)
{
	// 새 Tick 뒤 첫 기록이면 직전 프레임 목록을 버리고 이번 프레임 것으로 다시 모은다
	if (ViewLocationsTickCount != TickCount)
	{
		ViewLocationsRenderedLastFrame.Empty();
		ViewLocationsTickCount = TickCount;
	}
	if (ViewLocationsRenderedLastFrame.Num() < MaxRenderedViewLocations)
	{
		ViewLocationsRenderedLastFrame.Add(ViewLocation);
	}
}

void UWorld::StartPhysicsSim()
{
	if (PhysicsScene)
	{
		PhysicsScene->StartFrame();
	}
}

void UWorld::FinishPhysicsSim()
{
	if (PhysicsScene)
	{
		PhysicsScene->EndFrame();
	}
}

void UWorld::GameWorldTick(float DeltaTime)
{
	// 새로운 Actor들의 BeginPlay 실행
	while (!BeginPlayList.IsEmpty())
	{
		AActor* Actor = BeginPlayList.Peek();
		BeginPlayList.Dequeue();

		if (Actor)
		{
			Actor->BeginPlay();
		}
	}

	// 일시 정지 상태라면, 스킵
	if (bIsPaused)
	{
		return;
	}

	SetupPhysicsTickFunctions(DeltaTime);

	// 모든 Actor를 도는 대신 등록된 Tick 함수만 실행한다
	{
		SCOPE_CYCLE_COUNTER(STAT_ActorTick);
		TickTaskManager.RunAllTickGroups(DeltaTime);
	}

	// 코루틴 Tick
	CoroutineScheduler.Tick(DeltaTime);

	// Lua Script 제거 처리
	FLuaBindings::FlushPendingDestroy(this);

	// 플레이어 카메라 업데이트
	if (PlayerController)
	{
		PlayerController->UpdateCameraManager(DeltaTime);
	}
}

void UWorld::EditorWorldTick(float DeltaTime)
{
	// Editor World에서 실행

	// 에디터 월드에서도 파티클 시뮬레이션은 틱이 돌아야 한다 (게임 Tick이 없으므로 직접 호출)
	for (TObjectIterator<UParticleSystemComponent> Comp; Comp; ++Comp)
	{
		// 다른 월드(PIE, 프리뷰) 소속이거나 등록 안 된 컴포넌트는 제외 (PIE 컴포넌트 이중 Tick 방지)
		if (!Comp || !Comp->IsRegistered() || Comp->GetWorld() != this)
		{
			continue;
		}
		Comp->TickComponent(DeltaTime);
	}

	// 스프링 암 컴포넌트도 에디터에서 틱이 돌아야 한다
	for (TObjectIterator<USpringArmComponent> Comp; Comp; ++Comp)
	{
		if (!Comp || !Comp->IsRegistered() || Comp->GetWorld() != this)
		{
			continue;
		}

		Comp->UpdateInEditor();
	}


	for (TObjectIterator<UDecalComponent> Comp; Comp; ++Comp)
	{
		if (!Comp || !Comp->IsRegistered() || Comp->GetWorld() != this)
		{
			continue;
		}
		Comp->UpdateInEditor();
	}
}

void UWorld::PreviewWorldTick(float DeltaTime)
{
	// 스킨드 메시 컴포넌트의 본이 수정되면 갱신되어야 함
	for (TObjectIterator<USkinnedMeshComponent> Comp; Comp; ++Comp)
	{
		if (!Comp || !Comp->IsRegistered() || Comp->GetWorld() != this)
		{
			continue;
		}

		Comp->TickComponent(DeltaTime);
	}

	for (TObjectIterator<UParticleSystemComponent> Comp; Comp; ++Comp)
	{
		// 다른 월드(PIE, 프리뷰) 소속이거나 등록 안 된 컴포넌트는 제외 (PIE 컴포넌트 이중 Tick 방지)
		if (!Comp || !Comp->IsRegistered() || Comp->GetWorld() != this)
		{
			continue;
		}
		Comp->TickComponent(DeltaTime);
	}
}

void UWorld::ClearWorld()
{
	// 지연 삭제 대기 중인 액터는 이미 레벨에서 빠져 있으므로 따로 해제한다.
	FlushPendingDestroyActors();

	NavigationSystem.ResetNavigation();
	NavigationSystem.ClearSceneSettings();

	EndPlay();

	// BeginPlay 대기 중인 Actor 제거
	while (!BeginPlayList.IsEmpty())
	{
		BeginPlayList.Dequeue();
	}

	// 레벨 액터를 메인 카메라로 쓰고 있었다면 ClearActors가 지운 뒤 댕글링이 되므로 기본 카메라로 되돌린다.
	if (MainCamera && MainCamera->GetLevel())
	{
		MainCamera = nullptr;
		CreateMainCamera();
	}

	for (ULevel* Level : Levels)
	{
		// EndPlay 중 자식 액터가 Destroy 되어도 배열 순회가 어긋나지 않도록 스냅샷으로 순회한다
		const TArray<AActor*> ActorsToEnd = Level->Actors;
		for (AActor* Actor : ActorsToEnd)
		{
			if (!Actor || Level->Actors.Find(Actor) == INDEX_NONE) continue;
			if (Actor->HasBegunPlay())
				Actor->EndPlay();
			if (Level->Actors.Find(Actor) == INDEX_NONE) continue;
			Actor->UnregisterAllComponents();
			Actor->RegisterAllActorTickFunctions(false);

			// DestroyActor와 마찬가지로 에디터 등 외부 구독자가 포인터를 정리할 기회를 준다.
			if (GWorldActorDestroyedCallback)
			{
				GWorldActorDestroyedCallback(this, Actor);
			}
		}
		Level->ClearActors();
	}
	// 액터 EndPlay에서 새로 등록한 작업까지 최종 정리한다.
	CoroutineScheduler.Reset();
	// 프록시와 틱 등록은 위 루프에서 액터마다 delete 전에 이미 풀었다. 여기서는 그 경로로 빠지지 않고
	// FScene에 남은 프록시를 마저 비운다. 남겨 두면 지워진 컴포넌트를 가리키는 프록시가 다음 프레임에 터진다.
	Scene.RemoveAllLights();
	Scene.RemoveAllDecals();
	Scene.RemoveAllPrimitives();
	KRS_LOG(Info, "ClearWorld : {} actors remain", PersistentLevel->GetActorNum());
}

// 메인 카메라 생성
void UWorld::CreateMainCamera()
{
	if (MainCamera)
		return;

	MainCamera = NewObject<ACameraActor>();

	if (!MainCamera)
	{
		KRS_LOG(Error, "Failed to create MainCamera");
		return;
	}

	MainCamera->World = this;
	MainCamera->Level = nullptr;
	MainCamera->GetCameraComponent()->SetRelativeLocation(FVector(-5.0f, -5.0f, 5.0f));

	// 메인 카메라는 Level에 속하지 않아 BeginPlay를 거치지 않으므로 여기서 등록한다.
	MainCamera->RegisterAllActorTickFunctions(true);
}

void UWorld::SetMainCamera(ACameraActor* Camera)
{
	if (MainCamera == Camera)
		return;

	if (MainCamera)
		MainCamera->RegisterAllActorTickFunctions(false);

	MainCamera = Camera;

	if (MainCamera)
	{
		MainCamera->World = this;
		MainCamera->RegisterAllActorTickFunctions(true);
	}
}

int32 UWorld::GetActorNum()
{
	return PersistentLevel->GetActorNum();
}

void UWorld::SetOnActorDestroyedCallback(FOnWorldActorDestroyed InCallback)
{
	GWorldActorDestroyedCallback = std::move(InCallback);
}

bool UWorld::IsPendingDestroy(const AActor* Actor) const
{
	return Actor && PendingDestroyActors.Contains(const_cast<AActor*>(Actor));
}

void UWorld::ReleaseWorldReferences(AActor* Actor)
{
	if (!Actor)
		return;

	NavigationSystem.UnregisterNavData(Actor);

	// 컨트롤러가 사라질 폰을 계속 빙의하고 있지 않게 먼저 푼다. 폰이 아직 살아 있을 때 UnPossessed가 불린다.
	if (PlayerController && PlayerController->GetPawn() == Actor)
	{
		PlayerController->UnPossess();
	}
	if (PlayerPawn == Actor)
	{
		PlayerPawn = nullptr;
	}
	if (PlayerController == Actor)
	{
		PlayerController->ClearInputState();
		PlayerController->UnPossess();
		PlayerController = nullptr;
	}
	if (GameMode == Actor) GameMode = nullptr;
	if (HUD == Actor) HUD = nullptr;
	if (MainCamera == Actor)
	{
		// 렌더러는 메인 카메라가 항상 있다고 가정하므로 기본 카메라를 다시 만든다.
		MainCamera = nullptr;
		CreateMainCamera();
	}
}

void UWorld::FlushPendingDestroyActors()
{
	if (PendingDestroyActors.IsEmpty())
		return;

	// 소멸자 안에서 다시 Destroy가 불려도 목록이 꼬이지 않게 옮겨 놓고 해제한다.
	TArray<AActor*> ToDelete = std::move(PendingDestroyActors);
	PendingDestroyActors.Reset();
	for (AActor* Actor : ToDelete)
	{
		delete Actor;
	}
}

void UWorld::CreatePhysicsScene()
{
	PhysicsScene = MakeUnique<FPhysScene>(this);
	if (!PhysicsScene->GetPxScene())
	{
		PhysicsScene.reset();
	}
}

void UWorld::SetupPhysicsTickFunctions(float DeltaSeconds)
{
	const bool bNeedTicks = bShouldSimulatePhysics && PhysicsScene;

	if (bNeedTicks && !StartPhysicsTickFunction.IsTickFunctionRegistered())
	{
		StartPhysicsTickFunction.bCanEverTick = true;
		StartPhysicsTickFunction.TickGroup = ETickingGroup::StartPhysics;
		StartPhysicsTickFunction.Target = this;
		StartPhysicsTickFunction.RegisterTickFunction(TickTaskManager);

		EndPhysicsTickFunction.bCanEverTick = true;
		EndPhysicsTickFunction.TickGroup = ETickingGroup::EndPhysics;
		EndPhysicsTickFunction.Target = this;
		EndPhysicsTickFunction.RegisterTickFunction(TickTaskManager);
	}

	if (bNeedTicks)
	{
		PhysicsScene->SetUpForFrame(DeltaSeconds, PhysicsSettings);
	}
}

bool UWorld::DestroyActor(AActor* Actor)
{
	if (!Actor)
		return false;

	// 이번 Tick에 이미 정리된 액터. 두 번 EndPlay/delete되지 않게 막는다.
	if (IsPendingDestroy(Actor))
		return true;

	ULevel* Level = Actor->GetLevel();

	if (!Level)
		return false;

	// 1. BeginPlay 대기열에서 제거
	TQueue<AActor*> NewBeginPlayList;

	while (!BeginPlayList.IsEmpty())
	{
		AActor* PendingActor = BeginPlayList.Peek();
		BeginPlayList.Dequeue();

		if (PendingActor != Actor)
		{
			NewBeginPlayList.Enqueue(PendingActor);
		}
	}

	BeginPlayList = std::move(NewBeginPlayList);

	// 2. Level의 Actors에서 제거
	for (int32 i = Level->Actors.Num() - 1; i >= 0; --i)
	{
		if (Level->Actors[i] == Actor)
		{
			Level->Actors.RemoveAt(i, 1);
			break;
		}
	}

	FString ActorName = Actor->GetName();
	uint32 ActorUUID = Actor->GetUUID();

	ReleaseWorldReferences(Actor);

	if (Actor->HasBegunPlay())
		Actor->EndPlay();

	// 3. 프록시 제거
	Actor->UnregisterAllComponents();

	Actor->RegisterAllActorTickFunctions(false);

	// 에디터 등 외부 구독자가 댕글링 포인터를 남기지 않도록 실제 메모리 해제 직전에 통지
	if (GWorldActorDestroyedCallback)
	{
		GWorldActorDestroyedCallback(this, Actor);
	}

	// 4. Actor 삭제. Tick 중이면 호출자(자기 Tick, 오버랩 콜백, 이터레이터 루프)가
	// 아직 이 포인터를 들고 있을 수 있으므로 메모리 해제만 Tick 끝으로 미룬다.
	if (bIsTicking)
	{
		PendingDestroyActors.Add(Actor);
	}
	else
	{
		delete Actor;
	}

	KRS_LOG(Info, "Destroy Actor : {} UUID {}", ActorName, ActorUUID);

	return true;
}

// 다른 World의 객체를 제외하고 Component 교차 중 최근접 결과를 선택한다.
bool UWorld::RaycastSingle(const FRay& WorldRay, FHitResult& OutHit, float MaxDistance, ECollisionChannel TraceChannel, const FCollisionQueryParams& Params, const FCollisionResponseParams& ResponseParams)
{
	return SweepSingle(WorldRay, MaxDistance, 0.0f, OutHit, TraceChannel, Params, ResponseParams);
}

bool UWorld::SweepSingle(const FRay& WorldRay, float MaxDistance, float Radius, FHitResult& OutHit, ECollisionChannel TraceChannel, const FCollisionQueryParams& Params, const FCollisionResponseParams& ResponseParams)
{
	OutHit = FHitResult(1.0f);
	return PhysicsScene && PhysicsScene->SweepSingle(WorldRay, MaxDistance, Radius, OutHit, CreateTraceQueryFilterData(TraceChannel, ResponseParams), Params);
}

bool UWorld::SweepSingleByObjectType(const FRay& WorldRay, float MaxDistance, float Radius, FHitResult& OutHit, const FCollisionObjectQueryParams& ObjectParams, const FCollisionQueryParams& Params)
{
	OutHit = FHitResult(1.0f);
	return PhysicsScene && PhysicsScene->SweepSingle(WorldRay, MaxDistance, Radius, OutHit, CreateObjectQueryFilterData(ObjectParams), Params);
}

bool UWorld::OverlapBlockingTest(const FVector& Position, float Radius, ECollisionChannel TraceChannel, const FCollisionQueryParams& Params, const FCollisionResponseParams& ResponseParams) const
{
	return PhysicsScene && PhysicsScene->OverlapBlockingTest(Position, Radius, CreateTraceQueryFilterData(TraceChannel, ResponseParams), Params);
}

bool UWorld::SweepSingleInEditor(const FRay& Ray, float MaxDistance, float Radius, FHitResult& OutHit, const FCollisionFilterData& QueryFilter, const FCollisionQueryParams& Params)
{
	OutHit = FHitResult(1.0f);
	if (IsGameWorld() || MaxDistance <= 0.0f || !std::isfinite(MaxDistance) || Radius < 0.0f || !std::isfinite(Radius))
		return false;
	const FVector Direction = Ray.Direction.GetSafeNormal();
	if (Direction.SizeSquared() <= SMALL_NUMBER)
		return false;
	Scene.UpdateAllTransforms();
	const FVector Extent(Radius);
	const bool bPhysicsHit = PhysicsScene && PhysicsScene->SweepSingle(Ray, MaxDistance, Radius, OutHit, QueryFilter, Params);
	float Nearest = bPhysicsHit ? OutHit.Distance : MaxDistance;
	// 기존 editor AABB 충돌 계약만 보존한다. 게임 query의 fallback이 아니다.
	const auto TraceBounds = [&](UPrimitiveComponent* Component, const FBox& Bounds)
	{
		if (!Component || Component->GetWorld() != this || !Params.AllowsComponent(*Component))
			return false;
		const ECollisionEnabled Enabled = Component->BodyInstance.CollisionEnabled;
		if ((Enabled != ECollisionEnabled::QueryOnly && Enabled != ECollisionEnabled::QueryAndPhysics) ||
			CalcQueryHitType(QueryFilter, Component->BodyInstance.GetShapeFilterData()) != ECollisionQueryHitType::Block)
			return false;
		const FVector Min = Bounds.Min - Extent, Max = Bounds.Max + Extent;
		float Enter = 0.0f, Exit = Nearest;
		FVector Normal = -Direction;
		for (int32 Axis = 0; Axis < 3; ++Axis)
		{
			if (std::abs(Direction[Axis]) <= SMALL_NUMBER)
			{
				if (Ray.Origin[Axis] < Min[Axis] || Ray.Origin[Axis] > Max[Axis]) return false;
				continue;
			}
			float Near = (Min[Axis] - Ray.Origin[Axis]) / Direction[Axis];
			float Far = (Max[Axis] - Ray.Origin[Axis]) / Direction[Axis];
			if (Near > Far) std::swap(Near, Far);
			if (Near > Enter)
			{
				Enter = Near;
				Normal = FVector::ZeroVector;
				Normal[Axis] = Direction[Axis] > 0.0f ? -1.0f : 1.0f;
			}
			Exit = std::min(Exit, Far);
			if (Enter > Exit) return false;
		}
		Nearest = Enter;
		OutHit = FHitResult(1.0f);
		OutHit.bBlockingHit = true;
		OutHit.bStartPenetrating = Enter == 0.0f;
		OutHit.HitComponent = Component;
		OutHit.Distance = Enter;
		OutHit.Time = Enter / MaxDistance;
		OutHit.TraceStart = Ray.Origin;
		OutHit.TraceEnd = Ray.Origin + Direction * MaxDistance;
		OutHit.Location = Ray.Origin + Direction * Enter;
		OutHit.ImpactPoint = OutHit.Location - Normal * Radius;
		OutHit.Normal = OutHit.ImpactNormal = Normal;
		return true;
	};
	// 후보: 렌더 BVH의 보이는 mesh와, BVH에 없는 shape component. 고르는 규칙은 위 response 판정 하나다.
	for (TObjectIterator<UPrimitiveComponent> It; It; ++It)
		if (Cast<UShapeComponent>(*It))
			TraceBounds(*It, (*It)->CalcBounds());
	const FPreparedRay PreparedRay(FRay(Ray.Origin, Direction));
	Scene.BVH.TraceClosest([&](const FBox& Bounds, float& Enter)
	{
		return RayIntersectsAABB(PreparedRay, Bounds.Min - Extent, Bounds.Max + Extent, Enter);
	}, [&](FPrimitiveSceneProxy* Proxy, float& Best)
	{
		if (!Proxy || !Proxy->GetMesh() || !Proxy->GetComponent()->IsShown(true)) return false;
		if (!TraceBounds(Proxy->GetComponent(), Proxy->GetComponent()->CalcBounds())) return false;
		Best = Nearest;
		return true;
	}, Nearest);
	return OutHit.bBlockingHit;
}

bool UWorld::LineTraceSingle(const FRay& WorldRay, FHitResult& OutHit,
	FBillboardTraceTransform ResolveBillboard, const void* ViewContext)
{
	SCOPE_CYCLE_COUNTER_ALWAYS(EditorStats::STAT_PickingTime_Name);
	OutHit = FHitResult();
	float NearestT = std::numeric_limits<float>::max();

	const auto TraceComponent = [&](FPrimitiveSceneProxy* Proxy, float& InOutNearestT)
		{
			if (UStaticMesh* Mesh = Proxy ? Proxy->GetMesh() : nullptr)
			{
				if (!Proxy->IsVisible())
					return false;

				const FMatrix& WorldToLocal = Proxy->GetWorldToLocal();
				const FRay LocalRay{
					.Origin = WorldToLocal.TransformPosition(WorldRay.Origin),
					.Direction = WorldToLocal.TransformVector(WorldRay.Direction)
				};

				float T = InOutNearestT;
				if (!RayIntersectsMesh(LocalRay, Mesh->GetMeshData(), T))
					return false;

				OutHit = FHitResult();
				OutHit.HitComponent = Proxy->GetComponent();
				OutHit.Distance = T;
				OutHit.ImpactPoint = WorldRay.Origin + WorldRay.Direction * T;
				InOutNearestT = T;
				return true;
			}

			UPrimitiveComponent* Component = Proxy ? Proxy->GetComponent() : nullptr;

			if (!Component || !Component->IsVisible())
				return false;
			if (USkeletalMeshComponent* Skeletal = Cast<USkeletalMeshComponent>(Component);
				Skeletal && Skeletal->HasArticulatedBodies())
			{
				FHitResult BodyHit;
				if (!Skeletal->RaycastPhysicsBodies(WorldRay, BodyHit) || BodyHit.Distance >= InOutNearestT)
					return false;
				OutHit = BodyHit;
				InOutNearestT = BodyHit.Distance;
				return true;
			}

			if (UBillboardComponent* Billboard = Cast<UBillboardComponent>(Component))
			{
				if (!ResolveBillboard)
				{
					FHitResult Hit;
					if (!Billboard->LineTraceComponent(WorldRay, Hit) ||
						Hit.Distance >= InOutNearestT)
					{
						return false;
					}

					OutHit = Hit;
					InOutNearestT = Hit.Distance;
					return true;
				}

				const FMatrix BillboardToWorld = ResolveBillboard(*Billboard, ViewContext);

				const FRay LocalRay = ToLocalRay(WorldRay, BillboardToWorld);

				float T = InOutNearestT;
				if (!Billboard->LineTraceComponentLocal(LocalRay, T))
				{
					return false;
				}

				OutHit = FHitResult();
				OutHit.HitComponent = Billboard;
				OutHit.Distance = T;
				OutHit.ImpactPoint = WorldRay.Origin + WorldRay.Direction * T;
				InOutNearestT = T;
				return true;
			}

			const FMatrix& WorldToLocal = Proxy->GetWorldToLocal();
			const FRay LocalRay{
				.Origin = WorldToLocal.TransformPosition(WorldRay.Origin),
				.Direction = WorldToLocal.TransformVector(WorldRay.Direction)
			};

			float T = InOutNearestT;
			FVector WorldNormal = FVector::ZeroVector;
			if (!Component->LineTraceComponentLocal(LocalRay, T, &WorldNormal))
			{
				return false;
			}

			OutHit = FHitResult();
			OutHit.ImpactNormal = WorldNormal;
			OutHit.HitComponent = Component;
			OutHit.Distance = T;
			OutHit.ImpactPoint = WorldRay.Origin + WorldRay.Direction * T;
			InOutNearestT = T;
			return true;
		};

	const FPreparedRay PreparedRay(WorldRay);

	Scene.BVH.TraceClosest(
		[&](const FBox& Bounds, float& OutEnterT) { return RayIntersectsAABB(PreparedRay, Bounds.Min, Bounds.Max, OutEnterT); },
		[&](FPrimitiveSceneProxy* Proxy, float& OutNearestT) { return TraceComponent(Proxy, OutNearestT); },
		NearestT);

	return OutHit.HitComponent != nullptr;
}

void UWorld::BeginPlay()
{
	if (!IsGameWorld() || bBegunPlay) return;

	UClass* ModeClass = FindClass(GameModeClassName);
	if (!ModeClass || !ModeClass->IsChildOf(AGameMode::StaticClass()) || !ModeClass->Constructor)
		ModeClass = AGameMode::StaticClass();
	GameMode = Cast<AGameMode>(SpawnActor(ModeClass));
	if (!GameMode) return;
	if (!PlayerPawn && PlayerPawnClassName.empty())
	{
		for (AActor* Actor : PersistentLevel->GetActors())
		{
			if (APawn* Pawn = Cast<APawn>(Actor)) { PlayerPawn = Pawn; break; }
		}
	}
	GameMode->SpawnPlayer(PlayerPawn, PlayerController);
	if (PlayerController)
	{
		UClass* HUDClass = GetHUDClass();
		HUD = Cast<AGameHUD>(SpawnActor(HUDClass));
		if (HUD)
		{
			HUD->SetOwningPlayerController(PlayerController);
			PlayerController->SetHUD(HUD);
		}
	}

	// 기존 액터 목록을 고정한 후 시작한다. BeginPlay 중 생성된 액터는 대기열로 간다.
	TArray<AActor*> InitialActors;
	for (ULevel* Level : Levels)
		if (Level)
			for (AActor* Actor : Level->GetActors())
				if (Actor) InitialActors.Add(Actor);
	bBegunPlay = true;
	for (AActor* Actor : InitialActors)
		Actor->BeginPlay();

	// BeginPlay 중 생성된 액터도 PIE 입력 전에 시작한다.
	while (!BeginPlayList.IsEmpty())
	{
		AActor* Actor = BeginPlayList.Peek();
		BeginPlayList.Dequeue();
		if (Actor) Actor->BeginPlay();
	}

	bShouldSimulatePhysics = (PhysicsScene != nullptr);
}

void UWorld::EndPlay()
{
	CoroutineScheduler.Reset();
	bBegunPlay = false;
	if (HUD) HUD->HideWidget();
	if (PlayerController)
	{
		PlayerController->SetHUD(nullptr);
		PlayerController->ClearInputState();
		PlayerController->UnPossess();
	}
	PlayerController = nullptr;
	PlayerPawn = nullptr;
	GameMode = nullptr;
	HUD = nullptr;
	bIsPaused = false;

	bShouldSimulatePhysics = false;
	StartPhysicsTickFunction.UnRegisterTickFunction();
	EndPhysicsTickFunction.UnRegisterTickFunction();
}

namespace
{
	UClass* ResolveGameClass(const FString& Name, UClass* Base, UClass* Fallback)
	{
		UClass* Class = Name.empty() ? nullptr : FindClass(Name);
		return Class && Class->IsChildOf(Base) && Class->Constructor ? Class : Fallback;
	}
}

UClass* UWorld::GetGameModeClass() const
{
	return ResolveGameClass(GameModeClassName, AGameMode::StaticClass(), AGameMode::StaticClass());
}

UClass* UWorld::GetDefaultPawnClass() const
{
	UClass* ModeClass = GetGameModeClass();
	const AGameMode* ActiveMode = GameMode ? GameMode : (ModeClass ? ModeClass->GetDefaultObject<AGameMode>() : nullptr);
	return ResolveGameClass(PlayerPawnClassName, APawn::StaticClass(),
		ActiveMode ? ActiveMode->GetDefaultPawnClass() : ADefaultPawn::StaticClass());
}

UClass* UWorld::GetPlayerControllerClass() const
{
	UClass* ModeClass = GetGameModeClass();
	const AGameMode* ActiveMode = GameMode ? GameMode : (ModeClass ? ModeClass->GetDefaultObject<AGameMode>() : nullptr);
	return ResolveGameClass(PlayerControllerClassName, APlayerController::StaticClass(),
		ActiveMode ? ActiveMode->GetPlayerControllerClass() : AMyPlayerController::StaticClass());
}

UClass* UWorld::GetHUDClass() const
{
	UClass* ModeClass = GetGameModeClass();
	const AGameMode* ActiveMode = GameMode ? GameMode : (ModeClass ? ModeClass->GetDefaultObject<AGameMode>() : nullptr);
	return ResolveGameClass(HUDClassName, AGameHUD::StaticClass(),
		ActiveMode ? ActiveMode->GetHUDClass() : AGameHUD::StaticClass());
}

bool UWorld::SetGameModeClass(UClass* Class)
{
	if (Class && (!Class->IsChildOf(AGameMode::StaticClass()) || !Class->Constructor)) return false;
	const FString NextName = Class ? Class->Name : FString();
	if (GameModeClassName == NextName) return true;
	GameModeClassName = NextName;
	PlayerPawnClassName.clear();
	PlayerControllerClassName.clear();
	HUDClassName.clear();
	return true;
}

bool UWorld::SetPlayerPawnClass(UClass* Class)
{
	if (Class && (!Class->IsChildOf(APawn::StaticClass()) || !Class->Constructor)) return false;
	PlayerPawnClassName = Class ? Class->Name : "";
	return true;
}

bool UWorld::SetPlayerControllerClass(UClass* Class)
{
	if (Class && (!Class->IsChildOf(APlayerController::StaticClass()) || !Class->Constructor)) return false;
	PlayerControllerClassName = Class ? Class->Name : "";
	return true;
}

bool UWorld::SetHUDClass(UClass* Class)
{
	if (Class && (!Class->IsChildOf(AGameHUD::StaticClass()) || !Class->Constructor)) return false;
	HUDClassName = Class ? Class->Name : "";
	return true;
}

UWorld* UWorld::CreateWorld(const EWorldType InWorldType, bool bInformEngineOfWorld, FName WorldName)
{
	UWorld* NewWorld = NewObject<UWorld>(nullptr, WorldName);
	NewWorld->SetFlags(EObjectFlags::RF_Transactional);
	NewWorld->WorldType = InWorldType;
	NewWorld->Init();

	return NewWorld;
}

void UWorld::SetCurrentLevel(ULevel* InLevel)
{
	if (CurrentLevel == InLevel)
		return;

	NavigationSystem.ResetNavigation();
	CurrentLevel = InLevel;
	NavigationSystem.RestoreNavigation(*this);
}

UWorld* UWorld::GetDuplicatedWorldForPIE(UWorld* InWorld)
{
	if (!InWorld)
	{
		return nullptr;
	}

	UWorld* PIEWorld = CreateWorld(EWorldType::PIE, false);

	FObjectDuplicationParameters Params(InWorld, nullptr);
	Params.DuplicationSeed.Add(InWorld, PIEWorld);
	Params.DuplicationSeed.Add(InWorld->GetPersistentLevel(), PIEWorld->GetPersistentLevel());
	Params.PortFlags = EPropertyPortFlags::PPF_DuplicateForPIE;

	StaticDuplicateObjectEx(Params);
	FNavigationSystem& PIENavigation = PIEWorld->GetNavigationSystem();
	PIENavigation.RestoreNavigation(*PIEWorld);
	PIENavigation.CopyBuildDebugFrom(InWorld->GetNavigationSystem());

	return PIEWorld;
}

void UWorld::PostDuplicate(bool bDuplicateForPIE)
{
	Super::PostDuplicate(bDuplicateForPIE);

	if (!bDuplicateForPIE)
	{
		assert(PersistentLevel);

		// Update the persistent level's owning world. This is needed for some initialization
		if (!PersistentLevel->OwningWorld)
		{
			PersistentLevel->OwningWorld = this;
		}
	}

	for (AActor* Actor : PersistentLevel->GetActors())
	{
		if (!Actor)
			continue;

		for (UActorComponent* Component : Actor->GetComponents())
			if (USceneComponent* SceneComp = Cast<USceneComponent>(Component))
				SceneComp->MarkTransformDirty();

		Actor->RegisterAllComponents();

	}

	Scene.BuildBVH();
}

void UWorld::Serialize(FStructuredArchive::FRecord Record)
{
	if (Record.GetUnderlyingArchive().IsSaving())
		NavigationSystem.RefreshBakeInputs(*this);
	Super::Serialize(Record);   // "Properties"

	NavigationSystem.SerializeSettings(Record);
	PersistentLevel->Serialize(Record.EnterRecord("PersistentLevel"));
}

float UWorld::GetEffectiveTimeDilation() const
{
	const float HitStop = (HitStopTimeRemaining > 0.0f) ? HitStopDilation : 1.0f;
	return FMath::Clamp(GlobalTimeDilation * CinematicTimeDilation * HitStop, MinTimeDilation, MaxTimeDilation);
}

void UWorld::SetGlobalTimeDilation(float InDilation)
{
	GlobalTimeDilation = FMath::Clamp(InDilation, MinTimeDilation, MaxTimeDilation);
}

void UWorld::StartHitStop(float Duration, float Dilation)
{
	// 진행 중인 히트스탑이 있으면 더 강한(느린) 쪽을 유지한다.
	// 약하고 짧은 히트스탑이 들어와 진행 중인 강한 히트스탑을 덮어쓰지 않게 한다.
	if (HitStopTimeRemaining > 0.0f)
	{
		HitStopDilation = std::min(HitStopDilation, Dilation);
	}
	else
	{
		HitStopDilation = Dilation;
	}
	HitStopTimeRemaining = std::max(HitStopTimeRemaining, Duration);
}


