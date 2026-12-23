#include "RuntimeApplicationStartupLifecycle.h"

#include "RuntimeApplicationConfig.h"
#include "RuntimeApplicationContentStartupLifecycle.h"
#include "RuntimeApplicationEditorStartupLifecycle.h"
#include "RuntimeApplicationEngineStartupLifecycle.h"
#include "RuntimeApplicationFrameStartupLifecycle.h"
#include "RuntimeApplicationGraphicsStartupLifecycle.h"
#include "RuntimeApplicationShutdownLifecycle.h"
#include "RuntimeApplicationWindowStartupLifecycle.h"
#include "RuntimeApplicationState.h"
#include "RuntimeFramePipelineVerification.h"
#include "RuntimeFrameBaselineReplay.h"
#include "RuntimeSolarSystemVerification.h"
#include "RuntimeWindowLifecycleTypes.h"

namespace GL_RUNTIME
{
	bool RuntimeApplicationStartupLifecycle::initialize(
		RuntimeApplicationState& state,
		RuntimeApplicationShellConfig& config
	)
	{
		if (!RuntimeApplicationEngineStartupLifecycle::initializeEngine(state, config))
		{
			return false;
		}

		if (!RuntimeApplicationWindowStartupLifecycle::initializeWindow(state, config))
		{
			return false;
		}

		RuntimeApplicationGraphicsStartupLifecycle::initializeGraphics(config);

		const RuntimeWindowSnapshot window =
			RuntimeApplicationWindowStartupLifecycle::captureWindowSnapshot();
		if (!RuntimeApplicationContentStartupLifecycle::prepareContent(state, config, window))
		{
			// Bootstrapper skips shutdown callbacks when initialization fails.
			RuntimeApplicationShutdownLifecycle::cleanup(state, config.verification);
			RuntimeApplicationShutdownLifecycle::destroy();
			return false;
		}

		if (config.verification.framePipelineBaseline
			&& !RuntimeFrameBaselineReplay::prepare(state.runtime(), RuntimeFramePipelineVerification::fixture(),
				&state.editorLifecycle()))
		{
			RuntimeApplicationShutdownLifecycle::cleanup(state, config.verification);
			RuntimeApplicationShutdownLifecycle::destroy();
			return false;
		}
		const auto& fixture = RuntimeFramePipelineVerification::fixture();
		if (config.verification.framePipelineBaseline && (fixture == "solar" || fixture == "solar-follow")
			&& !RuntimeSolarSystemVerification::configureBaselineReplay(fixture == "solar-follow"))
		{
			RuntimeApplicationShutdownLifecycle::cleanup(state, config.verification);
			RuntimeApplicationShutdownLifecycle::destroy();
			return false;
		}
		RuntimeApplicationEditorStartupLifecycle::initializeEditor(state, config, window);
		RuntimeApplicationFrameStartupLifecycle::resetFrameLifecycle(state);
		return true;
	}
}
