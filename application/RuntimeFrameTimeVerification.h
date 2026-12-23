#pragma once

// Multithreaded render phase 1 — M2 time verification (task-48).
//
// Pure CPU: T04 (time derivation) and T05 (fixed-step sampling and session
// advance paths) read `vectors.json` from the working directory and print
// their own FrameSubcheck / FrameCheck lines. T06 only records the request;
// the T06 scenario module prints the T06 lines.

#include <string>

#include "RuntimeFramePipelineVerification.h"

namespace GL_RUNTIME
{
	class RuntimeFrameTimeVerification
	{
	public:
		static void begin(const FrameVerificationRequest& request);
		static bool finish(unsigned int expectedFrames);
		static bool active();
		static const std::string& timeCase();
		static bool smoothSampling();
		static const std::string& outcome();
	};
}
