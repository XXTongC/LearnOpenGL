#include "RuntimeApplicationEntry.h"

#include "RuntimeApplicationConfig.h"
#include "RuntimeApplicationRunner.h"
#include "RuntimeProjectPathsSetup.h"
#include "RuntimeVerificationArgs.h"
#include "RuntimeVerificationOutcome.h"
#include "RuntimeFramePipelineVerification.h"
#include "RuntimeFrameBaselineReplay.h"
#include "RuntimeFrameSceneVerification.h"
#include "RuntimeFrameViewVerification.h"
#include "RuntimeRhiVerification.h"
#include "RuntimeRhiOwnerVerification.h"
#include "RuntimeUiVerification.h"
#include "RuntimeCaptureVerification.h"
#include "RuntimeRuntimeLifecycleVerification.h"
#include "RuntimeRuntimeSurfaceVerification.h"
#include "RuntimeEditorPickVerification.h"
#include "RuntimeEditorTransactionVerification.h"
#include "FrameTestExecutor.h"
#include "../tools/Logger/LogManager.h"
#include <iostream>

namespace GL_RUNTIME
{
	int RuntimeApplicationEntry::run(int argc, char** argv)
	{
		const auto frameVerification = RuntimeFramePipelineVerification::parse(argc, argv);
		if (!frameVerification.valid)
		{
			std::cerr << frameVerification.error << '\n';
			return 2;
		}
		LogManager::getInstance().setMinLevel(LogManager::Level::info);
		const RuntimeApplicationShellConfig config = makeShellConfigFromArguments(argc, argv);
		if (!frameVerification.active)
		{
			if (frameVerification.execution == "threaded" && !config.threaded)
			{
				std::cerr << "Unsupported: threaded execution requires the interactive forward renderer\n";
				return 2;
			}
			std::cout << "FrameConfig requested=" << frameVerification.execution
				<< " effective=" << frameVerification.execution << " sampling=" << config.verification.renderSampling
				<< " trace=off backend=OpenGL contextOwner=" << (config.threaded ? "render-thread" : "main")
				<< " caps=" << (config.enableGui ? "forward-ui" : "single-only") << " reason=selected" << std::endl;
		}
		std::string projectRootError;
		if (!initializeProjectPathsFromShellConfig(config, &projectRootError))
		{
			LogError("Project root initialization failed: " + projectRootError);
			return 1;
		}
		if (frameVerification.active)
		{
			RuntimeFramePipelineVerification::begin(frameVerification);
			if (frameVerification.mode == "scene")
			{
				// M3 T07-T09: pure CPU freeze/delta/idle verification. No window,
				// no GL context, no renderer: dispatched before the engine starts.
				const bool passed = runFrameSceneVerification(frameVerification.sceneCase, frameVerification.runId);
				return passed ? 0 : 1;
			}
			if (frameVerification.mode == "view")
			{
				// M4 T10-T11: pure CPU view/instance preparation verification. No
				// window, no GL context, no renderer: dispatched before the engine.
				const bool passed = runFrameViewVerification(frameVerification.viewCase, frameVerification.runId);
				return passed ? 0 : 1;
			}
			if (frameVerification.mode == "rhi")
			{
				// M5a T12-T13: pure CPU RHI command validation and resource
				// retirement verification (no window, no GL context). M5b T14:
				// real GL device owner replay (hidden GLFW window, owner thread
				// serial execution). All dispatched before the engine starts.
				if (frameVerification.rhiCase == "T14")
				{
					const bool passed = runFrameRhiOwnerVerification(frameVerification.runId);
					return passed ? 0 : 1;
				}
				const std::string rhiCase = frameVerification.rhiCase == "T12" ? "invalid" : "retire";
				const bool passed = runFrameRhiVerification(rhiCase, frameVerification.runId);
				return passed ? 0 : 1;
			}
			if (frameVerification.mode == "ui")
			{
				// M6 T22: UI packet freeze/draw verification (real GLFW window +
				// ImGui + GlUiDraw on the owner thread). M6 T24 "write-fail"
				// subcase: capture writer failure and capture schedule policy
				// (pure CPU, no window, no GL).
				const bool passed = frameVerification.uiCase == "T24"
					? runFrameCaptureVerification("write-fail", frameVerification.runId)
					: runFrameUiVerification(frameVerification.uiCase, frameVerification.runId);
				return passed ? 0 : 1;
			}
			if (frameVerification.mode == "queue")
			{
				// M7 T15-T16: bounded frame exchange / queue verification. Pure
				// CPU (no window, no GL context, no renderer): dispatched before
				// the engine starts.
				const bool passed = runFrameQueueVerification(frameVerification.queueCase, frameVerification.runId);
				return passed ? 0 : 1;
			}
			if (frameVerification.mode == "runtime")
			{
				// M8 T17/T21: dedicated GT/RT execution runtime verification
				// (hidden GLFW window, real GL device handoff, single or threaded
				// consumer). Dispatched before the engine starts.
				const bool passed = frameVerification.runtimeCase == "T21"
					? runFrameRuntimeSurfaceVerification(frameVerification.runId, frameVerification.execution)
					: runFrameRuntimeLifecycleVerification(frameVerification.runId, frameVerification.execution);
				return passed ? 0 : 1;
			}
			if (frameVerification.mode == "editor")
			{
				// M9 T18/T19/T20: editor frozen picking, reload transactions and
				// preview/clock policy. Pure CPU (no window, no GL), single or
				// threaded execution; dispatched before the engine starts.
				const bool passed = frameVerification.editorCase == "T18"
					? runFrameEditorPickVerification(frameVerification.runId, frameVerification.execution)
					: runFrameEditorTransactionVerification(frameVerification.editorCase, frameVerification.runId, frameVerification.execution);
				return passed ? 0 : 1;
			}
			if ((frameVerification.fixture == "editor" || frameVerification.fixture == "pressure")
				&& !RuntimeFrameBaselineReplay::writeFixture(frameVerification.fixture, config.sceneAssetPath))
				return 1;
		}
		const int exitCode = RuntimeApplicationRunner::run(config);
		if (RuntimeVerificationOutcome::failed())
		{
			LogError("Verification reported a failure, exiting with code 1");
			return 1;
		}
		return exitCode;
	}
}
