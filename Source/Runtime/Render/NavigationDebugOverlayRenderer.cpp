#include "EnginePCH.h"
#include "Render/NavigationDebugOverlayRenderer.h"

#include "Navigation/NavMeshBuildDebug.h"
#include "Navigation/NavigationSystem.h"
#include "Render/LineBatcher.h"
#include "Render/RenderCommand.h"
#include "Render/RenderResourceManager.h"
#include "Render/SceneRenderOptions.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace
{
	constexpr int32 MeshVertexCapacity = 65536;
	const FVector PathOffset(0.0f, 0.0f, 0.06f);
	const FVector4 PathColor(1.0f, 0.9f, 0.25f, 1.0f);

	bool IsBufferReady(const FBuffer* Buffer)
	{
		return Buffer && Buffer->GetBuffer();
	}
}

void FNavigationDebugOverlayRenderer::Init()
{
	MeshPipelineState.Shader = FRenderResourceManager::FindShaderProgram(
		"EngineResources/Shaders/BoundingBoxShader.hlsl");
	MeshPipelineState.RasterizerState = ERasterizerState::SolidNone;
	MeshPipelineState.BlendState = EBlendState::AlphaBlend;
	MeshPipelineState.DepthStencilState = EDepthStencilState::ReadOnly;
	if (MeshPipelineState.Shader)
	{
		MeshConstants = RenderCommand::CreateConstantBuffer(sizeof(FMatrix));
		MeshBuffer = RenderCommand::CreateDynamicVertexBuffer(
			MeshVertexCapacity * sizeof(FLineBatchVertex), sizeof(FLineBatchVertex));
	}

	PathPipelineState = MeshPipelineState;
	PathPipelineState.Shader = FRenderResourceManager::FindShaderProgram(
		"EngineResources/Shaders/GridShaderBatch.hlsl");
	PathPipelineState.Topology = EPrimitiveTopology::TriangleList;
	if (PathPipelineState.Shader)
		PathConstants = RenderCommand::CreateConstantBuffer(sizeof(FScreenSpaceLineConstants));
}

void FNavigationDebugOverlayRenderer::DrawMeshBuffer(FVertexBuffer* Buffer,
	uint32 VertexCount, EPrimitiveTopology Topology) const
{
	if (!IsBufferReady(Buffer) || VertexCount == 0)
		return;

	FPipelineState State = MeshPipelineState;
	State.Topology = Topology;
	RenderCommand::BindPipelineState(State);
	RenderCommand::BindVertexBuffer(Buffer);
	RenderCommand::BindConstantBuffer(0, MeshConstants.get(), EShaderBindFlagBits::Vertex);
	RenderCommand::Draw(VertexCount, 0);
}

void FNavigationDebugOverlayRenderer::DrawNavigation(const FNavMeshDebugGeometry& Geometry,
	const FMatrix& ViewProjection, const FVector4& Color, bool bDrawFaces, float HeightOffset,
	const Navigation::FNavAreaRegistry* AreaColors)
{
	if (!MeshPipelineState.Shader || !IsBufferReady(MeshBuffer.get()) ||
		!IsBufferReady(MeshConstants.get()))
		return;

	RenderCommand::UpdateBufferData(MeshConstants.get(), &ViewProjection, sizeof(ViewProjection));
	const FVector DrawOffset(0.0f, 0.0f, HeightOffset);
	std::array<FVector4, 64> Palette;
	const bool bColorFaces = AreaColors && Geometry.FaceAreas.Num() == Geometry.FaceVertices.Num() / 3;
	if (bColorFaces)
	{
		for (int32 Id = 0; Id < static_cast<int32>(Palette.size()); ++Id)
		{
			const auto* Area = AreaColors->Find(Id);
			const auto& Tint = Area ? Area->DebugColor : Color;
			Palette[Id] = FVector4(Tint.X, Tint.Y, Tint.Z, Tint.W * 0.48f);
		}
	}
	const auto Draw = [&](const TArray<FVector>& Positions,
		EPrimitiveTopology Topology, int32 VerticesPerPrimitive, const FVector4& Color)
	{
		const bool bUsePalette = bColorFaces && Topology == EPrimitiveTopology::TriangleList;
		const int32 Capacity = MeshVertexCapacity / VerticesPerPrimitive * VerticesPerPrimitive;
		for (int32 Base = 0; Base < Positions.Num();)
		{
			const int32 Count = (std::min)(Capacity, Positions.Num() - Base);
			if (MeshVertices.Num() < Count)
				MeshVertices.SetNum(Count, false);
			for (int32 Index = 0; Index < Count; ++Index)
			{
				const auto& Tint = bUsePalette ? Palette[Geometry.FaceAreas[(Base + Index) / 3]] : Color;
				MeshVertices[Index] = { Positions[Base + Index] + DrawOffset, FVector2(), Tint };
			}

			RenderCommand::UpdateBufferData(MeshBuffer.get(), MeshVertices.GetData(),
				Count * sizeof(FLineBatchVertex));
			DrawMeshBuffer(MeshBuffer.get(), Count, Topology);
			Base += Count;
		}
	};

	if (bDrawFaces)
		Draw(Geometry.FaceVertices, EPrimitiveTopology::TriangleList, 3, FVector4(Color.X, Color.Y, Color.Z, Color.W * 0.28f));
	Draw(Geometry.BoundaryVertices, EPrimitiveTopology::LineList, 2, Color);
}

void FNavigationDebugOverlayRenderer::DrawNavigationBuildDebug(const FNavMeshBuildDebugOverlay& Overlay,
	const FMatrix& ViewProjection)
{
	if (!MeshPipelineState.Shader || !IsBufferReady(MeshConstants.get()) ||
		(!Overlay.Faces && !Overlay.Lines))
		return;

	RenderCommand::UpdateBufferData(MeshConstants.get(), &ViewProjection, sizeof(ViewProjection));
	DrawMeshBuffer(Overlay.Faces.get(), Overlay.FaceVertexCount, EPrimitiveTopology::TriangleList);
	DrawMeshBuffer(Overlay.Lines.get(), Overlay.LineVertexCount, EPrimitiveTopology::LineList);
}

bool FNavigationDebugOverlayRenderer::DrawThickPath(const TArray<FVector>& Points,
	const FMatrix& ViewProjection, uint32 ViewportWidth, uint32 ViewportHeight, float PathWidthPx)
{
	// Detour can return a single point when the start and goal coincide.
	if (Points.Num() < 2)
		return true;

	if (!PathPipelineState.Shader || !IsBufferReady(PathConstants.get()) ||
		ViewportWidth == 0 || ViewportHeight == 0)
		return false;

	const int32 VertexCount = (Points.Num() - 1) * ScreenSpaceLineVerticesPerSegment;
	const uint32 BufferBytes = VertexCount * sizeof(FScreenSpaceLineVertex);
	if (!PathBuffer || PathBuffer->GetBufferSize() < BufferBytes)
	{
		auto Buffer = RenderCommand::CreateDynamicVertexBuffer(BufferBytes, sizeof(FScreenSpaceLineVertex));
		if (!IsBufferReady(Buffer.get()))
			return false;
		PathBuffer = std::move(Buffer);
	}

	const float WidthPx = std::isfinite(PathWidthPx)
		? std::clamp(PathWidthPx, FSceneRenderOptions::MinNavigationPathWidthPx,
			FSceneRenderOptions::MaxNavigationPathWidthPx)
		: FSceneRenderOptions::DefaultNavigationPathWidthPx;

	PathVertices.SetNum(VertexCount, false);
	for (int32 Index = 1; Index < Points.Num(); ++Index)
	{
		WriteScreenSpaceLineSegment(
			PathVertices.GetData() + (Index - 1) * ScreenSpaceLineVerticesPerSegment,
			Points[Index - 1] + PathOffset, Points[Index] + PathOffset, PathColor, WidthPx * 0.5f);
	}

	FScreenSpaceLineConstants Constants{};
	Constants.ViewProjection = ViewProjection;
	Constants.ViewportSize = FVector2(static_cast<float>(ViewportWidth), static_cast<float>(ViewportHeight));
	Constants.FadeOriginAndRadius = FVector4(0.0f, 0.0f, 0.0f, 0.0f);

	RenderCommand::UpdateBufferData(PathConstants.get(), &Constants, sizeof(Constants));
	RenderCommand::UpdateBufferData(PathBuffer.get(), PathVertices.GetData(), BufferBytes);
	RenderCommand::BindPipelineState(PathPipelineState);
	RenderCommand::BindVertexBuffer(PathBuffer.get());
	RenderCommand::BindConstantBuffer(0, PathConstants.get(), EShaderBindFlagBits::Vertex | EShaderBindFlagBits::Pixel);
	RenderCommand::Draw(VertexCount, 0);
	return true;
}

void FNavigationDebugOverlayRenderer::DrawNavigationPath(const FNavPathDebugData& Debug,
	const FMatrix& ViewProjection, uint32 ViewportWidth, uint32 ViewportHeight,
	float PathWidthPx, FLineBatcher* LineBatcher)
{
	const FPathFindingResult& Result = Debug.Result;
	const bool bDrawThinPath = Result.Status == ENavPathStatus::Success &&
		!DrawThickPath(Result.Corners, ViewProjection, ViewportWidth, ViewportHeight, PathWidthPx);

	if (!LineBatcher)
		return;

	LineBatcher->BeginFrame();
	if (bDrawThinPath)
		LineBatcher->AddPath(Result.Corners, PathColor, PathOffset);

	const FVector MarkerOffset(0.0f, 0.0f, 0.11f);
	const FVector4 StartColor(0.25f, 0.55f, 1.0f, 1.0f);
	const FVector4 GoalColor(0.2f, 1.0f, 0.4f, 1.0f);
	const FVector4 RequestedColor(1.0f, 0.6f, 0.15f, 1.0f);
	if (Result.ProjectedStart)
		LineBatcher->AddSphere(*Result.ProjectedStart + MarkerOffset, 0.09f, StartColor, 8);

	const FVector Requested = Debug.Query.Goal + MarkerOffset;
	const FVector DiagonalA(0.16f, 0.16f, 0.0f);
	const FVector DiagonalB(0.16f, -0.16f, 0.0f);
	LineBatcher->AddLine(Requested - DiagonalA, Requested + DiagonalA, RequestedColor);
	LineBatcher->AddLine(Requested - DiagonalB, Requested + DiagonalB, RequestedColor);

	if (Result.ProjectedGoal)
	{
		const FVector Projected = *Result.ProjectedGoal + MarkerOffset;
		LineBatcher->AddSphere(Projected, 0.09f, GoalColor, 8);

		constexpr float MinConnectorDistance = 0.01f;
		if ((Projected - Requested).SizeSquared() > MinConnectorDistance * MinConnectorDistance)
			LineBatcher->AddLine(Requested, Projected, RequestedColor);
	}

	if (Debug.BlockedPosition)
	{
		const FVector4 BlockedColor(1.0f, 0.15f, 0.1f, 1.0f);
		LineBatcher->AddSphere(
			*Debug.BlockedPosition + MarkerOffset, 0.12f, BlockedColor, 8);
	}

	LineBatcher->OnRender(ViewProjection, EDepthStencilState::ReadOnly);
	LineBatcher->BeginFrame();
}
