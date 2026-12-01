#pragma once

#include "Core/Types.h"
#include "Render/Texture2D.h"

#include <imgui.h>

#include <string>
#include <unordered_map>
#include <vector>

class FPreviewScene;
class FEditorViewportClient;
class FConstantBuffer;
class UStaticMeshComponent;
class UMaterialInterface;
class UEditorEngine;
class FRenderer;

// Landscape 모드 Target Layers의 레이어 썸네일 (UE: 랜드스케이프 머티리얼을 그 레이어 100%로 그린 그림).
// 미리보기 씬의 구(Sphere)에 랜드스케이프 머티리얼을 입히고, 머티리얼 에디터 미리보기처럼 비스듬한 원근 카메라로
// 조명까지 받은 모습을 오프스크린에 그린다 (텍스처를 펼친 그림이 아니라 머티리얼 결과가 보이게).
// 레이어는 머티리얼 그래프 셰이더의 b6(LandscapeLayerPreviewSlot)에 (슬롯, 매직)을 묶어 고른다.
// 머티리얼이 바뀌면(렌더 데이터 개정 번호) 다시 그린다. 프레임 드랍을 막으려고 프레임당 1장씩 그린다.
class FLandscapeLayerThumbnailRenderer
{
public:
	FLandscapeLayerThumbnailRenderer();
	~FLandscapeLayerThumbnailRenderer();

	FLandscapeLayerThumbnailRenderer(const FLandscapeLayerThumbnailRenderer&) = delete;
	FLandscapeLayerThumbnailRenderer& operator=(const FLandscapeLayerThumbnailRenderer&) = delete;

	// 캐시된 썸네일. 없거나 머티리얼이 바뀌었으면 큐에 넣는다 (다시 그리는 동안은 직전 그림을 준다). 그릴 수 없으면 Invalid
	ImTextureID GetOrRequest(UMaterialInterface* Material, const FString& LayerName);

	// 대기 중인 썸네일 1장을 그린다 (백버퍼 패스 전에 엔진이 매 프레임 부른다)
	void RenderPending(UEditorEngine& Engine, FRenderer* Renderer);

	void Release();

private:
	struct FEntry
	{
		TUniquePtr<FTexture2D> Texture;
		uint64 Revision = UINT64_MAX; // 마지막으로 그렸거나 그리려고 큐에 넣은 머티리얼 개정 번호
		bool bQueued = false;
		bool bFailed = false;          // 이 개정에서 그릴 수 없었다 (레이어가 그래프에 없음 등)
	};

	struct FRequest
	{
		std::string Key;
		UMaterialInterface* Material = nullptr;
		FString LayerName;
		uint64 Revision = 0;
	};

	bool EnsurePreviewScene(UEditorEngine& Engine);
	bool RenderToCache(const FRequest& Request, UEditorEngine& Engine, FRenderer* Renderer, FEntry& Entry);

	static constexpr uint32 ThumbnailResolution = 128;

	TUniquePtr<FPreviewScene> PreviewScene;
	TUniquePtr<FEditorViewportClient> ViewportClient;
	TUniquePtr<FConstantBuffer> PreviewLayerBuffer;
	UStaticMeshComponent* PreviewComp = nullptr;
	bool bPreviewInitFailed = false;

	std::unordered_map<std::string, FEntry> Cache;
	std::vector<FRequest> Queue;
};
