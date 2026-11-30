#ifndef LANDSCAPE_COMMON_HLSLI
#define LANDSCAPE_COMMON_HLSLI

Texture2D<float> LandscapeHeightmap : register(t19);
Texture2D<float2> LandscapeNormalMap : register(t20);

// LandscapeDataAccess::GetLocalHeight와 같은 식이어야 CPU 질의·PhysX와 높이가 일치한다
float LandscapeDecodeHeight(float T)
{
    const float Raw = round(T * 65535.0f);
    return (Raw - 32768.0f) * (1.0f / 128.0f);
}

float3 LandscapeDecodeNormal(float2 T)
{
    const float2 XY = T * 2.0f - 1.0f;
    return float3(XY, sqrt(saturate(1.0f - dot(XY, XY))));
}

#endif
