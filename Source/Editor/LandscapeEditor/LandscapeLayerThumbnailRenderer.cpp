#include "EnginePCH.h"
#include "Editor/LandscapeEditor/LandscapeLayerThumbnailRenderer.h"

#include "Asset/AssetManager.h"
#include "Components/AmbientLightComponent.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/Level.h"
#include "Editor/AssetEditor/FPreviewScene.h"
#include "Editor/KurisuEd/EditorEngine.h"
#include "Editor/Settings/EditorSettings.h"
#include "Editor/Viewports/EditorViewportClient.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Math/BoxSphereBounds.h"
#include "Render/Buffer.h"
#include "Render/Material.h"
#include "Render/MaterialInterface.h"
#include "Render/Mesh.h"
#include "Render/RenderCommand.h"
#include "Render/Renderer.h"
#include "Render/SceneRenderer.h"
#include "Render/VertexFactory.h"

#include <format>

namespace
{
	// 구를 비스듬히 본다. 스카이·그리드·안개·비네트 없이 어두운 단색 배경 위에 머티리얼만 보이게 한다 (UE 썸네일 배경)
	class FLayerThumbnailViewportClient final : public FEditorViewportClient
	{
	public:
		explicit FLayerThumbnailViewportClient(FPreviewScene& InScene)
			: FEditorViewportClient(InScene)
		{
			EngineShowFlags.bEnableFog = false;
			EngineShowFlags.bEnableFXAA = true;
			EngineShowFlags.bShowVignette = false;
			EngineShowFlags.bShowCameraOverlay = false;
			EngineShowFlags.bShowSkybox = false;
			EngineShowFlags.BackgroundColor = { 0.02f, 0.02f, 0.022f, 1.0f };
		}

		void ApplySettings(const FEditorSettings* Settings)
		{
			if (!Settings)
			{
				return;
			}
			EngineShowFlags.LightingModel = Settings->LightingModel;
			EngineShowFlags.bGammaCorrection = Settings->bGammaCorrection;
			EngineShowFlags.DisplayGamma = Settings->DisplayGamma;
		}

	protected:
		void Draw(const FSceneView* View, FScenePassCallbacks& Callbacks) override
		{
			Callbacks.Overlays.EditorGrid = []() {};
		}
	};

	// 그래프 셰이더 b6과 같은 레이아웃 (RenderResourceManager의 LandscapeLayerPreview)
	struct FLandscapeLayerPreviewConstants
	{
		uint32 Slot = 0;
		uint32 Magic = LandscapeLayerPreviewMagic;
		uint32 Pad[2]{};
	};
	static_assert(sizeof(FLandscapeLayerPreviewConstants) == 16);

	// UE 레이어 썸네일처럼 구를 살짝 위에서 비스듬히 본다 (머티리얼 에디터 미리보기와 비슷한 각도)
	const FRotator PreviewViewRotation(25.0f, 160.0f, 0.0f);
	constexpr const char* PreviewMeshName = "Sphere"; // 반지름 1

	// 레이어 좌표는 랜드스케이프가 아닌 메시에서 월드 XY / 1 → 텍스처 한 장 = 월드 1.
	// 반지름 1 그대로면 구에 텍스처가 두 장 감겨 128px 안에서 밉맵이 디테일과 노멀을 뭉갠다.
	// 구를 줄여 지름에 텍스처 0.6장만 보이게 해서 색 디테일과 노멀 요철이 보이게 한다
	constexpr float PreviewSphereRadius = 0.3f;

	// 미리보기 씬 기본 조명(방향광 0.5, 앰비언트 0.25)은 너무 평평해서 노멀 요철이 안 보인다 → 방향광을 세게, 앰비언트를 약하게
	constexpr float PreviewDirectionalIntensity = 1.2f;
	constexpr float PreviewAmbientIntensity = 0.12f;
}

FLandscapeLayerThumbnailRenderer::FLandscapeLayerThumbnailRenderer() = default;

FLandscapeLayerThumbnailRenderer::~FLandscapeLayerThumbnailRenderer()
{
	Release();
}

ImTextureID FLandscapeLayerThumbnailRenderer::GetOrRequest(UMaterialInterface* Material, const FString& LayerName)
{
	if (!Material || LayerName.empty() || bPreviewInitFailed)
	{
		return ImTextureID_Invalid;
	}

	const uint64 Revision = UMaterialInterface::GetRenderDataRevision();
	const std::string Key = std::format("{}|{}", static_cast<const void*>(Material), LayerName);
	FEntry& Entry = Cache[Key];
	if (Entry.Revision != Revision && !Entry.bQueued)
	{
		Entry.bQueued = true;
		Queue.push_back({ Key, Material, LayerName, Revision });
	}
	// 머티리얼이 바뀌어 다시 그리는 동안에도 직전 그림을 보여 깜빡이지 않게 한다
	if (Entry.Texture && Entry.Texture->GetSRV())
	{
		return reinterpret_cast<ImTextureID>(Entry.Texture->GetSRV());
	}
	return ImTextureID_Invalid;
}

void FLandscapeLayerThumbnailRenderer::RenderPending(UEditorEngine& Engine, FRenderer* Renderer)
{
	if (Queue.empty() || !Renderer || bPreviewInitFailed)
	{
		return;
	}

	const FRequest Request = std::move(Queue.front());
	Queue.erase(Queue.begin());

	const auto It = Cache.find(Request.Key);
	if (It == Cache.end())
	{
		return;
	}
	FEntry& Entry = It->second;
	Entry.bQueued = false;
	Entry.Revision = Request.Revision;
	Entry.bFailed = !RenderToCache(Request, Engine, Renderer, Entry);
	if (Entry.bFailed)
	{
		// 그래프에서 레이어가 빠지는 등 더는 그릴 수 없으면 옛 그림도 버린다 (패널은 디버그 색 칸으로 돌아간다)
		Entry.Texture.reset();
	}
}

bool FLandscapeLayerThumbnailRenderer::EnsurePreviewScene(UEditorEngine& Engine)
{
	if (PreviewScene && ViewportClient && PreviewComp && PreviewLayerBuffer)
	{
		return true;
	}
	if (bPreviewInitFailed)
	{
		return false;
	}

	UStaticMesh* PreviewMesh = UAssetManager::GetAssetByPath<UStaticMesh>(PreviewMeshName);
	if (!PreviewMesh)
	{
		bPreviewInitFailed = true;
		return false;
	}

	PreviewScene = MakeUnique<FPreviewScene>();
	if (!PreviewScene->Initialize(&Engine))
	{
		PreviewScene.reset();
		bPreviewInitFailed = true;
		return false;
	}
	PreviewScene->Setup();

	AActor* PreviewActor = PreviewScene->AddActor(AActor::StaticClass());
	PreviewComp = PreviewActor ? Cast<UStaticMeshComponent>(PreviewActor->AddComponent(UStaticMeshComponent::StaticClass(), "LayerThumbnailSphere")) : nullptr;
	if (!PreviewComp)
	{
		Release();
		bPreviewInitFailed = true;
		return false;
	}
	PreviewActor->SetActorEnableCollision(false);
	PreviewComp->SetStaticMesh(PreviewMesh);
	PreviewComp->SetRelativeScale3D(FVector(PreviewSphereRadius, PreviewSphereRadius, PreviewSphereRadius));

	// 썸네일 전용 월드라 조명을 바꿔도 다른 미리보기에 영향이 없다
	if (UWorld* World = PreviewScene->GetWorld())
	{
		for (ULevel* Level : World->GetLevels())
		{
			for (AActor* Actor : Level ? Level->GetActors() : TArray<AActor*>{})
			{
				for (UActorComponent* Component : Actor ? Actor->GetComponents() : TArray<UActorComponent*>{})
				{
					if (UDirectionalLightComponent* Directional = Cast<UDirectionalLightComponent>(Component))
					{
						Directional->SetIntensity(PreviewDirectionalIntensity);
					}
					else if (UAmbientLightComponent* Ambient = Cast<UAmbientLightComponent>(Component))
					{
						Ambient->SetIntensity(PreviewAmbientIntensity);
					}
				}
			}
		}
	}

	ViewportClient = MakeUnique<FLayerThumbnailViewportClient>(*PreviewScene);
	ViewportClient->SetViewportType(ELevelViewportType::Perspective);
	ViewportClient->Resize(ThumbnailResolution, ThumbnailResolution);

	PreviewLayerBuffer = RenderCommand::CreateConstantBuffer(sizeof(FLandscapeLayerPreviewConstants));
	if (!PreviewLayerBuffer)
	{
		Release();
		bPreviewInitFailed = true;
		return false;
	}
	return true;
}

bool FLandscapeLayerThumbnailRenderer::RenderToCache(const FRequest& Request, UEditorEngine& Engine, FRenderer* Renderer, FEntry& Entry)
{
	// 그래프의 레이어 이름 순서 = 셰이더 레이어 슬롯 (FLandscapeSceneProxy가 웨이트맵 채널 마스크를 같은 순서로 채운다)
	const UMaterial* BaseMaterial = Request.Material ? Request.Material->GetBaseMaterial() : nullptr;
	if (!BaseMaterial)
	{
		return false;
	}
	TArray<FString> GraphLayers;
	BaseMaterial->GetLandscapeLayerNames(GraphLayers);
	int32 Slot = INDEX_NONE;
	for (int32 i = 0; i < GraphLayers.Num(); ++i)
	{
		if (GraphLayers[i] == Request.LayerName)
		{
			Slot = i;
			break;
		}
	}
	if (Slot == INDEX_NONE || !EnsurePreviewScene(Engine))
	{
		return false; // 이 머티리얼이 쓰지 않는 레이어: 패널이 디버그 색 칸을 보여 준다
	}

	PreviewComp->SetMaterial(0, Request.Material);
	static_cast<FLayerThumbnailViewportClient*>(ViewportClient.get())->ApplySettings(Engine.GetEditorSettings());

	PreviewScene->Tick(0.0f);
	if (UWorld* PreviewWorld = PreviewScene->GetWorld())
	{
		PreviewWorld->GetScene().UpdateAllTransforms();
	}

	ViewportClient->Resize(ThumbnailResolution, ThumbnailResolution);
	if (!ViewportClient->GetViewTargets().IsValidFor(ThumbnailResolution, ThumbnailResolution))
	{
		return false;
	}
	// 구가 화면을 거의 꽉 채우게 맞춘다. 경계 상자 대각선(√3·R)이 아니라 구 반지름 그대로 넘겨야 크게 찍힌다
	ViewportClient->SetViewRotation(PreviewViewRotation);
	ViewportClient->FocusOnBounds(FBoxSphereBounds{ FVector(0.0f, 0.0f, 0.0f), FVector(0.0f, 0.0f, 0.0f), PreviewSphereRadius }, false);

	// 이 레이어만 100%로 그리게 한다. 그리는 동안만 묶고 바로 푼다
	const FLandscapeLayerPreviewConstants Constants{ static_cast<uint32>(Slot) };
	RenderCommand::UpdateBufferData(PreviewLayerBuffer.get(), &Constants, sizeof(Constants));
	RenderCommand::BindConstantBuffer(LandscapeLayerPreviewSlot, PreviewLayerBuffer.get(), EShaderBindFlagBits::Vertex | EShaderBindFlagBits::Pixel);
	ViewportClient->Draw(Renderer);
	RenderCommand::BindConstantBuffer(LandscapeLayerPreviewSlot, nullptr, EShaderBindFlagBits::Vertex | EShaderBindFlagBits::Pixel);

	FTexture2D* RenderedColor = ViewportClient->GetColorTarget();
	if (!RenderedColor || !RenderedColor->GetRawPtr())
	{
		return false;
	}

	// 직전 그림이 있으면 그 텍스처에 덮어쓴다 (패널이 들고 있는 SRV가 그대로 유효하다)
	if (!Entry.Texture || !Entry.Texture->GetRawPtr())
	{
		FTextureDesc Desc{};
		Desc.Width = ThumbnailResolution;
		Desc.Height = ThumbnailResolution;
		Desc.Format = ETextureFormat::R8G8B8A8_UNorm;
		Desc.BindFlags = ETextureBindFlags::ShaderResource | ETextureBindFlags::RenderTarget;
		Entry.Texture = RenderCommand::CreateTexture2D(Desc);
	}
	if (!Entry.Texture || !Entry.Texture->GetRawPtr() || !Entry.Texture->GetSRV())
	{
		Entry.Texture.reset();
		return false;
	}
	RenderCommand::CopyTexture(Entry.Texture.get(), RenderedColor);
	return true;
}

void FLandscapeLayerThumbnailRenderer::Release()
{
	Queue.clear();
	Cache.clear();
	PreviewComp = nullptr;
	ViewportClient.reset();
	PreviewLayerBuffer.reset();
	if (PreviewScene)
	{
		PreviewScene->Release();
		PreviewScene.reset();
	}
	bPreviewInitFailed = false;
}
