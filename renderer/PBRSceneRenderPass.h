#pragma once

#include <memory>
#include <vector>

namespace GLframework
{
	struct MaterialBindingContext;
	class Mesh;
	class ShaderLibrary;

	class PBRSceneRenderPass
	{
	public:
		PBRSceneRenderPass();
		~PBRSceneRenderPass();
		PBRSceneRenderPass(const PBRSceneRenderPass&) = delete;
		PBRSceneRenderPass& operator=(const PBRSceneRenderPass&) = delete;

		int render(
			const std::vector<std::shared_ptr<Mesh>>& pbrOpacityObjects,
			const std::vector<std::shared_ptr<Mesh>>& pbrTransparentObjects,
			const ShaderLibrary& shaderLibrary,
			const MaterialBindingContext& bindingContext
		) const;

	private:
		// Per-pass plan cache: opaque draw order and per-group index lists are
		// rebuilt only when the incoming (mesh*, material*) sequences change.
		struct Cache;
		std::unique_ptr<Cache> mCache;
	};
}
