#include "EnginePCH.h"
#include "LandscapeComponent.h"
#include "LandscapeRender.h"

#include "LandscapeInfo.h"
#include "LandscapeHeightfieldCollisionComponent.h"
#include "Collision/Ray.h"
#include "LandscapeProxy.h"
#include "Render/Texture2D.h"
#include "LandscapeLayerInfoObject.h"
#include "LandscapeHeightfieldCollisionComponent.h"
#include "LandscapeDataAccess.h"
#include "Engine/PrimitiveSceneProxy.h"
#include "Engine/Scene.h"
#include "Engine/World.h"
#include <cstring>
#include <algorithm>

namespace
{
	constexpr char Base64Chars[] =
		"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

	FString EncodeBase64(const TArray<uint8>& Bytes)
	{
		FString Out;
		Out.reserve((Bytes.Num() + 2) / 3 * 4);
		for (int32 i = 0; i < Bytes.Num(); i += 3)
		{
			const bool bHas1 = i + 1 < Bytes.Num();
			const bool bHas2 = i + 2 < Bytes.Num();
			const uint32 Triple = (static_cast<uint32>(Bytes[i]) << 16)
				| (bHas1 ? static_cast<uint32>(Bytes[i + 1]) << 8 : 0u)
				| (bHas2 ? static_cast<uint32>(Bytes[i + 2]) : 0u);
			Out += Base64Chars[(Triple >> 18) & 63];
			Out += Base64Chars[(Triple >> 12) & 63];
			Out += bHas1 ? Base64Chars[(Triple >> 6) & 63] : '=';
			Out += bHas2 ? Base64Chars[Triple & 63] : '=';
		}
		return Out;
	}

	int32 DecodeBase64Char(char C)
	{
		if (C >= 'A' && C <= 'Z') return C - 'A';
		if (C >= 'a' && C <= 'z') return C - 'a' + 26;
		if (C >= '0' && C <= '9') return C - '0' + 52;
		if (C == '+') return 62;
		if (C == '/') return 63;
		return -1;
	}

	bool DecodeBase64(const FString& Text, TArray<uint8>& OutBytes)
	{
		OutBytes.Empty();
		if (Text.size() % 4 != 0)
		{
			return false;
		}
		for (size_t i = 0; i < Text.size(); i += 4)
		{
			const bool bLastGroup = (i + 4 == Text.size());
			uint32 Values[4] = {};
			int32 Pad = 0;
			for (int32 k = 0; k < 4; ++k)
			{
				const char C = Text[i + k];
				if (C == '=' && bLastGroup && k >= 2)
				{
					++Pad;
					continue;
				}
				const int32 V = DecodeBase64Char(C);
				if (V < 0 || Pad > 0)
				{
					return false;
				}
				Values[k] = static_cast<uint32>(V);
			}
			const uint32 Triple = (Values[0] << 18) | (Values[1] << 12) | (Values[2] << 6) | Values[3];
			OutBytes.Add(static_cast<uint8>(Triple >> 16));
			if (Pad < 2) OutBytes.Add(static_cast<uint8>(Triple >> 8));
			if (Pad < 1) OutBytes.Add(static_cast<uint8>(Triple));
		}
		return true;
	}
}

ULandscapeComponent::~ULandscapeComponent()
{
	// 하이트맵은 ALandscapeProxy가 전체를 하나로 갖는다. 컴포넌트는 웨이트맵만 해제한다
	ReleaseWeightmaps();
}

ULandscapeInfo* ULandscapeComponent::GetLandscapeInfo() const
{
	ALandscapeProxy* Proxy = GetLandscapeProxy();
	return Proxy ? Proxy->GetLandscapeInfo() : nullptr;
}

ALandscapeProxy* ULandscapeComponent::GetLandscapeProxy() const
{
	return Cast<ALandscapeProxy>(GetOwner());
}

FPrimitiveSceneProxy* ULandscapeComponent::CreateSceneProxy()
{
	ALandscapeProxy* Landscape = GetLandscapeProxy();
	if (!Landscape || !Landscape->GetHeightMap() || ComponentSizeQuads <= 0)
	{
		return UPrimitiveComponent::CreateSceneProxy();
	}

	if (Landscape->LODMethod == ELandscapeLODMethod::CDLOD)
	{
		return nullptr;
	}

	return new FLandscapeSceneProxy(this);
}

void ULandscapeComponent::Serialize(FStructuredArchive::FRecord Record)
{
	// ComponentSizeQuads(리플렉션)가 먼저 읽혀야 정점 수로 검증할 수 있다
	Super::Serialize(Record);

	FArchive& Ar = Record.GetUnderlyingArchive();
	const int32 NumVerts = (ComponentSizeQuads + 1) * (ComponentSizeQuads + 1);

	bool bHeightsChanged = false;
	const bool bSaveHeight = Ar.IsSaving() && HasValidHeightData();
	if (TOptional<FStructuredArchive::FSlot> HeightSlot = Record.TryEnterField("HeightData", bSaveHeight))
	{
		FString Encoded;
		if (Ar.IsSaving())
		{
			TArray<uint8> Bytes;
			Bytes.SetNum(HeightData.Num() * 2);
			std::memcpy(Bytes.GetData(), HeightData.GetData(), static_cast<size_t>(Bytes.Num()));
			Encoded = EncodeBase64(Bytes);
		}
		HeightSlot.GetValue() << Encoded;
		if (Ar.IsLoading())
		{
			TArray<uint8> Bytes;
			if (DecodeBase64(Encoded, Bytes) && Bytes.Num() == NumVerts * 2)
			{
				bHeightsChanged = HeightData.Num() != NumVerts
					|| std::memcmp(HeightData.GetData(), Bytes.GetData(), static_cast<size_t>(Bytes.Num())) != 0;
				HeightData.SetNum(NumVerts);
				std::memcpy(HeightData.GetData(), Bytes.GetData(), static_cast<size_t>(Bytes.Num()));
			}
			else
			{
				KRS_LOG(Warning, "[Landscape] Component ({}, {}): saved height data is invalid, falling back to collision data", SectionBaseX, SectionBaseY);
				HeightData.Empty();
			}
		}
	}

	// 하이트맵이 이미 만들어진 뒤에 높이를 다시 읽었다 = Undo/Redo. 씬 파일 로드 때는 아직 없어서 BuildDerivedData가 만든다
	ALandscapeProxy* OwnerProxy = GetLandscapeProxy();
	if (Ar.IsLoading() && bHeightsChanged && HasValidHeightData() && (!OwnerProxy || OwnerProxy->GetHeightMap()))
	{
		if (OwnerProxy)
		{
			OwnerProxy->OnComponentHeightsChanged(this);
		}
		else
		{
			UpdateCollisionHeightData();
			UpdateCachedLocalBox();
		}
	}

	// 저장: 칠해진 레이어만 (전부 0인 레이어는 채널도 안 받으므로 저장할 필요가 없다)
	TArray<const FLandscapeComponentLayerWeights*> ToSave;
	if (Ar.IsSaving())
	{
		for (const FLandscapeComponentLayerWeights& Layer : LayerWeights)
		{
			const bool bPainted = std::any_of(Layer.Weights.begin(), Layer.Weights.end(), [](uint8 W) { return W != 0; });
			if (Layer.LayerInfo && Layer.Weights.Num() == NumVerts && bPainted)
			{
				ToSave.Add(&Layer);
			}
		}
	}

	// 예전 씬에는 이 필드가 없다 → 그대로 두면 BuildDerivedData가 Auto/PNG로 만든다
	TOptional<FStructuredArchive::FSlot> Slot = Record.TryEnterField("LayerWeightData", true);
	if (Ar.IsLoading())
		bHasSerializedLayerWeights = Slot.IsSet();
	if (!Slot.IsSet())
	{
		return;
	}

	int32 Num = Ar.IsSaving() ? ToSave.Num() : 0;
	FStructuredArchive::FArray Array = Slot.GetValue().EnterArray(Num);
	if (Ar.IsLoading())
	{
		LayerWeights.Empty();
	}

	for (int32 i = 0; i < Num; ++i)
	{
		FStructuredArchive::FRecord LayerRecord = Array.EnterElement().EnterRecord();
		UObject* Info = Ar.IsSaving() ? ToSave[i]->LayerInfo : nullptr;
		FString Encoded = Ar.IsSaving() ? EncodeBase64(ToSave[i]->Weights) : FString{};
		LayerRecord << SA_VALUE("Layer", Info);
		LayerRecord << SA_VALUE("Weights", Encoded);

		if (Ar.IsLoading())
		{
			ULandscapeLayerInfoObject* LayerInfo = Cast<ULandscapeLayerInfoObject>(Info);
			TArray<uint8> Weights;
			if (!LayerInfo || !DecodeBase64(Encoded, Weights) || Weights.Num() != NumVerts)
			{
				KRS_LOG(Warning, "[Landscape] Component ({}, {}): saved layer weight {} is invalid, skipped", SectionBaseX, SectionBaseY, i);
				continue;
			}
			FLandscapeComponentLayerWeights& Layer = LayerWeights.AddDefaulted_GetRef();
			Layer.LayerInfo = LayerInfo;
			Layer.Weights = std::move(Weights);
		}
	}

	// 이미 웨이트맵이 있는 컴포넌트에 값을 다시 읽었다 = Undo/Redo. 씬 파일 로드 때는 아직 없어서 BuildDerivedData가 만든다
	if (Ar.IsLoading() && bWeightmapsBuilt)
	{
		UpdateWeightmapsFromLayerWeights();
	}
}

FLandscapeComponentLayerWeights* ULandscapeComponent::FindLayerWeights(const ULandscapeLayerInfoObject* LayerInfo)
{
	for (FLandscapeComponentLayerWeights& Layer : LayerWeights)
	{
		if (Layer.LayerInfo == LayerInfo)
		{
			return &Layer;
		}
	}
	return nullptr;
}

int32 ULandscapeComponent::FindOrAddLayerWeightsIndex(ULandscapeLayerInfoObject* LayerInfo)
{
	for (int32 i = 0; i < LayerWeights.Num(); ++i)
	{
		if (LayerWeights[i].LayerInfo == LayerInfo)
		{
			return i;
		}
	}
	FLandscapeComponentLayerWeights& Layer = LayerWeights.AddDefaulted_GetRef();
	Layer.LayerInfo = LayerInfo;
	Layer.Weights.SetNum((ComponentSizeQuads + 1) * (ComponentSizeQuads + 1));
	std::fill(Layer.Weights.begin(), Layer.Weights.end(), static_cast<uint8>(0));
	return LayerWeights.Num() - 1;
}

void ULandscapeComponent::UpdateWeightmapsFromLayerWeights()
{
	if (UWorld* World = GetWorld())
		World->GetNavigationSystem().MarkBakeInputsDirty();

	const int32 Size = ComponentSizeQuads + 1;
	const int32 NumVerts = Size * Size;

	// 할당이 그대로 쓸 수 있는가: 칠해진 레이어가 전부 채널을 갖고 있고, 채널을 가진 레이어가 전부 남아 있어야 한다
	bool bAllocationValid = bWeightmapsBuilt;
	for (const FLandscapeComponentLayerWeights& Layer : LayerWeights)
	{
		if (!bAllocationValid)
		{
			break;
		}
		if (!Layer.LayerInfo || Layer.Weights.Num() != NumVerts)
		{
			continue;
		}
		const bool bPainted = std::any_of(Layer.Weights.begin(), Layer.Weights.end(), [](uint8 W) { return W != 0; });
		const bool bAllocated = std::any_of(WeightmapLayerAllocations.begin(), WeightmapLayerAllocations.end(),
			[&Layer](const FWeightmapLayerAllocationInfo& Allocation) { return Allocation.LayerInfo == Layer.LayerInfo; });
		bAllocationValid = !bPainted || bAllocated;
	}
	for (const FWeightmapLayerAllocationInfo& Allocation : WeightmapLayerAllocations)
	{
		const FLandscapeComponentLayerWeights* Layer = bAllocationValid ? FindLayerWeights(Allocation.LayerInfo) : nullptr;
		if (!Layer || Layer->Weights.Num() != NumVerts)
		{
			bAllocationValid = false;
			break;
		}
	}

	if (bAllocationValid)
	{
		// 빠른 경로: 같은 텍스처에 픽셀만 다시 올린다 (프록시·버텍스 팩토리는 같은 텍스처를 계속 가리킨다)
		for (int32 TextureIndex = 0; TextureIndex < WeightmapTextures.Num(); ++TextureIndex)
		{
			std::vector<uint8> Pixels(static_cast<size_t>(NumVerts) * 4, 0);
			for (const FWeightmapLayerAllocationInfo& Allocation : WeightmapLayerAllocations)
			{
				if (Allocation.WeightmapTextureIndex != TextureIndex)
				{
					continue;
				}
				const TArray<uint8>& Weights = FindLayerWeights(Allocation.LayerInfo)->Weights;
				for (int32 i = 0; i < NumVerts; ++i)
				{
					Pixels[static_cast<size_t>(i) * 4 + Allocation.WeightmapTextureChannel] = Weights[i];
				}
			}
			if (WeightmapTextures[TextureIndex])
			{
				WeightmapTextures[TextureIndex]->UpdateDynamicPixels(Pixels.data(), static_cast<uint32>(Size) * 4u);
			}
		}
		if (ALandscapeProxy* Landscape = GetLandscapeProxy())
		{
			Landscape->UpdateCDLODWeightmapRegion(this);
		}
		return;
	}

	// 느린 경로: 프록시가 옛 텍스처를 가리키지 않도록 렌더 상태를 먼저 내리고, 텍스처를 다시 만든 뒤 다시 올린다
	const bool bHadRenderState = IsRenderStateCreated();
	if (bHadRenderState)
	{
		DestroyRenderState();
	}
	RebuildWeightmapTextures();
	if (bHadRenderState)
	{
		CreateRenderState();
	}
	// CDLOD 전체 웨이트맵: 텍스처는 그대로 두고 이 영역(필요하면 채널 할당까지)만 다시 올린다
	if (ALandscapeProxy* Landscape = GetLandscapeProxy())
	{
		Landscape->UpdateCDLODWeightmapRegion(this);
	}
}

void ULandscapeComponent::RecreateRenderState()
{
	if (IsRenderStateCreated())
	{
		DestroyRenderState();
		CreateRenderState();
	}
}

bool ULandscapeComponent::LineTraceComponentLocal(const FRay& LocalRay, float& OutT, FVector* OutWorldNormal)
{
	if (!CollisionComponentRef) return false;

	const FMatrix LocalToWorld = GetWorldMatrix();
	const FRay WorldRay{ LocalToWorld.TransformPosition(LocalRay.Origin), LocalToWorld.TransformVector(LocalRay.Direction) };
	return CollisionComponentRef->RaycastHeightfield(WorldRay, OutT, OutWorldNormal);
}

void ULandscapeComponent::OnRegister()
{
	BodyInstance.SetCollisionProfile(ECollisionProfile::NoCollision);
	Super::OnRegister();
	if (ULandscapeInfo* Info = GetLandscapeInfo())
	{
		Info->RegisterActorComponent(this);
	}
}

void ULandscapeComponent::OnUnregister()
{
	if (ULandscapeInfo* Info = GetLandscapeInfo())
	{
		Info->UnregisterActorComponent(this);
	}
	Super::OnUnregister();
}

void ULandscapeComponent::ReleaseWeightmaps()
{
	for (UTexture2D* Texture : WeightmapTextures)
	{
		delete Texture;
	}
	WeightmapTextures.Empty();
	WeightmapLayerAllocations.Empty();
	bWeightmapsBuilt = false;
}

void ULandscapeComponent::UpdateCollisionHeightData()
{
	if (!CollisionComponentRef || !HasValidHeightData())
	{
		return;
	}

	if (CollisionMipLevel != 0)
	{
		KRS_LOG(Warning, "[Landscape] Component ({}, {}): CollisionMipLevel {} is not supported yet, using 0", SectionBaseX, SectionBaseY, CollisionMipLevel);
	}
	CollisionComponentRef->CollisionSizeQuads = ComponentSizeQuads;
	CollisionComponentRef->CollisionHeightData = HeightData;
}

void ULandscapeComponent::UpdateCachedLocalBox()
{
	if (!HasValidHeightData())
	{
		return;
	}
	const auto [MinIt, MaxIt] = std::minmax_element(HeightData.begin(), HeightData.end());
	const float Size = static_cast<float>(ComponentSizeQuads);
	CachedLocalBox = FBox{
		.Min = FVector{ 0.0f,0.0f,LandscapeDataAccess::GetLocalHeight(*MinIt) },
		.Max = FVector{ Size, Size,LandscapeDataAccess::GetLocalHeight(*MaxIt) }
	};
	if (CollisionComponentRef)
	{
		CollisionComponentRef->CachedLocalBox = CachedLocalBox;
	}
}

void ULandscapeComponent::MarkBoundsDirty()
{
	FPrimitiveSceneProxy* Proxy = GetSceneProxy();
	if (Proxy && Proxy->GetScene())
	{
		Proxy->GetScene()->MarkDirty(Proxy);
	}
}

void ULandscapeComponent::RebuildWeightmapTextures()
{
	ReleaseWeightmaps();

	const int32 Size = ComponentSizeQuads + 1;
	const int32 NumVerts = Size * Size;
	TArray<const FLandscapeComponentLayerWeights*> UsedLayers;
	for (const FLandscapeComponentLayerWeights& Layer : LayerWeights)
	{
		if (!Layer.LayerInfo || Layer.Weights.Num() != NumVerts)
		{
			continue;
		}
		const bool bPainted = std::any_of(Layer.Weights.begin(), Layer.Weights.end(), [](uint8 W) { return W != 0; });
		if (!bPainted)
		{
			continue;
		}
		if (UsedLayers.Num() >= LandscapeMaxComponentLayers)
		{
			KRS_LOG(Warning, "[Landscape] Component ({}, {}) uses more than {} layers, extra layers are dropped",
				SectionBaseX, SectionBaseY, LandscapeMaxComponentLayers);
			break;
		}
		UsedLayers.Add(&Layer);
	}

	const int32 NumTextures = (UsedLayers.Num() + 3) / 4;
	for (int32 TextureIndex = 0; TextureIndex < NumTextures; ++TextureIndex)
	{
		std::vector<uint8> Pixels(static_cast<size_t>(NumVerts) * 4, 0);
		for (int32 Channel = 0; Channel < 4; ++Channel)
		{
			const int32 LayerIndex = TextureIndex * 4 + Channel;
			if (LayerIndex >= UsedLayers.Num())
			{
				break;
			}
			const TArray<uint8>& Weights = UsedLayers[LayerIndex]->Weights;
			for (int32 i = 0; i < NumVerts; ++i)
			{
				Pixels[static_cast<size_t>(i) * 4 + Channel] = Weights[i];
			}

			FWeightmapLayerAllocationInfo& Allocation = WeightmapLayerAllocations.AddDefaulted_GetRef();
			Allocation.LayerInfo = UsedLayers[LayerIndex]->LayerInfo;
			Allocation.WeightmapTextureIndex = static_cast<uint8>(TextureIndex);
			Allocation.WeightmapTextureChannel = static_cast<uint8>(Channel);
		}
		WeightmapTextures.Add(LandscapeRender::CreateWeightmapTexture(Pixels, Size));
	}
	bWeightmapsBuilt = true;
}
