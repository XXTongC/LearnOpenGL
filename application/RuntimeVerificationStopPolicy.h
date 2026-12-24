#pragma once

#include <string>

namespace GL_RUNTIME
{
	struct RuntimeVerificationConfig;

	// M6 frame-end responsibilities (T02/T24): the stop decision and the
	// capture schedule live here as pure CPU policy so they can be verified
	// without a GL context.
	struct RuntimeCaptureTargets
	{
		bool first{ false }; // capture the first produced frame (frame 1)
		bool last{ false };  // capture the configured last frame (config.captureFrame)
	};

	struct RuntimeVerificationCaptureState
	{
		bool firstWritten{ false };
		bool lastWritten{ false };
	};

	class RuntimeVerificationStopPolicy
	{
	public:
		static bool shouldStopAfterFrames(
			const RuntimeVerificationConfig& config,
			int renderedFrameCount
		);

		// M6 capture schedule: the first produced frame (frame 1, when
		// config.captureFirstFrame) and the configured last frame
		// (config.captureFrame) are the only capture targets. Targets are matched
		// by exact frame id: a failed attempt never retakes a later frame, and a
		// successful attempt marks the slot written so it is not captured twice.
		static RuntimeCaptureTargets selectCaptureTargets(
			const RuntimeVerificationConfig& config,
			int renderedFrameCount,
			bool firstWritten,
			bool lastWritten
		);

		// Records an attempt: only a successful capture marks the slot written.
		// A failure leaves the slot unwritten; the later frames do not retake it.
		static void recordCaptureAttempt(
			const RuntimeCaptureTargets& targets,
			bool captured,
			RuntimeVerificationCaptureState& state
		);

		// Path for one capture target. The first frame writes
		// config.captureFirstPath and the last frame writes config.capturePath.
		static std::string capturePathFor(
			const RuntimeVerificationConfig& config,
			const RuntimeCaptureTargets& targets
		);
	};
}
