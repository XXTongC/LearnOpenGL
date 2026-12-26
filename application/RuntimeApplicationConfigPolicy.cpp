#include "RuntimeApplicationConfigPolicy.h"

#include "RuntimeApplicationConfig.h"
#include "RuntimeEditorLifecycleConfig.h"
#include "RuntimeFrameLifecycleConfig.h"
#include "RuntimeGraphicsLifecycleTypes.h"
#include "../engine/EngineDesc.h"
#include "../tools/editor/EditorUiModuleProfile.h"

namespace GL_RUNTIME
{
	GLengine::EngineDesc RuntimeApplicationConfigPolicy::makeEngineDesc(
		const RuntimeApplicationShellConfig& shellConfig
	)
	{
		GLengine::EngineDesc desc{};
		desc.runMode = shellConfig.verification.enabled
			? GLengine::EngineRunMode::Verification
			: GLengine::EngineRunMode::Editor;
		desc.viewportWidth = shellConfig.window.width;
		desc.viewportHeight = shellConfig.window.height;
		return desc;
	}

	RuntimeFrameLifecycleConfig RuntimeApplicationConfigPolicy::makeFrameLifecycleConfig(
		const RuntimeApplicationShellConfig& shellConfig
	)
	{
		RuntimeFrameLifecycleConfig config{};
		config.enableGui = shellConfig.enableGui;
		config.frameClock = shellConfig.frameClock;
		config.verification = shellConfig.verification;
		config.threaded = shellConfig.threaded;
		config.productionFrameLimit = shellConfig.productionFrameLimit;
		config.production = shellConfig.production;
		return config;
	}

	RuntimeEditorLifecycleConfig RuntimeApplicationConfigPolicy::makeEditorLifecycleConfig(
		RuntimeApplicationShellConfig& shellConfig,
		GLFWwindow* window
	)
	{
		RuntimeEditorLifecycleConfig config{};
		config.enableGui = shellConfig.enableGui;
		config.window = window;
		config.editorOrbitAngle = &shellConfig.editorOrbitAngle;
		config.editorUiModulePolicy.includeCoreEditorUi = shellConfig.enableCoreEditorUiModule;
		config.editorUiModulePolicy.includeSampleEditorUi = shellConfig.enableSampleEditorUiModule;
		return config;
	}

	void RuntimeApplicationConfigPolicy::applyEditorUiModuleProfile(
		RuntimeApplicationShellConfig& shellConfig,
		const GL_EDITOR::EditorUiModuleProfile& profile
	)
	{
		if (!shellConfig.coreEditorUiModuleCommandLineOverride)
		{
			shellConfig.enableCoreEditorUiModule = profile.enableCoreEditorUiModule;
		}

		if (!shellConfig.sampleEditorUiModuleCommandLineOverride)
		{
			shellConfig.enableSampleEditorUiModule = profile.enableSampleEditorUiModule;
		}
	}

	RuntimeGraphicsLifecycleConfig RuntimeApplicationConfigPolicy::makeGraphicsLifecycleConfig(
		const RuntimeApplicationShellConfig& shellConfig
	)
	{
		RuntimeGraphicsLifecycleConfig config{};
		config.viewportWidth = shellConfig.window.width;
		config.viewportHeight = shellConfig.window.height;
		return config;
	}

	const RuntimeVerificationConfig& RuntimeApplicationConfigPolicy::verificationConfig(
		const RuntimeApplicationShellConfig& shellConfig
	)
	{
		return shellConfig.verification;
	}
}
