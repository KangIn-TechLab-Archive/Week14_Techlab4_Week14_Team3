#include "EnginePCH.h"
#include "LandscapeHeightfieldCollisionComponent.h"

#include <PxPhysics.h>
#include <PxRigidStatic.h>
#include <PxScene.h>
#include <extensions/PxRigidActorExt.h>
#include <geometry/PxHeightFieldGeometry.h>
#include <geometry/PxGeometryQuery.h>
#include "Collision/Ray.h"
#include "Engine/World.h"
#include "Physics/PhysScene.h"
#include "Physics/PhysXConversion.h"
#include <cooking/PxCooking.h>
#include <geometry/PxHeightField.h>
#include <geometry/PxHeightFieldDesc.h>
#include "LandscapeComponent.h"
#include "LandscapeDataAccess.h"
#include "LandscapeInfo.h"
#include "LandscapeProxy.h"
#include "Physics/PhysicsCore.h"

namespace
{
	physx::PxTransform GetHeightfieldPose(const ULandscapeHeightfieldCollisionComponent& Component)
	{
		// PhysX row, height, column axes correspond to landscape -X, +Z, +Y.
		const float HalfSqrtTwo = std::sqrt(0.5f);
		const physx::PxQuat Basis(0.0f, HalfSqrtTwo, HalfSqrtTwo, 0.0f);
		return physx::PxTransform(K2PVector(Component.GetWorldLocation()),
			K2PQuat(Component.GetWorldRotation().Quaternion().Normalized()) * Basis);
	}
}

void FLandscapeShapeDeleter::operator()(physx::PxShape* Shape) const
{
	Shape->release();
}

void PxHeightFieldDeleter::operator()(physx::PxHeightField* Heightfield) const
{
	if (Heightfield)
	{
		Heightfield->release();
	}
}

ULandscapeHeightfieldCollisionComponent::ULandscapeHeightfieldCollisionComponent()
{
	bGenerateOverlapEvents = false;
}

float ULandscapeHeightfieldCollisionComponent::CollisionScale() const
{
	if (!RenderComponentRef || CollisionSizeQuads <= 0)
	{
		return 1.0f;
	}

	return static_cast<float>(RenderComponentRef->ComponentSizeQuads) / static_cast<float>(CollisionSizeQuads);
}

TOptional<float> ULandscapeHeightfieldCollisionComponent::GetHeight(float X, float Y) const
{
	if (!HeightfieldRef) return {};

	// 조각 선택 후 역변환 오차로 샘플 좌표가 격자를 조금 벗어날 수 있다.
	const float LastRow = static_cast<float>(HeightfieldRef->getNbRows() - 1);
	const float LastCol = static_cast<float>(HeightfieldRef->getNbColumns() - 1);
	const float Row = LastRow - FMath::Clamp(X, 0.0f, LastRow);
	const float Col = FMath::Clamp(Y, 0.0f, LastCol);
	return HeightfieldRef->getHeight(Row, Col) * (GetWorldScale3D().Z * LANDSCAPE_ZSCALE);
}

bool ULandscapeHeightfieldCollisionComponent::RaycastHeightfield(const FRay& WorldRay, float& InOutT, FVector* OutWorldNormal) const
{
	using namespace physx;
	const PxRigidActor* Actor = BodyInstance.RigidActor;
	if ((!Actor && !EditorPickingShape) || !(InOutT > 0.0f)) return false;

	PxVec3 Direction = K2PVector(WorldRay.Direction);
	const float Length = Direction.magnitude();
	if (!(Length > 0.0f) || !std::isfinite(Length)) return false;
	Direction /= Length;

	// PhysX는 월드 거리를 받고, viewport는 원래 ray의 매개변수 T를 비교한다.
	const float MaxDistance = static_cast<float>(std::min<double>(static_cast<double>(InOutT) * Length, PX_MAX_F32));
	FPhysSceneReadLock Lock(BodyInstance.PhysScene);
	PxShape* Shape = EditorPickingShape.get();
	if (Actor && !Actor->getShapes(&Shape, 1)) return false;
	const PxTransform Pose = Actor ? Actor->getGlobalPose() : GetHeightfieldPose(*this);
	PxGeomRaycastHit Hit;
	if (!PxGeometryQuery::raycast(K2PVector(WorldRay.Origin), Direction, Shape->getGeometry(),
		Pose * Shape->getLocalPose(), MaxDistance, PxHitFlag::eDEFAULT, 1, &Hit))
		return false;

	const float T = Hit.distance / Length;
	if (T >= InOutT) return false;
	InOutT = T;
	if (OutWorldNormal) *OutWorldNormal = P2KVector(Hit.normal);
	return true;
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

void ULandscapeHeightfieldCollisionComponent::RebuildHeightfield()
{
	if (UWorld* World = GetWorld())
		World->GetNavigationSystem().MarkBakeInputsDirty();

	// PhysX는 PxHeightField를 참조 카운트로 관리한다. 여기서 우리 참조를 먼저 놓아도
	// 기존 셰이프가 아직 잡고 있으므로, 아래에서 옛 바디가 지워질 때 함께 해제된다
	HeightfieldRef.reset();

	if (IsPhysicsStateCreated())
	{
		// OnDestroyPhysicsState(TermBody) → OnCreatePhysicsState → CreateCollisionObject가 새 CollisionHeightData로 만든다
		RecreatePhysicsState();
	}
	else
	{
		// 물리 바디가 없어도 GetHeight / GetHeightAtLocation은 HeightfieldRef를 읽으므로 데이터만이라도 다시 만든다
		CreateCollisionObject();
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
	if (const auto* Proxy = GetLandscapeProxy()) bGenerateOverlapEvents = Proxy->bGenerateOverlapEvents;
	Super::OnRegister();
	if (UWorld* World = GetWorld())
		World->GetNavigationSystem().MarkBakeInputsDirty();
	if (ULandscapeInfo* Info = GetLandscapeInfo())
	{
		Info->RegisterCollisionComponent(this);
	}
}

void ULandscapeHeightfieldCollisionComponent::OnUnregister()
{
	if (UWorld* World = GetWorld())
		World->GetNavigationSystem().MarkBakeInputsDirty();
	if (ULandscapeInfo* Info = GetLandscapeInfo())
	{
		Info->UnregisterCollisionComponent(this);
	}
	Super::OnUnregister();
}

bool ULandscapeHeightfieldCollisionComponent::ShouldCreatePhysicsState() const
{
	const auto* Proxy = GetLandscapeProxy();
	const UWorld* World = GetWorld();
	return Proxy && World && World->GetPhysicsScene() && World->GetPhysicsScene()->GetPxScene() &&
		(World->GetWorldType() == EWorldType::Editor || Proxy->BodyInstance.CollisionEnabled != ECollisionEnabled::NoCollision);
}

void ULandscapeHeightfieldCollisionComponent::OnTransformDirty(ETeleportType TeleportType)
{
	if (UWorld* World = GetWorld())
		World->GetNavigationSystem().MarkBakeInputsDirty();
	// The render component handles visual bounds. A heightfield scale change also changes geometry.
	RecreatePhysicsState();
}

void ULandscapeHeightfieldCollisionComponent::OnCreatePhysicsState()
{
	using namespace physx;
	CreateCollisionObject();
	if (!HeightfieldRef) return;

	const FVector Scale = GetWorldScale3D();
	const float Spacing = CollisionScale();
	const PxHeightFieldGeometry Geometry(HeightfieldRef.get(), PxMeshGeometryFlag::eDOUBLE_SIDED,
		Scale.Z * LANDSCAPE_ZSCALE, Scale.X * Spacing, Scale.Y * Spacing);
	if (!Geometry.isValid()) return;

	const PxTransform Pose = GetHeightfieldPose(*this);
	const PxTransform LocalPose(PxVec3(-CollisionSizeQuads * Geometry.rowScale, 0, 0));
	const auto& Settings = GetLandscapeProxy()->BodyInstance;
	if (Settings.CollisionEnabled == ECollisionEnabled::NoCollision)
	{
		// ShouldCreatePhysicsState admits NoCollision only in the level editor.
		EditorPickingShape.reset(FPhysicsCore::GetPhysics()->createShape(Geometry,
			*FPhysicsCore::GetDefaultMaterial(), true, PxShapeFlag::eSCENE_QUERY_SHAPE));
		if (EditorPickingShape) EditorPickingShape->setLocalPose(LocalPose);
		return;
	}

	PxRigidStatic* Actor = FPhysicsCore::GetPhysics()->createRigidStatic(Pose);
	if (!Actor) return;

	const PxShapeFlags Flags = PxShapeFlag::eSCENE_QUERY_SHAPE | PxShapeFlag::eSIMULATION_SHAPE | PxShapeFlag::eVISUALIZATION;
	PxShape* Shape = PxRigidActorExt::createExclusiveShape(*Actor, Geometry, *FPhysicsCore::GetDefaultMaterial(), Flags);
	if (!Shape)
	{
		Actor->release();
		return;
	}
	Shape->setLocalPose(LocalPose);

	const FCollisionFilterData Filter = Settings.GetShapeFilterData();
	const PxFilterData Data(Filter.Word0, Filter.Word1, Filter.Word2, Filter.Word3);
	Shape->setQueryFilterData(Data);
	Shape->setSimulationFilterData(Data);

	BodyInstance.OwnerComponent = this;
	BodyInstance.PhysScene = GetWorld()->GetPhysicsScene();
	BodyInstance.Scale3D = Scale;
	BodyInstance.RigidActor = Actor;
	Actor->userData = &BodyInstance;
	BodyInstance.PhysScene->GetPxScene()->addActor(*Actor);
}

void ULandscapeHeightfieldCollisionComponent::OnDestroyPhysicsState()
{
	EditorPickingShape.reset();
	BodyInstance.TermBody();
}
