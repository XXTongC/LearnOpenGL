#pragma once

namespace GLframework
{
	struct PostProcessSettings;
}

namespace GL_RUNTIME
{
	struct RuntimeCameraLightState;
	struct RuntimeRenderResourceState;
	struct FrameExtras;

	class RuntimeFrameRenderResourceAdapter
	{
	public:
		static void renderSceneColor(
			RuntimeRenderResourceState& renderResources,
			const RuntimeCameraLightState& cameraLights,
			const FrameExtras* frameExtras = nullptr
		);
		static void resolveSceneColor(RuntimeRenderResourceState& renderResources);
		static void renderBloom(
			RuntimeRenderResourceState& renderResources,
			const GLframework::PostProcessSettings& postProcessSettings
		);
		static void renderScreenComposite(
			RuntimeRenderResourceState& renderResources,
			const GLframework::PostProcessSettings& postProcessSettings,
			int framebufferWidth,
			int framebufferHeight
		);
		// Releases renderer-owned VFX GL objects before the GL context dies.
		static void releaseVfxResources(RuntimeRenderResourceState& renderResources);
	};
}
