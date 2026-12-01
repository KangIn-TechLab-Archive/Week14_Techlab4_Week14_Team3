#include "EnginePCH.h"
#include "Editor/WorldSettings/WorldSettingsPanel.h"

#include "Engine/World.h"
#include "GameFramework/GameMode.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/GameHUD.h"
#include "UObject/UObjectHash.h"
#include "Editor/EditorUI/EditorStyle.h"
#include "Editor/NavigationEditor/NavigationEditorWidgets.h"
#include "Asset/AssetManager.h"

#include <algorithm>
#include <cfloat>
#include <cctype>
#include <cstdio>

namespace
{
	FString FormatClassDisplayName(const UClass* Class)
	{
		if (!Class)
		{
			return "None";
		}
		FString Name = Class->Name;
		if (Name.size() > 1 && (Name[0] == 'A' || Name[0] == 'U') && std::isupper(static_cast<unsigned char>(Name[1])))
		{
			Name.erase(0, 1);
		}
		return Name;
	}

	TArray<UClass*> GatherInstantiableClasses(UClass* BaseClass)
	{
		TArray<UClass*> Result;
		if (!BaseClass)
		{
			return Result;
		}
		if (BaseClass->Constructor)
		{
			Result.Add(BaseClass);
		}
		TArray<UClass*> Derived;
		GetDerivedClasses(BaseClass, Derived, true);
		for (UClass* Class : Derived)
		{
			if (Class && Class->Constructor && Result.Find(Class) == INDEX_NONE)
			{
				Result.Add(Class);
			}
		}
		std::sort(Result.begin(), Result.end(), [](const UClass* A, const UClass* B)
			{
				return FormatClassDisplayName(A) < FormatClassDisplayName(B);
			});
		return Result;
	}

	bool DrawClassOverrideCombo(const char* Id, UClass* BaseClass, const FString& OverrideName, UClass* EffectiveClass, UClass*& OutSelected, bool& bOutClearOverride)
	{
		OutSelected = nullptr;
		bOutClearOverride = false;

		const bool bHasOverride = !OverrideName.empty();
		const FString Preview = bHasOverride
			? FormatClassDisplayName(EffectiveClass)
			: ("None (" + FormatClassDisplayName(EffectiveClass) + ")");

		ImGui::SetNextItemWidth(-FLT_MIN);
		if (!ImGui::BeginCombo(Id, Preview.c_str()))
		{
			return false;
		}

		bool bChanged = false;
		const FString ClearLabel = "None (Use GameMode Default: " + FormatClassDisplayName(EffectiveClass) + ")";
		if (ImGui::Selectable(ClearLabel.c_str(), !bHasOverride))
		{
			bOutClearOverride = true;
			bChanged = true;
		}

		const TArray<UClass*> Candidates = GatherInstantiableClasses(BaseClass);
		for (UClass* Candidate : Candidates)
		{
			const bool bSelected = bHasOverride && Candidate && Candidate->Name == OverrideName;
			const FString Label = FormatClassDisplayName(Candidate);
			ImGui::PushID(Candidate);
			if (ImGui::Selectable(Label.c_str(), bSelected))
			{
				OutSelected = Candidate;
				bChanged = true;
			}
			if (ImGui::IsItemHovered())
			{
				ImGui::SetTooltip("%s", Candidate->Name.c_str());
			}
			if (bSelected)
			{
				ImGui::SetItemDefaultFocus();
			}
			ImGui::PopID();
		}

		ImGui::EndCombo();
		return bChanged;
	}
}

bool FWorldSettingsPanel::Init()
{
	return true;
}

void FWorldSettingsPanel::SetWorld(UWorld* InWorld)
{
	if (World != InWorld)
	{
		World = InWorld;
		SelectedPreset = {};
		DraftRevision = 0;
	}
}

void FWorldSettingsPanel::DrawNavigationSettings()
{
	auto& Navigation = World->GetNavigationSystem();
	DrawNavigationAreas();
	const auto& Settings = Navigation.GetSettings();
	const auto* Default = Navigation.FindPreset(Settings.DefaultPresetId);
	if (ImGui::BeginCombo("Default Agent", Default ? Default->Name.c_str() : "None"))
	{
		if (ImGui::Selectable("None", !Default))
			Navigation.SetDefaultPreset({});
		for (const auto& Preset : Settings.Presets)
		{
			ImGui::PushID(Preset.Id.ToString().c_str());
			if (ImGui::Selectable(Preset.Name.c_str(), Preset.Id == Settings.DefaultPresetId))
				Navigation.SetDefaultPreset(Preset.Id);
			ImGui::PopID();
		}
		ImGui::EndCombo();
	}

	if (!Navigation.FindPreset(SelectedPreset))
		SelectedPreset = Default ? Default->Id : (Settings.Presets.IsEmpty() ? FGuid{} : Settings.Presets[0].Id);
	if (ImGui::Button("Add"))
		SelectedPreset = Navigation.AddPreset(*World);
	ImGui::SameLine();
	ImGui::BeginDisabled(!SelectedPreset.IsValid());
	if (ImGui::Button("Duplicate"))
		SelectedPreset = Navigation.AddPreset(*World, SelectedPreset);
	ImGui::SameLine();
	if (ImGui::Button("Delete"))
	{
		Navigation.RemovePreset(*World, SelectedPreset);
		SelectedPreset = {};
	}
	ImGui::EndDisabled();
	ImGui::SameLine();
	if (ImGui::Button("Build All"))
		Navigation.BuildNavigation(*World, bCaptureBuildDebug, SelectedPreset);
	ImGui::SameLine();
	const auto* BuildPreset = Navigation.FindPreset(SelectedPreset);
	ImGui::BeginDisabled(!BuildPreset || !BuildPreset->bEnabled);
	if (ImGui::Button("Build Selected"))
		Navigation.BuildNavigationForPreset(*World, SelectedPreset, bCaptureBuildDebug);
	ImGui::EndDisabled();
	ImGui::Checkbox("Capture Build Debug", &bCaptureBuildDebug);

	if (ImGui::BeginTable("NavigationPresets", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH))
	{
		ImGui::TableSetupColumn("Name");
		ImGui::TableSetupColumn("Enabled");
		ImGui::TableSetupColumn("Color");
		ImGui::TableSetupColumn("Status");
		ImGui::TableHeadersRow();
		for (const auto& Preset : Settings.Presets)
		{
			ImGui::PushID(Preset.Id.ToString().c_str());
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			if (ImGui::Selectable(Preset.Name.c_str(), Preset.Id == SelectedPreset))
				SelectedPreset = Preset.Id;
			ImGui::TableNextColumn();
			ImGui::TextUnformatted(Preset.bEnabled ? "Yes" : "No");
			ImGui::TableNextColumn();
			const auto& Color = Preset.DebugColor;
			ImGui::ColorButton("##Color", ImVec4(Color.X, Color.Y, Color.Z, Color.W), ImGuiColorEditFlags_NoTooltip);
			ImGui::TableNextColumn();
			switch (Navigation.GetBuildState(Preset.Id))
			{
			case ENavBuildState::Ready: ImGui::Text("Ready (%d tiles)", Navigation.GetTileCount(Preset.Id)); break;
			case ENavBuildState::NeedsRebuild: ImGui::TextUnformatted("Needs Rebuild"); break;
			case ENavBuildState::Failed: ImGui::TextUnformatted("Build Failed"); break;
			case ENavBuildState::Disabled: ImGui::TextUnformatted("Disabled"); break;
			}
			ImGui::PopID();
		}
		ImGui::EndTable();
	}

	const auto* Preset = Navigation.FindPreset(SelectedPreset);
	if (!Preset)
		return;
	if (DraftPreset.Id != SelectedPreset || DraftRevision != Navigation.GetRegistryRevision())
	{
		DraftPreset = *Preset;
		DraftRevision = Navigation.GetRegistryRevision();
		std::snprintf(DraftName, sizeof(DraftName), "%s", Preset->Name.c_str());
		bPresetEditRejected = false;
	}
	ImGui::Separator();
	ImGui::InputText("Name", DraftName, sizeof(DraftName));
	ImGui::Checkbox("Enabled", &DraftPreset.bEnabled);
	ImGui::ColorEdit4("Debug Color", &DraftPreset.DebugColor.X);
	NavigationEditorWidgets::DrawFilterPicker("Default Query Filter", DraftPreset.DefaultQueryFilter);
	ImGui::DragFloat("Radius (m)", &DraftPreset.Agent.AgentRadius, 0.01f);
	ImGui::DragFloat("Height (m)", &DraftPreset.Agent.AgentHeight, 0.01f);
	ImGui::DragFloat("Max Step (m)", &DraftPreset.Agent.MaxStepHeight, 0.01f);
	ImGui::DragFloat("Max Slope (deg)", &DraftPreset.Agent.WalkbleFloorAngle, 0.5f);
	if (ImGui::TreeNode("Advanced Build Settings"))
	{
		ImGui::DragFloat("Cell Size (m)", &DraftPreset.Settings.CellSize, 0.005f, 0.0f, 0.0f, "%.3f");
		ImGui::DragFloat("Cell Height (m)", &DraftPreset.Settings.CellHeight, 0.005f, 0.0f, 0.0f, "%.3f");
		ImGui::DragInt("Tile Size (cells)", &DraftPreset.Settings.TileSizeCells);
		ImGui::TreePop();
	}
	if (ImGui::Button("Apply Preset"))
	{
		DraftPreset.Name = DraftName;
		bPresetEditRejected = !Navigation.UpdatePreset(*World, DraftPreset);
	}
	if (bPresetEditRejected)
		ImGui::TextWrapped("Enter a unique name and dimensions that fit the selected voxel sizes.");
	if (ImGui::SmallButton("Copy Preset GUID"))
		ImGui::SetClipboardText(Preset->Id.ToString().c_str());
}

void FWorldSettingsPanel::DrawNavigationAreas()
{
	if (!ImGui::TreeNode("Areas"))
		return;
	ImGui::TextDisabled("Project-wide navigation areas");
	const auto& Catalog = UAssetManager::GetNavigationQueryCatalog();
	const auto* Areas = Catalog.GetAreas();
	const auto ResetDraft = [&]
	{
		AreaDraft.Reset();
		if (Areas)
			for (const auto& Area : Areas->GetDefinitions())
				if (Area)
					AreaDraft.Add(*Area);
		AreaDraftRevision = Catalog.GetRevision();
		bAreaDraftDirty = false;
		AreaError.clear();
	};
	if (!bAreaDraftDirty && AreaDraftRevision != Catalog.GetRevision())
		ResetDraft();

	int32 NextId = 1;
	for (const auto& Area : AreaDraft)
		NextId = (std::max)(NextId, Area.Id + 1);
	ImGui::BeginDisabled(!Areas || NextId > Navigation::MaxCustomAreaId);
	if (ImGui::Button("Add Area"))
	{
		auto& Area = AreaDraft.AddDefaulted_GetRef();
		Area.Id = NextId;
		Area.Name = std::format("Area {}", NextId);
		bAreaDraftDirty = true;
	}
	ImGui::EndDisabled();
	ImGui::SameLine();
	ImGui::BeginDisabled(!bAreaDraftDirty);
	if (ImGui::Button("Apply Areas") && Navigation::FNavAreaRegistry::SaveForProject(AreaDraft, AreaError))
	{
		if (UAssetManager::ReloadNavigationQueryAssets(AreaError))
		{
			ResetDraft();
			World->GetNavigationSystem().RefreshBakeInputs(*World);
		}
		else
		{
			AreaError = "Settings were saved. Could not reload: " + AreaError;
		}
	}
	ImGui::SameLine();
	if (ImGui::Button("Revert Area Changes"))
		ResetDraft();
	ImGui::EndDisabled();
	if (!Areas)
		ImGui::TextWrapped("Navigation area settings are unavailable. See the Output Log.");
	if (!AreaError.empty())
		ImGui::TextWrapped("%s", AreaError.c_str());

	if (ImGui::BeginTable("AreaDefinitions", 6, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH))
	{
		ImGui::TableSetupColumn("ID", ImGuiTableColumnFlags_WidthFixed);
		ImGui::TableSetupColumn("Name");
		ImGui::TableSetupColumn("Default Cost");
		ImGui::TableSetupColumn("Color");
		ImGui::TableSetupColumn("Bake Excluded");
		ImGui::TableSetupColumn("Status");
		ImGui::TableHeadersRow();
		for (auto& Area : AreaDraft)
		{
			ImGui::PushID(Area.Id);
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			ImGui::Text("%d", Area.Id);
			ImGui::TableNextColumn();
			ImGui::BeginDisabled(Area.bRetired);
			char Name[256]{};
			std::snprintf(Name, sizeof(Name), "%s", Area.Name.c_str());
			ImGui::SetNextItemWidth(-FLT_MIN);
			if (ImGui::InputText("##Name", Name, sizeof(Name)))
			{
				Area.Name = Name;
				bAreaDraftDirty = true;
			}
			ImGui::TableNextColumn();
			ImGui::SetNextItemWidth(-FLT_MIN);
			bAreaDraftDirty |= ImGui::DragFloat("##Cost", &Area.DefaultTravelCost, 0.05f, 1.0f, FLT_MAX, "%.2f",
				ImGuiSliderFlags_AlwaysClamp);
			ImGui::TableNextColumn();
			bAreaDraftDirty |= ImGui::ColorEdit4("##Color", Area.DebugColor.V, ImGuiColorEditFlags_NoInputs);
			ImGui::TableNextColumn();
			ImGui::BeginDisabled(Area.Id == Navigation::DefaultAreaId);
			bAreaDraftDirty |= ImGui::Checkbox("##BakeExcluded", &Area.bBakeExcluded);
			ImGui::EndDisabled();
			ImGui::EndDisabled();
			ImGui::TableNextColumn();
			if (Area.bRetired)
				ImGui::TextDisabled("Retired");
			else if (Area.Id != Navigation::DefaultAreaId && ImGui::SmallButton("Retire"))
			{
				Area.bRetired = true;
				bAreaDraftDirty = true;
			}
			ImGui::PopID();
		}
		ImGui::EndTable();
	}
	ImGui::TreePop();
}

void FWorldSettingsPanel::Tick(float /*DeltaTime*/)
{
}

void FWorldSettingsPanel::OnRender()
{
	if (!ImGui::Begin("World Settings", GetOpenFlag()))
	{
		bFocused = false;
		ImGui::End();
		return;
	}
	bFocused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);

	if (!World)
	{
		ImGui::TextDisabled("No active world.");
		ImGui::End();
		return;
	}

	const bool bIsGameWorld = World->IsGameWorld();
	ImGui::BeginDisabled(bIsGameWorld);

	if (ImGui::CollapsingHeader("Game Mode", ImGuiTreeNodeFlags_DefaultOpen))
	{
		if (ImGui::BeginTable("##WorldGameModeTable", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_PadOuterX))
		{
			ImGui::TableSetupColumn("Label", ImGuiTableColumnFlags_WidthStretch, 0.42f);
			ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch, 0.58f);

			ImGui::TableNextRow();
			ImGui::TableSetColumnIndex(0);
			ImGui::AlignTextToFramePadding();
			ImGui::TextUnformatted("GameMode Override");
			ImGui::TableSetColumnIndex(1);

			UClass* SelectedMode = nullptr;
			bool bClearMode = false;
			if (DrawClassOverrideCombo("##GameModeOverride", AGameMode::StaticClass(),
				World->GetGameModeClassName(), World->GetGameModeClass(), SelectedMode, bClearMode))
			{
				World->SetGameModeClass(bClearMode ? nullptr : SelectedMode);
			}

			ImGui::TableNextRow();
			ImGui::TableSetColumnIndex(0);
			ImGui::AlignTextToFramePadding();
			ImGui::TextUnformatted("Default Pawn Class");
			ImGui::TableSetColumnIndex(1);

			UClass* SelectedPawn = nullptr;
			bool bClearPawn = false;
			if (DrawClassOverrideCombo("##DefaultPawnOverride", APawn::StaticClass(),
				World->GetPlayerPawnClassName(), World->GetDefaultPawnClass(), SelectedPawn, bClearPawn))
			{
				World->SetPlayerPawnClass(bClearPawn ? nullptr : SelectedPawn);
			}

			ImGui::TableNextRow();
			ImGui::TableSetColumnIndex(0);
			ImGui::AlignTextToFramePadding();
			ImGui::TextUnformatted("Player Controller Class");
			ImGui::TableSetColumnIndex(1);

			UClass* SelectedPC = nullptr;
			bool bClearPC = false;
			if (DrawClassOverrideCombo("##PlayerControllerOverride", APlayerController::StaticClass(),
				World->GetPlayerControllerClassName(), World->GetPlayerControllerClass(), SelectedPC, bClearPC))
			{
				World->SetPlayerControllerClass(bClearPC ? nullptr : SelectedPC);
			}

			ImGui::TableNextRow();
			ImGui::TableSetColumnIndex(0);
			ImGui::AlignTextToFramePadding();
			ImGui::TextUnformatted("HUD Class");
			ImGui::TableSetColumnIndex(1);

			UClass* SelectedHUD = nullptr;
			bool bClearHUD = false;
			if (DrawClassOverrideCombo("##HUDOverride", AGameHUD::StaticClass(),
				World->GetHUDClassName(), World->GetHUDClass(), SelectedHUD, bClearHUD))
			{
				World->SetHUDClass(bClearHUD ? nullptr : SelectedHUD);
			}

			ImGui::EndTable();
		}
	}

	if (ImGui::CollapsingHeader("World", ImGuiTreeNodeFlags_DefaultOpen))
	{
		if (ImGui::BeginTable("##WorldTimeTable", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_PadOuterX))
		{
			ImGui::TableSetupColumn("Label", ImGuiTableColumnFlags_WidthStretch, 0.42f);
			ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch, 0.58f);

			ImGui::TableNextRow();
			ImGui::TableSetColumnIndex(0);
			ImGui::AlignTextToFramePadding();
			ImGui::TextUnformatted("Global Time Dilation");
			ImGui::TableSetColumnIndex(1);
			float GlobalDilation = World->GetGlobalTimeDilation();
			const float ResetWidth = EditorStyle::Scale(48.0f);
			const float InputWidth = (std::max)(EditorStyle::Scale(40.0f),
				ImGui::GetContentRegionAvail().x - ResetWidth - ImGui::GetStyle().ItemSpacing.x);
			ImGui::SetNextItemWidth(InputWidth);
			if (ImGui::DragFloat("##GlobalTimeDilation", &GlobalDilation, 0.01f, 0.0001f, 20.0f, "%.3f"))
			{
				World->SetGlobalTimeDilation(GlobalDilation);
			}
			ImGui::SameLine();
			if (ImGui::Button("Reset", ImVec2(ResetWidth, 0.0f)))
			{
				World->SetGlobalTimeDilation(1.0f);
			}

			ImGui::TableNextRow();
			ImGui::TableSetColumnIndex(0);
			ImGui::AlignTextToFramePadding();
			ImGui::TextUnformatted("Cinematic Time Dilation");
			ImGui::TableSetColumnIndex(1);
			float CinematicDilation = World->GetCinematicTimeDilation();
			ImGui::SetNextItemWidth(-FLT_MIN);
			if (ImGui::DragFloat("##CinematicTimeDilation", &CinematicDilation, 0.01f, 0.0001f, 20.0f, "%.3f"))
			{
				World->SetCinematicTimeDilation(FMath::Clamp(CinematicDilation, 0.0001f, 20.0f));
			}

			ImGui::TableNextRow();
			ImGui::TableSetColumnIndex(0);
			ImGui::AlignTextToFramePadding();
			ImGui::TextUnformatted("Effective Time Dilation");
			ImGui::TableSetColumnIndex(1);
			ImGui::AlignTextToFramePadding();
			ImGui::Text("%.3f", World->GetEffectiveTimeDilation());

			ImGui::EndTable();
		}
	}

	if (ImGui::CollapsingHeader("Navigation"))
		DrawNavigationSettings();

	ImGui::EndDisabled();

	ImGui::Spacing();
	if (bIsGameWorld)
	{
		ImGui::TextDisabled("World Settings are read-only during Play In Editor.");
	}
	else
	{
		ImGui::TextDisabled("World Settings are saved with the current scene (Ctrl+S).");
	}

	ImGui::End();
}
