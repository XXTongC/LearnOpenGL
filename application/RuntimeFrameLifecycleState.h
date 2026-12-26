#pragma once

#include <memory>

#include "RuntimeVerificationStopPolicy.h"

namespace GL_RUNTIME
{
	class RuntimeFrameClock;
	class RuntimeProductionFrames;

	class RuntimeFrameLifecycleState
	{
	public:
		RuntimeFrameLifecycleState();
		~RuntimeFrameLifecycleState();

		RuntimeFrameLifecycleState(const RuntimeFrameLifecycleState&) = delete;
		RuntimeFrameLifecycleState& operator=(const RuntimeFrameLifecycleState&) = delete;

		RuntimeFrameClock& frameClock();
		const RuntimeFrameClock& frameClock() const;

		int renderedFrameCount() const;
		void resetRenderedFrameCount();
		void incrementRenderedFrameCount();

		// M6: first/last capture slots of the frame-end capture schedule.
		RuntimeVerificationCaptureState& verificationCaptureState();
		RuntimeProductionFrames& productionFrames(bool threaded);
		bool pumpProduction() const;
		void finishProduction();

	private:
		struct Impl;
		std::unique_ptr<Impl> mImpl{};
	};
}
