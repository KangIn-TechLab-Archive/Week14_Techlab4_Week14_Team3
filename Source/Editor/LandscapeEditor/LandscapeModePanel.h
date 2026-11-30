#pragma once

#include "Editor/EditorUI/EditorPanel.h"
#include <functional>

class AActor;
class ALandscapeProxy;
class ULandscapeLayerInfoObject;

// UE Landscape 모드 패널 (메인 툴바에서 Landscape Mode를 고르면 뷰포트 왼쪽에 열린다).
// Manage / Sculpt / Paint 버튼, 탭의 도구 아이콘, Tool·Brush Settings, Target Layers.
// 편집 대상은 엔진이 매 프레임 정해 준다 (선택한 랜드스케이프, 없으면 레벨의 첫 랜드스케이프).
class FLandscapeModePanel : public IEditorPanel
{
public:
	bool Init() override;
	// 패널 열림 ↔ 편집기 모드를 맞춘다 (툴바·단축키로 모드가 바뀌면 열고 닫고, 탭의 X나 Window 메뉴로 여닫으면 모드를 바꾼다)
	void Tick(float DeltaTime) override;
	void OnRender() override;
	const char* GetPanelName() const override { return "Landscape"; }
	bool IsFocused() const override { return bFocused; }

	// 편집 대상을 정하는 함수 (엔진이 넘긴다). 씬을 바꾸면 액터가 사라지므로 매 프레임 다시 묻는다
	void SetTargetResolver(std::function<ALandscapeProxy*()> InResolver) { TargetResolver = std::move(InResolver); }
	ALandscapeProxy* GetTargetLandscape() const { return TargetLandscape; }
	// 하이트맵을 임포트하면 컴포넌트가 모두 새로 만들어진다 → 엔진이 선택·기즈모를 루트로 다시 잡는다
	void SetOnHeightmapImported(std::function<void(ALandscapeProxy*)> InCallback) { OnHeightmapImported = std::move(InCallback); }
	// 액터가 지워지면 그 액터를 가리키는 대기 작업을 버린다
	void OnActorDestroyed(AActor* Actor);

private:
	void InitDockLayout();
	void DrawContents(ALandscapeProxy* Landscape);
	void DrawTabSelector();
	void DrawToolGrid();
	void DrawToolSettings();
	void DrawBrushSettings();
	void DrawManageTab(ALandscapeProxy* Landscape);
	void DrawPaintTab(ALandscapeProxy* Landscape);
	void DrawSplatSlot(ALandscapeProxy* Landscape);
	void DrawTargetLayers(ALandscapeProxy* Landscape);
	void DrawNewLandscape(ALandscapeProxy* Landscape);
	void DrawExport(ALandscapeProxy* Landscape);
	void ProcessPendingManageAction();

	// 그리는 도중에 컴포넌트를 부수지 않도록, 버튼·드롭은 기록만 하고 창을 닫은 뒤 처리한다
	void ProcessPendingHeightmapImport();
	void ProcessPendingSplatMap();
	void ProcessPendingLayers();
	void ProcessPendingLayerAction();
	bool IsCurrentTarget(const ALandscapeProxy* Landscape) const { return Landscape && Landscape == TargetLandscape; }

	ALandscapeProxy* TargetLandscape = nullptr;
	std::function<ALandscapeProxy*()> TargetResolver;
	std::function<void(ALandscapeProxy*)> OnHeightmapImported;
	bool bFocused = false;
	bool bWasOpen = false;
	bool bFocusNextFrame = false;
	bool bDockInitialized = false;

	ALandscapeProxy* PendingHeightmapLandscape = nullptr;
	FString PendingHeightmapPath;
	FString HeightmapImportMessage;
	bool bHeightmapImportError = false;

	ALandscapeProxy* PendingSplatLandscape = nullptr;
	FString PendingSplatPath;

	ALandscapeProxy* PendingLayerLandscape = nullptr;
	int32 PendingLayerIndex = -1; // TargetLayers.Num()이면 추가, 경로가 비면 삭제
	FString PendingLayerPath;
	ALandscapeProxy* PendingLayerRebuildLandscape = nullptr;

	enum class ELayerAction : uint8 { None, Bake, Fill, Import };
	ALandscapeProxy* PendingLayerActionLandscape = nullptr;
	ELayerAction PendingLayerAction = ELayerAction::None;
	ULandscapeLayerInfoObject* PendingLayerActionInfo = nullptr;
	FString PendingLayerActionPath;
	FString LayerActionMessage;
	bool bLayerActionError = false;

	enum class EManageAction : uint8 { None, CreateFlat, ExportHeightmap, ExportLayers };
	ALandscapeProxy* PendingManageLandscape = nullptr;
	EManageAction PendingManageAction = EManageAction::None;
	int NewComponentSizeIndex = 3; // 7, 15, 31, 63, 127, 255 중 63
	int NewComponentsX = 8;
	int NewComponentsY = 8;
	FString ManageMessage;
	bool bManageError = false;
};
