#pragma once

#include "Containers/Array.h"
#include "Collision/CollisionTypes.h"

class AActor;
class UPrimitiveComponent;

// UE FCollisionQueryParams 중 제외 목록만 둔다. 어떤 shape에 맞을지는 channel response가 정한다.
struct FCollisionQueryParams
{
	explicit FCollisionQueryParams(const AActor* InIgnoreActor = nullptr) : IgnoreActor(InIgnoreActor) {}

	const AActor* IgnoreActor = nullptr;
	TArray<const UPrimitiveComponent*> IgnoredComponents;

	void AddIgnoredComponent(const UPrimitiveComponent* Component) { IgnoredComponents.AddUnique(Component); }
	bool AllowsComponent(const UPrimitiveComponent& Component) const;
};

// UE FCollisionResponseParams: query 쪽에서 각 object type에 보이는 반응. 기본은 모두 Block이다.
struct FCollisionResponseParams
{
	FCollisionResponseParams() = default;
	explicit FCollisionResponseParams(const FCollisionResponseContainer& InResponse) : CollisionResponse(InResponse) {}

	FCollisionResponseContainer CollisionResponse;
};

// UE FCollisionObjectQueryParams: response 대신 object type 목록으로 찾는다.
struct FCollisionObjectQueryParams
{
	FCollisionObjectQueryParams() = default;
	explicit FCollisionObjectQueryParams(ECollisionChannel ObjectType) { AddObjectTypesToQuery(ObjectType); }

	void AddObjectTypesToQuery(ECollisionChannel ObjectType) { ObjectTypesToQuery |= CollisionChannelBit(ObjectType); }

	uint32 ObjectTypesToQuery = 0;
};
