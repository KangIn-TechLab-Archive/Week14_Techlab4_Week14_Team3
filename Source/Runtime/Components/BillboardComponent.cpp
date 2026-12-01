#include "EnginePCH.h"
#include "BillboardComponent.h"

#include "Asset/AssetManager.h"
#include "Serialization/TypeSerializer.h"

#include "GameFramework/Actor.h"
#include "Engine/World.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Camera/CameraActor.h"
#include "Camera/CameraComponent.h"
#include "Engine/PrimitiveSceneProxy.h"

namespace
{
	// 판정 면은 그려지는 면과 같은 카메라를 봐야 한다. 게임 월드는 게임 뷰포트가 실제로 그리고
	// 게임 뷰포트에 설정된 카메라 컴포넌트를 사용하고, 없으면 MainCamera를 쓴다.
	UCameraComponent* FindTraceCamera(const UWorld* World)
	{
		if (!World) return nullptr;
		if (GEngine)
		{
			FWorldContext* Context = GEngine->GetWorldContextFromWorld(World);
			if (Context && Context->GameViewport && Context->GameViewport->GetCameraComponent())
				return Context->GameViewport->GetCameraComponent();
		}
		ACameraActor* MainCamera = World->GetMainCamera();
		return MainCamera ? MainCamera->GetCameraComponent() : nullptr;
	}
}

// Billboard 컴포넌트의 초기 상태를 구성한다.
UBillboardComponent::UBillboardComponent()
{
	QuadMesh = UAssetManager::GetAssetByPath<UStaticMesh>("BillboardQuad");
	Material = UAssetManager::GetAssetByPath<UMaterial>("BillboardMaterial");
}

// Billboard 컴포넌트의 소멸을 처리한다.
UBillboardComponent::~UBillboardComponent()
{
}

// 기본 Mesh와 Material을 에셋 관리자에서 가져온다.
void UBillboardComponent::BeginPlay()
{
	Super::BeginPlay();

}

// 부모 컴포넌트의 프레임 갱신을 호출한다.
void UBillboardComponent::TickComponent(float DeltaTime)
{
	Super::TickComponent(DeltaTime);
}

bool UBillboardComponent::LineTraceComponent(const FRay& WorldRay, FHitResult& OutHit)
{
	if (!QuadMesh) return false;

	FMatrix BillboardMatrix;
	GetWorldTransformedMatrix(&BillboardMatrix);   // 카메라를 향하는, 실제로 그려지는 행 렬
	return TraceMesh(WorldRay, QuadMesh->GetMeshData(), BillboardMatrix, OutHit);
}

// View별 렌더 행렬을 그대로 사용해 메인 카메라와 다른 방향에서도 같은 면을 선택한다.
bool UBillboardComponent::LineTraceComponentForView(
	const FRay& WorldRay, FHitResult& OutHit, const FMatrix& BillboardWorldMatrix)
{
	return QuadMesh && TraceMesh(WorldRay, QuadMesh->GetMeshData(), BillboardWorldMatrix, OutHit);
}

FBox UBillboardComponent::CalcLocalBounds() const
{
	// 카메라 방향에 따라 회전하므로 얇은 쿼드 AABB로는 컬링할 수 없다.
	const float Extent = bEditorIcon ? std::max(0.5f, IconSize) : 0.5f;
	return FBox{ FVector(-Extent, -Extent, -Extent), FVector(Extent, Extent, Extent) };
}

FPrimitiveSceneProxy* UBillboardComponent::CreateSceneProxy()
{
	return new FBillboardSceneProxy(this);
}

const FBillboardConstants& UBillboardComponent::GetCurrentIconParams() const
{
	// Light Component light 가져와서 IconParams로 전달
	IconParams.Tint = TintSource ? TintSource->GetLightColor().ToVector4() : FVector4(1, 1, 1, 1);
	// 현재 반투명 패스는 톤 매핑 이후 SceneColor(LDR)에 그려진다.
	IconParams.DecodeSRGB = 0.0f;
	return IconParams;
}

// 판정용 Billboard 행렬. 렌더와 같은 FViewContext::BuildBillboardMatrix로 만들어
// 화면에 보이는 면과 Raycast에 맞는 면이 같도록 한다.
void UBillboardComponent::GetWorldTransformedMatrix(FMatrix* OutWorldMatrix) const
{
	const FVector WorldPos = GetWorldLocation();
	const FVector WorldScale = GetWorldScale3D();
	const float Width = bEditorIcon ? IconSize : WorldScale.Y;
	const float Height = bEditorIcon ? IconSize : WorldScale.Z;

	FViewContext View;
	if (UCameraComponent* Camera = FindTraceCamera(GetOwner() ? GetOwner()->GetWorld() : nullptr))
	{
		View.CameraPosition = Camera->GetWorldLocation();
		View.CameraForward = Camera->GetWorldRotation().Quaternion().GetForwardVector();
		View.bOrthographic = Camera->GetIsOrthogonal();
	}
	else
	{
		View.CameraPosition = WorldPos - FVector(1.0f, 0.0f, 0.0f); // 카메라가 없으면 -X 쪽에서 보는 것으로 둔다
	}
	*OutWorldMatrix = View.BuildBillboardMatrix(WorldPos, Width, Height);
}

void UBillboardComponent::Serialize(FStructuredArchive::FRecord Record)
{
	Super::Serialize(Record);

	UMaterialInterface* Loaded = Material;
	UMaterial::SerializeMaterialReference(Record.EnterField("Material"), Loaded);

	// 불러오기에 실패하면(null) 생성자가 넣어 둔 기본 머티리얼을 유지한다
	if (Record.GetUnderlyingArchive().IsLoading() && Loaded)
		Material = Loaded;
}
