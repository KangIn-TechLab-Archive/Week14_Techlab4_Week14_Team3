#pragma once

#include "Containers/Array.h"
#include "Core/EngineString.h"
#include "Core/Types.h"
#include "Navigation/NavAreaDefinition.h"
#include "UObject/Object.h"

#include <filesystem>

#include "NavQueryFilterAsset.generated.h"

USTRUCT()
struct FNavQueryFilterReference
{
    GENERATED_BODY()

    UPROPERTY(EditAnywhere)
    FString AssetId;

    UPROPERTY(EditAnywhere)
    FString AssetPath;

    bool IsEmpty() const { return AssetId.empty() && AssetPath.empty(); }

    bool operator==(const FNavQueryFilterReference&) const = default;
};

USTRUCT()
struct FNavAreaFilterRule
{
    GENERATED_BODY()

    UPROPERTY(EditAnywhere)
    int32 AreaId = 0;

    UPROPERTY(EditAnywhere)
    bool bOverrideTravelCost = false;

    UPROPERTY(EditAnywhere)
    float TravelCost = 1.0f;

    UPROPERTY(EditAnywhere)
    bool bExcluded = false;
};

UCLASS()
class UNavQueryFilterAsset : public UObject
{
    GENERATED_BODY()

public:
    UPROPERTY(EditAnywhere)
    FString AssetId;

    UPROPERTY(EditAnywhere)
    TArray<FNavAreaFilterRule> Rules;
};

enum class ENavQueryFilterMode : uint8
{
    Inherit,
    UseAsset,
    UseAreaDefaults,
};

struct FNavQueryFilterSelection
{
    ENavQueryFilterMode Mode = ENavQueryFilterMode::Inherit;
    FNavQueryFilterReference Asset;
};

struct FNavQueryFilterEntry
{
    FNavQueryFilterReference Reference;
    TArray<FNavAreaFilterRule> Rules;
    FString Error;
};

namespace NavQueryFilterFile
{
    inline constexpr const char* Extension = ".navfilter";

    bool IsFilterPath(const FString& Path);
    bool Write(const std::filesystem::path& Path, const FNavQueryFilterEntry& Entry,
        const Navigation::FNavAreaRegistry& Areas, bool bReplaceExisting, FString& OutError);
}

class FNavQueryFilterCatalog
{
public:
    bool Reload(FString& OutError);

    const FNavQueryFilterEntry* Resolve(
        const FNavQueryFilterReference& Reference, FString& OutError) const;

    const FNavQueryFilterEntry* FindByPath(const FString& Path) const;
    const FNavQueryFilterEntry* FindUniqueById(const FString& AssetId) const;
    const TArray<FNavQueryFilterEntry>& GetEntries() const { return Entries; }

    const Navigation::FNavAreaRegistry* GetAreas() const
    {
        return Revision != 0 ? &Areas : nullptr;
    }

    uint64 GetRevision() const { return Revision; }
    uint64 GetBakeInputRevision() const { return BakeInputRevision; }
    void NotifyLayerNavigationChanged() { ++BakeInputRevision; }

private:
    Navigation::FNavAreaRegistry Areas;
    TArray<FNavQueryFilterEntry> Entries;
    uint64 Revision = 0;
    uint64 BakeInputRevision = 0;
};
