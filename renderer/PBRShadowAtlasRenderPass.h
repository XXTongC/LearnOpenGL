#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include <glm/glm.hpp>

#include "renderer/PBRShadowAtlasRenderTargets.h"

class Camera;

namespace GLframework
{
	class DirectionalLight;
	class Mesh;
	class PointLight;
	class ShaderLibrary;

	class PBRShadowAtlasRenderPass
	{
	public:
		PBRShadowAtlasStats render(
			Camera* camera,
			const std::vector<std::shared_ptr<Mesh>>& meshes,
			const std::shared_ptr<DirectionalLight>& dirLight,
			const std::vector<std::shared_ptr<PointLight>>& pointLights,
			PBRShadowAtlasRenderTargets& targets,
			ShaderLibrary& shaderLibrary
		) const;

	private:
		// The atlas only has to be refreshed when the scene, the CSM camera
		// splits, or a light changed since the last render. Static scenes keep
		// their depth data across frames.
		struct ShadowAtlasCache
		{
			bool directionalValid{ false };
			std::uint64_t directionalSceneRevision{ 0 };
			glm::mat4 directionalCameraView{ 1.0f };
			float directionalCameraNear{ 0.0f };
			float directionalCameraFar{ 0.0f };
			glm::vec3 directionalLightDirection{ 0.0f };
			unsigned int directionalDepthTexture{ 0 };
			int directionalResolution{ 0 };
			int directionalLayerCount{ 0 };
			// Fingerprint of the caster set (identity, geometry, material and
			// alpha-mask parameters of every shadow caster). Cast-shadow flags
			// and mesh geometry/material swaps do not bump the transform
			// revision, so the scene revision alone cannot tell that the atlas
			// content changed.
			std::uint64_t directionalCasterSignature{ 0 };

			// One cache entry per point-shadow cube face. A face only has to be
			// redrawn when its light matrix or the set of casters visible from
			// that face changed, so a single moving object refreshes only the
			// faces whose frustum it actually overlaps.
			struct PointFaceCache
			{
				bool          valid{ false };
				std::uint64_t contentHash{ 0 };
				unsigned int  depthTexture{ 0 };
				int           resolution{ 0 };
			};

			bool pointValid{ false };
			std::uint64_t pointSceneRevision{ 0 };
			int pointLightCount{ 0 };
			unsigned int pointDepthTexture{ 0 };
			int pointResolution{ 0 };
			std::uint64_t pointCasterSignature{ 0 };
			std::vector<PointFaceCache> pointFaces;
		};

		int renderDirectionalAtlas(
			Camera* camera,
			const std::vector<std::shared_ptr<Mesh>>& meshes,
			const std::shared_ptr<DirectionalLight>& dirLight,
			const PBRShadowAtlasRenderTargets& targets,
			PBRShadowAtlasStats& stats,
			ShaderLibrary& shaderLibrary,
			std::uint64_t casterSignature
		) const;
		int renderPointAtlas(
			const std::vector<std::shared_ptr<Mesh>>& meshes,
			const std::vector<std::shared_ptr<PointLight>>& pointLights,
			const PBRShadowAtlasRenderTargets& targets,
			PBRShadowAtlasStats& stats,
			ShaderLibrary& shaderLibrary,
			int& renderedFaceCount,
			std::uint64_t casterSignature
		) const;

		mutable ShadowAtlasCache mCache;
	};
}
