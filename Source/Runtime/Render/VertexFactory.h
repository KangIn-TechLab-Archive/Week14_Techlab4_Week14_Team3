#pragma once

#include <d3d11.h>
#include <span>
#include "Core/Types.h"

class FVertexBuffer;
class FIndexBuffer;
class FStructuredBuffer;
class FConstantBuffer; 
class UTexture2D;

inline constexpr uint32 BoneMatrixBufferSlot = 14; // GpuSkinCommon.hlsli의 t14
inline constexpr uint32 SkinDeformBufferSlot = 15; // 정점 변형 델타 버퍼 슬롯

inline constexpr uint32 LandscapeHeightmapSlot = 19;	// VF_Landscape.hlsli의 t19
inline constexpr uint32 LandscapeNormalMapSlot = 20;	// VF_Landscape.hlsli의 t20
inline constexpr uint32 LandscapeParamsSlot = 6;		// VF_Landscape.hlsli의 b6
inline constexpr uint32 LandscapeNormalSamplerSlot = 4;	// VF_LandscapeCDLOD.hlsli의 s4 (픽셀 노멀 샘플링)

inline constexpr uint32 LandscapeWeightmapSlot = 21;	// VF_Landscape.hlsli의 t21~t22 (픽셀). 웨이트맵 텍스처 최대 2장 (t20은 노멀맵)
inline constexpr uint32 LandscapeHoleMaskSlot = 23;
inline constexpr uint32 LandscapeSectionDataSlot = 24;	// VF_Landscape.hlsli의 t24 (정점·픽셀). 섹션별 데이터 StructuredBuffer
// 랜드스케이프가 아닌 VF의 머티리얼 그래프 셰이더가 읽는 b6: uint4(그릴 레이어 슬롯, 매직). 레이어 썸네일 전용
inline constexpr uint32 LandscapeLayerPreviewSlot = 6;
inline constexpr uint32 LandscapeLayerPreviewMagic = 0x4C4C5056u; // 'LLPV'
inline constexpr int32 LandscapeMaxWeightmaps = 2;
inline constexpr int32 LandscapeMaxComponentLayers = LandscapeMaxWeightmaps * 4; // 컴포넌트당 칠할 수 있는 레이어 수
inline constexpr int32 LandscapeMaxGraphLayers = 8; // 머티리얼 그래프 하나가 이름으로 참조할 수 있는 레이어 수

enum class EVertexFactoryType : uint8
{
	Local,
	GpuSkin,
	MeshParticle,
	SpriteParticle,
	Trail,
	GpuSpriteParticle,
	GpuMeshParticle,
	Landscape,
	LandscapeCDLOD,
	Count
};

struct FVertexFactoryTypeInfo
{
	const char* Name;
	const char* Define;
	// 비어 있으면 전용 셰이더가 입력을 직접 정의한다
	std::span<const D3D11_INPUT_ELEMENT_DESC> Elements;
};

const FVertexFactoryTypeInfo& GetVertexFactoryTypeInfo(EVertexFactoryType Type);

// 정점 스트림의 레이아웃과 바인딩을 맡는다. 패스는 정점 타입을 몰라도 된다
class FVertexFactory
{
public:
	virtual ~FVertexFactory() = default;
	virtual EVertexFactoryType GetType() const = 0;
	virtual void Bind() const;

	FIndexBuffer* GetIndexBuffer() const { return IndexBuffer; }
	bool IsValid() const { return VertexBuffer && IndexBuffer; }

protected:
	FVertexBuffer* VertexBuffer = nullptr;
	FIndexBuffer* IndexBuffer = nullptr;
};

class FLocalVertexFactory : public FVertexFactory
{
public:
	void Init(FVertexBuffer* VB, FIndexBuffer* IB) { VertexBuffer = VB; IndexBuffer = IB; }
	EVertexFactoryType GetType() const override { return EVertexFactoryType::Local; }
};

class FGpuSkinVertexFactory : public FVertexFactory
{
public:
	void Init(FVertexBuffer* VB, FIndexBuffer* IB, const FStructuredBuffer* Bones)
	{
		VertexBuffer = VB;
		IndexBuffer = IB;
		BoneBuffer = Bones;
	}
	void SetDeformBuffer(const FStructuredBuffer* InDeformBuffer) { DeformBuffer = InDeformBuffer; }
	EVertexFactoryType GetType() const override { return EVertexFactoryType::GpuSkin; }
	void Bind() const override;

private:
	const FStructuredBuffer* BoneBuffer = nullptr;
	const FStructuredBuffer* DeformBuffer = nullptr;
};

class FInstancedVertexFactory : public FVertexFactory
{
public:
	void Init(FVertexBuffer* VB, FIndexBuffer* IB, FVertexBuffer* Instances)
	{
		VertexBuffer = VB;
		IndexBuffer = IB;
		InstanceBuffer = Instances;
	}
	void Bind() const override;

protected:
	FVertexBuffer* InstanceBuffer = nullptr;
};

class FMeshParticleVertexFactory : public FInstancedVertexFactory
{
public:
	EVertexFactoryType GetType() const override { return EVertexFactoryType::MeshParticle; }
};

class FSpriteParticleVertexFactory : public FInstancedVertexFactory
{
public:
	EVertexFactoryType GetType() const override { return EVertexFactoryType::SpriteParticle; }
};

// 빔, 리본 공용. 정점이 이미 월드 좌표이고 인스턴싱하지 않는다
class FTrailVertexFactory : public FVertexFactory
{
public:
	void Init(FVertexBuffer* VB, FIndexBuffer* IB) { VertexBuffer = VB; IndexBuffer = IB; }
	EVertexFactoryType GetType() const override { return EVertexFactoryType::Trail; }
};

class FGpuSpriteParticleVertexFactory : public FVertexFactory
{
public:
	void Init(FVertexBuffer* VB, FIndexBuffer* IB, const FStructuredBuffer* InParticleBuffer)
	{
		VertexBuffer = VB;
		IndexBuffer = IB;
		ParticleBuffer = InParticleBuffer;
	}
	EVertexFactoryType GetType() const override { return EVertexFactoryType::GpuSpriteParticle; }
	void Bind() const override;

private:
	const FStructuredBuffer* ParticleBuffer = nullptr;
};

class FGpuMeshParticleVertexFactory : public FVertexFactory
{
public:
	void Init(FVertexBuffer* VB, FIndexBuffer* IB, const FStructuredBuffer* InParticleBuffer)
	{
		VertexBuffer = VB;
		IndexBuffer = IB;
		ParticleBuffer = InParticleBuffer;
	}
	EVertexFactoryType GetType() const override { return EVertexFactoryType::GpuMeshParticle; }
	void Bind() const override;

private:
	const FStructuredBuffer* ParticleBuffer = nullptr;
};

class FLandscapeVertexFactory : public FVertexFactory
{
public:
	void Init(FVertexBuffer* VB, FIndexBuffer* IB, UTexture2D* InHeightmap, UTexture2D* InNormalMap, const TArray<UTexture2D*>& InWeightmaps, FConstantBuffer* InParams)
	{
		VertexBuffer = VB;
		IndexBuffer = IB;
		Heightmap = InHeightmap;
		NormalMap = InNormalMap;
		for (int32 i = 0; i < LandscapeMaxWeightmaps; ++i)
		{
			Weightmaps[i] = InWeightmaps.IsValidIndex(i) ? InWeightmaps[i] : nullptr;
		}
		Params = InParams;
	}
	void SetWeightmaps(const TArray<UTexture2D*>& InWeightmaps)
	{
		for (int32 i = 0; i < LandscapeMaxWeightmaps; ++i)
		{
			Weightmaps[i] = InWeightmaps.IsValidIndex(i) ? InWeightmaps[i] : nullptr;
		}
	}
	void SetIndexBuffer(FIndexBuffer* IB) { IndexBuffer = IB; }
	EVertexFactoryType GetType() const override { return EVertexFactoryType::Landscape; }
	void Bind() const override;

protected:
	UTexture2D* Heightmap = nullptr;
	UTexture2D* NormalMap = nullptr;
	UTexture2D* Weightmaps[LandscapeMaxWeightmaps]{}; // 컴포넌트 소유
	FConstantBuffer* Params = nullptr;
};

class FLandscapeCDLODVertexFactory : public FLandscapeVertexFactory
{
public:
	void InitInstances(FVertexBuffer* InNodes) { NodeBuffer = InNodes; }
	void InitHoleMask(UTexture2D* InHoleMask) { HoleMask = InHoleMask; }
	EVertexFactoryType GetType() const override { return EVertexFactoryType::LandscapeCDLOD; }
	void Bind() const override;

private:
	FVertexBuffer* NodeBuffer = nullptr;
	UTexture2D* HoleMask = nullptr;
};