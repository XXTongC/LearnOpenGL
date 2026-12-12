#pragma once

#include <string>

#include "RuntimeFrameClockTypes.h"
#include "RuntimeVerificationConfig.h"
#include "RuntimeWindowLifecycleTypes.h"

namespace GL_RUNTIME
{
	struct RuntimeApplicationShellConfig
	{
		RuntimeApplicationShellConfig();

		RuntimeWindowConfig window{ 1920, 1080 };
		std::string skyboxTexturePath{ "Texture/bk.jpg" };
		int legacyGrassRows{ 30 };
		int legacyGrassColumns{ 30 };
		float editorOrbitAngle{ 0.0f };
		bool enableGui{ true };
		bool enableCoreEditorUiModule{ true };
		bool enableSampleEditorUiModule{ true };
		bool coreEditorUiModuleCommandLineOverride{ false };
		bool sampleEditorUiModuleCommandLineOverride{ false };
		std::string rendererBackendKey{};
		// Set by --scene=<path>: a .scene document loaded into the engine world
		// once the scene setup pipeline has finished (P1-6).
		std::string sceneAssetPath{};
		// Set by --use-world-scene-builder (P2-4): map that engine world to the
		// render Scene through WorldSceneBuilder instead of keeping the scene the
		// setup pipeline assembled by hand. Off by default: the runtime content
		// path is unchanged unless the flag is passed.
		bool useWorldSceneBuilder{ false };
		RuntimeFrameClockConfig frameClock{};
		RuntimeVerificationConfig verification{};
	};
}
