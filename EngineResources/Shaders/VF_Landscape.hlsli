// Landscape: 정점에는 격자 좌표만 있고, 높이와 노멀은 하이트맵 텍스처에서 읽는다 (UE FLandscapeVertexFactory)
// 입력 레이아웃은 VertexFactory.cpp의 GLandscapeElements와 같아야 한다
struct FVertexFactoryInput
{
    uint4 Packed : POSITION; // x, y: 이 LOD 격자 좌표, z: LOD 번호, w: 미사용
};

// 랜드스케이프 전체 하이트맵 하나 (t19: R16 높이, t20: R8G8 노멀 XY). 섹션은 LandscapeHeightmapOffset으로 자기 영역을 찾는다
Texture2D<float> LandscapeHeightmap : register(t19);
Texture2D<float2> LandscapeNormalMap : register(t20);
// UE WeightmapTextures: 컴포넌트에 칠해진 레이어를 4개씩 RGBA에 담은 텍스처 (최대 2장)
Texture2D<float4> LandscapeWeightmap0 : register(t21);
Texture2D<float4> LandscapeWeightmap1 : register(t22);
SamplerState LandscapeWeightSampler : register(s1);

// FLandscapeShaderParams(LandscapeRender.h)와 레이아웃이 같아야 한다
cbuffer LandscapeParams : register(b6)
{
    float4 LandscapeSectionParams; // x: 섹션 쿼드 수(64, 2^n), y: LOD0 한 변 정점 수(65), z: 섹션 LOD(소수, 이웃 차이 ≤1로 보정됨), w: LOD 디버그 색 on/off
    int4 LandscapeHeightmapOffset; // xy: 전체 하이트맵 안에서 이 섹션의 시작 텍셀, z: Splat(레이어 사용) 디버그 on/off, w: 웨이트맵 텍스처 수 (0~2)
    float4 LandscapeNeighborLODs; // x: -X, y: +X, z: -Y, w: +Y 이웃 섹션 LOD (이웃이 없으면 자기 LOD)
    float4 LandscapeLayerParams; // x: 기본 레이어 타일 크기(쿼드), y: Geomorph on/off (LODMethod), zw: 섹션 시작 쿼드 (SectionBase)
    float4 LandscapeLayerMapping; // x: cos(회전), y: sin(회전), z: PanU, w: PanV (액터 기본 매핑)
    // 그래프 레이어 슬롯마다 웨이트맵 채널 마스크 (UE LayerMask_<이름>). 가중치 = dot(W0, Mask0) + dot(W1, Mask1)
    float4 LandscapeLayerMask0[8];
    float4 LandscapeLayerMask1[8];
    float4 LandscapeChannelDebugColors[8]; // 웨이트맵 채널(텍스처*4+채널)의 레이어 디버그 색 (UE LayerUsageDebugColor)
};

// Uber_PS가 머티리얼 그래프 평가 전에 채운다. 그래프 함수는 Uber_PS의 지역 변수를 볼 수 없어서 static 전역으로 넘긴다
static float4 GLandscapeWeights0 = float4(0.0f, 0.0f, 0.0f, 0.0f);
static float4 GLandscapeWeights1 = float4(0.0f, 0.0f, 0.0f, 0.0f);
static float2 GLandscapeLayerXY = float2(0.0f, 0.0f); // 랜드스케이프 공간 좌표 (쿼드)

float2 LandscapeLayerXY(float2 SectionLocalXY)
{
    return LandscapeLayerParams.zw + SectionLocalXY;
}

float3 LandscapeLODColor(float LOD)
{
    const float3 Colors[6] =
    {
        float3(1.0f, 0.2f, 0.2f),
        float3(0.2f, 1.0f, 0.2f),
        float3(0.2f, 0.4f, 1.0f),
        float3(1.0f, 1.0f, 0.2f),
        float3(1.0f, 0.2f, 1.0f),
        float3(0.2f, 1.0f, 1.0f)
    }; // LOD5 청록
    return Colors[min((uint) max(LOD, 0.0f), 5u)];
}

// 섹션 0~1 UV로 웨이트맵을 읽는다 (정점 = 텍셀 중심). 정규화는 데이터를 만들 때 이미 했다 (UE와 같음)
// 웨이트맵이 없는 텍스처 슬롯은 읽지 않는다 (이전 드로우의 바인딩이 남아 있을 수 있다)
void LandscapeLoadWeights(float2 UV01)
{
    const float Verts = LandscapeSectionParams.y;
    const float2 SplatUV = UV01 * ((Verts - 1.0f) / Verts) + 0.5f / Verts;
    const int NumWeightmaps = LandscapeHeightmapOffset.w;
    GLandscapeWeights0 = NumWeightmaps > 0 ? LandscapeWeightmap0.Sample(LandscapeWeightSampler, SplatUV) : float4(0.0f, 0.0f, 0.0f, 0.0f);
    GLandscapeWeights1 = NumWeightmaps > 1 ? LandscapeWeightmap1.Sample(LandscapeWeightSampler, SplatUV) : float4(0.0f, 0.0f, 0.0f, 0.0f);
}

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
// Slot = 그래프의 레이어 이름 순서 (UMaterial::GetLandscapeLayerNames). 이 컴포넌트에 칠해지지 않은 레이어는 마스크가 0이라 0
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

// 메시 LOD(MeshLOD)로 그린 정점 Grid가 더 거친 LOD L에서 겹쳐지는 정점의 위치와 텍셀 (L >= MeshLOD)
// Grid >> 1 = 다음 LOD 정점이라, 모핑이 끝나면(alpha=1) LOD k 메시가 LOD k+1 메시와 정확히 같아진다
// 섹션 쿼드 수가 2^n이라 LOD L 정점 G는 LOD0 정점 (G << L)과 같은 자리다 → mip0 텍셀을 그대로 읽는다
void LandscapeSampleAtLOD(uint2 Grid, uint MeshLOD, uint L, out float2 LocalXY, out float Height, out float3 Normal)
{
    const uint2 G0 = (Grid >> (L - MeshLOD)) << L;
    LocalXY = float2(G0);
    // Load: 필터링 없이 정확한 값을 읽어야 CPU·PhysX 높이와 비트 단위로 같다
    const int3 Texel = int3(int2(G0) + LandscapeHeightmapOffset.xy, 0);
    Height = LandscapeDecodeHeight(LandscapeHeightmap.Load(Texel));
    Normal = LandscapeDecodeNormal(LandscapeNormalMap.Load(Texel));
}

// 가장자리 보간 띠의 폭 (거친 쪽 LOD의 쿼드 수). 클수록 전이가 부드럽고, 작을수록 섹션 안쪽이 자기 LOD를 넓게 유지
static const float LandscapeEdgeBandQuads = 2.0f;

// 정점의 LOD: 섹션 안쪽은 섹션 LOD 그대로, 경계 근처 띠 안에서만 max(내 LOD, 이웃 LOD)로 넘어간다
// 가장 가까운 변 하나만 보므로 변 위의 정점은 그 변을 공유하는 두 섹션이 같은 값을 쓴다 (Crack 방지)
float LandscapeVertexLOD(float2 UV01)
{
    const float SectionLOD = LandscapeSectionParams.z;
    const float2 FromCenter = UV01 - 0.5f;
    const float2 Dist = abs(FromCenter);
    
    float NeighborLOD;
    if(Dist.x >= Dist.y)
        NeighborLOD = (FromCenter.x < 0.0f) ? LandscapeNeighborLODs.x : LandscapeNeighborLODs.y;
    else
        NeighborLOD = (FromCenter.y < 0.0f) ? LandscapeNeighborLODs.z : LandscapeNeighborLODs.w;
    const float EdgeLOD = max(SectionLOD, NeighborLOD);
    
    const float EdgeDist = max(Dist.x, Dist.y) * 2.0f;
    
    const float Band = saturate(2.0f * LandscapeEdgeBandQuads * exp2(EdgeLOD) / LandscapeSectionParams.x);
    // Discrete(Geomorph off)는 띠 보간 없이 변 위 정점만 이웃 LOD로 맞춘다 (CPU가 LOD를 정수로 내려 보낸다)
    const bool bGeomorph = LandscapeLayerParams.y > 0.5f;
    const float T = bGeomorph ? saturate((EdgeDist - (1.0f - Band)) / max(Band, 1.0e-4f)) : 0.0f;

    return (EdgeDist >= 1.0f) ? EdgeLOD : lerp(SectionLOD, EdgeLOD, T);
}

FVFIntermediates VF_GetIntermediates(FVertexFactoryInput Input, float4x4 World, float4x4 NormalMatrix)
{
    const uint MeshLOD = Input.Packed.z;
    const uint2 Grid = Input.Packed.xy;

    // 이 정점이 보여야 할 LOD (소수): 섹션 중앙 = 섹션 LOD, 변 = max(나, 이웃)
    const float MeshQuads = (float) (((uint) LandscapeSectionParams.x) >> MeshLOD);
    const float TargetLOD = max(LandscapeVertexLOD(float2(Grid) / MeshQuads), (float) MeshLOD);

    const uint LodA = (uint) TargetLOD;
    const float MorphAlpha = TargetLOD - (float) LodA;

    float2 XYA, XYB;
    float HeightA, HeightB;
    float3 NormalA, NormalB;
    LandscapeSampleAtLOD(Grid, MeshLOD, LodA, XYA, HeightA, NormalA);
    LandscapeSampleAtLOD(Grid, MeshLOD, LodA + 1, XYB, HeightB, NormalB);

    const float2 LocalXY = lerp(XYA, XYB, MorphAlpha);
    const float Height = lerp(HeightA, HeightB, MorphAlpha);
    const float3 LocalNormal = normalize(lerp(NormalA, NormalB, MorphAlpha));

    const float3 LocalPos = float3(LocalXY, Height);
    // Z-up: 접선은 +X 방향을 표면에 투영
    const float3 LocalTangent = normalize(float3(1.0f, 0.0f, 0.0f) - LocalNormal * LocalNormal.x);

    // 모핑된 위치 기준 0~1 → 정점이 움직여도 텍스처가 미끄러지지 않는다 (Phase 3에서 Splat/타일링 UV로 교체)
    const float2 UV = LocalXY / LandscapeSectionParams.x;

    float4 Color = float4(1.0f, 1.0f, 1.0f, 1.0f);
    if (LandscapeSectionParams.w > 0.5f)
    {
        Color = float4(TargetLOD, 0.0f, 0.0f, 1.0f);
    }

    return VF_LocalToWorld(LocalPos, LocalNormal, float4(LocalTangent, 1.0f), UV, Color, World, NormalMatrix);
}