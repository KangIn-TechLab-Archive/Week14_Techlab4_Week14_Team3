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
inline constexpr uint32 LandscapeParamsSlot = 6;		// VF_Landscape.hlsli의 b6

inline constexpr uint32 LandscapeWeightmapSlot = 20;	// VF_Landscape.hlsli의 t20 (픽셀)
inline constexpr uint32 LandscapeLayerAlbedoSlot = 21;	// t21~t24 (픽셀)
inline constexpr uint32 LandscapeLayerNormalSlot = 25;	// t25~t28 (픽셀)
inline constexpr uint32 LandscapeLayerSamplerSlot = 4;	// s4 LinearWrap (픽셀)
inline constexpr int32 LandscapeNumLayers = 4;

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
	void Init(FVertexBuffer* VB, FIndexBuffer* IB, UTexture2D* InHeightmap, UTexture2D* InWeightmap, FConstantBuffer* InParams)
	{
		VertexBuffer = VB;
		IndexBuffer = IB;
		Heightmap = InHeightmap;
		Weightmap = InWeightmap;
		Params = InParams;
	}
	void SetIndexBuffer(FIndexBuffer* IB) { IndexBuffer = IB; }
	void SetLayerAlbedo(int32 Index, UTexture2D* Texture) { LayerAlbedo[Index] = Texture; }
	void SetLayerNormal(int32 Index, UTexture2D* Texture) { LayerNormal[Index] = Texture; }
	EVertexFactoryType GetType() const override { return EVertexFactoryType::Landscape; }
	void Bind() const override;

private:
	UTexture2D* Heightmap = nullptr;
	UTexture2D* Weightmap = nullptr;
	UTexture2D* LayerAlbedo[LandscapeNumLayers]{}; // AssetManager 소유 에셋 (삭제하지 않음)
	UTexture2D* LayerNormal[LandscapeNumLayers]{};
	FConstantBuffer* Params = nullptr;
};