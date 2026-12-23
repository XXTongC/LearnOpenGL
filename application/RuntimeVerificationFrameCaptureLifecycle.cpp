#include "RuntimeVerificationFrameCaptureLifecycle.h"

#include "RuntimePBRRendererStatsVerification.h"
#include "RuntimeVerificationCapture.h"
#include "RuntimeVerificationConfig.h"
#include "RuntimeVerificationReport.h"
#include "RuntimeVerificationOutcome.h"
#include "RuntimeFramePipelineVerification.h"
#include "RuntimeSolarSystemVerification.h"
#include "../engine/frame/FrameTrace.h"

#include <cstdint>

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
		bool& captureWritten
	)
	{
		if (!config.enabled || captureWritten || renderedFrameCount < config.captureFrame)
		{
			return;
		}

		const bool traceCapture = RuntimeFramePipelineVerification::traceEnabled();
		const std::int64_t captureBeginNs = traceCapture ? GL_FRAME::FrameTrace::nowNs() : 0;
		const bool captured = RuntimeVerificationCapture::captureDefaultFramebuffer(
			config.capturePath,
			framebufferWidth,
			framebufferHeight
		);
		if (traceCapture)
		{
			// T02/last-back: the capture reads GL_BACK before the swap that
			// presents this frame; the span closes when the read has completed.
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
		RuntimeVerificationReport::reportRenderedFrameRuntimeStats(context, engine, rendererSubsystem);
		RuntimePBRRendererStatsVerification::reportRenderedFrame(context);
		// M2 time verification (T04/T05/T06) reports through its own FrameCheck;
		// the baseline solar frame report belongs to the baseline fixtures only.
		if (config.framePipelineBaseline && !config.framePipelineTime)
		{
			const auto& fixture = RuntimeFramePipelineVerification::fixture();
			const bool solarOk = (fixture != "solar" && fixture != "solar-follow")
				|| RuntimeSolarSystemVerification::reportBaselineFrame(context);
			RuntimeFramePipelineVerification::reportCapture(captured && solarOk);
			if (!captured || !solarOk)
				RuntimeVerificationOutcome::markFailed();
		}
		captureWritten = true;
	}
}
