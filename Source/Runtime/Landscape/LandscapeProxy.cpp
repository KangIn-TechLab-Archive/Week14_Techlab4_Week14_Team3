#include "EnginePCH.h"
#include "LandscapeProxy.h"

#include "LandscapeCDLODComponent.h"
#include "LandscapeCDLODQuadTree.h"
#include "LandscapeComponent.h"
#include "LandscapeDataAccess.h"
#include "LandscapeHeightfieldCollisionComponent.h"
#include "LandscapeInfo.h"
#include "LandscapeLayerInfoObject.h"
#include "LandscapeRender.h"
#include "Render/Texture2D.h"
#include "Render/RenderCommand.h"
#include "Collision/Ray.h"
#include "Engine/PrimitiveSceneProxy.h"
#include "Engine/Scene.h"
#include <algorithm>
#include <cmath>

namespace
{
	// Sculpt: Amount 1당 올리는 로컬 높이(쿼드 단위). Strength 0.3이면 초당 약 0.3 × 4 × 8 ≈ 10쿼드
	constexpr float SculptHeightPerAmount = 8.0f;
	// Smooth/Flatten: Amount 1당 목표 쪽으로 옮기는 비율
	constexpr float BlendRatePerAmount = 2.0f;

	// 브러시 감쇠 (UE FLandscapeBrushCircle_*). Dist <= Inner면 1, Radius에서 0
	float LandscapeBrushFalloff(ELandscapeFalloffType Type, float Dist, float Inner, float Radius)
	{
		if (Dist >= Radius)
		{
			return 0.0f;
		}
		if (Dist <= Inner || Radius <= Inner)
		{
			return 1.0f;
		}
		const float Y = std::clamp((Dist - Inner) / (Radius - Inner), 0.0f, 1.0f); // 안쪽 원 0 → 바깥 원 1
		switch (Type)
		{
		case ELandscapeFalloffType::Linear:    return 1.0f - Y;
		case ELandscapeFalloffType::Spherical: return std::sqrt(1.0f - Y * Y);
		case ELandscapeFalloffType::Tip:       return 1.0f - std::sqrt(1.0f - (1.0f - Y) * (1.0f - Y));
		case ELandscapeFalloffType::Smooth:
		default:
		{
			const float L = 1.0f - Y;
			return L * L * (3.0f - 2.0f * L);
		}
		}
	}

	// 가중치(0~255)를 Goal 쪽으로 Rate만큼. 0~255는 눈금이 거칠어서 반올림하면 0이 되는 작은 이동은 최소 1칸 움직인다 (안 하면 Smooth가 중간에 멈춘다)
	int32 MoveWeightToward(int32 Old, float Goal, float Rate)
	{
		const float Move = (Goal - static_cast<float>(Old)) * std::clamp(Rate, 0.0f, 1.0f);
		int32 Step = static_cast<int32>(std::lround(Move));
		if (Step == 0 && std::abs(Move) >= 0.25f)
		{
			Step = Move > 0.0f ? 1 : -1;
		}
		return std::clamp(Old + Step, 0, 255);
	}

	// UE 웨이트 페인트 규칙: 한 레이어를 NewWeight로 바꾸면, 다른 가중치 레이어들은 비율을 유지한 채 남은 몫(255 - NewWeight)으로 줄거나 는다.
	// bNoWeightBlend 레이어는 그 레이어만 바뀐다. 다른 가중치 레이어가 하나도 없으면(합 0) 그대로 둔다 (지우면 합이 255보다 작아질 수 있다, UE와 같음)
	void SetVertexWeight(TArray<FLandscapeComponentLayerWeights>& Layers, int32 TargetIndex, int32 Vertex, int32 NewWeight)
	{
		FLandscapeComponentLayerWeights& Target = Layers[TargetIndex];
		NewWeight = std::clamp(NewWeight, 0, 255);
		Target.Weights[Vertex] = static_cast<uint8>(NewWeight);
		if (!Target.LayerInfo || Target.LayerInfo->bNoWeightBlend)
		{
			return;
		}

		auto IsBlendedOther = [&](int32 i)
		{
			const FLandscapeComponentLayerWeights& L = Layers[i];
			return i != TargetIndex && L.LayerInfo && !L.LayerInfo->bNoWeightBlend && L.Weights.IsValidIndex(Vertex);
		};

		int32 OtherSum = 0;
		for (int32 i = 0; i < Layers.Num(); ++i)
		{
			if (IsBlendedOther(i))
			{
				OtherSum += Layers[i].Weights[Vertex];
			}
		}
		if (OtherSum <= 0)
		{
			return;
		}

		// 반올림 오차는 마지막 레이어가 흡수해서 합이 정확히 255가 되게 한다
		const int32 Remaining = 255 - NewWeight;
		int32 Assigned = 0;
		int32 LastIndex = -1;
		for (int32 i = 0; i < Layers.Num(); ++i)
		{
			if (!IsBlendedOther(i) || Layers[i].Weights[Vertex] == 0)
			{
				continue;
			}
			const int32 Scaled = (Layers[i].Weights[Vertex] * Remaining + OtherSum / 2) / OtherSum;
			Layers[i].Weights[Vertex] = static_cast<uint8>(Scaled);
			Assigned += Scaled;
			LastIndex = i;
		}
		if (LastIndex >= 0)
		{
			Layers[LastIndex].Weights[Vertex] = static_cast<uint8>(std::clamp(Layers[LastIndex].Weights[Vertex] + (Remaining - Assigned), 0, 255));
		}
	}

	// UE 페인트 규칙: bNoWeightBlend가 아닌 레이어들의 합을 정점마다 255로 맞춘다 (셰이더는 정규화하지 않는다)
	// 반올림 오차는 마지막 레이어가 흡수해서 합이 정확히 255가 되게 한다 (예: 1,1,2 → 64,64,127)
	void NormalizeLayerWeights(TArray<FLandscapeComponentLayerWeights>& Layers)
	{
		if (Layers.IsEmpty())
		{
			return;
		}
		auto IsBlended = [](const FLandscapeComponentLayerWeights& Layer, int32 Vertex)
			{
				return Layer.LayerInfo && !Layer.LayerInfo->bNoWeightBlend && Layer.Weights.IsValidIndex(Vertex);
			};
		const int32 NumVerts = Layers[0].Weights.Num();
		for (int32 i = 0; i < NumVerts; ++i)
		{
			int32 Sum = 0;
			for (const FLandscapeComponentLayerWeights& Layer : Layers)
			{
				if (IsBlended(Layer, i))
				{
					Sum += Layer.Weights[i];
				}
			}
			if (Sum == 0 || Sum == 255)
			{
				continue;
			}
			int32 Assigned = 0;
			int32 LastIndex = -1;
			for (int32 L = 0; L < Layers.Num(); ++L)
			{
				FLandscapeComponentLayerWeights& Layer = Layers[L];
				if (!IsBlended(Layer, i) || Layer.Weights[i] == 0)
				{
					continue;
				}
				const int32 Scaled = std::min((Layer.Weights[i] * 255 + Sum / 2) / Sum, 255);
				Layer.Weights[i] = static_cast<uint8>(Scaled);
				Assigned += Scaled;
				LastIndex = L;
			}
			if (LastIndex >= 0)
			{
				Layers[LastIndex].Weights[i] = static_cast<uint8>(std::clamp(Layers[LastIndex].Weights[i] + (255 - Assigned), 0, 255));
			}
		}
	}

	// 웨이트맵 채널을 받을 레이어인가 (ULandscapeComponent::RebuildWeightmapTextures와 같은 규칙: 전부 0이면 채널을 받지 않는다)
	bool IsLayerPainted(const FLandscapeComponentLayerWeights& Layer, int32 NumVerts)
	{
		return Layer.LayerInfo && Layer.Weights.Num() == NumVerts &&
			std::any_of(Layer.Weights.begin(), Layer.Weights.end(), [](uint8 W) { return W != 0; });
	}

	// 컴포넌트 가중치 → CDLOD 웨이트맵 채널. Dest[t]는 텍스처 t의 RGBA 버퍼(행 폭 DestWidth)이고, (OffsetX, OffsetY)부터 정점 Size²개를 쓴다.
	// 할당에 없는 레이어는 건너뛰고, 이 컴포넌트에 없는 레이어 채널은 버퍼에 있던 값(0)이 남는다
	void WriteComponentWeights(const ULandscapeComponent& Component, const TArray<FWeightmapLayerAllocationInfo>& Allocations,
		std::vector<uint8> (&Dest)[LandscapeMaxWeightmaps], int32 DestWidth, int32 OffsetX, int32 OffsetY)
	{
		const int32 Size = Component.ComponentSizeQuads + 1;
		for (const FLandscapeComponentLayerWeights& Layer : Component.LayerWeights)
		{
			if (!Layer.LayerInfo || Layer.Weights.Num() != Size * Size)
			{
				continue;
			}
			const auto It = std::find_if(Allocations.begin(), Allocations.end(),
				[&Layer](const FWeightmapLayerAllocationInfo& Allocation) { return Allocation.LayerInfo == Layer.LayerInfo; });
			if (It == Allocations.end())
			{
				continue;
			}
			std::vector<uint8>& Pixels = Dest[It->WeightmapTextureIndex];
			for (int32 Y = 0; Y < Size; ++Y)
			{
				for (int32 X = 0; X < Size; ++X)
				{
					const size_t Texel = static_cast<size_t>(OffsetY + Y) * DestWidth + (OffsetX + X);
					Pixels[Texel * 4 + It->WeightmapTextureChannel] = Layer.Weights[Y * Size + X];
				}
			}
		}
	}
}

ALandscapeProxy::ALandscapeProxy()
{
	BodyInstance.SetCollisionProfile(ECollisionProfile::BlockAll);
}

ALandscapeProxy::~ALandscapeProxy()
{
	ReleaseDerivedData();
}

ULandscapeInfo* ALandscapeProxy::CreateLandscapeInfo()
{
	if (LandscapeInfo)
	{
		return LandscapeInfo;
	}

	LandscapeInfo = NewObject<ULandscapeInfo>(this);
	LandscapeInfo->LandscapeActor = GetLandscapeActor();
	LandscapeInfo->ComponentSizeQuads = ComponentSizeQuads;
	return LandscapeInfo;
}

TOptional<float> ALandscapeProxy::GetHeightAtLocation(const FVector& WorldLocation) const
{
	if (!LandscapeInfo || !GetRootComponent() || ComponentSizeQuads <= 0) return {};

	// 먼저 원점을 빼면 회전한 조각 경계에서 역행렬의 평행이동 항을 더할 때 생기는 상쇄 오차를 줄인다.
	const auto ToLocalPosition = [&WorldLocation](const USceneComponent& Component)
	{
		const FVector Delta = WorldLocation - Component.GetWorldLocation();
		return Component.GetWorldMatrix().Inverse().TransformVector(Delta);
	};
	const FVector Local = ToLocalPosition(*GetRootComponent());
	const double KeyX = std::floor(static_cast<double>(Local.X) / ComponentSizeQuads);
	const double KeyY = std::floor(static_cast<double>(Local.Y) / ComponentSizeQuads);
	if (!(KeyX >= INT32_MIN && KeyX <= INT32_MAX && KeyY >= INT32_MIN && KeyY <= INT32_MAX)) return {};

	const FIntPoint Key(static_cast<int32>(KeyX), static_cast<int32>(KeyY));
	// 경계(로컬 X/Y가 CSQ의 배수)에서 오른쪽/위 컴포넌트가 없으면 왼쪽/아래 컴포넌트의 마지막 열에서 읽는다 (GetVertexHeight와 같은 규칙)
	const ULandscapeHeightfieldCollisionComponent* Component = nullptr;
	constexpr float BoundaryEpsilon = 1e-3f;
	const float CSQ = static_cast<float>(ComponentSizeQuads);
	for (int32 DY = 0; DY <= 1 && !Component; ++DY)
	{
		for (int32 DX = 0; DX <= 1 && !Component; ++DX)
		{
			const auto* Candidate = LandscapeInfo->XYtoCollisionComponentMap.FindRef({ Key.X - DX, Key.Y - DY });
			if (!Candidate)
			{
				continue;
			}
			const float LX = Local.X - static_cast<float>(Candidate->SectionBaseX);
			const float LY = Local.Y - static_cast<float>(Candidate->SectionBaseY);
			if (LX >= -BoundaryEpsilon && LY >= -BoundaryEpsilon && LX <= CSQ + BoundaryEpsilon && LY <= CSQ + BoundaryEpsilon)
			{
				Component = Candidate;
			}
		}
	}
	if (!Component) return {};

	const FVector ComponentLocal = ToLocalPosition(*Component);
	const TOptional<float> Height = Component->GetHeight(ComponentLocal.X, ComponentLocal.Y);
	if (!Height) return {};

	const FVector Offset = Component->GetWorldRotation().Quaternion().RotateVector(FVector(0, 0, *Height));
	return Component->GetWorldLocation().Z + Offset.Z;
}

void ALandscapeProxy::Import(int32 MinX, int32 MinY, int32 MaxX, int32 MaxY, const TArray<uint16>& HeightData, const TArray<FIntPoint>* OnlyComponentKeys)
{
	assert(MinX % ComponentSizeQuads == 0 && MinY % ComponentSizeQuads == 0 && MaxX % ComponentSizeQuads == 0 && MaxY % ComponentSizeQuads == 0);
	assert(MinX < MaxX && MinY < MaxY);
	assert((MaxX - MinX + 1) * (MaxY - MinY + 1) == HeightData.Num());


	ClearLandscapeComponents();

	const int32 Stride = MaxX - MinX + 1;
	for (int32 x = MinX; x < MaxX; x += ComponentSizeQuads)
	{
		for (int32 y = MinY; y < MaxY; y += ComponentSizeQuads)
		{
			if (OnlyComponentKeys && !OnlyComponentKeys->Contains(FIntPoint{ (x - MinX) / ComponentSizeQuads, (y - MinY) / ComponentSizeQuads }))
			{
				continue; // .r16meta에 없는 칸: 원래 비어 있던 자리
			}

			const FVector Offset{ static_cast<float>(x) , static_cast<float>(y), 0.0f };

			auto* RenderComponent = Cast<ULandscapeComponent>(AddComponent(ULandscapeComponent::StaticClass(), std::format("LandscapeComponent_{}_{}", x / ComponentSizeQuads, y / ComponentSizeQuads)));
			RenderComponent->SectionBaseX = x;
			RenderComponent->SectionBaseY = y;
			RenderComponent->ComponentSizeQuads = ComponentSizeQuads;
			RenderComponent->SetRelativeLocation(Offset);

			// 높이 원본은 렌더 컴포넌트가 갖는다
			const int32 Size = ComponentSizeQuads + 1;
			RenderComponent->HeightData.SetNum(Size * Size);
			for (int32 i = 0; i < Size; ++i)
			{
				for (int32 j = 0; j < Size; ++j)
				{
					RenderComponent->HeightData[i * Size + j] = HeightData[(y - MinY + i) * Stride + (x - MinX + j)];
				}
			}

			// 충돌 컴포넌트는 껍데기만 만든다. CollisionHeightData는 BuildDerivedData에서 원본을 복사해 채운다
			auto* CollisionComponent = Cast<ULandscapeHeightfieldCollisionComponent>(AddComponent(ULandscapeHeightfieldCollisionComponent::StaticClass(), std::format("LandscapeHeightfieldCollisionComponent_{}_{}", x / ComponentSizeQuads, y / ComponentSizeQuads)));
			CollisionComponent->SectionBaseX = x;
			CollisionComponent->SectionBaseY = y;
			CollisionComponent->CollisionSizeQuads = ComponentSizeQuads;
			CollisionComponent->SetRelativeLocation(Offset);
		}
	}
	EnsureCDLODComponent();

	UnregisterAllComponents();
	RebuildComponentReferences();
	bBakeSplatPending = true; // 새 지형: 레이어가 있으면 Auto/PNG로 첫 가중치를 굽는다
	RegisterAllComponents();
}

void ALandscapeProxy::ReleaseDerivedData()
{
	delete HeightmapTexture;
	HeightmapTexture = nullptr;

	delete NormalMapTexture;
	NormalMapTexture = nullptr;
	delete CDLODHoleMaskTexture;
	CDLODHoleMaskTexture = nullptr;

	for (UTexture2D* Texture : CDLODWeightmapTextures)
	{
		delete Texture;
	}
	CDLODWeightmapTextures.Empty();
	CDLODWeightmapAllocations.Empty();
	++CDLODWeightmapRevision;

	HeightmapOrigin = FIntPoint{ 0, 0 };
	HeightmapSize = FIntPoint{ 0, 0 };
	HeightmapData.Empty();
	CDLODTree.reset();
}

void ALandscapeProxy::Serialize(FStructuredArchive::FRecord Record)
{
	FArchive& Ar = Record.GetUnderlyingArchive();
	const bool bLoadingFromFile = Ar.IsLoading() && !Ar.HasAnyPortFlags(EPropertyPortFlags::PPF_Duplicate);

	if (bLoadingFromFile)
	{
		DestroyLandscapeInfo();
	}

	Super::Serialize(Record);

	if (bLoadingFromFile)
	{
		EnsureCDLODComponent();
		UnregisterAllComponents();
		RebuildComponentReferences();
		// Only pre-weightmap scenes auto-bake. An explicitly empty array is painted data.
		bBakeSplatPending = std::all_of(LandscapeComponents.begin(), LandscapeComponents.end(),
			[](const ULandscapeComponent* Component) { return !Component || !Component->HasSerializedLayerWeights(); });
		if (!IsComponentRegistrationDeferred())
			RegisterAllComponents();
		RegisterAllComponents();
	}
}

void ALandscapeProxy::RegisterAllComponents()
{
	CreateLandscapeInfo();
	BuildDerivedData();
	Super::RegisterAllComponents();
}

void ALandscapeProxy::UnregisterAllComponents()
{
	Super::UnregisterAllComponents();
	ReleaseDerivedData();
	DestroyLandscapeInfo();
}

void ALandscapeProxy::PostEditChangeProperty(const FProperty& Property)
{
	Super::PostEditChangeProperty(Property);
	if (Property.Name == "BodyInstance")
	{
		for (auto* Collision : CollisionComponents)
		{
			if (Collision) Collision->RecreatePhysicsState();
		}
	}

	// 셰이더 입력만 바뀌는 속성: 프록시를 다시 만들지 않고 UpdateRenderState만 다시 탄다
	static const char* RenderOnlyProperties[] = {
		"bDebugLODColor", "bDebugSplat",
		"LayerTileSize",
		"LayerMappingRotation", "LayerMappingPanU", "LayerMappingPanV" };
	for (const char* Name : RenderOnlyProperties)
	{
		if (Property.Name == Name)
		{
			for (ULandscapeComponent* Component : LandscapeComponents)
			{
				if (Component)
				{
					Component->MarkRenderStateDirty();
				}
			}
			if (CDLODComponent)
			{
				CDLODComponent->MarkRenderStateDirty();
			}
			break;
		}
	}
	// 머티리얼·LOD 설정은 씬 프록시가 생성자에서 한 번 잡는다 → 프록시를 다시 만들어야 새 값으로 그린다
	const FString& Name = Property.Name;
	if (Name == "LODMethod" ||
		Name == "LOD0ScreenSize" ||
		Name == "LOD0DistributionSetting" ||
		Name == "LODDistributionSetting" ||
		Name == "CDLODLOD0Range" ||
		Name == "CDLODMorphStartRatio" ||
		Name == "bCDLODDebugLevelColor" ||
		Name == "LandscapeMaterial")
	{
		RecreateLandscapeRenderState();
	}
	// Splat* 속성은 굽기 설정일 뿐이다. 바꿔도 칠해 둔 가중치는 그대로고, Bake 버튼을 눌러야 반영된다 (UE와 같음)
}

void ALandscapeProxy::SetSplatMap(const FString& AssetPath)
{
	SplatMapPath = AssetPath;
	SplatSource = AssetPath.empty() ? ELandscapeSplatSource::Auto : ELandscapeSplatSource::Texture;
}

void ALandscapeProxy::DestroyLandscapeInfo()
{
	delete LandscapeInfo;
	LandscapeInfo = nullptr;
}

void ALandscapeProxy::RebuildComponentReferences()
{
	LandscapeComponents.Empty();
	CollisionComponents.Empty();
	CDLODComponent = nullptr;

	TMap<FIntPoint, ULandscapeComponent*> RenderComponents;
	for (auto* Component : GetComponents())
	{
		if (auto* CDLOD = Cast<ULandscapeCDLODComponent>(Component))
		{
			CDLODComponent = CDLOD;
		}
		else if (auto* LandscapeComponent = Cast<ULandscapeComponent>(Component))
		{
			LandscapeComponents.Add(LandscapeComponent);
			RenderComponents.Add(LandscapeComponent->GetSectionBase(), LandscapeComponent);
		}
		else if (auto* CollisionComponent = Cast<ULandscapeHeightfieldCollisionComponent>(Component))
		{
			CollisionComponents.Add(CollisionComponent);
		}
	}

	for (auto* Collision : CollisionComponents)
	{
		ULandscapeComponent* Render = RenderComponents.FindRef({ Collision->SectionBaseX, Collision->SectionBaseY });
		Collision->SetRenderComponent(Render);
		if (Render)
		{
			Render->SetCollisionComponent(Collision);
		}
	}
}

void ALandscapeProxy::BuildDerivedData()
{
	// 1) 마이그레이션: 높이 원본이 없는 옛 씬 → 저장돼 있던 CollisionHeightData에서 원본을 채운다
	int32 NumMigrated = 0;
	for (ULandscapeComponent* Render : LandscapeComponents)
	{
		if (!Render || Render->HasValidHeightData())
		{
			continue;
		}
		const ULandscapeHeightfieldCollisionComponent* Collision = Render->GetCollisionComponent();
		if (Collision && Collision->CollisionSizeQuads == Render->ComponentSizeQuads
			&& Collision->CollisionHeightData.Num() == Render->GetNumVerts())
		{
			Render->HeightData = Collision->CollisionHeightData;
			++NumMigrated;
		}
	}
	if (NumMigrated > 0)
	{
		KRS_LOG(Info, "[Landscape] Migrated height data from collision: {} components (save the scene to keep it)", NumMigrated);
	}

	// 2) 원본 → 충돌 사본·박스. 원본이 있는 컴포넌트만 이후 단계에 참여한다
	bool bNeedsHeightmap = false;
	bool bNeedsWeightmap = false;
	FIntPoint GridMin{ INT32_MAX, INT32_MAX };
	FIntPoint GridMax{ INT32_MIN, INT32_MIN };
	for (ULandscapeComponent* Render : LandscapeComponents)
	{
		if (!Render || !Render->HasValidHeightData())
		{
			continue;
		}
		Render->UpdateCollisionHeightData();
		Render->UpdateCachedLocalBox();

		GridMin.X = FMath::Min(GridMin.X, Render->SectionBaseX);
		GridMin.Y = FMath::Min(GridMin.Y, Render->SectionBaseY);
		GridMax.X = FMath::Max(GridMax.X, Render->SectionBaseX + Render->ComponentSizeQuads);
		GridMax.Y = FMath::Max(GridMax.Y, Render->SectionBaseY + Render->ComponentSizeQuads);

		bNeedsWeightmap |= (!Render->HasWeightmaps() && Render->LayerWeights.IsEmpty());
	}
	// 하이트맵은 랜드스케이프 전체에 하나 (UnregisterAllComponents에서 ReleaseDerivedData로 비운다)
	bNeedsHeightmap = GridMin.X <= GridMax.X && GridMin.Y <= GridMax.Y && !HeightmapTexture;
	// 굽기를 요청했을 때만 Auto/PNG로 가중치를 만든다. 그 밖에는 저장된(칠한) 가중치가 원본이다
	const bool bBakeNow = bBakeSplatPending;
	bBakeSplatPending = false;
	bNeedsWeightmap = bNeedsWeightmap && bBakeNow;

	// 3) 하이트맵 텍스처·Auto Splat용 전체 그리드: 원본에서 모은다
	const bool bNeedsGrid = bNeedsHeightmap || bNeedsWeightmap;
	TArray<uint16> GridHeights;
	const int32 GridSizeX = bNeedsGrid ? GridMax.X - GridMin.X + 1 : 0;
	const int32 GridSizeY = bNeedsGrid ? GridMax.Y - GridMin.Y + 1 : 0;
	if (bNeedsGrid)
	{
		GridHeights.SetNum(GridSizeX * GridSizeY);
		std::ranges::fill(GridHeights, static_cast<uint16>(LandscapeDataAccess::MidValue));

		for (const ULandscapeComponent* Render : LandscapeComponents)
		{
			if (!Render || !Render->HasValidHeightData())
			{
				continue;
			}
			const int32 Vertices = Render->ComponentSizeQuads + 1;
			const int32 OffsetX = Render->SectionBaseX - GridMin.X;
			const int32 OffsetY = Render->SectionBaseY - GridMin.Y;
			for (int32 Y = 0; Y < Vertices; ++Y)
			{
				for (int32 X = 0; X < Vertices; ++X)
				{
					GridHeights[(OffsetY + Y) * GridSizeX + (OffsetX + X)] = Render->HeightData[Y * Vertices + X];
				}
			}
		}
	}

	TArray<uint8> GridWeights;
	const bool bHasTargetLayers = std::any_of(TargetLayers.begin(), TargetLayers.end(), [](const ULandscapeLayerInfoObject* Info) { return Info != nullptr; });
	if (bNeedsWeightmap && bHasTargetLayers && !GridHeights.IsEmpty())
	{
		bool bLoaded = false;
		if (SplatSource == ELandscapeSplatSource::Texture)
		{
			FString Error;
			bLoaded = LandscapeRender::LoadSplatWeightsFromImage(SplatMapPath, GridSizeX, GridSizeY, GridWeights, Error);
			if (!bLoaded)
			{
				KRS_LOG(Warning, "[Landscape] {} -> falling back to Auto", Error);
			}
		}
		if(!bLoaded)
		{
			LandscapeRender::FSplatAutoSettings Settings;
			Settings.HeightLow = SplatHeightLow;
			Settings.HeightHigh = SplatHeightHigh;
			Settings.BlendWidth = SplatBlendWidth;
			Settings.SlopeStartDeg = SplatSlopeStart;
			Settings.SlopeFullDeg = SplatSlopeFull;
			LandscapeRender::BuildAutoSplatWeights(GridHeights, GridSizeX, GridSizeY, Settings, GridWeights);
		}
	}
	
	int32 NumReusedComponents = 0;

	for (auto* Render : LandscapeComponents)
	{
		if (!Render || !Render->HasValidHeightData())
		{
			continue;
		}

		if (!Render->HasWeightmaps())
		{
			if (!Render->LayerWeights.IsEmpty())
			{
				// 씬에서 읽은 가중치: Auto/PNG로 다시 만들지 않는다
				++NumReusedComponents;
			}
			else if (!GridWeights.IsEmpty())
			{
				// Auto/PNG의 R,G,B,A 채널 → TargetLayers[0..3]의 레이어별 CPU 가중치 → 정규화
				const int32 Size = Render->ComponentSizeQuads + 1;
				for (int32 Channel = 0; Channel < 4 && Channel < TargetLayers.Num(); ++Channel)
				{
					if (!TargetLayers[Channel])
					{
						continue;
					}
					FLandscapeComponentLayerWeights& Layer = Render->LayerWeights.AddDefaulted_GetRef();
					Layer.LayerInfo = TargetLayers[Channel];
					LandscapeRender::ExtractSectionChannel(GridWeights, GridSizeX, GridSizeY,
						Render->SectionBaseX - GridMin.X, Render->SectionBaseY - GridMin.Y, Size, Channel, Layer.Weights);
				}
				NormalizeLayerWeights(Render->LayerWeights);
			}
			Render->RebuildWeightmapTextures();
		}
	}

	if (NumReusedComponents > 0)
	{
		KRS_LOG(Info, "[Landscape] Reused saved layer weights: {} components", NumReusedComponents);
	}

	if (bNeedsHeightmap)
	{
		HeightmapOrigin = GridMin;
		HeightmapSize = FIntPoint{ GridSizeX, GridSizeY };
		HeightmapData = GridHeights;
		HeightmapTexture = LandscapeRender::CreateHeightmapTexture(GridHeights, GridSizeX, GridSizeY);
		NormalMapTexture = LandscapeRender::CreateNormalMapTexture(GridHeights, GridSizeX, GridSizeY);

		auto Tree = std::make_shared<FLandscapeCDLODQuadTree>();
		TArray<uint8> Occupancy;
		BuildCDLODLeafOccupancy(Occupancy); // HeightmapOrigin/Size를 위에서 정한 뒤라야 한다
		Tree->Build(GridHeights, GridSizeX, GridSizeY, ComponentSizeQuads, &Occupancy);
		CDLODTree = Tree;

		const int32 LeavesX = (GridSizeX - 1 + ComponentSizeQuads - 1) / ComponentSizeQuads;
		const int32 LeavesY = (GridSizeY - 1 + ComponentSizeQuads - 1) / ComponentSizeQuads;
		if (Occupancy.Num() == LeavesX * LeavesY)
		{
			std::vector<uint8> HolePixels(Occupancy.Num());
			for (int32 i = 0; i < Occupancy.Num(); ++i)
			{
				HolePixels[i] = Occupancy[i] ? 0 : 255;
			}
			CDLODHoleMaskTexture = UTexture2D::CreateDynamicTexture(static_cast<uint32>(LeavesX), static_cast<uint32>(LeavesY),
				ETextureFormat::R8_UNorm, HolePixels.data());
		}
	}

	// 컴포넌트 웨이트맵을 다 만든 뒤 (LayerWeights가 확정된 뒤) 전체 웨이트맵을 모은다
	RebuildCDLODWeightmaps();
	UpdateCDLODBounds();
}

void ALandscapeProxy::RebuildWeightmaps()
{
	UnregisterAllComponents();
	for (ULandscapeComponent* Component : LandscapeComponents)
	{
		if (Component)
		{
			Component->ReleaseWeightmaps();
		}
	}
	RegisterAllComponents();
}

void ALandscapeProxy::BakeSplatToWeightmaps()
{
	UnregisterAllComponents();
	for (ULandscapeComponent* Component : LandscapeComponents)
	{
		if (Component)
		{
			Component->ReleaseWeightmaps();
			Component->LayerWeights.Empty();
		}
	}
	bBakeSplatPending = true;
	RegisterAllComponents();
}

void ALandscapeProxy::FillLayer(ULandscapeLayerInfoObject* Layer)
{
	if (!Layer)
	{
		return;
	}
	for (ULandscapeComponent* Component : LandscapeComponents)
	{
		if (!Component)
		{
			continue;
		}
		const int32 TargetIndex = Component->FindOrAddLayerWeightsIndex(Layer);
		for (int32 i = 0; i < Component->LayerWeights.Num(); ++i)
		{
			FLandscapeComponentLayerWeights& Other = Component->LayerWeights[i];
			if (i == TargetIndex)
			{
				std::fill(Other.Weights.begin(), Other.Weights.end(), static_cast<uint8>(255));
			}
			else if (!Layer->bNoWeightBlend && Other.LayerInfo && !Other.LayerInfo->bNoWeightBlend)
			{
				std::fill(Other.Weights.begin(), Other.Weights.end(), static_cast<uint8>(0));
			}
		}
		Component->UpdateWeightmapsFromLayerWeights();
	}
	KRS_LOG(Info, "[Landscape] Filled layer '{}'", Layer->LayerName);
}

void ALandscapeProxy::ReplaceLayerInfo(ULandscapeLayerInfoObject* From, ULandscapeLayerInfoObject* To)
{
	if (!From || From == To)
	{
		return;
	}
	for (ULandscapeComponent* Component : LandscapeComponents)
	{
		if (!Component)
		{
			continue;
		}
		bool bChanged = false;
		for (int32 i = Component->LayerWeights.Num() - 1; i >= 0; --i)
		{
			if (Component->LayerWeights[i].LayerInfo != From)
			{
				continue;
			}
			if (To)
			{
				Component->LayerWeights[i].LayerInfo = To;
			}
			else
			{
				Component->LayerWeights.RemoveAt(i);
			}
			bChanged = true;
		}
		if (bChanged)
		{
			Component->UpdateWeightmapsFromLayerWeights();
		}
	}
	RebuildCDLODWeightmaps();
}

bool ALandscapeProxy::ImportLayerWeightmap(ULandscapeLayerInfoObject* Layer, const FString& ImagePath, FString& OutError)
{
	if (!Layer)
	{
		OutError = "No layer";
		return false;
	}

	FIntPoint GridMin{ INT32_MAX, INT32_MAX };
	FIntPoint GridMax{ INT32_MIN, INT32_MIN };
	for (const ULandscapeComponent* Component : LandscapeComponents)
	{
		if (!Component)
		{
			continue;
		}
		GridMin.X = FMath::Min(GridMin.X, Component->SectionBaseX);
		GridMin.Y = FMath::Min(GridMin.Y, Component->SectionBaseY);
		GridMax.X = FMath::Max(GridMax.X, Component->SectionBaseX + Component->ComponentSizeQuads);
		GridMax.Y = FMath::Max(GridMax.Y, Component->SectionBaseY + Component->ComponentSizeQuads);
	}
	if (GridMin.X > GridMax.X)
	{
		OutError = "Landscape has no components";
		return false;
	}

	const int32 SizeX = GridMax.X - GridMin.X + 1;
	const int32 SizeY = GridMax.Y - GridMin.Y + 1;
	TArray<uint8> Grid;
	if (!LandscapeRender::LoadLayerWeightsFromImage(ImagePath, SizeX, SizeY, Grid, OutError))
	{
		return false;
	}

	for (ULandscapeComponent* Component : LandscapeComponents)
	{
		if (!Component)
		{
			continue;
		}
		const int32 Size = Component->ComponentSizeQuads + 1;
		const int32 TargetIndex = Component->FindOrAddLayerWeightsIndex(Layer);
		const int32 OffsetX = Component->SectionBaseX - GridMin.X;
		const int32 OffsetY = Component->SectionBaseY - GridMin.Y;
		for (int32 Y = 0; Y < Size; ++Y)
		{
			for (int32 X = 0; X < Size; ++X)
			{
				SetVertexWeight(Component->LayerWeights, TargetIndex, Y * Size + X, Grid[(OffsetY + Y) * SizeX + (OffsetX + X)]);
			}
		}
		Component->UpdateWeightmapsFromLayerWeights();
	}
	KRS_LOG(Info, "[Landscape] Imported layer '{}' from {}", Layer->LayerName, ImagePath);
	return true;
}

bool ALandscapeProxy::GetLocalHeightAt(float LocalX, float LocalY, float& OutZ) const
{
	if (!LandscapeInfo || ComponentSizeQuads <= 0)
	{
		return false;
	}
	const int32 CSQ = ComponentSizeQuads;
	const FIntPoint Key{ FMath::FloorToInt(LocalX / static_cast<float>(CSQ)), FMath::FloorToInt(LocalY / static_cast<float>(CSQ)) };
	// 오른쪽/위 끝 경계는 floor가 바깥 칸을 가리킨다 → 그 칸이 없으면 왼쪽/아래 칸의 마지막 열에서 읽는다
	constexpr float BoundaryEpsilon = 1e-3f;
	for (int32 DY = 0; DY <= 1; ++DY)
	{
		for (int32 DX = 0; DX <= 1; ++DX)
		{
			const ULandscapeHeightfieldCollisionComponent* Collision = LandscapeInfo->XYtoCollisionComponentMap.FindRef({ Key.X - DX, Key.Y - DY });
			if (!Collision || Collision->CollisionHeightData.IsEmpty())
			{
				continue;
			}
			const int32 Verts = Collision->CollisionSizeQuads + 1;
			const float RawX = LocalX - static_cast<float>(Collision->SectionBaseX);
			const float RawY = LocalY - static_cast<float>(Collision->SectionBaseY);
			if (RawX < -BoundaryEpsilon || RawY < -BoundaryEpsilon || RawX > Verts - 1 + BoundaryEpsilon || RawY > Verts - 1 + BoundaryEpsilon)
			{
				continue;
			}
			const float FX = std::clamp(RawX, 0.0f, static_cast<float>(Verts - 1));
			const float FY = std::clamp(RawY, 0.0f, static_cast<float>(Verts - 1));
			const int32 X0 = std::min(static_cast<int32>(FX), Verts - 2);
			const int32 Y0 = std::min(static_cast<int32>(FY), Verts - 2);
			const float TX = FX - static_cast<float>(X0);
			const float TY = FY - static_cast<float>(Y0);
			auto H = [&](int32 X, int32 Y) { return LandscapeDataAccess::GetLocalHeight(Collision->CollisionHeightData[Y * Verts + X]); };
			const float Top = H(X0, Y0) + (H(X0 + 1, Y0) - H(X0, Y0)) * TX;
			const float Bottom = H(X0, Y0 + 1) + (H(X0 + 1, Y0 + 1) - H(X0, Y0 + 1)) * TX;
			OutZ = Top + (Bottom - Top) * TY;
			return true;
		}
	}
	return false;
}

bool ALandscapeProxy::GetWorldHeightAt(float WorldX, float WorldY, float& OutWorldZ) const
{
	const USceneComponent* Root = GetRootComponent();
	if (!Root)
	{
		return false;
	}
	const FMatrix WorldMatrix = Root->GetWorldMatrix();
	const FVector Local = WorldMatrix.Inverse().TransformPosition(FVector(WorldX, WorldY, 0.0f));
	float LocalZ = 0.0f;
	if (!GetLocalHeightAt(Local.X, Local.Y, LocalZ))
	{
		return false;
	}
	OutWorldZ = WorldMatrix.TransformPosition(FVector(Local.X, Local.Y, LocalZ)).Z;
	return true;
}

bool ALandscapeProxy::RaycastLandscape(const FRay& WorldRay, FVector& OutWorldHit) const
{
	const USceneComponent* Root = GetRootComponent();
	if (!Root || LandscapeComponents.IsEmpty())
	{
		return false;
	}

	// 랜드스케이프 로컬 공간(1 = 쿼드 하나)으로 옮겨서 높이 배열 위를 걷는다
	const FMatrix WorldMatrix = Root->GetWorldMatrix();
	const FMatrix InvWorld = WorldMatrix.Inverse();
	const FVector Origin = InvWorld.TransformPosition(WorldRay.Origin);
	FVector Dir = InvWorld.TransformVector(WorldRay.Direction);
	const float DirLength = Dir.Length();
	if (DirLength <= 1e-6f)
	{
		return false;
	}
	Dir = Dir * (1.0f / DirLength);

	FVector BoundsMin{ FLT_MAX, FLT_MAX, FLT_MAX };
	FVector BoundsMax{ -FLT_MAX, -FLT_MAX, -FLT_MAX };
	for (const ULandscapeComponent* Component : LandscapeComponents)
	{
		if (!Component)
		{
			continue;
		}
		BoundsMin.X = FMath::Min(BoundsMin.X, static_cast<float>(Component->SectionBaseX));
		BoundsMin.Y = FMath::Min(BoundsMin.Y, static_cast<float>(Component->SectionBaseY));
		BoundsMin.Z = FMath::Min(BoundsMin.Z, Component->CachedLocalBox.Min.Z);
		BoundsMax.X = FMath::Max(BoundsMax.X, static_cast<float>(Component->SectionBaseX + Component->ComponentSizeQuads));
		BoundsMax.Y = FMath::Max(BoundsMax.Y, static_cast<float>(Component->SectionBaseY + Component->ComponentSizeQuads));
		BoundsMax.Z = FMath::Max(BoundsMax.Z, Component->CachedLocalBox.Max.Z);
	}

	// 경계 상자와 레이가 겹치는 구간 [T0, T1]
	float T0 = 0.0f;
	float T1 = FLT_MAX;
	const float O[3] = { Origin.X, Origin.Y, Origin.Z };
	const float D[3] = { Dir.X, Dir.Y, Dir.Z };
	const float Lo[3] = { BoundsMin.X, BoundsMin.Y, BoundsMin.Z - 0.01f };
	const float Hi[3] = { BoundsMax.X, BoundsMax.Y, BoundsMax.Z + 0.01f };
	for (int32 Axis = 0; Axis < 3; ++Axis)
	{
		if (std::fabs(D[Axis]) < 1e-8f)
		{
			if (O[Axis] < Lo[Axis] || O[Axis] > Hi[Axis])
			{
				return false;
			}
			continue;
		}
		float A = (Lo[Axis] - O[Axis]) / D[Axis];
		float B = (Hi[Axis] - O[Axis]) / D[Axis];
		if (A > B)
		{
			std::swap(A, B);
		}
		T0 = std::max(T0, A);
		T1 = std::min(T1, B);
		if (T0 > T1)
		{
			return false;
		}
	}

	// 반 쿼드 간격으로 걸으면서 "높이 위 → 아래"로 넘어가는 첫 구간을 찾고, 이분법으로 좁힌다
	auto Above = [&](float T, bool& bValid) -> float
	{
		const FVector P = Origin + Dir * T;
		float Z = 0.0f;
		bValid = GetLocalHeightAt(P.X, P.Y, Z);
		return P.Z - Z;
	};

	constexpr float Step = 0.5f;
	bool bPrevValid = false;
	float PrevT = T0;
	float PrevF = Above(T0, bPrevValid);
	if (bPrevValid && PrevF <= 0.0f)
	{
		OutWorldHit = WorldMatrix.TransformPosition(Origin + Dir * T0);
		return true;
	}
	for (float T = T0 + Step; T <= T1 + Step; T += Step)
	{
		const float CurT = std::min(T, T1);
		bool bValid = false;
		const float F = Above(CurT, bValid);
		if (bValid && bPrevValid && F <= 0.0f && PrevF > 0.0f)
		{
			float A = PrevT;
			float B = CurT;
			for (int32 Iter = 0; Iter < 10; ++Iter)
			{
				const float Mid = (A + B) * 0.5f;
				bool bMidValid = false;
				const float FM = Above(Mid, bMidValid);
				if (bMidValid && FM <= 0.0f)
				{
					B = Mid;
				}
				else
				{
					A = Mid;
				}
			}
			OutWorldHit = WorldMatrix.TransformPosition(Origin + Dir * B);
			return true;
		}
		bPrevValid = bValid;
		PrevF = F;
		PrevT = CurT;
		if (CurT >= T1)
		{
			break;
		}
	}
	return false;
}

void ALandscapeProxy::PaintLayer(ELandscapePaintTool Tool, ULandscapeLayerInfoObject* Layer, const FVector& WorldCenter, float WorldRadius,
	float Falloff, ELandscapeFalloffType FalloffType, float Amount, bool bErase, float TargetValue, const FVector& FlattenTargetWorld,
	const std::function<void(ULandscapeComponent*)>& OnBeforeModify)
{
	const USceneComponent* Root = GetRootComponent();
	FIntPoint ExtMin, ExtMax;
	if (!Layer || !Root || WorldRadius <= 0.0f || Amount <= 0.0f || !GetVertexExtent(ExtMin, ExtMax))
	{
		return;
	}

	const FMatrix WorldMatrix = Root->GetWorldMatrix();
	const FMatrix InvWorld = WorldMatrix.Inverse();
	const FVector Center = InvWorld.TransformPosition(WorldCenter);
	const float Scale = std::max(WorldMatrix.TransformVector(FVector(1.0f, 0.0f, 0.0f)).Length(), 1e-4f);
	const float Radius = WorldRadius / Scale;
	const float Inner = Radius * (1.0f - std::clamp(Falloff, 0.0f, 1.0f));
	const float MaxDelta = std::clamp(Amount, 0.0f, 1.0f) * 255.0f;
	const float BlendRate = Amount * BlendRatePerAmount;
	const bool bUseTarget = Tool == ELandscapePaintTool::Paint && TargetValue >= 0.0f;
	const float PaintTarget = std::clamp(TargetValue, 0.0f, 1.0f) * 255.0f;

	// Smooth: 고치기 전 가중치를 브러시 사각형 + 1칸으로 한 번 모은다.
	// 모든 컴포넌트가 같은 원본에서 평균을 내야 경계 정점이 컴포넌트마다 같은 값이 된다 (SculptHeight와 같은 이유)
	const FIntPoint ReadMin{ std::max(ExtMin.X, FMath::FloorToInt(Center.X - Radius) - 1), std::max(ExtMin.Y, FMath::FloorToInt(Center.Y - Radius) - 1) };
	const FIntPoint ReadMax{ std::min(ExtMax.X, FMath::FloorToInt(Center.X + Radius) + 2), std::min(ExtMax.Y, FMath::FloorToInt(Center.Y + Radius) + 2) };
	if (ReadMin.X > ReadMax.X || ReadMin.Y > ReadMax.Y)
	{
		return;
	}
	const int32 ReadW = ReadMax.X - ReadMin.X + 1;
	TArray<int16> Snapshot; // 정점이 없는 칸은 -1
	if (Tool == ELandscapePaintTool::Smooth)
	{
		Snapshot.SetNum(ReadW * (ReadMax.Y - ReadMin.Y + 1));
		for (int32 Y = ReadMin.Y; Y <= ReadMax.Y; ++Y)
		{
			for (int32 X = ReadMin.X; X <= ReadMax.X; ++X)
			{
				uint8 W = 0;
				Snapshot[(Y - ReadMin.Y) * ReadW + (X - ReadMin.X)] = GetVertexLayerWeight(X, Y, Layer, W) ? static_cast<int16>(W) : static_cast<int16>(-1);
			}
		}
	}
	auto SmoothedWeight = [&](int32 GX, int32 GY, float Fallback)
		{
			float Sum = 0.0f;
			int32 Count = 0;
			for (int32 NY = std::max(GY - 1, ReadMin.Y); NY <= std::min(GY + 1, ReadMax.Y); ++NY)
			{
				for (int32 NX = std::max(GX - 1, ReadMin.X); NX <= std::min(GX + 1, ReadMax.X); ++NX)
				{
					const int16 W = Snapshot[(NY - ReadMin.Y) * ReadW + (NX - ReadMin.X)];
					if (W >= 0)
					{
						Sum += static_cast<float>(W);
						++Count;
					}
				}
			}
			return Count > 0 ? Sum / static_cast<float>(Count) : Fallback;
		};

	// Flatten: 획을 시작한 지점(가장 가까운 정점)의 가중치로 맞춘다
	float FlattenTarget = 0.0f;
	if (Tool == ELandscapePaintTool::Flatten)
	{
		const FVector Local = InvWorld.TransformPosition(FlattenTargetWorld);
		uint8 W = 0;
		GetVertexLayerWeight(static_cast<int32>(std::lround(Local.X)), static_cast<int32>(std::lround(Local.Y)), Layer, W);
		FlattenTarget = static_cast<float>(W);
	}

	for (ULandscapeComponent* Component : LandscapeComponents)
	{
		if (!Component)
		{
			continue;
		}
		const int32 CSQ = Component->ComponentSizeQuads;
		const float BaseX = static_cast<float>(Component->SectionBaseX);
		const float BaseY = static_cast<float>(Component->SectionBaseY);
		// 원과 컴포넌트 사각형이 겹치지 않으면 건너뛴다
		const float NearX = std::clamp(Center.X, BaseX, BaseX + static_cast<float>(CSQ));
		const float NearY = std::clamp(Center.Y, BaseY, BaseY + static_cast<float>(CSQ));
		if ((NearX - Center.X) * (NearX - Center.X) + (NearY - Center.Y) * (NearY - Center.Y) >= Radius * Radius)
		{
			continue;
		}

		int32 TargetIndex = -1;
		for (int32 i = 0; i < Component->LayerWeights.Num(); ++i)
		{
			if (Component->LayerWeights[i].LayerInfo == Layer)
			{
				TargetIndex = i;
				break;
			}
		}
		// 지우기인데 이 컴포넌트에 그 레이어가 없으면 할 일이 없다
		if (Tool == ELandscapePaintTool::Paint && !bUseTarget && bErase && TargetIndex < 0)
		{
			continue;
		}

		const int32 Size = CSQ + 1;
		bool bChanged = false;
		bool bTouched = false;
		for (int32 Y = 0; Y < Size; ++Y)
		{
			for (int32 X = 0; X < Size; ++X)
			{
				const float DX = BaseX + static_cast<float>(X) - Center.X;
				const float DY = BaseY + static_cast<float>(Y) - Center.Y;
				const float T = LandscapeBrushFalloff(FalloffType, std::sqrt(DX * DX + DY * DY), Inner, Radius);
				if (T <= 0.0f)
				{
					continue;
				}

				const int32 Vertex = Y * Size + X;
				const int32 Old = TargetIndex >= 0 ? Component->LayerWeights[TargetIndex].Weights[Vertex] : 0;
				int32 New = Old;
				switch (Tool)
				{
				case ELandscapePaintTool::Paint:
					if (bUseTarget)
					{
						// 목표값을 넘지 않게 한 번에 최대 MaxDelta*T씩 다가간다
						const float Step = MaxDelta * T;
						const float Moved = static_cast<float>(Old) < PaintTarget
							? std::min(static_cast<float>(Old) + Step, PaintTarget)
							: std::max(static_cast<float>(Old) - Step, PaintTarget);
						New = std::clamp(static_cast<int32>(std::lround(Moved)), 0, 255);
					}
					else
					{
						const int32 Delta = static_cast<int32>(MaxDelta * T + 0.5f);
						New = std::clamp(bErase ? Old - Delta : Old + Delta, 0, 255);
					}
					break;
				case ELandscapePaintTool::Smooth:
					New = MoveWeightToward(Old, SmoothedWeight(Component->SectionBaseX + X, Component->SectionBaseY + Y, static_cast<float>(Old)), BlendRate * T);
					break;
				case ELandscapePaintTool::Flatten:
					New = MoveWeightToward(Old, FlattenTarget, BlendRate * T);
					break;
				}
				if (New == Old)
				{
					continue;
				}

				if (!bTouched)
				{
					bTouched = true;
					if (OnBeforeModify)
					{
						OnBeforeModify(Component);
					}
					if (TargetIndex < 0)
					{
						TargetIndex = Component->FindOrAddLayerWeightsIndex(Layer);
					}
				}
				SetVertexWeight(Component->LayerWeights, TargetIndex, Vertex, New);
				bChanged = true;
			}
		}
		if (bChanged)
		{
			Component->UpdateWeightmapsFromLayerWeights();
		}
	}
}

void ALandscapeProxy::SculptHeight(ELandscapeSculptTool Tool, const FVector& WorldCenter, float WorldRadius, float Falloff, ELandscapeFalloffType FalloffType,
	float Amount, bool bInvert, const FVector& FlattenTargetWorld, const std::function<void(ULandscapeComponent*)>& OnBeforeModify)
{
	const USceneComponent* Root = GetRootComponent();
	FIntPoint ExtMin, ExtMax;
	if (!Root || !LandscapeInfo || WorldRadius <= 0.0f || Amount <= 0.0f || !GetVertexExtent(ExtMin, ExtMax))
	{
		return;
	}

	const FMatrix WorldMatrix = Root->GetWorldMatrix();
	const FMatrix InvWorld = WorldMatrix.Inverse();
	const FVector Center = InvWorld.TransformPosition(WorldCenter);
	const float Scale = std::max(WorldMatrix.TransformVector(FVector(1.0f, 0.0f, 0.0f)).Length(), 1e-4f);
	const float Radius = WorldRadius / Scale;
	const float Inner = Radius * (1.0f - std::clamp(Falloff, 0.0f, 1.0f));
	const float FlattenTargetRaw = static_cast<float>(LandscapeDataAccess::GetTexHeight(InvWorld.TransformPosition(FlattenTargetWorld).Z));

	// 브러시가 덮는 정점 사각형 (랜드스케이프 범위로 자른다)
	const FIntPoint Min{ std::max(ExtMin.X, FMath::FloorToInt(Center.X - Radius)), std::max(ExtMin.Y, FMath::FloorToInt(Center.Y - Radius)) };
	const FIntPoint Max{ std::min(ExtMax.X, FMath::FloorToInt(Center.X + Radius) + 1), std::min(ExtMax.Y, FMath::FloorToInt(Center.Y + Radius) + 1) };
	if (Min.X > Max.X || Min.Y > Max.Y)
	{
		return;
	}

	// 1) 읽기: 브러시 사각형 + 1칸(Smooth 이웃)을 한 그리드로 모은다.
	//    모든 컴포넌트가 이 같은 원본에서 계산해야 경계 정점이 컴포넌트마다 같은 값이 된다 (이음새 방지)
	const FIntPoint ReadMin{ std::max(ExtMin.X, Min.X - 1), std::max(ExtMin.Y, Min.Y - 1) };
	const FIntPoint ReadMax{ std::min(ExtMax.X, Max.X + 1), std::min(ExtMax.Y, Max.Y + 1) };
	const int32 ReadW = ReadMax.X - ReadMin.X + 1;
	const int32 ReadH = ReadMax.Y - ReadMin.Y + 1;
	auto ReadIndex = [&](int32 X, int32 Y) { return (Y - ReadMin.Y) * ReadW + (X - ReadMin.X); };

	TArray<uint16> Src;
	TArray<uint8> Valid;
	Src.SetNum(ReadW * ReadH);
	Valid.SetNum(ReadW * ReadH);
	for (int32 Y = ReadMin.Y; Y <= ReadMax.Y; ++Y)
	{
		for (int32 X = ReadMin.X; X <= ReadMax.X; ++X)
		{
			const int32 Index = ReadIndex(X, Y);
			Src[Index] = static_cast<uint16>(LandscapeDataAccess::MidValue);
			Valid[Index] = GetVertexHeight(X, Y, Src[Index]) ? 1 : 0;
		}
	}

	// 2) 계산: 새 높이는 Dst에만 쓴다 (Smooth가 이미 바뀐 이웃을 읽지 않게)
	TArray<uint16> Dst = Src;
	bool bAnyChange = false;
	for (int32 Y = Min.Y; Y <= Max.Y; ++Y)
	{
		for (int32 X = Min.X; X <= Max.X; ++X)
		{
			const int32 Index = ReadIndex(X, Y);
			if (!Valid[Index])
			{
				continue;
			}
			const float DX = static_cast<float>(X) - Center.X;
			const float DY = static_cast<float>(Y) - Center.Y;
			const float Dist = std::sqrt(DX * DX + DY * DY);
			if (Dist >= Radius)
			{
				continue;
			}
			// 페인트와 같은 Falloff: 안쪽 원 100%, 바깥 고리는 고른 모양(Smooth/Linear/Spherical/Tip)으로 0까지
			const float T = LandscapeBrushFalloff(FalloffType, Dist, Inner, Radius);

			const float Old = static_cast<float>(Src[Index]);
			float New = Old;
			switch (Tool)
			{
			case ELandscapeSculptTool::Sculpt:
				New = Old + (bInvert ? -1.0f : 1.0f) * Amount * SculptHeightPerAmount * LANDSCAPE_INV_ZSCALE * T;
				break;
			case ELandscapeSculptTool::Smooth:
			{
				float Sum = 0.0f;
				int32 Count = 0;
				for (int32 NY = std::max(Y - 1, ReadMin.Y); NY <= std::min(Y + 1, ReadMax.Y); ++NY)
				{
					for (int32 NX = std::max(X - 1, ReadMin.X); NX <= std::min(X + 1, ReadMax.X); ++NX)
					{
						const int32 N = ReadIndex(NX, NY);
						if (Valid[N])
						{
							Sum += static_cast<float>(Src[N]);
							++Count;
						}
					}
				}
				New = Old + (Sum / static_cast<float>(Count) - Old) * std::min(Amount * BlendRatePerAmount * T, 1.0f);
				break;
			}
			case ELandscapeSculptTool::Flatten:
				New = Old + (FlattenTargetRaw - Old) * std::min(Amount * BlendRatePerAmount * T, 1.0f);
				break;
			}

			const uint16 NewRaw = static_cast<uint16>(std::clamp<long>(std::lround(New), 0L, static_cast<long>(LandscapeDataAccess::MaxValue)));
			if (NewRaw != Src[Index])
			{
				Dst[Index] = NewRaw;
				bAnyChange = true;
			}
		}
	}
	if (!bAnyChange)
	{
		return;
	}

	// 3) 쓰기: 그 정점을 가진 모든 컴포넌트에 같은 값을 쓴다 (경계 정점은 2~4개 컴포넌트가 공유)
	TArray<ULandscapeComponent*> Changed;
	FIntPoint DirtyMin{ INT32_MAX, INT32_MAX };
	FIntPoint DirtyMax{ INT32_MIN, INT32_MIN };
	for (ULandscapeComponent* Component : LandscapeComponents)
	{
		if (!Component || !Component->HasValidHeightData())
		{
			continue;
		}
		const int32 CSQ = Component->ComponentSizeQuads;
		const int32 Size = CSQ + 1;
		const int32 BaseX = Component->SectionBaseX;
		const int32 BaseY = Component->SectionBaseY;
		const int32 X0 = std::max(Min.X, BaseX), X1 = std::min(Max.X, BaseX + CSQ);
		const int32 Y0 = std::max(Min.Y, BaseY), Y1 = std::min(Max.Y, BaseY + CSQ);
		if (X0 > X1 || Y0 > Y1)
		{
			continue;
		}

		bool bTouched = false;
		for (int32 Y = Y0; Y <= Y1; ++Y)
		{
			for (int32 X = X0; X <= X1; ++X)
			{
				const uint16 NewRaw = Dst[ReadIndex(X, Y)];
				const int32 Vertex = (Y - BaseY) * Size + (X - BaseX);
				if (Component->HeightData[Vertex] == NewRaw)
				{
					continue;
				}
				if (!bTouched)
				{
					bTouched = true;
					if (OnBeforeModify)
					{
						OnBeforeModify(Component); // 바꾸기 전 상태를 Undo 스냅샷으로
					}
					Changed.Add(Component);
				}
				Component->HeightData[Vertex] = NewRaw;
				DirtyMin.X = std::min(DirtyMin.X, X);
				DirtyMin.Y = std::min(DirtyMin.Y, Y);
				DirtyMax.X = std::max(DirtyMax.X, X);
				DirtyMax.Y = std::max(DirtyMax.Y, Y);
			}
		}
	}

	if (!Changed.IsEmpty())
	{
		RefreshHeightDerivedData(DirtyMin, DirtyMax, Changed);
	}
}

void ALandscapeProxy::OnComponentHeightsChanged(ULandscapeComponent* Component)
{
	if (!Component || !Component->HasValidHeightData())
	{
		return;
	}
	TArray<ULandscapeComponent*> Changed;
	Changed.Add(Component);
	const FIntPoint Base = Component->GetSectionBase();
	RefreshHeightDerivedData(Base, { Base.X + Component->ComponentSizeQuads, Base.Y + Component->ComponentSizeQuads }, Changed);
}

void ALandscapeProxy::CreateFlat(int32 InComponentSizeQuads, int32 NumComponentsX, int32 NumComponentsY)
{
	if (InComponentSizeQuads <= 0 || NumComponentsX <= 0 || NumComponentsY <= 0)
	{
		return;
	}
	ComponentSizeQuads = InComponentSizeQuads;
	const int32 SizeX = NumComponentsX * ComponentSizeQuads + 1;
	const int32 SizeY = NumComponentsY * ComponentSizeQuads + 1;
	TArray<uint16> Heights;
	Heights.SetNum(SizeX * SizeY);
	std::ranges::fill(Heights, static_cast<uint16>(LandscapeDataAccess::MidValue));
	Import(0, 0, SizeX - 1, SizeY - 1, Heights);
	KRS_LOG(Info, "[Landscape] Created flat landscape: {} x {} components ({} quads each)", NumComponentsX, NumComponentsY, ComponentSizeQuads);
}

bool ALandscapeProxy::HasComponentAt(const FIntPoint& Key) const
{
	return LandscapeInfo && LandscapeInfo->XYtoCollisionComponentMap.FindRef(Key) != nullptr;
}

bool ALandscapeProxy::CanAddComponentAt(const FIntPoint& Key) const
{
	if (!LandscapeInfo || ComponentSizeQuads <= 0 || HasComponentAt(Key))
	{
		return false;
	}
	static constexpr int32 Dirs[4][2] = { { 1, 0 },{ -1, 0 },{ 0, 1 },{ 0, -1 } };
	bool bHasNeighbor = false;
	for (const auto& D : Dirs)
	{
		bHasNeighbor |= HasComponentAt({ Key.X + D[0], Key.Y + D[1] });
	}
	if (!bHasNeighbor)
	{
		return false;
	}
	// CDLOD 노드 원점이 uint16이라 랜드스케이프 한 변은 65535쿼드를 넘을 수 없다
	FIntPoint ExtMin, ExtMax;
	if (GetVertexExtent(ExtMin, ExtMax))
	{
		const int32 NewMinX = std::min(ExtMin.X, Key.X * ComponentSizeQuads);
		const int32 NewMinY = std::min(ExtMin.Y, Key.Y * ComponentSizeQuads);
		const int32 NewMaxX = std::max(ExtMax.X, (Key.X + 1) * ComponentSizeQuads);
		const int32 NewMaxY = std::max(ExtMax.Y, (Key.Y + 1) * ComponentSizeQuads);
		if (NewMaxX - NewMinX > 0xFFFF || NewMaxY - NewMinY > 0xFFFF)
		{
			return false;
		}
	}
	return true;
}

bool ALandscapeProxy::AddComponentAt(const FIntPoint& Key)
{
	if (!CanAddComponentAt(Key))
	{
		return false;
	}
	const int32 CSQ = ComponentSizeQuads;
	const int32 Size = CSQ + 1;
	const int32 BaseX = Key.X * CSQ;
	const int32 BaseY = Key.Y * CSQ;

	// 경계 정점은 이웃 값 그대로(틈·이음새 방지), 나머지는 네 변까지 거리의 역수로 섞는다 (높이·레이어 가중치 공용)
	auto FillFromEdges = [&](auto&& SampleVertex, float DefaultValue, TArray<float>& Out)
		{
			Out.SetNum(Size * Size);
			for (int32 Y = 0; Y < Size; ++Y)
			{
				for (int32 X = 0; X < Size; ++X)
				{
					float Value = 0.0f;
					const bool bOnEdge = X == 0 || Y == 0 || X == CSQ || Y == CSQ;
					if (bOnEdge && SampleVertex(BaseX + X, BaseY + Y, Value))
					{
						Out[Y * Size + X] = Value;
						continue;
					}
					float Sum = 0.0f;
					float WeightSum = 0.0f;
					auto Accumulate = [&](int32 VX, int32 VY, float Distance)
						{
							float EdgeValue = 0.0f;
							if (SampleVertex(VX, VY, EdgeValue))
							{
								const float Weight = 1.0f / Distance;
								Sum += Weight * EdgeValue;
								WeightSum += Weight;
							}
						};
					Accumulate(BaseX, BaseY + Y, static_cast<float>(X + 1));             // 왼쪽 변
					Accumulate(BaseX + CSQ, BaseY + Y, static_cast<float>(CSQ - X + 1)); // 오른쪽 변
					Accumulate(BaseX + X, BaseY, static_cast<float>(Y + 1));             // 아래 변
					Accumulate(BaseX + X, BaseY + CSQ, static_cast<float>(CSQ - Y + 1)); // 위 변
					Out[Y * Size + X] = WeightSum > 0.0f ? Sum / WeightSum : DefaultValue;
				}
			}
		};

	// 1) 높이
	TArray<float> HeightValues;
	FillFromEdges([this](int32 X, int32 Y, float& Out)
		{
			uint16 Height = 0;
			if (!GetVertexHeight(X, Y, Height))
			{
				return false;
			}
			Out = static_cast<float>(Height);
			return true;
		}, LandscapeDataAccess::MidValue, HeightValues);
	TArray<uint16> Heights;
	Heights.SetNum(Size * Size);
	for (int32 i = 0; i < Size * Size; ++i)
	{
		Heights[i] = static_cast<uint16>(std::clamp(HeightValues[i] + 0.5f, 0.0f, 65535.0f));
	}

	// 2) 레이어 가중치: 맞닿은 이웃이 쓰는 레이어마다 높이와 같은 방식으로 채우고, 합을 255로 맞춘다
	TArray<ULandscapeLayerInfoObject*> NeighborLayers;
	static constexpr int32 Dirs[4][2] = { { 1, 0 },{ -1, 0 },{ 0, 1 },{ 0, -1 } };
	for (const auto& D : Dirs)
	{
		if (const ULandscapeComponent* Neighbor = LandscapeInfo->XYtoComponentMap.FindRef({ Key.X + D[0], Key.Y + D[1] }))
		{
			for (const FLandscapeComponentLayerWeights& Weights : Neighbor->LayerWeights)
			{
				if (Weights.LayerInfo && !NeighborLayers.Contains(Weights.LayerInfo))
				{
					NeighborLayers.Add(Weights.LayerInfo);
				}
			}
		}
	}
	TArray<FLandscapeComponentLayerWeights> NewLayers;
	for (ULandscapeLayerInfoObject* Layer : NeighborLayers)
	{
		TArray<float> Values;
		FillFromEdges([this, Layer](int32 X, int32 Y, float& Out)
			{
				uint8 Weight = 0;
				if (!GetVertexLayerWeight(X, Y, Layer, Weight))
				{
					return false;
				}
				Out = static_cast<float>(Weight);
				return true;
			}, 0.0f, Values);
		FLandscapeComponentLayerWeights& Out = NewLayers.AddDefaulted_GetRef();
		Out.LayerInfo = Layer;
		Out.Weights.SetNum(Size * Size);
		for (int32 i = 0; i < Size * Size; ++i)
		{
			Out.Weights[i] = static_cast<uint8>(std::clamp(Values[i] + 0.5f, 0.0f, 255.0f));
		}
	}
	NormalizeLayerWeights(NewLayers);
	if (NewLayers.IsEmpty() && !TargetLayers.IsEmpty() && TargetLayers[0])
	{
		// 이웃이 아무것도 칠해지지 않았으면 첫 번째 레이어 100%
		FLandscapeComponentLayerWeights& Out = NewLayers.AddDefaulted_GetRef();
		Out.LayerInfo = TargetLayers[0];
		Out.Weights.SetNum(Size * Size);
		std::ranges::fill(Out.Weights, static_cast<uint8>(255));
	}

	// 3) LandscapeInfo를 먼저 지운다. AddComponent는 바로 등록하는데, 그때는 SectionBase가 아직 (0,0)이라 키가 겹친다
	UnregisterAllComponents();

	const FVector Offset{ static_cast<float>(BaseX), static_cast<float>(BaseY), 0.0f };
	auto* Render = Cast<ULandscapeComponent>(AddComponent(ULandscapeComponent::StaticClass(), std::format("LandscapeComponent_{}_{}", Key.X, Key.Y)));
	auto* Collision = Cast<ULandscapeHeightfieldCollisionComponent>(AddComponent(ULandscapeHeightfieldCollisionComponent::StaticClass(), std::format("LandscapeHeightfieldCollisionComponent_{}_{}", Key.X, Key.Y)));
	if (Render)
	{
		Render->SectionBaseX = BaseX;
		Render->SectionBaseY = BaseY;
		Render->ComponentSizeQuads = CSQ;
		Render->SetRelativeLocation(Offset);
		Render->HeightData = std::move(Heights);
		Render->LayerWeights = std::move(NewLayers);
	}
	if (Collision)
	{
		Collision->SectionBaseX = BaseX;
		Collision->SectionBaseY = BaseY;
		Collision->CollisionSizeQuads = CSQ;
		Collision->SetRelativeLocation(Offset);
	}

	// 4) 다시 등록: 전체 하이트맵·노멀맵·CDLOD 트리·웨이트맵이 새 범위로 다시 만들어진다 (UnregisterAllComponents → ReleaseDerivedData)
	UnregisterAllComponents();
	RebuildComponentReferences();
	RegisterAllComponents();
	return Render && Collision;
}

bool ALandscapeProxy::DeleteComponentAt(const FIntPoint& Key)
{
	if (!LandscapeInfo || LandscapeComponents.Num() <= 1)
	{
		return false;
	}
	ULandscapeComponent* Render = LandscapeInfo->XYtoComponentMap.FindRef(Key);
	if (!Render)
	{
		return false;
	}
	const FIntPoint Base = Render->GetSectionBase();
	const int32 CSQ = Render->ComponentSizeQuads;

	if (ULandscapeHeightfieldCollisionComponent* Collision = Render->GetCollisionComponent())
	{
		Collision->SetRenderComponent(nullptr);
		Render->SetCollisionComponent(nullptr);
		DestroyComponent(Collision);
	}
	DestroyComponent(Render);

	UnregisterAllComponents();
	RebuildComponentReferences();
	RegisterAllComponents();
	return true;
}

bool ALandscapeProxy::FindComponentKeyUnderRay(const FRay& WorldRay, bool bForAdd, FIntPoint& OutKey) const
{
	const USceneComponent* Root = GetRootComponent();
	if (!Root || !LandscapeInfo || ComponentSizeQuads <= 0)
	{
		return false;
	}
	const FMatrix WorldToLocal = Root->GetWorldMatrix().Inverse();
	FVector LocalHit;
	if (bForAdd)
	{
		float MinZ = FLT_MAX;
		float MaxZ = -FLT_MAX;
		for (const ULandscapeComponent* Component : LandscapeComponents)
		{
			if (Component)
			{
				MinZ = std::min(MinZ, Component->CachedLocalBox.Min.Z);
				MaxZ = std::max(MaxZ, Component->CachedLocalBox.Max.Z);
			}
		}
		const float PlaneZ = MinZ <= MaxZ ? (MinZ + MaxZ) * 0.5f : 0.0f;

		const FVector Origin = WorldToLocal.TransformPosition(WorldRay.Origin);
		const FVector Direction = WorldToLocal.TransformVector(WorldRay.Direction);
		if (std::abs(Direction.Z) < 1e-6f)
		{
			return false;
		}
		const float T = (PlaneZ - Origin.Z) / Direction.Z;
		if (T <= 0.0f)
		{
			return false;
		}
		LocalHit = Origin + Direction * T;
	}
	else
	{
		FVector WorldHit;
		if (!RaycastLandscape(WorldRay, WorldHit))
		{
			return false;
		}
		LocalHit = WorldToLocal.TransformPosition(WorldHit);
	}
	const float CSQ = static_cast<float>(ComponentSizeQuads);
	OutKey = { FMath::FloorToInt(LocalHit.X / CSQ), FMath::FloorToInt(LocalHit.Y / CSQ) };
	return bForAdd ? CanAddComponentAt(OutKey) : HasComponentAt(OutKey);
}

void ALandscapeProxy::BuildComponentOutline(const FIntPoint& Key, TArray<FVector>& OutWorldRing) const
{
	OutWorldRing.Empty();
	const USceneComponent* Root = GetRootComponent();
	FIntPoint ExtMin, ExtMax;
	if (!Root || ComponentSizeQuads <= 0 || !GetVertexExtent(ExtMin, ExtMax))
	{
		return;
	}
	constexpr int32 StepsPerSide = 16;
	constexpr float LiftZ = 0.1f;
	const FMatrix LocalToWorld = Root->GetWorldMatrix();
	const float CSQ = static_cast<float>(ComponentSizeQuads);
	const float X0 = static_cast<float>(Key.X) * CSQ;
	const float Y0 = static_cast<float>(Key.Y) * CSQ;
	const FVector Corners[5] = {
		FVector(X0, Y0, 0.0f), FVector(X0 + CSQ, Y0, 0.0f), FVector(X0 + CSQ, Y0 + CSQ, 0.0f), FVector(X0, Y0 + CSQ, 0.0f), FVector(X0, Y0, 0.0f) };
	for (int32 Side = 0; Side < 4; ++Side)
	{
		for (int32 i = 0; i <= StepsPerSide; ++i)
		{
			if (Side > 0 && i == 0)
			{
				continue;
			}
			const float T = static_cast<float>(i) / static_cast<float>(StepsPerSide);
			FVector P = Corners[Side] + (Corners[Side + 1] - Corners[Side]) * T;
			const float SampleX = std::clamp(P.X, static_cast<float>(ExtMin.X), static_cast<float>(ExtMax.X) - 0.001f);
			const float SampleY = std::clamp(P.Y, static_cast<float>(ExtMin.Y), static_cast<float>(ExtMax.Y) - 0.001f);
			float Z = 0.0f;
			if (!GetLocalHeightAt(P.X, P.Y, Z))
			{
				GetLocalHeightAt(SampleX, SampleY, Z);
			}
			P.Z = Z + LiftZ;
			OutWorldRing.Add(LocalToWorld.TransformPosition(P));
		}
	}
}

void ALandscapeProxy::RefreshHeightDerivedData(const FIntPoint& DirtyMin, const FIntPoint& DirtyMax, const TArray<ULandscapeComponent*>& ChangedComponents)
{
	// 원본이 바뀐 컴포넌트: 충돌 사본(역할 1·3이 읽는 값), 박스, 씬 경계
	for (ULandscapeComponent* Component : ChangedComponents)
	{
		Component->UpdateCollisionHeightData();
		// 역할 3의 PhysX heightfield는 생성 때 한 번 만들고 캐시한다 → 사본을 바꾼 뒤 직접 다시 만들어야 차량·쿼리가 새 지형을 쓴다
		if (ULandscapeHeightfieldCollisionComponent* Collision = Component->GetCollisionComponent())
		{
			Collision->RebuildHeightfield();
		}
		Component->UpdateCachedLocalBox();
		Component->MarkBoundsDirty();
	}

	if (!LandscapeInfo || !HeightmapTexture || !NormalMapTexture || HeightmapData.Num() != HeightmapSize.X * HeightmapSize.Y)
	{
		return;
	}

	// 원본 → 하이트맵 CPU 사본 (전체 그리드 좌표). 바뀐 사각형만 다시 읽는다
	const FIntPoint GridMin{ std::max(DirtyMin.X - HeightmapOrigin.X, 0), std::max(DirtyMin.Y - HeightmapOrigin.Y, 0) };
	const FIntPoint GridMax{ std::min(DirtyMax.X - HeightmapOrigin.X, HeightmapSize.X - 1), std::min(DirtyMax.Y - HeightmapOrigin.Y, HeightmapSize.Y - 1) };
	if (GridMin.X > GridMax.X || GridMin.Y > GridMax.Y)
	{
		return;
	}
	for (int32 Y = GridMin.Y; Y <= GridMax.Y; ++Y)
	{
		for (int32 X = GridMin.X; X <= GridMax.X; ++X)
		{
			GetVertexHeight(X + HeightmapOrigin.X, Y + HeightmapOrigin.Y, HeightmapData[Y * HeightmapSize.X + X]);
		}
	}

	// 노멀은 ±1칸 이웃을 읽는다 → 바뀐 사각형보다 1칸 넓게 다시 올린다
	LandscapeRender::UpdateHeightmapRegion(HeightmapTexture, NormalMapTexture, HeightmapData, HeightmapSize.X, HeightmapSize.Y,
		FIntPoint{ GridMin.X - 1, GridMin.Y - 1 }, FIntPoint{ GridMax.X + 1, GridMax.Y + 1 });

	// CDLOD: 노드 선택이 쿼드트리의 min/max Z와 전체 경계를 쓰므로 같이 갱신한다
	if (CDLODTree)
	{
		TArray<uint8> Occupancy;
		BuildCDLODLeafOccupancy(Occupancy);
		CDLODTree->Build(HeightmapData, HeightmapSize.X, HeightmapSize.Y, ComponentSizeQuads, &Occupancy);
	}
	UpdateCDLODBounds();
}

const ULandscapeComponent* ALandscapeProxy::FindComponentForVertex(int32 X, int32 Y) const
{
	if (!LandscapeInfo || ComponentSizeQuads <= 0)
	{
		return nullptr;
	}
	const int32 CSQ = ComponentSizeQuads;
	const int32 KeyX = FMath::FloorToInt(static_cast<float>(X) / static_cast<float>(CSQ));
	const int32 KeyY = FMath::FloorToInt(static_cast<float>(Y) / static_cast<float>(CSQ));
	// 경계 정점(X가 CSQ의 배수)은 왼쪽 컴포넌트의 마지막 열이기도 하다 → 오른쪽/위 컴포넌트가 없으면 이전 키에서 찾는다
	for (int32 DY = 0; DY <= 1; ++DY)
	{
		for (int32 DX = 0; DX <= 1; ++DX)
		{
			const ULandscapeComponent* Component = LandscapeInfo->XYtoComponentMap.FindRef({ KeyX - DX, KeyY - DY });
			if (!Component || !Component->HasValidHeightData())
			{
				continue;
			}
			const int32 LX = X - Component->SectionBaseX;
			const int32 LY = Y - Component->SectionBaseY;
			if (LX < 0 || LY < 0 || LX > CSQ || LY > CSQ)
			{
				continue;
			}
			return Component;
		}
	}
	return nullptr;
}

bool ALandscapeProxy::GetVertexHeight(int32 X, int32 Y, uint16& OutHeight) const
{
	const ULandscapeComponent* Component = FindComponentForVertex(X, Y);
	if (!Component)
	{
		return false;
	}
	OutHeight = Component->HeightData[(Y - Component->SectionBaseY) * (Component->ComponentSizeQuads + 1) + (X - Component->SectionBaseX)];
	return true;
}

bool ALandscapeProxy::GetVertexLayerWeight(int32 X, int32 Y, const ULandscapeLayerInfoObject* Layer, uint8& OutWeight) const
{
	const ULandscapeComponent* Component = FindComponentForVertex(X, Y);
	if (!Component)
	{
		return false;
	}
	OutWeight = 0;
	const int32 Index = (Y - Component->SectionBaseY) * (Component->ComponentSizeQuads + 1) + (X - Component->SectionBaseX);
	for (const FLandscapeComponentLayerWeights& Weights : Component->LayerWeights)
	{
		if (Weights.LayerInfo == Layer && Weights.Weights.IsValidIndex(Index))
		{
			OutWeight = Weights.Weights[Index];
			break;
		}
	}
	return true;
}

bool ALandscapeProxy::GetVertexExtent(FIntPoint& OutMin, FIntPoint& OutMax) const
{
	OutMin = { INT32_MAX, INT32_MAX };
	OutMax = { INT32_MIN, INT32_MIN };
	for (const ULandscapeComponent* Component : LandscapeComponents)
	{
		if (!Component)
		{
			continue;
		}
		OutMin.X = FMath::Min(OutMin.X, Component->SectionBaseX);
		OutMin.Y = FMath::Min(OutMin.Y, Component->SectionBaseY);
		OutMax.X = FMath::Max(OutMax.X, Component->SectionBaseX + Component->ComponentSizeQuads);
		OutMax.Y = FMath::Max(OutMax.Y, Component->SectionBaseY + Component->ComponentSizeQuads);
	}
	return OutMin.X <= OutMax.X;
}

void ALandscapeProxy::ClearLandscapeComponents()
{
	DestroyLandscapeInfo();

	const TArray<UActorComponent*> Snapshot = GetComponents();
	for (auto* Component : Snapshot)
	{
		if (Cast<ULandscapeComponent>(Component) || Cast<ULandscapeHeightfieldCollisionComponent>(Component) || Cast<ULandscapeCDLODComponent>(Component))
		{
			DestroyComponent(Component);
		}
	}

	LandscapeComponents.Empty();
	CollisionComponents.Empty();
	CDLODComponent = nullptr;
}

void ALandscapeProxy::UpdateCDLODBounds()
{
	if (!CDLODComponent || HeightmapSize.X <= 0 || HeightmapSize.Y <= 0)
	{
		return;
	}

	float MinZ = FLT_MAX;
	float MaxZ = -FLT_MAX;
	for (const ULandscapeComponent* Render : LandscapeComponents)
	{
		if (Render && Render->HasValidHeightData())
		{
			MinZ = FMath::Min(MinZ, Render->CachedLocalBox.Min.Z);
			MaxZ = FMath::Max(MaxZ, Render->CachedLocalBox.Max.Z);
		}
	}
	if (MinZ > MaxZ)
	{
		return;
	}

	CDLODComponent->SetRelativeLocation(FVector{ static_cast<float>(HeightmapOrigin.X), static_cast<float>(HeightmapOrigin.Y), 0.0f });
	CDLODComponent->CachedLocalBox = FBox{
		.Min = FVector{ 0.0f, 0.0f, MinZ },
		.Max = FVector{ static_cast<float>(HeightmapSize.X - 1), static_cast<float>(HeightmapSize.Y - 1), MaxZ }
	};
	if (FPrimitiveSceneProxy* Proxy = CDLODComponent->GetSceneProxy(); Proxy && Proxy->GetScene())
	{
		Proxy->GetScene()->MarkDirty(Proxy);
	}
}

void ALandscapeProxy::RebuildCDLODWeightmaps()
{
	if (HeightmapSize.X <= 0 || HeightmapSize.Y <= 0)
	{
		return;
	}

	// 1) 할당: 어느 컴포넌트에서든 칠해진 레이어. TargetLayers 순서를 먼저 따르고, 그 밖의 레이어는 처음 나온 순서
	TArray<ULandscapeLayerInfoObject*> Painted;
	for (const ULandscapeComponent* Component : LandscapeComponents)
	{
		if (!Component)
		{
			continue;
		}
		const int32 Size = Component->ComponentSizeQuads + 1;
		for (const FLandscapeComponentLayerWeights& Layer : Component->LayerWeights)
		{
			if (IsLayerPainted(Layer, Size * Size) && !Painted.Contains(Layer.LayerInfo))
			{
				Painted.Add(Layer.LayerInfo);
			}
		}
	}
	TArray<ULandscapeLayerInfoObject*> Ordered;
	for (ULandscapeLayerInfoObject* Target : TargetLayers)
	{
		if (Target && Painted.Contains(Target) && !Ordered.Contains(Target))
		{
			Ordered.Add(Target);
		}
	}
	for (ULandscapeLayerInfoObject* Layer : Painted)
	{
		if (!Ordered.Contains(Layer))
		{
			Ordered.Add(Layer);
		}
	}
	if (Ordered.Num() > LandscapeMaxComponentLayers)
	{
		KRS_LOG(Warning, "[Landscape] CDLOD weightmap supports {} layers, {} are painted. Extra layers are dropped",
			LandscapeMaxComponentLayers, Ordered.Num());
	}

	CDLODWeightmapAllocations.Empty();
	for (int32 i = 0; i < Ordered.Num() && i < LandscapeMaxComponentLayers; ++i)
	{
		FWeightmapLayerAllocationInfo& Allocation = CDLODWeightmapAllocations.AddDefaulted_GetRef();
		Allocation.LayerInfo = Ordered[i];
		Allocation.WeightmapTextureIndex = static_cast<uint8>(i / 4);
		Allocation.WeightmapTextureChannel = static_cast<uint8>(i % 4);
	}

	// 2) 픽셀: 컴포넌트마다 자기 영역에 쓴다 (경계 정점은 이웃 컴포넌트와 같은 값)
	const size_t NumTexels = static_cast<size_t>(HeightmapSize.X) * HeightmapSize.Y;
	std::vector<uint8> Pixels[LandscapeMaxWeightmaps];
	for (std::vector<uint8>& Buffer : Pixels)
	{
		Buffer.assign(NumTexels * 4, 0);
	}
	for (const ULandscapeComponent* Component : LandscapeComponents)
	{
		if (!Component)
		{
			continue;
		}
		const int32 Size = Component->ComponentSizeQuads + 1;
		const int32 OffsetX = Component->SectionBaseX - HeightmapOrigin.X;
		const int32 OffsetY = Component->SectionBaseY - HeightmapOrigin.Y;
		if (OffsetX < 0 || OffsetY < 0 || OffsetX + Size > HeightmapSize.X || OffsetY + Size > HeightmapSize.Y)
		{
			continue;
		}
		WriteComponentWeights(*Component, CDLODWeightmapAllocations, Pixels, HeightmapSize.X, OffsetX, OffsetY);
	}

	// 3) 텍스처는 항상 LandscapeMaxWeightmaps장 → 할당이 바뀌어도 프록시·버텍스 팩토리가 가리키는 텍스처는 그대로다
	if (CDLODWeightmapTextures.Num() != LandscapeMaxWeightmaps)
	{
		for (UTexture2D* Texture : CDLODWeightmapTextures)
		{
			delete Texture;
		}
		CDLODWeightmapTextures.Empty();
		for (const std::vector<uint8>& Buffer : Pixels)
		{
			CDLODWeightmapTextures.Add(LandscapeRender::CreateWeightmapTexture(Buffer, HeightmapSize.X, HeightmapSize.Y));
		}
	}
	else
	{
		for (int32 i = 0; i < LandscapeMaxWeightmaps; ++i)
		{
			if (CDLODWeightmapTextures[i])
			{
				CDLODWeightmapTextures[i]->UpdateDynamicPixels(Pixels[i].data(), static_cast<uint32>(HeightmapSize.X) * 4u);
			}
		}
	}
	++CDLODWeightmapRevision;
}

void ALandscapeProxy::WriteCDLODWeightmapRegion(const ULandscapeComponent* Component)
{
	const int32 Size = Component->ComponentSizeQuads + 1;
	const int32 OffsetX = Component->SectionBaseX - HeightmapOrigin.X;
	const int32 OffsetY = Component->SectionBaseY - HeightmapOrigin.Y;
	if (OffsetX < 0 || OffsetY < 0 || OffsetX + Size > HeightmapSize.X || OffsetY + Size > HeightmapSize.Y)
	{
		return;
	}

	std::vector<uint8> Pixels[LandscapeMaxWeightmaps];
	for (std::vector<uint8>& Buffer : Pixels)
	{
		Buffer.assign(static_cast<size_t>(Size) * Size * 4, 0);
	}
	WriteComponentWeights(*Component, CDLODWeightmapAllocations, Pixels, Size, 0, 0);

	for (int32 i = 0; i < CDLODWeightmapTextures.Num() && i < LandscapeMaxWeightmaps; ++i)
	{
		if (CDLODWeightmapTextures[i] && CDLODWeightmapTextures[i]->GetResource())
		{
			RenderCommand::UpdateTextureSubregion(CDLODWeightmapTextures[i]->GetResource(), static_cast<uint32>(OffsetX), static_cast<uint32>(OffsetY),
				static_cast<uint32>(Size), static_cast<uint32>(Size), Pixels[i].data(), static_cast<uint32>(Size) * 4u);
		}
	}
}

void ALandscapeProxy::UpdateCDLODWeightmapRegion(const ULandscapeComponent* Component)
{
	if (!Component || CDLODWeightmapTextures.IsEmpty())
	{
		return;
	}

	// 새로 칠해진 레이어가 할당에 없으면 채널부터 다시 나눈다. 다 지워진 레이어는 채널을 그대로 둔다 (값이 0이라 보이지 않는다)
	const int32 Size = Component->ComponentSizeQuads + 1;
	for (const FLandscapeComponentLayerWeights& Layer : Component->LayerWeights)
	{
		if (!IsLayerPainted(Layer, Size * Size))
		{
			continue;
		}
		const bool bAllocated = std::any_of(CDLODWeightmapAllocations.begin(), CDLODWeightmapAllocations.end(),
			[&Layer](const FWeightmapLayerAllocationInfo& Allocation) { return Allocation.LayerInfo == Layer.LayerInfo; });
		if (!bAllocated && (CDLODWeightmapAllocations.Num() < LandscapeMaxComponentLayers || HasUnusedCDLODAllocation()))
		{
			RebuildCDLODWeightmaps();
			return;
		}
	}
	WriteCDLODWeightmapRegion(Component);
}

void ALandscapeProxy::EnsureCDLODComponent()
{
	for (auto* Component : GetComponents())
	{
		if (Cast<ULandscapeCDLODComponent>(Component))
		{
			return;
		}
	}
	AddComponent(ULandscapeCDLODComponent::StaticClass(), "LandscapeCDLODComponent");
}

void ALandscapeProxy::RefreshLayerRenderState()
{
	for (ULandscapeComponent* Component : LandscapeComponents)
	{
		if (Component)
		{
			Component->MarkRenderStateDirty();
		}
	}
	if (CDLODComponent)
	{
		CDLODComponent->MarkRenderStateDirty();
	}
}

void ALandscapeProxy::RecreateLandscapeRenderState()
{
	for (ULandscapeComponent* Component : LandscapeComponents)
	{
		if (Component)
		{
			Component->RecreateRenderState();
		}
	}
	if (CDLODComponent)
	{
		CDLODComponent->RecreateRenderState();
	}
}

void ALandscapeProxy::BuildCDLODLeafOccupancy(TArray<uint8>& OutOccupancy) const
{
	OutOccupancy.Empty();
	const int32 CSQ = ComponentSizeQuads;
	if (CSQ <= 0 || HeightmapSize.X < 2 || HeightmapSize.Y < 2)
	{
		return;
	}
	// 쿼드트리 리프 한 칸 = LeafQuads(= ComponentSizeQuads)이고, HeightmapOrigin이 컴포넌트 경계라 리프와 컴포넌트가 1:1로 맞는다
	const int32 NumX = (HeightmapSize.X - 1 + CSQ - 1) / CSQ;
	const int32 NumY = (HeightmapSize.Y - 1 + CSQ - 1) / CSQ;
	OutOccupancy.Init(0, NumX * NumY);
	for (const ULandscapeComponent* Component : LandscapeComponents)
	{
		if (!Component || !Component->HasValidHeightData())
		{
			continue;
		}
		const int32 NX = (Component->SectionBaseX - HeightmapOrigin.X) / CSQ;
		const int32 NY = (Component->SectionBaseY - HeightmapOrigin.Y) / CSQ;
		if (NX >= 0 && NY >= 0 && NX < NumX && NY < NumY)
		{
			OutOccupancy[NY * NumX + NX] = 1;
		}
	}
}

bool ALandscapeProxy::HasUnusedCDLODAllocation() const
{
	for (const FWeightmapLayerAllocationInfo& Allocation : CDLODWeightmapAllocations)
	{
		bool bUsed = false;
		for (const ULandscapeComponent* Component : LandscapeComponents)
		{
			if (!Component)
			{
				continue;
			}
			const int32 NumVerts = (Component->ComponentSizeQuads + 1) * (Component->ComponentSizeQuads + 1);
			for (const FLandscapeComponentLayerWeights& Layer : Component->LayerWeights)
			{
				if (Layer.LayerInfo == Allocation.LayerInfo && IsLayerPainted(Layer, NumVerts))
				{
					bUsed = true;
					break;
				}
			}
			if (bUsed)
			{
				break;
			}
		}
		if (!bUsed)
		{
			return true;
		}
	}
	return false;
}
