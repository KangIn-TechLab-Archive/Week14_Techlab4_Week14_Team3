#include "EnginePCH.h"
#include "Engine/GameViewportClient.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "Engine/GameInstance.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/GameMode.h"
#include "GameFramework/DefaultPawn.h"
#include "GameFramework/PlayerController.h"
#include "Camera/CameraActor.h"
#include "Camera/CameraComponent.h"
#include "Camera/PlayerCameraManager.h"
#include "Collision/Ray.h"
#include <cmath>
#include "Math/Frustum.h"
#include "Render/RenderCommand.h"
#include "UI/UserWidget.h"
#include "UI/UIRenderer.h"
#include "Render/Renderer.h"
#include "Render/SceneRenderer.h"

FGameViewportClient::FGameViewportClient()
{
}

void FGameViewportClient::Init(FWorldContext& InWorldContext, UEngine* InEngine)
{
	SetWorld(InWorldContext.World());
	GameInstance = InWorldContext.OwningGameInstance;
	Engine = InEngine;
}

UWorld* FGameViewportClient::GetWorld() const
{
	return World;
}

void FGameViewportClient::MouseMove(FViewport* Viewport, int32 X, int32 Y)
{
	HandleUIMouseMove(X, Y);
}

bool FGameViewportClient::UpdateLocalPointer(float X, float Y)
{
	bHasLocalPointer =
		Width > 0 && Height > 0 &&
		X >= 0.0f && Y >= 0.0f &&
		X < Rect.Width && Y < Rect.Height;

	if (!bHasLocalPointer)
	{
		HandleUIMouseMove(-1, -1);
		return false;
	}

	LocalPointerX = X;
	LocalPointerY = Y;
	HandleUIMouseMove(
		static_cast<int32>(X * Width / Rect.Width),
		static_cast<int32>(Y * Height / Rect.Height));
	return true;
}

void FGameViewportClient::DispatchFreeCursorInput(
	float LocalX, float LocalY, float DeltaTime)
{
	APlayerController* PC = World ? World->GetPlayerController() : nullptr;
	if (!PC || !PC->UsesFreeCursorInput())
		return;

	DispatchGameKeyboardInput([&](int32 Key, bool bDown) {
		InputKey(nullptr, Key, bDown);
		});

	const bool bWasDragging = PC->IsRightDragLookActive();
	const bool bPointerInside = bWasDragging
		? UpdateLocalPointer(-1.0f, -1.0f)
		: UpdateLocalPointer(LocalX, LocalY);

	if (bWasDragging && !FInputSystem::IsMouseDown(EMouseButton::Right))
	{
		PC->EndRightDragLook();
	}
	else if (bPointerInside && FInputSystem::IsMousePressed(EMouseButton::Right))
	{
		if (PC->BeginRightDragLook())
			UpdateLocalPointer(-1.0f, -1.0f);
	}

	const bool bDragging = PC->IsRightDragLookActive();
	const int32 LeftKey = static_cast<int32>(EKeyCode::LButton);

	if (bPointerInside && !bWasDragging && !bDragging &&
		FInputSystem::IsMousePressed(EMouseButton::Left))
	{
		InputKey(nullptr, LeftKey, true);
	}

	// UI 버튼과 Lua의 좌클릭 상태는 드래그 중에도 릴리스한다.
	if (FInputSystem::IsMouseReleased(EMouseButton::Left))
		InputKey(nullptr, LeftKey, false);

	// 캡처 시작, 해제 프레임의 델타는 버린다.
	if (bWasDragging && bDragging)
	{
		InputAxis(nullptr, 0, EGameInputAxis::MouseX,
			static_cast<float>(FInputSystem::GetMouseDeltaX()), DeltaTime);
		InputAxis(nullptr, 0, EGameInputAxis::MouseY, 
			static_cast<float>(FInputSystem::GetMouseDeltaY()), DeltaTime);
	}

	if (PC->UsesFreeCursorInput())
		PC->ProcessPlayerInput(DeltaTime);
}

bool FGameViewportClient::InputKey(FViewport* Viewport, int32 Key, bool bDown)
{
	if (bDown && Key == static_cast<int32>(EKeyCode::Escape))
	{
		bExitRequested = true;
		return true;
	}
	if (HandleUIKey(Key, bDown))
		return true;

	auto* PC = World ? World->GetPlayerController() : nullptr;
	if (!PC)
		return false;

	if (Key == static_cast<int32>(EKeyCode::LButton))
	{
		if (!bDown && bLuaConsumedLeftDown)
		{
			bLuaConsumedLeftDown = false;
			return true;
		}

		if (bDown && bHasLocalPointer && !World->IsPaused())
		{
			const auto* GameMode = World->GetGameMode();
			auto* Pawn = PC->GetPawn();
			if ((!GameMode || GameMode->AllowsPlayerControllerInput()) &&
				Pawn && !World->IsPendingDestroy(Pawn) &&
				Pawn->TryCallScripts("OnViewportLeftClick", LocalPointerX, LocalPointerY))
			{
				bLuaConsumedLeftDown = true;
				return true;
			}
		}
	}

	PC->InputKey(Key, bDown);
	return false;
}

bool FGameViewportClient::InputAxis(FViewport* Viewport, int32 ControllerId, EGameInputAxis AxisKey, float Delta, float DeltaTime)
{
	if (HandleUIAxis(AxisKey, Delta))
		return true;

	if (World)
	{
		if (APlayerController* PC = World->GetPlayerController())
		{
			PC->InputAxis(AxisKey, Delta);
			return true;
		}
	}
	return false;
}

void FGameViewportClient::LostFocus()
{
	if (World)
	{
		if (APlayerController* PC = World->GetPlayerController())
			PC->ClearInputState();
	}

	bLuaConsumedLeftDown = false;

	if (UWidget* Widget = PressedWidget)
	{
		PressedWidget = nullptr;
		Widget->OnMouseButtonUp(false);
	}

	UpdateLocalPointer(-1.0f, -1.0f);
}

bool FGameViewportClient::ScreenToWorldRay(
	float X, float Y, FRay* OutRay)
{
	assert(OutRay);

	const FRect& Rect = GetRect();

	if (!LastRenderedView || Rect.Width <= 0.0f || Rect.Height <= 0.0f)
	{
		return false;
	}

	if (!(X >= 0.0f && X < Rect.Width && Y >= 0.0f && Y < Rect.Height))
	{
		return false;
	}

	const float NdcX = 2.0f * X / Rect.Width - 1.0f;
	const float NdcY = 1.0f - 2.0f * Y / Rect.Height;
	const FSceneView& View = *LastRenderedView;
	const FMatrix InvViewProjection = View.ViewProjectionMatrix.Inverse();

	// A depth inside the clip range keeps the perspective divide away from the far plane.
	const FVector4 Sample = FVector4(NdcX, NdcY, 0.5f, 1.0f) * InvViewProjection;
	if (!std::isfinite(Sample.W) || Sample.W == 0.0f)
	{
		return false;
	}

	FVector Origin = View.ViewLocation;
	if (!View.bIsPerspective)
	{
		const FVector4 Near = FVector4(NdcX, NdcY, 0.0f, 1.0f) * InvViewProjection;
		if (!std::isfinite(Near.W) || Near.W == 0.0f)
		{
			return false;
		}
		Origin = FVector(Near.X, Near.Y, Near.Z) / Near.W;
	}

	const FVector Direction = FVector(Sample.X, Sample.Y, Sample.Z) / Sample.W - Origin;
	const float LengthSquared = Direction.SizeSquared();
	if (!std::isfinite(LengthSquared) || LengthSquared <= 0.0f)
	{
		return false;
	}

	*OutRay = FRay{ Origin, Direction / std::sqrt(LengthSquared) };
	return true;
}

UCameraComponent* FGameViewportClient::FindPlayerCamera() const
{
	if (!World) return nullptr;
	if (APawn* Pawn = World->GetPlayerPawn())
	{
		if (ADefaultPawn* DefaultPawn = Cast<ADefaultPawn>(Pawn))
			if (UCameraComponent* Camera = DefaultPawn->GetCameraComponent()) return Camera;
		for (UActorComponent* Component : Pawn->GetComponents())
			if (UCameraComponent* Camera = Cast<UCameraComponent>(Component)) return Camera;
	}
	return nullptr;
}

void FGameViewportClient::SetWorld(UWorld* InWorld)
{
	if (World == InWorld) return;
	LostFocus();
	RenderData.ResetScene();
	LastRenderedView.reset();
	CameraComponent = nullptr;
	bExitRequested = false;
	World = InWorld;
}

FSceneView FGameViewportClient::CalcSceneView(const FRect& InViewRect)
{
	FSceneView OutView;
	OutView.ViewIndex = 0;
	OutView.bGameView = true;
	OutView.ViewRect = InViewRect;

	Resize(
		static_cast<uint32>(std::max(InViewRect.Width, 1.0f)),
		static_cast<uint32>(std::max(InViewRect.Height, 1.0f))
	);

	const float Aspect = static_cast<float>(Width) / static_cast<float>(Height);

	if (!CameraComponent && World)
	{
		CameraComponent = FindPlayerCamera();

		if (!CameraComponent && World->GetMainCamera())
			CameraComponent = World->GetMainCamera()->GetCameraComponent();
	}

	if (World)
	{
		APlayerController* PC = World->GetPlayerController();
		APlayerCameraManager* PCM = PC ? PC->GetCameraManager() : nullptr;
		if (PCM && PCM->HasCameraCache())
		{
			FMinimalViewInfo POV = PCM->GetCameraCachePOV();
			POV.AspectRatio = Aspect;

			// 위치·회전·행렬
			OutView.ViewLocation = POV.Location;
			OutView.ViewRotation = POV.Rotation;
			OutView.ViewForward = POV.Rotation.Quaternion().GetForwardVector();
			OutView.ViewMatrix = POV.CalculateViewMatrix();
			OutView.ProjectionMatrix = POV.CalculateProjectionMatrix();
			OutView.ViewProjectionMatrix = OutView.ViewMatrix * OutView.ProjectionMatrix;
			// 렌즈 값
			OutView.FieldOfView = POV.FOV;
			OutView.AspectRatio = Aspect;
			OutView.NearClip = POV.NearClip;
			OutView.FarClip = POV.FarClip;
			OutView.OrthoWidth = POV.OrthoWidth;
			OutView.bIsPerspective = !POV.bIsOrthogonal;
			OutView.DepthOfField = POV.DepthOfField;
			OutView.bIsWireframe = false;

			// 프러스텀 후 반환
			if (bAllowCameraOverlayDebug && GCameraOverlayDebug.bOverride)
	{
		OutView.OverlayColor = FLinearColor(
			GCameraOverlayDebug.FadeColor[0],
			GCameraOverlayDebug.FadeColor[1],
			GCameraOverlayDebug.FadeColor[2],
			GCameraOverlayDebug.FadeAmount);
		OutView.LetterboxAmount = GCameraOverlayDebug.LetterboxAmount;
		OutView.LetterboxAspect = GCameraOverlayDebug.LetterboxAspect;
		OutView.VignetteIntensity = GCameraOverlayDebug.VignetteIntensity;
	}

	OutView.Frustum = ExtractFrustumPlanes(OutView.ViewProjectionMatrix);
			OutView.FrustumCorners = GenerateFrustumCorners(OutView.ViewProjectionMatrix.Inverse());
			if (PCM->bEnableFading)
			{
				OutView.OverlayColor = PCM->FadeColor;
				OutView.OverlayColor.A = FMath::Clamp(PCM->FadeAmount, 0.0f, 1.0f);
			}
			OutView.LetterboxAmount = PCM->LetterboxAmount;
			OutView.LetterboxAspect = PCM->LetterboxAspect;
			OutView.VignetteIntensity = PCM->VignetteIntensity;

			return OutView;
		}
	}

	if (CameraComponent)
	{
		CameraComponent->SetAspectRatio(Aspect);

		OutView.ViewLocation = CameraComponent->GetWorldLocation();
		OutView.ViewRotation = CameraComponent->GetWorldRotation();
		OutView.ViewForward = OutView.ViewRotation.Quaternion().GetForwardVector();
		OutView.ViewMatrix = CameraComponent->GetViewMatrix();
		OutView.ProjectionMatrix = CameraComponent->GetProjectionMatrix();
		OutView.ViewProjectionMatrix = CameraComponent->GetViewProjectionMatrix();
		OutView.FieldOfView = CameraComponent->GetFieldOfView();
		OutView.AspectRatio = Aspect;
		OutView.NearClip = CameraComponent->GetNearZ();
		OutView.FarClip = CameraComponent->GetFarZ();
		OutView.OrthoWidth = CameraComponent->GetOrthoWidth();
		OutView.bIsPerspective = !CameraComponent->GetIsOrthogonal();
		OutView.DepthOfField = CameraComponent->GetDepthOfFieldSettings();
		OutView.bIsWireframe = false;
	}
	else
	{
		OutView.ViewLocation = FVector(-5.0f, -10.0f, 10.0f);
		OutView.ViewRotation = FRotator(30.0f, 45.0f, 0.0f);
		OutView.ViewForward = OutView.ViewRotation.Quaternion().GetForwardVector();
		OutView.FieldOfView = 60.0f;
		OutView.AspectRatio = Aspect;
		OutView.NearClip = 0.1f;
		OutView.FarClip = 1000.0f;
		OutView.bIsPerspective = true;
		OutView.bIsWireframe = false;
	}

	if (bAllowCameraOverlayDebug && GCameraOverlayDebug.bOverride)
	{
		OutView.OverlayColor = FLinearColor(
			GCameraOverlayDebug.FadeColor[0],
			GCameraOverlayDebug.FadeColor[1],
			GCameraOverlayDebug.FadeColor[2],
			GCameraOverlayDebug.FadeAmount);
		OutView.LetterboxAmount = GCameraOverlayDebug.LetterboxAmount;
		OutView.LetterboxAspect = GCameraOverlayDebug.LetterboxAspect;
		OutView.VignetteIntensity = GCameraOverlayDebug.VignetteIntensity;
	}

	OutView.Frustum = ExtractFrustumPlanes(OutView.ViewProjectionMatrix);
	OutView.FrustumCorners = GenerateFrustumCorners(OutView.ViewProjectionMatrix.Inverse());

	return OutView;
}

void FGameViewportClient::SetCameraComponent(UCameraComponent* InCameraComponent)
{
	CameraComponent = InCameraComponent;
}

bool FGameViewportClient::Draw(FRenderer* Renderer, FUIRenderer* UIRenderer)
{
	if (!World || !Renderer || !Width || !Height) return false;

	// 카메라를 뷰·투영 행렬로 바꾼다.
	const FRect ViewRect{ 0.0f, 0.0f, static_cast<float>(Width), static_cast<float>(Height) };
	const FSceneView SceneView = CalcSceneView(ViewRect);

	// 보이는 물체와 라이트를 모은 뒤 패스를 순서대로 실행해 ViewTargets에 그린다.
	FSceneRenderer SceneRenderer(World, SceneView, RenderData);
	SceneRenderer.InitViews(Renderer, EngineShowFlags);
	const bool bRendered = SceneRenderer.Render(Renderer, ViewTargets, EngineShowFlags,
		[this, UIRenderer, &SceneView](FScenePassCallbacks& Callbacks)
		{
			// 게임 UI는 씬 위에 그려야 하므로 그 시점에 불릴 함수로 등록한다.
			Callbacks.Overlays.GameUI = [this, UIRenderer]
				{
					if (!UIRenderer) return;
					PaintUI(UIDrawList);
					UIRenderer->Render(UIDrawList, Width, Height);
				};

			// 에디터가 등록해 둔 디버그 요소가 있으면 같이 등록한다.
			if (DebugDrawDelegate) DebugDrawDelegate(SceneView, Callbacks.Overlays);
		});
	if (bRendered)
	{
		LastRenderedView = SceneView;
	}
	return bRendered;
}

void FGameViewportClient::Resize(uint32 InWidth, uint32 InHeight)
{
	if (Width == InWidth && Height == InHeight && ViewTargets.IsValidFor(InWidth, InHeight))
	{
		return;
	}

	Width = InWidth;
	Height = InHeight;
	LastRenderedView.reset();

	if (Width == 0 || Height == 0)
	{
		ViewTargets.Reset();
		return;
	}

	ViewTargets.Resize(Width, Height);
}

void FGameViewportClient::Reset()
{
	// PIE가 끝나면 화면에 남은 위젯을 정리한다.
	ClearViewportWidgets();

	RenderData.ResetScene();
	LastRenderedView.reset();
	LostFocus();
	World = nullptr;
	GameInstance = nullptr;
	Engine = nullptr;
	CameraComponent = nullptr;

	ViewTargets.Reset();
	Width = 0;
	Height = 0;
}

void FGameViewportClient::AddViewportWidget(UUserWidget* Widget)
{
	if (!Widget || ViewportWidgets.Find(Widget) != INDEX_NONE) return;
	Widget->OwningViewport = this;

	// ZOrder가 같으면 나중에 추가한 것이 위에 온다.
	int32 Index = 0;
	while (Index < ViewportWidgets.Num() && ViewportWidgets[Index]->ZOrder <= Widget->ZOrder)
		++Index;
	ViewportWidgets.Insert(Widget, Index);
}

void FGameViewportClient::RemoveViewportWidget(UUserWidget* Widget)
{
	const int32 Index = ViewportWidgets.Find(Widget);
	if (Index == INDEX_NONE) return;
	ViewportWidgets.RemoveAt(Index);
	Widget->OwningViewport = nullptr;

	// 빠진 트리 안을 가리키고 있을 수 있으니 비운다.
	HoveredWidget = nullptr;
	PressedWidget = nullptr;
}

void FGameViewportClient::ClearViewportWidgets()
{
	const TArray<UUserWidget*> Widgets = ViewportWidgets;
	for (UUserWidget* Widget : Widgets)
		Widget->Destroy();
	ViewportWidgets.Empty();
	HoveredWidget = nullptr;
	PressedWidget = nullptr;
}

void FGameViewportClient::TickUI(float DeltaTime)
{
	// Tick 중에 위젯이 스스로 빠질 수 있어 복사본으로 돈다.
	const TArray<UUserWidget*> Widgets = ViewportWidgets;
	for (UUserWidget* Widget : Widgets)
		Widget->Tick(DeltaTime);
}

void FGameViewportClient::PaintUI(FUIDrawList& DrawList)
{
	DrawList.Reset();
	if (Width == 0 || Height == 0) return;

	const FUIGeometry Screen{ FUIRect{ 0.0f, 0.0f, static_cast<float>(Width), static_cast<float>(Height) },
		static_cast<float>(Height) / UIDesignHeight };
	for (UUserWidget* Widget : ViewportWidgets)
	{
		Widget->Arrange(Screen);
		Widget->Paint(DrawList, 1.0f);
	}
}

UWidget* FGameViewportClient::HitTestUI(float X, float Y) const
{
	for (auto It = ViewportWidgets.rbegin(); It != ViewportWidgets.rend(); ++It)
		if (UWidget* Hit = (*It)->HitTest(X, Y))
			return Hit;
	return nullptr;
}

bool FGameViewportClient::HandleUIMouseMove(int32 X, int32 Y)
{
	UIMouseX = X;
	UIMouseY = Y;

	UWidget* Hit = HitTestUI(static_cast<float>(X), static_cast<float>(Y));
	if (Hit != HoveredWidget)
	{
		if (HoveredWidget) HoveredWidget->OnMouseLeave();
		HoveredWidget = Hit;
		if (HoveredWidget) HoveredWidget->OnMouseEnter();
	}
	return false;   // 마우스 이동은 카메라도 써야 하므로 소비하지 않는다
}

bool FGameViewportClient::HandleUIKey(int32 Key, bool bDown)
{
	if (Key != static_cast<int32>(EKeyCode::LButton)) return false;

	const float X = static_cast<float>(UIMouseX);
	const float Y = static_cast<float>(UIMouseY);
	if (bDown)
	{
		UWidget* Hit = HitTestUI(X, Y);
		if (Hit && Hit->OnMouseButtonDown())
		{
			PressedWidget = Hit;
			return true;    // 버튼을 눌렀으면 게임으로 넘기지 않는다
		}
		return false;
	}

	if (!PressedWidget) return false;
	PressedWidget->OnMouseButtonUp(PressedWidget->GetCachedRect().Contains(X, Y));
	PressedWidget = nullptr;
	return true;
}

bool FGameViewportClient::HandleUIAxis(EGameInputAxis AxisKey, float Delta)
{
	return false;   // 스크롤 박스를 만들 때 휠을 여기서 처리한다
}
