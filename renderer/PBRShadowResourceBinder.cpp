#include "PBRShadowResourceBinder.h"

#include <array>
#include <cstring>

#include "camera/camera.h"
#include "camera/perspectivecamera.h"
#include "framework/shader.h"
#include "light/directionalLight.h"
#include "light/pointLight.h"
#include "light/shadow/directionalLightCSMShadow/directionalLightCSMShadow.h"
#include "light/shadow/pointLightShadow/pointLightShadow.h"
#include "renderer/MaterialBindingContext.h"
#include "renderer/PBRShadowAtlasRenderTargets.h"
#include "renderer/ShadowResourceBinder.h"

using namespace GLframework;

namespace
{
	constexpr int pbrCsmShadowTextureUnit = 8;
	constexpr int pbrPointShadowTextureUnit = 9;

	struct PBRPointShadowAtlasUniforms
	{
		int shaderLightCount{ 0 };
		int shadowLightCount{ 0 };
		std::array<float, PBRShadowAtlasRenderTargets::maxPointLights()> enabled{};
		std::array<float, PBRShadowAtlasRenderTargets::maxPointLights()> layerBase{};
		std::array<float, PBRShadowAtlasRenderTargets::maxPointLights()> nearPlane{};
		std::array<float, PBRShadowAtlasRenderTargets::maxPointLights()> farPlane{};
		std::array<float, PBRShadowAtlasRenderTargets::maxPointLights()> bias{};
		std::array<float, PBRShadowAtlasRenderTargets::maxPointLights()> pcfRadius{};
	};

	std::shared_ptr<DirectionalLightCSMShadow> getCsmShadow(const MaterialBindingContext& context)
	{
		if (context.camera == nullptr || !context.dirLight || !context.dirLight->getCastShadow() || !context.dirLight->getShadow())
		{
			return nullptr;
		}

		return std::dynamic_pointer_cast<DirectionalLightCSMShadow>(context.dirLight->getShadow());
	}

	// OPT-08: one CSM frame build per distinct input set. `PBRMaterialBinder::bindPass`
	// runs once per shader group and once per PBR pass (opaque + transparent), so
	// `generateCascadeLayers` / `getLightMatrix` / `glm::inverse(model)` were
	// repeated several times per frame with identical inputs. There is no frame
	// number at this layer, so the cache is keyed by the actual inputs (camera
	// view + projection parameters, light direction/model, layer count, shadow
	// tunables, and the shadow object identity); any change rebuilds it, which
	// also covers dynamic lights and camera motion. In steady state the CSM
	// inputs are constant, so every group and both passes reuse one build.
	struct CsmFrameCache
	{
		bool valid{ false };
		const Camera* camera{ nullptr };
		const DirectionalLightCSMShadow* shadow{ nullptr };
		const DirectionalLight* light{ nullptr };
		glm::mat4 viewMatrix{ 1.0f };
		glm::mat4 lightModelMatrix{ 1.0f };
		float fovy{ 0.0f };
		float aspect{ 0.0f };
		float nearClip{ 0.0f };
		float farClip{ 0.0f };
		glm::vec3 lightDirection{ 0.0f };
		int layerCount{ 0 };
		float lightSize{ 0.0f };
		float bias{ 0.0f };
		float diskTightness{ 0.0f };
		float pcfRadius{ 0.0f };
		std::vector<float> layers;
		std::vector<glm::mat4> lightMatrices;
		glm::mat4 inverseLightModelMatrix{ 1.0f };
	};

	CsmFrameCache gCsmFrameCache;

	const CsmFrameCache& buildCsmFrameCache(
		const MaterialBindingContext& context,
		const std::shared_ptr<DirectionalLightCSMShadow>& csmShadow
	)
	{
		CsmFrameCache& cache = gCsmFrameCache;
		const auto* perspectiveCamera = dynamic_cast<const PerspectiveCamera*>(context.camera);
		const glm::mat4 viewMatrix = context.camera->getViewMatrix();
		const glm::mat4 lightModelMatrix = context.dirLight->getModelMatrix();
		const glm::vec3 lightDirection = context.dirLight->getDirection();
		const float fovy = perspectiveCamera ? perspectiveCamera->getFovy() : 0.0f;
		const float aspect = perspectiveCamera ? perspectiveCamera->getAspect() : 0.0f;
		const int layerCount = csmShadow->getLayerCount();

		const bool hit = cache.valid
			&& cache.camera == context.camera
			&& cache.shadow == csmShadow.get()
			&& cache.light == context.dirLight.get()
			&& cache.layerCount == layerCount
			&& cache.fovy == fovy
			&& cache.aspect == aspect
			&& cache.nearClip == context.camera->mNear
			&& cache.farClip == context.camera->mFar
			&& cache.lightSize == csmShadow->mLightSize
			&& cache.bias == csmShadow->mBias
			&& cache.diskTightness == csmShadow->mDiskTightness
			&& cache.pcfRadius == csmShadow->mPcfRadius
			&& std::memcmp(&cache.viewMatrix, &viewMatrix, sizeof(glm::mat4)) == 0
			&& std::memcmp(&cache.lightModelMatrix, &lightModelMatrix, sizeof(glm::mat4)) == 0
			&& std::memcmp(&cache.lightDirection, &lightDirection, sizeof(glm::vec3)) == 0;
		if (hit)
		{
			return cache;
		}

		cache.valid = true;
		cache.camera = context.camera;
		cache.shadow = csmShadow.get();
		cache.light = context.dirLight.get();
		cache.viewMatrix = viewMatrix;
		cache.lightModelMatrix = lightModelMatrix;
		cache.fovy = fovy;
		cache.aspect = aspect;
		cache.nearClip = context.camera->mNear;
		cache.farClip = context.camera->mFar;
		cache.lightDirection = lightDirection;
		cache.layerCount = layerCount;
		cache.lightSize = csmShadow->mLightSize;
		cache.bias = csmShadow->mBias;
		cache.diskTightness = csmShadow->mDiskTightness;
		cache.pcfRadius = csmShadow->mPcfRadius;
		cache.layers.clear();
		cache.lightMatrices.clear();
		csmShadow->generateCascadeLayers(cache.layers, context.camera->mNear, context.camera->mFar);
		cache.lightMatrices = csmShadow->getLightMatrix(context.camera, lightDirection, cache.layers);
		if (!cache.layers.empty() && !cache.lightMatrices.empty())
		{
			cache.inverseLightModelMatrix = glm::inverse(lightModelMatrix);
		}
		return cache;
	}

	bool bindCsmFrameUniforms(
		const std::shared_ptr<Shader>& shader,
		const MaterialBindingContext& context,
		const std::shared_ptr<DirectionalLightCSMShadow>& csmShadow
	)
	{
		if (!shader || !csmShadow || context.camera == nullptr || !context.dirLight)
		{
			return false;
		}

		const CsmFrameCache& cache = buildCsmFrameCache(context, csmShadow);
		if (cache.layers.empty() || cache.lightMatrices.empty())
		{
			shader->setInt("csmLayerCount", 0);
			return false;
		}

		shader->setInt("csmLayerCount", csmShadow->getLayerCount());
		shader->setFloatArray("csmLayers", cache.layers.data(), static_cast<int>(cache.layers.size()));
		shader->setMat4Array("lightMatrices", cache.lightMatrices.data(), static_cast<int>(cache.lightMatrices.size()));
		shader->setFloat("lightSize", csmShadow->mLightSize);
		shader->setMat4("lightViewMatrix", cache.inverseLightModelMatrix);
		shader->setFloat("bias", csmShadow->mBias);
		shader->setFloat("diskTightness", csmShadow->mDiskTightness);
		shader->setFloat("pcfRadius", csmShadow->mPcfRadius);
		return true;
	}

	bool canBindPbrDirectionalShadowAtlas(const MaterialBindingContext& context)
	{
		if (!context.pbrShadowAtlasTargets)
		{
			return false;
		}

		const auto& atlasStats = context.pbrShadowAtlasTargets->getLastStats();
		return atlasStats.ready
			&& atlasStats.directionalReady
			&& context.pbrShadowAtlasTargets->getDirectionalDepthTexture() != 0;
	}

	bool canBindPbrPointShadowAtlas(const MaterialBindingContext& context)
	{
		if (!context.pbrShadowAtlasTargets)
		{
			return false;
		}

		const auto& atlasStats = context.pbrShadowAtlasTargets->getLastStats();
		return atlasStats.ready
			&& atlasStats.pointReady
			&& atlasStats.pointLightCount > 0
			&& context.pbrShadowAtlasTargets->getPointDepthTexture() != 0;
	}

	void bindDepthTextureArray(unsigned int texture, int textureUnit)
	{
		glActiveTexture(GL_TEXTURE0 + textureUnit);
		glBindTexture(GL_TEXTURE_2D_ARRAY, texture);
	}

	void bindPointShadowAtlasDefaults(const std::shared_ptr<Shader>& shader)
	{
		if (!shader)
		{
			return;
		}

		shader->setInt("pbrPointShadowAtlasEnabled", 0);
		shader->setInt("pbrPointShadowAtlasLightCount", 0);
	}

	PBRPointShadowAtlasUniforms buildPointShadowAtlasUniforms(const MaterialBindingContext& context)
	{
		PBRPointShadowAtlasUniforms uniforms{};
		int atlasPointIndex = 0;
		for (const auto& pointLight : context.getPointLights())
		{
			if (!pointLight || uniforms.shaderLightCount >= PBRShadowAtlasRenderTargets::maxPointLights())
			{
				continue;
			}

			const int shaderLightIndex = uniforms.shaderLightCount;
			++uniforms.shaderLightCount;

			const auto pointShadow = std::dynamic_pointer_cast<PointLightShadow>(pointLight->getShadow());
			if (!pointShadow || !pointLight->getCastShadow() || !pointShadow->mCamera || atlasPointIndex >= PBRShadowAtlasRenderTargets::maxPointLights())
			{
				continue;
			}

			uniforms.enabled[static_cast<std::size_t>(shaderLightIndex)] = 1.0f;
			uniforms.layerBase[static_cast<std::size_t>(shaderLightIndex)] = static_cast<float>(atlasPointIndex * 6);
			uniforms.nearPlane[static_cast<std::size_t>(shaderLightIndex)] = pointShadow->mCamera->mNear;
			uniforms.farPlane[static_cast<std::size_t>(shaderLightIndex)] = pointShadow->mCamera->mFar;
			uniforms.bias[static_cast<std::size_t>(shaderLightIndex)] = pointShadow->mBias;
			uniforms.pcfRadius[static_cast<std::size_t>(shaderLightIndex)] = pointShadow->mPcfRadius;
			++uniforms.shadowLightCount;
			++atlasPointIndex;
		}
		return uniforms;
	}

	bool bindPbrPointShadowAtlas(
		const std::shared_ptr<Shader>& shader,
		const MaterialBindingContext& context,
		PBRShadowResourceBindResult& result
	)
	{
		bindPointShadowAtlasDefaults(shader);
		if (!shader || !canBindPbrPointShadowAtlas(context))
		{
			return false;
		}

		PBRPointShadowAtlasUniforms uniforms = buildPointShadowAtlasUniforms(context);
		if (uniforms.shaderLightCount <= 0 || uniforms.shadowLightCount <= 0)
		{
			return false;
		}

		shader->setInt("pbrPointShadowMapSampler", pbrPointShadowTextureUnit);
		shader->setInt("pbrPointShadowAtlasEnabled", 1);
		shader->setInt("pbrPointShadowAtlasLightCount", uniforms.shaderLightCount);
		shader->setFloatArray("pbrPointShadowEnabled", uniforms.enabled.data(), uniforms.shaderLightCount);
		shader->setFloatArray("pbrPointShadowLayerBase", uniforms.layerBase.data(), uniforms.shaderLightCount);
		shader->setFloatArray("pbrPointShadowNear", uniforms.nearPlane.data(), uniforms.shaderLightCount);
		shader->setFloatArray("pbrPointShadowFar", uniforms.farPlane.data(), uniforms.shaderLightCount);
		shader->setFloatArray("pbrPointShadowBias", uniforms.bias.data(), uniforms.shaderLightCount);
		shader->setFloatArray("pbrPointShadowPcfRadius", uniforms.pcfRadius.data(), uniforms.shaderLightCount);
		bindDepthTextureArray(
			context.pbrShadowAtlasTargets->getPointDepthTexture(),
			pbrPointShadowTextureUnit
		);

		result.pointShadowAtlasBound = true;
		result.pointShadowAtlasLightCount = uniforms.shadowLightCount;
		return true;
	}
}

bool PBRShadowResourceBinder::bind(
	const std::shared_ptr<Shader>& shader,
	const MaterialBindingContext& context
)
{
	return bindDetailed(shader, context).bound;
}

PBRShadowResourceBindResult PBRShadowResourceBinder::bindDetailed(
	const std::shared_ptr<Shader>& shader,
	const MaterialBindingContext& context
)
{
	if (!shader)
	{
		return {};
	}

	PBRShadowResourceBindResult result{};
	bindPointShadowAtlasDefaults(shader);

	const auto csmShadow = getCsmShadow(context);
	if (!csmShadow || csmShadow->getLayerCount() <= 0)
	{
		shader->setInt("csmLayerCount", 0);
		bindPbrPointShadowAtlas(shader, context, result);
		return result;
	}

	if (canBindPbrDirectionalShadowAtlas(context))
	{
		if (!bindCsmFrameUniforms(shader, context, csmShadow))
		{
			bindPbrPointShadowAtlas(shader, context, result);
			return result;
		}

		shader->setInt("shadowMapSampler", pbrCsmShadowTextureUnit);
		bindDepthTextureArray(
			context.pbrShadowAtlasTargets->getDirectionalDepthTexture(),
			pbrCsmShadowTextureUnit
		);
		result.bound = true;
		result.csmLayerCount = csmShadow->getLayerCount();
		result.source = PBRShadowResourceSource::PBRShadowAtlas;
		bindPbrPointShadowAtlas(shader, context, result);
		return result;
	}

	ShadowResourceBinder::bindCSMShadowResources(
		shader,
		context.camera,
		context.dirLight,
		pbrCsmShadowTextureUnit
	);
	result.bound = true;
	result.csmLayerCount = csmShadow->getLayerCount();
	result.source = PBRShadowResourceSource::LegacyCSM;
	bindPbrPointShadowAtlas(shader, context, result);
	return result;
}

int PBRShadowResourceBinder::getCsmLayerCount(const MaterialBindingContext& context)
{
	const auto dirCSMShadow = getCsmShadow(context);
	return dirCSMShadow ? dirCSMShadow->getLayerCount() : 0;
}
