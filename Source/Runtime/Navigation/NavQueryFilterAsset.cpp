#include "EnginePCH.h"
#include "Navigation/NavQueryFilterAsset.h"

#include "Asset/AssetUtils.h"
#include "Core/Misc/Guid.h"
#include "Core/Misc/Paths.h"
#include "Serialization/JsonArchive.h"
#include "json.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <utility>

namespace
{
    using FJson = nlohmann::json;
    namespace fs = std::filesystem;

    bool ParseFilterGuid(const FString& Text, FGuid& Out)
    {
        return Text.size() == 32 &&
            Text.find_first_not_of("0123456789abcdefABCDEF") == FString::npos &&
            FGuid::Parse(Text, Out) && Out.IsValid();
    }

    bool IsNavFilterFile(const fs::path& Path)
    {
        FString Extension = FPaths::ToUtf8(Path.extension());
        std::transform(Extension.begin(), Extension.end(), Extension.begin(),
            [](unsigned char C) { return static_cast<char>(std::tolower(C)); });
        return Extension == NavQueryFilterFile::Extension;
    }

    bool SameAssetPath(const FString& A, const FString& B)
    {
        const auto Left = FPaths::FromUtf8(A);
        const auto Right = FPaths::FromUtf8(B);
        return _wcsicmp(Left.c_str(), Right.c_str()) == 0;
    }

    bool ValidateRules(const TArray<FNavAreaFilterRule>& Rules,
        const Navigation::FNavAreaRegistry& Areas, FString& OutError)
    {
        std::array<bool, Navigation::AreaSlotCount> Seen{};
        for (const auto& Rule : Rules)
        {
            if (!Areas.Find(Rule.AreaId))
                OutError = "unknown or retired AreaId " + std::to_string(Rule.AreaId);
            else if (Seen[Rule.AreaId])
                OutError = "duplicate AreaId " + std::to_string(Rule.AreaId);
            else if (Rule.bOverrideTravelCost &&
                (!std::isfinite(Rule.TravelCost) || Rule.TravelCost < 1.0f))
                OutError = "TravelCost must be finite and >= 1";
            else
            {
                Seen[Rule.AreaId] = true;
                continue;
            }
            return false;
        }
        return true;
    }

    FNavQueryFilterEntry ReadNavQueryFilter(
        const fs::path& Path, const Navigation::FNavAreaRegistry& Areas)
    {
        FNavQueryFilterEntry Entry;
        Entry.Reference.AssetPath = FAssetUtils::GetAssetKey(FPaths::ToUtf8(Path));

        try
        {
            std::ifstream Input(Path, std::ios::binary);
            if (!Input)
                throw std::runtime_error("could not open filter asset");

            const auto Root = FJson::parse(Input);
            if (Root.at("Class").get<FString>() != "UNavQueryFilterAsset" ||
                !Root.at("Version").is_number_integer() ||
                Root.at("Version") != 1)
            {
                throw std::runtime_error("unsupported filter class or version");
            }

            const auto& Properties = Root.at("Object").at("Properties");
            FGuid AssetId;
            if (!ParseFilterGuid(Properties.at("AssetId").get<FString>(), AssetId))
                throw std::runtime_error("AssetId must be a nonzero 32-digit hex GUID");

            Entry.Reference.AssetId = AssetId.ToString();

            const auto Rows = Properties.find("Rules");
            if (Rows == Properties.end())
                return Entry;

            if (!Rows->is_array() || Rows->size() > Navigation::AreaSlotCount)
                throw std::runtime_error("Rules must be an array of at most 63 entries");

            for (const auto& Row : *Rows)
            {
                const auto& Id = Row.at("AreaId");
                if (!Id.is_number_integer() || Id < Navigation::DefaultAreaId ||
                    Id > Navigation::MaxCustomAreaId)
                {
                    throw std::runtime_error("AreaId must be an integer in [0, 62]");
                }

                FNavAreaFilterRule Rule;
                Rule.AreaId = Id.get<int32>();
                Rule.bOverrideTravelCost = Row.value("bOverrideTravelCost", false);
                Rule.bExcluded = Row.value("bExcluded", false);
                Rule.TravelCost = Rule.bOverrideTravelCost
                    ? Row.at("TravelCost").get<float>() : Row.value("TravelCost", 1.0f);

                Entry.Rules.Add(Rule);
            }

            FString RuleError;
            if (!ValidateRules(Entry.Rules, Areas, RuleError))
                Entry.Error = Entry.Reference.AssetPath + " - " + RuleError;
        }
        catch (const std::exception& Exception)
        {
            Entry.Rules.Reset();
            Entry.Error = Entry.Reference.AssetPath + " - " + Exception.what();
        }

        return Entry;
    }
}

bool NavQueryFilterFile::IsFilterPath(const FString& Path)
{
    return IsNavFilterFile(FPaths::FromUtf8(Path));
}

bool NavQueryFilterFile::Write(const fs::path& Path, const FNavQueryFilterEntry& Entry,
    const Navigation::FNavAreaRegistry& Areas, bool bReplaceExisting, FString& OutError)
{
    OutError.clear();
    FGuid AssetId;
    if (!IsNavFilterFile(Path) || !ParseFilterGuid(Entry.Reference.AssetId, AssetId))
    {
        OutError = "A .navfilter path and a valid AssetId are required";
        return false;
    }
    if (!ValidateRules(Entry.Rules, Areas, OutError))
        return false;

    TUniquePtr<UNavQueryFilterAsset> Asset(NewObject<UNavQueryFilterAsset>());
    Asset->AssetId = AssetId.ToString();
    Asset->Rules = Entry.Rules;
    TArray<uint8> Bytes;
    if (!FJsonArchive::SaveObjectToBytes(Asset.get(), Bytes))
    {
        OutError = "Could not serialize navigation query filter";
        return false;
    }
    return FAssetUtils::WriteFileAtomically(Path,
        {reinterpret_cast<const char*>(Bytes.GetData()), static_cast<size_t>(Bytes.Num())},
        bReplaceExisting, OutError);
}

const FNavQueryFilterEntry* FNavQueryFilterCatalog::FindByPath(const FString& Path) const
{
    const FString Key = FAssetUtils::GetAssetKey(Path);
    if (!Key.empty())
        for (const auto& Entry : Entries)
            if (SameAssetPath(Entry.Reference.AssetPath, Key))
                return &Entry;
    return nullptr;
}

const FNavQueryFilterEntry* FNavQueryFilterCatalog::FindUniqueById(const FString& AssetId) const
{
    if (AssetId.empty())
        return nullptr;
    const FNavQueryFilterEntry* Match = nullptr;
    for (const auto& Entry : Entries)
    {
        if (Entry.Reference.AssetId != AssetId)
            continue;
        if (Match)
            return nullptr;
        Match = &Entry;
    }
    return Match;
}

bool FNavQueryFilterCatalog::Reload(FString& OutError)
{
    OutError.clear();

    Navigation::FNavAreaRegistry NewAreas;
    if (!NewAreas.LoadForProject(OutError))
        return false;

    TArray<FNavQueryFilterEntry> NewEntries;
    const fs::path Root = FPaths::ProjectContentDir();
    std::error_code Error;
    const bool bContentExists = fs::exists(Root, Error);

    if (Error)
    {
        OutError = FPaths::ToUtf8(Root) + " - " + Error.message();
        return false;
    }

    if (bContentExists)
    {
        fs::recursive_directory_iterator It(Root, Error);
        const fs::recursive_directory_iterator End;
        for (; !Error && It != End; It.increment(Error))
        {
            if (!It->is_regular_file(Error) || !IsNavFilterFile(It->path()))
                continue;

            auto Entry = ReadNavQueryFilter(It->path(), NewAreas);
            if (!Entry.Error.empty())
                KRS_LOG(Warning, "Navigation filter: {}", Entry.Error);

            NewEntries.Add(std::move(Entry));
        }
    }

    if (Error)
    {
        OutError = FPaths::ToUtf8(Root) + " - " + Error.message();
        return false;
    }

    std::sort(NewEntries.begin(), NewEntries.end(), [](const auto& A, const auto& B)
    {
        return A.Reference.AssetPath < B.Reference.AssetPath;
    });
    bool bBakeInputsChanged = Revision == 0;
    for (int32 Id = 0; !bBakeInputsChanged && Id < Navigation::AreaSlotCount; ++Id)
    {
        const auto* Previous = Areas.Find(Id);
        const auto* Current = NewAreas.Find(Id);
        bBakeInputsChanged = (Previous == nullptr) != (Current == nullptr) ||
            (Previous && Current && Previous->bBakeExcluded != Current->bBakeExcluded);
    }
    if (bBakeInputsChanged)
        ++BakeInputRevision;

    Areas = std::move(NewAreas);
    Entries = std::move(NewEntries);
    ++Revision;
    return true;
}

const FNavQueryFilterEntry* FNavQueryFilterCatalog::Resolve(
    const FNavQueryFilterReference& Reference, FString& OutError) const
{
    OutError.clear();

    FString WantedId;
    FString WantedPath;
    if (!Reference.AssetId.empty())
    {
        FGuid Guid;
        if (!ParseFilterGuid(Reference.AssetId, Guid))
        {
            OutError = "Invalid filter AssetId: " + Reference.AssetId;
            return nullptr;
        }
        WantedId = Guid.ToString();
    }
    else
    {
        WantedPath = FAssetUtils::GetAssetKey(Reference.AssetPath);
        if (WantedPath.empty())
        {
            OutError = "Invalid filter path: " + Reference.AssetPath;
            return nullptr;
        }
    }

    const FNavQueryFilterEntry* Match = nullptr;
    for (const auto& Entry : Entries)
    {
        const bool bMatches = !WantedId.empty()
            ? Entry.Reference.AssetId == WantedId
            : SameAssetPath(Entry.Reference.AssetPath, WantedPath);
        if (!bMatches)
            continue;

        if (Match)
        {
            OutError = "Ambiguous navigation filter: " +
                (!WantedId.empty() ? WantedId : WantedPath);
            return nullptr;
        }

        Match = &Entry;
    }

    if (!Match)
    {
        OutError = "Navigation filter not found: " +
            (!WantedId.empty() ? WantedId : WantedPath);
        return nullptr;
    }

    if (!Match->Error.empty())
    {
        OutError = Match->Error;
        return nullptr;
    }

    // Even a path-only request must point to an asset with a unique identity.
    for (const auto& Entry : Entries)
    {
        if (&Entry != Match &&
            Entry.Reference.AssetId == Match->Reference.AssetId)
        {
            OutError = "Duplicate navigation filter AssetId: " +
                Match->Reference.AssetId;
            return nullptr;
        }
    }

    return Match;
}
