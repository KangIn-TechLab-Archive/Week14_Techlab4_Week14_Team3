#ifndef LANDSCAPE_LAYER_COMMON_HLSLI
#define LANDSCAPE_LAYER_COMMON_HLSLI

// 랜드스케이프 레이어(Splat) 공통: 섹션 경로(VF_Landscape)와 CDLOD 경로(VF_LandscapeCDLOD)가 같이 쓴다.
// 포함하기 전에 b6 cbuffer에 다음 이름이 있어야 한다:
//   LandscapeLayerParams (x: 기본 레이어 타일 크기), LandscapeLayerMapping, LandscapeLayerMask0/1[8], LandscapeChannelDebugColors[8]
// 웨이트맵을 읽어 GLandscapeWeights0/1, GLandscapeLayerXY를 채우는 함수는 VF마다 따로 있다 (섹션 0~1 UV / 전체 하이트맵 텍셀)

// UE WeightmapTextures: 레이어를 4개씩 RGBA에 담은 텍스처 (최대 2장). 섹션은 컴포넌트 크기, CDLOD는 랜드스케이프 전체 크기
Texture2D<float4> LandscapeWeightmap0 : register(t21);
Texture2D<float4> LandscapeWeightmap1 : register(t22);
SamplerState LandscapeWeightSampler : register(s1);

// Uber_PS가 머티리얼 그래프 평가 전에 채운다. 그래프 함수는 Uber_PS의 지역 변수를 볼 수 없어서 static 전역으로 넘긴다
static float4 GLandscapeWeights0 = float4(0.0f, 0.0f, 0.0f, 0.0f);
static float4 GLandscapeWeights1 = float4(0.0f, 0.0f, 0.0f, 0.0f);
static float2 GLandscapeLayerXY = float2(0.0f, 0.0f); // 랜드스케이프 공간 좌표 (쿼드)

// Splat(레이어 사용) 디버그: 각 채널 가중치 × 그 레이어의 디버그 색
float3 LandscapeLayerUsageDebugColor()
{
    float3 Color = float3(0.0f, 0.0f, 0.0f);
    [unroll] for (int Channel = 0; Channel < 4; ++Channel)
    {
        Color += GLandscapeWeights0[Channel] * LandscapeChannelDebugColors[Channel].rgb;
        Color += GLandscapeWeights1[Channel] * LandscapeChannelDebugColors[4 + Channel].rgb;
    }
    return Color;
}

// UE LandscapeLayerCoords와 같은 순서: 스케일 → 회전 → 이동 (액터 기본 매핑)
float2 LandscapeLayerTileUV(float2 LandscapeXY)
{
    const float2 Scaled = LandscapeXY / LandscapeLayerParams.x;
    const float C = LandscapeLayerMapping.x;
    const float S = LandscapeLayerMapping.y;
    return float2(C * Scaled.x - S * Scaled.y, S * Scaled.x + C * Scaled.y) + LandscapeLayerMapping.zw;
}

// 머티리얼 그래프 Landscape 노드가 부르는 함수 (RenderResourceManager의 그래프 코드 생성).
// Slot = 그래프의 레이어 이름 순서 (UMaterial::GetLandscapeLayerNames). 웨이트맵에 없는 레이어는 마스크가 0이라 0
float LandscapeGraphLayerWeight(uint Slot)
{
    return dot(GLandscapeWeights0, LandscapeLayerMask0[Slot]) + dot(GLandscapeWeights1, LandscapeLayerMask1[Slot]);
}

// UE LandscapeLayerCoords. Mapping = (Scale(쿼드), Rotation(도), PanU, PanV). Scale ≤ 0이면 액터의 LayerTileSize/회전/Pan을 쓴다
// WorldPosition은 랜드스케이프가 아닌 VF용 기본 구현과 시그니처를 맞추려고만 받는다
float2 LandscapeGraphLayerCoords(float3 WorldPosition, float4 Mapping)
{
    if (Mapping.x <= 0.0f)
    {
        return LandscapeLayerTileUV(GLandscapeLayerXY);
    }
    float S, C;
    sincos(radians(Mapping.y), S, C);
    const float2 Scaled = GLandscapeLayerXY / Mapping.x;
    return float2(C * Scaled.x - S * Scaled.y, S * Scaled.x + C * Scaled.y) + Mapping.zw;
}

#endif
