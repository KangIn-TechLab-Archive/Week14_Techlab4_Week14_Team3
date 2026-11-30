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

			auto* CollisionComponent = Cast<ULandscapeHeightfieldCollisionComponent>(AddComponent(ULandscapeHeightfieldCollisionComponent::StaticClass(), std::format("LandscapeHeightfieldCollisionComponent_{}_{}", x / ComponentSizeQuads, y / ComponentSizeQuads)));
			CollisionComponent->SectionBaseX = x;
			CollisionComponent->SectionBaseY = y;
			CollisionComponent->CollisionSizeQuads = ComponentSizeQuads;
			CollisionComponent->SetRelativeLocation(Offset);
			CollisionComponent->CollisionHeightData.SetNum((ComponentSizeQuads + 1) * (ComponentSizeQuads + 1));
			for (int32 i = 0; i <= ComponentSizeQuads; ++i)
			{
				for (int32 j = 0; j <= ComponentSizeQuads; ++j)
				{
					CollisionComponent->CollisionHeightData[i * (ComponentSizeQuads + 1) + j] = HeightData[(y - MinY + i) * Stride + (x - MinX + j)];
				}
			}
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
	bool bNeedsHeightmap = false;
	bool bNeedsWeightmap = false;
	FIntPoint GridMin{ INT32_MAX, INT32_MAX };
	FIntPoint GridMax{ INT32_MIN, INT32_MIN };
	for (auto* Collision : CollisionComponents)
	{
		if (!Collision || Collision->CollisionHeightData.IsEmpty())
		{
			continue;
		}
		GridMin.X = FMath::Min(GridMin.X, Collision->SectionBaseX);
		GridMin.Y = FMath::Min(GridMin.Y, Collision->SectionBaseY);
		GridMax.X = FMath::Max(GridMax.X, Collision->SectionBaseX + Collision->CollisionSizeQuads);
		GridMax.Y = FMath::Max(GridMax.Y, Collision->SectionBaseY + Collision->CollisionSizeQuads);

		ULandscapeComponent* Render = Collision->GetRenderComponent();
		bNeedsHeightmap |= (Render && !Render->GetHeightmap());
		bNeedsWeightmap |= (Render && !Render->HasWeightmaps() && Render->LayerWeights.IsEmpty());
	}
	// 굽기를 요청했을 때만 Auto/PNG로 가중치를 만든다. 그 밖에는 저장된(칠한) 가중치가 원본이다
	const bool bBakeNow = bBakeSplatPending;
	bBakeSplatPending = false;
	bNeedsWeightmap = bNeedsWeightmap && bBakeNow;

	const bool bNeedsGrid = bNeedsHeightmap || bNeedsWeightmap;
	TArray<uint16> GridHeights;
	const int32 GridSizeX = bNeedsGrid ? GridMax.X - GridMin.X + 1 : 0;
	const int32 GridSizeY = bNeedsGrid ? GridMax.Y - GridMin.Y + 1 : 0;
	if (bNeedsGrid)
	{
		GridHeights.SetNum(GridSizeX * GridSizeY);
		std::ranges::fill(GridHeights, static_cast<uint16>(LandscapeDataAccess::MidValue));

		for (auto* Collision : CollisionComponents)
		{
			if (!Collision || Collision->CollisionHeightData.IsEmpty())
			{
				continue;
			}
			const int32 Vertices = Collision->CollisionSizeQuads + 1;
			const int32 OffsetX = Collision->SectionBaseX - GridMin.X;
			const int32 OffsetY = Collision->SectionBaseY - GridMin.Y;
			for (int32 Y = 0; Y < Vertices; ++Y)
			{
				for (int32 X = 0; X < Vertices; ++X)
				{
					GridHeights[(OffsetY + Y) * GridSizeX + (OffsetX + X)] = Collision->CollisionHeightData[Y * Vertices + X];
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
		ULandscapeHeightfieldCollisionComponent* Collision = Render ? Render->GetCollisionComponent() : nullptr;
		if (!Collision || Collision->CollisionHeightData.IsEmpty())
		{
			continue;
		}

		FBox LocalBox{
			.Min = FVector{ 0.0f, 0.0f, FLT_MAX },
			.Max = FVector{ static_cast<float>(Render->ComponentSizeQuads), static_cast<float>(Render->ComponentSizeQuads), -FLT_MAX }
		};
		for (uint16 Height : Collision->CollisionHeightData)
		{
			LocalBox.Min.Z = FMath::Min(LocalBox.Min.Z, LandscapeDataAccess::GetLocalHeight(Height));
			LocalBox.Max.Z = FMath::Max(LocalBox.Max.Z, LandscapeDataAccess::GetLocalHeight(Height));
		}
		Render->CachedLocalBox = LocalBox;
		Collision->CachedLocalBox = LocalBox;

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
