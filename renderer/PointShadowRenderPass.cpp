#include "PointShadowRenderPass.h"

#include "camera/perspectivecamera.h"
#include "core.h"
#include "framework/shader.h"
#include "light/pointLight.h"
#include "light/shadow/pointLightShadow/pointLightShadow.h"
#include "mesh/mesh.h"
#include "renderer/PBRAlphaShadowBinder.h"
#include "renderer/ShadowCulling.h"
#include "renderer/ShadowMeshDraw.h"
#include "renderer/ShaderLibrary.h"
#include "tools/tools.h"

using namespace GLframework;

ShadowRenderStats PointShadowRenderPass::render(
	const std::vector<std::shared_ptr<Mesh>>& meshes,
	const std::vector<std::shared_ptr<PointLight>>& pointLights,
	ShaderLibrary& shaderLibrary
) const
{
	ShadowRenderStats stats{};
	if (ShadowMeshDraw::isPostProcessPass(meshes) || pointLights.empty())
	{
		return stats;
	}

	GLint preFbo{ 0 };
	glGetIntegerv(GL_FRAMEBUFFER_BINDING, &preFbo);

	GLint preViewPort[4]{};
	glGetIntegerv(GL_VIEWPORT, preViewPort);

	glEnable(GL_DEPTH_TEST);
	glDepthMask(GL_TRUE);
	glDepthFunc(GL_LESS);

	auto depthTexture = PointLightShadow::getSharedDepthTexture();
	const int width = depthTexture->getWidth();
	const int height = depthTexture->getHeight();

	GLuint tempFBO{ 0 };
	glGenFramebuffers(1, &tempFBO);
	glBindFramebuffer(GL_FRAMEBUFFER, tempFBO);
	glViewport(0, 0, width, height);
	glDrawBuffer(GL_NONE);
	glReadBuffer(GL_NONE);

	stats.pointLightCount = static_cast<int>(pointLights.size());
	for (size_t i = 0; i < pointLights.size(); ++i)
	{
		const auto& pointLight = pointLights[i];
		if (!pointLight || !pointLight->getCastShadow() || !pointLight->getShadow())
		{
			continue;
		}

		const auto& pointShadow = std::static_pointer_cast<PointLightShadow>(pointLight->getShadow());
		pointShadow->setShadowMapIndex(static_cast<int>(i));
		auto shadowDistanceShader = shaderLibrary.getShadowDistanceShader();
		auto alphaPointShadowShader = shaderLibrary.getPbrAlphaPointShadowShader();

		for (unsigned int face = 0; face < 6; ++face)
		{
			++stats.pointFaceCount;
			const int layerIndex = pointShadow->getShadowMapIndex() * 6 + static_cast<int>(face);
			glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, depthTexture->getTexture(), 0, layerIndex);
			glClear(GL_DEPTH_BUFFER_BIT);

			const glm::mat4 shadowProj = std::static_pointer_cast<PerspectiveCamera>(pointShadow->mCamera)->getProjectionMatrix();
			const glm::mat4 shadowView = glm::lookAt(
				pointLight->getPosition(),
				pointLight->getPosition() + Tools::getCubemapFaceDirection(face),
				Tools::getCubemapFaceUp(face)
			);
			const glm::mat4 shadowMatrix = shadowProj * shadowView;

			glm::vec4 frustumPlanes[6]{};
			buildFrustumPlanes(shadowMatrix, frustumPlanes);

			shadowDistanceShader->begin();
			shadowDistanceShader->setMat4("lightSpaceMatrix", shadowMatrix);
			shadowDistanceShader->setVector3("lightPos", pointLight->getPosition());
			shadowDistanceShader->setFloat("far_plane", pointShadow->mCamera->mFar);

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
					++stats.pointDrawCalls;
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
						++stats.pointDrawCalls;
						++stats.pointAlphaMaskedDrawCalls;
					}
				}
				alphaPointShadowShader->end();
			}
		}
	}

	glDeleteFramebuffers(1, &tempFBO);
	glBindFramebuffer(GL_FRAMEBUFFER, preFbo);
	glViewport(preViewPort[0], preViewPort[1], preViewPort[2], preViewPort[3]);
	return stats;
}
