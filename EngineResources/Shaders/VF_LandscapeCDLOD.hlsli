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
    int2 Texel = int2(Input.Node.xy) + int2(Input.Packed.xy) * Step;
    Texel = min(Texel, CDLODHeightmapSize.xy - 1);

    // TODO(CDLOD 4단계): 여기서 모프. 카메라 거리로 k를 구하고 홀수 그리드 정점을 상위 레벨 변 쪽으로 옮긴다

    const float H = LandscapeDecodeHeight(LandscapeHeightmap.Load(int3(Texel, 0)));
    const float3 N = LandscapeDecodeNormal(LandscapeNormalMap.Load(int3(Texel, 0)));
    const float3 T = normalize(float3(1, 0, 0) - N * N.x);

    const float3 LocalPos = float3(float2(Texel), H);
    const float2 UV = float2(Texel) / CDLODGridParams.y;

    const float4 Color = CDLODFlags.w > 0.5f
        ? float4(GCDLODLevelColors[min(Level, 7u)], 1.0f)
        : float4(1.0f, 1.0f, 1.0f, 1.0f);
    return VF_LocalToWorld(LocalPos, N, float4(T, 1), UV, Color, World, NormalMatrix);
}
