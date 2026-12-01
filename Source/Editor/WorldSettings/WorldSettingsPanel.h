#pragma once

#include "Editor/EditorUI/EditorPanel.h"
#include "Navigation/NavAgentPreset.h"

class UWorld;

class FWorldSettingsPanel : public IEditorPanel
{
public:
	FWorldSettingsPanel() = default;
	~FWorldSettingsPanel() = default;

	bool Init() override;
	void Tick(float DeltaTime) override;
	void OnRender() override;
	const char* GetPanelName() const override { return "World Settings"; }
	bool IsFocused() const override { return bFocused; }

	void SetWorld(UWorld* InWorld);
	FGuid GetSelectedNavPreset() const { return SelectedPreset; }

private:
	void DrawNavigationSettings();
	void DrawNavigationAreas();

	UWorld* World = nullptr;
	bool bFocused = false;
	bool bCaptureBuildDebug = false;
	bool bPresetEditRejected = false;
	FGuid SelectedPreset;
	FNavAgentPreset DraftPreset;
	uint64 DraftRevision = 0;
	char DraftName[256]{};
	TArray<Navigation::FNavAreaDefinition> AreaDraft;
	uint64 AreaDraftRevision = 0;
	bool bAreaDraftDirty = false;
	FString AreaError;
};
