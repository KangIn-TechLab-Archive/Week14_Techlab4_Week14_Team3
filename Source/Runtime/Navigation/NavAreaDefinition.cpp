#include "EnginePCH.h"
#include "Navigation/NavAreaDefinition.h"

#include "Core/Misc/Paths.h"
#include "json.hpp"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <set>
#include <stdexcept>
#include <utility>

namespace Navigation
{
	namespace
	{
		using FJson = nlohmann::json;

		FNavAreaDefinition ReadAreaDefinition(const FJson& Row)
		{
			const auto& Id = Row.at("Id");
			if (!Id.is_number_integer() || Id < DefaultAreaId || Id > MaxCustomAreaId)
				throw std::runtime_error("Area ID must be an integer in [0, 62]");

			FNavAreaDefinition Definition;
			Definition.Id = Id.get<int32>();
			Definition.Name = Row.at("Name").get<FString>();
			Definition.DefaultTravelCost = Row.value("DefaultTravelCost", 1.0f);
			Definition.bBakeExcluded = Row.value("BakeExcluded", false);
			Definition.bRetired = Row.value("Retired", false);

			if (Definition.Name.find_first_not_of(" \t\r\n") == FString::npos)
				throw std::runtime_error("Area Name must not be empty");

			if (!std::isfinite(Definition.DefaultTravelCost) ||
				Definition.DefaultTravelCost < 1.0f)
			{
				throw std::runtime_error("DefaultTravelCost must be finite and >= 1");
			}

			if (Definition.Id == DefaultAreaId &&
				(Definition.bBakeExcluded || Definition.bRetired))
			{
				throw std::runtime_error("Default Area cannot be excluded or retired");
			}

			if (const auto Color = Row.find("DebugColor"); Color != Row.end())
			{
				if (!Color->is_array() || Color->size() != 4)
					throw std::runtime_error("DebugColor must contain four numbers");

				for (int32 Channel = 0; Channel < 4; ++Channel)
				{
					const float Value = Color->at(Channel).get<float>();
					if (!std::isfinite(Value) || Value < 0.0f || Value > 1.0f)
						throw std::runtime_error("DebugColor channels must be in [0, 1]");

					Definition.DebugColor.V[Channel] = Value;
				}
			}

			return Definition;
		}
	}

    bool FNavAreaRegistry::LoadForProject(FString& OutError)
    {
        OutError.clear();

        const auto Path = FPaths::ProjectDir() / "Config" / "NavigationAreas.json";
        std::error_code Error;
        const bool bExists = std::filesystem::exists(Path, Error);
        if (Error)
        {
            OutError = FPaths::ToUtf8(Path) + " - " + Error.message();
            return false;
        }

        decltype(Definitions) Loaded{};
        if (!bExists)
        {
            Loaded[DefaultAreaId] = FNavAreaDefinition{};
            Definitions = std::move(Loaded);
            return true;
        }

        try
        {
            std::ifstream Input(Path, std::ios::binary);
            if (!Input)
                throw std::runtime_error("Could not open file");

            const FJson Root = FJson::parse(Input);
            const auto& Version = Root.at("Version");
            if (!Version.is_number_integer() || Version != 1)
                throw std::runtime_error("Unsupported NavigationAreas version");

            const auto& Rows = Root.at("Areas");
            if (!Rows.is_array() || Rows.size() > Loaded.size())
                throw std::runtime_error("Areas must be an array of at most 63 entries");

            for (const auto& Row : Rows)
            {
                auto Definition = ReadAreaDefinition(Row);
                auto& Slot = Loaded[Definition.Id];
                if (Slot)
                    throw std::runtime_error("Duplicate Area ID");

                Slot = std::move(Definition);
            }

            if (!Loaded[DefaultAreaId])
                Loaded[DefaultAreaId] = FNavAreaDefinition{};

            std::set<FString> ActiveNames;
            for (const auto& Slot : Loaded)
            {
                if (Slot && !Slot->bRetired && !ActiveNames.insert(Slot->Name).second)
                    throw std::runtime_error("Duplicate active Area name");
            }

            Definitions = std::move(Loaded);
            return true;
        }
        catch (const std::exception& Exception)
        {
            OutError = FPaths::ToUtf8(Path) + " - " + Exception.what();
            return false;
        }
    }

    const FNavAreaDefinition* FNavAreaRegistry::Find(int32 AreaId) const
    {
        if (AreaId < DefaultAreaId || AreaId > MaxCustomAreaId)
            return nullptr;

        const auto& Definition = Definitions[AreaId];
        return Definition && !Definition->bRetired ? &*Definition : nullptr;
    }
}
