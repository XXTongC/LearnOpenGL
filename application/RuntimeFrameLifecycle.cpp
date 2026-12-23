#include "RuntimeFrameLifecycle.h"

#include "Application.h"
#include "RuntimeFrameCallbacks.h"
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
#include "../engine/Engine.h"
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
	}

	void RuntimeFrameLifecycle::reset(RuntimeFrameLifecycleState& state)
	{
		state.frameClock().reset();
		state.resetRenderedFrameCount();
		state.resetVerificationCaptureWritten();
	}

	bool RuntimeFrameLifecycle::shouldContinue(
		const RuntimeFrameLifecycleConfig& config,
		const RuntimeFrameLifecycleState& state
	)
	{
		if (RuntimeVerificationStopPolicy::shouldStopAfterFrames(config.verification, state.renderedFrameCount()))
		{
			if (config.verification.framePipelineBaseline)
			{
				// Keep the old loop: every normal swap displays the previous frame.
				// Explicitly present the final captured frame before stopping.
				const std::int64_t swapBeginNs = GL_FRAME::FrameTrace::nowNs();
				GL_APP->swapBuffers();
				const std::int64_t swapEndNs = GL_FRAME::FrameTrace::nowNs();
				RuntimeFramePipelineVerification::onSwapSpan(
					state.renderedFrameCount(), swapBeginNs, swapEndNs, "presents-final-frame");
				RuntimeFramePipelineVerification::onSwap(state.renderedFrameCount());
				if (!RuntimeFramePipelineVerification::finish(config.verification.maxFrames))
					RuntimeVerificationOutcome::markFailed();
			}
			return false;
		}

		// Old order (M1 keeps it): poll and swap are separate steps; the swap
		// presents the frame that was drawn in the previous iteration.
		const unsigned int nextFrameId = state.renderedFrameCount() + 1;
		const std::int64_t pollBeginNs = GL_FRAME::FrameTrace::nowNs();
		const bool continued = GL_APP->update();
		const std::int64_t pollEndNs = GL_FRAME::FrameTrace::nowNs();
		if (continued && config.verification.framePipelineBaseline)
		{
			RuntimeFramePipelineVerification::onPoll(nextFrameId, pollBeginNs, pollEndNs);
			const std::int64_t swapBeginNs = GL_FRAME::FrameTrace::nowNs();
			GL_APP->swapBuffers();
			const std::int64_t swapEndNs = GL_FRAME::FrameTrace::nowNs();
			RuntimeFramePipelineVerification::onSwapSpan(
				state.renderedFrameCount(), swapBeginNs, swapEndNs, "presents-previous-frame");
			RuntimeFramePipelineVerification::onSwap(state.renderedFrameCount());
		}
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
		if (config.enableGui && callbacks.renderUi)
		{
			frameCallbacks.renderUi = callbacks.renderUi;
		}

		const float deltaSeconds = state.frameClock().tick(makeFrameClockConfig(config));
		if (config.verification.framePipelineBaseline)
			RuntimeFramePipelineVerification::onFrameBegin(state.renderedFrameCount() + 1);
		RuntimeSolarSystemVerification::advanceFrame(
			context,
			config.verification,
			deltaSeconds,
			state.renderedFrameCount() + 1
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
				config.verification.framePipelineBaseline ? static_cast<unsigned int>(state.renderedFrameCount() + 1) : 0
			},
			frameCallbacks
		);
		state.incrementRenderedFrameCount();

		RuntimeVerificationFrameCaptureLifecycle::captureFrameIfNeeded(
			context,
			engine,
			rendererSubsystem,
			config.verification,
			framebufferWidth,
			framebufferHeight,
			state.renderedFrameCount(),
			state.verificationCaptureWritten()
		);
	}
}
