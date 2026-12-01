#include "EnginePCH.h"
#include "PrimitiveComponent.h"
#include "../Render/Renderer.h"
#include "Asset/AssetManager.h"
#include "Render/RenderCommand.h"


#include "Engine/PrimitiveSceneProxy.h"
#include "Engine/Scene.h"
#include "Engine/World.h"

namespace
{
	FString PrimitiveTypeToString(EPrimitiveType Type)
	{
		switch (Type)
		{
		case EPrimitiveType::Sphere:
			return "Sphere";
			break;
		case EPrimitiveType::Cube:
			return "Cube";
			break;
		case EPrimitiveType::Cone:
			return "Cone";
			break;
		case EPrimitiveType::Plane:
			return "Plane";
			break;
		default:
			return "";
			break;
		}
	}
}

UPrimitiveComponent::UPrimitiveComponent()
{
	// UE UPrimitiveComponent 생성자와 같은 기본 profile
	BodyInstance.SetCollisionProfile(ECollisionProfile::BlockAll);
	//SetMaterial(UAssetManager::GetAssetByPath<UMaterial>("DefaultMaterial"));
}

UPrimitiveComponent::~UPrimitiveComponent()
{

}

void UPrimitiveComponent::BeginPlay()
{
	Super::BeginPlay();
}

void UPrimitiveComponent::OnUnregister()
{
	Super::OnUnregister();
	// 삭제/등록 해제된 도형을 상대의 OverlapInfos에 남기지 않는다.
	while (!OverlapInfos.IsEmpty())
	{
		UPrimitiveComponent* Other = OverlapInfos[OverlapInfos.Num() - 1].OtherComp;
		EndComponentOverlap(Other);
		if (Other) Other->EndComponentOverlap(this);
	}
}

bool UPrimitiveComponent::LineTraceComponent(const FRay& WorldRay, FHitResult& OutHit)
{
	const FStaticMeshData* Mesh = GetMeshData();
	return Mesh && TraceMesh(WorldRay, *Mesh, GetWorldMatrix(), OutHit);
}

FPrimitiveSceneProxy* UPrimitiveComponent::CreateSceneProxy()
{
	return new FPrimitiveSceneProxy(this);
}

void UPrimitiveComponent::MarkRenderStateDirty()
{
	if (SceneProxy)
		SceneProxy->GetScene()->MarkRenderStateDirty(SceneProxy);
}

bool UPrimitiveComponent::LineTraceComponentLocal(const FRay& LocalRay, float& OutT, FVector*)
{
	const FStaticMeshData* Mesh = GetMeshData();
	return Mesh && TraceMeshLocal(LocalRay, *Mesh, OutT);
}

void UPrimitiveComponent::OnTransformDirty(ETeleportType TeleportType)
{
	if (SceneProxy)
		SceneProxy->GetScene()->MarkDirty(SceneProxy);

	if (!bSyncingFromPhysics && BodyInstance.IsValidBodyInstance())
	{
		BodyInstance.SetBodyTransform({ GetWorldRotation(), GetWorldLocation(), GetWorldScale3D() }, TeleportType);
	}
}

bool UPrimitiveComponent::MoveComponent(const FVector& Delta, const FRotator& NewRotation, bool bSweep, FHitResult* Hit, ETeleportType TeleportType)
{
	return Super::MoveComponent(Delta, NewRotation, bSweep, Hit, TeleportType);
}

void UPrimitiveComponent::PostEditChangeProperty(const FProperty& Property)
{
	Super::PostEditChangeProperty(Property);
	if (Property.Name == "bCastShadow" ||
		Property.Name == "bReceiveShadow" || 
		Property.Name == "bReceivesDecals")
	{
		MarkRenderStateDirty();
	}
}

void UPrimitiveComponent::SetCastShadow(bool NewValue)
{
	if (bCastShadow != NewValue)
	{
		bCastShadow = NewValue;
	}
}

void UPrimitiveComponent::SetReceiveShadow(bool NewValue)
{
	if (bReceiveShadow != NewValue)
	{
		bReceiveShadow = NewValue;
	}
}

// UE UPrimitiveComponent::InitSweepCollisionParams: 자기 response로 상대를 거른다.
void UPrimitiveComponent::InitSweepCollisionParams(FCollisionQueryParams& OutParams, FCollisionResponseParams& OutResponseParams) const
{
	Super::InitSweepCollisionParams(OutParams, OutResponseParams);
	OutResponseParams.CollisionResponse = BodyInstance.CollisionResponses;
}

void UPrimitiveComponent::SetCollisionProfile(ECollisionProfile Profile)
{
	BodyInstance.SetCollisionProfile(Profile);
	OnCollisionSettingsChanged();
}

void UPrimitiveComponent::SetCollisionEnabled(ECollisionEnabled NewType)
{
	BodyInstance.SetCollisionEnabled(NewType);
	OnCollisionSettingsChanged();
}

void UPrimitiveComponent::SetCollisionObjectType(ECollisionChannel Channel)
{
	BodyInstance.SetObjectType(Channel);
	OnCollisionSettingsChanged();
}

void UPrimitiveComponent::SetCollisionResponseToChannel(ECollisionChannel Channel, ECollisionResponse NewResponse)
{
	BodyInstance.SetResponseToChannel(Channel, NewResponse);
	OnCollisionSettingsChanged();
}

void UPrimitiveComponent::SetCollisionResponseToAllChannels(ECollisionResponse NewResponse)
{
	BodyInstance.SetResponseToAllChannels(NewResponse);
	OnCollisionSettingsChanged();
}

void UPrimitiveComponent::SetCollisionResponseToChannels(const FCollisionResponseContainer& NewResponses)
{
	BodyInstance.SetResponseToChannels(NewResponses);
	OnCollisionSettingsChanged();
}

bool UPrimitiveComponent::ShouldCreatePhysicsState() const
{
	return GetWorld() &&
		GetWorld()->IsGameWorld() &&
		GetWorld()->GetPhysicsScene() &&
		BodyInstance.CollisionEnabled != ECollisionEnabled::NoCollision;
}

void UPrimitiveComponent::SyncComponentToRBPhysics()
{
	if (!BodyInstance.IsDynamic())
	{
		return;
	}

	// 시뮬레이션 바디는 OnCreatePhysicsState/SetSimulatePhysics에서 부모와 분리된다.
	// 이후 다시 붙였더라도 SetWorldTransform이 부모 기준 로컬로 바꿔 넣으므로 그대로 둔다.
	bSyncingFromPhysics = true;

	FTransform NewTransform = BodyInstance.GetUnrealWorldTransform();
	SetWorldTransform(NewTransform.GetLocalMatrix(), false);

	bSyncingFromPhysics = false;
}

void UPrimitiveComponent::CreateRenderState()
{
	Super::CreateRenderState();
	GetWorld()->GetScene().AddPrimitive(this);
}

void UPrimitiveComponent::DestroyRenderState()
{
	GetWorld()->GetScene().RemovePrimitive(this);
	Super::DestroyRenderState();
}

void UPrimitiveComponent::SetSimulatePhysics(bool bSimulate)
{
	// 물리 상태가 있는(게임 월드) 경우에만 계층을 바꾼다. 에디터 월드의 부착 관계는 건드리지 않는다
	if (bSimulate && IsPhysicsStateCreated() && GetAttachParent())
	{
		DetachFromParent(EAttachmentRule::KeepWorld);
	}
	BodyInstance.SetInstanceSimulatePhysics(bSimulate);
}

void UPrimitiveComponent::OnCreatePhysicsState()
{
	if (auto* BodySetup = GetBodySetup())
	{
		// 씬에 저장된 시뮬레이션 컴포넌트(예: StaticMeshActor의 메시)는 바디를 만들기 전에 부모에서 떼어 낸다
		if (BodyInstance.bSimulatePhysics && GetAttachParent())
		{
			DetachFromParent(EAttachmentRule::KeepWorld);
		}

		BodyInstance.InitBody(BodySetup, { GetWorldRotation(), GetWorldLocation(), GetWorldScale3D() }, this, GetWorld()->GetPhysicsScene());
	}
}

void UPrimitiveComponent::OnDestroyPhysicsState()
{
	BodyInstance.TermBody();
}

bool UPrimitiveComponent::TraceMesh(const FRay& WorldRay, const FStaticMeshData& Mesh, const FMatrix& WorldMatrix, FHitResult& OutResult)
{
	FBox MeshBox = Mesh.AABB.GetWorldAABB(WorldMatrix);
	float BoxT;
	if (!RayIntersectsAABB(WorldRay, MeshBox.Min, MeshBox.Max, BoxT))
	{
		return false;
	}

	FRay LocalRay = ToLocalRay(WorldRay, WorldMatrix);
	float T = FLT_MAX;

	if (!RayIntersectsMesh(LocalRay, Mesh, T)) return false;

	OutResult.HitComponent = this;
	OutResult.Distance = T;
	OutResult.ImpactPoint = WorldRay.Origin + WorldRay.Direction * T;

	return true;
}



bool UPrimitiveComponent::TraceMeshLocal(const FRay& LocalRay, const FStaticMeshData& Mesh, float& OutT)
{
	return RayIntersectsMesh(LocalRay, Mesh, OutT);
}

bool UPrimitiveComponent::IsOverlappingComponent(const UPrimitiveComponent* Other) const
{
	if (!Other) return false;

	for (const FOverlapInfo& Info : OverlapInfos)
	{
		if (Info.OtherComp == Other)
			return true;
	}

	return false;
}

void UPrimitiveComponent::BeginComponentOverlap(UPrimitiveComponent* OtherComp)
{
	if (!OtherComp || !bGenerateOverlapEvents || !OtherComp->bGenerateOverlapEvents ||
		OtherComp == this || IsOverlappingComponent(OtherComp))
	{
		return;
	}

	OverlapInfos.Add({ OtherComp });

	AActor* Owner = GetOwner();
	AActor* OtherActor = OtherComp->GetOwner();

	OnComponentBeginOverlap.Broadcast(this, OtherActor, OtherComp);
	if (Owner && OtherActor)
	{
		Owner->NotifyActorBeginOverlap(OtherActor);
	}
}

void UPrimitiveComponent::EndComponentOverlap(UPrimitiveComponent* OtherComp)
{
	if (!OtherComp) return;

	bool bRemoved = false;

	for (int32 Index = 0;Index < OverlapInfos.Num(); ++Index)
	{
		if (OverlapInfos[Index].OtherComp == OtherComp)
		{
			OverlapInfos.RemoveAt(Index, 1);
			bRemoved = true;
			break;
		}
	}

	if (!bRemoved)
		return;


	AActor* Owner = GetOwner();
	AActor* OtherActor = OtherComp->GetOwner();

	OnComponentEndOverlap.Broadcast(this, OtherActor, OtherComp);

	if (Owner && OtherActor)
	{
		Owner->NotifyActorEndOverlap(OtherActor);
	}
}

void UPrimitiveComponent::DispatchHit(UPrimitiveComponent* OtherComp)
{
	if (!OtherComp) 
		return;

	AActor* Owner = GetOwner();
	AActor* OtherActor = OtherComp->GetOwner();

	OnComponentHit.Broadcast(this, OtherActor, OtherComp);

	if (Owner && OtherActor)
	{
		Owner->NotifyHit(OtherActor);
	}
}
