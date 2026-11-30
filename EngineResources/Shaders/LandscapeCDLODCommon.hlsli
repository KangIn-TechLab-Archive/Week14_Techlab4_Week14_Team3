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
};

#endif
