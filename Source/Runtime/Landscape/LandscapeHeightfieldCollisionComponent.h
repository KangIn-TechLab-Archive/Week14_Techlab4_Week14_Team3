#pragma once

#include "Components/PrimitiveComponent.h"
#include "Core/Misc/Optional.h"
#include "LandscapeHeightfieldCollisionComponent.generated.h"

class ULandscapeComponent;
class ULandscapeInfo;
class ALandscapeProxy;
namespace physx { class PxHeightField; class PxShape; }

struct PxHeightFieldDeleter
{
	void operator()(physx::PxHeightField* HeightField) const;
};

struct FLandscapeShapeDeleter
{
	void operator()(physx::PxShape* Shape) const;
};

UCLASS()
class ULandscapeHeightfieldCollisionComponent : public UPrimitiveComponent
{
	GENERATED_BODY()

public:
	ULandscapeHeightfieldCollisionComponent();
	bool ShouldCreatePhysicsState() const override;
	void OnTransformDirty(ETeleportType TeleportType) override;
	UPROPERTY()
	int32 SectionBaseX = 0;
	UPROPERTY()
	int32 SectionBaseY = 0;
	UPROPERTY()
	int32 CollisionSizeQuads = 0;
	FBox CachedLocalBox;

	UPROPERTY()
	TArray<uint16> CollisionHeightData;

	ULandscapeComponent* GetRenderComponent() const { return RenderComponentRef; }
	void SetRenderComponent(ULandscapeComponent* InRenderComponent) { RenderComponentRef = InRenderComponent; }

	// 언리얼에서는 멤버 변수지만 파생 값이니 함수로 제공
	float CollisionScale() const;

	void CreateCollisionObject();
	// CollisionHeightData가 바뀐 뒤(스컬프트·Undo): 캐시된 PxHeightField를 버리고 새 데이터로 다시 만든다.
	// 물리 상태가 있으면 바디(액터·셰이프)도 다시 만들어 시뮬레이션·쿼리·GetHeight가 모두 새 높이를 쓴다
	void RebuildHeightfield();
	// 조각 로컬 XY에 대응하는 높이. 월드 Z 배율은 적용하고 위치 오프셋은 제외한다.
	TOptional<float> GetHeight(float X, float Y) const;
	bool RaycastHeightfield(const FRay& WorldRay, float& InOutT, FVector* OutWorldNormal = nullptr) const;

	ULandscapeInfo* GetLandscapeInfo() const;
	ALandscapeProxy* GetLandscapeProxy() const;

	FBox CalcLocalBounds() const override { return CachedLocalBox; }

protected:
	bool ShouldCreateRenderState() const override { return false; }
	void OnRegister() override;
	void OnUnregister() override;
	void OnCreatePhysicsState() override;
	void OnDestroyPhysicsState() override;

private:
	UPROPERTY()
	ULandscapeComponent* RenderComponentRef = nullptr;

	// TUniquePtr에는 deleter를 지정할 수 없으므로 std::unique_ptr을 사용
	std::unique_ptr<physx::PxHeightField, PxHeightFieldDeleter> HeightfieldRef;
	// Transient, detached shape for CPU picking in an editor world with collision disabled.
	std::unique_ptr<physx::PxShape, FLandscapeShapeDeleter> EditorPickingShape;
};
