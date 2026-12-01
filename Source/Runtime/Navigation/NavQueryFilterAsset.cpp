#include "EnginePCH.h"
#include "Navigation/NavQueryFilterAsset.h"

#include "Asset/AssetUtils.h"
#include "Core/Misc/Guid.h"
#include "Core/Misc/Paths.h"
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
        return Extension == ".navfilter";
    }

    bool SameAssetPath(const FString& A, const FString& B)
    {
        const auto Left = FPaths::FromUtf8(A);
        const auto Right = FPaths::FromUtf8(B);
        return _wcsicmp(Left.c_str(), Right.c_str()) == 0;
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

            std::array<bool, Navigation::AreaSlotCount> Seen{};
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
                if (!Areas.Find(Rule.AreaId))
                    throw std::runtime_error("unknown or retired AreaId " +
                        std::to_string(Rule.AreaId));
                if (Seen[Rule.AreaId])
                    throw std::runtime_error("duplicate AreaId " +
                        std::to_string(Rule.AreaId));
                Seen[Rule.AreaId] = true;

                Rule.bOverrideTravelCost = Row.value("bOverrideTravelCost", false);
                Rule.bExcluded = Row.value("bExcluded", false);
                if (Rule.bOverrideTravelCost)
                {
                    Rule.TravelCost = Row.at("TravelCost").get<float>();
                    if (!std::isfinite(Rule.TravelCost) || Rule.TravelCost < 1.0f)
                        throw std::runtime_error("TravelCost must be finite and >= 1");
                }

                Entry.Rules.Add(Rule);
            }
        }
        catch (const std::exception& Exception)
        {
            Entry.Rules.Reset();
            Entry.Error = Entry.Reference.AssetPath + " - " + Exception.what();
        }

        return Entry;
    }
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