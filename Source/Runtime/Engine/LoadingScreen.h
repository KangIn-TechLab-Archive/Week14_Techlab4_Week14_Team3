#pragma once

#include "Core/Types.h"
#include "Core/EngineString.h"
#include "UI/UIDrawList.h"

class FTexture2D;
class FUIRenderer;
class UTexture2D;

class FLoadingScreen
{
public:
	void SetImagePath(const FString& InPath);
	void Draw(FTexture2D* Target, FUIRenderer& UIRenderer);

private:
	FString ImagePath;
	UTexture2D* Image = nullptr;
	bool bImageResolved = false;

	FUIDrawList DrawList;
};
