#include "EnginePCH.h"
#include "Editor/NavigationEditor/NavQueryFilterEditor.h"

#include "Asset/AssetManager.h"
#include "Asset/AssetUtils.h"
#include "Core/Misc/Paths.h"
#include "Editor/AssetEditor/AssetEditorTab.h"

#include <imgui.h>
#include <algorithm>
#include <array>
#include <cfloat>
#include <utility>

namespace
{
	class FNavQueryFilterEditorTab : public FAssetEditorTab
	{
	public:
		explicit FNavQueryFilterEditorTab(FNavQueryFilterEditor& InEditor)
			: FAssetEditorTab(InEditor), Editor(InEditor) {}

		void OnRender(bool bActive) override
		{
			if (bActive)
				Editor.DrawContents();
		}

		void DrawMenuBar() override
		{
			if (ImGui::BeginMenu("File"))
			{
				if (ImGui::MenuItem("Save"))
					Editor.Save();
				if (ImGui::MenuItem("Close Editor"))
					Editor.Close();
				ImGui::EndMenu();
			}
		}

	private:
		FNavQueryFilterEditor& Editor;
	};
}

FNavQueryFilterEditor::FNavQueryFilterEditor(
	UEditorEngine& Engine, FEditorManager& Manager, const FNavQueryFilterEntry& Asset)
	: FAssetEditor(Engine, Manager, Asset.Reference.AssetPath), Draft(Asset),
	  DocumentKey(MakeDocumentKey(Asset.Reference.AssetId))
{
}

FString FNavQueryFilterEditor::MakeDocumentKey(const FString& AssetId)
{
	return "NavQueryFilter:" + AssetId;
}

TUniquePtr<IEditorTab> FNavQueryFilterEditor::CreateTab()
{
	return MakeUnique<FNavQueryFilterEditorTab>(*this);
}

void FNavQueryFilterEditor::Tick(float)
{
	const auto& Catalog = UAssetManager::GetNavigationQueryCatalog();
	if (SeenRevision == Catalog.GetRevision())
		return;
	SeenRevision = Catalog.GetRevision();
	const auto* Asset = Catalog.FindUniqueById(Draft.Reference.AssetId);
	bAvailable = Asset != nullptr;
	if (Asset)
	{
		SetAssetPath(Asset->Reference.AssetPath);
		if (!bDirty)
			Draft = *Asset;
	}
}

bool FNavQueryFilterEditor::Save()
{
	if (!UAssetManager::ReloadNavigationQueryAssets(Message))
		return false;
	const auto& Catalog = UAssetManager::GetNavigationQueryCatalog();
	const auto* AreaDefinitions = Catalog.GetAreas();
	const auto* Target = Catalog.FindUniqueById(Draft.Reference.AssetId);
	if (!Target || !AreaDefinitions)
	{
		Message = "The filter is missing or its AssetId is ambiguous.";
		return false;
	}
	const FString File = FAssetUtils::ResolveAssetFilePath(Target->Reference.AssetPath);
	if (File.empty())
	{
		Message = "Could not resolve the filter file.";
		return false;
	}
	if (!NavQueryFilterFile::Write(FPaths::FromUtf8(File), Draft, *AreaDefinitions, true, Message))
		return false;

	Draft.Reference = Target->Reference;
	Draft.Error.clear();
	bDirty = false;
	if (!UAssetManager::ReloadNavigationQueryAssets(Message))
	{
		Message = "The filter was saved. Could not reload: " + Message;
		return false;
	}
	Tick(0.0f);
	return true;
}

bool FNavQueryFilterEditor::ConfirmClose()
{
	if (!bDirty)
		return true;
	const int Choice = MessageBoxW(GetActiveWindow(),
		L"Save changes to this navigation query filter before closing?",
		L"Unsaved Navigation Query Filter", MB_YESNOCANCEL | MB_ICONQUESTION);
	if (Choice == IDYES)
		return Save();
	if (Choice != IDNO)
		return false;
	bDirty = false;
	return true;
}

void FNavQueryFilterEditor::DrawContents()
{
	const auto* Areas = UAssetManager::GetNavigationQueryCatalog().GetAreas();
	ImGui::BeginDisabled(!bAvailable || !Areas || (!bDirty && Draft.Error.empty()));
	if (ImGui::Button("Save"))
		Save();
	ImGui::EndDisabled();
	if (!Message.empty())
		ImGui::TextWrapped("%s", Message.c_str());
	if (!bAvailable || !Areas)
	{
		ImGui::TextWrapped("The filter is missing, its AssetId is ambiguous, or Area settings are unavailable.");
		return;
	}
	if (!Draft.Error.empty())
		ImGui::TextWrapped("%s", Draft.Error.c_str());

	std::array<bool, Navigation::AreaSlotCount> Seen{};
	TArray<FNavAreaFilterRule> ValidRows;
	for (const auto& Rule : Draft.Rules)
	{
		if (Areas->Find(Rule.AreaId) && !Seen[Rule.AreaId])
		{
			Seen[Rule.AreaId] = true;
			ValidRows.Add(Rule);
		}
	}
	if (ValidRows.Num() != Draft.Rules.Num())
	{
		ImGui::TextWrapped("Some rules reference missing, retired, or duplicate Areas.");
		if (ImGui::Button("Remove Invalid Rules"))
		{
			Draft.Rules = std::move(ValidRows);
			bDirty = true;
		}
	}

	if (!ImGui::BeginTable("FilterAreas", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH))
		return;
	ImGui::TableSetupColumn("Area");
	ImGui::TableSetupColumn("Default Cost");
	ImGui::TableSetupColumn("Override Cost");
	ImGui::TableSetupColumn("Travel Cost");
	ImGui::TableSetupColumn("Excluded");
	ImGui::TableHeadersRow();
	for (const auto& Area : Areas->GetDefinitions())
	{
		if (!Area || Area->bRetired)
			continue;
		const auto Existing = std::find_if(Draft.Rules.begin(), Draft.Rules.end(),
			[&](const auto& Rule) { return Rule.AreaId == Area->Id; });
		FNavAreaFilterRule Rule;
		Rule.AreaId = Area->Id;
		Rule.TravelCost = Area->DefaultTravelCost;
		if (Existing != Draft.Rules.end())
			Rule = *Existing;

		ImGui::PushID(Area->Id);
		ImGui::TableNextRow();
		ImGui::TableNextColumn();
		ImGui::Text("%s (%d)", Area->Name.c_str(), Area->Id);
		ImGui::TableNextColumn();
		ImGui::Text("%.2f", Area->DefaultTravelCost);
		ImGui::TableNextColumn();
		bool bChanged = ImGui::Checkbox("##Override", &Rule.bOverrideTravelCost);
		ImGui::TableNextColumn();
		ImGui::BeginDisabled(!Rule.bOverrideTravelCost);
		ImGui::SetNextItemWidth(-FLT_MIN);
		float DisplayCost = Rule.bOverrideTravelCost ? Rule.TravelCost : Area->DefaultTravelCost;
		if (ImGui::DragFloat("##Cost", &DisplayCost, 0.05f, 1.0f, FLT_MAX, "%.2f", ImGuiSliderFlags_AlwaysClamp))
		{
			Rule.TravelCost = DisplayCost;
			bChanged = true;
		}
		ImGui::EndDisabled();
		ImGui::TableNextColumn();
		bChanged |= ImGui::Checkbox("##Excluded", &Rule.bExcluded);
		if (bChanged)
		{
			if (Existing == Draft.Rules.end())
				Draft.Rules.Add(Rule);
			else
				*Existing = Rule;
			bDirty = true;
		}
		ImGui::PopID();
	}
	ImGui::EndTable();
}
