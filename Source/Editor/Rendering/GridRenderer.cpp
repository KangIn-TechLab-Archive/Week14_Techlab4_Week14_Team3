#include "EnginePCH.h"
#include "Editor/Rendering/GridRenderer.h"
#include "Asset/AssetManager.h"
#include "Render/RenderCommand.h"
#include "Render/Vertex.h"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>

#include "Editor/Settings/EditorSettings.h"
#include "Render/RenderResourceManager.h"

namespace {
// 역 VP로 복원한 절두체 꼭짓점과 월드 축별 최대 가시 범위를 담는다.
struct FGridFrustum {
  FVector Corners[8];
  FVector AxisExtent;
};

// 작은 행렬식을 특이행렬로 오판하지 않도록 double 부분 피벗 소거로 Grid 전용
// 역행렬을 구한다.
bool TryInvertGridViewProjection(const FMatrix &Matrix, FMatrix &Inverse) {
  double Augmented[4][8]{};
  for (int Row = 0; Row < 4; ++Row) {
    for (int Column = 0; Column < 4; ++Column) {
      if (!std::isfinite(Matrix.M[Row][Column]))
        return false;
      Augmented[Row][Column] = Matrix.M[Row][Column];
    }
    Augmented[Row][Row + 4] = 1.0;
  }
  for (int Column = 0; Column < 4; ++Column) {
    int PivotRow = Column;
    for (int Row = Column + 1; Row < 4; ++Row)
      if (std::fabs(Augmented[Row][Column]) >
          std::fabs(Augmented[PivotRow][Column]))
        PivotRow = Row;
    const double Pivot = Augmented[PivotRow][Column];
    if (!std::isfinite(Pivot) || Pivot == 0.0)
      return false;
    for (int Entry = 0; Entry < 8; ++Entry)
      std::swap(Augmented[Column][Entry], Augmented[PivotRow][Entry]);
    for (int Entry = 0; Entry < 8; ++Entry)
      Augmented[Column][Entry] /= Pivot;
    for (int Row = 0; Row < 4; ++Row) {
      if (Row == Column)
        continue;
      const double Factor = Augmented[Row][Column];
      for (int Entry = 0; Entry < 8; ++Entry)
        Augmented[Row][Entry] -= Factor * Augmented[Column][Entry];
    }
  }
  for (int Row = 0; Row < 4; ++Row)
    for (int Column = 0; Column < 4; ++Column) {
      const double Value = Augmented[Row][Column + 4];
      if (!std::isfinite(Value) ||
          std::fabs(Value) > std::numeric_limits<float>::max())
        return false;
      Inverse.M[Row][Column] = static_cast<float>(Value);
    }
  return true;
}

// D3D 깊이 0~1의 여덟 모서리를 역투영해 고정 길이가 아닌 실제 가시 범위를
// 구한다.
bool BuildGridFrustum(const FMatrix &ViewProj, FGridFrustum &Result) {
  FMatrix Inverse;
  if (!TryInvertGridViewProjection(ViewProj, Inverse))
    return false;
  Result.AxisExtent = FVector(1, 1, 1);
  for (int Index = 0; Index < 8; ++Index) {
    const FVector4 H =
        FVector4(Index & 1 ? 1.0f : -1.0f, Index & 2 ? 1.0f : -1.0f,
                 Index & 4 ? 1.0f : 0.0f, 1.0f) *
        Inverse;
    if (!std::isfinite(H.W) || std::fabs(H.W) < 1.0e-12f)
      return false;
    const FVector P(H.X / H.W, H.Y / H.W, H.Z / H.W);
    if (!std::isfinite(P.X) || !std::isfinite(P.Y) || !std::isfinite(P.Z))
      return false;
    Result.Corners[Index] = P;
    Result.AxisExtent.X = std::max(Result.AxisExtent.X, std::fabs(P.X) + 1.0f);
    Result.AxisExtent.Y = std::max(Result.AxisExtent.Y, std::fabs(P.Y) + 1.0f);
    Result.AxisExtent.Z = std::max(Result.AxisExtent.Z, std::fabs(P.Z) + 1.0f);
  }
  return true;
}

// 절두체의 12개 모서리와 월드 평면의 교점을 모아 화면을 덮는 Grid 범위를
// 구한다.
bool GetVisibleGridBounds(const FGridFrustum &Frustum, EGridPlane Plane,
                          float &MinU, float &MaxU, float &MinV, float &MaxV) {
  MinU = MinV = std::numeric_limits<float>::max();
  MaxU = MaxV = -std::numeric_limits<float>::max();
  // 선택한 평면의 법선 좌표를 부호 있는 거리로 사용한다.
  const auto Distance = [Plane](const FVector &P) {
    return Plane == EGridPlane::XY ? P.Z : Plane == EGridPlane::XZ ? P.Y : P.X;
  };
  // 교점을 해당 평면의 두 좌표로 치환해 최소·최대를 누적한다.
  const auto Include = [&](const FVector &P) {
    const float U = Plane == EGridPlane::YZ ? P.Y : P.X;
    const float V = Plane == EGridPlane::XY ? P.Y : P.Z;
    MinU = std::min(MinU, U);
    MaxU = std::max(MaxU, U);
    MinV = std::min(MinV, V);
    MaxV = std::max(MaxV, V);
  };
  for (int Index = 0; Index < 8; ++Index) {
    for (int Bit : {1, 2, 4}) {
      if (Index & Bit)
        continue;
      const FVector A = Frustum.Corners[Index],
                    B = Frustum.Corners[Index | Bit];
      const float DA = Distance(A), DB = Distance(B);
      if (std::fabs(DA) < 1.0e-5f)
        Include(A);
      if (std::fabs(DB) < 1.0e-5f)
        Include(B);
      if ((DA < 0) != (DB < 0))
        Include(A + (B - A) * (DA / (DA - DB)));
    }
  }
  return MinU <= MaxU && MinV <= MaxV;
}
} // namespace

// 재사용하던 선 정점 배열을 해제한다.
FGridRenderer::~FGridRenderer() { delete[] BatchGridVertices; }

// 원근 Grid와 화면 두께 기반 선의 Shader·재사용 버퍼·깊이 상태를 준비한다.
bool FGridRenderer::Init(FRenderer *InRenderer) {
  Renderer = InRenderer;
  BatchGridShader = FRenderResourceManager::GetShaderProgram(
      "EngineResources/Shaders/GridShaderBatch.hlsl");
  MaxVertices = 100000;
  BatchGridVertices = new FScreenSpaceLineVertex[MaxVertices];
  BatchGridVertexBuffer = RenderCommand::CreateDynamicVertexBuffer(
      sizeof(FScreenSpaceLineVertex) * MaxVertices,
      sizeof(FScreenSpaceLineVertex));
  BatchGridConstantBuffer =
      RenderCommand::CreateConstantBuffer(sizeof(FScreenSpaceLineConstants));

  BatchGridPipelineState.Shader = BatchGridShader;
  BatchGridPipelineState.Topology = EPrimitiveTopology::TriangleList;
  BatchGridPipelineState.RasterizerState = ERasterizerState::SolidNone;
  BatchGridPipelineState.BlendState = EBlendState::AlphaBlend;
  BatchGridPipelineState.DepthStencilState = EDepthStencilState::ReadOnly;

  static_assert(sizeof(FPerspectiveGridData) == 144,
                "Perspective grid constant buffer layout mismatch");
  PerspectiveGridConstantBuffer =
      RenderCommand::CreateConstantBuffer(sizeof(FPerspectiveGridData));
  return true;
}

// 양 끝점은 월드 좌표로 유지하고 삼각형 선택·두께만 기록해 GPU에서 VP를
// 적용하게 한다.
void FGridRenderer::AddWorldLine(const FVector &Start, const FVector &End,
                                 const FVector4 &Color, float HalfWidth,
                                 uint32 &VertexCount) {
  if (VertexCount + ScreenSpaceLineVerticesPerSegment > MaxVertices)
    return;
  WriteScreenSpaceLineSegment(BatchGridVertices + VertexCount, Start, End,
                              Color, HalfWidth);
  VertexCount += ScreenSpaceLineVerticesPerSegment;
}

// 월드 축을 원점에서 나눠 같은 두께로 만들고 모든 축의 음수 방향을 옅게
// 표시한다.
void FGridRenderer::AddWorldAxes(EGridPlane Plane, bool bAllAxes,
                                 const FVector &AxisExtent,
                                 uint32 &VertexCount) {
  const float XExtent = AxisExtent.X;
  const float YExtent = AxisExtent.Y;
  const float ZExtent = AxisExtent.Z;
  if (bAllAxes || Plane != EGridPlane::YZ) {
    AddWorldLine(FVector(-XExtent, 0, 0), FVector(0, 0, 0),
                 FVector4(1, 0, 0, 0.3f), 1.5f, VertexCount);
    AddWorldLine(FVector(0, 0, 0), FVector(XExtent, 0, 0),
                 FVector4(1, 0, 0, 1.0f), 1.5f, VertexCount);
  }
  if (bAllAxes || Plane != EGridPlane::XZ) {
    AddWorldLine(FVector(0, -YExtent, 0), FVector(0, 0, 0),
                 FVector4(0, 1, 0, 0.3f), 1.5f, VertexCount);
    AddWorldLine(FVector(0, 0, 0), FVector(0, YExtent, 0),
                 FVector4(0, 1, 0, 1.0f), 1.5f, VertexCount);
  }
  if (bAllAxes || Plane != EGridPlane::XY) {
    AddWorldLine(FVector(0, 0, -ZExtent), FVector(0, 0, 0),
                 FVector4(0.25f, 0.45f, 0.90f, 0.3f), 1.5f, VertexCount);
    AddWorldLine(FVector(0, 0, 0), FVector(0, 0, ZExtent),
                 FVector4(0.25f, 0.45f, 0.90f, 1.0f), 1.5f, VertexCount);
  }
}

// X/Y Grid와 같은 행렬 업로드 규약으로 월드 선을 투영하고 깊이 검사로 가림을
// 유지한다.
void FGridRenderer::DrawWorldLines(uint32 VertexCount, const FMatrix &ViewProj,
                                   const FViewportSettings &Viewport,
                                   const FVector &FadeOrigin,
                                   float FadeRadius) {
  if (VertexCount == 0 || Viewport.Width == 0 || Viewport.Height == 0)
    return;
  FScreenSpaceLineConstants Data{};
  Data.ViewProjection = ViewProj;
  Data.ViewportSize = FVector2(static_cast<float>(Viewport.Width),
                               static_cast<float>(Viewport.Height));
  Data.FadeOriginAndRadius = FVector4(FadeOrigin, FadeRadius);
  RenderCommand::UpdateBufferData(BatchGridConstantBuffer.get(), &Data,
                                  sizeof(Data));
  RenderCommand::BindConstantBuffer(0, BatchGridConstantBuffer.get(),
                                    EShaderBindFlagBits::Vertex);
  RenderCommand::BindConstantBuffer(0, BatchGridConstantBuffer.get(),
                                    EShaderBindFlagBits::Pixel);
  RenderCommand::UpdateBufferData(BatchGridVertexBuffer.get(),
                                  BatchGridVertices,
                                  sizeof(FScreenSpaceLineVertex) * VertexCount);
  RenderCommand::BindPipelineState(BatchGridPipelineState);
  RenderCommand::BindVertexBuffer(BatchGridVertexBuffer.get());
  RenderCommand::Draw(VertexCount);
}

// 투영 행렬의 W열로 원근·직교를 구분해 각각 PS Grid와 Batch Grid로 보낸다.
void FGridRenderer::OnRenderGrid(const FMatrix &ViewProj,
                                 const FVector &CameraPos,
                                 const FVector &CameraForward,
                                 EGridPlane Plane, float GridSpacing,
                                 bool bDrawAllWorldAxes,
                                 const FViewportSettings &Viewport) {
  if (Viewport.Width == 0 || Viewport.Height == 0)
    return;
  const bool Orthographic = std::fabs(ViewProj.M[0][3]) +
                                std::fabs(ViewProj.M[1][3]) +
                                std::fabs(ViewProj.M[2][3]) <
                            1.0e-6f;
  if (Orthographic)
    RenderOrthographicGrid(ViewProj, CameraForward, Plane, GridSpacing,
                           bDrawAllWorldAxes, Viewport);
  else
    RenderPerspectiveGrid(ViewProj, CameraPos, GridSpacing, Viewport);
}

// Z축 뒤쪽 → PS Grid(X·Y축 포함) → Z축 앞쪽 순서로 합성한다. 두 패스 모두 깊이를
// 쓰지 않으므로 순서가 곧 겹침 순서다.
void FGridRenderer::RenderPerspectiveGrid(const FMatrix &ViewProj,
                                          const FVector &CameraPos,
                                          float GridSpacing,
                                          const FViewportSettings &Viewport) {
  FPipelineState *Pipeline = FRenderResourceManager::GetPSO(EPSOType::Grid);
  if (!Pipeline || !Pipeline->Shader || !Pipeline->Shader->VertexShader ||
      !Pipeline->Shader->PixelShader)
    return;
  FMatrix Inverse;
  if (!TryInvertGridViewProjection(ViewProj, Inverse))
    return;
  FGridFrustum Frustum{};
  if (!BuildGridFrustum(ViewProj, Frustum))
    return;

  const FVector FadeOrigin(CameraPos.X, CameraPos.Y, 0);
  const float FadeRadius =
      std::clamp(std::fabs(CameraPos.Z) * 50.0f, 20.0f, 500.0f);
  const float FrontExtent =
      CameraPos.Z >= 0.0f ? Frustum.AxisExtent.Z : -Frustum.AxisExtent.Z;
  const auto ZAxisColor = [](float SignedExtent) {
    return FVector4(0.25f, 0.45f, 0.90f, SignedExtent < 0.0f ? 0.3f : 1.0f);
  };

  uint32 Count = 0;
  AddWorldLine(FVector(0, 0, -FrontExtent), FVector(0, 0, 0),
               ZAxisColor(-FrontExtent), 1.5f, Count);
  DrawWorldLines(Count, ViewProj, Viewport, FadeOrigin, FadeRadius);

  FPerspectiveGridData Data{};
  Data.ViewProjection = ViewProj;
  Data.InverseViewProjection = Inverse;
  Data.CameraPos = CameraPos;
  Data.GridSpacing = GridSpacing > 0.0f ? GridSpacing : 1.0f;
  RenderCommand::UpdateBufferData(PerspectiveGridConstantBuffer.get(), &Data,
                                  sizeof(Data));
  RenderCommand::BindPipelineState(*Pipeline);
  RenderCommand::BindConstantBuffer(0, PerspectiveGridConstantBuffer.get(),
                                    EShaderBindFlagBits::Vertex);
  RenderCommand::BindConstantBuffer(0, PerspectiveGridConstantBuffer.get(),
                                    EShaderBindFlagBits::Pixel);
  RenderCommand::BindVertexBuffer(nullptr);
  RenderCommand::Draw(3);

  Count = 0;
  AddWorldLine(FVector(0, 0, 0), FVector(0, 0, FrontExtent),
               ZAxisColor(FrontExtent), 1.5f, Count);
  DrawWorldLines(Count, ViewProj, Viewport, FadeOrigin, FadeRadius);
}

// 직교 Grid를 평면에 고정하고 Current의 평면 관통 축은 뒤쪽·Grid·앞쪽 순서로
// 합성한다.
void FGridRenderer::RenderOrthographicGrid(const FMatrix &ViewProj,
                                           const FVector &CameraForward,
                                           EGridPlane Plane, float GridSpacing,
                                           bool bDrawAllWorldAxes,
                                           const FViewportSettings &Viewport) {
  FGridFrustum Frustum{};
  if (!BuildGridFrustum(ViewProj, Frustum))
    return;
  const float Spacing = GridSpacing > 0.0f ? GridSpacing : 1.0f;
  const FVector Normal = Plane == EGridPlane::XY   ? FVector(0, 0, 1)
                         : Plane == EGridPlane::XZ ? FVector(0, 1, 0)
                                                   : FVector(1, 0, 0);
  const float CameraSide = -CameraForward.Dot(Normal);
  // Grid는 월드 원점에 고정하고 생성 범위만 절두체와 평면의 교차 영역을 따른다.
  const auto Position = [Plane](float U, float V) {
    if (Plane == EGridPlane::XZ)
      return FVector(U, 0, V);
    if (Plane == EGridPlane::YZ)
      return FVector(0, U, V);
    return FVector(U, V, 0);
  };
  uint32 Count = 0;
  const float NormalExtent = Plane == EGridPlane::XY   ? Frustum.AxisExtent.Z
                             : Plane == EGridPlane::XZ ? Frustum.AxisExtent.Y
                                                       : Frustum.AxisExtent.X;
  const float FrontExtent = CameraSide >= 0.0f ? NormalExtent : -NormalExtent;
  // 평면 관통 축도 월드 부호로 불투명도를 정해 카메라 반대편에서도 음수 방향을
  // 옅게 유지한다.
  const auto NormalColor = [Plane](float SignedExtent) {
    const float Alpha = SignedExtent < 0.0f ? 0.3f : 1.0f;
    if (Plane == EGridPlane::XY)
      return FVector4(0.25f, 0.45f, 0.90f, Alpha);
    return Plane == EGridPlane::XZ ? FVector4(0, 1, 0, Alpha)
                                   : FVector4(1, 0, 0, Alpha);
  };
  if (bDrawAllWorldAxes) {
    AddWorldLine(Normal * -FrontExtent, FVector(0, 0, 0),
                 NormalColor(-FrontExtent), 1.5f, Count);
    DrawWorldLines(Count, ViewProj, Viewport);
    Count = 0;
  }
  float MinU, MaxU, MinV, MaxV;
  if (GetVisibleGridBounds(Frustum, Plane, MinU, MaxU, MinV, MaxV)) {
    // 극단적 줌아웃 시 생성할 선 수를 줄여 정점 버퍼 상한을 보장한다.
    double Step = static_cast<double>(Spacing) * 0.1;
    const double Span = std::max(static_cast<double>(MaxU) - MinU,
                                 static_cast<double>(MaxV) - MinV);
    while (Span / Step > 4000.0)
      Step *= 10.0;
    // 월드 좌표의 정수 배수에서 시작하므로 이동해도 격자의 위상은 바뀌지
    // 않는다.
    const auto AddGridDirection = [&](bool AlongV, double Minimum,
                                      double Maximum) {
      const double First = std::floor(Minimum / Step) - 1.0;
      const int Lines = static_cast<int>(std::ceil(Maximum / Step) - First) + 2;
      for (int Index = 0; Index < Lines; ++Index) {
        const double Lattice = First + Index;
        const bool Major = std::fabs(std::remainder(Lattice, 10.0)) < 0.1;
        const float Coordinate = static_cast<float>(Lattice * Step);
        const FVector4 Color(1, 1, 1, Major ? 0.60f : 0.25f);
        AddWorldLine(
            AlongV ? Position(Coordinate, MinV - static_cast<float>(Step))
                   : Position(MinU - static_cast<float>(Step), Coordinate),
            AlongV ? Position(Coordinate, MaxV + static_cast<float>(Step))
                   : Position(MaxU + static_cast<float>(Step), Coordinate),
            Color, Major ? 0.75f : 0.5f, Count);
      }
    };
    AddGridDirection(true, MinU, MaxU);
    AddGridDirection(false, MinV, MaxV);
  }
  AddWorldAxes(Plane, false, Frustum.AxisExtent, Count);
  DrawWorldLines(Count, ViewProj, Viewport);
  if (bDrawAllWorldAxes) {
    Count = 0;
    AddWorldLine(FVector(0, 0, 0), Normal * FrontExtent,
                 NormalColor(FrontExtent), 1.5f, Count);
    DrawWorldLines(Count, ViewProj, Viewport);
  }
}
