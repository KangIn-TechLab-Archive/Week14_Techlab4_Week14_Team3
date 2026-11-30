#pragma pack_matrix(row_major)
#include "VertexFactory.hlsli"

// View별 행렬과 렌더 타깃 픽셀 크기·Outline 확장량을 전달한다.
cbuffer constants : register(b0)
{
    matrix World;
    matrix NormalMatrix;
    matrix ViewProjection;
    float4 ViewportAndThickness;
};

// 확장된 Clip 위치와 선택 Outline 색상을 전달한다.
struct PS_INPUT
{
    float4 position : SV_POSITION;
    float4 color : COLOR;
};

// 중심에서 바깥으로 향하는 투영 방향을 픽셀 공간에서 정규화해 일정 두께로 확장한다.
PS_INPUT mainVS(FVertexFactoryInput input)
{
    PS_INPUT output;
    const FVFIntermediates VF = VF_GetIntermediates(input, World, NormalMatrix);

    float4 clipPosition = mul(float4(VF.WorldPosition, 1.0f), ViewProjection);
    float4 worldNormal = float4(VF.WorldNormal, 0.0f);
    const float4 clipDirection = mul(worldNormal, ViewProjection);
    const float2 viewportSize = max(ViewportAndThickness.xy, float2(1.0f, 1.0f));
    
    // 원근 나눗셈의 방향 미분을 사용하고 W 보정으로 원근·직교 모두 픽셀 폭을 유지한다.
    float2 pixelDirection = (clipDirection.xy * clipPosition.w - clipPosition.xy * clipDirection.w) * viewportSize;
    if (ViewportAndThickness.w > 0.5f)
    {
        // Expand a flat billboard from its projected center to outline the pickable quad.
        float4 center = mul(World[3], ViewProjection);
        pixelDirection = (clipPosition.xy * center.w - center.xy * clipPosition.w) * viewportSize;
    }
    
    const float lengthSquared = dot(pixelDirection, pixelDirection);
    
    if (clipPosition.w > 1.0e-6f && lengthSquared > 1.0e-12f)
    {
        pixelDirection *= rsqrt(lengthSquared);
        clipPosition.xy += pixelDirection * (2.0f * ViewportAndThickness.z / viewportSize) * clipPosition.w;
    }
    output.position = clipPosition;
#if VF_LANDSCAPE
    output.color = float4(1.0f, 0.55f, 0.0f, 1.0f);
#else
    output.color = float4(1.0f, 1.0f, 0.0f, 1.0f);
#endif
    return output;
}

// 선택 Outline의 노란색을 출력한다.
float4 mainPS(PS_INPUT input) : SV_TARGET
{
    return input.color;
}
