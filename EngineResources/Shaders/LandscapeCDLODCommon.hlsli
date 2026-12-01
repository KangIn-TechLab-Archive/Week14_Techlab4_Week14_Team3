#ifndef LANDSCAPE_CDLOD_COMMON_HLSLI
#define LANDSCAPE_CDLOD_COMMON_HLSLI

cbuffer LandscapeCDLODParams : register(b6)
{
    matrix CDLODLocalToWorld;
    matrix CDLODNormalMatrix;
    float4 CDLODFlags; // FPrimitiveSceneData::Flags로 그대로 넘어간다. x: bReceiveShadow, y: bReceiveDecal, z: 디버그 본(미사용), w: 레벨 디버그 색
    int4 CDLODHeightmapSize; // xy: 높이맵 텍셀 수
    float4 CDLODGridParams; // x: 그리드 쿼드 수, y: ComponentSizeQuads
    float4 CDLODCameraPos; // xyz: 이 패스의 선택에 쓴 카메라 위치 (모프 거리 기준)
    float4 CDLODMorph[16]; // 레벨별 x: 모프 시작 거리 s_L, y: 1 / (e_L - s_L)

    // 레이어(Splat). 이름이 VF_Landscape의 cbuffer와 같아서 LandscapeLayerCommon.hlsli를 그대로 쓴다 (VF는 한 번에 하나만 포함된다)
    int4 CDLODLayerFlags; // x: Splat 디버그 on/off, y: 쓰는 웨이트맵 텍스처 수 (0~2)
    float4 LandscapeLayerParams; // x: 기본 레이어 타일 크기(쿼드), zw: 하이트맵 원점 (랜드스케이프 쿼드 좌표)
    float4 LandscapeLayerMapping; // x: cos(회전), y: sin(회전), z: PanU, w: PanV
    float4 LandscapeLayerMask0[8];
    float4 LandscapeLayerMask1[8];
    float4 LandscapeChannelDebugColors[8];
};

Texture2D<float> LandscapeCDLODHoleMask : register(t23);

bool LandscapeCDLODIsHole(float2 LocalXY)
{
    uint W, H;
    LandscapeCDLODHoleMask.GetDimensions(W, H);
    const int2 Leaf = clamp(int2(floor(LocalXY / CDLODGridParams.y)), int2(0, 0), int2(W, H) - 1);
    return LandscapeCDLODHoleMask.Load(int3(Leaf, 0)) > 0.5f;
}

#endif
