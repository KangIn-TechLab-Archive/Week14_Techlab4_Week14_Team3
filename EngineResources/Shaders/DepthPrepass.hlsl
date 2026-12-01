#pragma pack_matrix(row_major)
#include "VertexFactory.hlsli"
#include "GPUSceneCommon.hlsli"

// 기존 메시 경로의 시점 상수 슬롯을 공유한다.
cbuffer ViewConstants : register(b0)
{
    matrix VP;
    matrix View;
    matrix Projection;
    float4 ViewTimeParams;
};

struct FDepthVSOut
{
    float4 Position : SV_POSITION;
#if VF_LANDSCAPE_CDLOD
    float2 LandscapeXY : TEXCOORD0;
#endif
};

FDepthVSOut mainVS(FVertexFactoryInput Input, uint InstanceId : SV_InstanceID)
{
    FDepthVSOut Output;
    const FPrimitiveSceneData Prim = LoadScenePrimitive(InstanceId);
    const FVFIntermediates VF = VF_GetIntermediates(Input, Prim.LocalToWorld, Prim.LocalToWorld);
    float4 WorldPosition = float4(VF.WorldPosition, 1.0f);
    float4 ViewPosition = mul(WorldPosition, View);
    Output.Position = mul(ViewPosition, Projection);
#if VF_LANDSCAPE_CDLOD
    Output.LandscapeXY = VF.LocalPosition.xy;
#endif
    return Output;
}

void mainPS(FDepthVSOut Input)
{
#if VF_LANDSCAPE_CDLOD
    if (LandscapeCDLODIsHole(Input.LandscapeXY))
    {
        discard;
    }
#endif
}