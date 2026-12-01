#include "EnginePCH.h"
#include "Actor.h"
#include "Engine/World.h"
#include "Engine/Level.h"
#include "Components/SceneComponent.h"
#include "Components/ExponentialHeightFogComponent.h"
#include "Core/EngineLog.h"
#include "UObject/Object.h"

#include "Components/ScriptComponent.h"
#include "Script/LuaBindings.h"
#include "Script/LuaScriptManager.h"

#include "Camera/CameraComponent.h"
#include "Camera/PlayerCameraManager.h"
enum class EAttachmentRule;

namespace
{
	AActor::FOnComponentDestroyed GComponentDestroyedCallback;
}

void AActor::SetOnComponentDestroyedCallback(FOnComponentDestroyed InCallback)
{
	GComponentDestroyedCallback = std::move(InCallback);
}

AActor::AActor()
{
	PrimaryActorTick.Target = this;
	SetRootComponent(CreateDefaultSubobject<USceneComponent>("DefaultSceneRoot"));
}

AActor::~AActor()
{
	// Detach other actors before their parent components disappear.
	for (UActorComponent* Owned : Components)
		if (auto* Scene = Cast<USceneComponent>(Owned))
		{
			const auto Children = Scene->GetAttachChildren();
			for (USceneComponent* Child : Children)
				if (Child && Child->GetOwner() != this)
					Child->DetachFromParent(EAttachmentRule::KeepWorld);
		}
	TArray<UActorComponent*> ToDelete = Components;
	Components.Reset();
	RootComponent = nullptr;

	for (UActorComponent* Component : ToDelete)
	{
		delete Component;
	}
}

void AActor::BeginPlay()
{
	if (bHasBegunPlay || !World || !World->HasBegunPlay()) return;
	RegisterAllComponents();
	bHasBegunPlay = true;
	// 스크립트의 BeginPlay는 다른 컴포넌트가 모두 준비된 뒤, 붙인 순서대로 실행한다.
	// BeginPlay 도중 컴포넌트가 추가될 수 있어 복사본을 돈다.
	const TArray<UActorComponent*> Begun = Components;
	for (UActorComponent* Component : Begun)
		if (Component && !Cast<UScriptComponent>(Component)) Component->BeginPlayComponent();

	RegisterAllActorTickFunctions(true);

	for (UActorComponent* Component : Begun)
		if (Component && Cast<UScriptComponent>(Component)) Component->BeginPlayComponent();
}

void AActor::TickActor(float DeltaTime)
{
	Tick(DeltaTime);
}

void AActor::EndPlay()
{
	const TArray<UActorComponent*> Ending = Components;
	for (UActorComponent* Component : Ending)
		if (Component) Component->EndPlayComponent();

	// 코루틴과 Lua 콜백은 액터 단위로 묶여 있다. 스크립트가 모두 끝난 뒤 한 번에 정리한다.
	if (World) World->GetCoroutineScheduler().StopAll(this);
	FLuaBindings::ReleaseCallbacks(this);
}

void AActor::CallScripts(const char* Name, AActor* Other)
{
	// 스크립트가 컴포넌트를 추가하거나 지워도 안전하도록 복사본을 돈다.
	const TArray<UActorComponent*> Current = Components;
	for (UActorComponent* Component : Current)
	{
		if (Components.Find(Component) == INDEX_NONE) continue;
		if (UScriptComponent* Script = Cast<UScriptComponent>(Component))
			Script->CallScript(Name, Other);
	}
}

bool AActor::TryCallScripts(const char* Name, float X, float Y)
{
	const TArray<UActorComponent*> Current = Components;
	for (UActorComponent* Component : Current)
	{
		if (Components.Find(Component) == INDEX_NONE)
			continue;

		if (auto* Script = Cast<UScriptComponent>(Component))
		{
			if (Script->TryCallScript(Name, X, Y))
				return true;
		}
	}
}

void AActor::RegisterAllActorTickFunctions(bool bRegister)
{
	if (bRegister && !World)
		return;

	// bCanEverTick이 꺼진 함수는 등록하지 않으므로 정적 메시 액터는 매 프레임 순회 대상에서 빠진다.
	auto Apply = [&](FTickFunction& Function)
		{
			if (bRegister)
				Function.RegisterTickFunction(World->GetTickTaskManager());
			else
				Function.UnRegisterTickFunction();
		};

	Apply(PrimaryActorTick);
	for (UActorComponent* Component : Components)
	{
		if (Component)
			Component->RegisterComponentTickFunctions(bRegister);
	}
}

bool AActor::MakeRootComponent(USceneComponent* Component)
{
	if (!Component || Component == RootComponent || Component->GetOwner() != this ||
		fabsf(Component->GetWorldMatrix().Determinant()) < 1e-12f) return false;
	USceneComponent* OldRoot = RootComponent;
	USceneComponent* ActorParent = OldRoot ? OldRoot->GetAttachParent() : nullptr;
	Component->DetachFromParent(EAttachmentRule::KeepWorld);
	SetRootComponent(Component);
	if (ActorParent && ActorParent->GetOwner() != this)
		Component->SetupAttachment(ActorParent, EAttachmentRule::KeepWorld);
	if (OldRoot) OldRoot->SetupAttachment(Component, EAttachmentRule::KeepWorld);
	return true;
}

void AActor::Serialize(FStructuredArchive::FRecord Record)
{
	Super::Serialize(Record);   // "Properties"

	FArchive& Ar = Record.GetUnderlyingArchive();

	if (Ar.HasAnyPortFlags(EPropertyPortFlags::PPF_Duplicate))
	{
		int32 Num = Components.Num();
		FStructuredArchive::FArray ActorArray = Record.EnterArray("Components", Num);
		if (Ar.IsLoading())
			Components.SetNum(Num);
		for (int32 i = 0; i < Num; ++i)
		{
			UObject* Obj = Components[i];
			ActorArray.EnterElement() << Obj;
			Components[i] = static_cast<UActorComponent*>(Obj);
		}

		UObject* WorldObj = World;
		UObject* LevelObj = Level;
		UObject* RootObj = RootComponent;
		Record << SA_VALUE("OwningWorld", WorldObj);
		Record << SA_VALUE("OwningLevel", LevelObj);
		Record << SA_VALUE("RootComponent", RootObj);
		World = static_cast<UWorld*>(WorldObj);
		Level = static_cast<ULevel*>(LevelObj);
		RootComponent = static_cast<USceneComponent*>(RootObj);
		return;
	}

    FString SavedRootName = RootComponent ? RootComponent->GetName() : "";
    if (auto Slot = Record.TryEnterField("RootComponentName", true)) Slot.GetValue() << SavedRootName;
    TArray<UActorComponent*> SavedComponents;
	if (Ar.IsSaving())
	{
		for (UActorComponent* Component : Components)
		{
			if (Component)
			{
				SavedComponents.Add(Component);
			}

		}
	}

	struct FPendingAttachment
	{
		USceneComponent* Child;
		FString ParentName;
	};
	TArray<FPendingAttachment> PendingAttachments;

	int32 Num = SavedComponents.Num();
	FStructuredArchive::FArray ComponentArray = Record.EnterArray("Components", Num);
	for (int32 i = 0; i < Num; ++i)
	{
		FStructuredArchive::FRecord ComponentRecord = ComponentArray.EnterElement().EnterRecord();
		FString ParentName;

		if (Ar.IsSaving())
		{
			UActorComponent* Component = SavedComponents[i];
			FString Name = Component->GetName();
			FString ClassName = Component->GetClass()->Name;
			FString DefaultName = Component->GetDefaultSubobjectName().ToString();
			if (Component->GetDefaultSubobjectName().IsNone()) DefaultName.clear();
			ComponentRecord << SA_VALUE("DefaultSubobjectName", DefaultName);
			if (USceneComponent* SceneComponent = Cast<USceneComponent>(Component))
			{
				ParentName = SceneComponent->GetAttachParent() && SceneComponent->GetAttachParent()->GetOwner() == this
                    ? SceneComponent->GetAttachParent()->GetName() : "";
			}
			ComponentRecord << SA_VALUE("Name", Name) << SA_VALUE("Class", ClassName) << SA_VALUE("Parent", ParentName);
			Component->Serialize(ComponentRecord);
			continue;
		}

		FString Name, ClassName;
		ComponentRecord << SA_VALUE("Name", Name) << SA_VALUE("Class", ClassName) << SA_VALUE("Parent", ParentName);

		UActorComponent* Component = FindComponentByName(FName(Name));
		FString DefaultName;
		if (auto Slot = ComponentRecord.TryEnterField("DefaultSubobjectName", false)) Slot.GetValue() << DefaultName;
		if (!Component && !DefaultName.empty())
		{
			for (UActorComponent* Candidate : Components)
				if (Candidate->GetDefaultSubobjectName() == FName(DefaultName) && Candidate->GetClass() == FindClass(ClassName))
				{
					Component = Candidate;
					Component->SetName(FName(Name));
					break;
				}
		}
		if (!Component)
		{
			UClass* ComponentClass = FindClass(ClassName);

			if (!ComponentClass || !ComponentClass->IsChildOf(UActorComponent::StaticClass()))
			{
				KRS_LOG(Warning, "Load: unknown component class '{}'", ClassName);
				continue;
			}

			Component = AddComponent(ComponentClass, FName(Name));
		}

		if (!Component || Component->GetClass() != FindClass(ClassName))
		{
			KRS_LOG(Warning, "Load: component {} ({}) failed", Name, ClassName);
			continue;
		}

		// AddComponent는 SceneComponent를 기본 Root에 자동 부착한다. 저장 데이터에서
		// Parent가 비어 있으면 이 자동 부착을 먼저 풀어 Transform을 독립 월드 Transform으로 읽는다.
		if (USceneComponent* SceneComponent = Cast<USceneComponent>(Component);
			SceneComponent && ParentName.empty() && SceneComponent != RootComponent)
		{
			SceneComponent->DetachFromParent(EAttachmentRule::KeepRelative);
		}

		Component->Serialize(ComponentRecord);
		if (USceneComponent* SceneComponent = Cast<USceneComponent>(Component))
		{
			if (!ParentName.empty())
			{
				PendingAttachments.Add({ SceneComponent, ParentName });
			}
		}
	}

    if (Ar.IsLoading() && !SavedRootName.empty())
        if (auto* SavedRoot = Cast<USceneComponent>(FindComponentByName(FName(SavedRootName))))
            SetRootComponent(SavedRoot);

    for (const FPendingAttachment& Attachment : PendingAttachments)
	{
		USceneComponent* ParentComponent = Cast<USceneComponent>(FindComponentByName(FName(Attachment.ParentName)));
		if (ParentComponent)
		{
			Attachment.Child->SetupAttachment(ParentComponent);
		}
	}

	// 옛 씬: 액터에 직접 저장된 스크립트 경로를 컴포넌트로 옮긴다.
	if (Ar.IsLoading() && !ScriptPath.empty())
	{
		if (UScriptComponent* Script = Cast<UScriptComponent>(AddComponent(UScriptComponent::StaticClass(), FName("None"))))
		{
			Script->SetScriptPath(ScriptPath);
			KRS_LOG(Info, "[Lua] {} : moved legacy script path to {} ({})", GetName(), Script->GetName(), Script->GetScriptPath());
		}
		ScriptPath.clear();
	}
}


void AActor::RemoveOwnedComponent(UActorComponent* Component)
{
	for (uint32 i = 0; i < Components.Num(); ++i)
	{
		if (Components[i] == Component)
		{
			Components.RemoveAt(i, 1);
			break;
		}
	}

	if (RootComponent == Component)
	{
		RootComponent = nullptr;
	}
}

FVector AActor::GetActorLocation() const
{
	if (RootComponent)
	{
		return RootComponent->GetWorldLocation();
	}
	return FVector::ZeroVector;
}

FRotator AActor::GetActorRotation() const
{
	if (RootComponent)
	{
		return RootComponent->GetWorldRotation();
	}
	return FRotator();
}

FVector AActor::GetActorScale3D() const
{
	if (RootComponent)
	{
		return RootComponent->GetWorldScale3D();
	}
	return FVector::OneVector;
}

FQuat AActor::GetActorQuat() const
{
	if (RootComponent)
	{
		return RootComponent->GetWorldRotation().Quaternion();
	}
	return FQuat::Identity();
}

FTransform AActor::GetActorTransform() const
{
	if (RootComponent)
	{
		return FTransform(
			RootComponent->GetWorldRotation(),
			RootComponent->GetWorldLocation(),
			RootComponent->GetWorldScale3D()
		);

		// return FTransform(RootComponent->GetWorldMatrix());
	}
	return FTransform::Identity;
}

bool AActor::Destroy()
{
	if (!World)
		return false;

	return World->DestroyActor(this);
}

UActorComponent* AActor::AddComponent(UClass* ComponentClass, FName Name)
{
	if (!ComponentClass || !ComponentClass->IsChildOf(UActorComponent::StaticClass()))
	{
		return nullptr;
	}


	if (FName(Name) == FName("None"))
	{
		Name = MakeUniqueObjectName(this, ComponentClass);
	}

	UActorComponent* NewComponent = NewObject<UActorComponent>(this, ComponentClass, Name);
	if (!NewComponent) { return nullptr; }

	if (USceneComponent* SceneComponent = Cast<USceneComponent>(NewComponent))
	{
		SceneComponent->SetupAttachment(RootComponent, EAttachmentRule::KeepRelative);
	}

	NewComponent->SetOwner(this);
	Components.Add(NewComponent);
	// 지연 스폰 중이면 FinishSpawningActor의 RegisterAllComponents가 한꺼번에 등록한다
	if (!bComponentRegistrationDeferred)
		NewComponent->RegisterComponent();

	return NewComponent;
}

void AActor::DestroyComponent(UActorComponent* Component)
{
	if (!Component)
		return;

	if (Component == RootComponent)
	{
		KRS_LOG(Warning, "DefaultSceneRoot cannot be deleted.");
		return;
	}

	if (USceneComponent* Parent = Cast<USceneComponent>(Component))
	{
		TArray<USceneComponent*> Children = Parent->GetAttachChildren();
		for (USceneComponent* Candidate : Children)
		{
			if (!Candidate) { continue; }

			Candidate->DetachFromParent(EAttachmentRule::KeepWorld);
			Candidate->SetupAttachment(Parent->GetAttachParent(), EAttachmentRule::KeepWorld);
		}
	}

	Component->EndPlayComponent();
	Component->UnregisterComponent();
	RemoveOwnedComponent(Component);

	if (GComponentDestroyedCallback)
	{
		GComponentDestroyedCallback(Component);
	}

	delete Component;
	return;
}

void AActor::OnDefaultSubobjectCreated(UObject* Subobject)
{
	if (UActorComponent* Component = Cast<UActorComponent>(Subobject))
	{
		Component->SetOwner(this);
		// 재활용된 기본 서브오브젝트가 중복 등록되어 소멸 시 이중 해제되는 것을 방지한다
		if (Components.Find(Component) == INDEX_NONE)
		{
			Components.Add(Component);
		}
	}
}

UActorComponent* AActor::FindComponentByName(FName Name) const
{
	for (UActorComponent* Component : Components)
		if (Component && Component->GetFName() == Name)
			return Component;
	return nullptr;
}

void AActor::RegisterAllComponents()
{
	if (!World) return;

	for (UActorComponent* Component : Components)
	{
		if (Component && !Component->IsRegistered())
			Component->RegisterComponentWithWorld(World);
	}
}

void AActor::UnregisterAllComponents()
{
	for (UActorComponent* Component : Components)
	{
		if (Component && Component->IsRegistered())
			Component->UnregisterComponent();
	}
}

bool AActor::TryGetActorBounds(FBox& OutBounds) const
{
	bool bHasBounds = false;

	for (UActorComponent* Component : Components)
	{
		UPrimitiveComponent* Primitive = Cast<UPrimitiveComponent>(Component);
		if (!Primitive)
			continue;

		FBox PrimitiveBounds = Primitive->CalcBounds();
		if (bHasBounds)
		{
			OutBounds.Expand(PrimitiveBounds);
		}
		else
		{
			OutBounds = PrimitiveBounds;
			bHasBounds = true;
		}
	}

	return bHasBounds;
}

void AActor::NotifyActorBeginOverlap(AActor* OtherActor)
{
	CallScripts("OnBeginOverlap", OtherActor);
}

void AActor::NotifyActorEndOverlap(AActor* OtherActor)
{
	CallScripts("OnEndOverlap", OtherActor);
}

void AActor::NotifyHit(AActor* OtherActor)
{
	CallScripts("OnHit", OtherActor);
}

void AActor::NotifyDeath(AActor* OtherActor)
{
	CallScripts("OnDeath", OtherActor);
}

bool AActor::IsOverlappingActor(const AActor* Other) const
{
	if (!Other)
		return false;

	for (UActorComponent* Component : Components)
	{
		UPrimitiveComponent* Primitive =
			Cast<UPrimitiveComponent>(Component);

		if (!Primitive)
			continue;

		for (const FOverlapInfo& Info :
			Primitive->GetOverlapInfos())
		{
			if (Info.OtherComp &&
				Info.OtherComp->GetOwner() == Other)
			{
				return true;
			}
		}
	}

	return false;	return false;
}

void AActor::GetOverlappingActors(TArray<AActor*>& OutActors) const
{
	OutActors.Reset();
	TSet<AActor*> Seen;
	for (UActorComponent* Component : Components)
	{
		const UPrimitiveComponent* Primitive = Cast<UPrimitiveComponent>(Component);
		if (!Primitive || !Primitive->IsRegistered()) continue;
		for (const FOverlapInfo& Info : Primitive->GetOverlapInfos())
		{
			if (!Info.OtherComp || !Info.OtherComp->IsRegistered()) continue;
			AActor* Other = Info.OtherComp->GetOwner();
			if (Other && Other != this && Other->GetWorld() == GetWorld() && Seen.Add(Other))
				OutActors.Add(Other);
		}
	}
}

void AActor::CalcCamera(float DeltaTime, FMinimalViewInfo& OutPOV)
{

	// 카메라있음 -> 정보 전달
	for (UActorComponent* Component : GetComponents())
	{
		if (UCameraComponent* Camera = Cast<UCameraComponent>(Component))
		{
			Camera->GetCameraView(DeltaTime, OutPOV);
			return;
		}
	}
	// 카메라없음 -> 액터자신
	OutPOV.Location = GetActorLocation();
	OutPOV.Rotation = GetActorRotation();
}

bool AActor::AttachToActor(AActor* ParentActor, EAttachmentRule Rule, USceneComponent* TargetParentComponent)
{
	if (!ParentActor || ParentActor == this || !RootComponent)
		return false;
	USceneComponent* ParentComp = TargetParentComponent ? TargetParentComponent : ParentActor->GetRootComponent();
	if (!ParentComp)
		return false;
	RootComponent->SetupAttachment(ParentComp, Rule);
	return RootComponent->GetAttachParent() == ParentComp;
}
