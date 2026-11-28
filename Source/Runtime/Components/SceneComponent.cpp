#include "EnginePCH.h"
#include "Components/SceneComponent.h"
#include "Components/SkeletalMeshComponent.h"

#include "GameFramework/Actor.h"
#include "Engine/World.h"

namespace
{
	void UpdateChildVisibility(USceneComponent* Root, bool bPropagate, bool bVisible, bool bHidden)
	{
		TArray<USceneComponent*> Pending = Root->GetAttachChildren();
		while (!Pending.IsEmpty())
		{
			USceneComponent* Child = Pending[Pending.Num() - 1];
			Pending.RemoveLast();
			if (!Child) continue;
			if (bPropagate)
			{
				if (bVisible) Child->UActorComponent::SetVisibility(Root->IsVisible());
				if (bHidden) Child->UActorComponent::SetHiddenInGame(Root->IsHiddenInGame());
			}
			Child->MarkRenderStateDirty();
			for (USceneComponent* Descendant : Child->GetAttachChildren()) Pending.Add(Descendant);
		}
	}
}

USceneComponent::~USceneComponent()
{
	TArray<USceneComponent*> Children = AttachChildren;
	DetachFromParent();
	for (USceneComponent* Child : Children)
	{
		Child->AttachParent = nullptr;
	}
	AttachChildren.Reset();

	DetachFromParent();
}

void USceneComponent::SetRelativeLocationAndRotation(const FVector& NewLocation, const FRotator& NewRotation, ETeleportType TeleportType)
{
	Transform.Location = NewLocation;
	Transform.Rotation = RelativeRotationCache.RotatorToQuat(NewRotation);
	MarkTransformDirty(TeleportType);
}

void USceneComponent::PostEditChangeProperty(const FProperty& Property)
{
	Super::PostEditChangeProperty(Property);
	if (Property.Name == "Transform") 
		MarkTransformDirty();
	else if (Property.Name == "bVisible" || Property.Name == "bHiddenInGame")
		UpdateChildVisibility(this, false, false, false);
}

bool USceneComponent::IsShown(bool bGameView) const
{
	for (const USceneComponent* Component = this; Component; Component = Component->AttachParent)
		if (!Component->UActorComponent::IsShown(bGameView)) return false;
	return true;
}

void USceneComponent::SetVisibility(bool bNewVisibility, EVisibilityPropagation Propagation)
{
	const bool bChanged = bVisible != bNewVisibility;
	Super::SetVisibility(bNewVisibility);
	if (bChanged || Propagation == EVisibilityPropagation::Propagate)
		UpdateChildVisibility(this, Propagation == EVisibilityPropagation::Propagate, true, false);
}

void USceneComponent::SetHiddenInGame(bool bNewHidden, EVisibilityPropagation Propagation)
{
	const bool bChanged = bHiddenInGame != bNewHidden;
	Super::SetHiddenInGame(bNewHidden);
	if (bChanged || Propagation == EVisibilityPropagation::Propagate)
		UpdateChildVisibility(this, Propagation == EVisibilityPropagation::Propagate, false, true);
}

void USceneComponent::SetupAttachment(USceneComponent* InParent, EAttachmentRule Rule)
{
	SetupAttachmentToSocket(InParent, FString(), Rule);
}

void USceneComponent::SetupAttachmentToSocket(USceneComponent* InParent, const FString& InSocketName, EAttachmentRule Rule)
{
	if (InParent == this || (AttachParent == InParent && AttachSocketName == InSocketName)) return;

	// 순환 체크
	for (USceneComponent* Parent = InParent; Parent != nullptr; Parent = Parent->AttachParent)
		if (Parent == this) return;

	if (Rule == EAttachmentRule::KeepWorld)
	{
		FTransform WorldTransform(GetWorldRotation(), GetWorldLocation(), GetWorldScale3D());
		DetachFromParent(Rule);
		AttachParent = InParent;
		AttachSocketName = InParent ? InSocketName : FString();
		if (AttachParent)
		{
			AttachParent->AttachChildren.Add(this);
		}
		FTransform ParentTransform = FTransform::Identity;
		if (AttachParent)
		{
			if (!AttachSocketName.empty())
			{
				if (const USkeletalMeshComponent* SkelParent = Cast<USkeletalMeshComponent>(AttachParent))
				{
					if (SkelParent->GetSkeletalMesh())
						ParentTransform = SkelParent->GetSocketTransform(AttachSocketName);
				}
			}
			if (ParentTransform.Location == FVector::ZeroVector && AttachSocketName.empty())
				ParentTransform = FTransform(AttachParent->GetWorldRotation(), AttachParent->GetWorldLocation(), AttachParent->GetWorldScale3D());
		}
        SetTransform(WorldTransform.GetRelativeTransform(ParentTransform));
	}
	else
	{
		DetachFromParent(Rule);
		AttachParent = InParent;
		AttachSocketName = InParent ? InSocketName : FString();
		if (AttachParent)
		{
			AttachParent->AttachChildren.Add(this);
		}
	}

	if (Rule == EAttachmentRule::SnapToTarget)
	{
		SetTransform(FTransform::Identity);
	}

	MarkTransformDirty();
	MarkRenderStateDirty();
	UpdateChildVisibility(this, false, false, false);
}

void USceneComponent::DetachFromParent(EAttachmentRule Rule)
{
	if (!AttachParent) return;

	if (Rule == EAttachmentRule::KeepWorld)
	{
		FTransform WorldTransform(GetWorldRotation(), GetWorldLocation(), GetWorldScale3D());
		TArray<USceneComponent*>& Siblings = AttachParent->AttachChildren;
		for (uint32 i = 0;i < Siblings.Num(); ++i)
		{
			if (Siblings[i] == this)
			{
				Siblings.RemoveAt(i, 1);
				break;
			}
		}
		AttachParent = nullptr;
		AttachSocketName.clear();
		SetTransform(WorldTransform);
	}
	else
	{
		TArray<USceneComponent*>& Siblings = AttachParent->AttachChildren;
		for (uint32 i = 0;i < Siblings.Num(); ++i)
		{
			if (Siblings[i] == this)
			{
				Siblings.RemoveAt(i, 1);
				break;
			}
		}
		AttachParent = nullptr;
		AttachSocketName.clear();
	}
	
	MarkTransformDirty();
	MarkRenderStateDirty();
	UpdateChildVisibility(this, false, false, false);
}

FRotator USceneComponent::GetWorldRotation() const
{
	if (AttachParent)
	{
		FQuat ParentQuat = AttachParent->GetWorldRotation().Quaternion();
		if (!AttachSocketName.empty())
		{
			if (const USkeletalMeshComponent* SkelParent = Cast<USkeletalMeshComponent>(AttachParent))
			{
				if (SkelParent->GetSkeletalMesh())
					ParentQuat = SkelParent->GetSocketWorldRotationQuat(AttachSocketName);
			}
		}
		FQuat LocalQuat = Transform.GetOrientation();

		return (ParentQuat * LocalQuat).ToFRotator();
	}

	return GetRelativeRotation();
}

FVector USceneComponent::GetWorldLocation() const
{
	FMatrix WorldMatrix = GetWorldMatrix();

	return FVector(WorldMatrix[3][0], WorldMatrix[3][1], WorldMatrix[3][2]);
}

FVector USceneComponent::GetWorldScale3D() const
{
	if (AttachParent)
	{
		FVector ParentScale = AttachParent->GetWorldScale3D();
		if (!AttachSocketName.empty())
		{
			if (const USkeletalMeshComponent* SkelParent = Cast<USkeletalMeshComponent>(AttachParent))
			{
				if (SkelParent->GetSkeletalMesh())
					ParentScale = SkelParent->GetSocketWorldScale3D(AttachSocketName);
			}
		}

		return FVector(
			Transform.Scale.X * ParentScale.X,
			Transform.Scale.Y * ParentScale.Y,
			Transform.Scale.Z * ParentScale.Z
		);
	}

	return Transform.Scale;
}

FMatrix USceneComponent::GetWorldMatrix() const
{
	if (!AttachParent)
	{
		return Transform.GetLocalMatrix();
	}

	FMatrix ParentWorldMatrix = AttachParent->GetWorldMatrix();
	FQuat ParentWorldQuat = AttachParent->GetWorldRotation().Quaternion();
	FVector ParentWorldScale = AttachParent->GetWorldScale3D();
	if (!AttachSocketName.empty())
	{
		if (const USkeletalMeshComponent* SkelParent = Cast<USkeletalMeshComponent>(AttachParent))
		{
			if (SkelParent->GetSkeletalMesh())
			{
				ParentWorldMatrix = SkelParent->GetSocketWorldMatrix(AttachSocketName);
				ParentWorldQuat = SkelParent->GetSocketWorldRotationQuat(AttachSocketName);
				ParentWorldScale = SkelParent->GetSocketWorldScale3D(AttachSocketName);
			}
		}
	}

	const FVector WorldLocation =
		ParentWorldMatrix.TransformPosition(Transform.Location);

	const FQuat WorldRotation =
		ParentWorldQuat * Transform.GetOrientation();

	const FVector WorldScale =
		Transform.Scale * ParentWorldScale;

	return FTransform(WorldRotation, WorldLocation, WorldScale).GetLocalMatrix();
}

void USceneComponent::SetWorldTransform(const FMatrix& InWorldMatrix, bool bSweep, ETeleportType TeleportType)
{
	FMatrix LocalMatrix = InWorldMatrix;
	if (AttachParent)
	{
		FMatrix ParentWorldMatrix = AttachParent->GetWorldMatrix();
		if (!AttachSocketName.empty())
		{
			if (const USkeletalMeshComponent* SkelParent = Cast<USkeletalMeshComponent>(AttachParent))
			{
				if (SkelParent->GetSkeletalMesh())
					ParentWorldMatrix = SkelParent->GetSocketWorldMatrix(AttachSocketName);
			}
		}
		LocalMatrix = InWorldMatrix * ParentWorldMatrix.Inverse();
	}

	Transform.Location = FVector(LocalMatrix[3][0], LocalMatrix[3][1], LocalMatrix[3][2]);

	FVector XAxis(LocalMatrix[0][0], LocalMatrix[0][1], LocalMatrix[0][2]);
	FVector YAxis(LocalMatrix[1][0], LocalMatrix[1][1], LocalMatrix[1][2]);
	FVector ZAxis(LocalMatrix[2][0], LocalMatrix[2][1], LocalMatrix[2][2]);

	const float XAxisSize = XAxis.Size();
	const float YAxisSize = YAxis.Size();
	const float ZAxisSize = ZAxis.Size();

	Transform.Scale = FVector(XAxisSize, YAxisSize, ZAxisSize);

	XAxis = XAxis.Normalized();
	YAxis = YAxis.Normalized();
	ZAxis = ZAxis.Normalized();

	FMatrix RotationMatrix = FMatrix::Identity;
	RotationMatrix.SetAxis(0, XAxis);
	RotationMatrix.SetAxis(1, YAxis);
	RotationMatrix.SetAxis(2, ZAxis);

	Transform.Rotation = RelativeRotationCache.RotatorToQuat(MatrixToRotator(RotationMatrix));

	MarkTransformDirty(TeleportType);
}

void USceneComponent::SetWorldLocation(FVector NewLocation, bool bSweep, ETeleportType TeleportType)
{
	FVector NewRelLocation = NewLocation;

	if (GetAttachParent() != nullptr)
	{		
		NewRelLocation = GetAttachParent()->GetWorldMatrix().Inverse().TransformPosition(NewRelLocation);
	}

	SetRelativeLocation(NewRelLocation, TeleportType);
}

void USceneComponent::SetWorldRotation(FRotator NewRotation, bool bSweep, ETeleportType TeleportType)
{
	FRotator NewRelRotation = NewRotation;

	if (GetAttachParent() != nullptr)
	{
		FQuat NewRelQuat = GetAttachParent()->GetWorldRotation().Quaternion().Inverse() * NewRelRotation.Quaternion();
		NewRelRotation = NewRelQuat.ToFRotator();
	}

	SetRelativeRotation(NewRelRotation, TeleportType);
}

void USceneComponent::SetWorldLocationAndRotation(FVector NewLocation, FRotator NewRotation, bool bSweep, ETeleportType TeleportType)
{
	FVector NewRelLocation = NewLocation;
	FRotator NewRelRotation = NewRotation;

	if (GetAttachParent() != nullptr)
	{
		NewRelLocation = GetAttachParent()->GetWorldMatrix().Inverse().TransformPosition(NewRelLocation);

		FQuat NewRelQuat = GetAttachParent()->GetWorldRotation().Quaternion().Inverse() * NewRelRotation.Quaternion();
		NewRelRotation = NewRelQuat.ToFRotator();
	}

	SetRelativeLocationAndRotation(NewRelLocation, NewRelRotation, TeleportType);
}

void USceneComponent::SetWorldScale3D(FVector NewScale, ETeleportType TeleportType)
{
}

void USceneComponent::InitSweepCollisionParams(FCollisionQueryParams& OutParams, FCollisionResponseParams& OutResponseParams) const
{
	OutParams.IgnoreActor = GetOwner();
	OutResponseParams = FCollisionResponseParams();
}

bool USceneComponent::MoveComponent(const FVector& Delta, const FRotator& NewRotation, bool bSweep, FHitResult* Hit, ETeleportType TeleportType)
{
	FHitResult LocalHit(1.0f);
	FHitResult& Result = Hit ? *Hit : LocalHit;
	Result = FHitResult(1.0f);
	const FVector Start = GetWorldLocation();
	FVector Destination = Start + Delta;
	bool bBlocked = false;
	AActor* Owner = GetOwner();
	if (bSweep && Delta.SizeSquared() > SMALL_NUMBER && Owner && Owner->GetActorEnableCollision())
	{
		if (UWorld* World = Owner->GetWorld())
		{
			Result.Init(Start, Destination);
			FCollisionQueryParams Params;
			FCollisionResponseParams ResponseParams;
			InitSweepCollisionParams(Params, ResponseParams);
			// UE ShouldIgnoreHitResult: 시작 겹침에서 빠져나가는 방향의 hit는 무시한다.
			// single sweep이므로 그 component를 제외하고 다시 조회한다(같은 component의 앞쪽 면도 함께 제외되는 근사).
			constexpr int32 MaxMovingOutRetries = 4;
			for (int32 Attempt = 0; Attempt <= MaxMovingOutRetries; ++Attempt)
			{
				bBlocked = World->SweepSingle(FRay(Start, Delta.Normalized()), Delta.Size(), GetCollisionRadius(), Result, GetCollisionObjectType(), Params, ResponseParams);
				if (!bBlocked || !Result.bStartPenetrating || Result.ImpactNormal.Dot(Delta) <= 0.0f || !Result.HitComponent || Attempt == MaxMovingOutRetries)
					break;
				Params.AddIgnoredComponent(Result.HitComponent);
			}
			if (bBlocked && Result.bStartPenetrating && Result.ImpactNormal.Dot(Delta) > 0.0f)
			{
				bBlocked = false; // 재시도 한도까지 모두 빠져나가는 겹침이었다.
				Result = FHitResult(1.0f);
				Result.Init(Start, Destination);
			}
			if (bBlocked)
				Destination = Result.bStartPenetrating ? Start : Start + Delta * Result.Time + Result.Normal * 0.001f;
		}
	}
	SetWorldLocationAndRotation(Destination, NewRotation, false, TeleportType);
	return !bBlocked;
}

float USceneComponent::GetCollisionRadius() const
{
	if (CollisionRadiusOverride >= 0.0f) return CollisionRadiusOverride;
	const FBox Bounds = CalcBounds();
	const FVector Extent = (Bounds.Max - Bounds.Min) * 0.5f;
	if (Extent.SizeSquared() <= SMALL_NUMBER) return 10.0f;
	return std::min({ Extent.X, Extent.Y, Extent.Z });
}

void USceneComponent::MarkTransformDirty(ETeleportType TeleportType)
{
	OnTransformDirty(TeleportType);         

	for (USceneComponent* Child : AttachChildren)
		Child->MarkTransformDirty(TeleportType);      // 부모가 움직이면 자식의 월드 행렬도 바뀐다
}

void USceneComponent::Serialize(FStructuredArchive::FRecord Record)
{
    FTransform SavedWorldTransform(GetWorldRotation(), GetWorldLocation(), GetWorldScale3D());
	Super::Serialize(Record);   // UActorComponent: Owner까지 처리됨

	FArchive& Ar = Record.GetUnderlyingArchive();
	if (Ar.HasAnyPortFlags(EPropertyPortFlags::PPF_Duplicate))
	{
		UObject* ParentObj = AttachParent;
		Record << SA_VALUE("AttachParent", ParentObj);
		AttachParent = static_cast<USceneComponent*>(ParentObj);

        const bool bPIE = Ar.HasAnyPortFlags(EPropertyPortFlags::PPF_DuplicateForPIE);
        FTransform WorldTransform = SavedWorldTransform;
        if (!bPIE) Record << SA_VALUE("DetachedWorldTransform", WorldTransform);
        TArray<USceneComponent*> SavedChildren;
        if (Ar.IsSaving())
            for (USceneComponent* Child : AttachChildren)
                if (bPIE || (Child && Child->GetOuter() == GetOuter())) SavedChildren.Add(Child);
        int32 Num = SavedChildren.Num();
        FStructuredArchive::FArray ChildArray = Record.EnterArray("AttachChildren", Num);
        if (Ar.IsLoading()) AttachChildren.SetNum(Num);
        for (int32 i = 0; i < Num; ++i)
        {
            UObject* Obj = Ar.IsSaving() ? SavedChildren[i] : nullptr;
            ChildArray.EnterElement() << Obj;
            if (Ar.IsLoading()) AttachChildren[i] = static_cast<USceneComponent*>(Obj);
        }
        if (Ar.IsLoading() && !bPIE && AttachParent && AttachParent->GetOuter() != GetOuter())
        {
            // A standalone actor copy is independent of the original actor's parent.
            AttachParent = nullptr;
            SetTransform(WorldTransform);
        }
	}
}



