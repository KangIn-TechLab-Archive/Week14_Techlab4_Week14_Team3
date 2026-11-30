#include "EnginePCH.h"
#include "LandscapeCDLODQuadTree.h"

#include "LandscapeDataAccess.h"
#include <algorithm>
#include <cfloat>

namespace
{
	float DistSqPointBox(const FVector& P, const FBox& B)
	{
		const float DX = std::max({ B.Min.X - P.X, 0.0f, P.X - B.Max.X });
		const float DY = std::max({ B.Min.Y - P.Y, 0.0f, P.Y - B.Max.Y });
		const float DZ = std::max({ B.Min.Z - P.Z, 0.0f, P.Z - B.Max.Z });
		return DX * DX + DY * DY + DZ * DZ;
	}
}

void FLandscapeCDLODQuadTree::Build(const TArray<uint16>& Heights, int32 InSizeX, int32 InSizeY, int32 InLeafQuads, const TArray<uint8>* LeafOccupancy)
{
	assert(InSizeX >= 2 && InSizeY >= 2 && InLeafQuads >= 2 && Heights.Num() == InSizeX * InSizeY);

	SizeX = InSizeX;
	SizeY = InSizeY;
	LeafQuads = InLeafQuads;
	Levels.Empty();

	const int32 QuadsX = SizeX - 1;
	const int32 QuadsY = SizeY - 1;

	if (QuadsX > 0xFFFF || QuadsY > 0xFFFF)
	{
		KRS_LOG(Error, "[Landscape] CDLOD: landscape is {} x {} quads, max is 65535 per side. CDLOD is disabled", QuadsX, QuadsY);
		return;
	}

	// 레벨 0
	{
		FLevel& Leaf = Levels.AddDefaulted_GetRef();
		Leaf.NumX = (QuadsX + LeafQuads - 1) / LeafQuads;
		Leaf.NumY = (QuadsY + LeafQuads - 1) / LeafQuads;
		Leaf.MinZ.Init(FLT_MAX, Leaf.NumX * Leaf.NumY);
		Leaf.MaxZ.Init(-FLT_MAX, Leaf.NumX * Leaf.NumY);

		const bool bUseOccupancy = LeafOccupancy && LeafOccupancy->Num() == Leaf.NumX * Leaf.NumY;
		Leaf.Occupancy.Init(2, Leaf.NumX * Leaf.NumY);
		if (bUseOccupancy)
		{
			for (int32 i = 0; i < Leaf.NumX * Leaf.NumY; ++i)
			{
				Leaf.Occupancy[i] = (*LeafOccupancy)[i] ? 2 : 0;
			}
		}

		for (int32 NY = 0; NY < Leaf.NumY; ++NY)
		{
			for (int32 NX = 0; NX < Leaf.NumX; ++NX)
			{
				int32 X0 = NX * LeafQuads;
				int32 X1 = std::min(X0 + LeafQuads, QuadsX);
				int32 Y0 = NY * LeafQuads;
				int32 Y1 = std::min(Y0 + LeafQuads, QuadsY);

				for (int32 Y = Y0; Y <= Y1; ++Y)
				{
					for (int32 X = X0; X <= X1; ++X)
					{
						const float Height = LandscapeDataAccess::GetLocalHeight(Heights[Y * SizeX + X]);
						Leaf.MinZ[NY * Leaf.NumX + NX] = std::min(Leaf.MinZ[NY * Leaf.NumX + NX], Height);
						Leaf.MaxZ[NY * Leaf.NumX + NX] = std::max(Leaf.MaxZ[NY * Leaf.NumX + NX], Height);
					}
				}
			}
		}
	}

	while (Levels.Last().NumX > 1 || Levels.Last().NumY > 1)
	{
		FLevel Parent;
		{
			const FLevel& Child = Levels.Last();
			Parent.NumX = (Child.NumX + 1) / 2;
			Parent.NumY = (Child.NumY + 1) / 2;
			Parent.MinZ.Init(FLT_MAX, Parent.NumX * Parent.NumY);
			Parent.MaxZ.Init(-FLT_MAX, Parent.NumX * Parent.NumY);
			Parent.Occupancy.Init(0, Parent.NumX * Parent.NumY);

			for (int32 Y = 0; Y < Parent.NumY; ++Y)
			{
				for (int32 X = 0; X < Parent.NumX; ++X)
				{
					int32 CX0 = X * 2;
					int32 CX1 = std::min(CX0 + 2, Child.NumX);
					int32 CY0 = Y * 2;
					int32 CY1 = std::min(CY0 + 2, Child.NumY);
					int32 NumChildren = 0;
					int32 NumFull = 0;
					bool bAnyOccupied = false;
					for (int32 CY = CY0; CY < CY1; ++CY)
					{
						for (int32 CX = CX0; CX < CX1; ++CX)
						{
							const int32 ChildIndex = CY * Child.NumX + CX;
							const uint8 ChildOccupancy = Child.Occupancy[ChildIndex];
							++NumChildren;
							NumFull += ChildOccupancy == 2 ? 1 : 0;
							if (ChildOccupancy == 0)
							{
								continue;
							}
							bAnyOccupied = true;
							Parent.MinZ[Y * Parent.NumX + X] = std::min(Parent.MinZ[Y * Parent.NumX + X], Child.MinZ[ChildIndex]);
							Parent.MaxZ[Y * Parent.NumX + X] = std::max(Parent.MaxZ[Y * Parent.NumX + X], Child.MaxZ[ChildIndex]);
						}
					}
					Parent.Occupancy[Y * Parent.NumX + X] = !bAnyOccupied ? 0 : (NumFull == NumChildren ? 2 : 1);

				}
			}
		}
		Levels.Add(std::move(Parent));
	}
}

uint8 FLandscapeCDLODQuadTree::GetOccupancy(int32 Level, int32 NX, int32 NY) const
{
	if (Level < 0 || Level >= Levels.Num())
	{
		return 0;
	}
	const FLevel& L = Levels[Level];
	if (NX < 0 || NY < 0 || NX >= L.NumX || NY >= L.NumY)
	{
		return 0;
	}
	return L.Occupancy.IsEmpty() ? 2 : L.Occupancy[NY * L.NumX + NX];
}

bool FLandscapeCDLODQuadTree::GetNodeBox(int32 Level, int32 NX, int32 NY, FBox& OutBox) const
{
	const FLevel& L = Levels[Level];
	if (NX < 0 || NY < 0 || NX >= L.NumX || NY >= L.NumY)
	{
		return false;
	}

	const int32 Q = GetNodeQuads(Level);
	const float X0 = static_cast<float>(NX * Q);
	const float Y0 = static_cast<float>(NY * Q);
	const int32 Index = NY * L.NumX + NX;
	OutBox.Min = FVector(X0, Y0, L.MinZ[Index]);
	OutBox.Max = FVector(std::min(X0 + static_cast<float>(Q), static_cast<float>(SizeX - 1)),
		std::min(Y0 + static_cast<float>(Q), static_cast<float>(SizeY - 1)),
		L.MaxZ[Index]);
	return true;
}

void FLandscapeCDLODQuadTree::ComputeRanges(const FMatrix& LocalToWorld, float LOD0Range, TArray<float>& OutRanges) const
{
	OutRanges.Init(FLT_MAX, Levels.Num());
	if (Levels.IsEmpty())
	{
		return;
	}

	FBox LeafLocal;
	LeafLocal.Min = FVector(0.0f, 0.0f, 0.0f);
	LeafLocal.Max = FVector(static_cast<float>(LeafQuads), static_cast<float>(LeafQuads), 0.0f);
	const FBox LeafWorld = LeafLocal.GetWorldAABB(LocalToWorld);
	const float DX = LeafWorld.Max.X - LeafWorld.Min.X;
	const float DY = LeafWorld.Max.Y - LeafWorld.Min.Y;
	const float LeafDiagonal = std::sqrt(DX * DX + DY * DY);

	if (Levels.Num() > 1)
	{
		OutRanges[0] = std::max(LOD0Range, 2.0f * LeafDiagonal);
	}
	for (int32 L = 1; L < Levels.Num() - 1; ++L)
	{
		OutRanges[L] = OutRanges[L - 1] * 2.0f;
	}
}

void FLandscapeCDLODQuadTree::Select(const FLandscapeCDLODSelectParams& Params, TArray<FLandscapeCDLODNode>& OutNodes) const
{
	OutNodes.Reset();
	if (Levels.IsEmpty() || !Params.Ranges || Params.GridQuads <= 0)
	{
		return;
	}
	SelectNode(Params, Levels.Num() - 1, 0, 0, FrustumAllPlanesMask, OutNodes);
}

bool FLandscapeCDLODQuadTree::SelectNode(const FLandscapeCDLODSelectParams& Params, int32 Level, int32 NX, int32 NY, uint32 PlaneMask, TArray<FLandscapeCDLODNode>& OutNodes) const
{
	// 컴포넌트가 하나도 없는 노드: 그릴 것이 없다 (true = 처리 끝, 부모가 대신 그리지도 않는다)
	if (GetOccupancy(Level, NX, NY) == 0)
	{
		return true;
	}

	FBox Local;
	if (!GetNodeBox(Level, NX, NY, Local))
	{
		return true;
	}

	const FBox World = Local.GetWorldAABB(Params.LocalToWorld);

	if (Params.Frustum && PlaneMask != 0
		&& ClassifyBoxInFrustum(World, *Params.Frustum, PlaneMask) == EFrustumTest::Outside)
	{
		return true;
	}

	const float DistSq = DistSqPointBox(Params.CameraPosition, World);
	const float R = Params.Ranges[Level];
	if (DistSq > R * R)
	{
		return false;
	}

	if (Level == 0 || DistSq > Params.Ranges[Level - 1] * Params.Ranges[Level - 1])
	{
		AddQuadrants(Params, Level, NX, NY, 0xF, PlaneMask, OutNodes);
		return true;
	}

	for (int32 i = 0; i < 4; ++i)
	{
		if (!SelectNode(Params, Level - 1, NX * 2 + (i & 1), NY * 2 + (i >> 1), PlaneMask, OutNodes))
		{
			AddQuadrants(Params, Level, NX, NY, 1u << i, PlaneMask, OutNodes);
		}
	}

	return true;
}

void FLandscapeCDLODQuadTree::AddQuadrants(const FLandscapeCDLODSelectParams& Params, int32 Level, int32 NX, int32 NY, uint32 Mask, uint32 PlaneMask, TArray<FLandscapeCDLODNode>& OutNodes) const
{
	const int32 NodeQuads = GetNodeQuads(Level);
	const int32 QuadrantQuads = Params.GridQuads << Level;
	for (int32 i = 0; i < 4; ++i)
	{
		if (!(Mask & (1u << i)))
		{
			continue;
		}
		const int32 OX = NX * NodeQuads + (i & 1) * QuadrantQuads;
		const int32 OY = NY * NodeQuads + (i >> 1) * QuadrantQuads;
		if (OX >= SizeX - 1 || OY >= SizeY - 1)
		{
			continue;
		}

		if (Level > 0)
		{
			const int32 ChildNX = NX * 2 + (i & 1);
			const int32 ChildNY = NY * 2 + (i >> 1);
			const uint8 ChildOccupancy = GetOccupancy(Level - 1, ChildNX, ChildNY);
			if (ChildOccupancy == 0)
			{
				continue; // 이 사분면은 통째로 비었다
			}
			if (ChildOccupancy == 1)
			{
				// 일부만 있으면 이 레벨 크기로 그리면 빈 칸까지 덮는다 → 한 단계 작게 나눠서 있는 칸만 그린다
				AddQuadrants(Params, Level - 1, ChildNX, ChildNY, 0xF, PlaneMask, OutNodes);
				continue;
			}
		}

		if (Params.Frustum && PlaneMask != 0)
		{
			FBox Local;
			if (Level > 0)
			{
				if (!GetNodeBox(Level - 1, NX * 2 + (i & 1), NY * 2 + (i >> 1), Local))
				{
					continue;
				}
			}
			else
			{
				GetNodeBox(0, NX, NY, Local);
				Local.Min.X = static_cast<float>(OX);
				Local.Min.Y = static_cast<float>(OY);
				Local.Max.X = std::min(Local.Max.X, static_cast<float>(OX + QuadrantQuads));
				Local.Max.Y = std::min(Local.Max.Y, static_cast<float>(OY + QuadrantQuads));
			}

			uint32 QuadrantMask = PlaneMask; // 쿼드런트마다 따로 줄어들어야 한다
			if (ClassifyBoxInFrustum(Local.GetWorldAABB(Params.LocalToWorld), *Params.Frustum, QuadrantMask) == EFrustumTest::Outside)
			{
				continue;
			}
		}

		OutNodes.Add({ static_cast<uint16>(OX), static_cast<uint16>(OY), static_cast<uint16>(Level), 0 });
	}
}
