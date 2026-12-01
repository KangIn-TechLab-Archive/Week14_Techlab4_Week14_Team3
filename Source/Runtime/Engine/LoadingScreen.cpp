#include "EnginePCH.h"
#include "Engine/LoadingScreen.h"

#include "Asset/AssetManager.h"
#include "Render/RenderCommand.h"
#include "Render/Texture2D.h"
#include "UI/UIRenderer.h"

void FLoadingScreen::SetImagePath(const FString& InPath)
{
	if (ImagePath == InPath) return;
	ImagePath = InPath;
	Image = nullptr;
	bImageResolved = false;
}

void FLoadingScreen::Draw(FTexture2D* Target, FUIRenderer& UIRenderer)
{
	if (!Target) return;
	const uint32 Width = Target->GetWidth();
	const uint32 Height = Target->GetHeight();
	if (Width == 0 || Height == 0) return;

	if (!bImageResolved)
	{
		bImageResolved = true;
		if (!ImagePath.empty())
		{
			Image = UAssetManager::Get().LoadTexture(ImagePath, false);
			if (!Image)
				KRS_LOG(Warning, "Loading screen image not found: {}", ImagePath);
		}
	}

	RenderCommand::BeginRenderPass(Target, nullptr, Width, Height);

	DrawList.Reset();
	if (Image && Image->GetWidth() > 0 && Image->GetHeight() > 0)
	{
		const float ScreenW = static_cast<float>(Width);
		const float ScreenH = static_cast<float>(Height);
		const float Scale = FMath::Min(ScreenW / static_cast<float>(Image->GetWidth()), ScreenH / static_cast<float>(Image->GetHeight()));
		const float ImageW = static_cast<float>(Image->GetWidth()) * Scale;
		const float ImageH = static_cast<float>(Image->GetHeight()) * Scale;
		const FUIRect Rect{ (ScreenW - ImageW) * 0.5f, (ScreenH - ImageH) * 0.5f, ImageW, ImageH };
		DrawList.AddImage(Rect, Image, FLinearColor(1.0f, 1.0f, 1.0f, 1.0f));
	}
	UIRenderer.Render(DrawList, Width, Height);

	RenderCommand::EndRenderPass();
}
