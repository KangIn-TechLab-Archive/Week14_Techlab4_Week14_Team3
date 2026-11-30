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

FLandscapeCDLODSceneProxy::FLandscapeCDLODSceneProxy(ULandscapeCDLODComponent* InComponent)
	: FPrimitiveSceneProxy(InComponent)
{
	ALandscapeProxy* Landscape = InComponent->GetLandscapeProxy();
	assert(Landscape && Landscape->GetHeightMap());

	Tree = Landscape->GetCDLODTree();
	ComponentSizeQuads = Landscape->ComponentSizeQuads;
	HeightmapSize = Landscape->GetHeightmapSize();
	LOD0Range = Landscape->CDLODLOD0Range;
	bDebugLevelColor = Landscape->bCDLODDebugLevelColor;

	GridQuads = std::max(ComponentSizeQuads / 2, 1);
	SharedBuffers = FLandscapeSharedBuffers::GetOrCreate(GridQuads + 1);

	const uint32 QuadrantsX = static_cast<uint32>((HeightmapSize.X - 1 + GridQuads - 1) / GridQuads);
	const uint32 QuadrantsY = static_cast<uint32>((HeightmapSize.Y - 1 + GridQuads - 1) / GridQuads);
	MaxNodes = QuadrantsX * QuadrantsY;

	ParamsBuffer = RenderCommand::CreateConstantBuffer(sizeof(FLandscapeCDLODParams));

	for (FPassData& Pass : Passes)
	{
		Pass.NodeBuffer = RenderCommand::CreateDynamicVertexBuffer(MaxNodes * sizeof(FLandscapeCDLODNode), sizeof(FLandscapeCDLODNode));
		Pass.VertexFactory.Init(SharedBuffers->GetVertexBuffer(), SharedBuffers->GetIndexBuffer(),
			Landscape->GetHeightMap(), Landscape->GetNormalMap(), ParamsBuffer.get());
		Pass.VertexFactory.InitInstances(Pass.NodeBuffer.get());
	}

	Material = Landscape->LandscapeMaterial ? Landscape->LandscapeMaterial : UAssetManager::GetAssetByPath<UMaterial>("DefaultMaterial");

	KRS_LOG(Info, "[LandscapeCDLOD] Heightmap {}x{}, grid {} quads, {} levels, max {} nodes",
		HeightmapSize.X, HeightmapSize.Y, GridQuads, Tree ? Tree->GetNumLevels() : 0, MaxNodes);
}

FLandscapeCDLODSceneProxy::~FLandscapeCDLODSceneProxy() = default;

void FLandscapeCDLODSceneProxy::UpdateRenderState()
{
	RenderState.reset();
	UpdateCommonFlags();
}

bool FLandscapeCDLODSceneProxy::IsSelectionFrozen() const
{
	const auto* CDLODComponent = Cast<ULandscapeCDLODComponent>(GetComponent());
	const ALandscapeProxy* Landscape = CDLODComponent ? CDLODComponent->GetLandscapeProxy() : nullptr;
	return Landscape && Landscape->bCDLODFreezeSelection;
}

void FLandscapeCDLODSceneProxy::UpdateSelection(const FViewContext& View, FPassData& Pass, bool bCullFrustum) const
{
	Tree->ComputeRanges(GetLocalToWorld(), LOD0Range, Ranges);

	FFrustumPlanes Planes{};
	if (bCullFrustum)
	{
		Planes = ExtractFrustumPlanes(View.ViewProjection);
	}

	FLandscapeCDLODSelectParams Params;
	Params.LocalToWorld = GetLocalToWorld();
	Params.CameraPosition = View.CameraPosition;
	Params.Frustum = bCullFrustum ? &Planes : nullptr;
	Params.Ranges = Ranges.GetData();
	Params.GridQuads = GridQuads;

	Tree->Select(Params, Pass.Nodes);
	assert(static_cast<uint32>(Pass.Nodes.Num()) <= MaxNodes);

	if (!Pass.Nodes.IsEmpty())
	{
		RenderCommand::UpdateBufferData(Pass.NodeBuffer.get(), Pass.Nodes.GetData(),
			static_cast<uint32>(Pass.Nodes.Num() * sizeof(FLandscapeCDLODNode)));
	}
	Pass.LastCameraPosition = View.CameraPosition;
	Pass.bValid = true;
}

void FLandscapeCDLODSceneProxy::LogSelectionStats(const TArray<FLandscapeCDLODNode>& Nodes) const
{
	if (static_cast<uint32>(Nodes.Num()) == DebugLastNodeCount)
	{
		return;
	}
	DebugLastNodeCount = static_cast<uint32>(Nodes.Num());

	int32 PerLevel[16]{};
	for (const FLandscapeCDLODNode& Node : Nodes)
	{
		++PerLevel[std::min<int32>(Node.Level, 15)];
	}
	std::string Line;
	for (int32 L = 0; L < Tree->GetNumLevels() && L < 16; ++L)
	{
		Line += std::format("L{}:{} ", L, PerLevel[L]);
	}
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

	const bool bSameCamera = Pass.LastCameraPosition.X == View.CameraPosition.X
		&& Pass.LastCameraPosition.Y == View.CameraPosition.Y
		&& Pass.LastCameraPosition.Z == View.CameraPosition.Z;
	const bool bReuse = Pass.bValid && (IsSelectionFrozen() || (PassId == Pass_Shadow && bSameCamera));
	if (!bReuse)
	{
		// 섀도우는 화면 밖 캐스터도 그려야 하므로 카메라 프러스텀으로 컬링하지 않는다
		UpdateSelection(View, Pass, PassId == Pass_Main);
	}

	if (PassId == Pass_Main && View.ViewIndex == 0)
	{
		LogSelectionStats(Pass.Nodes);
	}

	if (Pass.Nodes.IsEmpty())
	{
		return;
	}

	FLandscapeCDLODParams Params{};
	Params.LocalToWorld = GetLocalToWorld();
	Params.NormalMatrix = GetWorldToLocal().GetTransposed();
	Params.Flags[0] = bReceiveShadow ? 1.0f : 0.0f;
	Params.Flags[1] = bReceivesDecals ? 1.0f : 0.0f;
	Params.Flags[3] = bDebugLevelColor ? 1.0f : 0.0f;
	Params.HeightmapSize[0] = HeightmapSize.X;
	Params.HeightmapSize[1] = HeightmapSize.Y;
	Params.GridParams[0] = static_cast<float>(GridQuads);
	Params.GridParams[1] = static_cast<float>(ComponentSizeQuads);
	RenderCommand::UpdateBufferData(ParamsBuffer.get(), &Params, sizeof(Params));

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
