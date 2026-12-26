#ifdef DSH_T23_PROBE
#include "../tools/t23/Probe.h"
#endif
#include "RuntimeFrameLifecycle.h"

#include "Application.h"
#include "RuntimeFrameCallbacks.h"
#include "RuntimeProductionFrames.h"
#include "../third_party/GLFW/glfw3.h"
#include "RuntimeFrameClock.h"
#include "RuntimeFrameLifecycleConfig.h"
#include "RuntimeFrameLifecycleState.h"
#include "RuntimeFrameRunner.h"
#include "RuntimeFrameRunnerTypes.h"
#include "RuntimeFramePipelineVerification.h"
#include "RuntimeSolarSystemVerification.h"
#include "RuntimeVerificationFrameCaptureLifecycle.h"
#include "RuntimeVerificationStopPolicy.h"
#include "RuntimeVerificationOutcome.h"
#include "VfxPreview.h"
#include "../engine/Engine.h"
#include "../engine/frame/FrameTime.h"
#include "../engine/frame/FrameTrace.h"

namespace GL_RUNTIME
{
	namespace
	{
		RuntimeFrameClockConfig makeFrameClockConfig(const RuntimeFrameLifecycleConfig& config)
		{
			RuntimeFrameClockConfig frameClockConfig = config.frameClock;
			if (config.verification.enabled)
			{
				frameClockConfig.useFixedDelta = true;
				frameClockConfig.fixedDeltaSeconds = 1.0f / 60.0f;
			}
			return frameClockConfig;
		}

		// M2: one accepted frame's clock inputs. The sample is taken when the
		// frame is accepted; the official world is paused while a preview is
		// active; the solar time scale is applied exactly once by deriveTime.
		GL_FRAME::ClockInput makeClockInput(
			const RuntimeFrameLifecycleConfig& config,
			unsigned int frameId
		)
		{
			GL_FRAME::ClockInput input{};
			input.hasSample = true;
			input.nowNs = GL_FRAME::FrameTrace::nowNs();
			input.paused = VfxPreview::instance().active();
			input.timeScale = static_cast<double>(RuntimeSolarSystemVerification::simulationTimeScale());
			input.smoothSampling = config.verification.renderSampling == "smooth";
			input.hasVerificationFrame = config.verification.enabled || config.productionFrameLimit > 0;
			input.verificationFrame = static_cast<std::int64_t>(frameId);
			// T04/T05 keep the historical 60 Hz verification step. T06 samples
			// the meteor at 90 Hz so smooth presentation sees sub-tick u values
			// (2/3 tick per frame) while the authoritative tick still advances
			// by at most one per frame.
			input.verificationStepSeconds = config.verification.frameTimeCase == "T06" ? (1.0 / 90.0) : (1.0 / 60.0);
			input.maxDeltaSeconds = static_cast<double>(config.frameClock.maxDeltaSeconds);
			input.fallbackDeltaSeconds = static_cast<double>(config.frameClock.fixedDeltaSeconds);
			input.originSeconds = 0.0;
			input.originTick = 0;
#ifdef DSH_T23_PROBE
			if (config.production && T23::interactive()) input.hasVerificationFrame = false;
#endif
			return input;
		}
	}

	void RuntimeFrameLifecycle::reset(RuntimeFrameLifecycleState& state)
	{
		state.frameClock().reset();
		state.resetRenderedFrameCount();
		state.verificationCaptureState() = {};
	}

	bool RuntimeFrameLifecycle::shouldContinue(
		const RuntimeFrameLifecycleConfig& config,
		const RuntimeFrameLifecycleState& state
	)
	{
		if (config.production)
		{
			if (RuntimeVerificationOutcome::failed() || (config.productionFrameLimit > 0
				&& state.renderedFrameCount() >= config.productionFrameLimit))
				return false;
#ifdef DSH_T23_PROBE
			T23::beforePoll(GL_APP->getWindow(), static_cast<unsigned>(state.renderedFrameCount() + 1));
#endif
			if (state.renderedFrameCount() == 0) GL_APP->pollEvents();
			else if (!state.pumpProduction())
			{
				RuntimeVerificationOutcome::markFailed();
				return false;
			}
			while (!GL_APP->shouldClose() && (!GL_APP->getWidth() || !GL_APP->getHeight()))
				glfwWaitEvents();
			return !GL_APP->shouldClose();
		}
		if (RuntimeVerificationStopPolicy::shouldStopAfterFrames(config.verification, state.renderedFrameCount()))
		{
			// M6: the last frame was already presented by runFrame(), which also
			// called finish() on the owner thread; the loop just stops here.
			return false;
		}

		const unsigned int nextFrameId = state.renderedFrameCount() + 1;
		const std::int64_t pollBeginNs = GL_FRAME::FrameTrace::nowNs();
		if (config.verification.framePipelineBaseline)
		{
			// M6 frame-end presentation: each iteration polls, produces, captures
			// and swaps its own frame in runFrame(); the loop only polls here.
			if (GL_APP->shouldClose())
				return false;
			GL_APP->pollEvents();
			const std::int64_t pollEndNs = GL_FRAME::FrameTrace::nowNs();
			RuntimeFramePipelineVerification::onPoll(nextFrameId, pollBeginNs, pollEndNs);
			return true;
		}
		// Legacy verification modes and interactive runs keep the M1 loop order
		// (update() = poll + swap of the previous frame).
		const bool continued = GL_APP->update();
		return continued;
	}

	void RuntimeFrameLifecycle::runFrame(
		GLframework::AppRuntimeContext& context,
		GLengine::Engine& engine,
		GLengine::RendererSubsystem* rendererSubsystem,
		GL_EXPERIMENTS::LegacyExperimentRunner& legacyExperiments,
		RuntimeFrameLifecycleState& state,
		const RuntimeFrameLifecycleConfig& config,
		unsigned int framebufferWidth,
		unsigned int framebufferHeight
	)
	{
		RuntimeFrameCallbacks callbacks{};
		runFrame(
			context,
			engine,
			rendererSubsystem,
			legacyExperiments,
			state,
			config,
			framebufferWidth,
			framebufferHeight,
			callbacks
		);
	}

	void RuntimeFrameLifecycle::runFrame(
		GLframework::AppRuntimeContext& context,
		GLengine::Engine& engine,
		GLengine::RendererSubsystem* rendererSubsystem,
		GL_EXPERIMENTS::LegacyExperimentRunner& legacyExperiments,
		RuntimeFrameLifecycleState& state,
		const RuntimeFrameLifecycleConfig& config,
		unsigned int framebufferWidth,
		unsigned int framebufferHeight,
		const RuntimeFrameCallbacks& callbacks
	)
	{
		RuntimeFrameCallbacks frameCallbacks{};
		if (config.enableGui && callbacks.makeUi)
		{
			frameCallbacks = callbacks;
		}

		const unsigned int frameId = static_cast<unsigned int>(state.renderedFrameCount() + 1);
		if (config.production && !state.productionFrames(config.threaded).begin(frameId, config.productionFrameLimit > 0))
		{
			RuntimeVerificationOutcome::markFailed();
			return;
		}
		if (config.production)
		{
			// Backpressure may have pumped a resize after captureSnapshot().
			while (!GL_APP->shouldClose() && (!GL_APP->getWidth() || !GL_APP->getHeight()))
				glfwWaitEvents();
			if (GL_APP->shouldClose()) return;
			framebufferWidth = GL_APP->getWidth();
			framebufferHeight = GL_APP->getHeight();
		}
		const GL_FRAME::FrameTime frameTime = state.frameClock().tickFrame(
			makeFrameClockConfig(config),
			makeClockInput(config, frameId)
		);
#ifdef DSH_T23_PROBE
		if (config.production) T23::sampled(frameId, frameTime.rawElapsed, frameTime.gameDt);
#endif
		const float deltaSeconds = static_cast<float>(frameTime.gameDt);
		if (config.verification.framePipelineBaseline && !config.production)
			RuntimeFramePipelineVerification::onFrameBegin(frameId);
		RuntimeSolarSystemVerification::advanceFrame(
			context,
			config.verification,
			deltaSeconds,
			frameId,
			&frameTime
		);

		RuntimeFrameRunner::run(
			context,
			legacyExperiments,
			{
				&engine,
				rendererSubsystem,
				framebufferWidth,
				framebufferHeight,
				deltaSeconds,
				config.verification.framePipelineBaseline ? static_cast<unsigned int>(state.renderedFrameCount() + 1) : 0,
				config.verification.framePipelineBaseline || config.production ? frameId : 0,
				config.production ? &state.productionFrames(config.threaded) : nullptr,
				config.productionFrameLimit
			},
			frameCallbacks
		);
		state.incrementRenderedFrameCount();
		if (config.production) return;

		// M6: capture the produced frame from GL_BACK and then present that same
		// frame at frame end. The capture span closes before the swap begins.
		RuntimeVerificationFrameCaptureLifecycle::captureFrameIfNeeded(
			context,
			engine,
			rendererSubsystem,
			config.verification,
			framebufferWidth,
			framebufferHeight,
			state.renderedFrameCount(),
			state.verificationCaptureState()
		);
		if (config.verification.framePipelineBaseline)
		{
			const int renderedFrames = state.renderedFrameCount();
			const bool finalFrame = config.verification.enabled
				&& renderedFrames >= config.verification.maxFrames;
			const char* waitReason = finalFrame ? "presents-final-frame"
				: (renderedFrames == 1 ? "presents-first-frame" : "presents-frame");
			const std::int64_t swapBeginNs = GL_FRAME::FrameTrace::nowNs();
			GL_APP->swapBuffers();
			const std::int64_t swapEndNs = GL_FRAME::FrameTrace::nowNs();
			RuntimeFramePipelineVerification::onSwapSpan(
				static_cast<unsigned int>(renderedFrames), swapBeginNs, swapEndNs, waitReason);
			RuntimeFramePipelineVerification::onSwap(static_cast<unsigned int>(renderedFrames));
			if (RuntimeVerificationStopPolicy::shouldStopAfterFrames(config.verification, renderedFrames))
			{
				// Review and finish() happen on the owner thread after the final
				// swap has returned; the poll loop exits on the next check.
				if (!RuntimeFramePipelineVerification::finish(static_cast<unsigned int>(config.verification.maxFrames)))
					RuntimeVerificationOutcome::markFailed();
			}
		}
	}
}
