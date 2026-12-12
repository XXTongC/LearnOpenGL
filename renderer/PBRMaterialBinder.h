#pragma once

#include <memory>

namespace GLframework
{
	struct MaterialBindingContext;
	class Mesh;
	class PBRMaterial;
	class Shader;

	class PBRMaterialBinder
	{
	public:
		// Pass-level constants (lights, shadows, IBL environment) are bound once
		// per shader/pass; only the object and material layers are rebound per
		// mesh. Mirrors how UE/Unity keep per-frame data out of the per-object
		// submission path.
		static void bindPass(
			const std::shared_ptr<Shader>& shader,
			const MaterialBindingContext& context
		);

		static bool bindObject(
			const std::shared_ptr<Shader>& shader,
			const std::shared_ptr<PBRMaterial>& material,
			const std::shared_ptr<Mesh>& mesh,
			const MaterialBindingContext& context,
			bool bindMaterialLayer = true
		);

		// Convenience wrapper for single-object call sites: pass + object.
		static bool bind(
			const std::shared_ptr<Shader>& shader,
			const std::shared_ptr<PBRMaterial>& material,
			const std::shared_ptr<Mesh>& mesh,
			const MaterialBindingContext& context
		);
	};
}
