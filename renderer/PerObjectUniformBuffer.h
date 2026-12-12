#pragma once

#include <glm/glm.hpp>

namespace GLframework
{
	// Per-object / per-frame uniform blocks shared by the forward PBR shaders.
	//
	// Uniform block bindings are global GL state, so one instance is enough:
	//   binding 0  PerObjectUniforms  model, normal, camera position + opacity
	//   binding 1  PerFrameUniforms   view, projection
	//
	// The struct layouts below must stay in sync with the std140 declarations in
	// shaders/pbr/pbr.vert, pbr_instanced.vert, pbr.frag and pbr_celestial.*.
	class PerObjectUniformBuffer
	{
	public:
		static PerObjectUniformBuffer& getInstance();

		void uploadFrame(const glm::mat4& view, const glm::mat4& projection);
		void uploadObject(
			const glm::mat4& model,
			const glm::mat3& normal,
			const glm::vec3& cameraPosition,
			float opacity
		);

	private:
		void ensureInitialized();

		unsigned int mObjectBuffer{ 0 };
		unsigned int mFrameBuffer{ 0 };
		bool mInitialized{ false };
	};
}
