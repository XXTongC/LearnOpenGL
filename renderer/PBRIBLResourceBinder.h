#pragma once

#include <memory>

namespace GLframework
{
	class EnvironmentRenderTargets;
	class PBRMaterial;
	class Shader;

	class PBRIBLResourceBinder
	{
	public:
		static bool canUseIBL(
			const std::shared_ptr<PBRMaterial>& material,
			const EnvironmentRenderTargets* environmentTargets
		);

		// Frame/pass level: prefiltered environment textures and their mip range.
		static void bindFrame(
			const std::shared_ptr<Shader>& shader,
			const EnvironmentRenderTargets* environmentTargets
		);

		// Material level: whether the material uses IBL and its scalar knobs.
		static bool bindMaterial(
			const std::shared_ptr<Shader>& shader,
			const std::shared_ptr<PBRMaterial>& material,
			const EnvironmentRenderTargets* environmentTargets
		);

		static bool bind(
			const std::shared_ptr<Shader>& shader,
			const std::shared_ptr<PBRMaterial>& material,
			const EnvironmentRenderTargets* environmentTargets
		);
	};
}
