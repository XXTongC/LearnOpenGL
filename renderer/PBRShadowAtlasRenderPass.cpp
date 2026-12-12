#include "PBRShadowAtlasRenderPass.h"

#include <algorithm>
#include <cstring>

#include "camera/camera.h"
#include "camera/perspectivecamera.h"
#include "framework/shader.h"
#include "light/directionalLight.h"
#include "light/pointLight.h"
#include "light/shadow/directionalLightCSMShadow/directionalLightCSMShadow.h"
#include "light/shadow/pointLightShadow/pointLightShadow.h"
#include "mesh/mesh.h"
#include "renderer/PBRAlphaShadowBinder.h"
#include "renderer/ShadowCulling.h"
#include "renderer/ShaderLibrary.h"
#include "renderer/ShadowMeshDraw.h"
#include "tools/tools.h"

using namespace GLframework;

namespace
{
	bool isShadowCacheable(const std::vector<std::shared_ptr<Mesh>>& meshes)
	{
		for (const auto& mesh : meshes)
		{
			if (mesh && mesh->getType() == ObjectType::InstancedMesh)
			{
				// Per-instance transforms are not covered by the object revision.
				return false;
			}
		}
		return true;
	}

	std::uint64_t hashCombine(std::uint64_t seed, std::uint64_t value)
	{
		return seed ^ (value + 0x9e3779b97f4a7c15ULL + (seed << 6) + (seed >> 2));
	}

	std::uint64_t hashFloatBits(std::uint64_t seed, float value)
	{
		std::uint32_t bits = 0;
		std::memcpy(&bits, &value, sizeof(bits));
		return hashCombine(seed, bits);
	}

	std::uint64_t hashMatrix(std::uint64_t seed, const glm::mat4& matrix)
	{
		for (int column = 0; column < 4; ++column)
		{
			for (int row = 0; row < 4; ++row)
			{
				seed = hashFloatBits(seed, matrix[column][row]);
			}
		}
		return seed;
	}

	// Identity and current transform of a caster, so that a face is only redrawn
	// when one of the meshes visible from it actually changed.
	std::uint64_t hashCaster(std::uint64_t seed, const std::shared_ptr<Mesh>& mesh)
	{
		const auto identity = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(mesh.get()));
		seed = hashCombine(seed, identity);
		seed = hashMatrix(seed, mesh->getModelMatrix());
		return hashCombine(seed, PBRAlphaShadowBinder::isAlphaMaskedPbrMesh(mesh) ? 1u : 0u);
	}
}


PBRShadowAtlasStats PBRShadowAtlasRenderPass::render(
	Camera* camera,
	const std::vector<std::shared_ptr<Mesh>>& meshes,
	const std::shared_ptr<DirectionalLight>& dirLight,
	const std::vector<std::shared_ptr<PointLight>>& pointLights,
	PBRShadowAtlasRenderTargets& targets,
	ShaderLibrary& shaderLibrary
) const
{
	PBRShadowAtlasStats stats = targets.prepare(dirLight, pointLights);
	if (ShadowMeshDraw::isPostProcessPass(meshes) || !stats.ready)
	{
		return stats;
	}

	GLint previousFbo{ 0 };
	glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previousFbo);

	GLint previousViewport[4]{};
	glGetIntegerv(GL_VIEWPORT, previousViewport);

	glEnable(GL_DEPTH_TEST);
	glDepthMask(GL_TRUE);
	glDepthFunc(GL_LESS);
	glBindFramebuffer(GL_FRAMEBUFFER, targets.getFramebuffer());
	glDrawBuffer(GL_NONE);
	glReadBuffer(GL_NONE);

	stats.directionalDrawCalls = renderDirectionalAtlas(
		camera,
		meshes,
		dirLight,
		targets,
		stats,
		shaderLibrary
	);
	stats.pointDrawCalls = renderPointAtlas(
		meshes,
		pointLights,
		targets,
		stats,
		shaderLibrary,
		stats.pointFacesRendered
	);

	glBindFramebuffer(GL_FRAMEBUFFER, previousFbo);
	glViewport(previousViewport[0], previousViewport[1], previousViewport[2], previousViewport[3]);
	return stats;
}

int PBRShadowAtlasRenderPass::renderDirectionalAtlas(
	Camera* camera,
	const std::vector<std::shared_ptr<Mesh>>& meshes,
	const std::shared_ptr<DirectionalLight>& dirLight,
	const PBRShadowAtlasRenderTargets& targets,
	PBRShadowAtlasStats& stats,
	ShaderLibrary& shaderLibrary
) const
{
	if (camera == nullptr || !dirLight || !dirLight->getCastShadow() || !dirLight->getShadow() || targets.getDirectionalDepthTexture() == 0)
	{
		mCache.directionalValid = false;
		return 0;
	}

	const auto csmShadow = std::dynamic_pointer_cast<DirectionalLightCSMShadow>(dirLight->getShadow());
	if (!csmShadow)
	{
		mCache.directionalValid = false;
		return 0;
	}

	std::vector<float> layers;
	csmShadow->generateCascadeLayers(layers, camera->mNear, camera->mFar);
	const auto lightMatrices = csmShadow->getLightMatrix(camera, dirLight->getDirection(), layers);
	const int layerCount = std::min(
		stats.directionalLayerCount,
		static_cast<int>(lightMatrices.size())
	);

	auto shadowShader = shaderLibrary.getShadowShader();
	auto alphaShadowShader = shaderLibrary.getPbrAlphaShadowShader();
	if (!shadowShader)
	{
		mCache.directionalValid = false;
		return 0;
	}

	const unsigned int depthTexture = targets.getDirectionalDepthTexture();
	const glm::mat4 cameraView = camera->getViewMatrix();
	const glm::vec3 lightDirection = dirLight->getDirection();
	const std::uint64_t sceneRevision = Object::getTransformRevision();
	const bool cacheable = isShadowCacheable(meshes);
	if (cacheable &&
		mCache.directionalValid &&
		mCache.directionalSceneRevision == sceneRevision &&
		mCache.directionalCameraNear == camera->mNear &&
		mCache.directionalCameraFar == camera->mFar &&
		mCache.directionalCameraView == cameraView &&
		mCache.directionalLightDirection == lightDirection &&
		mCache.directionalDepthTexture == depthTexture &&
		mCache.directionalResolution == stats.directionalResolution &&
		mCache.directionalLayerCount == layerCount)
	{
		return 0;
	}

	int drawCalls = 0;
	glViewport(0, 0, stats.directionalResolution, stats.directionalResolution);
	for (int layer = 0; layer < layerCount; ++layer)
	{
		glFramebufferTextureLayer(
			GL_FRAMEBUFFER,
			GL_DEPTH_ATTACHMENT,
			targets.getDirectionalDepthTexture(),
			0,
			layer
		);
		glClear(GL_DEPTH_BUFFER_BIT);

		shadowShader->begin();
		shadowShader->setMat4("lightMatrix", lightMatrices[static_cast<std::size_t>(layer)]);

		glm::vec4 frustumPlanes[6]{};
		buildFrustumPlanes(lightMatrices[static_cast<std::size_t>(layer)], frustumPlanes);

		for (const auto& mesh : meshes)
		{
			if (PBRAlphaShadowBinder::isAlphaMaskedPbrMesh(mesh))
			{
				continue;
			}

			if (!isMeshVisibleInFrustum(mesh, frustumPlanes))
			{
				continue;
			}

			shadowShader->setMat4("modelMatrix", mesh->getModelMatrix());
			if (ShadowMeshDraw::draw(mesh))
			{
				++drawCalls;
			}
		}
		shadowShader->end();

		if (alphaShadowShader)
		{
			alphaShadowShader->begin();
			for (const auto& mesh : meshes)
			{
				if (!isMeshVisibleInFrustum(mesh, frustumPlanes))
				{
					continue;
				}

				if (!PBRAlphaShadowBinder::bindDirectional(
					alphaShadowShader,
					mesh,
					lightMatrices[static_cast<std::size_t>(layer)]))
				{
					continue;
				}

				if (ShadowMeshDraw::draw(mesh))
				{
					++drawCalls;
					++stats.directionalAlphaMaskedDrawCalls;
				}
			}
			alphaShadowShader->end();
		}
	}

	mCache.directionalValid = cacheable;
	mCache.directionalSceneRevision = sceneRevision;
	mCache.directionalCameraView = cameraView;
	mCache.directionalCameraNear = camera->mNear;
	mCache.directionalCameraFar = camera->mFar;
	mCache.directionalLightDirection = lightDirection;
	mCache.directionalDepthTexture = depthTexture;
	mCache.directionalResolution = stats.directionalResolution;
	mCache.directionalLayerCount = layerCount;

	return drawCalls;
}

int PBRShadowAtlasRenderPass::renderPointAtlas(
	const std::vector<std::shared_ptr<Mesh>>& meshes,
	const std::vector<std::shared_ptr<PointLight>>& pointLights,
	const PBRShadowAtlasRenderTargets& targets,
	PBRShadowAtlasStats& stats,
	ShaderLibrary& shaderLibrary,
	int& renderedFaceCount
) const
{
	renderedFaceCount = 0;
	if (pointLights.empty() || targets.getPointDepthTexture() == 0)
	{
		return 0;
	}

	auto shadowDistanceShader = shaderLibrary.getShadowDistanceShader();
	auto alphaPointShadowShader = shaderLibrary.getPbrAlphaPointShadowShader();
	if (!shadowDistanceShader)
	{
		mCache.pointValid = false;
		return 0;
	}

	const unsigned int depthTexture = targets.getPointDepthTexture();
	const std::uint64_t sceneRevision = Object::getTransformRevision();
	const bool cacheable = isShadowCacheable(meshes);
	const bool layoutValid =
		cacheable &&
		mCache.pointValid &&
		mCache.pointDepthTexture == depthTexture &&
		mCache.pointResolution == stats.pointResolution &&
		mCache.pointLightCount == static_cast<int>(pointLights.size());

	// Fast path: nothing in the scene moved and the atlas layout is unchanged,
	// so every face still holds the depth it was rendered with. The per-face
	// hashes are only evaluated once something can actually have changed.
	if (layoutValid && mCache.pointSceneRevision == sceneRevision)
	{
		return 0;
	}

	const std::size_t faceCount =
		static_cast<std::size_t>(PBRShadowAtlasRenderTargets::maxPointLights()) * 6u;
	if (mCache.pointFaces.size() < faceCount)
	{
		mCache.pointFaces.resize(faceCount);
	}

	int drawCalls = 0;
	int atlasPointIndex = 0;
	glViewport(0, 0, stats.pointResolution, stats.pointResolution);
	for (const auto& pointLight : pointLights)
	{
		if (!pointLight || !pointLight->getCastShadow() || !pointLight->getShadow() || atlasPointIndex >= PBRShadowAtlasRenderTargets::maxPointLights())
		{
			continue;
		}

		const auto pointShadow = std::dynamic_pointer_cast<PointLightShadow>(pointLight->getShadow());
		if (!pointShadow)
		{
			continue;
		}

		const glm::vec3 lightPosition = pointLight->getPosition();
		const float lightFar = pointShadow->mCamera->mFar;
		const glm::mat4 shadowProj =
			std::static_pointer_cast<PerspectiveCamera>(pointShadow->mCamera)->getProjectionMatrix();

		for (unsigned int face = 0; face < 6; ++face)
		{
			const int layerIndex = atlasPointIndex * 6 + static_cast<int>(face);
			const glm::mat4 shadowView = glm::lookAt(
				lightPosition,
				lightPosition + Tools::getCubemapFaceDirection(face),
				Tools::getCubemapFaceUp(face)
			);
			const glm::mat4 shadowMatrix = shadowProj * shadowView;

			glm::vec4 frustumPlanes[6]{};
			buildFrustumPlanes(shadowMatrix, frustumPlanes);

			// Content fingerprint of this face: light matrix plus identity and
			// transform of every caster that passes the face frustum. A moving
			// object only changes the hash of the faces it overlaps, so only
			// those faces are redrawn.
			std::uint64_t contentHash = hashMatrix(0, shadowMatrix);
			int visibleCasterCount = 0;
			for (const auto& mesh : meshes)
			{
				if (!isShadowCullable(mesh))
				{
					contentHash = hashCaster(contentHash, mesh);
					++visibleCasterCount;
					continue;
				}

				if (!isMeshVisibleInFrustum(mesh, frustumPlanes))
				{
					continue;
				}

				contentHash = hashCaster(contentHash, mesh);
				++visibleCasterCount;
			}
			contentHash = hashCombine(contentHash, static_cast<std::uint64_t>(visibleCasterCount));

			auto& faceCache = mCache.pointFaces[static_cast<std::size_t>(layerIndex)];
			const bool cacheHit =
				cacheable &&
				faceCache.valid &&
				faceCache.contentHash == contentHash &&
				faceCache.depthTexture == depthTexture &&
				faceCache.resolution == stats.pointResolution;
			if (cacheHit)
			{
				continue;
			}

			glFramebufferTextureLayer(
				GL_FRAMEBUFFER,
				GL_DEPTH_ATTACHMENT,
				targets.getPointDepthTexture(),
				0,
				layerIndex
			);
			glClear(GL_DEPTH_BUFFER_BIT);
			++renderedFaceCount;

			shadowDistanceShader->begin();
			shadowDistanceShader->setMat4("lightSpaceMatrix", shadowMatrix);
			shadowDistanceShader->setVector3("lightPos", lightPosition);
			shadowDistanceShader->setFloat("far_plane", lightFar);

			for (const auto& mesh : meshes)
			{
				if (PBRAlphaShadowBinder::isAlphaMaskedPbrMesh(mesh))
				{
					continue;
				}

				if (!isMeshVisibleInFrustum(mesh, frustumPlanes))
				{
					continue;
				}

				shadowDistanceShader->setMat4("modelMatrix", mesh->getModelMatrix());
				if (ShadowMeshDraw::draw(mesh))
				{
					++drawCalls;
				}
			}
			shadowDistanceShader->end();

			if (alphaPointShadowShader)
			{
				alphaPointShadowShader->begin();
				for (const auto& mesh : meshes)
				{
					if (!isMeshVisibleInFrustum(mesh, frustumPlanes))
					{
						continue;
					}

					if (!PBRAlphaShadowBinder::bindPoint(
						alphaPointShadowShader,
						mesh,
						shadowMatrix,
						pointLight->getPosition(),
						pointShadow->mCamera->mFar))
					{
						continue;
					}

					if (ShadowMeshDraw::draw(mesh))
					{
						++drawCalls;
						++stats.pointAlphaMaskedDrawCalls;
					}
				}
				alphaPointShadowShader->end();
			}

			faceCache.valid = true;
			faceCache.contentHash = contentHash;
			faceCache.depthTexture = depthTexture;
			faceCache.resolution = stats.pointResolution;
		}

		++atlasPointIndex;
	}

	mCache.pointValid = cacheable;
	mCache.pointSceneRevision = sceneRevision;
	mCache.pointLightCount = static_cast<int>(pointLights.size());
	mCache.pointDepthTexture = depthTexture;
	mCache.pointResolution = stats.pointResolution;

	return drawCalls;
}
