#pragma once

#include "Editor/KurisuEd/EditorUndo.h"
#include "Landscape/LandscapeProxy.h"
#include "Landscape/LandscapeComponent.h"
#include "Landscape/LandscapeLayerInfoObject.h"
#include "Collision/Ray.h"
#include <algorithm>
#include <cmath>

// UE FEdModeLandscape의 Sculpt 탭(Sculpt/Smooth/Flatten)과 Paint 탭을 옮긴 것.
// 랜드스케이프를 선택하고 Landscape Mode를 켜면 레벨 뷰포트에서 좌클릭 = 도구 적용, Shift+좌클릭 = 반대로(Sculpt 내리기, Paint 지우기).
// 한 번 누르고 뗄 때까지(한 획)가 Undo 한 단계다. 설정은 디테일 패널의 Landscape Tools 섹션에서 바꾼다.
enum class ELandscapeToolMode : uint8
{
	Sculpt,
	Smooth,
	Flatten,
	Paint
};

inline const char* GetLandscapeToolName(ELandscapeToolMode Mode)
{
	switch (Mode)
	{
	case ELandscapeToolMode::Sculpt:  return "Sculpt";
	case ELandscapeToolMode::Smooth:  return "Smooth";
	case ELandscapeToolMode::Flatten: return "Flatten";
	case ELandscapeToolMode::Paint:   return "Paint";
	}
	return "";
}

struct FLandscapeEdMode
{
	// ---- 디테일 패널이 바꾸는 설정 ----
	bool bPaintEnabled = false; // Landscape Mode 켜짐 (이름은 Paint 시절 그대로: 엔진·뷰포트 여러 곳이 이 값을 본다)
	ELandscapeToolMode ToolMode = ELandscapeToolMode::Sculpt;
	int32 LayerIndex = 0;       // TargetLayers 안의 번호 (Paint 도구)
	float BrushRadius = 16.0f;  // 월드 단위 (랜드스케이프 스케일 1이면 쿼드 수)
	float BrushFalloff = 0.5f;  // 바깥쪽 몇 %를 부드럽게 줄일지 (0 = 딱딱한 원)
	float ToolStrength = 0.3f;  // Paint: 1이면 중심이 약 0.25초에 255까지 찬다 / Sculpt: 1이면 초당 약 32쿼드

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
		bConsumesLeftMouse = bPaintEnabled && Landscape;
		if (!bConsumesLeftMouse)
		{
			EndStroke(UndoHistory, World);
			return false;
		}

		FVector Hit;
		if (Landscape->RaycastLandscape(Ray, Hit))
		{
			bHasHover = true;
			BuildRing(*Landscape, Hit, BrushRadius, BrushOuterRing);
			BuildRing(*Landscape, Hit, BrushRadius * (1.0f - std::clamp(BrushFalloff, 0.0f, 1.0f)), BrushInnerRing);
		}

		const bool bPaintTool = ToolMode == ELandscapeToolMode::Paint;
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
			Landscape->SculptHeight(ELandscapeSculptTool::Sculpt, Hit, BrushRadius, BrushFalloff, Amount, bErase, FlattenTargetWorld, OnBeforeModify);
			break;
		case ELandscapeToolMode::Smooth:
			Landscape->SculptHeight(ELandscapeSculptTool::Smooth, Hit, BrushRadius, BrushFalloff, Amount, false, FlattenTargetWorld, OnBeforeModify);
			break;
		case ELandscapeToolMode::Flatten:
			Landscape->SculptHeight(ELandscapeSculptTool::Flatten, Hit, BrushRadius, BrushFalloff, Amount, false, FlattenTargetWorld, OnBeforeModify);
			break;
		case ELandscapeToolMode::Paint:
			Landscape->PaintLayer(Layer, Hit, BrushRadius, BrushFalloff, Amount, bErase, OnBeforeModify);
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

		const char* Description = StrokeTool == ELandscapeToolMode::Paint ? "Landscape Paint" : "Landscape Sculpt";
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
	bool bStroking = false;
	bool bPrevMouseDown = false; // 진단 로그용
	ELandscapeToolMode StrokeTool = ELandscapeToolMode::Sculpt;
	FName StrokeActorName;
	FVector FlattenTargetWorld = FVector::ZeroVector;
	TArray<FStrokeSnapshot> StrokeSnapshots;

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