#include "RuntimeVerificationFrameCaptureLifecycle.h"

#include "RuntimePBRRendererStatsVerification.h"
#include "RuntimeVerificationCapture.h"
#include "RuntimeVerificationConfig.h"
#include "RuntimeVerificationReport.h"
#include "RuntimeVerificationOutcome.h"
#include "RuntimeFramePipelineVerification.h"
#include "RuntimeSolarSystemVerification.h"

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

		const bool captured = RuntimeVerificationCapture::captureDefaultFramebuffer(
			config.capturePath,
			framebufferWidth,
			framebufferHeight
		);
		RuntimeVerificationReport::reportRenderedFrameRuntimeStats(context, engine, rendererSubsystem);
		RuntimePBRRendererStatsVerification::reportRenderedFrame(context);
		if (config.framePipelineBaseline)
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
