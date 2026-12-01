#pragma once

#include "Engine/Engine.h"
#include "Core/Window.h"
#include "Core/Types.h"

#include "Render/Renderer.h"
#include "Render/SceneRenderer.h"
#include "Render/RenderDevice.h"
#include "Render/Swapchain.h"
#include "Editor/EditorUI/ImGuiRenderer.h"
#include "Editor/Rendering/GridRenderer.h"
#include "Editor/Gizmo/GizmoRenderer.h"
#include "Render/LineBatcher.h"
#include "Editor/Rendering/SceneDepthRenderer.h"
#include "Editor/Rendering/CascadeFloorRenderer.h"
#include "Render/SceneRenderOptions.h"
#include "Render/SceneViewTargets.h"
#include "Render/RenderGraph/RenderGraph.h"


#include "Editor/LevelEditor/LevelEditorTab.h"
#include "Editor/AssetEditor/EditorManager.h"
#include "Editor/OutputLog/OutputLogPanel.h"
#include "Editor/Details/DetailsPanel.h"
#include "Editor/Settings/EditorSettings.h"
#include "Editor/Viewports/ViewportsPanel.h"
#include "Editor/LevelViewportLayout.h"
#include "Editor/ContentDrawer/ContentDrawerPanel.h"
#include "Editor/MaterialEditor/MaterialEditorPanel.h"
#include "Editor/Sequence/SequencerPanel.h"
#include "Editor/UIEditor/UIEditor.h"
#include "Editor/KurisuEd/EditorUndo.h"

#include "Editor/Rendering/Outline.h"
#include "Editor/Rendering/OutLineRenderer.h"
#include "Editor/Outliner/OutlinerPanel.h"
#include "Editor/WorldSettings/WorldSettingsPanel.h"

#include "PlayInEditorDataTypes.h"
#include "Core/Misc/Optional.h"

#include "Text/TextRenderer.h"

#include "Editor/KurisuEd/GamePackager.h"

#include <Engine\GameViewportClient.h>

#include "UI/UIRenderer.h"
#include "UI/UIDrawList.h"

#include "EditorEngine.generated.h"

inline constexpr int32 InvalidViewIndex = -1;

UCLASS()
class UEditorEngine : public UEngine
{
	GENERATED_BODY()
public:
	FEngineConfig GetConfig() const override;
	bool Init() override;
	void Tick(float DeltaTime) override;
	void PreExit() override;
	bool SetGameMouseCapture(const UWorld* InWorld, bool bEnabled) override;

	// Active View의 입력과 Picking 결과만 Gizmo 및 선택 상태에 반영한다.
	void UpdateGizmoAndPicking();
	// PIE 게임 화면 위에 Settings > Debug Draw (PIE)에서 켠 디버그 표시를 그린다.
	void DrawPIEDebug(UWorld* World, const FMatrix& ViewProjection);
	// 위젯 에디터가 미리보기 텍스처를 그릴 때 쓴다. 초기화 전에는 nullptr이다.
	FUIRenderer* GetUIRenderer() const { return UIRenderer.get(); }
	void DeleteActor(AActor* Actor);
	void DeleteActors(const TArray<AActor*>& Actors);
	void DeleteComponent(UActorComponent* Component);

	void Undo();
	void Redo();
	bool CanUndo() const { return !IsPlaying() && UndoHistory.CanUndo(); }
	bool CanRedo() const { return !IsPlaying() && UndoHistory.CanRedo(); }
	const char* GetUndoDescription() const { return UndoHistory.GetUndoDescription(); }
	const char* GetRedoDescription() const { return UndoHistory.GetRedoDescription(); }
	FEditorUndoHistory& GetUndoHistory() { return UndoHistory; }
	UWorld* GetEditorWorld() const { return EditorWorld; }
	void SelectActorForUndo(AActor* Actor, UActorComponent* Component = nullptr);
	void SelectActorsForUndo(const TArray<AActor*>& Actors);
	void DeleteActorForUndo(AActor* Actor);
	void DeleteComponentForUndo(UActorComponent* Component);

	//Play 버튼을 눌렀을때 Play Session 실행을 요청한다.
	inline void RequestPlaySession() { bPlaySessionRequested = true; bSimulateRequested = false; }
	// UE의 Simulate 버튼: PIE 월드를 띄우되 게임 화면 대신 SIE로 바로 시작한다.
	inline void RequestSimulateSession() { bPlaySessionRequested = true; bSimulateRequested = true; }
	inline void RequestEndPlayMap() { bRequestEndPlayMapQueued = true; bIsPaused = false; }

	// 대기 중인 Play 요청이 있으면 PIE를 시작한다. Tick이 프레임 시작에 부른다.
	void StartQueuedPlaySessionRequest();
	//실제 PIE 를 실행
	void StartPlayInEditorSession(bool bSimulate = false);
	UWorld* CreatePIEWorldByDuplication(FWorldContext& PIEContext, UWorld* InEditorWorld);

	void OnActiveWorldChanged();

	void EndPlayMap();

	// PIE(게임을 조작)와 SIE(에디터처럼 둘러보고 선택)를 오간다. F8이 부른다.
	// UE의 UEditorEngine::ToggleBetweenPIEandSIE와 같은 자리다.
	void ToggleBetweenPIEandSIE();

	// 아래 셋은 에디터 전체가 공유하는 상태를 읽는 접근자다. 레벨 뷰포트 클라이언트가 그릴 때 쓴다.
	// UE도 선택과 설정은 에디터 전역이 갖고 뷰포트 클라이언트가 읽어 간다(GEditor->GetSelectedActors(),
	// GetDefault<ULevelEditorViewportSettings>()). 다만 이 세 함수의 이름은 UE에 없는, 이 엔진 고유의 이름이다.
	// 설정 패널이 아직 없으면 nullptr이다.
	const FEditorSettings* GetEditorSettings() const { return EditorSettings ? &EditorSettings->GetSettings() : nullptr; }
	// 지금 선택된 컴포넌트와 조작 모드를 가진 기즈모
	FGizmo* GetGizmo() const { return Gizmo.get(); }
	// 지금 선택된 메시의 외곽선
	FOutline* GetOutline() const { return Outline.get(); }
	// 레벨 에디터가 소유한 하단 드로어 패널
	FContentDrawerPanel* GetContentDrawerPanel() const { return ContentDrawerPanel; }
	FOutputLogPanel* GetOutputLogPanel() const { return OutputLogPanel; }
	const class UPathFollowingComponent* GetSelectedNavigationFollower(const UWorld* World) const;

	// 에디터 월드가 들어 있는 월드 컨텍스트. UE에서도 public이라 GEditor->GetEditorWorldContext().World()로 에디터 월드를 얻는다.
	FWorldContext& GetEditorWorldContext();

	bool IsPlaying() const { return PlayWorld != nullptr; }
	EPIEState GetPIEState() const
	{
		if (!PlayWorld) return EPIEState::Stopped;
		if (bIsPaused) return EPIEState::Paused;
		return IsSimulatingInEditor() ? EPIEState::Simulating : EPIEState::Playing;
	}

protected:
	void PreLoadMap(FWorldContext& Context) override;
	void PostLoadMap(FWorldContext& Context) override;

private:
	// 에디터 월드와 그 월드 컨텍스트를 만든다. UE의 UEditorEngine::InitEditor에 해당한다.
	void InitEditor();
	// 아래 다섯은 Init이 순서대로 부르는 UI 초기화 단계다. UE에서는 레벨 에디터 모듈과 Slate가 맡는 일이라
	// 대응하는 UE 함수가 없는, 이 엔진 고유의 이름이다.
	void InitLevelEditorTab();
	void InitImGui();
	void InitEditorRenderers();
	void InitPanels();
	void InitCommands();

	// View 하나를 그린다. UE의 UEditorEngine::UpdateSingleViewportClient에 해당한다.
	void UpdateSingleViewportClient(FEditorViewportClient* ViewClient, int32 ViewIndex);
	// PIE 게임 화면(또는 맵 전환 중이면 로딩 화면)을 게임 뷰포트 컬러 타깃에 그린다.
	void DrawPIEGameClient(FWorldContext& Context);
	// PIE View를 게임 카메라 상태와 동기화한다.
	void UpdatePIEViewCamera();
	void TickFreeCursorPIEInput(
		FGameViewportClient& GameViewport, APlayerController& PC, float DeltaTime);
	void TickPIEInput(float DeltaTime);

	// UE PIE 마우스 캡처: Viewport를 클릭(또는 PIE 시작)하면 커서를 숨기고 PIE 영역에 가둔 채
	// 매 프레임 중앙으로 되돌려 상대 이동량을 얻는다. Shift+F1 / 포커스 상실 / PIE 종료로 푼다.
	void BeginPIEMouseCapture();
	void EndPIEMouseCapture();
	// 캡처 영역(PIE View 또는 PIE 창 클라이언트)을 화면 좌표로 구한다
	bool GetPIECaptureScreenRect(int32& OutLeft, int32& OutTop, int32& OutRight, int32& OutBottom) const;
	// 커서를 영역에 가두고 중앙으로 옮긴다. 영역이 없으면 false
	bool RecenterPIEMouseCapture();

	// 별도 PIE 창(New Editor Window)을 만들고 정리한다.
	bool CreatePIEWindow();
	void DestroyPIEWindow();
	// 창 크기에 맞춰 Swapchain과 오프스크린 타깃을 다시 만든다. 그릴 수 없으면 false다.
	bool UpdatePIEWindowTargets();
	// PIE 창의 오프스크린 결과를 백버퍼로 복사한다. Present는 Tick의 끝에서 한다.
	void CopyPIEWindowToBackbuffer();
	bool IsPIEInWindow() const { return PIEWindow != nullptr; }



	FWorldContext* GetPIEWorldContext(int32 WorldPIEInstance = 0);
	UWorld* GetActiveWorld() const { return PlayWorld ? PlayWorld : EditorWorld; }

	// PIE 중이고 일시정지가 아닌 View는 Gizmo·Picking 등 에디터 상호작용을 하지 않는다.
	bool IsPlayingView(int32 ViewIndex) const { return PlayWorld && ViewIndex == PIEViewIndex && !bIsPaused && !IsSimulatingInEditor(); }
	bool IsSimulatingInEditor() const { return bIsSimulatingInEditor; }

	// FEngineLoop 소유. OnInit에서 받아 둔다.
	FWindow* MainWindow = nullptr;
	FSwapchain* MainWindowSC = nullptr;
	FRenderer* Renderer = nullptr;

	TUniquePtr<FEditorManager> EditorManager;

	TUniquePtr<FImGuiRenderer> ImGuiRenderer;
	TUniquePtr<FOutline> Outline;
	TUniquePtr<FUIRenderer> UIRenderer;
	TUniquePtr<FGizmo> Gizmo;


	FLevelEditorTab* LevelEditorTab = nullptr;
	FOutputLogPanel* OutputLogPanel = nullptr;

	FDetailsPanel* DetailsPanel = nullptr;
	TUniquePtr<FEditorSettingsManager> EditorSettings;
	FViewportsPanel* ViewportsPanel = nullptr;
	FSplitRatio ViewportSplitRatio{0.5f, 0.5f};
	ELayoutMode ViewportLayoutMode = ELayoutMode::QuadSplit;
	int32 SingleViewportIndex = 0;
	TArray<FEditorViewportClient*> AllViewportClients;
	FOutlinerPanel* OutlinerPanel = nullptr;
	FWorldSettingsPanel* WorldSettingsPanel = nullptr;
	class FLandscapeModePanel* LandscapeModePanel = nullptr;
	// Landscape 모드의 편집 대상: 선택한 랜드스케이프, 없으면 레벨의 첫 랜드스케이프 (PIE 중에는 없음)
	class ALandscapeProxy* ResolveLandscapeTarget() const;
	FContentDrawerPanel* ContentDrawerPanel = nullptr;
	FSequencerPanel* SequencerPanel = nullptr;
	TUniquePtr<FMaterialEditorPanel> MaterialEditorPanel;

	UWorld* EditorWorld = nullptr;
	UWorld* PlayWorld = nullptr;
	// PIE 시작 시점의 편집 View. PIE가 아니면 InvalidViewIndex다.
	int32 PIEViewIndex = -1;
	int32 PIEStartEditorViewIndex = -1;

	// Play 버튼이 다음 세션을 띄울 위치
	EPlayModeType PlayMode = EPlayModeType::InViewport;

	// New Editor Window(PIE) 모드에서만 존재한다. Swapchain이 창 핸들을 쓰므로 창보다 먼저 해제한다.
	TUniquePtr<FWindow> PIEWindow;
	TUniquePtr<FSwapchain> PIESwapchain;
	uint32 PIETargetWidth = 0;
	uint32 PIETargetHeight = 0;
	bool bPIEWindowRendered = false;

	FGamePackager Packager;

	FEditorCommand Save;
	FEditorCommand SaveAs;
	FEditorCommand NewScene;
	FEditorCommand OpenSceneCommand;  // OpenScene()과 이름이 겹치지 않게 Command를 붙인다

	FEditorCommand Play;
	FEditorCommand Simulate;
	FEditorCommand Eject;
	FEditorCommand Possess;
	FEditorCommand Pause;
	FEditorCommand Resume;
	FEditorCommand StepFrame;
	FEditorCommand Stop;

	bool bPlaySessionRequested = false;
	bool bSimulateRequested = false;
	bool bTogglePIESIERequested = false;
	bool bRequestEndPlayMapQueued = false;
	bool bStepRequested = false;
	bool bIsPaused = false;
	// PIE 중 SIE 상태인지. UE의 UEditorEngine::bIsSimulatingInEditor와 같다.
	// ToggleBetweenPIEandSIE가 바꾸고, PIE가 끝나거나 PIE 월드가 교체되면 false로 돌아간다.
	bool bIsSimulatingInEditor = false;

	void ResetSceneSelection();
	void ApplyMultiActorGizmoDelta();
	void FinishGizmoDragUndo();
	struct FClipboardActorEntry
	{
		TUniquePtr<AActor> Actor;
		int32 ParentIndex = INDEX_NONE;
	};
	void CopySelectedActor();
	void PasteActor();
	TArray<FClipboardActorEntry> ActorClipboard;

	struct FGizmoDragEntry
	{
		FName ActorName;
		FName CompName;
		FTransform StartTransform;
		FVector StartWorldLocation = FVector(0, 0, 0);
		FQuat StartWorldQuat = FQuat::Identity();
		bool bIsPrimary = false;
		bool bHasLightRadius = false;
		float StartLightRadius = 0.0f;
	};

	FEditorUndoHistory UndoHistory;
	bool bTrackingGizmoDrag = false;
	EGizmoMode GizmoDragMode = EGizmoMode::Location;
	FVector GizmoDragPrimaryStartWorldLoc = FVector(0, 0, 0);
	FQuat GizmoDragPrimaryStartWorldQuat = FQuat::Identity();
	FVector GizmoDragPrimaryStartScale = FVector(1, 1, 1);
	TArray<FGizmoDragEntry> GizmoDragEntries;

	void CreateNewScene();
	void OpenScene();
	// AddDynamic에 묶인 OpenScene()과 겹치지 않도록 이름을 따로 둔다.
	void OpenSceneFromPath(const FString& Path);
	void SaveCurrentScene();
	void SaveSceneAs();
	void QueueProjectThumbnail(bool bOnlyIfMissing = false);
	void SaveProjectThumbnail();
	FString PendingThumbnailScene;

	bool bGameMouseCaptured = false;
	bool bPIERawMouseCapture = false;
	// PIE 시작 / SIE → 게임 복귀 시 다음 입력 틱에서 자동 캡처 (UE bCaptureMouseOnLaunch)
	bool bPendingPIEMouseCapture = false;
	// 캡처 중 커서를 되돌려 놓는 화면 좌표
	int32 PIECaptureCenterX = 0;
	int32 PIECaptureCenterY = 0;

	// 에디터 뷰포트 카메라 조작 중 커서 캡처 (UE처럼 커서를 숨기고 뷰포트에 가둔 채 무한히 돌릴 수 있다).
	// 우클릭: 비행 시점, 좌클릭 드래그(빈 곳): 앞뒤 이동 + 좌우 회전
	enum class EViewportNavButton : uint8 { None, Left, Right };
	void BeginViewportNavCapture(int32 ViewIndex, EViewportNavButton Button, int32 AnchorX, int32 AnchorY);
	void EndViewportNavCapture();
	bool ClipCursorToView(int32 ViewIndex) const;
	int32 NavCaptureViewIndex = -1;
	EViewportNavButton NavCaptureButton = EViewportNavButton::None;
	int32 NavAnchorX = 0;   // 캡처 동안 커서를 매 프레임 되돌려 놓는 화면 좌표
	int32 NavAnchorY = 0;
	int32 LeftPressViewIndex = -1;  // 좌클릭이 눌린 뷰. 드래그가 문턱을 넘으면 캡처로 바뀐다.
	int32 LeftPressX = 0;
	int32 LeftPressY = 0;
};
