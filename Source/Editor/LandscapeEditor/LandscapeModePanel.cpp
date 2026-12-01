#include "EnginePCH.h"
#include "Editor/LandscapeEditor/LandscapeModePanel.h"

#include "Editor/LandscapeEditor/LandscapeEdMode.h"
#include "Editor/EditorUI/EditorStyle.h"
#include "Editor/KurisuEd/EditorDragDrop.h"
#include "Editor/NavigationEditor/NavigationEditorWidgets.h"
#include "Editor/Viewports/ViewportToolbarWidgets.h"
#include "Landscape/LandscapeProxy.h"
#include "Landscape/LandscapeComponent.h"
#include "Landscape/LandscapeHeightmapImport.h"
#include "Landscape/LandscapeLayerInfoObject.h"
#include "Asset/AssetManager.h"
#include "Render/Texture2D.h"
#include "Core/Misc/Paths.h"
#include "Engine/World.h"
#include "imgui_internal.h"
#include <algorithm>
#include "Landscape/LandscapeDataAccess.h"
#include <fstream>
#include <wincodec.h>

#pragma comment(lib, "windowscodecs.lib")

namespace
{
	constexpr const char* WindowName = "Landscape";

	struct FToolEntry
	{
		ELandscapeToolMode Mode;
		const char* Icon; // Engine/Icons/Landscape/<Icon>.png (UE Editor/Slate/Icons/Landscape)
	};

	// 탭마다 보여줄 도구 (구현된 것만)
	TArray<FToolEntry> GetTabTools(ELandscapeEdTab Tab)
	{
		switch (Tab)
		{
		case ELandscapeEdTab::Manage:
			return { { ELandscapeToolMode::Select, "ComponentSelect" },
				{ ELandscapeToolMode::AddComponent, "ComponentAdd" },{ ELandscapeToolMode::DeleteComponent, "ComponentDelete" } };
		case ELandscapeEdTab::Sculpt:
			return { { ELandscapeToolMode::Sculpt, "Sculpt" }, { ELandscapeToolMode::Smooth, "Smooth" }, { ELandscapeToolMode::Flatten, "Flatten" } };
		case ELandscapeEdTab::Paint:
			return { { ELandscapeToolMode::Paint, "PaintTool" },{ ELandscapeToolMode::PaintSmooth, "Smooth" },{ ELandscapeToolMode::PaintFlatten, "Flatten" } };
		default:
			break;
		}
		return {};
	}

	// 디테일 패널과 같은 모양의 2열 표 (이름 | 값)
	bool BeginGrid(const char* Id)
	{
		if (!ImGui::BeginTable(Id, 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_PadOuterX))
		{
			return false;
		}
		ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch, 0.42f);
		ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch, 0.58f);
		return true;
	}

	void GridRow(const char* Label)
	{
		ImGui::TableNextRow();
		ImGui::TableSetColumnIndex(0);
		ImGui::AlignTextToFramePadding();
		ImGui::TextUnformatted(Label);
		ImGui::TableSetColumnIndex(1);
		ImGui::SetNextItemWidth(-FLT_MIN);
	}

	void DrawStatusText(const FString& Message, bool bError)
	{
		if (Message.empty())
		{
			return;
		}
		ImGui::PushStyleColor(ImGuiCol_Text, bError ? EditorColor::Error : EditorColor::TextDisabled);
		ImGui::TextWrapped("%s", Message.c_str());
		ImGui::PopStyleColor();
	}

	bool SectionHeader(const char* Label)
	{
		return ImGui::CollapsingHeader(Label, ImGuiTreeNodeFlags_DefaultOpen);
	}

	// 레이어 썸네일 칸: 텍스처가 있으면 그림, 없으면 디버그 색. 텍스처를 끌어다 놓으면 썸네일로 저장한다
	void DrawLayerThumbnail(ULandscapeLayerInfoObject* Info, float Side)
	{
		UTexture2D* Thumb = (Info && !Info->ThumbnailTexturePath.empty())
			? UAssetManager::GetAssetByPath<UTexture2D>(Info->ThumbnailTexturePath) : nullptr;
		if (Thumb && Thumb->GetResource())
		{
			ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0f, 0.0f));
			ImGui::ImageButton("##Thumb", (ImTextureID)Thumb->GetResource()->GetSRV(), ImVec2(Side, Side));
			ImGui::PopStyleVar();
		}
		else
		{
			const ImVec4 Color = Info
				? ImVec4(Info->LayerUsageDebugColor.R, Info->LayerUsageDebugColor.G, Info->LayerUsageDebugColor.B, 1.0f)
				: ImVec4(0.2f, 0.2f, 0.2f, 1.0f);
			ImGui::ColorButton("##Thumb", Color, ImGuiColorEditFlags_NoTooltip, ImVec2(Side, Side));
		}
		if (!Info)
		{
			return;
		}
		if (ImGui::IsItemHovered())
		{
			ImGui::SetTooltip("Drop a texture here to set the thumbnail");
		}
		if (ImGui::BeginDragDropTarget())
		{
			if (const ImGuiPayload* Payload = ImGui::AcceptDragDropPayload(EditorDragDrop::Texture))
			{
				if (const UTexture2D* Dropped = *static_cast<UTexture2D* const*>(Payload->Data))
				{
					Info->ThumbnailTexturePath = Dropped->GetPath();
					Info->Save();
				}
			}
			ImGui::EndDragDropTarget();
		}
	}

	// CDLOD 병합 이후 규칙: 컴포넌트 쿼드 수 = 2^n (정점 2^n + 1개). 공유 버퍼가 정점 256개까지라 최대 128
	constexpr int32 NewComponentSizes[] = { 8, 16, 32, 64, 128 };
	constexpr const char* NewComponentSizeLabels[] = { "8x8 quads", "16x16 quads", "32x32 quads", "64x64 quads", "128x128 quads" };

	// 모든 컴포넌트를 덮는 정점 범위
	bool GetLandscapeExtent(const ALandscapeProxy& Landscape, FIntPoint& OutMin, FIntPoint& OutMax)
	{
		OutMin = { INT32_MAX, INT32_MAX };
		OutMax = { INT32_MIN, INT32_MIN };
		for (const ULandscapeComponent* Component : Landscape.LandscapeComponents)
		{
			if (!Component)
			{
				continue;
			}
			OutMin.X = std::min(OutMin.X, Component->SectionBaseX);
			OutMin.Y = std::min(OutMin.Y, Component->SectionBaseY);
			OutMax.X = std::max(OutMax.X, Component->SectionBaseX + Component->ComponentSizeQuads);
			OutMax.Y = std::max(OutMax.Y, Component->SectionBaseY + Component->ComponentSizeQuads);
		}
		return OutMin.X <= OutMax.X;
	}

	// UE Export Heightmap: 16비트 리틀 엔디언 .r16. 임포트(LoadR16)가 정사각형만 받으므로 짧은 쪽은 기본 높이로 채운다
	bool ExportHeightmapR16(const ALandscapeProxy& Landscape, const std::filesystem::path& Path, FString& OutMessage)
	{
		FIntPoint Min, Max;
		if (!GetLandscapeExtent(Landscape, Min, Max))
		{
			OutMessage = "Landscape has no components";
			return false;
		}
		const int32 Size = std::max(Max.X - Min.X + 1, Max.Y - Min.Y + 1);
		TArray<uint16> Grid;
		Grid.SetNum(Size * Size);
		std::ranges::fill(Grid, static_cast<uint16>(LandscapeDataAccess::MidValue));
		for (const ULandscapeComponent* Component : Landscape.LandscapeComponents)
		{
			if (!Component || !Component->HasValidHeightData())
			{
				continue;
			}
			const int32 Verts = Component->ComponentSizeQuads + 1;
			const int32 OffsetX = Component->SectionBaseX - Min.X;
			const int32 OffsetY = Component->SectionBaseY - Min.Y;
			for (int32 Y = 0; Y < Verts; ++Y)
			{
				for (int32 X = 0; X < Verts; ++X)
				{
					Grid[(OffsetY + Y) * Size + (OffsetX + X)] = Component->HeightData[Y * Verts + X];
				}
			}
		}

		std::error_code Ec;
		std::filesystem::create_directories(Path.parent_path(), Ec);
		std::ofstream File(Path, std::ios::binary | std::ios::trunc);
		if (File)
		{
			File.write(reinterpret_cast<const char*>(Grid.GetData()), static_cast<std::streamsize>(Grid.Num()) * static_cast<std::streamsize>(sizeof(uint16)));
		}
		if (!File)
		{
			OutMessage = std::format("Cannot write {}", FPaths::ToUtf8(Path));
			return false;
		}
		// 원래 모양 복원용 메타 (.r16은 정사각형이라 크기·빈 칸 정보가 없다). 같은 이름의 .r16meta를 임포트가 읽는다
		{
			const int32 CSQ = Landscape.ComponentSizeQuads;
			FString Components;
			for (const ULandscapeComponent* Component : Landscape.LandscapeComponents)
			{
				if (!Component)
				{
					continue;
				}
				Components += std::format("{}[{}, {}]", Components.empty() ? "" : ", ",
					(Component->SectionBaseX - Min.X) / CSQ, (Component->SectionBaseY - Min.Y) / CSQ);
			}
			std::filesystem::path MetaPath = Path;
			MetaPath.replace_extension(".r16meta");
			std::ofstream Meta(MetaPath, std::ios::trunc);
			Meta << std::format("{{\n  \"Version\": 1,\n  \"ComponentSizeQuads\": {},\n  \"SizeX\": {},\n  \"SizeY\": {},\n  \"Components\": [{}]\n}}\n",
				CSQ, Max.X - Min.X + 1, Max.Y - Min.Y + 1, Components);
			if (!Meta)
			{
				OutMessage = std::format("Cannot write {}", FPaths::ToUtf8(MetaPath));
				return false;
			}
		}
		OutMessage = std::format("Exported {} ({} x {})", FPaths::ToUtf8(Path.filename()), Size, Size);
		return true;
	}

	// 8비트 흑백 PNG (WIC). 레이어 Import(stb_image)가 R 채널로 다시 읽을 수 있다
	bool WriteGrayPng(const std::filesystem::path& Path, const TArray<uint8>& Pixels, uint32 Width, uint32 Height, FString& OutError)
	{
		std::error_code Ec;
		std::filesystem::create_directories(Path.parent_path(), Ec);
		const HRESULT ComResult = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
		if (FAILED(ComResult) && ComResult != RPC_E_CHANGED_MODE)
		{
			OutError = "Cannot initialize COM";
			return false;
		}
		// ComPtr이 CoUninitialize보다 먼저 풀리도록 람다 안에 둔다
		const bool bEncoded = [&]()
			{
				using Microsoft::WRL::ComPtr;
				ComPtr<IWICImagingFactory> Factory;
				ComPtr<IWICStream> Stream;
				ComPtr<IWICBitmapEncoder> Encoder;
				ComPtr<IWICBitmapFrameEncode> Frame;
				WICPixelFormatGUID Format = GUID_WICPixelFormat8bppGray;
				return SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&Factory))) &&
					SUCCEEDED(Factory->CreateStream(&Stream)) &&
					SUCCEEDED(Stream->InitializeFromFilename(Path.c_str(), GENERIC_WRITE)) &&
					SUCCEEDED(Factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &Encoder)) &&
					SUCCEEDED(Encoder->Initialize(Stream.Get(), WICBitmapEncoderNoCache)) &&
					SUCCEEDED(Encoder->CreateNewFrame(&Frame, nullptr)) &&
					SUCCEEDED(Frame->Initialize(nullptr)) &&
					SUCCEEDED(Frame->SetSize(Width, Height)) &&
					SUCCEEDED(Frame->SetPixelFormat(&Format)) && IsEqualGUID(Format, GUID_WICPixelFormat8bppGray) &&
					SUCCEEDED(Frame->WritePixels(Height, Width, Width * Height, const_cast<BYTE*>(Pixels.GetData()))) &&
					SUCCEEDED(Frame->Commit()) && SUCCEEDED(Encoder->Commit());
			}();
		if (SUCCEEDED(ComResult))
		{
			CoUninitialize();
		}
		if (!bEncoded)
		{
			OutError = std::format("Cannot write {}", FPaths::ToUtf8(Path));
		}
		return bEncoded;
	}

	// UE Export Layer: 레이어 하나의 가중치(0~255)를 랜드스케이프 정점 크기 그대로 흑백 PNG로
	bool ExportLayerPng(const ALandscapeProxy& Landscape, const ULandscapeLayerInfoObject* Layer, const std::filesystem::path& Path, FString& OutError)
	{
		FIntPoint Min, Max;
		if (!GetLandscapeExtent(Landscape, Min, Max))
		{
			OutError = "Landscape has no components";
			return false;
		}
		const int32 W = Max.X - Min.X + 1;
		const int32 H = Max.Y - Min.Y + 1;
		TArray<uint8> Pixels;
		Pixels.SetNum(W * H);
		std::ranges::fill(Pixels, static_cast<uint8>(0));
		for (const ULandscapeComponent* Component : Landscape.LandscapeComponents)
		{
			if (!Component)
			{
				continue;
			}
			const FLandscapeComponentLayerWeights* Weights = nullptr;
			for (const FLandscapeComponentLayerWeights& Candidate : Component->LayerWeights)
			{
				if (Candidate.LayerInfo == Layer)
				{
					Weights = &Candidate;
					break;
				}
			}
			if (!Weights || Weights->Weights.Num() != Component->GetNumVerts())
			{
				continue; // 이 칸에는 칠해지지 않았다 (0)
			}
			const int32 Verts = Component->ComponentSizeQuads + 1;
			const int32 OffsetX = Component->SectionBaseX - Min.X;
			const int32 OffsetY = Component->SectionBaseY - Min.Y;
			for (int32 Y = 0; Y < Verts; ++Y)
			{
				for (int32 X = 0; X < Verts; ++X)
				{
					Pixels[(OffsetY + Y) * W + (OffsetX + X)] = Weights->Weights[Y * Verts + X];
				}
			}
		}
		return WriteGrayPng(Path, Pixels, static_cast<uint32>(W), static_cast<uint32>(H), OutError);
	}
}

bool FLandscapeModePanel::Init()
{
	SetOpen(false); // Selection Mode로 시작한다
	bWasOpen = false;
	return true;
}

void FLandscapeModePanel::Tick(float DeltaTime)
{
	(void)DeltaTime;
	TargetLandscape = TargetResolver ? TargetResolver() : nullptr;
	const bool bLandscapeMode = GLandscapeEdMode.IsLandscapeMode();
	if (IsOpen() != bWasOpen)
	{
		// 사용자가 패널을 여닫았다 (탭의 X, Window 메뉴) → 모드를 따라 바꾼다
		GLandscapeEdMode.EditorMode = IsOpen() ? ELevelEditorMode::Landscape : ELevelEditorMode::Selection;
	}
	else if (IsOpen() != bLandscapeMode)
	{
		// 툴바·단축키로 모드가 바뀌었다 → 패널을 따라 연다/닫는다
		SetOpen(bLandscapeMode);
		bFocusNextFrame = bLandscapeMode;
	}
	bWasOpen = IsOpen();
}

void FLandscapeModePanel::OnActorDestroyed(AActor* Actor)
{
	if (!Actor)
	{
		return;
	}
	auto Clear = [Actor](ALandscapeProxy*& Pending)
	{
		if (Pending && static_cast<AActor*>(Pending) == Actor)
		{
			Pending = nullptr;
		}
	};
	Clear(TargetLandscape);
	Clear(PendingHeightmapLandscape);
	Clear(PendingSplatLandscape);
	Clear(PendingLayerLandscape);
	Clear(PendingLayerRebuildLandscape);
	Clear(PendingLayerActionLandscape);
	Clear(PendingManageLandscape);
}

// 처음 열 때 (imgui.ini에 자리가 없으면) UE처럼 뷰포트 왼쪽에 새 칸을 만들어 붙인다. 이후 자리는 imgui.ini가 기억한다
void FLandscapeModePanel::InitDockLayout()
{
	if (bDockInitialized)
	{
		return;
	}
	bDockInitialized = true;

	if (ImGuiWindowSettings* Settings = ImGui::FindWindowSettingsByID(ImHashStr(WindowName)); Settings && Settings->DockId != 0)
	{
		return;
	}
	if (const ImGuiWindow* Self = ImGui::FindWindowByName(WindowName); Self && Self->DockId != 0)
	{
		return;
	}
	ImGuiWindow* Viewports = ImGui::FindWindowByName("Viewports");
	if (!Viewports || !Viewports->DockNode)
	{
		return;
	}
	ImGuiID LeftId = 0;
	ImGuiID RightId = 0;
	ImGui::DockBuilderSplitNode(Viewports->DockId, ImGuiDir_Left, 0.22f, &LeftId, &RightId);
	ImGui::DockBuilderDockWindow(WindowName, LeftId);
	ImGui::DockBuilderFinish(ImGui::DockNodeGetRootNode(Viewports->DockNode)->ID);
}

void FLandscapeModePanel::OnRender()
{
	TargetLandscape = TargetResolver ? TargetResolver() : nullptr;
	InitDockLayout();
	if (bFocusNextFrame)
	{
		ImGui::SetNextWindowFocus();
		bFocusNextFrame = false;
	}

	const bool bVisible = ImGui::Begin(WindowName, GetOpenFlag());
	bFocused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
	if (bVisible)
	{
		DrawContents(TargetLandscape);
	}
	ImGui::End();

	ProcessPendingHeightmapImport();
	ProcessPendingSplatMap();
	ProcessPendingLayers();
	ProcessPendingLayerAction();
	ProcessPendingManageAction();
}

void FLandscapeModePanel::DrawContents(ALandscapeProxy* Landscape)
{
	DrawTabSelector();
	DrawToolGrid();

	if (!Landscape)
	{
		ImGui::Spacing();
		ImGui::PushStyleColor(ImGuiCol_Text, EditorColor::Warning);
		ImGui::TextWrapped("No landscape in the level. Add one from the Add menu (Other > Landscape).");
		ImGui::PopStyleColor();
		return;
	}
	ImGui::TextDisabled("Editing: %s", Landscape->GetFName().ToString().c_str());

	switch (GLandscapeEdMode.GetTab())
	{
	case ELandscapeEdTab::Manage:
		DrawManageTab(Landscape);
		break;
	case ELandscapeEdTab::Sculpt:
		DrawToolSettings();
		DrawBrushSettings();
		break;
	case ELandscapeEdTab::Paint:
		DrawToolSettings();
		DrawBrushSettings();
		DrawPaintTab(Landscape);
		break;
	default:
		break;
	}
}

// UE 패널 위쪽의 [Manage | Sculpt | Paint] 세그먼트 버튼
void FLandscapeModePanel::DrawTabSelector()
{
	constexpr int32 NumTabs = static_cast<int32>(ELandscapeEdTab::Count);
	const float ButtonWidth = EditorStyle::Scale(76.0f);
	const float TotalWidth = ButtonWidth * NumTabs;
	ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, (ImGui::GetContentRegionAvail().x - TotalWidth) * 0.5f));

	ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, ImGui::GetStyle().ItemSpacing.y));
	ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, EditorStyle::Scale(3.0f));
	const ELandscapeEdTab Current = GLandscapeEdMode.GetTab();
	for (int32 i = 0; i < NumTabs; ++i)
	{
		const ELandscapeEdTab Tab = static_cast<ELandscapeEdTab>(i);
		if (i > 0)
		{
			ImGui::SameLine();
		}
		const bool bSelected = Tab == Current;
		ImGui::PushStyleColor(ImGuiCol_Button, bSelected ? EditorColor::BgHeader : EditorColor::BgDeepest);
		ImGui::PushStyleColor(ImGuiCol_Text, bSelected ? EditorColor::TextPrimary : EditorColor::TextMuted);
		if (ImGui::Button(GetLandscapeTabName(Tab), ImVec2(ButtonWidth, 0.0f)))
		{
			GLandscapeEdMode.SetTab(Tab);
		}
		ImGui::PopStyleColor(2);
	}
	ImGui::PopStyleVar(2);
	ImGui::Spacing();
}

// UE 도구 줄: 아이콘 + 아래 라벨, 지금 도구는 강조색. 폭에 맞춰 줄을 바꾼다
void FLandscapeModePanel::DrawToolGrid()
{
	const TArray<FToolEntry> Tools = GetTabTools(GLandscapeEdMode.GetTab());
	const ImVec2 CellSize(EditorStyle::Scale(66.0f), EditorStyle::Scale(58.0f));
	const float IconSide = EditorStyle::Scale(28.0f);
	const float Spacing = EditorStyle::Scale(4.0f);
	const float AvailWidth = ImGui::GetContentRegionAvail().x;
	const int32 PerRow = std::max(1, static_cast<int32>((AvailWidth + Spacing) / (CellSize.x + Spacing)));

	ImDrawList* DL = ImGui::GetWindowDrawList();
	for (int32 i = 0; i < Tools.Num(); ++i)
	{
		if (i % PerRow != 0)
		{
			ImGui::SameLine(0.0f, Spacing);
		}
		const FToolEntry& Tool = Tools[i];
		ImGui::PushID(i);
		const ImVec2 Min = ImGui::GetCursorScreenPos();
		const bool bClicked = ImGui::InvisibleButton("##Tool", CellSize);
		const bool bHovered = ImGui::IsItemHovered();
		const bool bSelected = GLandscapeEdMode.ToolMode == Tool.Mode;
		const ImVec2 Max(Min.x + CellSize.x, Min.y + CellSize.y);
		if (bSelected || bHovered)
		{
			DL->AddRectFilled(Min, Max, bSelected ? EditorColor::Accent : EditorColor::BgElevatedAlt, EditorStyle::Scale(3.0f));
		}
		const float IconX = Min.x + (CellSize.x - IconSide) * 0.5f;
		const float IconY = Min.y + EditorStyle::Scale(6.0f);
		if (const ImTextureID Texture = ViewportToolbarWidgets::GetIconAt("Landscape", Tool.Icon); Texture != ImTextureID_Invalid)
		{
			DL->AddImage(Texture, ImVec2(IconX, IconY), ImVec2(IconX + IconSide, IconY + IconSide));
		}
		const char* Label = GetLandscapeToolName(Tool.Mode);
		const ImVec2 LabelSize = ImGui::CalcTextSize(Label);
		DL->AddText(ImVec2(Min.x + (CellSize.x - LabelSize.x) * 0.5f, Max.y - LabelSize.y - EditorStyle::Scale(4.0f)),
			bSelected ? EditorColor::TextPrimary : EditorColor::TextSecondary, Label);
		if (bHovered)
		{
			ImGui::SetTooltip("%s", GetLandscapeToolHint(Tool.Mode));
		}
		if (bClicked)
		{
			GLandscapeEdMode.SetTool(Tool.Mode);
		}
		ImGui::PopID();
	}
	ImGui::Spacing();
}

void FLandscapeModePanel::DrawToolSettings()
{
	if (!SectionHeader("Tool Settings"))
	{
		return;
	}
	if (BeginGrid("ToolSettings"))
	{
		GridRow("Tool Strength");
		ImGui::SliderFloat("##ToolStrength", &GLandscapeEdMode.ToolStrength, FLandscapeEdMode::MinToolStrength, FLandscapeEdMode::MaxToolStrength, "%.2f");
		// UE Use Target Value: Paint 도구가 더하지 않고 이 값 쪽으로 칠한다
		if (GLandscapeEdMode.ToolMode == ELandscapeToolMode::Paint)
		{
			GridRow("Use Target Value");
			ImGui::Checkbox("##UseTargetValue", &GLandscapeEdMode.bUseTargetValue);
			GridRow("Target Value");
			ImGui::BeginDisabled(!GLandscapeEdMode.bUseTargetValue);
			ImGui::SliderFloat("##TargetValue", &GLandscapeEdMode.TargetValue, 0.0f, 1.0f, "%.2f");
			ImGui::EndDisabled();
		}
		ImGui::EndTable();
	}
	ImGui::TextDisabled("%s", GetLandscapeToolHint(GLandscapeEdMode.ToolMode));
}

// UE Brush Settings: 브러시 도구가 모두 같이 쓴다 (탭을 바꿔도 값이 그대로)
void FLandscapeModePanel::DrawBrushSettings()
{
	if (!SectionHeader("Brush Settings"))
	{
		return;
	}
	if (BeginGrid("BrushSettings"))
	{
		GridRow("Brush Size");
		ImGui::SliderFloat("##BrushSize", &GLandscapeEdMode.BrushRadius, FLandscapeEdMode::MinBrushRadius, FLandscapeEdMode::MaxBrushRadius, "%.1f", ImGuiSliderFlags_Logarithmic);
		GridRow("Brush Falloff");
		ImGui::SliderFloat("##BrushFalloff", &GLandscapeEdMode.BrushFalloff, 0.0f, 1.0f, "%.2f");
		// UE Brush Falloff 모양 4종 (Sculpt·Paint 모두). 아이콘은 UE Editor/Slate/Icons/Landscape/Landscape_Falloff*_x40.png
		// 순서는 ELandscapeFalloffType과 같아야 한다
		GridRow("Falloff Type");
		{
			struct FFalloffEntry { const char* Icon; const char* Label; const char* Tooltip; };
			static constexpr FFalloffEntry Entries[] = {
				{ "FalloffSmooth",    "Smooth", "Smooth: smoothstep falloff" },
				{ "FalloffLinear",    "Linear", "Linear: straight falloff" },
				{ "FalloffSpherical", "Sphere", "Spherical: stays strong, drops near the edge" },
				{ "FalloffTip",       "Tip",    "Tip: strong only near the center" },
			};
			const float IconSide = EditorStyle::Scale(20.0f);
			for (int32 i = 0; i < 4; ++i)
			{
				if (i > 0)
				{
					ImGui::SameLine();
				}
				ImGui::PushID(i);
				const bool bSelected = static_cast<int32>(GLandscapeEdMode.FalloffType) == i;
				EditorStyle::PushSelectedButton(bSelected);
				bool bClicked = false;
				if (const ImTextureID Icon = ViewportToolbarWidgets::GetIconAt("Landscape", Entries[i].Icon); Icon != ImTextureID_Invalid)
				{
					bClicked = ImGui::ImageButton("##Falloff", Icon, ImVec2(IconSide, IconSide));
				}
				else
				{
					// 아이콘 파일이 없으면 글자 버튼으로 (예전 동작)
					bClicked = ImGui::Button(Entries[i].Label);
				}
				EditorStyle::PopSelectedButton(bSelected);
				if (ImGui::IsItemHovered())
				{
					ImGui::SetTooltip("%s", Entries[i].Tooltip);
				}
				if (bClicked)
				{
					GLandscapeEdMode.FalloffType = static_cast<ELandscapeFalloffType>(i);
				}
				ImGui::PopID();
			}
		}
		ImGui::EndTable();
	}
	ImGui::TextDisabled("[ / ] size   Shift+[ / ] strength   1-4 tools");
}

void FLandscapeModePanel::DrawManageTab(ALandscapeProxy* Landscape)
{
	if (SectionHeader("Landscape"))
	{
		if (BeginGrid("LandscapeInfo"))
		{
			GridRow("Components");
			ImGui::Text("%d", Landscape->LandscapeComponents.Num());
			GridRow("Component Size");
			ImGui::Text("%d quads", Landscape->ComponentSizeQuads);
			ImGui::EndTable();
		}
	}

	if (SectionHeader("Import"))
	{
		if (BeginGrid("LandscapeImport"))
		{
			GridRow("Heightmap");
			ImGui::Button("Drop .r16 / .raw", ImVec2(-FLT_MIN, 0.0f));
			if (ImGui::BeginDragDropTarget())
			{
				if (const ImGuiPayload* Payload = ImGui::AcceptDragDropPayload(EditorDragDrop::Heightmap))
				{
					PendingHeightmapLandscape = Landscape;
					PendingHeightmapPath = static_cast<const char*>(Payload->Data);
				}
				ImGui::EndDragDropTarget();
			}
			ImGui::EndTable();
		}
		DrawStatusText(HeightmapImportMessage, bHeightmapImportError);
	}

	DrawNewLandscape(Landscape);
	DrawExport(Landscape);
}

void FLandscapeModePanel::DrawPaintTab(ALandscapeProxy* Landscape)
{
	const ULandscapeLayerInfoObject* PaintLayer = GLandscapeEdMode.GetPaintLayer(Landscape);
	if (!PaintLayer)
	{
		ImGui::PushStyleColor(ImGuiCol_Text, EditorColor::Warning);
		ImGui::TextWrapped("Pick a paint layer in Target Layers below");
		ImGui::PopStyleColor();
	}
	DrawSplatSlot(Landscape);
	DrawTargetLayers(Landscape);
}

void FLandscapeModePanel::DrawSplatSlot(ALandscapeProxy* Landscape)
{
	if (!SectionHeader("Layer Weights"))
	{
		return;
	}
	if (BeginGrid("LandscapeSplat"))
	{
		GridRow("Splat Map");
		const bool bHasSplat = Landscape->SplatSource == ELandscapeSplatSource::Texture && !Landscape->SplatMapPath.empty();
		const FString SplatLabel = (bHasSplat
			? FPaths::ToUtf8(FPaths::FromUtf8(Landscape->SplatMapPath).filename())
			: FString("Drop .png (Auto)")) + "##SplatDrop";
		const float ClearWidth = ImGui::GetFrameHeight();
		ImGui::Button(SplatLabel.c_str(), ImVec2(bHasSplat ? -(ClearWidth + ImGui::GetStyle().ItemSpacing.x) : -FLT_MIN, 0.0f));
		if (bHasSplat && ImGui::IsItemHovered())
		{
			ImGui::SetTooltip("%s", Landscape->SplatMapPath.c_str());
		}
		if (ImGui::BeginDragDropTarget())
		{
			if (const ImGuiPayload* Payload = ImGui::AcceptDragDropPayload(EditorDragDrop::Texture))
			{
				if (const UTexture2D* Dropped = *static_cast<UTexture2D* const*>(Payload->Data))
				{
					PendingSplatLandscape = Landscape;
					PendingSplatPath = Dropped->GetPath();
				}
			}
			ImGui::EndDragDropTarget();
		}
		if (bHasSplat)
		{
			ImGui::SameLine();
			if (ImGui::Button("X##ClearSplat", ImVec2(ClearWidth, 0.0f)))
			{
				PendingSplatLandscape = Landscape;
				PendingSplatPath.clear();
			}
		}

		// UE와 같이 Splat은 한 번 굽는 원본이다. 굽고 나면 레이어 가중치(씬에 저장)가 원본이 되고, 브러시로 고친다
		GridRow("Bake");
		if (ImGui::Button("Bake Splat to Layers", ImVec2(-FLT_MIN, 0.0f)))
		{
			PendingLayerActionLandscape = Landscape;
			PendingLayerAction = ELayerAction::Bake;
		}
		if (ImGui::IsItemHovered())
		{
			ImGui::SetTooltip("Overwrite all painted weights with the Auto/PNG splat (R,G,B,A -> layers 1-4)");
		}
		ImGui::EndTable();
	}
	DrawStatusText(LayerActionMessage, bLayerActionError);
}

// UE Target Layers 목록: 레이어 정보(.layerinfo) 에셋을 끌어다 놓아 추가/교체하고, 레이어 자체 설정(이름·디버그 색)도 여기서 고친다
void FLandscapeModePanel::DrawTargetLayers(ALandscapeProxy* Landscape)
{
	if (!SectionHeader("Target Layers"))
	{
		return;
	}
	ImGui::TextDisabled("R,G,B,A of the Auto/PNG splat fill layers 1-4");

	auto AcceptLayerInfoDrop = [](FString& OutPath)
	{
		bool bDropped = false;
		if (ImGui::BeginDragDropTarget())
		{
			if (const ImGuiPayload* Payload = ImGui::AcceptDragDropPayload(EditorDragDrop::LandscapeLayerInfo))
			{
				OutPath = static_cast<const char*>(Payload->Data);
				bDropped = true;
			}
			ImGui::EndDragDropTarget();
		}
		return bDropped;
	};

	const float ClearWidth = ImGui::GetFrameHeight();
	for (int32 Index = 0; Index < Landscape->TargetLayers.Num(); ++Index)
	{
		ULandscapeLayerInfoObject* Info = Landscape->TargetLayers[Index];
		ImGui::PushID(Index);

		// 칠할 레이어를 고르는 줄 (UE처럼 썸네일 + 이름, 선택된 레이어를 강조)
		const bool bPaintTarget = GLandscapeEdMode.LayerIndex == Index;
		const float ThumbSide = EditorStyle::Scale(40.0f);
		DrawLayerThumbnail(Info, ThumbSide);
		ImGui::SameLine();
		const FString Label = std::format("{}. {}", Index + 1, Info ? Info->LayerName : FString("(None - drop .layerinfo)"));
		EditorStyle::PushSelectedButton(bPaintTarget);
		if (ImGui::Button(Label.c_str(), ImVec2(-(ClearWidth + ImGui::GetStyle().ItemSpacing.x), ThumbSide)) && Info)
		{
			GLandscapeEdMode.LayerIndex = Index;
		}
		EditorStyle::PopSelectedButton(bPaintTarget);
		if (Info && ImGui::IsItemHovered())
		{
			ImGui::SetTooltip("Click to paint this layer\n%s", Info->GetAssetPath().c_str());
		}
		FString DroppedPath;
		if (AcceptLayerInfoDrop(DroppedPath))
		{
			PendingLayerLandscape = Landscape;
			PendingLayerIndex = Index;
			PendingLayerPath = DroppedPath;
		}
		ImGui::SameLine();
		if (ImGui::Button("X", ImVec2(ClearWidth, ThumbSide)))
		{
			PendingLayerLandscape = Landscape;
			PendingLayerIndex = Index;
			PendingLayerPath.clear(); // 빈 경로 = 삭제
		}

		// 레이어 정보 에셋 자체의 설정 (여러 랜드스케이프가 같이 쓰는 에셋이라 바로 파일에 저장한다)
		if (Info && bPaintTarget)
		{
			ImGui::Indent();
			if (ImGui::SmallButton("Fill"))
			{
				PendingLayerActionLandscape = Landscape;
				PendingLayerAction = ELayerAction::Fill;
				PendingLayerActionInfo = Info;
			}
			if (ImGui::IsItemHovered())
			{
				ImGui::SetTooltip("Set this layer to 100%% everywhere");
			}
			ImGui::SameLine();
			ImGui::SmallButton("Drop .png to import");
			if (ImGui::BeginDragDropTarget())
			{
				if (const ImGuiPayload* Payload = ImGui::AcceptDragDropPayload(EditorDragDrop::Texture))
				{
					if (const UTexture2D* Dropped = *static_cast<UTexture2D* const*>(Payload->Data))
					{
						PendingLayerActionLandscape = Landscape;
						PendingLayerAction = ELayerAction::Import;
						PendingLayerActionInfo = Info;
						PendingLayerActionPath = Dropped->GetPath();
					}
				}
				ImGui::EndDragDropTarget();
			}
			if (ImGui::IsItemHovered())
			{
				ImGui::SetTooltip("Grayscale image (R channel) = this layer's weight");
			}

			char NameBuffer[64]{};
			strncpy_s(NameBuffer, Info->LayerName.c_str(), _TRUNCATE);
			if (ImGui::InputText("Layer Name", NameBuffer, sizeof(NameBuffer)))
			{
				Info->LayerName = NameBuffer;
				Landscape->RefreshLayerRenderState(); // 그래프 노드 이름과 다시 짝짓는다
			}
			if (ImGui::IsItemDeactivatedAfterEdit())
			{
				Info->Save();
			}
			if (ImGui::ColorEdit3("Debug Color", Info->LayerUsageDebugColor.RGBA))
			{
				Landscape->RefreshLayerRenderState();
			}
			if (ImGui::IsItemDeactivatedAfterEdit())
			{
				Info->Save();
			}
			const int32 OldArea = Info->NavigationAreaId;
			const bool bOldNoWeightBlend = Info->bNoWeightBlend;
			const bool bOldUseIndependentWeight = Info->bUseNoWeightBlendForNavigation;
			bool bNavigationChanged = ImGui::Checkbox("No Weight Blend", &Info->bNoWeightBlend);
			bNavigationChanged |= NavigationEditorWidgets::DrawAreaPicker("Navigation Area", Info->NavigationAreaId);
			if (ImGui::IsItemHovered())
				ImGui::SetTooltip("Saved on the layer asset and shared by all Landscapes using it.");
			if (Info->bNoWeightBlend)
				bNavigationChanged |= ImGui::Checkbox("Use for Navigation", &Info->bUseNoWeightBlendForNavigation);
			if (bNavigationChanged)
			{
				if (Info->Save())
				{
					UAssetManager::NotifyLandscapeNavigationMappingChanged();
					if (UWorld* World = Landscape->GetWorld())
						World->GetNavigationSystem().RefreshBakeInputs(*World);
					if (Info->bNoWeightBlend != bOldNoWeightBlend)
						PendingLayerRebuildLandscape = Landscape;
					LayerActionMessage.clear();
				}
				else
				{
					Info->NavigationAreaId = OldArea;
					Info->bNoWeightBlend = bOldNoWeightBlend;
					Info->bUseNoWeightBlendForNavigation = bOldUseIndependentWeight;
					LayerActionMessage = "Could not save the Landscape Layer Info asset.";
					bLayerActionError = true;
				}
			}
			ImGui::Unindent();
		}
		ImGui::PopID();
	}

	ImGui::Button("+ Drop .layerinfo to add", ImVec2(-FLT_MIN, 0.0f));
	FString DroppedPath;
	if (AcceptLayerInfoDrop(DroppedPath))
	{
		PendingLayerLandscape = Landscape;
		PendingLayerIndex = Landscape->TargetLayers.Num(); // 끝에 추가
		PendingLayerPath = DroppedPath;
	}
}

// UE Manage > New: 평평한 랜드스케이프. 이미 컴포넌트가 있으면 확인을 받고 갈아엎는다
void FLandscapeModePanel::DrawNewLandscape(ALandscapeProxy* Landscape)
{
	if (!SectionHeader("New Landscape"))
	{
		return;
	}
	if (BeginGrid("NewLandscape"))
	{
		GridRow("Section Size");
		ImGui::Combo("##SectionSize", &NewComponentSizeIndex, NewComponentSizeLabels, IM_ARRAYSIZE(NewComponentSizeLabels));
		GridRow("Number of Components");
		int Count[2] = { NewComponentsX, NewComponentsY };
		if (ImGui::InputInt2("##NumComponents", Count))
		{
			NewComponentsX = std::clamp(Count[0], 1, 32);
			NewComponentsY = std::clamp(Count[1], 1, 32);
		}
		GridRow("Overall Resolution");
		const int32 CSQ = NewComponentSizes[NewComponentSizeIndex];
		ImGui::Text("%d x %d", NewComponentsX * CSQ + 1, NewComponentsY * CSQ + 1);
		ImGui::EndTable();
	}

	const int32 NumExisting = Landscape->LandscapeComponents.Num();
	if (ImGui::Button(NumExisting > 0 ? "Replace with Flat Landscape" : "Create Flat Landscape", ImVec2(-FLT_MIN, 0.0f)))
	{
		if (NumExisting > 0)
		{
			ImGui::OpenPopup("Replace Landscape?");
		}
		else
		{
			PendingManageLandscape = Landscape;
			PendingManageAction = EManageAction::CreateFlat;
		}
	}
	if (ImGui::BeginPopupModal("Replace Landscape?", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
	{
		ImGui::Text("Delete all %d components (heights and painted layers)\nand create a flat landscape? This cannot be undone.", NumExisting);
		if (ImGui::Button("Replace"))
		{
			PendingManageLandscape = Landscape;
			PendingManageAction = EManageAction::CreateFlat;
			ImGui::CloseCurrentPopup();
		}
		ImGui::SameLine();
		if (ImGui::Button("Cancel"))
		{
			ImGui::CloseCurrentPopup();
		}
		ImGui::EndPopup();
	}
}

// UE Manage > Import/Export의 Export 쪽. Content/Landscape/Export에 저장해서 콘텐츠 드로어로 다시 끌어다 쓸 수 있게 한다
void FLandscapeModePanel::DrawExport(ALandscapeProxy* Landscape)
{
	if (!SectionHeader("Export"))
	{
		return;
	}
	ImGui::TextDisabled("Saved to Content/Landscape/Export");
	if (ImGui::Button("Export Heightmap (.r16)", ImVec2(-FLT_MIN, 0.0f)))
	{
		PendingManageLandscape = Landscape;
		PendingManageAction = EManageAction::ExportHeightmap;
	}
	if (ImGui::Button("Export Layer Weights (.png)", ImVec2(-FLT_MIN, 0.0f)))
	{
		PendingManageLandscape = Landscape;
		PendingManageAction = EManageAction::ExportLayers;
	}
	DrawStatusText(ManageMessage, bManageError);
}

void FLandscapeModePanel::ProcessPendingManageAction()
{
	if (!PendingManageLandscape || PendingManageAction == EManageAction::None)
	{
		return;
	}
	ALandscapeProxy* Landscape = PendingManageLandscape;
	const EManageAction Action = PendingManageAction;
	PendingManageLandscape = nullptr;
	PendingManageAction = EManageAction::None;
	if (!IsCurrentTarget(Landscape))
	{
		return;
	}

	bManageError = false;
	const std::filesystem::path ExportDir = FPaths::ProjectContentDir() / "Landscape" / "Export";
	const FString BaseName = Landscape->GetFName().ToString();
	switch (Action)
	{
	case EManageAction::CreateFlat:
		Landscape->CreateFlat(NewComponentSizes[NewComponentSizeIndex], NewComponentsX, NewComponentsY);
		ManageMessage = std::format("Created {} x {} components ({} quads each)", NewComponentsX, NewComponentsY, NewComponentSizes[NewComponentSizeIndex]);
		if (OnHeightmapImported)
		{
			OnHeightmapImported(Landscape); // 컴포넌트가 모두 새로 만들어졌다 → 선택을 루트로
		}
		break;
	case EManageAction::ExportHeightmap:
		bManageError = !ExportHeightmapR16(*Landscape, ExportDir / FPaths::FromUtf8(BaseName + "_Heightmap.r16"), ManageMessage);
		break;
	case EManageAction::ExportLayers:
	{
		int32 NumWritten = 0;
		for (const ULandscapeLayerInfoObject* Layer : Landscape->TargetLayers)
		{
			if (!Layer)
			{
				continue;
			}
			FString Error;
			if (!ExportLayerPng(*Landscape, Layer, ExportDir / FPaths::FromUtf8(BaseName + "_" + Layer->LayerName + ".png"), Error))
			{
				ManageMessage = Error;
				bManageError = true;
				break;
			}
			++NumWritten;
		}
		if (!bManageError)
		{
			ManageMessage = NumWritten > 0 ? std::format("Exported {} layer(s)", NumWritten) : FString("No target layers to export");
		}
		break;
	}
	default:
		break;
	}
	if (bManageError)
	{
		KRS_LOG(Warning, "[Landscape] {}", ManageMessage);
	}
	else
	{
		KRS_LOG(Info, "[Landscape] {}", ManageMessage);
	}
}

void FLandscapeModePanel::ProcessPendingLayers()
{
	if (ALandscapeProxy* Landscape = PendingLayerRebuildLandscape)
	{
		PendingLayerRebuildLandscape = nullptr;
		if (IsCurrentTarget(Landscape))
		{
			// No Weight Blend는 앞으로의 붓질·임포트 규칙만 바꾼다. 이미 칠한 가중치는 그대로 (UE와 같음)
			Landscape->RefreshLayerRenderState();
		}
	}

	if (!PendingLayerLandscape)
	{
		return;
	}
	ALandscapeProxy* Landscape = PendingLayerLandscape;
	const int32 Index = PendingLayerIndex;
	const FString Path = std::move(PendingLayerPath);
	PendingLayerLandscape = nullptr;
	PendingLayerIndex = -1;
	PendingLayerPath.clear();

	if (!IsCurrentTarget(Landscape) || Index < 0 || Index > Landscape->TargetLayers.Num())
	{
		return;
	}

	ULandscapeLayerInfoObject* Info = nullptr;
	if (!Path.empty())
	{
		Info = UAssetManager::LoadLandscapeLayerInfo(Path);
		if (!Info)
		{
			KRS_LOG(Warning, "Landscape: cannot load layer info {}", Path);
			return;
		}
		for (int32 i = 0; i < Landscape->TargetLayers.Num(); ++i)
		{
			if (i != Index && Landscape->TargetLayers[i] == Info)
			{
				KRS_LOG(Warning, "Landscape: layer '{}' is already in Target Layers", Info->LayerName);
				return;
			}
		}
	}

	// 슬롯을 바꾸면 칠한 가중치가 새 레이어로 옮겨 가고(UE Replace), 지우면 그 레이어의 가중치도 지운다(UE Delete).
	// 추가는 가중치를 건드리지 않는다: 새 레이어는 칠하거나 Fill/Import/Bake하기 전까지 0이다
	if (Index == Landscape->TargetLayers.Num())
	{
		Landscape->TargetLayers.Add(Info);
	}
	else if (Info)
	{
		ULandscapeLayerInfoObject* Old = Landscape->TargetLayers[Index];
		Landscape->TargetLayers[Index] = Info;
		Landscape->ReplaceLayerInfo(Old, Info);
	}
	else
	{
		ULandscapeLayerInfoObject* Old = Landscape->TargetLayers[Index];
		Landscape->TargetLayers.RemoveAt(Index);
		Landscape->ReplaceLayerInfo(Old, nullptr);
		if (GLandscapeEdMode.LayerIndex >= Landscape->TargetLayers.Num())
		{
			GLandscapeEdMode.LayerIndex = std::max(0, Landscape->TargetLayers.Num() - 1);
		}
	}
	Landscape->RefreshLayerRenderState();
	KRS_LOG(Info, "Landscape target layers: {}", Landscape->TargetLayers.Num());
}

void FLandscapeModePanel::ProcessPendingLayerAction()
{
	if (!PendingLayerActionLandscape || PendingLayerAction == ELayerAction::None)
	{
		return;
	}
	ALandscapeProxy* Landscape = PendingLayerActionLandscape;
	const ELayerAction Action = PendingLayerAction;
	ULandscapeLayerInfoObject* Info = PendingLayerActionInfo;
	const FString Path = std::move(PendingLayerActionPath);
	PendingLayerActionLandscape = nullptr;
	PendingLayerAction = ELayerAction::None;
	PendingLayerActionInfo = nullptr;
	PendingLayerActionPath.clear();

	if (!IsCurrentTarget(Landscape))
	{
		return;
	}

	// 컴포넌트 수천 개를 한꺼번에 바꾸는 작업이라 Undo에는 올리지 않는다 (붓질은 획 단위로 Undo된다)
	bLayerActionError = false;
	switch (Action)
	{
	case ELayerAction::Bake:
		Landscape->BakeSplatToWeightmaps();
		LayerActionMessage = Landscape->SplatSource == ELandscapeSplatSource::Texture && !Landscape->SplatMapPath.empty()
			? std::format("Baked splat map {}", FPaths::ToUtf8(FPaths::FromUtf8(Landscape->SplatMapPath).filename()))
			: FString("Baked Auto splat");
		break;
	case ELayerAction::Fill:
		if (Info)
		{
			Landscape->FillLayer(Info);
			LayerActionMessage = std::format("Filled layer {}", Info->LayerName);
		}
		break;
	case ELayerAction::Import:
		if (Info)
		{
			FString Error;
			if (Landscape->ImportLayerWeightmap(Info, Path, Error))
			{
				LayerActionMessage = std::format("Imported {} into {}", FPaths::ToUtf8(FPaths::FromUtf8(Path).filename()), Info->LayerName);
			}
			else
			{
				LayerActionMessage = Error;
				bLayerActionError = true;
				KRS_LOG(Warning, "{}", Error);
			}
		}
		break;
	default:
		break;
	}
}

void FLandscapeModePanel::ProcessPendingSplatMap()
{
	if (!PendingSplatLandscape)
	{
		return;
	}
	ALandscapeProxy* Landscape = PendingSplatLandscape;
	const FString Path = std::move(PendingSplatPath);
	PendingSplatLandscape = nullptr;
	PendingSplatPath.clear();

	if (!IsCurrentTarget(Landscape))
	{
		return;
	}
	Landscape->SetSplatMap(Path);
	KRS_LOG(Info, "Landscape splat map: {}", Path.empty() ? FString("Auto") : Path);
}

void FLandscapeModePanel::ProcessPendingHeightmapImport()
{
	if (!PendingHeightmapLandscape)
	{
		return;
	}
	ALandscapeProxy* Landscape = PendingHeightmapLandscape;
	const FString Path = std::move(PendingHeightmapPath);
	PendingHeightmapLandscape = nullptr;
	PendingHeightmapPath.clear();

	if (!IsCurrentTarget(Landscape))
	{
		return;
	}

	FString Error;
	if (!LandscapeHeightmapImport::ImportFromFile(*Landscape, FPaths::FromUtf8(Path), Error))
	{
		HeightmapImportMessage = Error;
		bHeightmapImportError = true;
		KRS_LOG(Warning, "{}", Error);
		return;
	}

	const FString FileName = FPaths::ToUtf8(FPaths::FromUtf8(Path).filename());
	HeightmapImportMessage = std::format("Imported {} ({} components)", FileName, Landscape->LandscapeComponents.Num());
	bHeightmapImportError = false;
	KRS_LOG(Info, "Landscape heightmap imported: {}", Path);

	if (OnHeightmapImported)
	{
		OnHeightmapImported(Landscape);
	}
}
