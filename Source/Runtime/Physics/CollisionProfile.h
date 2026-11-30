#pragma once

#include "Collision/CollisionTypes.h"

enum class ECollisionEnabled : uint8;

// UE 기본 collision profile(BaseEngine.ini [/Script/Engine.CollisionProfile]) 중 이 엔진이 쓰는 것.
// profile 이름은 저장하지 않는다. 생성자에서 한 번 적용하고, 저장되는 값은 FBodyInstance의 세 값이다.
enum class ECollisionProfile : uint8
{
	NoCollision,
	BlockAll,
	BlockAllDynamic,
	OverlapAllDynamic,
	Pawn,
	CharacterMesh,
	PhysicsActor,
	Trigger,
	Ragdoll,
	Vehicle
};

struct FCollisionProfileData
{
	ECollisionEnabled CollisionEnabled;
	ECollisionChannel ObjectType = ECollisionChannel::WorldStatic;
	FCollisionResponseContainer Responses;
};

namespace CollisionProfile
{
	FCollisionProfileData Get(ECollisionProfile Profile);
}
