#include "renderer.h"

#include <chrono>
#include <cmath>
#include <vector>

#include "camera/camera.h"
#include "core.h"
#include "framework/geometry.h"
#include "framework/scene.h"
#include "framework/shader.h"
#include "framework/texture.h"
#include "mesh/mesh.h"
#include "renderer/EnvironmentRenderTargets.h"
#include "renderer/EnvironmentProfile.h"
#include "renderer/FrameRenderState.h"
#include "renderer/IBLDebugPass.h"
#include "renderer/IBLPrecomputePass.h"
#include "renderer/PBRDepthPrepass.h"
#include "renderer/PBRDeferredClusteredLightDebugPass.h"
#include "renderer/PBRDeferredLightingPass.h"
#include "renderer/PBRDeferredTiledLightDebugPass.h"
#include "renderer/PBRGBufferDebugPass.h"
#include "renderer/PBRGBufferPass.h"
#include "renderer/PBRGBufferRenderTargets.h"
#include "renderer/PBRSceneRenderPass.h"
#include "renderer/PBRShadowAtlasRenderPass.h"
#include "renderer/PBRShadowAtlasRenderTargets.h"
#include "renderer/RenderQueue.h"
#include "renderer/RendererFrameContext.h"
#include "renderer/RendererFramePassRegistry.h"
#include "renderer/RendererFramePassProfile.h"
#include "renderer/RendererFrameStats.h"
#include "renderer/RendererGpuTimerQueryPool.h"
#include "renderer/RendererVfxFrame.h"
#include "renderer/SceneRenderPass.h"
#include "renderer/ShaderLibrary.h"
#include "renderer/ShadowRenderer.h"
#include "renderer/vfx/VfxRenderer.h"
#include "renderer/vfx/VfxViewBuilder.h"

using namespace GLframework;

namespace
{
	// A deferred plan writes scene colour through GBuffer passes; the depth of
	// the scene colour target is not proven to be a readable same-view scene
	// depth, so additive VFX must not run on it (07 C5: NoSceneDepth, never a
	// silent depth-test bypass).
	bool passPlanUsesDeferredLighting(const std::vector<const RendererFramePassDefinition*>& passPlan)
	{
		for (const auto* pass : passPlan)
		{
			if (pass == nullptr)
			{
				continue;
			}
			switch (pass->key)
			{
			case RendererFramePassKey::PBRGBuffer:
			case RendererFramePassKey::PBRDeferredLighting:
			case RendererFramePassKey::PBRDeferredTiledLightDebug:
			case RendererFramePassKey::PBRDeferredClusteredLightDebug:
			case RendererFramePassKey::PBRGBufferDebug:
				return true;
			default:
				break;
			}
		}
		return false;
	}

	// Failure skip reasons are static literals: RendererFrameStats borrows the
	// pointer, the Result's error message does not outlive the call.
	const char* staticVfxSkipReason(GL_VFX::ErrorCode code)
	{
		switch (code)
		{
		case GL_VFX::ErrorCode::StalePacket:
			return "StalePacket";
		case GL_VFX::ErrorCode::NoSceneDepth:
			return "NoSceneDepth";
		case GL_VFX::ErrorCode::InvalidField:
			return "InvalidField";
		default:
			return "VfxError";
		}
	}

	// VFX additive scene-colour step (02 §3, 07 C5/C7): runs after every scene
	// pass and before the renderer GPU timers close. The regular pass plan and
	// the shadow candidates are untouched; only the opaque queues received the
	// frame's extra meshes during BeginFrame. Every skip is recorded with a
	// reason and makes zero VFX GL calls.
	void runVfxAdditiveStep(
		RendererFrameContext& context,
		const RendererVfxFrame* vfxFrame,
		bool deferredPlan,
		GL_VFX::VfxRenderer& vfxRenderer,
		RendererFrameStats& stats
	)
	{
		stats.vfxDeferredPath = deferredPlan;
		auto markSkipped = [&stats](const char* reason, GL_VFX::ErrorCode code)
		{
			stats.vfxExecuted = false;
			stats.vfxSkipped = true;
			stats.vfxSkipReason = reason;
			stats.vfxErrorCode = GL_VFX::errorCodeName(code);
		};

		if (vfxFrame == nullptr)
		{
			markSkipped("NoFrameExtras", GL_VFX::ErrorCode::None);
			return;
		}
		stats.vfxSceneGeneration = vfxFrame->sceneGeneration;
		stats.vfxFrameId = vfxFrame->frameId;
		if (vfxFrame->snapshot == nullptr)
		{
			markSkipped("NoSnapshot", GL_VFX::ErrorCode::None);
			return;
		}
		if (context.camera == nullptr)
		{
			markSkipped("NoCamera", GL_VFX::ErrorCode::InvalidField);
			return;
		}

		// One camera view per Renderer::render call: viewId is always 0. A
		// multi-view caller builds its own packets through buildView/draw.
		GL_VFX::ViewInput input{};
		input.sceneGeneration = vfxFrame->sceneGeneration;
		input.frameId = vfxFrame->frameId;
		input.viewId = 0;
		input.view = context.camera->getViewMatrix();
		input.projection = context.camera->getProjectionMatrix();
		input.orthographic = std::abs(input.projection[3][3] - 1.0f) < 0.5f;
		input.cameraRight = GL_VFX::Vec3{ input.view[0][0], input.view[1][0], input.view[2][0] };
		input.cameraUp = GL_VFX::Vec3{ input.view[0][1], input.view[1][1], input.view[2][1] };
		input.cameraPosition = GL_VFX::Vec3{ context.camera->mPosition.x, context.camera->mPosition.y, context.camera->mPosition.z };
		input.nearClip = context.camera->mNear;
		input.viewportWidth = vfxFrame->viewportWidth;
		input.viewportHeight = vfxFrame->viewportHeight;
		input.smoothAnchor = vfxFrame->smoothAnchor;

		const auto buildStart = std::chrono::steady_clock::now();
		const GL_VFX::Result<GL_VFX::ViewPacket> buildResult = GL_VFX::buildView(*vfxFrame->snapshot, input);
		const auto buildEnd = std::chrono::steady_clock::now();
		stats.vfxCpuBuildMs = std::chrono::duration<double, std::milli>(buildEnd - buildStart).count();
		if (!buildResult.ok)
		{
			markSkipped(staticVfxSkipReason(buildResult.error.code), buildResult.error.code);
			return;
		}
		const GL_VFX::ViewPacket& packet = buildResult.value;
		stats.vfxActiveEffects = packet.stats.activeEffects;
		stats.vfxVisibleEffects = packet.stats.visibleEffects;
		stats.vfxHistoryPoints = packet.stats.historyPoints;
		stats.vfxDropped = packet.stats.dropped;

		GL_VFX::DrawTarget target{};
		target.sceneGeneration = vfxFrame->sceneGeneration;
		target.frameId = vfxFrame->frameId;
		target.viewId = packet.viewId;
		target.hdrFbo = context.fbo;
		target.width = vfxFrame->viewportWidth;
		target.height = vfxFrame->viewportHeight;
		target.samples = 1;
		target.depthValid = !deferredPlan;
		target.mode = context.globalMaterial != nullptr ? GL_VFX::VfxDrawMode::DebugOverride : GL_VFX::VfxDrawMode::Normal;
		stats.vfxDepthValid = target.depthValid;

		const GL_VFX::Result<GL_VFX::DrawStats> drawResult = vfxRenderer.draw(packet, target);
		if (!drawResult.ok)
		{
			markSkipped(staticVfxSkipReason(drawResult.error.code), drawResult.error.code);
			return;
		}
		const GL_VFX::DrawStats& drawStats = drawResult.value;
		stats.vfxExecuted = drawStats.executed;
		stats.vfxSkipped = !drawStats.executed;
		stats.vfxSkipReason = drawStats.skipReason;
		stats.vfxErrorCode = GL_VFX::errorCodeName(drawStats.errorCode);
		stats.vfxViewId = drawStats.viewId;
		stats.vfxRibbonVertices = drawStats.ribbonVertices;
		stats.vfxRibbonTriangles = drawStats.ribbonTriangles;
		stats.vfxRibbonDrawCalls = drawStats.ribbonDrawCalls;
		stats.vfxSpriteInstances = drawStats.spriteInstances;
		stats.vfxSpriteDrawCalls = drawStats.spriteDrawCalls;
		stats.vfxDrawCalls = drawStats.drawCalls();
		stats.vfxUploadedBytes = drawStats.uploadedBytes;
		stats.vfxCpuUploadMs = drawStats.cpuUploadMs;
		stats.vfxCpuDrawMs = drawStats.cpuDrawMs;
		stats.vfxGpuTimingAvailable = drawStats.gpuTimingAvailable;
		stats.vfxGpuTimingPending = drawStats.gpuTimingPending;
		stats.vfxGpuTimeMs = drawStats.gpuTimeMs;
		stats.vfxGpuSourceFrameId = drawStats.gpuSourceFrameId;
	}
}

struct Renderer::Impl
{
	Impl()
	{
		shaderLibrary.initialize();
		environmentRenderTargets.initialize();
	}

	ShaderLibrary shaderLibrary{};
	FrameRenderState frameRenderState{};
	RenderQueue renderQueue{};
	ShadowRenderer shadowRenderer{};
	SceneRenderPass sceneRenderPass{};
	PBRDepthPrepass pbrDepthPrepass{};
	PBRGBufferPass pbrGBufferPass{};
	PBRDeferredLightingPass pbrDeferredLightingPass{};
	PBRDeferredTiledLightDebugPass pbrDeferredTiledLightDebugPass{};
	PBRDeferredClusteredLightDebugPass pbrDeferredClusteredLightDebugPass{};
	PBRGBufferDebugPass pbrGBufferDebugPass{};
	PBRSceneRenderPass pbrSceneRenderPass{};
	IBLDebugPass iblDebugPass{};
	PBRShadowAtlasRenderPass pbrShadowAtlasPass{};
	PBRShadowAtlasRenderTargets pbrShadowAtlasTargets{};
	PBRGBufferRenderTargets pbrGBufferTargets{};
	EnvironmentRenderTargets environmentRenderTargets{};
	IBLPrecomputePass iblPrecomputePass{};
	RendererGpuTimerQueryPool gpuTimerQueries{};
	RendererFrameStats lastFrameStats{};
	RendererFramePassProfile* slotProfile{};
	RendererFrameStats* slotStats{};
	RendererFramePassProfile framePassProfile{};
	GL_VFX::VfxRenderer vfxRenderer{};
};

Renderer::Renderer()
	: mImpl(std::make_unique<Impl>())
{
}

Renderer::~Renderer() = default;

void Renderer::setClearColor(glm::vec3 color)
{
	glClearColor(color.r, color.g, color.b, 1.0f);
}

std::shared_ptr<Shader> Renderer::getShader(MaterialType type)
{
	return mImpl->shaderLibrary.get(type);
}

std::shared_ptr<Shader> Renderer::getIBLCaptureShader() const
{
	return mImpl->shaderLibrary.getEquirectangularToCubemapShader();
}

std::shared_ptr<Shader> Renderer::getIBLBrdfLutShader() const
{
	return mImpl->shaderLibrary.getBrdfLutShader();
}

const EnvironmentRenderTargets& Renderer::getEnvironmentRenderTargets() const
{
	return mImpl->environmentRenderTargets;
}

EnvironmentRenderTargets& Renderer::getEnvironmentRenderTargets()
{
	return mImpl->environmentRenderTargets;
}

const IBLPrecomputePass& Renderer::getIBLPrecomputePass() const
{
	return mImpl->iblPrecomputePass;
}

IBLPrecomputePass& Renderer::getIBLPrecomputePass()
{
	return mImpl->iblPrecomputePass;
}

const RendererFrameStats& Renderer::getLastFrameStats() const
{
	return mImpl->lastFrameStats;
}

const RendererFramePassProfile& Renderer::getFramePassProfile() const
{
	return mImpl->framePassProfile;
}

RendererFramePassProfile& Renderer::getFramePassProfile()
{
	return mImpl->framePassProfile;
}

bool Renderer::precomputeEnvironment(
	const std::shared_ptr<Texture>& equirectangularMap,
	const std::shared_ptr<Mesh>& captureCube,
	const std::shared_ptr<Mesh>& brdfQuad
)
{
	mImpl->environmentRenderTargets.setPrecomputedEnvironment(false);

	if (!mImpl->iblPrecomputePass.captureEnvironmentMap(equirectangularMap, mImpl->environmentRenderTargets, captureCube, mImpl->shaderLibrary))
	{
		return false;
	}

	if (!mImpl->iblPrecomputePass.computeIrradianceMap(mImpl->environmentRenderTargets, captureCube, mImpl->shaderLibrary))
	{
		return false;
	}

	if (!mImpl->iblPrecomputePass.computePrefilterMap(mImpl->environmentRenderTargets, captureCube, mImpl->shaderLibrary))
	{
		return false;
	}

	if (!mImpl->iblPrecomputePass.computeBrdfLut(mImpl->environmentRenderTargets, brdfQuad, mImpl->shaderLibrary))
	{
		return false;
	}

	mImpl->environmentRenderTargets.setPrecomputedEnvironment(true);
	return true;
}

bool Renderer::precomputeEnvironment(const EnvironmentProfile& profile)
{
	if (!profile.hasEnvironmentSource())
	{
		return false;
	}

	auto environment = EnvironmentTextureLoader::loadEquirectangular(profile);
	if (!environment)
	{
		return false;
	}

	auto captureCubeGeometry = Geometry::createBox(getIBLCaptureShader(), 2.0f, 2.0f, 2.0f);
	auto captureCube = std::make_shared<Mesh>(captureCubeGeometry, nullptr);
	captureCube->setName("IBL Capture Cube");

	auto brdfQuadGeometry = Geometry::createScreenPlane(getIBLBrdfLutShader());
	auto brdfQuad = std::make_shared<Mesh>(brdfQuadGeometry, nullptr);
	brdfQuad->setName("IBL BRDF LUT Quad");

	return precomputeEnvironment(environment, captureCube, brdfQuad);
}

void Renderer::setRenderSlot(RendererFramePassProfile* profile, RendererFrameStats* stats)
{
	// No draw list may retain the previous slot after its receipt is issued.
	if (!profile) mImpl->renderQueue.clear();
	mImpl->slotProfile = profile;
	mImpl->slotStats = stats;
}

void Renderer::acceptFrameStats(const RendererFrameStats& stats)
{
	mImpl->lastFrameStats = stats;
}

void Renderer::render(
	std::shared_ptr<Scene> scene,
	Camera* camera,
	std::shared_ptr<DirectionalLight> dirLight,
	std::shared_ptr<SpotLight> spotLight,
	const std::vector<std::shared_ptr<PointLight>>& pointLights,
	std::shared_ptr<AmbientLight> ambient,
	unsigned int fbo,
	const RendererVfxFrame* vfxFrame
)
{
	// Keep UI state separate from in-flight frame output.
	auto& profile = mImpl->slotProfile ? *mImpl->slotProfile : mImpl->framePassProfile;
	auto& stats = mImpl->slotStats ? *mImpl->slotStats : mImpl->lastFrameStats;
	stats = {};
	mImpl->pbrShadowAtlasTargets.resetFrameStats();
	mImpl->gpuTimerQueries.beginFrame(profile.rendererGpuTimingEnabled, stats);
	RendererFrameContext frameContext{
		scene,
		camera,
		dirLight,
		spotLight,
		&pointLights,
		ambient,
		mGlobalMaterial,
		fbo,
		&mImpl->frameRenderState,
		&mImpl->renderQueue,
		&mImpl->shadowRenderer,
		&mImpl->sceneRenderPass,
		&mImpl->pbrDepthPrepass,
		&mImpl->pbrGBufferPass,
		&mImpl->pbrDeferredLightingPass,
		&mImpl->pbrDeferredTiledLightDebugPass,
		&mImpl->pbrDeferredClusteredLightDebugPass,
		&mImpl->pbrGBufferDebugPass,
		&mImpl->pbrSceneRenderPass,
		&mImpl->iblDebugPass,
		&mImpl->pbrShadowAtlasPass,
		&mImpl->pbrShadowAtlasTargets,
		&mImpl->pbrGBufferTargets,
		&mImpl->shaderLibrary,
		&mImpl->environmentRenderTargets,
		&profile,
		&mImpl->gpuTimerQueries,
		&stats
	};
	frameContext.vfxFrame = vfxFrame;

	const auto& passPlan = RendererFramePassRegistry::buildPassPlan(
		mGlobalMaterial
			? profile.globalMaterialOverridePassOrder
			: profile.defaultPassOrder
	);

	for (const auto* pass : passPlan)
	{
		if (!pass)
		{
			continue;
		}

		if (pass->key == RendererFramePassKey::LegacyOpaqueScene ||
			pass->key == RendererFramePassKey::LegacyTransparentScene ||
			pass->key == RendererFramePassKey::GlobalMaterialScene)
		{
			frameContext.legacyShadowMapsNeeded = true;
			break;
		}
	}

	for (const auto* pass : passPlan)
	{
		if (pass)
		{
			RendererFramePassRegistry::executePass(*pass, frameContext);
		}
	}
	runVfxAdditiveStep(frameContext, vfxFrame, passPlanUsesDeferredLighting(passPlan), mImpl->vfxRenderer, stats);
	mImpl->gpuTimerQueries.endFrame(stats);
}

void Renderer::releaseVfxResources()
{
	mImpl->vfxRenderer.release();
}

void Renderer::setVfxGpuTimingEnabled(bool enabled)
{
	mImpl->vfxRenderer.setGpuTimingEnabled(enabled);
}
