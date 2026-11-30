#include "LandscapeCommon.hlsli"
#include "LandscapeCDLODCommon.hlsli"
#include "LandscapeLayerCommon.hlsli"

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
    
    const float4 Color = CDLODFlags.w > 0.5f
        ? float4(GCDLODLevelColors[min(Level, 7u)], 1.0f)
        : float4(1.0f, 1.0f, 1.0f, 1.0f);
    return VF_LocalToWorld(LocalPos, N, float4(T, 1), UV, Color, World, NormalMatrix);
}

// 픽셀 노멀: 지오메트리 LOD와 상관없이 원본 해상도 노멀맵을 bilinear로 샘플한다.
// 정점 노멀(위)은 Gouraud 등 정점 조명 경로용으로 남겨 둔다
SamplerState LandscapeNormalSampler : register(s4);

float3 LandscapeCDLODSampleLocalNormal(float2 LocalXY)
{
    // 로컬 XY = 텍셀 인덱스이므로 텍셀 중심(+0.5)에 맞춘다
    const float2 TexUV = (LocalXY + 0.5f) / float2(CDLODHeightmapSize.xy);
    return LandscapeDecodeNormal(LandscapeNormalMap.Sample(LandscapeNormalSampler, TexUV));
}

// 랜드스케이프 전체 웨이트맵을 하이트맵과 같은 텍셀 좌표로 읽는다 (로컬 XY = 텍셀 인덱스, 텍셀 중심 +0.5).
// 레이어 타일링 좌표는 랜드스케이프 공간(쿼드) = 하이트맵 원점 + 로컬 XY (섹션 경로의 SectionBase + 섹션 로컬과 같은 값)
void LandscapeCDLODLoadWeights(float2 LocalXY)
{
    GLandscapeLayerXY = LandscapeLayerParams.zw + LocalXY;
    const float2 SplatUV = (LocalXY + 0.5f) / float2(CDLODHeightmapSize.xy);
    const int NumWeightmaps = CDLODLayerFlags.y;
    GLandscapeWeights0 = NumWeightmaps > 0 ? LandscapeWeightmap0.Sample(LandscapeWeightSampler, SplatUV) : float4(0.0f, 0.0f, 0.0f, 0.0f);
    GLandscapeWeights1 = NumWeightmaps > 1 ? LandscapeWeightmap1.Sample(LandscapeWeightSampler, SplatUV) : float4(0.0f, 0.0f, 0.0f, 0.0f);
}

// 보간된 정점 노멀·접선을 픽셀에서 샘플한 값으로 바꾼다 (접선 부호 w는 유지)
void LandscapeCDLODApplyPixelNormal(float3 LocalPos, float4x4 World, float4x4 NormalMatrix,
    inout float3 WorldNormal, inout float4 WorldTangent, inout float3 LocalNormal)
{
    const float3 N = LandscapeCDLODSampleLocalNormal(LocalPos.xy);
    const float3 T = normalize(float3(1.0f, 0.0f, 0.0f) - N * N.x);
    LocalNormal = N;
    WorldNormal = mul(float4(N, 0.0f), NormalMatrix).xyz;
    WorldTangent.xyz = mul(float4(T, 0.0f), World).xyz;
}
