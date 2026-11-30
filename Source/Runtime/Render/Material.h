#pragma once

#include "MaterialInterface.h"
#include "Render/Buffer.h"
#include "Render/ImportedMaterialProperties.h"
#include "RenderResourceManager.h"
#include "Render/RenderStates.h"
#include "Render/Texture2D.h"
#include "Material.generated.h"

class FShader;
class UMaterialInstanceDynamic;

enum class EMaterialParamLayout
{
	None,
	StaticMesh,
	Billboard
};

enum class EMaterialUsage : uint32
{
	None = 0,
	StaticMesh = 1u << 0,
	SkeletalMesh = 1u << 1,
	ParticleSprite = 1u << 2,
	ParticleMesh = 1u << 3,
	ParticleBeamTrail = 1u << 4
};

enum class EMaterialExpressionType : uint8
{
	Constant = 0,
	Constant2Vector = 1,
	Constant3Vector = 2,
	Constant4Vector = 3,
	ScalarParameter = 4,
	VectorParameter = 5,
	TextureSample = 6,
	TextureCoordinate = 7,
	Add = 8,
	Multiply = 9,
	Lerp = 10,
	OneMinus = 11,
	MaterialOutput = 12,
	Subtract = 13,
	Divide = 14,
	Clamp = 15,
	Power = 16,
	Abs = 17,
	Frac = 18,
	Sine = 19,
	Min = 20,
	Max = 21,
	AppendVector = 22,
	ComponentMask = 23,
	DotProduct = 24,
	Normalize = 25,
	TextureSampleParameter2D = 26,
	Time = 27,
	VertexColor = 28,
	WorldPosition = 29,
	CameraVectorWS = 30,
	VertexNormalWS = 31,
	Custom = 32,
	Saturate = 33,
	Panner = 34,
	Fresnel = 35,
	Cosine = 36,
	Floor = 37,
	Distance = 38,
	Length = 39,
	CrossProduct = 40,
	Desaturation = 41,
	SphereMask = 42,
	ConstantBiasScale = 43,
	Rotator = 44,
	Step = 45,
	Noise = 46,
	// Landscape 전용 (ScalarValue = 레이어 번호 0~3: 잔디/흙/바위/눈). 다른 VF에서는 기본값을 낸다
	LandscapeLayerWeight = 47, // 입력 Base, Layer → Base + Layer * 가중치 (UE LandscapeLayerWeight)
	LandscapeLayerSample = 48, // float: 레이어 가중치 (UE LandscapeLayerSample)
	LandscapeLayerCoords = 49, // float2: 레이어 타일링 UV. VectorValue = (MappingScale(쿼드, 0이면 액터 설정), Rotation(도), PanU, PanV)
	LandscapeLayerBlend = 50,  // 입력 레이어 4개 + 높이 4개. VectorValue = 레이어별 블렌드 모드 (0 Weight, 1 Alpha, 2 Height)
	Count = 51
};

enum class EMaterialValueType : uint8
{
	Scalar,
	Vector2,
	Vector3,
	Vector4,
	Texture2D,
	Unknown
};

struct FMaterialExpressionNode
{
	int32 Id = 0;
	EMaterialExpressionType Type = EMaterialExpressionType::Constant;
	FVector2 Position = FVector2(0.0f, 0.0f);
	float ScalarValue = 0.0f;
	FVector4 VectorValue = FVector4(0.0f, 0.0f, 0.0f, 0.0f);
	FString ParameterName;
	FString ParameterGroup = "Default";
	FString TexturePath;
	int32 CoordinateIndex = 0;
	uint8 ComponentMask = 0x01;
	FString CustomCode = "cross(A, B)";
	EMaterialValueType CustomOutputType = EMaterialValueType::Vector3;
	bool bSRGB = true;
};

struct FMaterialExpressionConnection
{
	int32 OutputNodeId = 0;
	int32 OutputPin = 0;
	int32 InputNodeId = 0;
	int32 InputPin = 0;
};

struct FMaterialGraphParameter
{
	FString Name;
	EMaterialExpressionType Type = EMaterialExpressionType::ScalarParameter;
	float ScalarValue = 0.0f;
	FVector4 VectorValue = FVector4(0.0f, 0.0f, 0.0f, 0.0f);
};

inline constexpr int32 MaxMaterialGraphParameters = 16;
inline constexpr int32 MaxMaterialGraphTextures = 12;

// 그래프 텍스처 i의 셰이더 레지스터. t2~t7 다음(t8~t28)은 라이트/섀도/GPUScene/랜드스케이프가 쓰므로 7번째부터 t29~로 넘긴다
inline constexpr uint32 GetMaterialGraphTextureSlot(int32 Index)
{
	return Index < 6 ? 2u + static_cast<uint32>(Index) : 29u + static_cast<uint32>(Index - 6);
}

// 머티리얼 그래프 Landscape 노드의 레이어 이름 (UE: 노드가 레이어를 이름으로 참조)
namespace LandscapeMaterialLayers
{
	// 이름을 비워 둔 예전 노드(레이어 번호 0~3만 저장)를 위한 기본 이름
	inline constexpr const char* DefaultNames[4] = { "Grass", "Dirt", "Rock", "Snow" };

	// Sample/Weight: ParameterName (비면 ScalarValue 번호의 기본 이름).
	// Blend: ParameterName = "이름0,이름1,이름2,이름3" 중 BlendLayer번째 (비면 기본 이름)
	FString GetNodeLayerName(const FMaterialExpressionNode& Node, int32 BlendLayer = 0);
	void SetBlendLayerName(FMaterialExpressionNode& Node, int32 BlendLayer, const FString& Name);
}

struct FStaticMeshMaterialParams
{
	FVector4 BaseColor;
	FVector2 UVOffset;
	FVector2 TextureFlags;
	FVector2 UVTiling;
	FVector2 WorldUVTileSize;
	FVector4 Emissive;
	FVector4 SpecularColorShininess;
	FVector4 WorldUVParams;
};
static_assert(sizeof(FStaticMeshMaterialParams) == 96);

UCLASS()
class UMaterial : public UMaterialInterface
{
	GENERATED_BODY()

public:
	UMaterial() : SortID(NextSortID++) {}
	virtual ~UMaterial() override = default;

	uint32 UsageFlags = static_cast<uint32>(EMaterialUsage::StaticMesh);

	bool HasUsage(EMaterialUsage Usage) const
	{
		return (UsageFlags & static_cast<uint32>(Usage)) != 0;
	}

	void SetUsage(EMaterialUsage Usage, bool bEnabled)
	{
		const uint32 Flag = static_cast<uint32>(Usage);
		if (bEnabled)
		{
			UsageFlags |= Flag;
		}
		else
		{
			UsageFlags &= ~Flag;
		}
	}

	bool HasGraphOutput() const
	{
		for (const FMaterialExpressionConnection& Connection : ExpressionConnections)
		{
			if (Connection.InputNodeId == OutputNodeId)
			{
				return true;
			}
		}
		return false;
	}

	bool HasOpacityMask() const
	{
		for (const FMaterialExpressionConnection& Connection : ExpressionConnections)
		{
			if (Connection.InputNodeId == OutputNodeId && Connection.InputPin == 7)
			{
				return true;
			}
		}
		return false;
	}

	EMaterialParamLayout ParamLayout = EMaterialParamLayout::None;
	FShaderProgram* Shader = nullptr;
	TArray<UTexture2D*> Textures;
	TArray<FMaterialExpressionNode> ExpressionNodes;
	TArray<FMaterialExpressionConnection> ExpressionConnections;
	int32 OutputNodeId = 0;
	bool bLegacyGraphMigrated = false;

	void EnsureDefaultGraph();
	void GetReachableExpressionNodeIds(TArray<int32>& OutNodeIds) const;
	uint64 ComputeGraphSignature() const;
	bool GetCachedGraphHash(uint64 Signature, FString& OutHash, bool& OutValid, FString& OutError) const;
	void SetCachedGraphHash(uint64 Signature, const FString& InHash, bool bInValid, const FString& InError) const;

	// 렌더 경로 전용: 그래프 시그니처 확인을 렌더 프레임마다 한 번만 한다 (같은 머티리얼을 쓰는 섹션 수천 개가 매번 해시하지 않게)
	void EnsureGraphCacheThisFrame() const;
	// 렌더 경로 전용: 파라미터 레이아웃을 복사 없이 참조로 준다
	const TArray<FMaterialGraphParameter>& GetGraphParameterLayoutRef() const;
	// 이미 만든 그래프 셰이더를 (PSO, 조명 모델, 정점 형식)으로 찾는다. 그래프가 바뀌면 비워진다
	FShaderProgram* FindCachedGraphProgram(EPSOType PSO, ELightingModel LightingModel, EVertexFactoryType VFType) const;
	void AddCachedGraphProgram(EPSOType PSO, ELightingModel LightingModel, EVertexFactoryType VFType, FShaderProgram* Program) const;
	// 렌더 프레임(뷰) 시작에 한 번 부른다. 다음 EnsureGraphCacheThisFrame이 그래프가 바뀌었는지 다시 확인한다
	static void BeginGraphCacheFrame() { ++GraphCacheFrame; }

	int32 GetExpressionInputPinCount(EMaterialExpressionType Type) const;
	int32 GetExpressionOutputPinCount(EMaterialExpressionType Type) const;
	const char* GetExpressionInputPinName(EMaterialExpressionType Type, int32 PinIndex) const;
	const char* GetExpressionOutputPinName(EMaterialExpressionType Type, int32 PinIndex) const;

	EMaterialValueType GetExpressionOutputType(int32 NodeId, int32 OutputPin = 0) const;
	void GetGraphParameterLayout(TArray<FMaterialGraphParameter>& OutParameters) const;
	// Landscape 노드가 참조하는 레이어 이름 (노드 순서, 중복 제거, 최대 LandscapeMaxGraphLayers). 배열 인덱스 = 셰이더 레이어 슬롯
	void GetLandscapeLayerNames(TArray<FString>& OutNames) const;

	bool ConnectExpressionPins(int32 OutNodeId, int32 OutputPin, int32 InNodeId, int32 InputPin, FString& OutError);
	bool ValidateExpressionGraph(FString& OutError) const;

	TUniquePtr<FConstantBuffer> ParamBuffer;
	EPSOType PSOType = EPSOType::StaticMesh_Opaque;
	EBlendState BlendState = EBlendState::Opaque;
	EDepthStencilState DepthStencilState = EDepthStencilState::Default;
	ESamplerState SamplerState = ESamplerState::LinearClamp;

	FVector4 BaseColor = FVector4(1, 1, 1, 1);
	FVector SpecularColor = FVector(1.0f, 1.0f, 1.0f);
	float Shininess = 32.0f;
	FVector2 UVScrollSpeed = FVector2(0.0f, 0.0f);
	bool bFlipNormalY = false;
	bool bAlphaMasked = false;

	bool bIsInstance = false;
	const UMaterial* Parent = nullptr;
	static UMaterial* CreateInstance(const UMaterial* Source);
	const UMaterial* GetBaseAsset() const;

	float SpecularFactor = 1.0f;
	FVector EmissiveColor = FVector(0.0f, 0.0f, 0.0f);
	float EmissiveFactor = 1.0f;
	FVector2 UVTiling = FVector2(1.0f, 1.0f);
	FVector2 WorldUVTileSize = FVector2(0.0f, 0.0f);
	bool bWorldUVLocalSpace = false;
	ELightingModel ShadingModel = ELightingModel::Phong;
	bool bOverrideShadingModel = false;

	void SetBlendState(EBlendState InBlendState);
	UMaterial* GetBaseMaterial() const override { return const_cast<UMaterial*>(this); }
	void GetRenderProxy(FMaterialRenderProxy& OutProxy) const override;

	EPSOType GetPSOType() const override { return PSOType; }
	EBlendState GetBlendState() const override { return BlendState; }
	ESamplerState GetSamplerState() const override { return SamplerState; }
	uint16 GetSortID() const override { return SortID; }
	void ApplyImportedProperties(const FImportedMaterialProperties& Properties);

	static UMaterialInstanceDynamic* CreateDynamicInstance(UMaterialInterface* Parent);
	static UMaterial* GetOrCreateDissolveParent(UMaterial* SourceMat);

	static json SaveMaterial(const UMaterialInterface* Material);
	static UMaterialInterface* LoadMaterial(const json& In);

	const uint16 SortID;

	using Super::Serialize;
	virtual void Serialize(FStructuredArchive::FRecord Record) override;
	static void SerializeMaterialReference(FStructuredArchive::FSlot Slot, UMaterialInterface*& Material);

	void CopySettingsFrom(const UMaterial& Source);
	void InitializeRenderResources(const UMaterial& Template);

private:
	void EnsureGraphCache() const;

	mutable uint64 CachedGraphSignature = 0;
	mutable bool bGraphCacheValid = false;
	mutable bool bCachedGraphHashValid = false;
	mutable bool bCachedGraphCompiledOk = false;
	mutable FString CachedGraphHash;
	mutable FString CachedGraphError;
	mutable TArray<int32> CachedReachableNodeIds;
	mutable TArray<FMaterialGraphParameter> CachedGraphParameters;
	mutable TArray<int32> CachedGraphTextureNodeIds;
	mutable TArray<UTexture2D*> CachedGraphTextures;

	struct FCachedGraphProgram
	{
		EPSOType PSO;
		ELightingModel LightingModel;
		EVertexFactoryType VFType;
		FShaderProgram* Program;
	};
	mutable TArray<FCachedGraphProgram> CachedGraphPrograms; // 그래프 시그니처가 바뀌면 EnsureGraphCache가 비운다
	mutable uint64 GraphSignatureCheckedFrame = 0;
	inline static uint64 GraphCacheFrame = 1;

	inline static uint16 NextSortID = 0;
};
