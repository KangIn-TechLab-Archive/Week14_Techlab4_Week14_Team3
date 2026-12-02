#include "EnginePCH.h"
#include "LandscapeCDLODSceneProxy.h"

#include "LandscapeCDLODComponent.h"
#include "LandscapeProxy.h"
#include "LandscapeRender.h"
#include "Asset/AssetManager.h"
#include "Render/Buffer.h"
#include "Render/Material.h"
#include "Render/RenderCommand.h"
#include "Render/MeshBatch.h"
#include <algorithm>
#include <cmath>
#include <cstring>

FLandscapeCDLODSceneProxy::FLandscapeCDLODSceneProxy(ULandscapeCDLODComponent* InComponent)
	: FPrimitiveSceneProxy(InComponent)
{
	ALandscapeProxy* Landscape = InComponent->GetLandscapeProxy();
	assert(Landscape && Landscape->GetHeightMap());

	Tree = Landscape->GetCDLODTree();
	ComponentSizeQuads = Landscape->ComponentSizeQuads;
	HeightmapSize = Landscape->GetHeightmapSize();
	LOD0Range = Landscape->CDLODLOD0Range;
	MorphStartRatio = std::clamp(Landscape->CDLODMorphStartRatio, 0.5f, 0.95f);

	GridQuads = std::max(ComponentSizeQuads / 2, 1);
	SharedBuffers = FLandscapeSharedBuffers::GetOrCreate(GridQuads + 1);

	const uint32 QuadrantsX = static_cast<uint32>((HeightmapSize.X - 1 + GridQuads - 1) / GridQuads);
	const uint32 QuadrantsY = static_cast<uint32>((HeightmapSize.Y - 1 + GridQuads - 1) / GridQuads);
	MaxNodes = QuadrantsX * QuadrantsY;

	assert(!Tree || Tree->GetNumLevels() <= LandscapeCDLODMaxLevels);

	for (FPassData& Pass : Passes)
	{
		Pass.NodeBuffer = RenderCommand::CreateDynamicVertexBuffer(MaxNodes * sizeof(FLandscapeCDLODNode), sizeof(FLandscapeCDLODNode));
		Pass.ParamsBuffer = RenderCommand::CreateConstantBuffer(sizeof(FLandscapeCDLODParams));
		Pass.VertexFactory.Init(SharedBuffers->GetVertexBuffer(), SharedBuffers->GetIndexBuffer(),
			Landscape->GetHeightMap(), Landscape->GetNormalMap(), Landscape->GetCDLODWeightmaps(), Pass.ParamsBuffer.get());
		Pass.VertexFactory.InitInstances(Pass.NodeBuffer.get());
		Pass.VertexFactory.InitHoleMask(Landscape->GetCDLODHoleMask());
	}

	Material = Landscape->LandscapeMaterial ? Landscape->LandscapeMaterial : UAssetManager::GetAssetByPath<UMaterial>("DefaultMaterial");
	UpdateLayerParams(true);

	KRS_LOG(Info, "[LandscapeCDLOD] Heightmap {}x{}, grid {} quads, {} levels, max {} nodes",
		HeightmapSize.X, HeightmapSize.Y, GridQuads, Tree ? Tree->GetNumLevels() : 0, MaxNodes);
}

FLandscapeCDLODSceneProxy::~FLandscapeCDLODSceneProxy() = default;

void FLandscapeCDLODSceneProxy::UpdateRenderState()
{
	RenderState.reset();
	UpdateCommonFlags();
	// bDebugLODColor·bDebugSplat·LayerTileSize·레이어 매핑, 레이어 이름/디버그 색 (ALandscapeProxy::RefreshLayerRenderState)
	UpdateLayerParams(true);
}

void FLandscapeCDLODSceneProxy::UpdateLayerParams(bool bForce) const
{
	const auto* CDLODComponent = Cast<ULandscapeCDLODComponent>(GetComponent());
	const ALandscapeProxy* Landscape = CDLODComponent ? CDLODComponent->GetLandscapeProxy() : nullptr;
	if (!Landscape)
	{
		return;
	}

	const uint64 WeightmapRevision = Landscape->GetCDLODWeightmapRevision();
	const uint64 MaterialRevision = UMaterialInterface::GetRenderDataRevision();
	if (!bForce && WeightmapRevision == CachedWeightmapRevision && MaterialRevision == CachedMaterialRevision)
	{
		return;
	}
	CachedWeightmapRevision = WeightmapRevision;
	CachedMaterialRevision = MaterialRevision;

	const TArray<FWeightmapLayerAllocationInfo>& Allocations = Landscape->GetCDLODWeightmapAllocations();
	FLandscapeCDLODParams& P = CachedLayerParams;
	LandscapeRender::BuildLayerMasks(Allocations, Material, P.LayerMasks0, P.LayerMasks1, P.ChannelDebugColors);

	// 레벨 디버그 색: 섹션 경로와 같은 플래그. 셰이더 상수만 바뀌므로 프록시를 다시 만들지 않는다
	P.Flags[3] = Landscape->bDebugLODColor ? 1.0f : 0.0f;

	P.LayerFlags[0] = Landscape->bDebugSplat ? 1 : 0;
	P.LayerFlags[1] = std::min((Allocations.Num() + 3) / 4, static_cast<int32>(Landscape->GetCDLODWeightmaps().Num()));
	P.LayerParams[0] = std::max(Landscape->LayerTileSize, 0.01f);
	P.LayerParams[2] = static_cast<float>(Landscape->GetHeightmapOrigin().X);
	P.LayerParams[3] = static_cast<float>(Landscape->GetHeightmapOrigin().Y);
	const float MappingRadians = FMath::DegreesToRadians(Landscape->LayerMappingRotation);
	P.LayerMapping[0] = std::cos(MappingRadians);
	P.LayerMapping[1] = std::sin(MappingRadians);
	P.LayerMapping[2] = Landscape->LayerMappingPanU;
	P.LayerMapping[3] = Landscape->LayerMappingPanV;
}

bool FLandscapeCDLODSceneProxy::IsSelectionFrozen() const
{
	const auto* CDLODComponent = Cast<ULandscapeCDLODComponent>(GetComponent());
	const ALandscapeProxy* Landscape = CDLODComponent ? CDLODComponent->GetLandscapeProxy() : nullptr;
	return Landscape && Landscape->bCDLODFreezeSelection;
}

void FLandscapeCDLODSceneProxy::BuildMorphTable(const TArray<float>& InRanges, float (&OutMorph)[LandscapeCDLODMaxLevels][4]) const
{
	for (auto& Entry : OutMorph)
	{
		Entry[0] = 0.0f;
		Entry[1] = 0.0f; 
		Entry[2] = 0.0f;
		Entry[3] = 0.0f;
	}

	const int32 NumLevels = std::min<int32>(InRanges.Num(), LandscapeCDLODMaxLevels);
	for (int32 L = 0; L < NumLevels; ++L)
	{
		if (InRanges[L] == FLT_MAX)
		{
			continue;
		}

		const float E = InRanges[L] * 0.99f;
		const float S = L == 0 ? FMath::Lerp(0.0f, InRanges[0], MorphStartRatio) : FMath::Lerp(InRanges[L - 1], InRanges[L], MorphStartRatio);
		OutMorph[L][0] = S;
		OutMorph[L][1] = S == E ? 0.0f : 1.0f / (E - S);
	}
}

void FLandscapeCDLODSceneProxy::UpdateRangesIfNeeded() const
{
	const FMatrix& LocalToWorld = GetLocalToWorld();
	if (bRangesValid && std::memcmp(&RangesLocalToWorld, &LocalToWorld, sizeof(FMatrix)) == 0)
	{
		return;
	}

	Tree->ComputeRanges(LocalToWorld, LOD0Range, Ranges);
	BuildMorphTable(Ranges, Morph);
	RangesLocalToWorld = LocalToWorld;
	bRangesValid = true;
}

void FLandscapeCDLODSceneProxy::UpdateSelection(const FViewContext& View, const FVector& CameraPosition, FPassData& Pass) const
{
	UpdateRangesIfNeeded();

	FFrustumPlanes Planes{};
	const FFrustumPlanes* CullFrustum = nullptr;
	if (View.bShadowPass)
	{
		CullFrustum = IsSelectionFrozen() ? nullptr : View.ShadowCasterFrustum;
	}
	else
	{
		Planes = ExtractFrustumPlanes(View.ViewProjection);
		CullFrustum = &Planes;
	}

	FLandscapeCDLODSelectParams Params;
	Params.LocalToWorld = GetLocalToWorld();
	Params.CameraPosition = CameraPosition;
	Params.Frustum = CullFrustum;
	Params.Ranges = Ranges.GetData();
	Params.GridQuads = GridQuads;

	Tree->Select(Params, Pass.Nodes);
	assert(static_cast<uint32>(Pass.Nodes.Num()) <= MaxNodes);

	if (!Pass.Nodes.IsEmpty())
	{
		RenderCommand::UpdateBufferData(Pass.NodeBuffer.get(), Pass.Nodes.GetData(),
			static_cast<uint32>(Pass.Nodes.Num() * sizeof(FLandscapeCDLODNode)));
	}
	Pass.LastCameraPosition = CameraPosition;
	Pass.bValid = true;
}

void FLandscapeCDLODSceneProxy::GetDynamicMeshElements(const FViewContext& View, FMeshElementCollector& Collector, uint32 LODIndex) const
{
	if (!Tree || !SharedBuffers || !Material || MaxNodes == 0)
	{
		return;
	}

	const EPass PassId = View.bShadowPass ? Pass_Shadow : Pass_Main;
	FPassData& Pass = Passes[PassId];
	if (!Pass.NodeBuffer || !Pass.VertexFactory.IsValid())
	{
		return;
	}

	const bool bFrozen = IsSelectionFrozen();
	if (PassId == Pass_Main)
	{
		if (!(Pass.bValid && bFrozen))
		{
			UpdateSelection(View, View.CameraPosition, Pass);
		}
	}
	else
	{
		const FPassData& MainPass = Passes[Pass_Main];
		const FVector SelectionCamera = (bFrozen && MainPass.bValid) ? MainPass.LastCameraPosition : View.CameraPosition;
		UpdateSelection(View, SelectionCamera, Pass);
	}

	if (Pass.Nodes.IsEmpty())
	{
		return;
	}

	// 페인트로 새 레이어가 칠해졌거나(웨이트맵 할당) 머티리얼 그래프가 바뀌었으면 레이어 마스크를 다시 계산한다
	UpdateLayerParams(false);
	FLandscapeCDLODParams Params = CachedLayerParams;
	Params.LocalToWorld = GetLocalToWorld();
	Params.NormalMatrix = GetWorldToLocal().GetTransposed();
	Params.Flags[0] = bReceiveShadow ? 1.0f : 0.0f;
	Params.Flags[1] = bReceivesDecals ? 1.0f : 0.0f;
	// Flags[3](레벨 디버그 색)은 UpdateLayerParams가 CachedLayerParams에 채워 둔 값을 그대로 쓴다
	Params.HeightmapSize[0] = HeightmapSize.X;
	Params.HeightmapSize[1] = HeightmapSize.Y;
	Params.GridParams[0] = static_cast<float>(GridQuads);
	Params.GridParams[1] = static_cast<float>(ComponentSizeQuads);
	Params.CameraPos[0] = Pass.LastCameraPosition.X;
	Params.CameraPos[1] = Pass.LastCameraPosition.Y;
	Params.CameraPos[2] = Pass.LastCameraPosition.Z;
	std::memcpy(Params.Morph, Morph, sizeof(Params.Morph));
	RenderCommand::UpdateBufferData(Pass.ParamsBuffer.get(), &Params, sizeof(Params));

	FMeshBatch& Batch = Collector.AddMeshDefaulted();
	Batch.VertexFactory = &Pass.VertexFactory;
	Batch.Material = Material;
	Batch.bCastShadow = bCastsShadow;
	Batch.bUsesGPUScene = false;

	FMeshBatchElement& Element = Batch.Elements.AddDefaulted_GetRef();
	Element.Proxy = this;
	Element.IndexBuffer = SharedBuffers->GetIndexBuffer();
	Element.FirstIndex = SharedBuffers->GetLODFirstIndex(0);
	Element.IndexCount = SharedBuffers->GetLODIndexCount(0);
	Element.BaseVertexLocation = SharedBuffers->GetLODVertexOffset(0);
	Element.InstanceCount = static_cast<uint32>(Pass.Nodes.Num());
	Element.StartInstance = 0;
	Element.bReceiveShadow = bReceiveShadow;
	Element.bReceiveDecal = bReceivesDecals;
}
