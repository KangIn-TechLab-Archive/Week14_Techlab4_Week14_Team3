#pragma once

struct FPhysicsSettings
{
	float DefaultGravityZ = -9.81f;
	double FixedStepSeconds = 1.0 / 60.0;
	int32 MaxSubsteps = 6;
};
