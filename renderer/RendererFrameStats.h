#pragma once

#include <cstdint>

namespace GLframework
{
	struct RendererFrameStats
	{
		int rendererPassCount{ 0 };
		bool rendererGpuTimingEnabled{ false };
		bool rendererGpuTimingAvailable{ false };
		bool rendererGpuTimingDeferredReadback{ false };
		int rendererGpuTimedPassCount{ 0 };
		int rendererGpuTimingPendingQueries{ 0 };
		int rendererGpuTimingDroppedQueries{};
		std::uint64_t rendererGpuFrameTimeNs{ 0 };
		std::uint64_t rendererGpuBeginFrameTimeNs{ 0 };
		std::uint64_t rendererGpuShadowMapsTimeNs{ 0 };
		std::uint64_t rendererGpuPbrShadowAtlasTimeNs{ 0 };
		std::uint64_t rendererGpuPbrDepthPrepassTimeNs{ 0 };
		std::uint64_t rendererGpuPbrGBufferTimeNs{ 0 };
		std::uint64_t rendererGpuPbrDeferredLightingTimeNs{ 0 };
		std::uint64_t rendererGpuPbrDeferredTiledLightDebugTimeNs{ 0 };
		std::uint64_t rendererGpuPbrDeferredClusteredLightDebugTimeNs{ 0 };
		std::uint64_t rendererGpuPbrGBufferDebugTimeNs{ 0 };
		std::uint64_t rendererGpuPbrOpaqueSceneTimeNs{ 0 };
		std::uint64_t rendererGpuPbrTransparentSceneTimeNs{ 0 };
		// Trace identity: runtime frame id being produced this frame, and the
		// source frame/view of GPU results read back into this frame's stats.
		std::uint64_t cpuFrameId{ 0 };
		std::uint64_t rendererGpuSourceFrameId{ 0 };
		std::uint32_t rendererGpuSourceViewId{ 0 };
		int cameraBoundsTested{ 0 };
		int cameraBoundsRejected{ 0 };
		int cameraBoundsBypassed{ 0 };
		int shadowCasterCount{ 0 };
		int directionalShadowLayerCount{ 0 };
		int directionalShadowDrawCalls{ 0 };
		int directionalAlphaMaskedShadowDrawCalls{ 0 };
		int pointShadowLightCount{ 0 };
		int pointShadowFaceCount{ 0 };
		int pointShadowDrawCalls{ 0 };
		int pointAlphaMaskedShadowDrawCalls{ 0 };
		bool pbrShadowAtlasReady{ false };
		int pbrShadowAtlasDirectionalLayers{ 0 };
		int pbrShadowAtlasPointLights{ 0 };
		int pbrShadowAtlasPointFaces{ 0 };
		int pbrShadowAtlasPointFacesRendered{ 0 };
		int pbrShadowAtlasDirectionalDrawCalls{ 0 };
		int pbrShadowAtlasPointDrawCalls{ 0 };
		std::uint64_t pointInstancesTested{}, pointInstancesDrawn{};
		int pbrShadowAtlasDirectionalAlphaMaskedDrawCalls{ 0 };
		int pbrShadowAtlasPointAlphaMaskedDrawCalls{ 0 };
		int pbrShadowAtlasDirectionalResolution{ 0 };
		int pbrShadowAtlasPointResolution{ 0 };
		int pbrDepthPrepassDrawCalls{ 0 };
		int pbrGBufferDrawCalls{ 0 };
		int pbrGBufferWidth{ 0 };
		int pbrGBufferHeight{ 0 };
		bool pbrGBufferReady{ false };
		int pbrDeferredLightingDrawCalls{ 0 };
		bool pbrDeferredCsmShadowBound{ false };
		int pbrDeferredCsmShadowLayers{ 0 };
		bool pbrDeferredCsmShadowAtlasBound{ false };
		bool pbrDeferredPointShadowAtlasBound{ false };
		int pbrDeferredPointShadowAtlasLights{ 0 };
		bool pbrDeferredLightBufferBound{ false };
		int pbrDeferredLightBufferPointLights{ 0 };
		int pbrDeferredLightBufferMaxPointLights{ 0 };
		bool pbrDeferredTiledLightsEnabled{ false };
		bool pbrDeferredTiledLightGridBound{ false };
		int pbrDeferredTiledLightGridTileSize{ 0 };
		float pbrDeferredTiledLightGridCutoff{ 0.0f };
		int pbrDeferredTiledLightGridColumns{ 0 };
		int pbrDeferredTiledLightGridRows{ 0 };
		int pbrDeferredTiledLightGridTileCount{ 0 };
		int pbrDeferredTiledLightGridPointLights{ 0 };
		int pbrDeferredTiledLightGridFullIndexCount{ 0 };
		int pbrDeferredTiledLightGridIndexCount{ 0 };
		int pbrDeferredTiledLightGridCulledIndexCount{ 0 };
		int pbrDeferredTiledLightGridOccupiedTiles{ 0 };
		int pbrDeferredTiledLightGridEmptyTiles{ 0 };
		int pbrDeferredTiledLightGridMaxTileLights{ 0 };
		bool pbrDeferredClusteredLightGridEnabled{ false };
		bool pbrDeferredClusteredLightGridBound{ false };
		int pbrDeferredClusteredLightGridTileSize{ 0 };
		int pbrDeferredClusteredLightGridColumns{ 0 };
		int pbrDeferredClusteredLightGridRows{ 0 };
		int pbrDeferredClusteredLightGridDepthSlices{ 0 };
		int pbrDeferredClusteredLightGridClusterCount{ 0 };
		int pbrDeferredClusteredLightGridMaxLightsPerCluster{ 0 };
		int pbrDeferredClusteredLightGridMaxIndexCount{ 0 };
		int pbrDeferredClusteredLightGridPointLights{ 0 };
		int pbrDeferredClusteredLightGridIndexCount{ 0 };
		int pbrDeferredClusteredLightGridCulledIndexCount{ 0 };
		bool pbrDeferredClusteredLightGridComputeDispatched{ false };
		bool pbrDeferredClusteredLightGridStatsReadbackEnabled{ false };
		bool pbrDeferredClusteredLightGridLightIndexStatsAvailable{ false };
		int pbrDeferredTiledLightDebugDrawCalls{ 0 };
		int pbrDeferredClusteredLightDebugDrawCalls{ 0 };
		int pbrGBufferDebugDrawCalls{ 0 };
		int legacySceneDrawCalls{ 0 };
		int legacyTransparentDrawCalls{ 0 };
		int pbrSceneDrawCalls{ 0 };
		int pbrTransparentDrawCalls{ 0 };
		int iblDebugDrawCalls{ 0 };

		// VFX additive scene-colour pass (VfxAdditive, 02 §3) — tracked
		// independently from the regular scene pass counters. vfxExecuted is
		// true only when draw commands were actually issued; a skipped pass
		// records its reason in vfxSkipReason (static literal) and never
		// reports a GPU time of zero as a measurement.
		bool vfxExecuted{ false };
		bool vfxSkipped{ false };
		const char* vfxSkipReason{ "" };
		const char* vfxErrorCode{ "None" };
		std::uint64_t vfxSceneGeneration{ 0 };
		std::uint64_t vfxFrameId{ 0 };
		std::uint32_t vfxViewId{ 0 };
		bool vfxDepthValid{ false };
		bool vfxDeferredPath{ false };
		int vfxActiveEffects{ 0 };
		int vfxVisibleEffects{ 0 };
		int vfxHistoryPoints{ 0 };
		int vfxDropped{ 0 };
		int vfxRibbonVertices{ 0 };
		int vfxRibbonTriangles{ 0 };
		int vfxRibbonDrawCalls{ 0 };
		int vfxSpriteInstances{ 0 };
		int vfxSpriteDrawCalls{ 0 };
		int vfxDrawCalls{ 0 };
		std::uint64_t vfxUploadedBytes{ 0 };
		double vfxCpuBuildMs{ 0.0 };
		double vfxCpuUploadMs{ 0.0 };
		double vfxCpuDrawMs{ 0.0 };
		bool vfxGpuTimingAvailable{ false };
		bool vfxGpuTimingPending{ false };
		double vfxGpuTimeMs{ 0.0 };
		std::uint64_t vfxGpuSourceFrameId{ 0 };
	};
}
