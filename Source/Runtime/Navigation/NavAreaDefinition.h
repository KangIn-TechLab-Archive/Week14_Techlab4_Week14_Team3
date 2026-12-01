#pragma once

#include "Core/EngineString.h"
#include "Containers/Array.h"
#include "Core/Types.h"
#include "Math/Vector4.h"

#include <array>
#include <optional>

namespace Navigation
{
	inline constexpr int32 DefaultAreaId = 0;
	inline constexpr int32 MaxCustomAreaId = 62;
	inline constexpr int32 AreaSlotCount = MaxCustomAreaId + 1;

	struct FNavAreaDefinition
	{
		int32 Id = DefaultAreaId;
		FString Name = "Default";
		float DefaultTravelCost = 1.0f;
		FVector4 DebugColor{ 0.10f, 0.85f, 0.28f, 1.0f }; // Green
		bool bBakeExcluded = false;
		bool bRetired = false;
	};

	class FNavAreaRegistry
	{
	public:
		bool LoadForProject(FString& OutError);
		static bool SaveForProject(const TArray<FNavAreaDefinition>& Areas, FString& OutError);

		const FNavAreaDefinition* Find(int32 AreaId) const;
		const auto& GetDefinitions() const { return Definitions; }

	private:
		std::array<std::optional<FNavAreaDefinition>, AreaSlotCount> Definitions;
	};
}
