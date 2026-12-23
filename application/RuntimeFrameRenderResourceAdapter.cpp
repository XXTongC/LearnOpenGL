#include "RuntimeFrameRenderResourceAdapter.h"

#include "RuntimeCameraLightState.h"
#include "RuntimeRenderResourceState.h"
#include "VfxSession.h"
#include "../materials/MaterialTypes.h"
#include "../renderer/FrameRenderTargets.h"
#include "../renderer/PostProcessPass.h"
#include "../renderer/PostProcessSettings.h"
#include "../renderer/RendererVfxFrame.h"
#include "../renderer/renderer.h"

void GL_RUNTIME::RuntimeFrameRenderResourceAdapter::renderSceneColor(
	RuntimeRenderResourceState& renderResources,
	const RuntimeCameraLightState& cameraLights,
	const FrameExtras* frameExtras
)
{
	const GLframework::FrameRenderTargets& targets = renderResources.frameRenderTargets();
	GLframework::RendererVfxFrame vfxFrame{};
	vfxFrame.snapshot = (frameExtras != nullptr && frameExtras->hasVfx()) ? frameExtras->snapshot : nullptr;
	vfxFrame.extraOpaqueMeshes = frameExtras != nullptr ? &frameExtras->extraMeshes : nullptr;
	vfxFrame.sceneGeneration = frameExtras != nullptr ? frameExtras->sceneGeneration : 0;
	vfxFrame.frameId = frameExtras != nullptr ? frameExtras->frameId : 0;
	vfxFrame.viewportWidth = static_cast<int>(targets.getWidth());
	vfxFrame.viewportHeight = static_cast<int>(targets.getHeight());
	if (frameExtras != nullptr)
	{
		vfxFrame.smoothAnchor = frameExtras->smoothAnchor;
	}
	renderResources.renderer()->render(
		renderResources.sceneOffScreen(),
		cameraLights.camera,
		cameraLights.dirLight,
		cameraLights.spotLight,
		cameraLights.pointLights,
		cameraLights.ambientLight,
		targets.getSceneFbo(),
		&vfxFrame
	);
}

void GL_RUNTIME::RuntimeFrameRenderResourceAdapter::releaseVfxResources(
	RuntimeRenderResourceState& renderResources
)
{
	if (renderResources.renderer())
	{
		renderResources.renderer()->releaseVfxResources();
	}
}

void GL_RUNTIME::RuntimeFrameRenderResourceAdapter::resolveSceneColor(
	RuntimeRenderResourceState& renderResources
)
{
	renderResources.postProcessPass().resolveMultisample(
		renderResources.frameRenderTargets().getMultisample(),
		renderResources.frameRenderTargets().getResolved()
	);
}

void GL_RUNTIME::RuntimeFrameRenderResourceAdapter::renderBloom(
	RuntimeRenderResourceState& renderResources,
	const GLframework::PostProcessSettings& postProcessSettings
)
{
	if (!postProcessSettings.bloomEnabled)
	{
		return;
	}

	renderResources.postProcessPass().extractBloomBright(
		renderResources.bloom(),
		renderResources.frameRenderTargets().getResolved(),
		renderResources.frameRenderTargets().getBloomBright(),
		postProcessSettings.bloomThreshold
	);
	renderResources.postProcessPass().blurBloom(
		renderResources.bloom(),
		renderResources.frameRenderTargets().getBloomBright(),
		renderResources.frameRenderTargets().getBloomPing(),
		renderResources.frameRenderTargets().getBloomPong(),
		postProcessSettings.bloomIterations
	);
}

void GL_RUNTIME::RuntimeFrameRenderResourceAdapter::renderScreenComposite(
	RuntimeRenderResourceState& renderResources,
	const GLframework::PostProcessSettings& postProcessSettings,
	int framebufferWidth,
	int framebufferHeight
)
{
	renderResources.postProcessPass().renderScreenComposite(
		renderResources.screenQuad(),
		renderResources.renderer()->getShader(GLframework::MaterialType::ScreenMaterial),
		postProcessSettings,
		framebufferWidth,
		framebufferHeight
	);
}
