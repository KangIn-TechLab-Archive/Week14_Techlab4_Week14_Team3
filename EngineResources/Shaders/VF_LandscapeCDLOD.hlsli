#include "LandscapeCommon.hlsli"
#include "LandscapeCDLODCommon.hlsli"

struct FVertexFactoryInput
{
    uint4 Packed : POSITION;
    uint4 Node : CDLOD_NODE;
};

FVFIntermediates VF_GetIntermediates(FVertexFactoryInput Input, float4x4 World, float4x4 NormalMatrix)
{
    const uint Step = 1u << Input.Node.z;
    int2 Texel = int2(Input.Node.xy) + int2(Input.Packed.xy) * Step;
    Texel = min(Texel, CDLODHeightmapSize.xy - 1);

    const float H = LandscapeDecodeHeight(LandscapeHeightmap.Load(int3(Texel, 0)));
    const float3 N = LandscapeDecodeNormal(LandscapeNormalMap.Load(int3(Texel, 0)));
    const float3 T = normalize(float3(1, 0, 0) - N * N.x);

    const float3 LocalPos = float3(float2(Texel), H);
    const float2 UV = float2(Texel) / CDLODGridParams.y;
    return VF_LocalToWorld(LocalPos, N, float4(T, 1), UV, float4(1.0f, 1.0f, 1.0f, 1.0f), World, NormalMatrix);
}
