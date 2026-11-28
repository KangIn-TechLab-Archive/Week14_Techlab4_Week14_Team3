#pragma once

#include "Core/Types.h"
#include "CollisionTypes.generated.h"

// UE ECollisionChannel(EngineTypes.h)의 기본 채널 8개와 게임 채널 1개.
// 한 채널은 shape의 object type과 query의 trace channel로 함께 쓴다.
UENUM()
enum class ECollisionChannel : uint8
{
	WorldStatic,
	WorldDynamic,
	Pawn,
	Visibility,
	Camera,
	PhysicsBody,
	Vehicle,
	Destructible,
	// UE의 ECC_GameTraceChannel1 자리. 무기 판정(사격, 근접 공격, 투사체)에 쓴다.
	Weapon,
	MAX UMETA(Hidden)
};

constexpr uint32 NumCollisionChannels = static_cast<uint32>(ECollisionChannel::MAX);

inline constexpr uint32 CollisionChannelBit(ECollisionChannel Channel)
{
	return 1u << static_cast<uint32>(Channel);
}

// UE ECollisionResponse. 두 객체의 상호 작용은 서로의 response 중 작은 쪽으로 정한다.
UENUM()
enum class ECollisionResponse : uint8
{
	Ignore,
	Overlap,
	Block
};

// UE FCollisionResponseContainer. 채널마다 이 shape(또는 query)가 보이는 반응이다.
USTRUCT()
struct FCollisionResponseContainer
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere)
	ECollisionResponse WorldStatic = ECollisionResponse::Block;
	UPROPERTY(EditAnywhere)
	ECollisionResponse WorldDynamic = ECollisionResponse::Block;
	UPROPERTY(EditAnywhere)
	ECollisionResponse Pawn = ECollisionResponse::Block;
	UPROPERTY(EditAnywhere)
	ECollisionResponse Visibility = ECollisionResponse::Block;
	UPROPERTY(EditAnywhere)
	ECollisionResponse Camera = ECollisionResponse::Block;
	UPROPERTY(EditAnywhere)
	ECollisionResponse PhysicsBody = ECollisionResponse::Block;
	UPROPERTY(EditAnywhere)
	ECollisionResponse Vehicle = ECollisionResponse::Block;
	UPROPERTY(EditAnywhere)
	ECollisionResponse Destructible = ECollisionResponse::Block;
	UPROPERTY(EditAnywhere)
	ECollisionResponse Weapon = ECollisionResponse::Block;

	ECollisionResponse GetResponse(ECollisionChannel Channel) const
	{
		const ECollisionResponse* Response = Find(Channel);
		return Response ? *Response : ECollisionResponse::Ignore;
	}

	void SetResponse(ECollisionChannel Channel, ECollisionResponse NewResponse)
	{
		if (ECollisionResponse* Response = Find(Channel))
			*Response = NewResponse;
	}

	void SetAllChannels(ECollisionResponse NewResponse)
	{
		for (uint32 Index = 0; Index < NumCollisionChannels; ++Index)
			SetResponse(static_cast<ECollisionChannel>(Index), NewResponse);
	}

	// UE FPhysicsFilterBuilder처럼 Block과 Overlap 채널을 각각 bit mask로 모은다.
	uint32 GetChannelMask(ECollisionResponse Response) const
	{
		uint32 Mask = 0;
		for (uint32 Index = 0; Index < NumCollisionChannels; ++Index)
			if (GetResponse(static_cast<ECollisionChannel>(Index)) == Response)
				Mask |= 1u << Index;
		return Mask;
	}

	bool operator==(const FCollisionResponseContainer& Other) const
	{
		for (uint32 Index = 0; Index < NumCollisionChannels; ++Index)
			if (GetResponse(static_cast<ECollisionChannel>(Index)) != Other.GetResponse(static_cast<ECollisionChannel>(Index)))
				return false;
		return true;
	}
	bool operator!=(const FCollisionResponseContainer& Other) const { return !(*this == Other); }

private:
	const ECollisionResponse* Find(ECollisionChannel Channel) const
	{
		return const_cast<FCollisionResponseContainer*>(this)->Find(Channel);
	}

	ECollisionResponse* Find(ECollisionChannel Channel)
	{
		switch (Channel)
		{
		case ECollisionChannel::WorldStatic: return &WorldStatic;
		case ECollisionChannel::WorldDynamic: return &WorldDynamic;
		case ECollisionChannel::Pawn: return &Pawn;
		case ECollisionChannel::Visibility: return &Visibility;
		case ECollisionChannel::Camera: return &Camera;
		case ECollisionChannel::PhysicsBody: return &PhysicsBody;
		case ECollisionChannel::Vehicle: return &Vehicle;
		case ECollisionChannel::Destructible: return &Destructible;
		case ECollisionChannel::Weapon: return &Weapon;
		default: return nullptr;
		}
	}
};
