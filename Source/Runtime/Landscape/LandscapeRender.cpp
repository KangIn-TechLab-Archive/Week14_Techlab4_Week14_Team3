#include "EnginePCH.h"
#include "LandscapeRender.h"
#include "Core/Misc/Paths.h"
#include "Asset/AssetUtils.h"
#include "Render/ImageLoader.h"
#include "LandscapeComponent.h"
#include "LandscapeDataAccess.h"
#include "LandscapeProxy.h"
#include "LandscapeLayerInfoObject.h"
#include "Asset/AssetManager.h"
#include "Render/Buffer.h"
#include "Render/Material.h"
#include "Render/MaterialRenderProxy.h"
#include "Render/RenderCommand.h"
#include "Render/Texture2D.h"
#include <algorithm>
#include <memory>

namespace
{
    TMap<int32, TWeakPtr<FLandscapeSharedBuffers>>& GetSharedBuffersCache()
    {
        static TMap<int32, TWeakPtr<FLandscapeSharedBuffers>> Cache;
        return Cache;
    }

    uint8 PackUnit(float V)
    {
        return static_cast<uint8>(std::clamp(V * 0.5f + 0.5f, 0.0f, 1.0f) * 255.0f + 0.5f);
    }

    // 전체 높이 배열의 (X, Y) 정점 노멀 → R8G8 (중앙차분, 가장자리는 한쪽 차분). 생성과 부분 갱신이 같은 식을 써야 이음새가 없다
    void PackNormalTexel(const TArray<uint16>& Heights, int32 SizeX, int32 SizeY, int32 X, int32 Y, uint8* OutTexel)
    {
        auto RawAt = [&](int32 PX, int32 PY) -> float { return Heights[PY * SizeX + PX]; };
        const int32 X0 = std::max(X - 1, 0), X1 = std::min(X + 1, SizeX - 1);
        const int32 Y0 = std::max(Y - 1, 0), Y1 = std::min(Y + 1, SizeY - 1);
        const float DhDx = (RawAt(X1, Y) - RawAt(X0, Y)) * LANDSCAPE_ZSCALE / static_cast<float>(std::max(X1 - X0, 1));
        const float DhDy = (RawAt(X, Y1) - RawAt(X, Y0)) * LANDSCAPE_ZSCALE / static_cast<float>(std::max(Y1 - Y0, 1));
        const FVector N = FVector(-DhDx, -DhDy, 1.0f).Normalized();
        OutTexel[0] = PackUnit(N.X);
        OutTexel[1] = PackUnit(N.Y);
    }

    TMap<const void*, TWeakPtr<FLandscapeRenderSystem>>& GetRenderSystemCache()
    {
        static TMap<const void*, TWeakPtr<FLandscapeRenderSystem>> Cache;
        return Cache;
    }

    const FIntPoint GNeighborOffsets[4] = { { -1, 0 },{ 1, 0 },{ 0, -1 },{ 0, 1 } };

    FIntPoint OffsetKey(FIntPoint Key, const FIntPoint& Offset)
    {
        return { Key.X + Offset.X, Key.Y + Offset.Y };
    }

    float SmoothStep(float Edge0, float Edge1, float X)
    {
        if (Edge1 <= Edge0)
        {
            return X >= Edge1 ? 1.0f : 0.0f;
        }
        const float T = std::clamp((X - Edge0) / (Edge1 - Edge0), 0.0f, 1.0f);
        return T * T * (3.0f - 2.0f * T);
    }

    // 액터·머티리얼에서 렌더에만 쓰이는 값 → 랜드스케이프 공통 셰이더 파라미터 (모든 섹션이 같은 값).
    // 레이어 마스크는 랜드스케이프 전체 웨이트맵의 채널 할당(CDLOD 경로와 같은 텍스처)과 머티리얼 그래프 레이어 이름을 짝짓는다 (UE LayerMask_<이름>)
    void ApplyLandscapeRenderSettings(const ALandscapeProxy* Landscape, const UMaterialInterface* Material, FLandscapeShaderParams& Params)
    {
        static const TArray<FWeightmapLayerAllocationInfo> NoAllocations{};
        const TArray<FWeightmapLayerAllocationInfo>& Allocations = Landscape ? Landscape->GetCDLODWeightmapAllocations() : NoAllocations;
        LandscapeRender::BuildLayerMasks(Allocations, Material, Params.LayerMasks0, Params.LayerMasks1, Params.ChannelDebugColors);
        Params.NumWeightmaps = Landscape
            ? std::min((Allocations.Num() + 3) / 4, static_cast<int32>(Landscape->GetCDLODWeightmaps().Num()))
            : 0;
        Params.HeightmapSizeX = Landscape ? std::max(Landscape->GetHeightmapSize().X, 1) : 1;
        Params.HeightmapSizeY = Landscape ? std::max(Landscape->GetHeightmapSize().Y, 1) : 1;

        Params.DebugLODColor = (Landscape && Landscape->bDebugLODColor) ? 1.0f : 0.0f;
        Params.GeomorphEnabled = (Landscape && Landscape->LODMethod == ELandscapeLODMethod::Geomorph) ? 1.0f : 0.0f;
        Params.DebugSplat = (Landscape && Landscape->bDebugSplat) ? 1 : 0;
        Params.LayerTileSize = Landscape ? std::max(Landscape->LayerTileSize, 0.01f) : 8.0f;
        const float MappingRadians = FMath::DegreesToRadians(Landscape ? Landscape->LayerMappingRotation : 0.0f);
        Params.LayerMapping[0] = std::cos(MappingRadians);
        Params.LayerMapping[1] = std::sin(MappingRadians);
        Params.LayerMapping[2] = Landscape ? Landscape->LayerMappingPanU : 0.0f;
        Params.LayerMapping[3] = Landscape ? Landscape->LayerMappingPanV : 0.0f;
    }

    void LogSplatCoverage(const char* Source, const TArray<uint8>& Weights, int32 SizeX, int32 SizeY)
    {
        double Sum[4]{};
        for (int32 i = 0; i < Weights.Num(); i += 4)
        {
            for (int32 c = 0; c < 4; ++c) Sum[c] += Weights[i + c];
        }
        const double Inv = 100.0 / (255.0 * static_cast<double>(std::max(SizeX * SizeY, 1)));
        KRS_LOG(Info, "[Landscape] Splat {}: {}x{}, Grass {:.1f}% Dirt {:.1f}% Rock {:.1f}% Snow {:.1f}%",
            Source, SizeX, SizeY, Sum[0] * Inv, Sum[1] * Inv, Sum[2] * Inv, Sum[3] * Inv);
    }
}

TSharedPtr<FLandscapeSharedBuffers> FLandscapeSharedBuffers::GetOrCreate(int32 SubsectionSizeVerts)
{
    TWeakPtr<FLandscapeSharedBuffers>& Slot = GetSharedBuffersCache().FindOrAdd(SubsectionSizeVerts);
    if (TSharedPtr<FLandscapeSharedBuffers> Existing = Slot.lock())
    {
        return Existing;
    }
    TSharedPtr<FLandscapeSharedBuffers> Created = std::make_shared<FLandscapeSharedBuffers>(SubsectionSizeVerts);
    Slot = Created;
    return Created;
}

FLandscapeSharedBuffers::FLandscapeSharedBuffers(int32 InSubsectionSizeVerts)
    : SubsectionSizeVerts(InSubsectionSizeVerts)
{
	int32 Quads = SubsectionSizeVerts - 1;
    assert(InSubsectionSizeVerts >= 2 && InSubsectionSizeVerts <= 256);
    assert((Quads & (Quads - 1)) == 0);

    std::vector<FLandscapeVertex> Vertices;
    std::vector<uint32> Indices;
    for (int32 LOD = 0; Quads >= 1; ++LOD, Quads >>= 1)
    {
		const int32 Verts = Quads + 1;

        LODVertexOffsets.push_back(static_cast<int32>(Vertices.size()));
        for (int32 Y = 0; Y < Verts; ++Y)
        {
            for (int32 X = 0; X < Verts; ++X)
            {
                Vertices.push_back({ static_cast<uint8>(X), static_cast<uint8>(Y), static_cast<uint8>(LOD), 0 });
            }
        }

        LODFirstIndices.push_back(static_cast<uint32>(Indices.size()));
        for (int32 Y = 0; Y < Verts - 1; ++Y)
        {
            for (int32 X = 0; X < Verts - 1; ++X)
            {
                const uint32 I00 = static_cast<uint32>(Y * Verts + X);
                const uint32 I10 = I00 + 1;
                const uint32 I01 = I00 + static_cast<uint32>(Verts);
                const uint32 I11 = I01 + 1;
                Indices.insert(Indices.end(), { I00, I10, I11 });
                Indices.insert(Indices.end(), { I00, I11, I01 });
            }
        }
        LODIndexCounts.push_back(static_cast<uint32>(Indices.size()) - LODFirstIndices.back());

        // A closed line strip follows the outside grid vertices of this LOD.
        const int32 Last = Verts - 1;
        for (int32 X = 0; X < Last; ++X) Indices.push_back(X);
        for (int32 Y = 0; Y < Last; ++Y) Indices.push_back(Y * Verts + Last);
        for (int32 X = Last; X > 0; --X) Indices.push_back(Last * Verts + X);
        for (int32 Y = Last; Y > 0; --Y) Indices.push_back(Y * Verts);
        Indices.push_back(0);
    }

    VertexBuffer = RenderCommand::CreateStaticVertexBuffer(Vertices.data(), static_cast<uint32>(Vertices.size() * sizeof(FLandscapeVertex)), sizeof(FLandscapeVertex));
    IndexBuffer = RenderCommand::CreateStaticIndexBuffer(Indices.data(), static_cast<uint32>(Indices.size()));

    KRS_LOG(Info, "[Landscape] SharedBuffers: {} verts/side, {} LODs, {} total verts, {} total indices", SubsectionSizeVerts, GetNumLODs(), Vertices.size(), Indices.size());
}

FLandscapeSharedBuffers::~FLandscapeSharedBuffers()
{
    // 마지막 섹션 프록시가 사라져야 불린다. 레벨 전환마다 한 번 찍히면 공유 VB/IB가 해제된 것
    KRS_LOG(Info, "[Landscape] SharedBuffers released: {} verts/side", SubsectionSizeVerts);
}

UTexture2D* LandscapeRender::CreateHeightmapTexture(const TArray<uint16>& Heights, int32 SizeX, int32 SizeY)
{
    assert(SizeX > 0 && SizeY > 0 && Heights.Num() == SizeX * SizeY);
    return UTexture2D::CreateDynamicTexture(static_cast<uint32>(SizeX), static_cast<uint32>(SizeY), ETextureFormat::R16_UNorm, Heights.GetData());
}

UTexture2D* LandscapeRender::CreateNormalMapTexture(const TArray<uint16>& Heights, int32 SizeX, int32 SizeY)
{
    assert(SizeX > 0 && SizeY > 0 && Heights.Num() == SizeX * SizeY);

    std::vector<uint8> Pixels(static_cast<size_t>(SizeX) * SizeY * 2);
    for (int32 Y = 0; Y < SizeY; ++Y)
    {
        for (int32 X = 0; X < SizeX; ++X)
        {
            PackNormalTexel(Heights, SizeX, SizeY, X, Y, &Pixels[(static_cast<size_t>(Y) * SizeX + X) * 2]);
        }
    }

    return UTexture2D::CreateDynamicTexture(static_cast<uint32>(SizeX), static_cast<uint32>(SizeY), ETextureFormat::R8G8_UNorm, Pixels.data());
}

void LandscapeRender::UpdateHeightmapRegion(UTexture2D* Heightmap, UTexture2D* NormalMap, const TArray<uint16>& Heights, int32 SizeX, int32 SizeY, FIntPoint Min, FIntPoint Max)
{
    Min.X = std::max(Min.X, 0);
    Min.Y = std::max(Min.Y, 0);
    Max.X = std::min(Max.X, SizeX - 1);
    Max.Y = std::min(Max.Y, SizeY - 1);
    if (Min.X > Max.X || Min.Y > Max.Y || Heights.Num() != SizeX * SizeY)
    {
        return;
    }

    const int32 W = Max.X - Min.X + 1;
    const int32 H = Max.Y - Min.Y + 1;
    if (Heightmap && Heightmap->GetResource())
    {
        // 원본 배열의 한 행이 그대로 텍스처 한 행이다 → 시작 위치와 원본 행 간격만 넘긴다
        RenderCommand::UpdateTextureSubregion(Heightmap->GetResource(), static_cast<uint32>(Min.X), static_cast<uint32>(Min.Y),
            static_cast<uint32>(W), static_cast<uint32>(H), &Heights[Min.Y * SizeX + Min.X], static_cast<uint32>(SizeX) * sizeof(uint16));
    }
    if (NormalMap && NormalMap->GetResource())
    {
        std::vector<uint8> Pixels(static_cast<size_t>(W) * H * 2);
        for (int32 Y = 0; Y < H; ++Y)
        {
            for (int32 X = 0; X < W; ++X)
            {
                PackNormalTexel(Heights, SizeX, SizeY, Min.X + X, Min.Y + Y, &Pixels[(static_cast<size_t>(Y) * W + X) * 2]);
            }
        }
        RenderCommand::UpdateTextureSubregion(NormalMap->GetResource(), static_cast<uint32>(Min.X), static_cast<uint32>(Min.Y),
            static_cast<uint32>(W), static_cast<uint32>(H), Pixels.data(), static_cast<uint32>(W) * 2u);
    }
}

void LandscapeRender::BuildAutoSplatWeights(const TArray<uint16>& Heights, int32 SizeX, int32 SizeY, const FSplatAutoSettings& Settings, TArray<uint8>& OutWeights)
{
    OutWeights.SetNum(SizeX * SizeY * 4);

    uint16 MinRaw = UINT16_MAX;
    uint16 MaxRaw = 0;
    for (uint16 H : Heights)
    {
        MinRaw = std::min(MinRaw, H);
        MaxRaw = std::max(MaxRaw, H);
    }
    const float InvRange = (MaxRaw > MinRaw) ? 1.0f / static_cast<float>(MaxRaw - MinRaw) : 0.0f;

    auto LocalAt = [&](int32 X, int32 Y) -> float
        {
            return LandscapeDataAccess::GetLocalHeight(Heights[Y * SizeX + X]);
        };

    const float W = Settings.BlendWidth;

    for (int32 Y = 0; Y < SizeY; ++Y)
    {
        for (int32 X = 0; X < SizeX; ++X)
        {
            const float HeightN = static_cast<float>(Heights[Y * SizeX + X] - MinRaw) * InvRange;
            
            const int32 X0 = std::max(X - 1, 0), X1 = std::min(X + 1, SizeX - 1);
            const int32 Y0 = std::max(Y - 1, 0), Y1 = std::min(Y + 1, SizeY - 1);
            const float DhDx = (LocalAt(X1, Y) - LocalAt(X0, Y)) / static_cast<float>(std::max(X1 - X0, 1));
            const float DhDy = (LocalAt(X, Y1) - LocalAt(X, Y0)) / static_cast<float>(std::max(Y1 - Y0, 1));
            const FVector N = FVector(-DhDx, -DhDy, 1.0f).Normalized();
            const float SlopeDeg = std::acos(std::clamp(N.Z, -1.0f, 1.0f)) * (180.0f / PI);

            const float Snow = SmoothStep(Settings.HeightHigh - W, Settings.HeightHigh + W, HeightN);
            const float Dirt = SmoothStep(Settings.HeightLow - W, Settings.HeightLow + W, HeightN) * (1.0f - Snow);
            const float Grass = 1.0f - Snow - Dirt;
            const float Rock = SmoothStep(Settings.SlopeStartDeg, Settings.SlopeFullDeg, SlopeDeg);
            const float Keep = 1.0f - Rock;
            const float Layer[4] = { Grass * Keep, Dirt * Keep, Rock, Snow * Keep };

            uint8* P = &OutWeights[(Y * SizeX + X) * 4];
            for (int32 i = 0; i < 4; ++i)
            {
                P[i] = static_cast<uint8>(std::clamp(Layer[i], 0.0f, 1.0f) * 255.0f + 0.5f);
            }
        }
    }

    LogSplatCoverage("Auto", OutWeights, SizeX, SizeY);
}

bool LandscapeRender::LoadSplatWeightsFromImage(const FString& Path, int32 SizeX, int32 SizeY, TArray<uint8>& OutWeights, FString& OutError)
{
    if (Path.empty())
    {
        OutError = "SplatMapPath is empty";
        return false;
    }

    const FString Resolved = FAssetUtils::ResolveAssetFilePath(Path);
    const FImageData Image = ImageLoader::Load(Resolved);
    if (!Image.IsValid() || Image.BytesPerPixel != 4 || Image.Width == 0 || Image.Height == 0)
    {
        OutError = std::format("Failed to load splat map: {}", Resolved);
        return false;
    }

    const int32 W = static_cast<int32>(Image.Width);
    const int32 H = static_cast<int32>(Image.Height);
    const uint8* Src = Image.Pixels.GetData();

    bool bHasAlpha = false;
    for (int32 i = 3; i < Image.Pixels.Num(); i += 4)
    {
        if (Src[i] != 255)
        {
            bHasAlpha = true;
            break;
        }
    }

    auto At = [&](int32 X, int32 Y, int32 C) -> float
        {
            return static_cast<float>(Src[(Y * W + X) * 4 + C]);
        };

    OutWeights.SetNum(SizeX * SizeY * 4);
    for (int32 Y = 0; Y < SizeY; ++Y)
    {
        for (int32 X = 0; X < SizeX; ++X)
        {
            const float U = SizeX > 1 ? static_cast<float>(X) * static_cast<float>(W - 1) / static_cast<float>(SizeX - 1) : 0.0f;
            const float V = SizeY > 1 ? static_cast<float>(Y) * static_cast<float>(H - 1) / static_cast<float>(SizeY - 1) : 0.0f;
            const int32 X0 = static_cast<int32>(U), X1 = std::min(X0 + 1, W - 1);
            const int32 Y0 = static_cast<int32>(V), Y1 = std::min(Y0 + 1, H - 1);
            const float TX = U - static_cast<float>(X0);
            const float TY = V - static_cast<float>(Y0);

            float Layer[4];
            float Sum = 0.0f;
            for (int32 c = 0; c < 4; ++c)
            {
                const float Top = At(X0, Y0, c) + (At(X1, Y0, c) - At(X0, Y0, c)) * TX;
                const float Bottom = At(X0, Y1, c) + (At(X1, Y1, c) - At(X0, Y1, c)) * TX;
                Layer[c] = (c == 3 && !bHasAlpha) ? 0.0f : Top + (Bottom - Top) * TY;
                Sum += Layer[c];
            }

            uint8* P = &OutWeights[(Y * SizeX + X) * 4];
            if (Sum <= 0.0f)
            {
                P[0] = 255; 
                P[1] = 0; 
                P[2] = 0; 
                P[3] = 0;
                continue;
            }
            for (int32 c = 0; c < 4; ++c)
            {
                P[c] = static_cast<uint8>(Layer[c] / Sum * 255.0f + 0.5f);
            }
        }
    }

    if (W != SizeX || H != SizeY)
    {
        KRS_LOG(Warning, "[Landscape] Splat map {}x{} resampled to grid {}x{}", W, H, SizeX, SizeY);
    }
    LogSplatCoverage("Texture", OutWeights, SizeX, SizeY);
    return true;
}

bool LandscapeRender::LoadLayerWeightsFromImage(const FString& Path, int32 SizeX, int32 SizeY, TArray<uint8>& OutWeights, FString& OutError)
{
    if (Path.empty())
    {
        OutError = "Layer image path is empty";
        return false;
    }

    const FString Resolved = FAssetUtils::ResolveAssetFilePath(Path);
    const FImageData Image = ImageLoader::Load(Resolved);
    if (!Image.IsValid() || Image.BytesPerPixel != 4 || Image.Width == 0 || Image.Height == 0)
    {
        OutError = std::format("Failed to load layer image: {}", Resolved);
        return false;
    }

    const int32 W = static_cast<int32>(Image.Width);
    const int32 H = static_cast<int32>(Image.Height);
    const uint8* Src = Image.Pixels.GetData();
    auto At = [&](int32 X, int32 Y) -> float { return static_cast<float>(Src[(Y * W + X) * 4]); };

    OutWeights.SetNum(SizeX * SizeY);
    for (int32 Y = 0; Y < SizeY; ++Y)
    {
        for (int32 X = 0; X < SizeX; ++X)
        {
            const float U = SizeX > 1 ? static_cast<float>(X) * static_cast<float>(W - 1) / static_cast<float>(SizeX - 1) : 0.0f;
            const float V = SizeY > 1 ? static_cast<float>(Y) * static_cast<float>(H - 1) / static_cast<float>(SizeY - 1) : 0.0f;
            const int32 X0 = static_cast<int32>(U), X1 = std::min(X0 + 1, W - 1);
            const int32 Y0 = static_cast<int32>(V), Y1 = std::min(Y0 + 1, H - 1);
            const float TX = U - static_cast<float>(X0);
            const float TY = V - static_cast<float>(Y0);
            const float Top = At(X0, Y0) + (At(X1, Y0) - At(X0, Y0)) * TX;
            const float Bottom = At(X0, Y1) + (At(X1, Y1) - At(X0, Y1)) * TX;
            OutWeights[Y * SizeX + X] = static_cast<uint8>(std::clamp(Top + (Bottom - Top) * TY + 0.5f, 0.0f, 255.0f));
        }
    }

    if (W != SizeX || H != SizeY)
    {
        KRS_LOG(Warning, "[Landscape] Layer image {}x{} resampled to grid {}x{}", W, H, SizeX, SizeY);
    }
    return true;
}

void LandscapeRender::ExtractSectionChannel(const TArray<uint8>& GridWeights, int32 SizeX, int32 SizeY, int32 BaseX, int32 BaseY, int32 Size, int32 Channel, TArray<uint8>& OutWeights)
{
    OutWeights.SetNum(Size * Size);
    for (int32 Y = 0; Y < Size; ++Y)
    {
        for (int32 X = 0; X < Size; ++X)
        {
            const int32 GX = std::clamp(BaseX + X, 0, SizeX - 1);
            const int32 GY = std::clamp(BaseY + Y, 0, SizeY - 1);
            OutWeights[Y * Size + X] = GridWeights[(GY * SizeX + GX) * 4 + Channel];
        }
    }
}

UTexture2D* LandscapeRender::CreateWeightmapTexture(const std::vector<uint8>& Pixels, int32 Size)
{
    std::vector<std::vector<uint8>> Mips;
    Mips.push_back(Pixels);
    return UTexture2D::CreateDynamicTextureMips(static_cast<uint32>(Size), static_cast<uint32>(Size), Mips);
}

UTexture2D* LandscapeRender::CreateWeightmapTexture(const std::vector<uint8>& Pixels, int32 SizeX, int32 SizeY)
{
    std::vector<std::vector<uint8>> Mips;
    Mips.push_back(Pixels);
    return UTexture2D::CreateDynamicTextureMips(static_cast<uint32>(SizeX), static_cast<uint32>(SizeY), Mips);
}

void LandscapeRender::BuildLayerMasks(const TArray<FWeightmapLayerAllocationInfo>& Allocations, const UMaterialInterface* Material,
    float (&OutMasks0)[LandscapeMaxGraphLayers][4], float (&OutMasks1)[LandscapeMaxGraphLayers][4],
    float (&OutChannelDebugColors)[LandscapeMaxComponentLayers][4])
{
    std::memset(OutMasks0, 0, sizeof(OutMasks0));
    std::memset(OutMasks1, 0, sizeof(OutMasks1));
    std::memset(OutChannelDebugColors, 0, sizeof(OutChannelDebugColors));

    for (const FWeightmapLayerAllocationInfo& Allocation : Allocations)
    {
        if (!Allocation.LayerInfo)
        {
            continue;
        }
        const int32 Channel = Allocation.WeightmapTextureIndex * 4 + Allocation.WeightmapTextureChannel;
        const FLinearColor& Color = Allocation.LayerInfo->LayerUsageDebugColor;
        OutChannelDebugColors[Channel][0] = Color.R;
        OutChannelDebugColors[Channel][1] = Color.G;
        OutChannelDebugColors[Channel][2] = Color.B;
        OutChannelDebugColors[Channel][3] = 1.0f;
    }

    TArray<FString> GraphLayers;
    if (const UMaterial* BaseMaterial = Material ? Material->GetBaseMaterial() : nullptr)
    {
        BaseMaterial->GetLandscapeLayerNames(GraphLayers);
    }
    for (int32 Slot = 0; Slot < GraphLayers.Num() && Slot < LandscapeMaxGraphLayers; ++Slot)
    {
        for (const FWeightmapLayerAllocationInfo& Allocation : Allocations)
        {
            if (Allocation.LayerInfo && Allocation.LayerInfo->LayerName == GraphLayers[Slot])
            {
                float (*Masks)[4] = Allocation.WeightmapTextureIndex == 0 ? OutMasks0 : OutMasks1;
                Masks[Slot][Allocation.WeightmapTextureChannel] = 1.0f;
                break;
            }
        }
    }
}

FLandscapeSceneProxy::FLandscapeSceneProxy(ULandscapeComponent* InComponent)
    : FPrimitiveSceneProxy(InComponent)
{
    bLandscape = true;
    const int32 SubsectionSizeVerts = InComponent->ComponentSizeQuads + 1;
    SharedBuffers = FLandscapeSharedBuffers::GetOrCreate(SubsectionSizeVerts);

    ALandscapeProxy* Landscape = InComponent->GetLandscapeProxy();
    assert(Landscape);

    Material = (Landscape && Landscape->LandscapeMaterial) ? Landscape->LandscapeMaterial : UAssetManager::GetAssetByPath<UMaterial>("DefaultMaterial");

    // 버텍스 팩토리·상수 버퍼·텍스처는 랜드스케이프 하나에 하나 (RenderSystem). 섹션은 데이터 버퍼의 슬롯 하나만 갖는다
    SectionKey = { InComponent->SectionBaseX / InComponent->ComponentSizeQuads,
                   InComponent->SectionBaseY / InComponent->ComponentSizeQuads };
    RenderSystem = FLandscapeRenderSystem::GetOrCreate(Landscape);
    RenderSystem->InitSharedResources(Landscape, *SharedBuffers, InComponent->ComponentSizeQuads);
    RenderSystem->RefreshSharedParams(Landscape, Material, true);
    SectionSlot = RenderSystem->RegisterSection(SectionKey, this);
    RenderSystem->SetSectionStatic(SectionSlot,
        InComponent->SectionBaseX - Landscape->GetHeightmapOrigin().X,
        InComponent->SectionBaseY - Landscape->GetHeightmapOrigin().Y,
        static_cast<float>(InComponent->SectionBaseX),
        static_cast<float>(InComponent->SectionBaseY));

    LODMethod = Landscape ? Landscape->LODMethod : ELandscapeLODMethod::Discrete;

    LastLODIndex = std::min(SharedBuffers->GetNumLODs() - 1, 3);

    const float LOD0ScreenSize = Landscape ? Landscape->LOD0ScreenSize : 0.5f;
    const float LOD0Distribution = std::max(Landscape ? Landscape->LOD0DistributionSetting : 1.25f, 1.01f);
    const float LODDistribution = std::max(Landscape ? Landscape->LODDistributionSetting : 3.0f, 1.01f);

    const float LOD1ScreenSize = LOD0ScreenSize / LOD0Distribution;
    LOD0ScreenSizeSq = LOD0ScreenSize * LOD0ScreenSize;
    LOD1ScreenSizeSq = LOD1ScreenSize * LOD1ScreenSize;
    LogLODDistributionSq = std::log(LODDistribution * LODDistribution);

    LastLODScreenSizeSq = LOD1ScreenSizeSq / std::pow(LODDistribution * LODDistribution, static_cast<float>(LastLODIndex - 1));
}

FLandscapeSceneProxy::~FLandscapeSceneProxy()
{
    if (RenderSystem)
    {
        RenderSystem->UnregisterSection(SectionKey, this, SectionSlot);
    }
}

const ALandscapeProxy* FLandscapeSceneProxy::GetLandscape() const
{
    const ULandscapeComponent* LandscapeComponent = static_cast<const ULandscapeComponent*>(GetComponent());
    return LandscapeComponent ? LandscapeComponent->GetLandscapeProxy() : nullptr;
}

void FLandscapeSceneProxy::OnTransformUpdated()
{
    // LOD 구(= 경계)가 바뀌었으니 다음 뷰에서 섹션 LOD를 다시 계산하게 한다
    if (RenderSystem)
    {
        RenderSystem->MarkDirty();
    }
}

void FLandscapeSceneProxy::UpdateRenderState()
{
    RenderState.reset();
    UpdateCommonFlags();

    // bDebugSplat·LayerTileSize·레이어 매핑 등 액터 설정이 바뀌었다 → 랜드스케이프 공통 파라미터를 다시 만든다 (섹션 수만큼 불려도 바뀐 경우만 올린다)
    if (RenderSystem)
    {
        RenderSystem->RefreshSharedParams(GetLandscape(), Material, true);
    }
}

void FLandscapeSceneProxy::DrawStaticElements(FStaticPrimitiveDrawInterface* PDI) const
{
    const FLandscapeVertexFactory* VertexFactory = RenderSystem ? RenderSystem->GetVertexFactory() : nullptr;
    if (!PDI || !SharedBuffers || !VertexFactory || !VertexFactory->IsValid() || !Material)
    {
        return;
    }

    // LOD마다 배치 하나. 모든 섹션이 같은 버텍스 팩토리·상수 버퍼·텍스처를 가리키므로
    // 같은 LOD의 섹션 커맨드는 상태 버킷이 같아져 SubmitVisibleCommands에서 인스턴스 드로우 하나로 묶인다.
    // 섹션 LOD가 바뀌어도 섹션 데이터 버퍼만 바뀌므로 캐시된 커맨드를 다시 만들 필요가 없다
    for (int32 LOD = 0; LOD <= LastLODIndex; ++LOD)
    {
        FStaticMeshBatch Batch;
        Batch.PrimitiveSceneProxy = this;
        Batch.PrimitiveIndex = GetPrimitiveId();
        Batch.VertexFactory = VertexFactory;
        Batch.Material = Material;
        Batch.LODIndex = static_cast<uint8>(LOD);
        Batch.bCastShadow = bCastsShadow;
        Batch.bUsesGPUScene = true;
        Batch.bIsLandscape = true;

        FMeshBatchElement& Element = Batch.Elements.AddDefaulted_GetRef();
        Element.Proxy = this;
        Element.IndexBuffer = SharedBuffers->GetIndexBuffer();
        Element.FirstIndex = SharedBuffers->GetLODFirstIndex(LOD);
        Element.IndexCount = SharedBuffers->GetLODIndexCount(LOD);
        Element.BaseVertexLocation = SharedBuffers->GetLODVertexOffset(LOD);
        Element.PrimitiveId = GetPrimitiveId();
        Element.bReceiveShadow = bReceiveShadow;
        Element.bReceiveDecal = bReceivesDecals;

        PDI->DrawMesh(Batch);
    }
}

uint32 FLandscapeSceneProxy::GetLODTriangleCount(uint32 LODIndex) const
{
    if (!SharedBuffers)
    {
        return 0;
    }
    return SharedBuffers->GetLODIndexCount(std::min(static_cast<int32>(LODIndex), LastLODIndex)) / 3;
}

void FLandscapeSceneProxy::ComputeViewLOD(const FViewContext& View, uint8& InOutLOD) const
{
    if (!SharedBuffers || !RenderSystem)
    {
        return;
    }

    // 머티리얼 그래프가 편집되거나(Landscape 노드의 레이어 이름 등) 전체 웨이트맵 채널 할당이 바뀌면 공통 파라미터를 다시 만든다.
    // 섹션마다 불리지만 개정 번호 비교뿐이라 O(1)
    RenderSystem->RefreshSharedParams(GetLandscape(), Material, false);

    // None: 항상 LOD0 / Discrete: 정수 LOD만 (모핑 없음) / Geomorph: 소수 LOD로 이웃 경계 띠를 모핑
    // CDLOD는 섹션 프록시를 만들지 않는다 (ULandscapeComponent::CreateSceneProxy)
    const bool bUseLOD = LODMethod == ELandscapeLODMethod::Discrete || LODMethod == ELandscapeLODMethod::Geomorph;
    float SectionLOD = 0.0f;
    float NeighborLODs[4]{};

    if (bUseLOD)
    {
        // 뷰가 같으면 O(1). 섹션 LOD는 RenderSystem이 뷰마다 한 번 전체를 계산해 두었다
        RenderSystem->UpdateLODs(View);
        RenderSystem->GetSectionLODs(SectionKey, 0.0f, SectionLOD, NeighborLODs);
    }
    if (LODMethod != ELandscapeLODMethod::Geomorph)
    {
        // 이웃 차이 ≤1 보정은 소수 LOD에서 했으므로 내림해도 차이는 ≤1로 남는다
        SectionLOD = std::floor(SectionLOD);
        for (float& NeighborLOD : NeighborLODs) NeighborLOD = std::floor(NeighborLOD);
    }

    // CPU 사본에만 쓴다. 바뀐 값은 다음 버텍스 팩토리 바인드에서 버퍼 하나로 한 번에 올라간다
    RenderSystem->SetSectionLODs(SectionSlot, SectionLOD, NeighborLODs);

    InOutLOD = static_cast<uint8>(std::clamp(static_cast<int32>(SectionLOD), 0, LastLODIndex));
}

void FLandscapeSceneProxy::DrawSectionSelection(bool bWireframe) const
{
    const FLandscapeVertexFactory* VertexFactory = RenderSystem ? RenderSystem->GetVertexFactory() : nullptr;
    if (!SharedBuffers || !VertexFactory || !VertexFactory->IsValid()) return;
    const int32 LOD = std::clamp(static_cast<int32>(RenderSystem->GetSectionLOD(SectionSlot)), 0, LastLODIndex);
    const uint32 First = SharedBuffers->GetLODFirstIndex(LOD);
    const uint32 TriangleIndexCount = SharedBuffers->GetLODIndexCount(LOD);
    const int32 BaseVertex = SharedBuffers->GetLODVertexOffset(LOD);
    // 외곽선 셰이더는 GPUScene을 쓰지 않으므로 b6의 SelectionOverride로 이 섹션의 슬롯을 직접 알려 준다
    VertexFactory->Bind();
    RenderSystem->BindSelectionParams(SectionSlot);
    if (bWireframe)
    {
        RenderCommand::DrawIndexed(TriangleIndexCount, First, BaseVertex);
        return;
    }
    const int32 Quads = (SharedBuffers->GetSubsectionSizeVerts() - 1) >> LOD;
    RenderCommand::DrawIndexed(4 * Quads + 1, First + TriangleIndexCount, BaseVertex);
}

float FLandscapeSceneProxy::ComputeFractionalLOD(const FViewContext& View) const
{
    const FLODSphere& Sphere = GetLODSphere();

    float DistanceSq = 1.0f;
    if (!View.bOrthographic)
    {
        const FVector ToCenter = Sphere.Center - View.CameraPosition;
        DistanceSq = std::max(ToCenter.Dot(ToCenter), 1.0f);
    }

    // UE ComputeBoundsScreenRadiusSquared와 동일: ScreenMultiple = max(0.5 * Proj[0][0], 0.5 * Proj[1][1])
    // ProjectionScaleSquared에는 0.5가 빠져 있으므로 0.25(= 0.5^2)를 곱한다.
    // StaticMesh LOD/오클루전도 ProjectionScaleSquared를 공유하므로 SceneView가 아니라 여기서만 보정한다.
    const float ScreenSizeSq = Sphere.RadiusSquared * 0.25f * View.ProjectionScaleSquared / DistanceSq;

    if (ScreenSizeSq <= LastLODScreenSizeSq)
    {
        return static_cast<float>(LastLODIndex);
    }
    if (ScreenSizeSq > LOD1ScreenSizeSq)
    {
        // LOD0 ~ LOD1 선형
        return (LOD0ScreenSizeSq - std::min(ScreenSizeSq, LOD0ScreenSizeSq)) / (LOD0ScreenSizeSq - LOD1ScreenSizeSq);
    }

    // LOD1 이후
    return 1.0f + std::log(LOD1ScreenSizeSq / ScreenSizeSq) / LogLODDistributionSq;
}

TSharedPtr<FLandscapeRenderSystem> FLandscapeRenderSystem::GetOrCreate(const void* LandscapeKey)
{
    TWeakPtr<FLandscapeRenderSystem>& Slot = GetRenderSystemCache().FindOrAdd(LandscapeKey);
    if (TSharedPtr<FLandscapeRenderSystem> Existing = Slot.lock())
    {
        return Existing;
    }
    TSharedPtr<FLandscapeRenderSystem> Created = std::make_shared<FLandscapeRenderSystem>();
    Slot = Created;
    return Created;
}

FLandscapeRenderSystem::FLandscapeRenderSystem()
{
    VertexFactory.SetOwner(this);
}

FLandscapeRenderSystem::~FLandscapeRenderSystem() = default;

int32 FLandscapeRenderSystem::RegisterSection(FIntPoint SectionKey, const FLandscapeSceneProxy* Proxy)
{
    Sections.FindOrAdd(SectionKey) = Proxy;
    bGridDirty = true;
    bDirty = true;

    // 슬롯은 키와 별개로 프록시마다 준다 (같은 키의 새 프록시가 옛 프록시보다 먼저 생겨도 겹치지 않는다)
    int32 Slot;
    if (!FreeSlots.IsEmpty())
    {
        Slot = FreeSlots.Last();
        FreeSlots.RemoveLast();
        SectionData[Slot] = FLandscapeSectionGPUData{};
    }
    else
    {
        Slot = SectionData.Num();
        SectionData.Add(FLandscapeSectionGPUData{});
    }
    bSectionDataDirty = true;
    return Slot;
}

void FLandscapeRenderSystem::UnregisterSection(FIntPoint SectionKey, const FLandscapeSceneProxy* Proxy, int32 Slot)
{
    const FLandscapeSceneProxy* const* Found = Sections.Find(SectionKey);
    if (Found && *Found == Proxy)
    {
        Sections.Remove(SectionKey);
        bGridDirty = true;
        bDirty = true;
    }
    if (Slot >= 0 && Slot < SectionData.Num() && !FreeSlots.Contains(Slot))
    {
        FreeSlots.Add(Slot);
    }
}

void FLandscapeRenderSystem::InitSharedResources(const ALandscapeProxy* Landscape, const FLandscapeSharedBuffers& SharedBuffers, int32 SectionSizeQuads)
{
    if (!bSharedResourcesInitialized)
    {
        bSharedResourcesInitialized = true;
        ParamsBuffer = RenderCommand::CreateConstantBuffer(sizeof(FLandscapeShaderParams));
        SelectionParamsBuffer = RenderCommand::CreateConstantBuffer(sizeof(FLandscapeShaderParams));
        CachedParams.SectionSizeQuads = static_cast<float>(SectionSizeQuads);
        CachedParams.SubsectionSizeVerts = static_cast<float>(SectionSizeQuads + 1);
    }

    // 텍스처는 랜드스케이프 전체에 하나씩 (하이트맵·노멀맵·전체 웨이트맵). 섹션 프록시가 생길 때마다 현재 포인터로 맞춘다
    VertexFactory.Init(SharedBuffers.GetVertexBuffer(), SharedBuffers.GetIndexBuffer(),
        Landscape ? Landscape->GetHeightMap() : nullptr, Landscape ? Landscape->GetNormalMap() : nullptr,
        Landscape ? Landscape->GetCDLODWeightmaps() : TArray<UTexture2D*>{}, ParamsBuffer.get());
}

void FLandscapeRenderSystem::RefreshSharedParams(const ALandscapeProxy* Landscape, const UMaterialInterface* Material, bool bForce)
{
    if (!Landscape || !ParamsBuffer)
    {
        return;
    }

    const uint64 MaterialRevision = UMaterialInterface::GetRenderDataRevision();
    const uint64 WeightmapRevision = Landscape->GetCDLODWeightmapRevision();
    if (!bForce && MaterialRevision == CachedMaterialRevision && WeightmapRevision == CachedWeightmapRevision)
    {
        return;
    }
    const bool bWeightmapsChanged = WeightmapRevision != CachedWeightmapRevision;
    CachedMaterialRevision = MaterialRevision;
    CachedWeightmapRevision = WeightmapRevision;

    if (bWeightmapsChanged)
    {
        // 전체 웨이트맵은 개수가 바뀔 때 다시 만들어진다 → 버텍스 팩토리가 지금 텍스처를 가리키게 한다
        VertexFactory.SetWeightmaps(Landscape->GetCDLODWeightmaps());
    }

    FLandscapeShaderParams Params = CachedParams;
    ApplyLandscapeRenderSettings(Landscape, Material, Params);
    Params.SelectionOverride = 0.0f;
    // 강제 갱신(섹션마다 UpdateRenderState)이어도 값이 같으면 올리지 않는다
    if (!bParamsUploaded || std::memcmp(&Params, &CachedParams, sizeof(Params)) != 0)
    {
        bParamsUploaded = true;
        CachedParams = Params;
        RenderCommand::UpdateBufferData(ParamsBuffer.get(), &Params, sizeof(Params));
    }
}

void FLandscapeRenderSystem::SetSectionStatic(int32 Slot, int32 HeightmapOffsetX, int32 HeightmapOffsetY, float SectionBaseX, float SectionBaseY)
{
    if (Slot < 0 || Slot >= SectionData.Num())
    {
        return;
    }
    FLandscapeSectionGPUData& Data = SectionData[Slot];
    Data.HeightmapOffsetX = HeightmapOffsetX;
    Data.HeightmapOffsetY = HeightmapOffsetY;
    Data.SectionBaseX = SectionBaseX;
    Data.SectionBaseY = SectionBaseY;
    bSectionDataDirty = true;
}

void FLandscapeRenderSystem::SetSectionLODs(int32 Slot, float SectionLOD, const float (&NeighborLODs)[4])
{
    if (Slot < 0 || Slot >= SectionData.Num())
    {
        return;
    }
    FLandscapeSectionGPUData& Data = SectionData[Slot];
    if (Data.SectionLOD == SectionLOD && std::memcmp(Data.NeighborLODs, NeighborLODs, sizeof(Data.NeighborLODs)) == 0)
    {
        return;
    }
    Data.SectionLOD = SectionLOD;
    std::memcpy(Data.NeighborLODs, NeighborLODs, sizeof(Data.NeighborLODs));
    bSectionDataDirty = true;
}

float FLandscapeRenderSystem::GetSectionLOD(int32 Slot) const
{
    return (Slot >= 0 && Slot < SectionData.Num()) ? SectionData[Slot].SectionLOD : 0.0f;
}

void FLandscapeRenderSystem::FlushSectionData() const
{
    if (!bSectionDataDirty || SectionData.IsEmpty())
    {
        return;
    }

    const uint32 Count = static_cast<uint32>(SectionData.Num());
    if (!SectionBuffer || SectionBuffer->GetCapacity() < Count)
    {
        // 섹션이 늘면 두 배씩 키운다 (버텍스 팩토리는 바인드할 때마다 이 포인터를 다시 읽는다)
        uint32 NewCapacity = SectionBuffer ? std::max(SectionBuffer->GetCapacity() * 2u, Count) : Count;
        SectionBuffer = RenderCommand::CreateDynamicStructuredBuffer(NewCapacity, sizeof(FLandscapeSectionGPUData));
        if (!SectionBuffer)
        {
            return;
        }
    }

    // 섹션 1024개 = 48KB. LOD가 바뀐 프레임에 한 번만 통째로 올린다 (섹션마다 상수 버퍼를 Map하던 것을 대신한다)
    if (void* Mapped = RenderCommand::MapWriteDiscard(SectionBuffer.get()))
    {
        std::memcpy(Mapped, SectionData.GetData(), Count * sizeof(FLandscapeSectionGPUData));
        RenderCommand::Unmap(SectionBuffer.get());
        bSectionDataDirty = false;
    }
}

void FLandscapeRenderSystem::BindSelectionParams(int32 Slot) const
{
    if (!SelectionParamsBuffer)
    {
        return;
    }
    FLandscapeShaderParams Params = CachedParams;
    Params.SelectionOverride = static_cast<float>(Slot + 1);
    RenderCommand::UpdateBufferData(SelectionParamsBuffer.get(), &Params, sizeof(Params));
    RenderCommand::BindConstantBuffer(LandscapeParamsSlot, SelectionParamsBuffer.get(), EShaderBindFlagBits::Vertex | EShaderBindFlagBits::Pixel);
}

void FLandscapeSectionVertexFactory::Bind() const
{
    if (Owner)
    {
        Owner->FlushSectionData();
    }
    FLandscapeVertexFactory::Bind();
    if (Owner && Owner->GetSectionBuffer())
    {
        RenderCommand::BindShaderResource(LandscapeSectionDataSlot, Owner->GetSectionBuffer(), EShaderBindFlagBits::Vertex | EShaderBindFlagBits::Pixel);
    }
}

void FLandscapeRenderSystem::RebuildGrid()
{
    bGridDirty = false;
    GridProxies.Empty();
    GridLODs.Empty();
    if (Sections.IsEmpty())
    {
        GridMin = { 0, 0 };
        GridSize = { 0, 0 };
        return;
    }

    FIntPoint Min{ INT32_MAX, INT32_MAX };
    FIntPoint Max{ INT32_MIN, INT32_MIN };
    for (const auto& [Key, Proxy] : Sections)
    {
        Min.X = std::min(Min.X, Key.X);
        Min.Y = std::min(Min.Y, Key.Y);
        Max.X = std::max(Max.X, Key.X);
        Max.Y = std::max(Max.Y, Key.Y);
    }
    GridMin = Min;
    GridSize = { Max.X - Min.X + 1, Max.Y - Min.Y + 1 };
    GridProxies.Init(nullptr, GridSize.X * GridSize.Y);
    GridLODs.Init(0.0f, GridSize.X * GridSize.Y);
    for (const auto& [Key, Proxy] : Sections)
    {
        GridProxies[GridIndex(Key)] = Proxy;
    }
}

int32 FLandscapeRenderSystem::GridIndex(FIntPoint SectionKey) const
{
    const int32 X = SectionKey.X - GridMin.X;
    const int32 Y = SectionKey.Y - GridMin.Y;
    if (X < 0 || Y < 0 || X >= GridSize.X || Y >= GridSize.Y)
    {
        return INDEX_NONE;
    }
    return Y * GridSize.X + X;
}

void FLandscapeRenderSystem::UpdateLODs(const FViewContext& View)
{
    // 섹션마다 불리므로 같은 뷰면 바로 돌아간다 (O(1)).
    // 액터 이동·스케일·높이 편집으로 LOD 구가 바뀌면 프록시의 OnTransformUpdated가 MarkDirty를 부른다
    const bool bSameView =
        View.CameraPosition.X == LastCameraPosition.X &&
        View.CameraPosition.Y == LastCameraPosition.Y &&
        View.CameraPosition.Z == LastCameraPosition.Z &&
        View.ProjectionScaleSquared == LastProjectionScaleSquared &&
        View.bOrthographic == bLastOrthographic;
    if (bSameView && !bDirty && !bGridDirty)
    {
        return;
    }
    LastCameraPosition = View.CameraPosition;
    LastProjectionScaleSquared = View.ProjectionScaleSquared;
    bLastOrthographic = View.bOrthographic;
    bDirty = false;

    if (bGridDirty)
    {
        RebuildGrid();
    }

    const int32 NumCells = GridSize.X * GridSize.Y;
    for (int32 i = 0; i < NumCells; ++i)
    {
        if (const FLandscapeSceneProxy* Proxy = GridProxies[i])
        {
            GridLODs[i] = Proxy->ComputeFractionalLOD(View);
        }
    }

    // 이웃 섹션과 LOD 차이가 1을 넘지 않게 낮춘다 (수렴할 때까지)
    bool bChanged = true;
    while (bChanged)
    {
        bChanged = false;
        for (int32 Y = 0; Y < GridSize.Y; ++Y)
        {
            for (int32 X = 0; X < GridSize.X; ++X)
            {
                const int32 Index = Y * GridSize.X + X;
                if (!GridProxies[Index])
                {
                    continue;
                }
                float& LOD = GridLODs[Index];
                for (const FIntPoint& Offset : GNeighborOffsets)
                {
                    const int32 NX = X + Offset.X;
                    const int32 NY = Y + Offset.Y;
                    if (NX < 0 || NY < 0 || NX >= GridSize.X || NY >= GridSize.Y)
                    {
                        continue;
                    }
                    const int32 NeighborIndex = NY * GridSize.X + NX;
                    if (GridProxies[NeighborIndex] && LOD > GridLODs[NeighborIndex] + 1.0f)
                    {
                        LOD = GridLODs[NeighborIndex] + 1.0f;
                        bChanged = true;
                    }
                }
            }
        }
    }
}

void FLandscapeRenderSystem::GetSectionLODs(FIntPoint SectionKey, float Fallback, float& OutSelfLOD, float (&OutNeighborLODs)[4]) const
{
    const int32 SelfIndex = GridIndex(SectionKey);
    OutSelfLOD = (SelfIndex != INDEX_NONE && GridProxies[SelfIndex]) ? GridLODs[SelfIndex] : Fallback;
    for (int32 i = 0; i < 4; ++i)
    {
        const int32 Index = GridIndex(OffsetKey(SectionKey, GNeighborOffsets[i]));
        OutNeighborLODs[i] = (Index != INDEX_NONE && GridProxies[Index]) ? GridLODs[Index] : OutSelfLOD;
    }
}
