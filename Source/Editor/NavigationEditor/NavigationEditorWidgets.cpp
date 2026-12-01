#include "EnginePCH.h"
#include "Editor/NavigationEditor/NavigationEditorWidgets.h"

#include "Asset/AssetManager.h"

#include <imgui.h>
#include <format>

bool NavigationEditorWidgets::DrawAreaPicker(const char* Label, int32& AreaId)
{
	const auto* Areas = UAssetManager::GetNavigationQueryCatalog().GetAreas();
	const auto* Current = Areas ? Areas->Find(AreaId) : nullptr;
	const FString Preview = Current ? std::format("{} ({})", Current->Name, AreaId)
		: std::format("Missing Area ({})", AreaId);
	bool bChanged = false;
	ImGui::BeginDisabled(!Areas);
	if (ImGui::BeginCombo(Label, Preview.c_str()))
	{
		for (const auto& Area : Areas->GetDefinitions())
		{
			if (!Area || Area->bRetired)
				continue;
			ImGui::PushID(Area->Id);
			const FString Item = std::format("{} ({})", Area->Name, Area->Id);
			if (ImGui::Selectable(Item.c_str(), Area->Id == AreaId) && Area->Id != AreaId)
			{
				AreaId = Area->Id;
				bChanged = true;
			}
			ImGui::PopID();
		}
		ImGui::EndCombo();
	}
	ImGui::EndDisabled();
	return bChanged;
}

bool NavigationEditorWidgets::DrawFilterPicker(const char* Label, FNavQueryFilterReference& Filter)
{
	const auto& Catalog = UAssetManager::GetNavigationQueryCatalog();
	FString Error;
	const auto* Current = Filter.IsEmpty() ? nullptr : Catalog.Resolve(Filter, Error);
	const FString Preview = Filter.IsEmpty() ? "Inherit" : Current
		? Current->Reference.AssetPath : "Missing or invalid filter";
	bool bChanged = false;
	if (ImGui::BeginCombo(Label, Preview.c_str()))
	{
		if (ImGui::Selectable("Inherit", Filter.IsEmpty()) && !Filter.IsEmpty())
		{
			Filter = {};
			bChanged = true;
		}
		for (const auto& Entry : Catalog.GetEntries())
		{
			FString EntryError;
			const bool bAvailable = Catalog.Resolve(Entry.Reference, EntryError) == &Entry;
			ImGui::BeginDisabled(!bAvailable);
			if (ImGui::Selectable(Entry.Reference.AssetPath.c_str(), Current == &Entry) &&
				Filter != Entry.Reference)
			{
				Filter = Entry.Reference;
				bChanged = true;
			}
			ImGui::EndDisabled();
		}
		ImGui::EndCombo();
	}
	if (!Error.empty())
		ImGui::TextWrapped("%s", Error.c_str());
	return bChanged;
}
