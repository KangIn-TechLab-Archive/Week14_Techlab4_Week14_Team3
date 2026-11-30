#include "EnginePCH.h"
#include "LineBatcher.h"
#include "Components/PrimitiveComponent.h"

#include "RenderCommand.h"
#include "RenderResourceManager.h"

#include "UObject/UObjectIterator.h"

FLineBatcher::~FLineBatcher()
{
	delete[] VertexBufferBase;
}

bool FLineBatcher::Init(FRenderer* InRenderer, UWorld* InWorld)
{
	Renderer = InRenderer;
	World = InWorld;

	LineShader = FRenderResourceManager::GetShaderProgram("EngineResources/Shaders/BoundingBoxShader.hlsl");

	PipelineState.Shader = LineShader;
	PipelineState.Topology = EPrimitiveTopology::LineList;

	MaxVertices = 65536;
	VertexBufferBase = new FLineBatchVertex[MaxVertices];

	VertexBuffer = RenderCommand::CreateDynamicVertexBuffer(sizeof(FLineBatchVertex) * MaxVertices, sizeof(FLineBatchVertex));

	CB = RenderCommand::CreateConstantBuffer(sizeof(FMatrix));

	return true;
}

void FLineBatcher::BuildVertexBuffer()
{
	for (TObjectIterator<UPrimitiveComponent> Itr; Itr; ++Itr)
	{
		// 로컬 AABB와 월드 행렬을 그대로 넘기고 변환은 AddOrientedBox가 한다.
		// (월드 행렬이어야 부모에 붙은 컴포넌트도 제자리에 그려진다)
		AddOrientedBox(
			Itr->CalcLocalBounds(),
			Itr->GetWorldMatrix(),
			FVector4(1.0f, 1.0f, 1.0f, 1.0f));
	}
}

void FLineBatcher::BeginFrame()
{
	VertexBufferPtr = VertexBufferBase;
	VertexCount = 0;
}

void FLineBatcher::AddLine(const FVector& A, const FVector& B, const FVector4& Color)
{
	if (VertexCount + 2 > MaxVertices)
		return;   // 넘치면 버림

	*VertexBufferPtr++ = { A, FVector2(), Color };
	*VertexBufferPtr++ = { B, FVector2(), Color };

	VertexCount += 2;
}

namespace
{
	// 박스 모서리 12개. 코너 배열의 인덱스 쌍이며 AABB/OBB가 같은 순서를 쓴다.
	const int BOX_EDGES[12][2] = {
		{0,1},{1,2},{2,3},{3,0},      // 아랫면
		{4,5},{5,6},{6,7},{7,4},      // 윗면
		{0,4},{1,5},{2,6},{3,7},      // 기둥
	};

	// Min/Max로 코너 8개를 만든다. BOX_EDGES가 기대하는 순서다.
	void MakeCorners(const FVector& Min, const FVector& Max, FVector* OutCorners)
	{
		OutCorners[0] = { Min.X, Min.Y, Min.Z };
		OutCorners[1] = { Max.X, Min.Y, Min.Z };
		OutCorners[2] = { Max.X, Max.Y, Min.Z };
		OutCorners[3] = { Min.X, Max.Y, Min.Z };
		OutCorners[4] = { Min.X, Min.Y, Max.Z };
		OutCorners[5] = { Max.X, Min.Y, Max.Z };
		OutCorners[6] = { Max.X, Max.Y, Max.Z };
		OutCorners[7] = { Min.X, Max.Y, Max.Z };
	}
}

void FLineBatcher::AddBox(FBox BoundingBox, FVector4 Color)
{
	FVector C[8];
	MakeCorners(BoundingBox.Min, BoundingBox.Max, C);

	for (const auto& Edge : BOX_EDGES)
	{
		AddLine(C[Edge[0]], C[Edge[1]], Color);
	}
}

void FLineBatcher::AddOrientedBox(const FBox& LocalBox, const FMatrix& WorldMatrix, const FVector4& Color)
{
	FVector C[8];
	MakeCorners(LocalBox.Min, LocalBox.Max, C);

	// 변환 후에 Min/Max를 다시 재면 회전이 뭉개지므로,
	// 코너를 하나씩 옮긴 뒤 원래 순서 그대로 잇는다.
	for (FVector& Corner : C)
	{
		const FVector4 WorldCorner = FVector4(Corner, 1.0f) * WorldMatrix;
		Corner = FVector(WorldCorner.X, WorldCorner.Y, WorldCorner.Z);
	}

	for (const auto& Edge : BOX_EDGES)
	{
		AddLine(C[Edge[0]], C[Edge[1]], Color);
	}

}
void FLineBatcher::AddPath(
	const TArray<FVector>& Points,
	const FVector4& Color,
	const FVector& Offset)
{
	for (int32 Index = 1; Index < Points.Num(); ++Index)
	{
		AddLine(Points[Index - 1] + Offset, Points[Index] + Offset, Color);
	}
}

void FLineBatcher::AddPyramid(const FVector& BaseCenter, const FVector& Tip, float HalfWidth, const FVector4& Color)
{
	const FVector Offset = Tip - BaseCenter;
	if (Offset.SizeSquared() < 0.00000001f || HalfWidth <= 0.0f)
	{
		return;
	}

	// 축이 수직인 경우에도 외적이 영벡터가 되지 않도록 기준 축을 고릅니다.
	const FVector Direction = Offset.Normalized();
	const FVector Reference = fabsf(Direction.Z) < 0.99f ? FVector(0.0f, 0.0f, 1.0f) : FVector(0.0f, 1.0f, 0.0f);
	const FVector Right = Direction.Cross(Reference).Normalized() * HalfWidth;
	const FVector Up = Direction.Cross(Right).Normalized() * HalfWidth;
	const FVector Corners[] = {
		BaseCenter + Right + Up, BaseCenter - Right + Up,
		BaseCenter - Right - Up, BaseCenter + Right - Up
	};

	for (int32 Index = 0; Index < 4; ++Index)
	{
		AddLine(Corners[Index], Corners[(Index + 1) % 4], Color);
		AddLine(Corners[Index], Tip, Color);
	}
}

void FLineBatcher::AddSphere(const FVector& Center, float Radius, const FVector4& Color, int32 Segments)
{
	if (Radius <= 0.0f || Segments < 3)
	{
		return;
	}

	for (int32 Index = 0; Index < Segments; ++Index)
	{
		const float AngleA = 2.0f * PI * static_cast<float>(Index) / Segments;
		const float AngleB = 2.0f * PI * static_cast<float>(Index + 1) / Segments;
		const float CosA = cosf(AngleA) * Radius;
		const float SinA = sinf(AngleA) * Radius;
		const float CosB = cosf(AngleB) * Radius;
		const float SinB = sinf(AngleB) * Radius;

		AddLine(Center + FVector(CosA, SinA, 0.0f), Center + FVector(CosB, SinB, 0.0f), Color);
		AddLine(Center + FVector(CosA, 0.0f, SinA), Center + FVector(CosB, 0.0f, SinB), Color);
		AddLine(Center + FVector(0.0f, CosA, SinA), Center + FVector(0.0f, CosB, SinB), Color);
	}
}

void FLineBatcher::Flush()
{
	RenderCommand::BindPipelineState(PipelineState);
	RenderCommand::BindVertexBuffer(VertexBuffer.get());
	RenderCommand::BindConstantBuffer(0, CB.get(), EShaderBindFlagBits::Vertex);

	RenderCommand::Draw(VertexCount, 0);
}

void FLineBatcher::OnRender(const FMatrix& ViewProjection)
{
	if (VertexCount == 0 || !LineShader || !VertexBuffer || !VertexBuffer->GetBuffer() ||
		!CB || !CB->GetBuffer())
	{
		return;
	}

	FMatrix VP = ViewProjection;
	RenderCommand::UpdateBufferData(VertexBuffer.get(), VertexBufferBase, sizeof(FLineBatchVertex) * VertexCount);
	RenderCommand::UpdateBufferData(CB.get(), &VP, sizeof(FMatrix));

	Flush();
}

void FLineBatcher::OnRender(const FMatrix& ViewProjection, EDepthStencilState DepthState)
{
	const EDepthStencilState SavedDepthState = PipelineState.DepthStencilState;
	PipelineState.DepthStencilState = DepthState;
	OnRender(ViewProjection);
	PipelineState.DepthStencilState = SavedDepthState;
}
