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
#include "materials/pbrMaterial/PBRMaterial.h"
#include "mesh/instancedMesh.h"
#include "mesh/mesh.h"
#include "renderer/PBRAlphaShadowBinder.h"
#include "renderer/VisibilityView.h"
#include "renderer/ShaderLibrary.h"
#include "renderer/ShadowMeshDraw.h"
#include "renderer/ShadowInstanceVisibility.h"
#include "framework/profileCounters.h"
#include "tools/tools.h"

using namespace GLframework;

namespace
{
	// The camera and all other passes retain the original instance stream.
	// One scratch VAO for position-only shadow draws, allocated on demand.
	// Orphaning the buffer lets the driver finish reading earlier faces.
	struct ShadowStream
	{
		GLuint vao{}, buffer{};
		GLint previousArray{};
		std::vector<glm::mat4> visible;

		~ShadowStream()
		{
			if (vao) glDeleteVertexArrays(1, &vao);
			if (buffer) glDeleteBuffers(1, &buffer);
		}

		bool draw(const std::shared_ptr<Mesh>& mesh, Shader& shader,
			const Frustum& face, PBRShadowAtlasStats& stats)
		{
			if (mesh->getType() != ObjectType::InstancedMesh || !mesh->getMaterialRef()
				|| mesh->getMaterialRef()->getMaterialType() != MaterialType::PBRInstancedMaterial)
				return ShadowMeshDraw::drawOpaque(mesh, shader);
			const auto& batch = static_cast<const InstancedMesh&>(*mesh);
			const auto geometry = batch.getGeometry();
			const auto& matrices = batch.getVisibleMatrices();
			if (!geometry || !geometry->hasPositionBounds() || !geometry->getPositionBuffer()
				|| !geometry->getIndexBuffer() || matrices.size() != batch.getInstanceCount())
				return ShadowMeshDraw::drawOpaque(mesh, shader);

			const auto model = batch.getModelMatrix();
			const auto lo = geometry->getBoundsMin(), hi = geometry->getBoundsMax();
			const auto center = (hi + lo) * .5f, half = (hi - lo) * .5f;
			visible.clear();
			visible.reserve(matrices.size());
			for (const auto& m : matrices)
				if (shadowInstanceVisible(face, model * m, center, half))
					visible.push_back(m);
			stats.pointInstancesTested += matrices.size();
			stats.pointInstancesDrawn += visible.size();
			if (visible.empty()) return false;
			if (visible.size() == matrices.size()) return ShadowMeshDraw::drawOpaque(mesh, shader);

			submit(geometry, shader, model);
			return true;
		}

		// Adjacent opaque meshes share the position/index streams. Keep
		// original ordering and leave alpha and existing instances alone.
		std::shared_ptr<Mesh> first;
		int flush(Shader& shader)
		{
			if (!first) return 0;
			if (visible.size() == 1) ShadowMeshDraw::drawOpaque(first, shader);
			else submit(first->getGeometry(), shader, glm::mat4(1.f));
			first.reset();
			visible.clear();
			return 1;
		}

		int append(const std::shared_ptr<Mesh>& mesh, Shader& shader,
			const Frustum* face, PBRShadowAtlasStats& stats)
		{
			const auto geometry = mesh->getGeometry();
			if (mesh->getType() != ObjectType::Mesh || !geometry ||
				!geometry->getPositionBuffer() || !geometry->getIndexBuffer())
			{
				const int pending = flush(shader);
				const bool drawn = face ? draw(mesh, shader, *face, stats)
					: ShadowMeshDraw::drawOpaque(mesh, shader);
				return pending + int(drawn);
			}
			const int pending = first && first->getGeometry() != geometry ? flush(shader) : 0;
			if (!first)
			{
				first = mesh;
				visible.clear();
			}
			visible.push_back(mesh->getModelMatrix());
			return pending;
		}

		void submit(const std::shared_ptr<Geometry>& geometry, Shader& shader, const glm::mat4& model)
		{
			if (!vao)
			{
				glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &previousArray);
				glGenVertexArrays(1, &vao);
				glGenBuffers(1, &buffer);
				glBindVertexArray(vao);
				glEnableVertexAttribArray(0);
				glBindBuffer(GL_ARRAY_BUFFER, buffer);
				// shadowDistance.vert: position 0 and matrix columns 5..8.
				for (GLuint i = 0; i < 4; ++i)
				{
					glEnableVertexAttribArray(5 + i);
					glVertexAttribPointer(5 + i, 4, GL_FLOAT, GL_FALSE, sizeof(glm::mat4),
						reinterpret_cast<void*>(sizeof(glm::vec4) * i));
					glVertexAttribDivisor(5 + i, 1);
				}
			}
			else glBindVertexArray(vao);
			glBindBuffer(GL_ARRAY_BUFFER, geometry->getPositionBuffer());
			glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 3 * sizeof(float), nullptr);
			glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, geometry->getIndexBuffer());
			glBindBuffer(GL_ARRAY_BUFFER, buffer);
			glBufferData(GL_ARRAY_BUFFER, visible.size() * sizeof(glm::mat4), visible.data(), GL_STREAM_DRAW);
			shader.setInt("useInstanceMatrix", 1);
			shader.setMat4("modelMatrix", model);
			ProfileCounters::addMeshDraws();
			glDrawElementsInstanced(GL_TRIANGLES, geometry->getIndicesCount(), GL_UNSIGNED_INT,
				nullptr, static_cast<GLsizei>(visible.size()));
			glBindVertexArray(0);
			glBindBuffer(GL_ARRAY_BUFFER, previousArray);
		}
	};

	bool isShadowCacheable(const std::vector<std::shared_ptr<Mesh>>& meshes)
	{
		for (const auto& mesh : meshes)
		{
			if (mesh && mesh->getType() == ObjectType::InstancedMesh && mesh->getCastShadow())
			{
				// OPT-01: an InstancedMesh that casts shadows keeps the old
				// conservative path. Its per-instance matrices can change
				// through paths that do not bump a single revision (direct
				// uploads, legacy loaders writing mInstanceMatrices), so a
				// missed invalidation would leave stale shadows. Instanced
				// meshes that opted out of shadow casting (the default solar
				// belt) never contribute texels to the atlas, so they must
				// not disable the cache for everything else.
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

	// Frozen meshes and material copies alternate physical addresses every
	// frame. Their source id already includes resource replacement. Live
	// meshes retain the original address-based invalidation.
	std::uint64_t casterIdentity(const Mesh& mesh)
	{
		return mesh.frozenCasterId() ? mesh.frozenCasterId() : reinterpret_cast<std::uintptr_t>(&mesh);
	}

	// Identity and current transform of a caster, so that a face is only redrawn
	// when one of the meshes visible from it actually changed.
	std::uint64_t hashCaster(std::uint64_t seed, const std::shared_ptr<Mesh>& mesh)
	{
		const auto identity = casterIdentity(*mesh);
		seed = hashCombine(seed, identity);
		seed = hashMatrix(seed, mesh->getModelMatrix());
		return hashCombine(seed, PBRAlphaShadowBinder::isAlphaMaskedPbrMesh(mesh) ? 1u : 0u);
	}

	// OPT-01: fingerprint of everything about the caster SET that the shadow
	// pass reads but the transform revision does not cover: which meshes are
	// casters (setCastShadow() does not bump Object::getTransformRevision),
	// their geometry/material identity and the PBR alpha-mask parameters that
	// decide whether the alpha-tested shadow shader draws them. Non-casters are
	// skipped on purpose: a rotating belt that does not cast shadows must not
	// invalidate the atlas. Instanced casters keep the atlas non-cacheable (see
	// isShadowCacheable), but their instance revisions are still folded in so
	// the fingerprint is complete if that policy changes.
	std::uint64_t computeCasterSignature(const std::vector<std::shared_ptr<Mesh>>& meshes)
	{
		std::uint64_t signature = 0x5bf03635u;
		std::uint64_t casterCount = 0;
		for (const auto& mesh : meshes)
		{
			if (!mesh || !mesh->getCastShadow())
			{
				continue;
			}

			++casterCount;
			signature = hashCombine(signature, casterIdentity(*mesh));
			const auto geometry = mesh->getGeometry();
			signature = hashCombine(signature, geometry
				? static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(geometry.get()))
				: 0u);
			const auto& material = mesh->getMaterialRef();
			signature = hashCombine(signature, material && !mesh->frozenCasterId()
				? static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(material.get()))
				: 0u);
			if (material && material->getMaterialType() == MaterialType::PBRMaterial)
			{
				const auto pbrMaterial = std::static_pointer_cast<PBRMaterial>(material);
				const auto alphaMask = pbrMaterial->alphaMaskState();
				signature = hashCombine(signature, alphaMask.useAlphaMask ? 1u : 0u);
				signature = hashFloatBits(signature, alphaMask.alphaCutoff);
				const auto textures = pbrMaterial->textureState();
				const auto& albedoMap = textures.albedoMap ? *textures.albedoMap : nullptr;
				signature = hashCombine(signature, albedoMap
					? static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(albedoMap.get()))
					: 0u);
			}
			if (mesh->getType() == ObjectType::InstancedMesh)
			{
				const auto instanced = std::static_pointer_cast<InstancedMesh>(mesh);
				signature = hashCombine(signature, instanced->getInstanceRevision());
				signature = hashCombine(signature, instanced->getInstanceSetEpoch());
				signature = hashCombine(signature, instanced->getVisibleRevision());
			}
		}
		return hashCombine(signature, casterCount);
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

	const std::uint64_t casterSignature = computeCasterSignature(meshes);
	stats.directionalDrawCalls = renderDirectionalAtlas(
		camera,
		meshes,
		dirLight,
		targets,
		stats,
		shaderLibrary,
		casterSignature
	);
	stats.pointDrawCalls = renderPointAtlas(
		meshes,
		pointLights,
		targets,
		stats,
		shaderLibrary,
		stats.pointFacesRendered,
		casterSignature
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
	ShaderLibrary& shaderLibrary,
	std::uint64_t casterSignature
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
		mCache.directionalLayerCount == layerCount &&
		mCache.directionalCasterSignature == casterSignature)
	{
		return 0;
	}

	int drawCalls = 0;
	glViewport(0, 0, stats.directionalResolution, stats.directionalResolution);
	ShadowStream stream;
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

		const VisibilityView lightView(lightMatrices[static_cast<std::size_t>(layer)]);

		for (const auto& mesh : meshes)
		{
			// Non-casters never write depth: skipping them early is identical to
			// the old flow (ShadowMeshDraw::draw rejected them) without paying
			// for frustum tests and uniform uploads.
			if (!mesh || !mesh->getCastShadow())
			{
				continue;
			}

			if (PBRAlphaShadowBinder::isAlphaMaskedPbrMesh(mesh))
			{
				continue;
			}

			if (!lightView.visible(*mesh))
			{
				continue;
			}

			drawCalls += stream.append(mesh, *shadowShader, nullptr, stats);
		}
		drawCalls += stream.flush(*shadowShader);
		shadowShader->end();

		if (alphaShadowShader)
		{
			alphaShadowShader->begin();
			for (const auto& mesh : meshes)
			{
				if (!mesh || !mesh->getCastShadow())
				{
					continue;
				}

				if (!lightView.visible(*mesh))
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
	mCache.directionalCasterSignature = casterSignature;

	return drawCalls;
}

int PBRShadowAtlasRenderPass::renderPointAtlas(
	const std::vector<std::shared_ptr<Mesh>>& meshes,
	const std::vector<std::shared_ptr<PointLight>>& pointLights,
	const PBRShadowAtlasRenderTargets& targets,
	PBRShadowAtlasStats& stats,
	ShaderLibrary& shaderLibrary,
	int& renderedFaceCount,
	std::uint64_t casterSignature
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
		mCache.pointLightCount == static_cast<int>(pointLights.size()) &&
		mCache.pointCasterSignature == casterSignature;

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
	ShadowStream stream;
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

			const VisibilityView lightView(shadowMatrix);
			const auto faceFrustum = Frustum::fromViewProjection(shadowMatrix);

			// Content fingerprint of this face: light matrix plus identity and
			// transform of every caster that passes the face frustum. A moving
			// object only changes the hash of the faces it overlaps, so only
			// those faces are redrawn.
			// The caster signature seeds the per-face hash so that caster-set
			// and material/alpha-mask changes refresh every face even when the
			// transform revision and the model matrices stayed the same.
			std::uint64_t contentHash = hashMatrix(hashCombine(0, casterSignature), shadowMatrix);
			int visibleCasterCount = 0;
			for (const auto& mesh : meshes)
			{
				if (!mesh || !mesh->getCastShadow())
				{
					continue;
				}

				if (!lightView.visible(*mesh))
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
				if (!mesh || !mesh->getCastShadow())
				{
					continue;
				}

				if (PBRAlphaShadowBinder::isAlphaMaskedPbrMesh(mesh))
				{
					continue;
				}

				if (!lightView.visible(*mesh))
				{
					continue;
				}

				drawCalls += stream.append(mesh, *shadowDistanceShader, &faceFrustum, stats);
			}
			drawCalls += stream.flush(*shadowDistanceShader);
			shadowDistanceShader->end();

			if (alphaPointShadowShader)
			{
				alphaPointShadowShader->begin();
				for (const auto& mesh : meshes)
				{
					if (!mesh || !mesh->getCastShadow())
					{
						continue;
					}

					if (!lightView.visible(*mesh))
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
	mCache.pointCasterSignature = casterSignature;

	return drawCalls;
}
