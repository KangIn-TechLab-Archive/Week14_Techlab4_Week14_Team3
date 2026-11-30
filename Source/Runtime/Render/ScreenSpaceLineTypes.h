#pragma once

#include "Math/Matrix.h"
#include "Math/Vector.h"
#include "Math/Vector2.h"
#include "Math/Vector4.h"

// Matches the constant and vertex inputs of GridShaderBatch.hlsl.
struct FScreenSpaceLineConstants
{
	FMatrix ViewProjection;
	FVector2 ViewportSize;
	float Padding[2]{};
	FVector4 FadeOriginAndRadius;
};
static_assert(sizeof(FScreenSpaceLineConstants) == 96);

struct FScreenSpaceLineVertex
{
	FVector Start;
	FVector End;
	FVector Shape; // Endpoint, side, and half-width in pixels.
	FVector4 Color;
};

inline constexpr int32 ScreenSpaceLineVerticesPerSegment = 6;

inline void WriteScreenSpaceLineSegment(FScreenSpaceLineVertex* Vertices,
	const FVector& Start, const FVector& End, const FVector4& Color, float HalfWidthPx)
{
	const FScreenSpaceLineVertex Corners[] = {
		{ Start, End, FVector(0, 1, HalfWidthPx), Color },
		{ Start, End, FVector(0, -1, HalfWidthPx), Color },
		{ Start, End, FVector(1, 1, HalfWidthPx), Color },
		{ Start, End, FVector(1, -1, HalfWidthPx), Color },
	};
	constexpr int32 Indices[] = { 0, 1, 2, 2, 1, 3 };
	for (int32 Index = 0; Index < ScreenSpaceLineVerticesPerSegment; ++Index)
		Vertices[Index] = Corners[Indices[Index]];
}
