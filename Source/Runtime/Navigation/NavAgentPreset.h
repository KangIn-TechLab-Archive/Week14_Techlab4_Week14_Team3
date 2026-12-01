#pragma once

#include "Containers/Array.h"
#include "Core/Misc/Guid.h"
#include "Math/Vector4.h"
#include "Navigation/NavQueryFilterAsset.h"

struct FNavAgentProperties
{
	float AgentRadius = 0.50f;
	float AgentHeight = 2.00f;
	float WalkbleFloorAngle = 45.0f;
	float MaxStepHeight = 0.45f;

	bool operator==(const FNavAgentProperties&) const = default;
};

struct FNavBuildSettings
{
	float CellSize = 0.10f;
	float CellHeight = 0.025f;
	int32 TileSizeCells = 128;

	bool operator==(const FNavBuildSettings&) const = default;
};

struct FNavAgentPreset
{
	static bool ParseId(const FString& Text, FGuid& Out)
	{
		return Text.size() == 32 &&
			Text.find_first_not_of("0123456789abcdefABCDEF") == FString::npos &&
			FGuid::Parse(Text, Out);
	}

	FGuid Id;
	FString Name;
	bool bEnabled = true;
	FVector4 DebugColor{0.10f, 0.85f, 0.28f, 1.0f};
	FNavAgentProperties Agent;
	FNavBuildSettings Settings;
	FNavQueryFilterReference DefaultQueryFilter;
};

struct FNavWorldSettings
{
	FGuid DefaultPresetId;
	TArray<FNavAgentPreset> Presets;
};

struct FNavDataHandle
{
	FGuid PresetId;
	uint64 LevelGeneration = 0;
	uint64 MeshGeneration = 0;

	bool operator==(const FNavDataHandle&) const = default;
};

enum class ENavBuildState : uint8
{
	NeedsRebuild,
	Ready,
	Failed,
	Disabled,
};
