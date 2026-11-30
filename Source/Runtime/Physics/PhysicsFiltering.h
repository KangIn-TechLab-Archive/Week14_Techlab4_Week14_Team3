#pragma once

#include "Collision/CollisionTypes.h"

struct FCollisionResponseParams;
struct FCollisionObjectQueryParams;

// UE FCollisionFilterData. PhysX PxFilterData의 word 네 개와 같은 배치로 둔다.
// shape (query·simulation 공통)
//   Word1 = Block 채널 bit, Word2 = Overlap 채널 bit, Word3 = 자기 object type
// query
//   Word0 = query 종류(ECollisionQuery), Word3 = trace channel
//   trace query: Word1/Word2 = 상대 object type에 대한 Block/Overlap bit
//   object query: Word1 = 찾을 object type bit
// UE는 Word3 상위 bit에 channel과 flag를 함께 넣지만, 여기서는 channel 값만 둔다.
struct FCollisionFilterData
{
	uint32 Word0 = 0;
	uint32 Word1 = 0;
	uint32 Word2 = 0;
	uint32 Word3 = 0;
};

enum class ECollisionQuery : uint32
{
	TraceQuery,
	ObjectQuery
};

// UE ECollisionQueryHitType. 작은 쪽이 결과가 된다.
enum class ECollisionQueryHitType : uint8
{
	None,
	Touch,
	Block
};

// UE CreateShapeFilterData: object type과 response를 shape filter data로 만든다.
FCollisionFilterData CreateShapeFilterData(ECollisionChannel ObjectType, const FCollisionResponseContainer& Responses);
FCollisionFilterData CreateTraceQueryFilterData(ECollisionChannel TraceChannel, const FCollisionResponseParams& ResponseParams);
FCollisionFilterData CreateObjectQueryFilterData(const FCollisionObjectQueryParams& ObjectParams);

inline ECollisionChannel GetCollisionChannel(const FCollisionFilterData& Data)
{
	return static_cast<ECollisionChannel>(Data.Word3);
}

// Block 없이 Overlap만 있는 shape는 PhysX trigger shape로 만든다(overlap event 전용).
inline bool IsOverlapOnlyFilter(const FCollisionFilterData& ShapeFilter)
{
	return ShapeFilter.Word1 == 0 && ShapeFilter.Word2 != 0;
}

// UE FCollisionQueryFilterCallback::CalcQueryHitType과 같은 규칙이다.
// trace query는 querier와 shape가 서로에게 보이는 반응 중 작은 쪽을 쓴다.
ECollisionQueryHitType CalcQueryHitType(const FCollisionFilterData& QueryFilter, const FCollisionFilterData& ShapeFilter);
