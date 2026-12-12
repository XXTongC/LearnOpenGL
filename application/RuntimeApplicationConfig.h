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
		RuntimeFrameClockConfig frameClock{};
		RuntimeVerificationConfig verification{};
	};
}
