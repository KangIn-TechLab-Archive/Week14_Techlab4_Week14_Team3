#ifndef LANDSCAPE_CDLOD_COMMON_HLSLI
#define LANDSCAPE_CDLOD_COMMON_HLSLI

cbuffer LandscapeCDLODParams : register(b6)
{
    matrix CDLODLocalToWorld;
    matrix CDLODNormalMatrix;
    float4 CDLODFlags; // x: bReceiveShadow
    int4 CDLODHeightmapSize; // xy: 높이맵 텍셀 수
    float4 CDLODGridParams; // x: 그리드 쿼드 수, y: ComponentSizeQuads
};

#endif
