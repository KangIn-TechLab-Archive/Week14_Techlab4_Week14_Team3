#pragma once

#include "Render/RenderEnums.h"
#include "Core/Misc/Guid.h"
#include <array>

enum class ENavDebugAgentSelection : uint8
{
	Default,
	Preset,
	All,
	SelectedCharacter,
};

// 뷰 하나의 씬 렌더링 옵션. 에디터와 게임 뷰포트가 같은 설정을 전달한다.
struct FSceneRenderOptions
{
	bool bDrawPrimitives = true;
	EPcfMode PcfMode = EPcfMode::Sample8;
	float ShadowDepthBias = 0.0001f;
	bool bCacheShadows = true; // r.Shadow.CacheWholeSceneShadows: 바뀌지 않은 그림자 타일은 다시 그리지 않는다
	bool bEnableFog = true;
	bool bEnableFXAA = false;
	bool bEnableDOF = true;
	bool bVisualizeDOF = false;
	ELightCullingMode LightCullingMode = ELightCullingMode::Tiled;
	bool bShowSceneDepth = false;
	bool bShowCascade = false;
	bool bShowWorldNormal = false;
	bool bShowLightCulling = false;
	bool bDrawDecals = true;
	bool bDecalCulling = true;
	bool bDecalNarrowCulling = true;
	bool bDecalBVHCulling = true;
	bool bDecalOBBTree = true;
	float SceneDepthRange = 1.0f;
	uint32 DirectionalShadowMapSize = 0;
	uint32 PointShadowMapSize = 0;
	uint32 SpotShadowMapSize = 0;

	bool bGammaCorrection = true;
	float DisplayGamma = 2.2f;
	bool bShowVignette = true;
	bool bShowCameraOverlay = true;
	bool bShowSkeletalMesh = true;
	bool bShowParticles = true;
	bool bUsePreviewSkybox = false;
	// false면 스카이를 그리지 않고 BackgroundColor로 비운다 (썸네일처럼 단색 배경이 필요한 뷰)
	bool bShowSkybox = true;
	std::array<float, 4> BackgroundColor{ 0.0f, 0.0f, 0.0f, 1.0f }; // 선형 HDR (톤매핑 전)

	bool bShowNavigation = false;
	bool bShowNavigationPath = true;
	ENavDebugAgentSelection NavigationAgentSelection = ENavDebugAgentSelection::Default;
	FGuid NavigationPresetId;
	uint32 NavigationFollowerId = 0;
	ENavMeshDrawMode NavigationDrawMode = ENavMeshDrawMode::FinalNavMesh;
	static constexpr float MinNavigationPathWidthPx = 1.0f;
	static constexpr float DefaultNavigationPathWidthPx = 3.0f;
	static constexpr float MaxNavigationPathWidthPx = 8.0f;
	float NavigationPathWidthPx = DefaultNavigationPathWidthPx;

	ELightingModel LightingModel = ELightingModel::Phong;
};
