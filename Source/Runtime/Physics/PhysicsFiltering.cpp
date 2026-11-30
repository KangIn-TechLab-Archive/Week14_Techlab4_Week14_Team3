#include "EnginePCH.h"
#include "PhysicsFiltering.h"

#include "Collision/CollisionQueryParams.h"

FCollisionFilterData CreateShapeFilterData(ECollisionChannel ObjectType, const FCollisionResponseContainer& Responses)
{
	FCollisionFilterData Data;
	Data.Word1 = Responses.GetChannelMask(ECollisionResponse::Block);
	Data.Word2 = Responses.GetChannelMask(ECollisionResponse::Overlap);
	Data.Word3 = static_cast<uint32>(ObjectType);
	return Data;
}

FCollisionFilterData CreateTraceQueryFilterData(ECollisionChannel TraceChannel, const FCollisionResponseParams& ResponseParams)
{
	FCollisionFilterData Data = CreateShapeFilterData(TraceChannel, ResponseParams.CollisionResponse);
	Data.Word0 = static_cast<uint32>(ECollisionQuery::TraceQuery);
	return Data;
}

FCollisionFilterData CreateObjectQueryFilterData(const FCollisionObjectQueryParams& ObjectParams)
{
	FCollisionFilterData Data;
	Data.Word0 = static_cast<uint32>(ECollisionQuery::ObjectQuery);
	Data.Word1 = ObjectParams.ObjectTypesToQuery;
	return Data;
}

ECollisionQueryHitType CalcQueryHitType(const FCollisionFilterData& QueryFilter, const FCollisionFilterData& ShapeFilter)
{
	const uint32 ShapeBit = CollisionChannelBit(GetCollisionChannel(ShapeFilter));
	if (static_cast<ECollisionQuery>(QueryFilter.Word0) == ECollisionQuery::ObjectQuery)
	{
		// object query에는 overlap 개념이 없다(UE도 single query에서는 Block으로 돌려준다).
		return (ShapeBit & QueryFilter.Word1) ? ECollisionQueryHitType::Block : ECollisionQueryHitType::None;
	}

	const uint32 QuerierBit = CollisionChannelBit(GetCollisionChannel(QueryFilter));
	const auto HitType = [](uint32 Bit, const FCollisionFilterData& Data)
	{
		if (Bit & Data.Word1) return ECollisionQueryHitType::Block;
		if (Bit & Data.Word2) return ECollisionQueryHitType::Touch;
		return ECollisionQueryHitType::None;
	};
	// shape가 trace channel에 보이는 반응과 query가 shape의 object type에 보이는 반응 중 작은 쪽
	return std::min(HitType(QuerierBit, ShapeFilter), HitType(ShapeBit, QueryFilter));
}
