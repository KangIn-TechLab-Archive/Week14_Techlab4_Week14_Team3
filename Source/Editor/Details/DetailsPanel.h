#pragma once

#include <format>
#include <vector>
#include "Containers/Map.h"
#include "Editor/EditorUI/EditorPanel.h"

#include "Engine/World.h"

struct FTransform;
class FImGuiRenderer;
class FEditorUndoHistory;
class USkeletalMesh;
class ALandscapeProxy;
class ULandscapeLayerInfoObject;
using FShadowPreviewQuery = std::function<bool(const ULightComponent*, FTexture2DArray*&, TArray<FLightShadowRenderData>&)>;

using DetailsSelectionCallback = std::function<void(UActorComponent*)>;
using DetailsDeleteComponentCallback = std::function<void(UActorComponent*)>;

class FDetailsPanel : public IEditorPanel
{
public:
	FDetailsPanel() = default;
	~FDetailsPanel();

	bool Init() override;
	void Tick(float DeltaTime) override;
	void OnRender() override;

	void SelectComponent(UActorComponent* Component);
	void RevealComponentRow(USceneComponent* Component);
	void OnActorDestroyed(AActor* Actor);
	void OnComponentDestroyed(const UActorComponent* Component);
	void DrawCompoenetList(AActor* SelectedActor, UActorComponent*& OutSelectedComponent);

	const char* GetPanelName() const override { return "Details"; }
	bool IsFocused() const override { return bFocused; }

	void SetTarget(AActor* InTargetActor) 
	{ 
		TArray<AActor*> Single;
		if (InTargetActor)
		{
			Single.Add(InTargetActor);
		}
		SetTargets(Single);
	}
	void SetTargets(const TArray<AActor*>& InTargetActors)
	{
		TArray<AActor*> Filtered;
		for (AActor* Actor : InTargetActors)
		{
			if (Actor && Filtered.Find(Actor) == INDEX_NONE)
			{
				Filtered.Add(Actor);
			}
		}

		bool bSame = (Filtered.Num() == TargetActors.Num());
		if (bSame)
		{
			for (int32 i = 0; i < Filtered.Num(); ++i)
			{
				if (Filtered[i] != TargetActors[i])
				{
					bSame = false;
					break;
				}
			}
		}
		if (!bSame)
		{
			CommitPendingObjectEdit();
			EditingNameComponent = nullptr;
			PendingRootComponent = nullptr;
			PendingDeleteComponent = nullptr;
			PendingDragComponent = PendingDroppedComponent = nullptr;
			PendingHeightmapLandscape = nullptr;
			PendingHeightmapPath.clear();
			HeightmapImportMessage.clear();
			bHeightmapImportError = false;
			PendingSplatLandscape = nullptr;
			PendingSplatPath.clear();
			PendingLayerLandscape = nullptr;
			PendingLayerIndex = -1;
			PendingLayerPath.clear();
			PendingLayerRebuildLandscape = nullptr;
			PendingLayerActionLandscape = nullptr;
			PendingLayerAction = ELandscapeLayerAction::None;
			PendingLayerActionInfo = nullptr;
			PendingLayerActionPath.clear();
			LayerActionMessage.clear();
		}

		TargetActors = std::move(Filtered);
		bActorRowSelected = true;
		FocusedTreeComponent = nullptr;
		TargetActor = TargetActors.IsEmpty() ? nullptr : TargetActors.Last();
		TargetComponent = TargetActor ? TargetActor->GetRootComponent() : nullptr;
	}
	void SetTargetComponent(UActorComponent* InTargetComponent)
	{
		FocusedTreeComponent = nullptr;
		if (TargetComponent != InTargetComponent)
		{
			CommitPendingObjectEdit();
		}
		TargetComponent = InTargetComponent;
	}

	void SetActorRowCallback(std::function<void(AActor*)> InCallback) { ActorRowCallback = std::move(InCallback); }
	void SetSelectionCallback(DetailsSelectionCallback InCallback) { Callback = InCallback; }
	void SetDeleteComponentCallback(DetailsDeleteComponentCallback InCallback) { DeleteCallback = InCallback; }
	void SetOpenPhysicsAssetCallback(std::function<void(const FString&)> InCallback) { OpenPhysicsAssetCallback = std::move(InCallback); }
	void SetUndoHistory(FEditorUndoHistory* InHistory) { UndoHistory = InHistory; }

	void SetWorld(UWorld* InWorld)
	{
		if (World != InWorld)
		{
			FocusedTreeComponent = nullptr;
			bPendingEditCommit = false;
			PendingEditSnapshots.Empty();
		}
		World = InWorld;
	}
	const ULightComponent* GetSelectedLight() const;
	void SetShadowPreviewQuery(FShadowPreviewQuery InQuery) { QueryShadowPreview = std::move(InQuery); }
	void SetImGuiRenderer(FImGuiRenderer* InRenderer) { ImGuiRenderer = InRenderer; }

	ImFont* GetCustomFont() { return CustomFont; }

private:
	USceneComponent* FocusedTreeComponent = nullptr;
	bool bRevealPickedRow = false;
	bool bActorRowSelected = false;
	std::function<void(AActor*)> ActorRowCallback;
	void DrawPhysicsAssetSettings(USkeletalMesh& Mesh);
	void RefreshPhysicsAssetCandidates(const USkeletalMesh& Mesh);
	struct FPhysicsAssetDetailsState
	{
		std::vector<FString> Candidates;
		FString Message;
		bool bPickerOpen = false;
		bool bDirty = false;
		bool bError = false;
	};
	TMap<const USkeletalMesh*, FPhysicsAssetDetailsState> PhysicsAssetStates;
	std::function<void(const FString&)> OpenPhysicsAssetCallback;
	void DrawShadowPreview();
	void DrawComponentNameEditor(UActorComponent* Component, UActorComponent*& Selected, bool bRequested);
	USceneComponent* PendingRootComponent = nullptr;
	FShadowPreviewQuery QueryShadowPreview;
	FImGuiRenderer* ImGuiRenderer = nullptr;
	float ShadowPreviewContrast = 32.0f;
	void DrawSceneComponentNode(USceneComponent* Component, USceneComponent* Root, UActorComponent*& OutSelectedComponent);
	void TryReparent(USceneComponent* DroppedComponent, USceneComponent* DragComponent);
	void CommitPendingObjectEdit();

	void DrawLandscapeImportSlot(ALandscapeProxy* Landscape);
	void ProcessPendingHeightmapImport();
	ALandscapeProxy* PendingHeightmapLandscape = nullptr;
	FString PendingHeightmapPath;
	FString HeightmapImportMessage;
	bool bHeightmapImportError = false;

	void ProcessPendingSplatMap();
	ALandscapeProxy* PendingSplatLandscape = nullptr;
	FString PendingSplatPath;

	void DrawLandscapeTargetLayers(ALandscapeProxy* Landscape);
	void ProcessPendingLandscapeLayers();
	ALandscapeProxy* PendingLayerLandscape = nullptr;
	int32 PendingLayerIndex = -1;       // TargetLayers.Num()이면 추가, 경로가 비면 삭제
	FString PendingLayerPath;
	ALandscapeProxy* PendingLayerRebuildLandscape = nullptr;

	// 레이어 데이터 편집 (Bake / Fill / Import). 그리는 도중에 컴포넌트를 건드리지 않도록 프레임 끝에 처리한다
	enum class ELandscapeLayerAction : uint8 { None, Bake, Fill, Import };
	void DrawLandscapePaintSettings(ALandscapeProxy* Landscape);
	void ProcessPendingLandscapeLayerAction();
	ALandscapeProxy* PendingLayerActionLandscape = nullptr;
	ELandscapeLayerAction PendingLayerAction = ELandscapeLayerAction::None;
	ULandscapeLayerInfoObject* PendingLayerActionInfo = nullptr;
	FString PendingLayerActionPath;
	FString LayerActionMessage;
	bool bLayerActionError = false;

	UWorld* World = nullptr;
	FEditorUndoHistory* UndoHistory = nullptr;
	bool bFocused = false;
	ImFont* CustomFont = nullptr;

	struct FPendingObjectEditSnapshot
	{
		FName ActorName;
		FName ComponentName;
		TArray<uint8> BeforeBytes;
	};

	bool bPendingEditCommit = false;
	TArray<FPendingObjectEditSnapshot> PendingEditSnapshots;

	TArray<AActor*> TargetActors;
	AActor* TargetActor = nullptr;
	UActorComponent* TargetComponent = nullptr;
	DetailsSelectionCallback Callback;
	DetailsDeleteComponentCallback DeleteCallback;

	UActorComponent* PendingDeleteComponent = nullptr;
	UActorComponent* EditingNameComponent = nullptr;
	char ComponentNameEditBuffer[256] = {};
	bool bFocusNameEdit = false;
	bool bIsEditingName = false;

	USceneComponent* PendingDroppedComponent = nullptr;
	USceneComponent* PendingDragComponent = nullptr;
};

