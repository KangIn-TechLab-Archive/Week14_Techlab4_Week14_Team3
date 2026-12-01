#pragma once

#include "Math/Color.h"
#include "LandscapeLayerInfoObject.generated.h"

// UE ULandscapeLayerInfoObject: 랜드스케이프 페인트 레이어 하나의 정의 (파일 하나 = 레이어 하나, 확장자 .layerinfo)
// 머티리얼 그래프의 Landscape 노드는 LayerName으로 이 레이어를 찾는다
UCLASS()
class ULandscapeLayerInfoObject : public UObject
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere)
	FString LayerName;

	// true면 다른 레이어와 합 1 정규화에 참여하지 않는다 (위에 덧칠하는 레이어: 물기, 눈 덮임 등)
	UPROPERTY(EditAnywhere)
	bool bNoWeightBlend = false;

	// 0이면 default 네비게이션 영역, 1~62이면 커스텀 네비게이션 영역
	UPROPERTY(EditAnywhere)
	int32 NavigationAreaId = 0;

	UPROPERTY(EditAnywhere)
	bool bUseNoWeightBlendForNavigation = false;

	// Splat(레이어 사용) 디버그 뷰에서 이 레이어를 칠하는 색
	UPROPERTY(EditAnywhere)
	FLinearColor LayerUsageDebugColor{ 1.0f, 1.0f, 1.0f, 1.0f };

	UPROPERTY(EditAnywhere)
	FString ThumbnailTexturePath;

	const FString& GetAssetPath() const { return AssetPath; }
	void SetAssetPath(const FString& InPath) { AssetPath = InPath; }

	// 현재 값을 자기 파일에 다시 쓴다 (디테일 패널에서 이름/색을 바꿨을 때)
	bool Save() const;

private:
	FString AssetPath;
};

namespace LandscapeLayerInfoFile
{
	inline constexpr const char* Extension = ".layerinfo";

	bool IsLayerInfoPath(const FString& Path);

	// LayerName = 파일 이름, 디버그 색은 이름 해시로 정한다. 같은 이름의 파일이 있으면 실패
	bool CreateNew(const std::filesystem::path& Target, FString& OutError);
}
