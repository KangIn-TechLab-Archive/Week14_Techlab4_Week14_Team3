#pragma once

#include "UObject/Object.h"
#include "Components/PrimitiveComponent.h"

#include "UObject/Class.h"
#include "UObject/UObjectGlobals.h"
#include "Containers/Set.h"
#include "Engine/EngineBaseTypes.h"
#include "Actor.generated.h"

class UWorld;
class ULevel;
struct FMinimalViewInfo;

UCLASS()
class AActor : public UObject
{
	GENERATED_BODY()
public:
	AActor();
	virtual ~AActor();

	virtual void BeginPlay(); // xx World->AddPrimitive 책임이동 필요
	bool HasBegunPlay() const { return bHasBegunPlay; }
	// 액터 자신의 로직. 컴포넌트는 각자의 PrimaryComponentTick으로 따로 실행된다.
	virtual void Tick(float DeltaTime) {}
	virtual void EndPlay();
	// FActorTickFunction이 호출하는 진입점
	void TickActor(float DeltaTime);

	//Actor 위치의 시점 계산
	virtual void CalcCamera(float DeltaTime, FMinimalViewInfo& OutPOV);

	UWorld* GetWorld() const { return World; }
	ULevel* GetLevel() const { return Level; }

	const TArray<UActorComponent*>& GetComponents() const { return Components; }
	USceneComponent* GetRootComponent() const { return RootComponent; }
	void SetRootComponent(USceneComponent* SceneComponent) { RootComponent = SceneComponent; }
	bool MakeRootComponent(USceneComponent* SceneComponent);
	bool AttachToActor(AActor* ParentActor, EAttachmentRule Rule = EAttachmentRule::KeepRelative, USceneComponent* TargetParentComponent = nullptr);
	void SetActorEnableCollision(bool bEnabled) { bActorEnableCollision = bEnabled; }
	bool GetActorEnableCollision() const { return bActorEnableCollision; }

	void RemoveOwnedComponent(UActorComponent* Component);
	
	FVector GetActorLocation() const;
	FRotator GetActorRotation() const;
	FVector GetActorScale3D() const;
	FQuat GetActorQuat() const;           //xx 타입명변경
	FTransform GetActorTransform() const;
	bool TryGetActorBounds(FBox& OutBounds) const;

	bool Destroy();
	
	//xx삭제 예정
	friend class UWorld;

	UActorComponent* AddComponent(UClass* ComponentClass, FName Name);
	void DestroyComponent(UActorComponent* Component);

	using FOnComponentDestroyed = std::function<void(UActorComponent*)>;
	static void SetOnComponentDestroyedCallback(FOnComponentDestroyed InCallback);

	// bCanEverTick이 켜진 액터·컴포넌트의 Tick 함수만 World의 FTickTaskManager에 등록하거나 해제한다.
	void RegisterAllActorTickFunctions(bool bRegister);

	// UE와 같이 기본값은 bCanEverTick = false. 생성자에서 Target = this
	FActorTickFunction PrimaryActorTick;

	using Super::Serialize;
	virtual void Serialize(FStructuredArchive::FRecord Record) override;
	UActorComponent* FindComponentByName(FName Name) const;

	virtual void RegisterAllComponents();
	// Parameter : 바로 다시 Register 할껀지
	virtual void UnregisterAllComponents();

	// UWorld::SpawnActorDeferred로 만들어져 FinishSpawningActor를 기다리는 중이면 true.
	// 이 동안 AddComponent는 컴포넌트를 등록하지 않는다 (저장된 Transform을 다 읽기 전에 바디·프록시를 만들지 않도록).
	bool IsComponentRegistrationDeferred() const { return bComponentRegistrationDeferred; }

	// Lua 스크립트는 UScriptComponent가 맡는다. 액터 하나에 여러 개를 붙일 수 있다.
	// 옛 씬(액터에 절대 경로 하나를 저장하던 형식)을 읽기 위한 자리. 로드 직후 UScriptComponent로 옮기고 비운다.
	UPROPERTY()
	FString ScriptPath;

	// 컴포넌트 충돌 이벤트를 액터 단위로 받는 지점 (C가 호출, A가 Lua로 넘김)
	virtual void NotifyActorBeginOverlap(AActor* OtherActor);
	virtual void NotifyActorEndOverlap(AActor* OtherActor);
	virtual void NotifyHit(AActor* OtherActor);
	virtual void NotifyDeath(AActor* OtherActor);
	// 이 액터에 붙은 모든 스크립트의 같은 이름 함수를 붙인 순서대로 부른다.
	void CallScripts(const char* Name, AActor* Other);
	bool TryCallScripts(const char* Name, float X, float Y);

	// 담당: C
	bool IsOverlappingActor(const AActor* Other) const;
	void GetOverlappingActors(TArray<AActor*>& OutActors) const;
protected:
	virtual void OnDefaultSubobjectCreated(UObject* Subobject) override;

	//TSet<TObjectPtr<UActorComponent>> OwnedComponents;
	TArray<UActorComponent*> Components;
	USceneComponent* RootComponent = nullptr;

	UWorld* World = nullptr;
	ULevel* Level = nullptr;
private:
	UPROPERTY(EditAnywhere)
	bool bActorEnableCollision = true;
	bool bHasBegunPlay = false;
	bool bComponentRegistrationDeferred = false;

};
