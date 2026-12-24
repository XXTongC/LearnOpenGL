#include "RuntimeVerificationFrameCaptureLifecycle.h"

#include "RuntimePBRRendererStatsVerification.h"
#include "RuntimeVerificationCapture.h"
#include "RuntimeVerificationConfig.h"
#include "RuntimeVerificationReport.h"
#include "RuntimeVerificationOutcome.h"
#include "RuntimeVerificationStopPolicy.h"
#include "RuntimeFramePipelineVerification.h"
#include "RuntimeSolarSystemVerification.h"
#include "../engine/frame/FrameTrace.h"
#include "../tools/Logger/LogManager.h"

#include <cstdint>
#include <string>

namespace GL_RUNTIME
{
	void RuntimeVerificationFrameCaptureLifecycle::captureFrameIfNeeded(
		GLframework::AppRuntimeContext& context,
		const GLengine::Engine& engine,
		const GLengine::RendererSubsystem* rendererSubsystem,
		const RuntimeVerificationConfig& config,
		unsigned int framebufferWidth,
		unsigned int framebufferHeight,
		int renderedFrameCount,
		RuntimeVerificationCaptureState& captureState
	)
	{
		// M6 capture schedule (see RuntimeVerificationStopPolicy): the first frame
		// is captured before its own swap and the last frame before the final
		// swap; both slots are recorded independently.
		const RuntimeCaptureTargets targets = RuntimeVerificationStopPolicy::selectCaptureTargets(
			config, renderedFrameCount, captureState.firstWritten, captureState.lastWritten);
		if (!targets.first && !targets.last)
		{
			return;
		}

		const std::string path = RuntimeVerificationStopPolicy::capturePathFor(config, targets);
		const bool traceCapture = RuntimeFramePipelineVerification::traceEnabled();
		const std::int64_t captureBeginNs = traceCapture ? GL_FRAME::FrameTrace::nowNs() : 0;
		const CaptureWriteResult written = RuntimeVerificationCapture::captureDefaultFramebuffer(
			path,
			framebufferWidth,
			framebufferHeight
		);
		if (traceCapture)
		{
			// T02/first-back and T02/last-back: the capture reads GL_BACK before
			// the swap that presents this same frame; the span closes when the
			// readback and file write have completed.
			GL_FRAME::FrameTrace& trace = GL_FRAME::FrameTrace::instance();
			GL_FRAME::TraceSpan span;
			span.runId = trace.runId();
			span.frameId = static_cast<GL_FRAME::Id>(renderedFrameCount);
			span.viewId = GL_FRAME::kMainViewId;
			span.stage = GL_FRAME::TraceStage::Capture;
			span.thread = "main";
			span.beginNs = captureBeginNs;
			span.endNs = GL_FRAME::FrameTrace::nowNs();
			trace.recordSpan(span);
		}
		const bool captured = written.ok;
		if (!captured)
		{
			LogError("Runtime verification capture failed: " + path + " (" + written.error + ")");
		}
		RuntimeVerificationStopPolicy::recordCaptureAttempt(targets, captured, captureState);
		if (captured)
		{
			RuntimeVerificationReport::reportRenderedFrameRuntimeStats(context, engine, rendererSubsystem);
			RuntimePBRRendererStatsVerification::reportRenderedFrame(context);
		}
		// M2 time verification (T04/T05/T06) reports through its own FrameCheck;
		// the baseline solar frame report belongs to the baseline fixtures only.
		if (config.framePipelineBaseline && !config.framePipelineTime)
		{
			const auto& fixture = RuntimeFramePipelineVerification::fixture();
			const bool solarFixture = fixture == "solar" || fixture == "solar-follow";
			bool solarOk = true;
			if (targets.last)
			{
				solarOk = !solarFixture || RuntimeSolarSystemVerification::reportBaselineFrame(context);
			}
			if (targets.first)
			{
				// T01/T02 first-back: the first frame was captured before its swap.
				RuntimeFramePipelineVerification::reportFirstCapture(captured && solarOk);
			}
			if (targets.last)
			{
				RuntimeFramePipelineVerification::reportCapture(captured && solarOk);
			}
			if (!captured || !solarOk)
			{
				RuntimeVerificationOutcome::markFailed();
			}
		}
	}
}
