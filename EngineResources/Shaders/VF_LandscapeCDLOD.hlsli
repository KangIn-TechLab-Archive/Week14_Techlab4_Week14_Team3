#include "LandscapeCommon.hlsli"
#include "LandscapeCDLODCommon.hlsli"

struct FVertexFactoryInput
{
    uint4 Packed : POSITION;   // xy: 그리드 좌표 (0..GridQuads)
    uint4 Node : CDLOD_NODE;   // xy: 쿼드런트 시작 텍셀, z: 레벨, w: 미사용 (FLandscapeCDLODNode)
};

static const float3 GCDLODLevelColors[8] =
{
    float3(1.0f, 0.0f, 0.0f), float3(1.0f, 0.5f, 0.0f), float3(1.0f, 1.0f, 0.0f), float3(0.0f, 1.0f, 0.0f),
    float3(0.0f, 1.0f, 1.0f), float3(0.0f, 0.0f, 1.0f), float3(0.5f, 0.0f, 1.0f), float3(1.0f, 0.0f, 1.0f),
};

FVFIntermediates VF_GetIntermediates(FVertexFactoryInput Input, float4x4 World, float4x4 NormalMatrix)
{
    const uint Level = Input.Node.z;
    const uint Step = 1u << Level;
    
    const int2 G = int2(Input.Packed.xy);
    const int2 Odd = G & 1;
    const int2 Base = int2(Input.Node.xy);
    const int2 MaxT = CDLODHeightmapSize.xy - 1;
    const int2 T0 = min(Base + G * Step, MaxT);
    const int2 TA = min(Base + (G - Odd) * Step, MaxT);
    const int2 TB = min(Base + (G + Odd) * Step, MaxT);

    const float H0 = LandscapeDecodeHeight(LandscapeHeightmap.Load(int3(T0, 0)));
    const float HC = 0.5f * (LandscapeDecodeHeight(LandscapeHeightmap.Load(int3(TA, 0))) + LandscapeDecodeHeight(LandscapeHeightmap.Load(int3(TB, 0))));

    const float3 WorldPos0 = mul(float4(float2(T0), H0, 1.0f), World).xyz;
    const float D = distance(WorldPos0, CDLODCameraPos.xyz);
    const float4 M = CDLODMorph[min(Level, 15u)];
    const float K = saturate((D - M.x) * M.y);
    const float H = lerp(H0, HC, K);
    const float3 N0 = LandscapeDecodeNormal(LandscapeNormalMap.Load(int3(T0, 0)));
    const float3 NA = LandscapeDecodeNormal(LandscapeNormalMap.Load(int3(TA, 0)));
    const float3 NB = LandscapeDecodeNormal(LandscapeNormalMap.Load(int3(TB, 0)));
    const float3 N = lerp(N0, 0.5f * (NA + NB), K);
    const float3 NUnit = normalize(N);
    const float3 T = normalize(float3(1, 0, 0) - NUnit * NUnit.x);

    const float3 LocalPos = float3(float2(T0), H);
    const float2 UV = float2(T0) / CDLODGridParams.y;

    // 디버그 색: 모프 진행도 K만큼 다음 레벨 색으로 넘어간다 (레벨 경계에서 색이 이어져야 정상)
    const float4 Color = CDLODFlags.w > 0.5f
        ? float4(lerp(GCDLODLevelColors[min(Level, 7u)], GCDLODLevelColors[min(Level + 1u, 7u)], K), 1.0f)
        : float4(1.0f, 1.0f, 1.0f, 1.0f);
    return VF_LocalToWorld(LocalPos, N, float4(T, 1), UV, Color, World, NormalMatrix);
}
