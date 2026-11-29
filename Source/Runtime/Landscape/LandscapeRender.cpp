#include "EnginePCH.h"
#include "LandscapeRender.h"
#include "Core/Misc/Paths.h"
#include "Asset/AssetUtils.h"
#include "Render/ImageLoader.h"
#include "LandscapeComponent.h"
#include "LandscapeDataAccess.h"
#include "LandscapeProxy.h"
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

    // 액터 설정 중 렌더에만 쓰이는 값 → 셰이더 파라미터와 VF 텍스처. 생성자와 UpdateRenderState가 같이 쓴다
    // 레이어 머티리얼에서 Albedo(텍스처 슬롯 0)와 BaseColor 틴트를 꺼낸다. 셰이딩은 랜드스케이프 셰이더가 한다
    void ApplyLandscapeRenderSettings(const ALandscapeProxy* Landscape, FLandscapeShaderParams& Params, FLandscapeVertexFactory& VF)
    {
        const UMaterialInterface* const Layers[LandscapeNumLayers] = {
            Landscape ? Landscape->GrassLayer : nullptr,
            Landscape ? Landscape->DirtLayer : nullptr,
            Landscape ? Landscape->RockLayer : nullptr,
            Landscape ? Landscape->SnowLayer : nullptr };

        Params.LayerMask = 0;
        for (int32 i = 0; i < LandscapeNumLayers; ++i)
        {
            UTexture2D* Albedo = nullptr;
            UTexture2D* Normal = nullptr;
            bool bFlipNormalY = false;
            FVector4 Tint(1.0f, 1.0f, 1.0f, 1.0f);
            if (Layers[i])
            {
                FMaterialRenderProxy LayerProxy;
                Layers[i]->GetRenderProxy(LayerProxy);
                Albedo = LayerProxy.Textures.IsValidIndex(0) ? LayerProxy.Textures[0] : nullptr;
                Normal = LayerProxy.Textures.IsValidIndex(1) ? LayerProxy.Textures[1] : nullptr; // 슬롯 1 = 노멀맵 (UberLit과 같은 규칙)
                bFlipNormalY = LayerProxy.bFlipNormalY;
                Tint = LayerProxy.BaseColor;
            }

            VF.SetLayerAlbedo(i, Albedo);
            VF.SetLayerNormal(i, Normal);
            if (Albedo)
            {
                Params.LayerMask |= (1 << i);
            }
            if (Normal)
            {
                Params.LayerMask |= (1 << (4 + i));
            }
            if (bFlipNormalY)
            {
                Params.LayerMask |= (1 << (8 + i));
            }
            Params.LayerTints[i][0] = Tint.X;
            Params.LayerTints[i][1] = Tint.Y;
            Params.LayerTints[i][2] = Tint.Z;
            Params.LayerTints[i][3] = Tint.W;
        }
        Params.DebugLODColor = (Landscape && Landscape->bDebugLODColor) ? 1.0f : 0.0f;
        Params.DebugSplat = (Landscape && Landscape->bDebugSplat) ? 1 : 0;
        Params.LayerTileSize = Landscape ? std::max(Landscape->LayerTileSize, 0.01f) : 8.0f;
        Params.LayerNormalStrength = Landscape ? std::max(Landscape->LayerNormalStrength, 0.0f) : 1.0f;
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

    const int32 Size = SubsectionSizeVerts;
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
    return UTexture2D::CreateDynamicTextureMips(static_cast<uint32>(Size), static_cast<uint32>(Size), Mips);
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

UTexture2D* LandscapeRender::CreateWeightmapTexture(const TArray<uint8>& Weights, int32 SizeX, int32 SizeY, int32 BaseX, int32 BaseY, int32 SubsectionSizeVerts)
{
    const int32 Size = SubsectionSizeVerts;
    std::vector<std::vector<uint8>> Mips;
    std::vector<uint8>& Pixels = Mips.emplace_back(static_cast<size_t>(Size * Size * 4));

    for (int32 Y = 0; Y < Size; ++Y)
    {
        for (int32 X = 0; X < Size; ++X)
        {
            const int32 GX = std::clamp(BaseX + X, 0, SizeX - 1);
            const int32 GY = std::clamp(BaseY + Y, 0, SizeY - 1);
            std::memcpy(&Pixels[static_cast<size_t>((Y * Size + X) * 4)], &Weights[(GY * SizeX + GX) * 4], 4);
        }
    }

    return UTexture2D::CreateDynamicTextureMips(static_cast<uint32>(Size), static_cast<uint32>(Size), Mips);
}

FLandscapeSceneProxy::FLandscapeSceneProxy(ULandscapeComponent* InComponent)
    : FPrimitiveSceneProxy(InComponent)
{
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
    ParamsBuffer = RenderCommand::CreateConstantBuffer(sizeof(FLandscapeShaderParams));

    VertexFactory.Init(SharedBuffers->GetVertexBuffer(), SharedBuffers->GetIndexBuffer(), InComponent->GetHeightmap(), InComponent->GetWeightmap(), ParamsBuffer.get());
    ApplyLandscapeRenderSettings(Landscape, Params, VertexFactory);
    CachedMaterialRevision = UMaterialInterface::GetRenderDataRevision();

    RenderCommand::UpdateBufferData(ParamsBuffer.get(), &Params, sizeof(Params));
    CachedParams = Params;

    Material = (Landscape && Landscape->LandscapeMaterial) ? Landscape->LandscapeMaterial : UAssetManager::GetAssetByPath<UMaterial>("DefaultMaterial");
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
    ApplyLandscapeRenderSettings(Landscape, Params, VertexFactory);
    if (ParamsBuffer && std::memcmp(&Params, &CachedParams, sizeof(Params)) != 0)
    {
        CachedParams = Params;
        RenderCommand::UpdateBufferData(ParamsBuffer.get(), &Params, sizeof(Params));
    }
}

void FLandscapeSceneProxy::GetDynamicMeshElements(const FViewContext& View, FMeshElementCollector& Collector, uint32 LODIndex) const
{
    if (!SharedBuffers || !VertexFactory.IsValid() || !Material)
    {
        return;
    }

    float SectionLOD = ComputeFractionalLOD(View);
    FLandscapeShaderParams Params = CachedParams;

    // 레이어 머티리얼의 텍스처·틴트가 머티리얼 에디터에서 바뀌면 액터 속성 변경 없이도 따라간다
    const uint64 MaterialRevision = UMaterialInterface::GetRenderDataRevision();
    if (MaterialRevision != CachedMaterialRevision)
    {
        CachedMaterialRevision = MaterialRevision;
        const ULandscapeComponent* LandscapeComponent = static_cast<const ULandscapeComponent*>(GetComponent());
        ApplyLandscapeRenderSettings(LandscapeComponent ? LandscapeComponent->GetLandscapeProxy() : nullptr, Params, VertexFactory);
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

    const int32 LOD = std::min(static_cast<int32>(SectionLOD), LastLODIndex);

    FMeshBatch& Batch = Collector.AddMeshDefaulted();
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
    Element.bReceiveShadow = bReceiveShadow;
    Element.bReceiveDecal = bReceivesDecals;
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

    const float ScreenSizeSq = Sphere.RadiusSquared * View.ProjectionScaleSquared / DistanceSq;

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
