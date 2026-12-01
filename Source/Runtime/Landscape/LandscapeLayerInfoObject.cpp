#include "EnginePCH.h"
#include "LandscapeLayerInfoObject.h"

#include "Asset/AssetUtils.h"
#include "Core/Misc/Paths.h"
#include "Serialization/JsonArchive.h"

#include <algorithm>
#include <cctype>
#include <fstream>

bool ULandscapeLayerInfoObject::Save() const
{
	const FString FilePath = FAssetUtils::ResolveAssetFilePath(AssetPath);
	if (FilePath.empty())
	{
		KRS_LOG(Warning, "[Landscape] Layer info '{}' has no file path, not saved", LayerName);
		return false;
	}
	TArray<uint8> Bytes;
	if (!FJsonArchive::SaveObjectToBytes(const_cast<ULandscapeLayerInfoObject*>(this), Bytes))
		return false;
	FString Error;
	if (FAssetUtils::WriteFileAtomically(FPaths::FromUtf8(FilePath),
		{reinterpret_cast<const char*>(Bytes.GetData()), static_cast<size_t>(Bytes.Num())}, true, Error))
		return true;
	KRS_LOG(Warning, "[Landscape] Could not save layer info: {}", Error);
	return false;
}

bool LandscapeLayerInfoFile::IsLayerInfoPath(const FString& Path)
{
	FString Lower = Path;
	std::transform(Lower.begin(), Lower.end(), Lower.begin(),
		[](unsigned char Ch) { return static_cast<char>(std::tolower(Ch)); });
	return Lower.ends_with(Extension);
}

bool LandscapeLayerInfoFile::CreateNew(const std::filesystem::path& Target, FString& OutError)
{
	OutError.clear();
	std::error_code Error;
	if (std::filesystem::exists(Target, Error))
	{
		OutError = "A file with this name already exists.";
		return false;
	}

	TUniquePtr<ULandscapeLayerInfoObject> Info(NewObject<ULandscapeLayerInfoObject>());
	Info->LayerName = FPaths::ToUtf8(Target.stem());

	// 이름 해시 → 채도 높은 색 (같은 이름이면 항상 같은 색)
	const size_t Hash = std::hash<FString>{}(Info->LayerName);
	const float Hue = static_cast<float>(Hash % 360) / 60.0f;
	const float X = 1.0f - std::abs(std::fmod(Hue, 2.0f) - 1.0f);
	const int32 Sector = static_cast<int32>(Hue) % 6;
	const float RGB[6][3] = { { 1, X, 0 }, { X, 1, 0 }, { 0, 1, X }, { 0, X, 1 }, { X, 0, 1 }, { 1, 0, X } };
	Info->LayerUsageDebugColor = FLinearColor{ RGB[Sector][0], RGB[Sector][1], RGB[Sector][2], 1.0f };

	TArray<uint8> Bytes;
	if (!FJsonArchive::SaveObjectToBytes(Info.get(), Bytes))
	{
		OutError = "Could not serialize the new Layer Info.";
		return false;
	}
	std::ofstream File(Target, std::ios::binary | std::ios::trunc);
	if (!File || !File.write(reinterpret_cast<const char*>(Bytes.GetData()), Bytes.Num()))
	{
		OutError = "Writing the new Layer Info failed.";
		return false;
	}
	return true;
}
