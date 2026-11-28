#include "EnginePCH.h"
#include "LandscapeHeightfieldCollisionComponent.h"

#include <PxPhysics.h>
#include <cooking/PxCooking.h>
#include <geometry/PxHeightField.h>
#include <geometry/PxHeightFieldDesc.h>
#include "LandscapeComponent.h"
#include "LandscapeDataAccess.h"
#include "LandscapeInfo.h"
#include "LandscapeProxy.h"
#include "Physics/PhysicsCore.h"

void PxHeightFieldDeleter::operator()(physx::PxHeightField* Heightfield) const
{
	if (Heightfield)
	{
		Heightfield->release();
	}
}

float ULandscapeHeightfieldCollisionComponent::CollisionScale() const
{
	if (!RenderComponentRef || CollisionSizeQuads <= 0)
	{
		return 1.0f;
	}

	return static_cast<float>(RenderComponentRef->ComponentSizeQuads) / static_cast<float>(CollisionSizeQuads);
}

void ULandscapeHeightfieldCollisionComponent::CreateCollisionObject()
{
	if (HeightfieldRef || CollisionHeightData.IsEmpty())
	{
		return;
	}

	const int64 VertexCount = static_cast<int64>(CollisionSizeQuads) + 1;
	if (VertexCount < 2 || VertexCount * VertexCount != CollisionHeightData.Num())
	{
		KRS_LOG(Error, "[Landscape] CollisionHeightData must contain (CollisionSizeQuads + 1)^2 samples");
		return;
	}
	physx::PxPhysics* Physics = FPhysicsCore::GetPhysics();
	if (!Physics)
	{
		return;
	}

	const int32 Size = static_cast<int32>(VertexCount);
	TArray<physx::PxHeightFieldSample> Samples;
	Samples.SetNum(CollisionHeightData.Num());
	for (int32 Row = 0; Row < Size; ++Row)
	{
		for (int32 Col = 0; Col < Size; ++Col)
		{
			// Landscape의 (X, Y)는 PhysX의 (Size - 1 - X, Y) 행·열에 대응한다.
			const uint16 Raw = CollisionHeightData[Col * Size + (Size - 1 - Row)];
			physx::PxHeightFieldSample& Sample = Samples[Row * Size + Col];
			Sample.height = static_cast<physx::PxI16>(static_cast<int32>(Raw) - static_cast<int32>(LandscapeDataAccess::MidValue));
			Sample.materialIndex0 = 0;
			Sample.materialIndex1 = 0;
		}
	}

	physx::PxHeightFieldDesc Desc;
	Desc.nbRows = Desc.nbColumns = Size;
	Desc.samples.data = Samples.GetData();
	Desc.samples.stride = sizeof(physx::PxHeightFieldSample);
	Desc.flags = physx::PxHeightFieldFlag::eNO_BOUNDARY_EDGES;
	HeightfieldRef.reset(PxCreateHeightField(Desc, Physics->getPhysicsInsertionCallback()));
	if (!HeightfieldRef)
	{
		KRS_LOG(Error, "[Landscape] PxCreateHeightField failed");
	}
}

ULandscapeInfo* ULandscapeHeightfieldCollisionComponent::GetLandscapeInfo() const
{
	ALandscapeProxy* Proxy = GetLandscapeProxy();
	return Proxy ? Proxy->GetLandscapeInfo() : nullptr;
}

ALandscapeProxy* ULandscapeHeightfieldCollisionComponent::GetLandscapeProxy() const
{
	return Cast<ALandscapeProxy>(GetOwner());
}

void ULandscapeHeightfieldCollisionComponent::OnRegister()
{
	Super::OnRegister();
	if (ULandscapeInfo* Info = GetLandscapeInfo())
	{
		Info->RegisterCollisionComponent(this);
	}
}

void ULandscapeHeightfieldCollisionComponent::OnUnregister()
{
	if (ULandscapeInfo* Info = GetLandscapeInfo())
	{
		Info->UnregisterCollisionComponent(this);
	}
	Super::OnUnregister();
}

void ULandscapeHeightfieldCollisionComponent::OnCreatePhysicsState()
{
	// TODO: 물리
	Super::OnCreatePhysicsState();
}

void ULandscapeHeightfieldCollisionComponent::OnDestroyPhysicsState()
{
	// TODO: 물리
	Super::OnDestroyPhysicsState();
}
