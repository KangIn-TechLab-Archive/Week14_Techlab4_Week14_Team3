#include "EnginePCH.h"
#include "LandscapeCDLODSceneProxy.h"

#include "LandscapeCDLODComponent.h"
#include "LandscapeProxy.h"
#include "LandscapeRender.h"
#include "Asset/AssetManager.h"
#include "Render/Buffer.h"
#include "Render/Material.h"
#include "Render/RenderCommand.h"
#include <algorithm>
#include <vector>

FLandscapeCDLODSceneProxy::FLandscapeCDLODSceneProxy(ULandscapeCDLODComponent* InComponent)
	: FPrimitiveSceneProxy(InComponent)
{
	ALandscapeProxy* Landscape = InComponent->GetLandscapeProxy();
	assert(Landscape && Landscape->GetHeightMap());

	// 노드 그리드는 기존 공유 버퍼의 LOD0(ComponentSizeQuads 쿼드)를 그대로 쓴다
	ComponentSizeQuads = Landscape->ComponentSizeQuads;
	GridQuads = ComponentSizeQuads;
	SharedBuffers = FLandscapeSharedBuffers::GetOrCreate(GridQuads + 1);
	HeightmapSize = Landscape->GetHeightmapSize();

	// 골격: 고정 레벨 노드 격자 (다음 단계에서 쿼드트리 선택으로 교체)
	const int32 Level = std::clamp(Landscape->CDLODDebugLevel, 0, 8);
	const int32 NodeQuads = GridQuads << Level;
	std::vector<FLandscapeCDLODNode> Nodes;
	for (int32 Y = 0; Y < HeightmapSize.Y - 1; Y += NodeQuads)
	{
		for (int32 X = 0; X < HeightmapSize.X - 1; X += NodeQuads)
		{
			Nodes.push_back({ static_cast<uint16>(X), static_cast<uint16>(Y), static_cast<uint16>(Level), 0 });
		}
	}
	NumNodes = static_cast<uint32>(Nodes.size());

	if (NumNodes > 0)
	{
		NodeBuffer = RenderCommand::CreateStaticVertexBuffer(Nodes.data(),
			static_cast<uint32>(Nodes.size() * sizeof(FLandscapeCDLODNode)), sizeof(FLandscapeCDLODNode));
	}

	ParamsBuffer = RenderCommand::CreateConstantBuffer(sizeof(FLandscapeCDLODParams));

	VertexFactory.Init(SharedBuffers->GetVertexBuffer(), SharedBuffers->GetIndexBuffer(),
		Landscape->GetHeightMap(), Landscape->GetNormalMap(), ParamsBuffer.get());
	VertexFactory.InitInstances(NodeBuffer.get());

	Material = Landscape->LandscapeMaterial ? Landscape->LandscapeMaterial : UAssetManager::GetAssetByPath<UMaterial>("DefaultMaterial");

	KRS_LOG(Info, "[LandscapeCDLOD] Heightmap {}x{}, level {}, node {} quads, {} nodes",
		HeightmapSize.X, HeightmapSize.Y, Level, NodeQuads, NumNodes);
}

FLandscapeCDLODSceneProxy::~FLandscapeCDLODSceneProxy() = default;

void FLandscapeCDLODSceneProxy::UpdateRenderState()
{
	RenderState.reset();
	UpdateCommonFlags();
}

void FLandscapeCDLODSceneProxy::GetDynamicMeshElements(const FViewContext& View, FMeshElementCollector& Collector, uint32 LODIndex) const
{
	if (!SharedBuffers || !NodeBuffer || !VertexFactory.IsValid() || !Material || NumNodes == 0)
	{
		return;
	}

	// 트랜스폼 변경을 따라가도록 매번 갱신한다.
	// 골격 단계에서는 뷰와 무관한 데이터라 뷰마다 덮어써도 안전하다
	FLandscapeCDLODParams Params{};
	Params.LocalToWorld = GetLocalToWorld();
	Params.NormalMatrix = GetWorldToLocal().GetTransposed();
	Params.Flags[0] = bReceiveShadow ? 1.0f : 0.0f;
	Params.HeightmapSize[0] = HeightmapSize.X;
	Params.HeightmapSize[1] = HeightmapSize.Y;
	Params.GridParams[0] = static_cast<float>(GridQuads);
	Params.GridParams[1] = static_cast<float>(ComponentSizeQuads);
	RenderCommand::UpdateBufferData(ParamsBuffer.get(), &Params, sizeof(Params));

	FMeshBatch& Batch = Collector.AddMeshDefaulted();
	Batch.VertexFactory = &VertexFactory;
	Batch.Material = Material;
	Batch.bCastShadow = bCastsShadow;
	Batch.bUsesGPUScene = false; // 인스턴싱 경로: 월드 행렬은 b6에서 읽는다

	FMeshBatchElement& Element = Batch.Elements.AddDefaulted_GetRef();
	Element.Proxy = this;
	Element.IndexBuffer = SharedBuffers->GetIndexBuffer();
	Element.FirstIndex = SharedBuffers->GetLODFirstIndex(0);
	Element.IndexCount = SharedBuffers->GetLODIndexCount(0);
	Element.BaseVertexLocation = SharedBuffers->GetLODVertexOffset(0);
	Element.InstanceCount = NumNodes;
	Element.StartInstance = 0;
	Element.bReceiveShadow = bReceiveShadow;
	Element.bReceiveDecal = bReceivesDecals;
}
