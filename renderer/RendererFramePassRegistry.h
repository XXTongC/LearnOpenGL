#pragma once

#include <string>
#include <vector>

namespace GLframework
{
	struct RendererFrameContext;

	enum class RendererFramePassKey
	{
		BeginFrame,
		ShadowMaps,
		PBRShadowAtlas,
		GlobalMaterialScene,
		PBRDepthPrepass,
		PBRGBuffer,
		PBRDeferredLighting,
		PBRDeferredTiledLightDebug,
		PBRDeferredClusteredLightDebug,
		PBRGBufferDebug,
		LegacyOpaqueScene,
		PBROpaqueScene,
		LegacyTransparentScene,
		PBRTransparentScene,
		IBLDebug
	};

	struct RendererFramePassDefinition
	{
		RendererFramePassKey key;
		const char* keyName;
		const char* debugName;
	};

	class RendererFramePassRegistry
	{
	public:
		static const std::vector<RendererFramePassDefinition>& defaultPasses();
		static const std::vector<RendererFramePassDefinition>& globalMaterialOverridePasses();
		static const char* defaultPassOrder();
		static const char* globalMaterialOverridePassOrder();
		// Stable pass key used by GPU trace samples; matches the pass definition keyName.
		static const char* keyName(RendererFramePassKey key);
		static const RendererFramePassDefinition* findPassByKey(const std::string& key);
		// OPT-11: returns a reference to a per-thread parsed-plan cache. The
		// reference stays valid until the next buildPassPlan call on the same
		// thread with a different passOrder string.
		static const std::vector<const RendererFramePassDefinition*>& buildPassPlan(const std::string& passOrder);
		static void executePass(const RendererFramePassDefinition& pass, RendererFrameContext& context);
	};
}
