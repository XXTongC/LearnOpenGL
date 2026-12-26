#include "RuntimeApplicationShutdownCleanupBridge.h"

#include "AppRuntimeContext.h"
#include "RuntimeApplicationShutdownEngineBridge.h"
#include "RuntimeApplicationShutdownVerificationBridge.h"
#include "RuntimeApplicationState.h"
#include "RuntimeFrameLifecycleState.h"
#include "RuntimeEngineLifecycleCleanupRefs.h"
#include "RuntimeFrameRenderResourceAdapter.h"
#include "RuntimeFrameBaselineReplay.h"
#include "RuntimeVerificationConfig.h"

namespace GL_RUNTIME
{
	void RuntimeApplicationShutdownCleanupBridge::cleanup(
		RuntimeApplicationState& state,
		const RuntimeVerificationConfig& config
	)
	{
		state.frameLifecycle().finishProduction();
		if (config.framePipelineBaseline)
		{
			state.runtime().frameExtras = nullptr;
			RuntimeFrameBaselineReplay::reset();
		}
		const RuntimeEngineLifecycleCleanupRefs cleanupRefs =
			RuntimeApplicationShutdownEngineBridge::beginCleanup(state);
		// VFX GL objects live on the renderer; release them while the GL
		// context is still current (GL resources must die before the context).
		RuntimeFrameRenderResourceAdapter::releaseVfxResources(state.runtime().renderResources);
		RuntimeApplicationShutdownVerificationBridge::reportRendererSubsystemCleanup(
			state.runtime(),
			cleanupRefs,
			config
		);
		RuntimeApplicationShutdownEngineBridge::cleanupRuntimeContext(state);
		RuntimeApplicationShutdownEngineBridge::shutdownEngine(state);
		RuntimeApplicationShutdownVerificationBridge::reportEngineCleanup(
			state.runtime(),
			state.engine(),
			cleanupRefs,
			config
		);
	}
}
