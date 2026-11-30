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

    // 액터·컴포넌트·머티리얼에서 렌더에만 쓰이는 값 → 셰이더 파라미터. 생성자, UpdateRenderState, 머티리얼 개정 때 같이 쓴다
    // 머티리얼 그래프의 레이어 이름(슬롯 순서)을 이 컴포넌트의 웨이트맵 채널 할당과 짝지어 마스크를 만든다 (UE LayerMask_<이름>)
    void ApplyLandscapeRenderSettings(const ALandscapeProxy* Landscape, const ULandscapeComponent* Component,
        const UMaterialInterface* Material, FLandscapeShaderParams& Params)
    {
        std::memset(Params.LayerMasks0, 0, sizeof(Params.LayerMasks0));
        std::memset(Params.LayerMasks1, 0, sizeof(Params.LayerMasks1));
        std::memset(Params.ChannelDebugColors, 0, sizeof(Params.ChannelDebugColors));
        Params.NumWeightmaps = Component ? Component->GetWeightmapTextures().Num() : 0;

        if (Component)
        {
            for (const FWeightmapLayerAllocationInfo& Allocation : Component->WeightmapLayerAllocations)
            {
                if (!Allocation.LayerInfo)
                {
                    continue;
                }
                const int32 Channel = Allocation.WeightmapTextureIndex * 4 + Allocation.WeightmapTextureChannel;
                const FLinearColor& Color = Allocation.LayerInfo->LayerUsageDebugColor;
                Params.ChannelDebugColors[Channel][0] = Color.R;
                Params.ChannelDebugColors[Channel][1] = Color.G;
                Params.ChannelDebugColors[Channel][2] = Color.B;
                Params.ChannelDebugColors[Channel][3] = 1.0f;
            }

            TArray<FString> GraphLayers;
            if (const UMaterial* BaseMaterial = Material ? Material->GetBaseMaterial() : nullptr)
            {
                BaseMaterial->GetLandscapeLayerNames(GraphLayers);
            }
            for (int32 Slot = 0; Slot < GraphLayers.Num() && Slot < LandscapeMaxGraphLayers; ++Slot)
            {
                for (const FWeightmapLayerAllocationInfo& Allocation : Component->WeightmapLayerAllocations)
                {
                    if (Allocation.LayerInfo && Allocation.LayerInfo->LayerName == GraphLayers[Slot])
                    {
                        float (*Masks)[4] = Allocation.WeightmapTextureIndex == 0 ? Params.LayerMasks0 : Params.LayerMasks1;
                        Masks[Slot][Allocation.WeightmapTextureChannel] = 1.0f;
                        break;
                    }
                }
            }
        }

        Params.DebugLODColor = (Landscape && Landscape->bDebugLODColor) ? 1.0f : 0.0f;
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

    std::vector<std::vector<uint8>> BuildHeightmapMips(const TArray<uint16>& Heights, int32 SizeX, int32 SizeY, int32 BaseX, int32 BaseY, int32 Size)
    {
        auto RawAt = [&](int32 X, int32 Y) -> float
            {
                X = std::clamp(X, 0, SizeX - 1);
                Y = std::clamp(Y, 0, SizeY - 1);
                return static_cast<float>(Heights[Y * SizeX + X]);
            };
        auto SampleRaw = [&](float GX, float GY) -> float
            {
                GX = std::clamp(GX, 0.0f, static_cast<float>(SizeX - 1));
                GY = std::clamp(GY, 0.0f, static_cast<float>(SizeY - 1));
                const int32 X0 = static_cast<int32>(std::floor(GX));
                const int32 Y0 = static_cast<int32>(std::floor(GY));
                const float TX = GX - static_cast<float>(X0);
                const float TY = GY - static_cast<float>(Y0);
                const float Top = RawAt(X0, Y0) + (RawAt(X0 + 1, Y0) - RawAt(X0, Y0)) * TX;
                const float Bottom = RawAt(X0, Y0 + 1) + (RawAt(X0 + 1, Y0 + 1) - RawAt(X0, Y0 + 1)) * TX;
                return Top + (Bottom - Top) * TY;
            };
        auto LocalHeight = [&](float GX, float GY) -> float
            {
                return LandscapeDataAccess::GetLocalHeight(static_cast<uint16>(std::lround(SampleRaw(GX, GY))));
            };

        std::vector<std::vector<uint8>> Mips;
        for (int32 Verts = Size; Verts >= 2; Verts >>= 1)
        {
            const float Step = static_cast<float>(Size - 1) / static_cast<float>(Verts - 1);
            std::vector<uint8>& Pixels = Mips.emplace_back(static_cast<size_t>(Verts * Verts * 4));

            for (int32 Y = 0; Y < Verts; ++Y)
            {
                for (int32 X = 0; X < Verts; ++X)
                {
                    const float GX = static_cast<float>(BaseX) + static_cast<float>(X) * Step;
                    const float GY = static_cast<float>(BaseY) + static_cast<float>(Y) * Step;
                    const uint16 Raw = static_cast<uint16>(std::lround(SampleRaw(GX, GY)));

                    const float X0 = std::max(GX - 1.0f, 0.0f), X1 = std::min(GX + 1.0f, static_cast<float>(SizeX - 1));
                    const float Y0 = std::max(GY - 1.0f, 0.0f), Y1 = std::min(GY + 1.0f, static_cast<float>(SizeY - 1));
                    const float DhDx = (LocalHeight(X1, GY) - LocalHeight(X0, GY)) / std::max(X1 - X0, 1.0f);
                    const float DhDy = (LocalHeight(GX, Y1) - LocalHeight(GX, Y0)) / std::max(Y1 - Y0, 1.0f);
                    const FVector N = FVector(-DhDx, -DhDy, 1.0f).Normalized();

                    uint8* P = &Pixels[static_cast<size_t>((Y * Verts + X) * 4)];
                    P[0] = static_cast<uint8>(Raw >> 8);
                    P[1] = static_cast<uint8>(Raw & 0xFF);
                    P[2] = PackUnit(N.X);
                    P[3] = PackUnit(N.Y);
                }
            }
        }
        return Mips;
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
    assert(InSubsectionSizeVerts >= 2 && InSubsectionSizeVerts <= 256);
    assert((InSubsectionSizeVerts & (InSubsectionSizeVerts - 1)) == 0);

    std::vector<FLandscapeVertex> Vertices;
    std::vector<uint32> Indices;
    for (int32 LOD = 0, Verts = SubsectionSizeVerts; Verts >= 2; ++LOD, Verts >>= 1)
    {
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

UTexture2D* LandscapeRender::CreateHeightmapTexture(const TArray<uint16>& Heights, int32 SizeX, int32 SizeY, int32 BaseX, int32 BaseY, int32 SubsectionSizeVerts)
{
    const std::vector<std::vector<uint8>> Mips = BuildHeightmapMips(Heights, SizeX, SizeY, BaseX, BaseY, SubsectionSizeVerts);
    return UTexture2D::CreateDynamicTextureMips(static_cast<uint32>(SubsectionSizeVerts), static_cast<uint32>(SubsectionSizeVerts), Mips);
}

void LandscapeRender::UpdateHeightmapTexture(UTexture2D* Texture, const TArray<uint16>& Heights, int32 SizeX, int32 SizeY, int32 BaseX, int32 BaseY, int32 SubsectionSizeVerts)
{
    if (!Texture || !Texture->GetResource() || Texture->GetWidth() != static_cast<uint32>(SubsectionSizeVerts))
    {
        return;
    }
    const std::vector<std::vector<uint8>> Mips = BuildHeightmapMips(Heights, SizeX, SizeY, BaseX, BaseY, SubsectionSizeVerts);
    for (uint32 Mip = 0; Mip < static_cast<uint32>(Mips.size()); ++Mip)
    {
        const uint32 MipWidth = std::max(static_cast<uint32>(SubsectionSizeVerts) >> Mip, 1u);
        RenderCommand::UpdateTextureMip(Texture->GetResource(), Mip, Mips[Mip].data(), MipWidth * 4u);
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

FLandscapeSceneProxy::FLandscapeSceneProxy(ULandscapeComponent* InComponent)
    : FPrimitiveSceneProxy(InComponent)
{
    bLandscape = true;
    const int32 SubsectionSizeVerts = InComponent->ComponentSizeQuads + 1;
    SharedBuffers = FLandscapeSharedBuffers::GetOrCreate(SubsectionSizeVerts);

    ALandscapeProxy* Landscape = InComponent->GetLandscapeProxy();

    SectionKey = { InComponent->SectionBaseX / InComponent->ComponentSizeQuads,
                   InComponent->SectionBaseY / InComponent->ComponentSizeQuads };
    if (Landscape)
    {
        RenderSystem = FLandscapeRenderSystem::GetOrCreate(Landscape);
        RenderSystem->RegisterSection(SectionKey, this);
    }

    LastLODIndex = std::min(SharedBuffers->GetNumLODs() - 1, 3);

    const float LOD0ScreenSize = Landscape ? Landscape->LOD0ScreenSize : 0.5f;
    const float LOD0Distribution = std::max(Landscape ? Landscape->LOD0DistributionSetting : 1.25f, 1.01f);
    const float LODDistribution = std::max(Landscape ? Landscape->LODDistributionSetting : 3.0f, 1.01f);

    const float LOD1ScreenSize = LOD0ScreenSize / LOD0Distribution;
    LOD0ScreenSizeSq = LOD0ScreenSize * LOD0ScreenSize;
    LOD1ScreenSizeSq = LOD1ScreenSize * LOD1ScreenSize;
    LogLODDistributionSq = std::log(LODDistribution * LODDistribution);

    LastLODScreenSizeSq = LOD1ScreenSizeSq / std::pow(LODDistribution * LODDistribution, static_cast<float>(LastLODIndex - 1));

    FLandscapeShaderParams Params{};
    Params.SectionSizeQuads = static_cast<float>(InComponent->ComponentSizeQuads);
    Params.SubsectionSizeVerts = static_cast<float>(SubsectionSizeVerts);
    Params.SectionLOD = 0.0f;
    Params.SectionBaseX = static_cast<float>(InComponent->SectionBaseX);
    Params.SectionBaseY = static_cast<float>(InComponent->SectionBaseY);
    ParamsBuffer = RenderCommand::CreateConstantBuffer(sizeof(FLandscapeShaderParams));

    Material = (Landscape && Landscape->LandscapeMaterial) ? Landscape->LandscapeMaterial : UAssetManager::GetAssetByPath<UMaterial>("DefaultMaterial");

    VertexFactory.Init(SharedBuffers->GetVertexBuffer(), SharedBuffers->GetIndexBuffer(), InComponent->GetHeightmap(), InComponent->GetWeightmapTextures(), ParamsBuffer.get());
    ApplyLandscapeRenderSettings(Landscape, InComponent, Material, Params);
    CachedMaterialRevision = UMaterialInterface::GetRenderDataRevision();

    RenderCommand::UpdateBufferData(ParamsBuffer.get(), &Params, sizeof(Params));
    CachedParams = Params;
}

FLandscapeSceneProxy::~FLandscapeSceneProxy()
{
    if (RenderSystem)
    {
        RenderSystem->UnregisterSection(SectionKey, this);
    }
}

void FLandscapeSceneProxy::UpdateRenderState()
{
    RenderState.reset();
    UpdateCommonFlags();

    const ULandscapeComponent* LandscapeComponent = static_cast<ULandscapeComponent*>(GetComponent());
    const ALandscapeProxy* Landscape = LandscapeComponent ? LandscapeComponent->GetLandscapeProxy() : nullptr;

    FLandscapeShaderParams Params = CachedParams;
    ApplyLandscapeRenderSettings(Landscape, LandscapeComponent, Material, Params);
    if (ParamsBuffer && std::memcmp(&Params, &CachedParams, sizeof(Params)) != 0)
    {
        CachedParams = Params;
        RenderCommand::UpdateBufferData(ParamsBuffer.get(), &Params, sizeof(Params));
    }
}

void FLandscapeSceneProxy::DrawStaticElements(FStaticPrimitiveDrawInterface* PDI) const
{
    if (!PDI || !SharedBuffers || !VertexFactory.IsValid() || !Material)
    {
        return;
    }

    // LOD마다 배치 하나. 캐시된 커맨드는 같은 상수 버퍼(ParamsBuffer)를 가리키므로 섹션 LOD가 바뀌어도 다시 만들 필요가 없다
    for (int32 LOD = 0; LOD <= LastLODIndex; ++LOD)
    {
        FStaticMeshBatch Batch;
        Batch.PrimitiveSceneProxy = this;
        Batch.PrimitiveIndex = GetPrimitiveId();
        Batch.VertexFactory = &VertexFactory;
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
    if (!SharedBuffers || !ParamsBuffer)
    {
        return;
    }

    float SectionLOD = ComputeFractionalLOD(View);
    FLandscapeShaderParams Params = CachedParams;

    // 머티리얼 그래프가 편집되면(Landscape 노드의 레이어 이름 등) 레이어 슬롯 마스크를 다시 계산한다
    const uint64 MaterialRevision = UMaterialInterface::GetRenderDataRevision();
    if (MaterialRevision != CachedMaterialRevision)
    {
        CachedMaterialRevision = MaterialRevision;
        const ULandscapeComponent* LandscapeComponent = static_cast<const ULandscapeComponent*>(GetComponent());
        ApplyLandscapeRenderSettings(LandscapeComponent ? LandscapeComponent->GetLandscapeProxy() : nullptr, LandscapeComponent, Material, Params);
    }

    if (RenderSystem)
    {
        RenderSystem->UpdateLODs(View);
        SectionLOD = RenderSystem->GetSectionLOD(SectionKey, SectionLOD);
        for (int32 i = 0; i < 4; ++i)
        {
            Params.NeighborLODs[i] = RenderSystem->GetSectionLOD(OffsetKey(SectionKey, GNeighborOffsets[i]), SectionLOD);
        }
    }
    else
    {
        for (float& NeighborLOD : Params.NeighborLODs) NeighborLOD = SectionLOD;
    }
    Params.SectionLOD = SectionLOD;

    if (std::memcmp(&Params, &CachedParams, sizeof(Params)) != 0)
    {
        CachedParams = Params;
        RenderCommand::UpdateBufferData(ParamsBuffer.get(), &Params, sizeof(Params));
    }

    InOutLOD = static_cast<uint8>(std::clamp(static_cast<int32>(SectionLOD), 0, LastLODIndex));
}

void FLandscapeSceneProxy::DrawSectionSelection(bool bWireframe) const
{
    if (!SharedBuffers || !VertexFactory.IsValid()) return;
    const int32 LOD = std::clamp(static_cast<int32>(CachedParams.SectionLOD), 0, LastLODIndex);
    const uint32 First = SharedBuffers->GetLODFirstIndex(LOD);
    const uint32 TriangleIndexCount = SharedBuffers->GetLODIndexCount(LOD);
    const int32 BaseVertex = SharedBuffers->GetLODVertexOffset(LOD);
    VertexFactory.Bind();
    if (bWireframe)
    {
        RenderCommand::DrawIndexed(TriangleIndexCount, First, BaseVertex);
        return;
    }
    const int32 Quads = (SharedBuffers->GetSubsectionSizeVerts() >> LOD) - 1;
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

void FLandscapeRenderSystem::RegisterSection(FIntPoint SectionKey, const FLandscapeSceneProxy* Proxy)
{
    Sections.FindOrAdd(SectionKey) = Proxy;
    bDirty = true;
}

void FLandscapeRenderSystem::UnregisterSection(FIntPoint SectionKey, const FLandscapeSceneProxy* Proxy)
{
    const FLandscapeSceneProxy* const* Found = Sections.Find(SectionKey);
    if (Found && *Found == Proxy)
    {
        Sections.Remove(SectionKey);
        SectionLODs.Remove(SectionKey);
        bDirty = true;
    }
}

void FLandscapeRenderSystem::UpdateLODs(const FViewContext& View)
{
    const bool bSameView =
        View.CameraPosition.X == LastCameraPosition.X &&
        View.CameraPosition.Y == LastCameraPosition.Y &&
        View.CameraPosition.Z == LastCameraPosition.Z &&
        View.ProjectionScaleSquared == LastProjectionScaleSquared;
    if (bSameView && !bDirty)
    {
        return;
    }
    LastCameraPosition = View.CameraPosition;
    LastProjectionScaleSquared = View.ProjectionScaleSquared;
    bDirty = false;

    SectionLODs.Empty();
    for (const auto& [Key, Proxy] : Sections)
    {
        SectionLODs.FindOrAdd(Key) = Proxy->ComputeFractionalLOD(View);
    }

    bool bChanged = true;
    while (bChanged)
    {
        bChanged = false;
        for (auto& [Key, LOD] : SectionLODs)
        {
            for (const FIntPoint& Offset : GNeighborOffsets)
            {
                const float* NeighborLOD = SectionLODs.Find(OffsetKey(Key, Offset));
                if (NeighborLOD && LOD > *NeighborLOD + 1.0f)
                {
                    LOD = *NeighborLOD + 1.0f;
                    bChanged = true;
                }
            }
        }
    }
}

float FLandscapeRenderSystem::GetSectionLOD(FIntPoint SectionKey, float Fallback) const
{
    const float* Found = SectionLODs.Find(SectionKey);
    return Found ? *Found : Fallback;
}
