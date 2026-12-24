#include "RuntimeVerificationStopPolicy.h"

#include "RuntimeVerificationConfig.h"

namespace GL_RUNTIME
{
	bool RuntimeVerificationStopPolicy::shouldStopAfterFrames(
		const RuntimeVerificationConfig& config,
		int renderedFrameCount
	)
	{
		return config.enabled && renderedFrameCount >= config.maxFrames;
	}

	RuntimeCaptureTargets RuntimeVerificationStopPolicy::selectCaptureTargets(
		const RuntimeVerificationConfig& config,
		int renderedFrameCount,
		bool firstWritten,
		bool lastWritten
	)
	{
		RuntimeCaptureTargets targets{};
		if (!config.enabled || renderedFrameCount <= 0)
			return targets;
		if (config.captureFirstFrame && renderedFrameCount == 1 && !firstWritten)
			targets.first = true;
		if (renderedFrameCount == config.captureFrame && !lastWritten)
			targets.last = true;
		return targets;
	}

	void RuntimeVerificationStopPolicy::recordCaptureAttempt(
		const RuntimeCaptureTargets& targets,
		bool captured,
		RuntimeVerificationCaptureState& state
	)
	{
		// A failure never sets the written flag; a success only sets the slots
		// this attempt targeted. Later frames are not retakes because
		// selectCaptureTargets matches exact frame ids.
		if (targets.first && captured)
			state.firstWritten = true;
		if (targets.last && captured)
			state.lastWritten = true;
	}

	std::string RuntimeVerificationStopPolicy::capturePathFor(
		const RuntimeVerificationConfig& config,
		const RuntimeCaptureTargets& targets
	)
	{
		if (targets.first)
			return config.captureFirstPath;
		return config.capturePath;
	}
}
