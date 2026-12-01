#ifndef GPU_SCENE_COMMON_HLSLI
#define GPU_SCENE_COMMON_HLSLI

#if VF_LANDSCAPE_CDLOD
#include "LandscapeCDLODCommon.hlsli"
#endif

struct FPrimitiveSceneData
{
	matrix LocalToWorld;
	matrix NormalMatrix;
	float4 Flags;
};

#if VF_LANDSCAPE
// 랜드스케이프 섹션 슬롯 (GPUScene Flags.w). LoadScenePrimitive가 채우고 VF_Landscape의 VF_GetIntermediates가 읽는다
static uint GLandscapeSectionIndex = 0u;
#endif

StructuredBuffer<FPrimitiveSceneData> PrimitiveSceneData : register(t17);
StructuredBuffer<uint> InstancePrimitiveIds : register(t18);

cbuffer DrawBatchConstants : register(b5)
{
	uint StartInstance;
	uint HeatmapWireMode;
	uint2 DrawBatchPad;
};

uint LoadScenePrimitiveId(uint InstanceId)
{
#if VF_MESH_PARTICLE || VF_LANDSCAPE_CDLOD
	return 0u;
#else
	return InstancePrimitiveIds[StartInstance + InstanceId];
#endif
}

FPrimitiveSceneData LoadPrimitiveSceneData(uint InstanceId)
{
	const uint PrimitiveId = InstancePrimitiveIds[StartInstance + InstanceId];
	return PrimitiveSceneData[PrimitiveId];
}

FPrimitiveSceneData LoadScenePrimitive(uint InstanceId)
{
#if VF_MESH_PARTICLE
	FPrimitiveSceneData Result;
	Result.LocalToWorld = float4x4(
		1.0f, 0.0f, 0.0f, 0.0f,
		0.0f, 1.0f, 0.0f, 0.0f,
		0.0f, 0.0f, 1.0f, 0.0f,
		0.0f, 0.0f, 0.0f, 1.0f);
	Result.NormalMatrix = Result.LocalToWorld;
	Result.Flags = float4(1.0f, 0.0f, 0.0f, 0.0f);
	return Result;
#elif VF_LANDSCAPE_CDLOD
	FPrimitiveSceneData Result;
	Result.LocalToWorld = CDLODLocalToWorld;
	Result.NormalMatrix = CDLODNormalMatrix;
	Result.Flags = CDLODFlags;
	return Result;
#elif VF_LANDSCAPE
	const FPrimitiveSceneData Result = LoadPrimitiveSceneData(InstanceId);
	GLandscapeSectionIndex = (uint) (Result.Flags.w + 0.5f);
	return Result;
#else
	return LoadPrimitiveSceneData(InstanceId);
#endif
}

#endif
