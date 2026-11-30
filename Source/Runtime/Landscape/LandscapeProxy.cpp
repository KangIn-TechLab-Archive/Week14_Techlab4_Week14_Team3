#include "EnginePCH.h"
#include "LandscapeProxy.h"

#include "LandscapeComponent.h"
#include "LandscapeDataAccess.h"
#include "LandscapeHeightfieldCollisionComponent.h"
#include "LandscapeInfo.h"
#include "LandscapeLayerInfoObject.h"
#include "LandscapeRender.h"
#include "Render/Texture2D.h"
#include "Collision/Ray.h"
#include <algorithm>
#include <cmath>

namespace
{
	// Sculpt: Amount 1당 올리는 로컬 높이(쿼드 단위). Strength 0.3이면 초당 약 0.3 × 4 × 8 ≈ 10쿼드
	constexpr float SculptHeightPerAmount = 8.0f;
	// Smooth/Flatten: Amount 1당 목표 쪽으로 옮기는 비율
	constexpr float BlendRatePerAmount = 2.0f;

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
	void NormalizeLayerWeights(TArray<FLandscapeComponentLayerWeights>& Layers)
	{
		if (Layers.IsEmpty())
		{
			return;
		}
		const int32 NumVerts = Layers[0].Weights.Num();
		for (int32 i = 0; i < NumVerts; ++i)
		{
			int32 Sum = 0;
			for (const FLandscapeComponentLayerWeights& Layer : Layers)
			{
				if (Layer.LayerInfo && !Layer.LayerInfo->bNoWeightBlend && Layer.Weights.IsValidIndex(i))
				{
					Sum += Layer.Weights[i];
				}
			}
			if (Sum == 0 || Sum == 255)
			{
				continue;
			}
			const float Scale = 255.0f / static_cast<float>(Sum);
			for (FLandscapeComponentLayerWeights& Layer : Layers)
			{
				if (Layer.LayerInfo && !Layer.LayerInfo->bNoWeightBlend && Layer.Weights.IsValidIndex(i))
				{
					Layer.Weights[i] = static_cast<uint8>(std::min(255.0f, static_cast<float>(Layer.Weights[i]) * Scale + 0.5f));
				}
			}
		}
	}
}

ALandscapeProxy::ALandscapeProxy()
{
	BodyInstance.SetCollisionProfile(ECollisionProfile::BlockAll);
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
	const auto* Component = LandscapeInfo->XYtoCollisionComponentMap.FindRef(Key);
	if (!Component) return {};

	const FVector ComponentLocal = ToLocalPosition(*Component);
	const TOptional<float> Height = Component->GetHeight(ComponentLocal.X, ComponentLocal.Y);
	if (!Height) return {};

	const FVector Offset = Component->GetWorldRotation().Quaternion().RotateVector(FVector(0, 0, *Height));
	return Component->GetWorldLocation().Z + Offset.Z;
}

void ALandscapeProxy::Import(int32 MinX, int32 MinY, int32 MaxX, int32 MaxY, const TArray<uint16>& HeightData)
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

	UnregisterAllComponents();
	RebuildComponentReferences();
	bBakeSplatPending = true; // 새 지형: 레이어가 있으면 Auto/PNG로 첫 가중치를 굽는다
	RegisterAllComponents();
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
		UnregisterAllComponents();
		RebuildComponentReferences();
		// 가중치가 하나도 저장되지 않은 옛 씬이면 예전처럼 로드할 때 한 번 굽는다
		bBakeSplatPending = std::all_of(LandscapeComponents.begin(), LandscapeComponents.end(),
			[](const ULandscapeComponent* Component) { return !Component || Component->LayerWeights.IsEmpty(); });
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
			break;
		}
	}
	// 머티리얼은 씬 프록시가 생성자에서 한 번 잡는다 → 프록시를 다시 만들어야 새 머티리얼로 그린다
	if (Property.Name == "LandscapeMaterial")
	{
		for (ULandscapeComponent* Component : LandscapeComponents)
		{
			if (Component)
			{
				Component->RecreateRenderState();
			}
		}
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

	TMap<FIntPoint, ULandscapeComponent*> RenderComponents;
	for (auto* Component : GetComponents())
	{
		if (auto* LandscapeComponent = Cast<ULandscapeComponent>(Component))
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

		bNeedsHeightmap |= !Render->GetHeightmap();
		bNeedsWeightmap |= (!Render->HasWeightmaps() && Render->LayerWeights.IsEmpty());
	}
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

		if (!Render->GetHeightmap() && !GridHeights.IsEmpty())
		{
			Render->SetHeightmapTexture(LandscapeRender::CreateHeightmapTexture(
				GridHeights, GridSizeX, GridSizeY,
				Render->SectionBaseX - GridMin.X, Render->SectionBaseY - GridMin.Y,
				Render->ComponentSizeQuads + 1));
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
	const ULandscapeHeightfieldCollisionComponent* Collision = LandscapeInfo->XYtoCollisionComponentMap.FindRef(Key);
	if (!Collision || Collision->CollisionHeightData.IsEmpty())
	{
		return false;
	}

	const int32 Verts = Collision->CollisionSizeQuads + 1;
	const float FX = std::clamp(LocalX - static_cast<float>(Collision->SectionBaseX), 0.0f, static_cast<float>(Verts - 1));
	const float FY = std::clamp(LocalY - static_cast<float>(Collision->SectionBaseY), 0.0f, static_cast<float>(Verts - 1));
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

void ALandscapeProxy::PaintLayer(ULandscapeLayerInfoObject* Layer, const FVector& WorldCenter, float WorldRadius, float Falloff, float Amount, bool bErase,
	const std::function<void(ULandscapeComponent*)>& OnBeforeModify)
{
	const USceneComponent* Root = GetRootComponent();
	if (!Layer || !Root || WorldRadius <= 0.0f || Amount <= 0.0f)
	{
		return;
	}

	const FMatrix WorldMatrix = Root->GetWorldMatrix();
	const FVector Center = WorldMatrix.Inverse().TransformPosition(WorldCenter);
	const float Scale = std::max(WorldMatrix.TransformVector(FVector(1.0f, 0.0f, 0.0f)).Length(), 1e-4f);
	const float Radius = WorldRadius / Scale;
	const float Inner = Radius * (1.0f - std::clamp(Falloff, 0.0f, 1.0f));
	const float MaxDelta = std::clamp(Amount, 0.0f, 1.0f) * 255.0f;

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

		// 지우기인데 이 컴포넌트에 그 레이어가 없으면 할 일이 없다
		int32 TargetIndex = -1;
		for (int32 i = 0; i < Component->LayerWeights.Num(); ++i)
		{
			if (Component->LayerWeights[i].LayerInfo == Layer)
			{
				TargetIndex = i;
				break;
			}
		}
		if (bErase && TargetIndex < 0)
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
				const float Dist = std::sqrt(DX * DX + DY * DY);
				if (Dist >= Radius)
				{
					continue;
				}
				// 안쪽 원은 100%, 바깥 고리는 smoothstep으로 0까지 (UE 브러시 Falloff)
				float T = 1.0f;
				if (Dist > Inner && Radius > Inner)
				{
					T = 1.0f - (Dist - Inner) / (Radius - Inner);
					T = T * T * (3.0f - 2.0f * T);
				}
				const int32 Delta = static_cast<int32>(MaxDelta * T + 0.5f);
				if (Delta <= 0)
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
				const int32 Vertex = Y * Size + X;
				const int32 Old = Component->LayerWeights[TargetIndex].Weights[Vertex];
				const int32 New = std::clamp(bErase ? Old - Delta : Old + Delta, 0, 255);
				if (New == Old)
				{
					continue;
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

void ALandscapeProxy::SculptHeight(ELandscapeSculptTool Tool, const FVector& WorldCenter, float WorldRadius, float Falloff, float Amount, bool bInvert,
	const FVector& FlattenTargetWorld, const std::function<void(ULandscapeComponent*)>& OnBeforeModify)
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
			// 페인트와 같은 Falloff: 안쪽 원 100%, 바깥 고리는 smoothstep으로 0까지
			float T = 1.0f;
			if (Dist > Inner && Radius > Inner)
			{
				T = 1.0f - (Dist - Inner) / (Radius - Inner);
				T = T * T * (3.0f - 2.0f * T);
			}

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
	static constexpr int32 Dirs[4][2] = { { 1,0 },{ -1,0 },{ 0,1 },{ 0,-1 } };
	for (const auto& D : Dirs)
	{
		if (HasComponentAt({ Key.X + D[0], Key.Y + D[1] }))
		{
			return true;
		}
	}
	return false;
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
	
	TArray<uint16> Heights;
	Heights.SetNum(Size * Size);
	for (int32 Y = 0; Y < Size; ++Y)
	{
		for (int32 X = 0; X < Size; ++X)
		{
			uint16 Height = 0;
			const bool bOnEdge = X == 0 || Y == 0 || X == CSQ || Y == CSQ;
			if (bOnEdge && GetVertexHeight(BaseX + X, BaseY + Y, Height))
			{
				Heights[Y * Size + X] = Height;
				continue;
			}
			float Sum = 0.0f;
			float WeightSum = 0.0f;
			auto Accumulate = [&](int32 VX, int32 VY, float Distance)
				{
					uint16 EdgeHeight = 0;
					if (GetVertexHeight(VX, VY, EdgeHeight))
					{
						const float Weight = 1.0f / Distance;
						Sum += Weight * static_cast<float>(EdgeHeight);
						WeightSum += Weight;
					}
				};
			Accumulate(BaseX, BaseY + Y, static_cast<float>(X + 1));             // 왼쪽 변
			Accumulate(BaseX + CSQ, BaseY + Y, static_cast<float>(CSQ - X + 1)); // 오른쪽 변
			Accumulate(BaseX + X, BaseY, static_cast<float>(Y + 1));             // 아래 변
			Accumulate(BaseX + X, BaseY + CSQ, static_cast<float>(CSQ - Y + 1)); // 위 변
			Heights[Y * Size + X] = WeightSum > 0.0f
				? static_cast<uint16>(std::clamp(Sum / WeightSum + 0.5f, 0.0f, 65535.0f))
				: static_cast<uint16>(LandscapeDataAccess::MidValue);
		}
	}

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
		if (!TargetLayers.IsEmpty() && TargetLayers[0])
		{
			FLandscapeComponentLayerWeights& Layer = Render->LayerWeights.AddDefaulted_GetRef();
			Layer.LayerInfo = TargetLayers[0];
			Layer.Weights.SetNum(Size * Size);
			std::ranges::fill(Layer.Weights, static_cast<uint8>(255));
		}
	}
	if (Collision)
	{
		Collision->SectionBaseX = BaseX;
		Collision->SectionBaseY = BaseY;
		Collision->CollisionSizeQuads = CSQ;
		Collision->SetRelativeLocation(Offset);
	}

	UnregisterAllComponents();
	RebuildComponentReferences();
	RegisterAllComponents();

	TArray<ULandscapeComponent*> NoChangedHeights;
	RefreshHeightDerivedData({ BaseX, BaseY }, { BaseX + CSQ, BaseY + CSQ }, NoChangedHeights);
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
	RebuildComponentReferences();

	TArray<ULandscapeComponent*> NoChangedHeights;
	RefreshHeightDerivedData(Base, { Base.X + CSQ, Base.Y + CSQ }, NoChangedHeights);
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

	FIntPoint ExtMin, ExtMax;
	if (!LandscapeInfo || !GetVertexExtent(ExtMin, ExtMax))
	{
		return;
	}

	// 노멀은 ±1칸 이웃을 읽는다 → 바뀐 정점에서 1칸 안에 걸친 컴포넌트는 원본이 그대로여도 텍스처를 다시 만든다
	const FIntPoint TexMin{ DirtyMin.X - 1, DirtyMin.Y - 1 };
	const FIntPoint TexMax{ DirtyMax.X + 1, DirtyMax.Y + 1 };
	TArray<uint16> Grid;
	for (ULandscapeComponent* Component : LandscapeComponents)
	{
		if (!Component || !Component->GetHeightmap() || !Component->HasValidHeightData())
		{
			continue;
		}
		const int32 CSQ = Component->ComponentSizeQuads;
		const int32 BaseX = Component->SectionBaseX;
		const int32 BaseY = Component->SectionBaseY;
		if (BaseX > TexMax.X || BaseX + CSQ < TexMin.X || BaseY > TexMax.Y || BaseY + CSQ < TexMin.Y)
		{
			continue;
		}

		// 컴포넌트 + 1칸 테두리를 랜드스케이프 범위 안에서만 모은다.
		// 범위 밖을 채우지 않아야 가장자리 노멀이 임포트 때(전체 그리드) 만든 것과 똑같이 한쪽 차분이 된다
		const FIntPoint GridMin{ std::max(ExtMin.X, BaseX - 1), std::max(ExtMin.Y, BaseY - 1) };
		const FIntPoint GridMax{ std::min(ExtMax.X, BaseX + CSQ + 1), std::min(ExtMax.Y, BaseY + CSQ + 1) };
		const int32 W = GridMax.X - GridMin.X + 1;
		const int32 H = GridMax.Y - GridMin.Y + 1;
		Grid.SetNum(W * H);
		std::ranges::fill(Grid, static_cast<uint16>(LandscapeDataAccess::MidValue)); // 컴포넌트가 빠진 칸: 임포트 그리드와 같은 기본값
		for (int32 Y = GridMin.Y; Y <= GridMax.Y; ++Y)
		{
			for (int32 X = GridMin.X; X <= GridMax.X; ++X)
			{
				GetVertexHeight(X, Y, Grid[(Y - GridMin.Y) * W + (X - GridMin.X)]);
			}
		}
		Component->UpdateHeightmapTexture(Grid, W, H, BaseX - GridMin.X, BaseY - GridMin.Y);
	}
}

bool ALandscapeProxy::GetVertexHeight(int32 X, int32 Y, uint16& OutHeight) const
{
	if (!LandscapeInfo || ComponentSizeQuads <= 0)
	{
		return false;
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
			OutHeight = Component->HeightData[LY * (CSQ + 1) + LX];
			return true;
		}
	}
	return false;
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
		if (Cast<ULandscapeComponent>(Component) || Cast<ULandscapeHeightfieldCollisionComponent>(Component))
		{
			DestroyComponent(Component);
		}
	}

	LandscapeComponents.Empty();
	CollisionComponents.Empty();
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
}
