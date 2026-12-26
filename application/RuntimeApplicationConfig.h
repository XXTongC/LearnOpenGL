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
		bool production{ false };
		bool threaded{ false };
		int productionFrameLimit{ 0 };
		bool enableCoreEditorUiModule{ true };
		bool enableSampleEditorUiModule{ true };
		bool coreEditorUiModuleCommandLineOverride{ false };
		bool sampleEditorUiModuleCommandLineOverride{ false };
		std::string rendererBackendKey{};
		// Set by --project=<dir> (P1-8): optional project root that makes
		// "game:/" virtual scene paths resolvable. Empty unless passed; the
		// runtime then keeps the pre-P1-8 behaviour (plain file paths only).
		std::string projectRoot{};
		// Set by --scene=<path>: a .scene document loaded into the engine world
		// once the scene setup pipeline has finished (P1-6).
		std::string sceneAssetPath{};
		bool strictSceneLoad{ false }; // --strict-scene-load
		// Set by --use-world-scene-builder (P2-4): map that engine world to the
		// render Scene through WorldSceneBuilder instead of keeping the scene the
		// setup pipeline assembled by hand. Off by default: the runtime content
		// path is unchanged unless the flag is passed.
		bool useWorldSceneBuilder{ false };
		RuntimeFrameClockConfig frameClock{};
		RuntimeVerificationConfig verification{};
	};
}
