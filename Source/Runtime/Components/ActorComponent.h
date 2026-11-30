#pragma once

#include "UObject/Object.h"
#include "UObject/Class.h"
#include "Engine/EngineBaseTypes.h"
#include "ActorComponent.generated.h"

class AActor;
class UWorld;

UCLASS()
class UActorComponent : public UObject
{
	GENERATED_BODY()


public:
	UActorComponent() { PrimaryComponentTick.Target = this; }
	virtual ~UActorComponent() override;

	virtual void InitializeComponent() { bIsInitialized = true; }
	virtual void BeginPlay() {};
	void BeginPlayComponent();
	virtual void EndPlay() {}
	// BeginPlay를 거친 컴포넌트만 EndPlay를 한 번 받는다.
	void EndPlayComponent();
	bool HasBegunPlay() const { return bHasBegunPlay; }
	virtual void TickComponent(float DeltaTime)
	{
	};

	virtual bool ShouldCreatePhysicsState() const { return false; }
	bool IsPhysicsStateCreated() const { return bPhysicsStateCreated; }

	void SetOwner(AActor* InOwner) { Owner = InOwner; }
	AActor* GetOwner() const { return Owner; }

	// 디테일 패널에서 이 컴포넌트를 통째로 숨긴다 (에디터 시각화용 빌보드 등)
	void SetHiddenInDetails(bool bInHidden) { bHiddenInDetails = bInHidden; }
	bool IsHiddenInDetails() const { return bHiddenInDetails; }

	// UE와 같이 기본값은 bCanEverTick = false. Tick이 필요한 컴포넌트만 생성자에서 켠다.
	FActorComponentTickFunction PrimaryComponentTick;

	virtual void Activate(bool bReset = false);
	virtual void Deactivate();
	virtual bool ShouldActivate() const { return !bIsActive; }
	virtual void SetActive(bool bNewActive);
	bool IsActive() const { return bIsActive; }
	void SetAutoActivate(bool bNewAutoActivate);
	bool IsAutoActivate() const { return bAutoActivate; }
	bool IsVisible() const { return bVisible; }
	bool IsHiddenInGame() const { return bHiddenInGame; }
	virtual bool IsShown(bool bGameView) const { return bVisible && !(bGameView && bHiddenInGame); }
	virtual void SetVisibility(bool bNewVisibility);
	virtual void SetHiddenInGame(bool bNewHidden);
	virtual void MarkRenderStateDirty() {}
	virtual void PostEditChangeProperty(const FProperty& Property) override;
	void SetComponentTickEnabled(bool bEnabled);
	bool IsComponentTickEnabled() const { return PrimaryComponentTick.bCanEverTick && PrimaryComponentTick.IsTickFunctionEnabled(); }
	virtual void RegisterComponentTickFunctions(bool bRegister);

	using Super::Serialize;
	virtual void Serialize(FStructuredArchive::FRecord Record);

	void RecreatePhysicsState();
	void RegisterComponent();
	void RegisterComponentWithWorld(UWorld* InWorld);
	void UnregisterComponent();

	bool IsRegistered() const { return bRegistered; }
	bool IsRenderStateCreated() const { return bRenderStateCreated; }

	UWorld* GetWorld() const { return WorldPrivate; }
protected:
	virtual void OnCreatePhysicsState() {}
	virtual void OnDestroyPhysicsState() {}

	virtual void OnRegister();
	virtual void OnUnregister();
	virtual bool ShouldCreateRenderState() const
	{
		return false;
	}
	
	//원래는 _Concurrent 병렬처리 -> 현재 엔진에서는 멀티 스레드 사용 X 
	virtual void CreateRenderState();
	virtual void DestroyRenderState();
	UPROPERTY(EditAnywhere)
	bool bAutoActivate = true;
	UPROPERTY(EditAnywhere)
	bool bVisible = true;
	UPROPERTY(EditAnywhere)
	bool bHiddenInGame = false;

	void ExecuteRegisterEvents();
	void ExecuteUnregisterEvents();

private:
	void CreatePhysicsState();
	void DestroyPhysicsState();

	AActor* Owner = nullptr;
	bool bHiddenInDetails = false;
	bool bIsActive = false;
	bool bRegistered = false;
	bool bIsInitialized = false;
	bool bHasBegunPlay = false;
	bool bPhysicsStateCreated = false;

	UWorld* WorldPrivate = nullptr;
	bool bRenderStateCreated = false;
};
