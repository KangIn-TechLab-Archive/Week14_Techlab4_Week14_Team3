#include "EnginePCH.h"
#include "Editor/EditorUI/EditorStyle.h"
#include "Editor/Viewports/ViewportsPanel.h"
#include "Editor/Settings/EditorSettings.h"
#include "Editor/Viewports/ViewportToolbarWidgets.h"
#include "Components/SkinnedMeshComponent.h"
#include "Components/PathFollowingComponent.h"
#include "Asset/AssetManager.h"
#include "Editor/KurisuEd/Editor.h"
#include "Core/StatOverlay.h"
#include "Engine/World.h"

// UE의 표시(Show) 메뉴: 기본값 복원, 뷰포트 통계, 표시 플래그 체크 목록.
// 보이기/숨기기만 둔다. 품질·성능 옵션은 Render 메뉴가 맡는다. 모든 에디터 뷰에 함께 적용된다.
void FViewportsPanel::DrawShowMenu()
{
    if (!EditorSettings) return;
    using namespace ViewportToolbarWidgets;
    auto& Settings = EditorSettings->GetMutableSettings();

    if (IconMenuItem(nullptr, "Use Defaults", false, EIndicator::None))
    {
        const FEditorSettings Defaults{};
        Settings.bDrawPrimitives = Defaults.bDrawPrimitives;
        Settings.bShowSkeletalMesh = Defaults.bShowSkeletalMesh;
        Settings.bShowParticles = Defaults.bShowParticles;
        Settings.bDrawDecals = Defaults.bDrawDecals;
        Settings.bDrawBatchLine = Defaults.bDrawBatchLine;
        Settings.bDrawBoundingBox = Defaults.bDrawBoundingBox;
        Settings.bShowUUID = Defaults.bShowUUID;
        Settings.bDrawCascadeBounds = Defaults.bDrawCascadeBounds;
        Settings.bShowRootDebug = Defaults.bShowRootDebug;
        Settings.bShowPhysicsBodies = Defaults.bShowPhysicsBodies;
        Settings.bShowVignette = Defaults.bShowVignette;
        Settings.bShowCameraOverlay = Defaults.bShowCameraOverlay;
		Settings.bShowNavigation = Defaults.bShowNavigation;
		Settings.bShowNavigationPath = Defaults.bShowNavigationPath;
		Settings.NavigationAgentSelection = Defaults.NavigationAgentSelection;
		Settings.NavigationPresetId = {};
		Settings.NavigationDrawMode = Defaults.NavigationDrawMode;
		Settings.NavigationPathWidthPx = Defaults.NavigationPathWidthPx;
    }

    const auto BeginShowIconMenu = [](const char* IconName, const char* Label)
    {
        // 서브메뉴가 열려도 아이콘은 부모 팝업의 메뉴 행에 그린다.
        ImDrawList* ParentDrawList = ImGui::GetWindowDrawList();
        const FString PaddedLabel = FString("      ") + Label;
        const bool bOpen = ImGui::BeginMenu(PaddedLabel.c_str());

        if (const ImTextureID Icon = GetIcon(IconName); Icon != ImTextureID_Invalid)
        {
            const ImVec2 Min = ImGui::GetItemRectMin();
            const ImVec2 Max = ImGui::GetItemRectMax();
            const float Size = IconSize();
            const float X = Min.x + EditorStyle::Scale(2.0f);
            const float Y = (Min.y + Max.y - Size) * 0.5f;
            ParentDrawList->AddImage(Icon, { X, Y }, { X + Size, Y + Size },
                { 0, 0 }, { 1, 1 }, EditorColor::TextSecondary);
        }

        return bOpen;
    };

    // 뷰포트 통계: 콘솔의 stat 명령과 같은 상태를 켜고 끈다.
    if (BeginShowIconMenu("Stats", "Viewport Stats"))
    {
        struct FStatItem { const char* Label; const char* Command; EStatFlags Flag; };
        const FStatItem Stats[] = {
            { "FPS", "stat fps", EStatFlags::FPS },
            { "Memory", "stat memory", EStatFlags::Memory },
            { "Profile", "stat profile", EStatFlags::Profile },
            { "Light", "stat light", EStatFlags::Light },
            { "Decal", "stat decal", EStatFlags::Decal },
            { "Skinning", "stat skinning", EStatFlags::Skinning },
            { "Particle", "stat particle", EStatFlags::Particle },
            { "Physics", "stat physics", EStatFlags::Physics },
            { "Landscape", "stat landscape", EStatFlags::Landscape },
        };
        FString Message;
        if (IconMenuItem(nullptr, "Hide All", false, EIndicator::None))
            FStatOverlay::ExecCommand("stat none", Message);
        SectionHeader("Common Stats");
        for (const FStatItem& Stat : Stats)
            if (IconMenuItem(nullptr, Stat.Label, FStatOverlay::IsEnabled(Stat.Flag), EIndicator::Check))
                FStatOverlay::ExecCommand(Stat.Command, Message);
        ImGui::EndMenu();
    }

    auto Flag = [](const char* Icon, const char* Label, bool& bValue)
    {
        if (IconMenuItem(Icon, Label, bValue, EIndicator::Check)) bValue = !bValue;
    };
    SectionHeader("Common Show Flags");
    Flag("Bounds", "Bounding Boxes", Settings.bDrawBoundingBox);
    Flag("Decals", "Decals", Settings.bDrawDecals);
    Flag("Grid", "Grid", Settings.bDrawBatchLine);
    Flag("Particles", "Particles", Settings.bShowParticles);
    Flag("SkeletalMesh", "Skeletal Meshes", Settings.bShowSkeletalMesh);
    Flag("StaticMesh", "Static Meshes", Settings.bDrawPrimitives);
    if (BeginShowIconMenu("Navigation", "Navigation"))
    {
        Flag(nullptr, "Show Navigation", Settings.bShowNavigation);
        Flag(nullptr, "Show Path", Settings.bShowNavigationPath);

        const auto* Navigation = World ? &World->GetNavigationSystem() : nullptr;
        FGuid DisplayPreset;
        const char* AgentLabel = "Default";
        switch (Settings.NavigationAgentSelection)
        {
        case ENavDebugAgentSelection::Default:
            if (Navigation)
                DisplayPreset = Navigation->GetSettings().DefaultPresetId;
            break;
        case ENavDebugAgentSelection::Preset:
            DisplayPreset = Settings.NavigationPresetId;
            if (const auto* Preset = Navigation ? Navigation->FindPreset(DisplayPreset) : nullptr)
                AgentLabel = Preset->Name.c_str();
            else
                AgentLabel = "Missing Preset";
            break;
        case ENavDebugAgentSelection::All:
            AgentLabel = "All";
            break;
        case ENavDebugAgentSelection::SelectedCharacter:
            AgentLabel = "Selected Character";
            if (const auto* Follower = GEditor ? GEditor->GetSelectedNavigationFollower(World) : nullptr)
                DisplayPreset = Follower->GetResolvedNavData().Handle.PresetId;
            break;
        }
        if (ImGui::BeginCombo("Agent", AgentLabel))
        {
            const auto Option = [&](const char* Label, ENavDebugAgentSelection Mode)
            {
                if (ImGui::Selectable(Label, Mode == Settings.NavigationAgentSelection))
                    Settings.NavigationAgentSelection = Mode;
            };
            Option("Default", ENavDebugAgentSelection::Default);
            Option("All", ENavDebugAgentSelection::All);
            Option("Selected Character", ENavDebugAgentSelection::SelectedCharacter);
            if (Navigation)
            {
                ImGui::Separator();
                for (const auto& Preset : Navigation->GetSettings().Presets)
                {
                    ImGui::PushID(Preset.Id.ToString().c_str());
                    if (ImGui::Selectable(Preset.Name.c_str(), Settings.NavigationAgentSelection ==
                        ENavDebugAgentSelection::Preset && Settings.NavigationPresetId == Preset.Id))
                    {
                        Settings.NavigationAgentSelection = ENavDebugAgentSelection::Preset;
                        Settings.NavigationPresetId = Preset.Id;
                    }
                    ImGui::PopID();
                }
            }
            ImGui::EndCombo();
        }

        ImGui::SetNextItemWidth(EditorStyle::Scale(120.0f));
        ImGui::SliderFloat("Path Width", &Settings.NavigationPathWidthPx,
            FSceneRenderOptions::MinNavigationPathWidthPx, FSceneRenderOptions::MaxNavigationPathWidthPx,
            "%.1f px", ImGuiSliderFlags_AlwaysClamp);
        ImGui::Separator();

        const auto* Capture = Navigation && DisplayPreset.IsValid() ? Navigation->GetBuildDebugData(DisplayPreset) : nullptr;

        const auto HasMode = [Capture](ENavMeshDrawMode Mode)
            {
                return Mode == ENavMeshDrawMode::FinalNavMesh || Mode == ENavMeshDrawMode::FinalAreaColors ||
                    (Capture && Capture->HasStage(Mode));
            };

        const ENavMeshDrawMode ActiveMode = HasMode(Settings.NavigationDrawMode)
            ? Settings.NavigationDrawMode
            : ENavMeshDrawMode::FinalNavMesh;

        struct FModeItem
        {
            const char* Label;
            ENavMeshDrawMode Mode;
        };

        constexpr FModeItem Items[] = {
            { "Final NavMesh", ENavMeshDrawMode::FinalNavMesh },
            { "Final NavMesh by Area", ENavMeshDrawMode::FinalAreaColors },
            { "Rasterized Voxels", ENavMeshDrawMode::RasterizedVoxels },
            { "Walkability Filter", ENavMeshDrawMode::WalkabilityFilter },
            { "Agent Radius Erosion", ENavMeshDrawMode::AgentRadiusErosion },
            { "Regions", ENavMeshDrawMode::Regions },
            { "Compact Spans by Area", ENavMeshDrawMode::CompactAreas },
            { "Contours", ENavMeshDrawMode::Contours },
            { "Polygon Mesh", ENavMeshDrawMode::PolygonMesh },
            { "Polygon Mesh by Area", ENavMeshDrawMode::PolygonAreas },
        };

        for (const FModeItem& Item : Items)
        {
            ImGui::BeginDisabled(!HasMode(Item.Mode));
            if (IconMenuItem(nullptr, Item.Label, ActiveMode == Item.Mode, EIndicator::Radio))
                Settings.NavigationDrawMode = Item.Mode;
            ImGui::EndDisabled();
        }

        const ENavMeshDrawMode SelectedMode = Settings.NavigationDrawMode;
        if (HasMode(SelectedMode) && (SelectedMode == ENavMeshDrawMode::FinalAreaColors ||
            SelectedMode == ENavMeshDrawMode::CompactAreas || SelectedMode == ENavMeshDrawMode::PolygonAreas))
        {
            if (const auto* Areas = UAssetManager::GetNavigationQueryCatalog().GetAreas())
            {
                ImGui::Separator();
                for (const auto& Area : Areas->GetDefinitions())
                {
                    if (!Area || Area->bRetired)
                        continue;
                    ImGui::PushID(Area->Id);
                    const auto& Color = Area->DebugColor;
                    ImGui::ColorButton("##AreaLegend", ImVec4(Color.X, Color.Y, Color.Z, Color.W), ImGuiColorEditFlags_NoTooltip);
                    ImGui::SameLine();
                    ImGui::Text("%d  %s", Area->Id, Area->Name.c_str());
                    ImGui::PopID();
                }
            }
        }

        if (!Capture)
        {
            ImGui::TextDisabled("Enable Build > Capture Build Debug, then build.");
        }
        else
        {
            const int32 Captured = Capture->GetTiles().Num();
            const int32 Eligible = Capture->GetTilesWithGeometry();
            ImGui::TextDisabled(
                "Captured %d of %d tiles with raster geometry", Captured, Eligible);

            if (!Capture->HasFinishedTileScan())
                ImGui::TextDisabled("Build stopped before all tiles were processed.");
            if (Eligible > Captured)
                ImGui::TextDisabled("Capture is limited to %d tiles.",
                    FNavMeshBuildDebugCapture::MaxCapturedTiles);
            if (Capture->IsVoxelPreviewLimited())
                ImGui::TextDisabled("Some captured tiles show a subset of voxel spans.");
        }

        ImGui::EndMenu();
    }
    SectionHeader("Developer");
    Flag("Cascade", "Cascade Bounds", Settings.bDrawCascadeBounds);
    Flag("Pivot", "Object UUID", Settings.bShowUUID);
    Flag("SkeletalMesh", "Physics Bodies", Settings.bShowPhysicsBodies);
    SectionHeader("PIE");
    Flag("SkeletalMesh", "Root Bone", Settings.bShowRootDebug);
    Flag("Lighting", "Vignette", Settings.bShowVignette);
    Flag("Camera", "Camera Fade / Letterbox", Settings.bShowCameraOverlay);
    ImGui::Spacing();
    ImGui::TextDisabled("Applies to all editor views");
}

// 모든 뷰에 공통인 렌더 품질·성능 옵션
void FViewportsPanel::DrawRenderMenu()
{
    if (!EditorSettings) return;
    auto& Settings = EditorSettings->GetMutableSettings();
    ImGui::TextDisabled("Applies to all editor views");
    ImGui::PushItemWidth(EditorStyle::Scale(160.0f));

    ImGui::SeparatorText("Lighting");
    const char* Models[] = { "Gouraud", "Lambert", "Phong", "Unlit" };
    int Lighting = static_cast<int>(Settings.LightingModel);
    if (ImGui::Combo("Lighting Model", &Lighting, Models, IM_ARRAYSIZE(Models)))
        Settings.LightingModel = static_cast<ELightingModel>(Lighting);
    const char* Culling[] = { "Off", "Tiled" };
    int LightCulling = static_cast<int>(Settings.LightCullingMode);
    if (ImGui::Combo("Light Culling", &LightCulling, Culling, IM_ARRAYSIZE(Culling)))
        Settings.LightCullingMode = static_cast<ELightCullingMode>(LightCulling);

    ImGui::SeparatorText("Shadows");
    ImGui::Checkbox("Cache Shadows", &Settings.bCacheShadows);
    const char* Quality[] = { "Very Low", "Low", "Medium", "High", "Very High" };
    ImGui::Combo("Directional", &Settings.DirectionalShadowMapSizeLevel, Quality, IM_ARRAYSIZE(Quality));
    ImGui::Combo("Point", &Settings.PointShadowMapSizeLevel, Quality, IM_ARRAYSIZE(Quality));
    ImGui::Combo("Spot", &Settings.SpotShadowMapSizeLevel, Quality, IM_ARRAYSIZE(Quality));
    const char* Filters[] = { "Off", "8 Samples", "16 Samples", "32 Samples", "PCSS" };
    int Filter = static_cast<int>(Settings.PcfMode);
    if (ImGui::Combo("Filter", &Filter, Filters, IM_ARRAYSIZE(Filters)))
        Settings.PcfMode = static_cast<EPcfMode>(Filter);

    ImGui::SeparatorText("Post Process");
    ImGui::Checkbox("FXAA", &Settings.bEnableFXAA);
    ImGui::Checkbox("Depth of Field", &Settings.bEnableDOF);
    ImGui::BeginDisabled(!Settings.bEnableDOF);
    ImGui::Checkbox("Visualize DOF", &Settings.bVisualizeDOF);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("PIE camera only. Near: green, in focus: black, far: blue. Brighter means a larger blur radius.");
    ImGui::EndDisabled();
    ImGui::Checkbox("Gamma Correction", &Settings.bGammaCorrection);
    ImGui::BeginDisabled(!Settings.bGammaCorrection);
    ImGui::SliderFloat("Display Gamma", &Settings.DisplayGamma, 1.0f, 3.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    ImGui::EndDisabled();

    ImGui::SeparatorText("Performance");
    const char* Decals[] = { "Off", "Linear AABB", "BVH" };
    int DecalCulling = Settings.bDecalBVHCulling ? 2 : (Settings.bDecalCulling ? 1 : 0);
    if (ImGui::Combo("Decal Broad Phase", &DecalCulling, Decals, IM_ARRAYSIZE(Decals)))
    {
        Settings.bDecalCulling = DecalCulling != 0;
        Settings.bDecalBVHCulling = DecalCulling == 2;
    }
    ImGui::Checkbox("Decal Narrow Phase (SAT)", &Settings.bDecalNarrowCulling);
    ImGui::Checkbox("Decal OBBTree", &Settings.bDecalOBBTree);
    bool GPU = USkinnedMeshComponent::bUseGPUSkinning;
    if (ImGui::Checkbox("GPU Skinning", &GPU)) USkinnedMeshComponent::SetGPUSkinningEnabled(GPU);

    ImGui::PopItemWidth();
}
