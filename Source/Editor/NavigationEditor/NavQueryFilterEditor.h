#pragma once

#include "Editor/AssetEditor/AssetEditor.h"
#include "Navigation/NavQueryFilterAsset.h"

class FEditorManager;
class IEditorTab;
class UEditorEngine;

class FNavQueryFilterEditor : public FAssetEditor
{
public:
	FNavQueryFilterEditor(UEditorEngine& Engine, FEditorManager& Manager, const FNavQueryFilterEntry& Asset);

	const char* GetEditorTypeName() const override { return "Navigation Query Filter"; }
	const FString& GetDocumentKey() const override { return DocumentKey; }
	bool IsDirty() const override { return bDirty; }
	bool ConfirmClose() override;
	void Tick(float DeltaTime) override;

	bool Save();
	void DrawContents();
	static FString MakeDocumentKey(const FString& AssetId);

protected:
	bool InitializeResources() override { return true; }
	TUniquePtr<IEditorTab> CreateTab() override;

private:
	FNavQueryFilterEntry Draft;
	FString DocumentKey;
	FString Message;
	uint64 SeenRevision = 0;
	bool bDirty = false;
	bool bAvailable = true;
};
