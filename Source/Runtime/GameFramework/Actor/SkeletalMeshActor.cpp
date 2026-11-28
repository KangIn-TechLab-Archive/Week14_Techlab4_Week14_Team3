#include "EnginePCH.h"
#include "SkeletalMeshActor.h"

ASkeletalMeshActor::ASkeletalMeshActor()
{
    SkeletalMeshComponent = CreateDefaultSubobject<USkeletalMeshComponent>("USkeletalMeshComponent");
    SkeletalMeshComponent->SetCollisionProfile(ECollisionProfile::PhysicsActor); // UE SkeletalMeshActor.cpp:24
    SkeletalMeshComponent->SetupAttachment(GetRootComponent());
}