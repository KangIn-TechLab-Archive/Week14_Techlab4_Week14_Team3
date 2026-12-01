#pragma once

#include "Editor/KurisuEd/EditorUndo.h"
#include "Landscape/LandscapeProxy.h"
#include "Landscape/LandscapeComponent.h"
#include "Landscape/LandscapeLayerInfoObject.h"
#include "Collision/Ray.h"
#include "Engine/World.h"
#include "Engine/Level.h"
#include <algorithm>
#include <cmath>

// UE FEdModeLandscape를 옮긴 것: Manage / Sculpt / Paint 탭, 탭마다 도구 목록, 모든 브러시 도구가 같이 쓰는 Brush Settings.
// 랜드스케이프를 선택하고 Landscape Mode를 켜면 레벨 뷰포트에서 좌클릭 = 도구 적용, Shift+좌클릭 = 반대로(Sculpt 내리기, Paint 지우기).
// 한 번 누르고 뗄 때까지(한 획)가 Undo 한 단계다. 설정은 디테일 패널의 Landscape Mode 섹션에서 바꾼다.
// 단축키(레벨 뷰포트): [ / ] 브러시 크기, Shift+[ / ] 세기, 1~4 Sculpt/Smooth/Flatten/Paint
enum class ELevelEditorMode : uint8
{
	Selection,
	Landscape
};

enum class ELandscapeEdTab : uint8
{
	Manage,
	Sculpt,
	Paint,
	Count
};

enum class ELandscapeToolMode : uint8
{
	Select,			 // Manage 탭 기본: 뷰포트 좌클릭은 평소처럼 선택·기즈모
	AddComponent,    // Manage: 이웃한 빈 칸 클릭 → 컴포넌트 추가
	DeleteComponent, // Manage: 컴포넌트 클릭 → 삭제
	Sculpt,
	Smooth,
	Flatten,
	Paint,
	PaintSmooth,
	PaintFlatten 
};

inline const char* GetLandscapeTabName(ELandscapeEdTab Tab)
{
	switch (Tab)
	{
	case ELandscapeEdTab::Manage: return "Manage";
	case ELandscapeEdTab::Sculpt: return "Sculpt";
	case ELandscapeEdTab::Paint:  return "Paint";
	default: break;
	}
	return "";
}

inline const char* GetLandscapeToolName(ELandscapeToolMode Mode)
{
	switch (Mode)
	{
	case ELandscapeToolMode::Select:		  return "Select";
	case ELandscapeToolMode::AddComponent:    return "Add";
	case ELandscapeToolMode::DeleteComponent: return "Delete";
	case ELandscapeToolMode::Sculpt:		  return "Sculpt";
	case ELandscapeToolMode::Smooth:		  return "Smooth";
	case ELandscapeToolMode::Flatten:		  return "Flatten";
	case ELandscapeToolMode::Paint:			  return "Paint";
	case ELandscapeToolMode::PaintSmooth:	  return "Smooth";
	case ELandscapeToolMode::PaintFlatten:	  return "Flatten";
	}
	return "";
}

inline const char* GetLandscapeToolHint(ELandscapeToolMode Mode)
{
	switch (Mode)
	{
	case ELandscapeToolMode::Select:		  return "LMB selects as usual";
	case ELandscapeToolMode::AddComponent:    return "LMB on an empty cell next to the landscape adds a component";
	case ELandscapeToolMode::DeleteComponent: return "LMB on a component deletes it (no undo)";
	case ELandscapeToolMode::Sculpt:		  return "LMB raise, Shift+LMB lower";
	case ELandscapeToolMode::Smooth:		  return "LMB smooth";
	case ELandscapeToolMode::Flatten:		  return "LMB flatten to the height where the stroke started";
	case ELandscapeToolMode::Paint:			  return "LMB paint, Shift+LMB erase";
	case ELandscapeToolMode::PaintSmooth:	  return "LMB smooth the selected layer's weights";
	case ELandscapeToolMode::PaintFlatten:	  return "LMB flatten the layer weight to where the stroke started";
	}
	return "";
}

inline ELandscapeEdTab GetLandscapeToolTab(ELandscapeToolMode Mode)
{
	switch (Mode)
	{
	case ELandscapeToolMode::Sculpt:
	case ELandscapeToolMode::Smooth:
	case ELandscapeToolMode::Flatten: return ELandscapeEdTab::Sculpt;
	case ELandscapeToolMode::PaintSmooth:
	case ELandscapeToolMode::PaintFlatten:
	case ELandscapeToolMode::Paint:   return ELandscapeEdTab::Paint;
	default: break;
	}
	return ELandscapeEdTab::Manage;
}

// 브러시를 쓰는 도구인가 (뷰포트에 브러시 원을 그리고 좌클릭을 가져간다)
// Paint 탭 도구인가 (칠할 레이어가 있어야 한다). IsLandscapeBrushTool이 부르므로 그보다 먼저 선언한다
inline bool IsLandscapePaintTool(ELandscapeToolMode Mode)
{
	return Mode == ELandscapeToolMode::Paint || Mode == ELandscapeToolMode::PaintSmooth || Mode == ELandscapeToolMode::PaintFlatten;
}

inline bool IsLandscapeBrushTool(ELandscapeToolMode Mode)
{
	return Mode == ELandscapeToolMode::Sculpt || Mode == ELandscapeToolMode::Smooth ||
		Mode == ELandscapeToolMode::Flatten || IsLandscapePaintTool(Mode);
}

// Manage 탭의 칸 단위 도구 (클릭 한 번에 한 번 적용)
inline bool IsLandscapeComponentTool(ELandscapeToolMode Mode)
{
	return Mode == ELandscapeToolMode::AddComponent || Mode == ELandscapeToolMode::DeleteComponent;
}

struct FLandscapeEdMode
{
	static constexpr float MinBrushRadius = 1.0f;
	static constexpr float MaxBrushRadius = 512.0f;
	static constexpr float MinToolStrength = 0.01f;
	static constexpr float MaxToolStrength = 1.0f;

	// ---- 디테일 패널이 바꾸는 설정 ----
	ELevelEditorMode EditorMode = ELevelEditorMode::Selection; // 메인 툴바의 모드 드롭다운 (Shift+1 / Shift+2)
	ELandscapeToolMode ToolMode = ELandscapeToolMode::Sculpt; // 바꿀 때는 SetTool / SetTab
	int32 LayerIndex = 0;       // TargetLayers 안의 번호 (Paint 도구)
	float BrushRadius = 16.0f;  // 월드 단위 (랜드스케이프 스케일 1이면 쿼드 수)
	float BrushFalloff = 0.5f;  // 바깥쪽 몇 %를 부드럽게 줄일지 (0 = 딱딱한 원)
	float ToolStrength = 0.3f;  // Paint: 1이면 중심이 약 0.25초에 255까지 찬다 / Sculpt: 1이면 초당 약 32쿼드
	ELandscapeFalloffType FalloffType = ELandscapeFalloffType::Smooth; // UE Brush Falloff 모양
	bool bUseTargetValue = false; // Paint: 더하지 않고 TargetValue 쪽으로
	float TargetValue = 1.0f;     // 0~1

	bool IsLandscapeMode() const { return EditorMode == ELevelEditorMode::Landscape; }
	ELandscapeEdTab GetTab() const { return GetLandscapeToolTab(ToolMode); }

	// UE처럼 선택한 랜드스케이프가 있으면 그것, 없으면 레벨의 첫 랜드스케이프를 편집한다 (선택하지 않아도 바로 칠할 수 있게)
	static ALandscapeProxy* ResolveTargetLandscape(UWorld* World, const TArray<AActor*>& SelectedActors)
	{
		for (AActor* Actor : SelectedActors)
		{
			if (ALandscapeProxy* Landscape = Cast<ALandscapeProxy>(Actor))
			{
				return Landscape;
			}
		}
		if (!World)
		{
			return nullptr;
		}
		for (ULevel* Level : World->GetLevels())
		{
			if (!Level)
			{
				continue;
			}
			for (AActor* Actor : Level->GetActors())
			{
				if (ALandscapeProxy* Landscape = Cast<ALandscapeProxy>(Actor); Landscape && !World->IsPendingDestroy(Landscape))
				{
					return Landscape;
				}
			}
		}
		return nullptr;
	}

	// UE처럼 탭을 오가면 그 탭에서 마지막으로 쓰던 도구로 돌아간다
	void SetTool(ELandscapeToolMode Mode)
	{
		ToolMode = Mode;
		LastToolPerTab[static_cast<int32>(GetLandscapeToolTab(Mode))] = Mode;
	}
	void SetTab(ELandscapeEdTab Tab)
	{
		if (Tab != GetTab() && Tab < ELandscapeEdTab::Count)
		{
			ToolMode = LastToolPerTab[static_cast<int32>(Tab)];
		}
	}

	// 단축키 (UE: [ / ] 브러시 크기). 한 번에 25%씩
	void ScaleBrushRadius(float Factor)
	{
		BrushRadius = std::clamp(BrushRadius * Factor, MinBrushRadius, MaxBrushRadius);
	}
	void AddToolStrength(float Delta)
	{
		ToolStrength = std::clamp(ToolStrength + Delta, MinToolStrength, MaxToolStrength);
	}

	// ---- 매 프레임 Tick이 채운다 (뷰포트가 브러시를 그리고, 엔진이 좌클릭 카메라 조작을 막는 데 쓴다) ----
	bool bConsumesLeftMouse = false; // 모드가 켜져 있고 랜드스케이프가 선택됨
	bool bHasHover = false;
	bool bHoverErase = false;        // 브러시 원을 빨갛게 (Sculpt 내리기, Paint 지우기)
	TArray<FVector> BrushOuterRing;  // 지형에 붙인 바깥 원
	TArray<FVector> BrushInnerRing;  // Falloff가 시작되는 안쪽 원

	bool IsStroking() const { return bStroking; }

	ULandscapeLayerInfoObject* GetPaintLayer(const ALandscapeProxy* Landscape) const
	{
		return (Landscape && Landscape->TargetLayers.IsValidIndex(LayerIndex)) ? Landscape->TargetLayers[LayerIndex] : nullptr;
	}

	// 반환값: 이번 프레임 좌클릭을 모드가 가져갔는가 (true면 기즈모·피킹을 건너뛴다)
	bool Tick(ALandscapeProxy* Landscape, const FRay& Ray, bool bMouseDown, bool bErase, float DeltaTime,
		FEditorUndoHistory* UndoHistory, UWorld* World)
	{
		bHasHover = false;
		bHoverErase = bErase && (ToolMode == ELandscapeToolMode::Sculpt || ToolMode == ELandscapeToolMode::Paint);
		BrushOuterRing.Empty();
		BrushInnerRing.Empty();
		bConsumesLeftMouse = IsLandscapeMode() && Landscape && (IsLandscapeBrushTool(ToolMode) || IsLandscapeComponentTool(ToolMode));
		if (!bConsumesLeftMouse)
		{
			EndStroke(UndoHistory, World);
			return false;
		}
		if (IsLandscapeComponentTool(ToolMode))
		{
			EndStroke(UndoHistory, World);
			return TickComponentTool(*Landscape, Ray, bMouseDown);
		}

		FVector Hit;
		if (Landscape->RaycastLandscape(Ray, Hit))
		{
			bHasHover = true;
			BuildRing(*Landscape, Hit, BrushRadius, BrushOuterRing);
			BuildRing(*Landscape, Hit, BrushRadius * (1.0f - std::clamp(BrushFalloff, 0.0f, 1.0f)), BrushInnerRing);
		}

		const bool bPaintTool = IsLandscapePaintTool(ToolMode);
		ULandscapeLayerInfoObject* Layer = bPaintTool ? GetPaintLayer(Landscape) : nullptr;
		const bool bToolReady = !bPaintTool || Layer; // Paint만 레이어가 필요하다
		if (bMouseDown && !bPrevMouseDown)
		{
			KRS_LOG(Info, "[LandscapeEdMode] press: tool={} hover={} layer={}", GetLandscapeToolName(ToolMode), bHasHover ? 1 : 0,
				Layer ? Layer->LayerName : FString("none"));
		}
		bPrevMouseDown = bMouseDown;
		if (!bMouseDown)
		{
			EndStroke(UndoHistory, World);
			return true;
		}
		if (!bStroking)
		{
			// 지형 밖이나 (Paint인데) 레이어 없이 누른 클릭은 획을 시작하지 않는다
			if (!bHasHover || !bToolReady)
			{
				return true;
			}
			bStroking = true;
			StrokeTool = ToolMode;
			StrokeActorName = Landscape->GetFName();
			StrokeSnapshots.Empty();
			FlattenTargetWorld = Hit; // UE Flatten: 획을 시작한 지점의 높이로 맞춘다
		}
		// 획 도중 도구를 바꾸면 그 획은 더 칠하지 않는다 (한 획 = 한 도구 = Undo 한 단계)
		if (!bHasHover || !bToolReady || ToolMode != StrokeTool || Landscape->GetFName() != StrokeActorName)
		{
			return true;
		}

		const float Amount = ToolStrength * std::min(DeltaTime, 0.1f) * 4.0f;
		auto OnBeforeModify = [this](ULandscapeComponent* Component) { CaptureBeforeModify(Component); };
		switch (ToolMode)
		{
		case ELandscapeToolMode::Sculpt:
			Landscape->SculptHeight(ELandscapeSculptTool::Sculpt, Hit, BrushRadius, BrushFalloff, FalloffType, Amount, bErase, FlattenTargetWorld, OnBeforeModify);
			break;
		case ELandscapeToolMode::Smooth:
			Landscape->SculptHeight(ELandscapeSculptTool::Smooth, Hit, BrushRadius, BrushFalloff, FalloffType, Amount, false, FlattenTargetWorld, OnBeforeModify);
			break;
		case ELandscapeToolMode::Flatten:
			Landscape->SculptHeight(ELandscapeSculptTool::Flatten, Hit, BrushRadius, BrushFalloff, FalloffType, Amount, false, FlattenTargetWorld, OnBeforeModify);
			break;
		case ELandscapeToolMode::Paint:
			Landscape->PaintLayer(ELandscapePaintTool::Paint, Layer, Hit, BrushRadius, BrushFalloff, FalloffType, Amount, bErase,
				bUseTargetValue ? TargetValue : -1.0f, FlattenTargetWorld, OnBeforeModify);
			break;
		case ELandscapeToolMode::PaintSmooth:
			Landscape->PaintLayer(ELandscapePaintTool::Smooth, Layer, Hit, BrushRadius, BrushFalloff, FalloffType, Amount, false,
				-1.0f, FlattenTargetWorld, OnBeforeModify);
			break;
		case ELandscapeToolMode::PaintFlatten:
			Landscape->PaintLayer(ELandscapePaintTool::Flatten, Layer, Hit, BrushRadius, BrushFalloff, FalloffType, Amount, false,
				-1.0f, FlattenTargetWorld, OnBeforeModify);
			break;
		default:
			break;
		}
		return true;
	}

	// 획이 끝나면 바뀐 컴포넌트마다 (전, 후) 바이트로 Undo 한 단계를 쌓는다
	void EndStroke(FEditorUndoHistory* UndoHistory, UWorld* World)
	{
		if (!bStroking)
		{
			return;
		}
		bStroking = false;
		TArray<FStrokeSnapshot> Snapshots = std::move(StrokeSnapshots);
		StrokeSnapshots.Empty();
		if (!UndoHistory || !UndoHistory->CanRecord() || !World)
		{
			return;
		}

		const char* Description = IsLandscapePaintTool(StrokeTool) ? "Landscape Paint" : "Landscape Sculpt";
		TArray<TUniquePtr<IEditorUndoCommand>> Commands;
		for (FStrokeSnapshot& Snapshot : Snapshots)
		{
			UActorComponent* Component = EditorUndoUtils::FindComponentByNames(World, StrokeActorName, Snapshot.ComponentName);
			TArray<uint8> After;
			if (!Component || Snapshot.Before.IsEmpty() || !EditorUndoUtils::CaptureObjectBytes(Component, After) || After == Snapshot.Before)
			{
				continue;
			}
			Commands.Add(EditorUndoUtils::MakeObjectBytesCommand(Description, StrokeActorName, Snapshot.ComponentName,
				std::move(Snapshot.Before), std::move(After)));
		}
		if (Commands.Num() == 1)
		{
			UndoHistory->Push(std::move(Commands[0]));
		}
		else if (Commands.Num() > 1)
		{
			TArray<FName> Actors;
			Actors.Add(StrokeActorName);
			UndoHistory->Push(EditorUndoUtils::MakeCompositeCommand(Description, std::move(Commands), Actors, Actors));
		}
	}

private:
	struct FStrokeSnapshot
	{
		FName ComponentName;
		TArray<uint8> Before;
	};
	ELandscapeToolMode LastToolPerTab[static_cast<int32>(ELandscapeEdTab::Count)] = {
		ELandscapeToolMode::Select, ELandscapeToolMode::Sculpt, ELandscapeToolMode::Paint };
	bool bStroking = false;
	bool bPrevMouseDown = false; // 진단 로그용
	ELandscapeToolMode StrokeTool = ELandscapeToolMode::Sculpt;
	FName StrokeActorName;
	FVector FlattenTargetWorld = FVector::ZeroVector;
	TArray<FStrokeSnapshot> StrokeSnapshots;

	// Add/Delete Component: 가리키는 칸 테두리를 보여주고(추가 초록, 삭제 빨강) 누른 순간 한 번 적용한다
	bool TickComponentTool(ALandscapeProxy& Landscape, const FRay& Ray, bool bMouseDown)
	{
		const bool bAdd = ToolMode == ELandscapeToolMode::AddComponent;
		FIntPoint Key{ 0, 0 };
		const bool bValid = Landscape.FindComponentKeyUnderRay(Ray, bAdd, Key);
		if (bValid)
		{
			bHasHover = true;
			bHoverErase = !bAdd;
			Landscape.BuildComponentOutline(Key, BrushOuterRing);
		}
		const bool bPressed = bMouseDown && !bPrevMouseDown;
		bPrevMouseDown = bMouseDown;
		if (bPressed && bValid)
		{
			const bool bDone = bAdd ? Landscape.AddComponentAt(Key) : Landscape.DeleteComponentAt(Key);
			KRS_LOG(Info, "[LandscapeEdMode] {} component ({}, {}): {}", bAdd ? "Add" : "Delete", Key.X, Key.Y, bDone ? "ok" : "failed");
		}
		return true;
	}

	// 이번 획에서 처음 바뀌는 컴포넌트의 바꾸기 전 바이트 (높이·레이어 가중치가 모두 들어 있다)
	void CaptureBeforeModify(ULandscapeComponent* Component)
	{
		const FName Name = Component->GetFName();
		for (const FStrokeSnapshot& Snapshot : StrokeSnapshots)
		{
			if (Snapshot.ComponentName == Name)
			{
				return;
			}
		}
		FStrokeSnapshot& Snapshot = StrokeSnapshots.AddDefaulted_GetRef();
		Snapshot.ComponentName = Name;
		EditorUndoUtils::CaptureObjectBytes(Component, Snapshot.Before);
	}

	static void BuildRing(const ALandscapeProxy& Landscape, const FVector& Center, float Radius, TArray<FVector>& OutRing)
	{
		constexpr int32 Segments = 48;
		constexpr float LiftZ = 0.1f; // 지형과 겹쳐 깜빡이지 않게 살짝 띄운다
		if (Radius <= 0.0f)
		{
			return;
		}
		for (int32 i = 0; i <= Segments; ++i)
		{
			const float Angle = 6.28318530718f * static_cast<float>(i) / static_cast<float>(Segments);
			const float X = Center.X + std::cos(Angle) * Radius;
			const float Y = Center.Y + std::sin(Angle) * Radius;
			float Z = Center.Z;
			Landscape.GetWorldHeightAt(X, Y, Z);
			OutRing.Add(FVector(X, Y, Z + LiftZ));
		}
	}
};

// 에디터 전체에 하나 (UE GLevelEditorModeTools처럼 에디터가 들고 있는 모드 상태)
inline FLandscapeEdMode GLandscapeEdMode;