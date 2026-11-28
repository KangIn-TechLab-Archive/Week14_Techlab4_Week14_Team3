#include "EnginePCH.h"
#include "CollisionProfile.h"

#include "BodyInstance.h"

namespace
{
	using enum ECollisionChannel;

	FCollisionProfileData Make(ECollisionEnabled Enabled, ECollisionChannel ObjectType, ECollisionResponse AllChannels,
		std::initializer_list<std::pair<ECollisionChannel, ECollisionResponse>> Custom = {})
	{
		FCollisionProfileData Data{ Enabled, ObjectType };
		Data.Responses.SetAllChannels(AllChannels);
		for (const auto& [Channel, Response] : Custom)
			Data.Responses.SetResponse(Channel, Response);
		return Data;
	}
}

// 값은 UE 4.27 BaseEngine.ini의 +Profiles 줄을 옮겼다.
// Weapon은 UE의 게임 채널 자리이므로 기본 반응을 Block으로 두고, overlap 전용 profile에서만 Overlap으로 둔다.
FCollisionProfileData CollisionProfile::Get(ECollisionProfile Profile)
{
	constexpr auto Ignore = ECollisionResponse::Ignore;
	constexpr auto Overlap = ECollisionResponse::Overlap;
	constexpr auto Block = ECollisionResponse::Block;

	switch (Profile)
	{
	case ECollisionProfile::NoCollision:
		return Make(ECollisionEnabled::NoCollision, WorldStatic, Block, { { Visibility, Ignore }, { Camera, Ignore } });
	case ECollisionProfile::BlockAll:
		return Make(ECollisionEnabled::QueryAndPhysics, WorldStatic, Block);
	case ECollisionProfile::BlockAllDynamic:
		return Make(ECollisionEnabled::QueryAndPhysics, WorldDynamic, Block);
	case ECollisionProfile::OverlapAllDynamic:
		return Make(ECollisionEnabled::QueryOnly, WorldDynamic, Overlap);
	case ECollisionProfile::Pawn:
		return Make(ECollisionEnabled::QueryAndPhysics, Pawn, Block, { { Visibility, Ignore } });
	case ECollisionProfile::CharacterMesh:
		return Make(ECollisionEnabled::QueryOnly, Pawn, Block, { { Pawn, Ignore }, { Vehicle, Ignore }, { Visibility, Ignore } });
	case ECollisionProfile::PhysicsActor:
		return Make(ECollisionEnabled::QueryAndPhysics, PhysicsBody, Block);
	case ECollisionProfile::Trigger:
		return Make(ECollisionEnabled::QueryOnly, WorldDynamic, Overlap, { { Visibility, Ignore } });
	case ECollisionProfile::Ragdoll:
		return Make(ECollisionEnabled::QueryAndPhysics, PhysicsBody, Block, { { Pawn, Ignore }, { Visibility, Ignore } });
	case ECollisionProfile::Vehicle:
		return Make(ECollisionEnabled::QueryAndPhysics, Vehicle, Block);
	}
	return Make(ECollisionEnabled::QueryAndPhysics, WorldStatic, Block);
}
