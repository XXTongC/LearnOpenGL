#include "RuntimeFrameLifecycleState.h"

#include "RuntimeFrameClock.h"
#include "RuntimeProductionFrames.h"

namespace GL_RUNTIME
{
	struct RuntimeFrameLifecycleState::Impl
	{
		RuntimeFrameClock frameClock{};
		std::unique_ptr<RuntimeProductionFrames> production;
		int renderedFrameCount{ 0 };
		RuntimeVerificationCaptureState verificationCaptureState{};
	};

	RuntimeFrameLifecycleState::RuntimeFrameLifecycleState()
		: mImpl(std::make_unique<Impl>())
	{
	}

	RuntimeFrameLifecycleState::~RuntimeFrameLifecycleState() = default;

	RuntimeProductionFrames& RuntimeFrameLifecycleState::productionFrames(bool threaded)
	{
		if (!mImpl->production)
			mImpl->production = std::make_unique<RuntimeProductionFrames>(threaded);
		return *mImpl->production;
	}

	bool RuntimeFrameLifecycleState::pumpProduction() const
	{
		return !mImpl->production || mImpl->production->pump();
	}

	void RuntimeFrameLifecycleState::finishProduction()
	{
		mImpl->production.reset();
	}

	RuntimeFrameClock& RuntimeFrameLifecycleState::frameClock()
	{
		return mImpl->frameClock;
	}

	const RuntimeFrameClock& RuntimeFrameLifecycleState::frameClock() const
	{
		return mImpl->frameClock;
	}

	int RuntimeFrameLifecycleState::renderedFrameCount() const
	{
		return mImpl->renderedFrameCount;
	}

	void RuntimeFrameLifecycleState::resetRenderedFrameCount()
	{
		mImpl->renderedFrameCount = 0;
	}

	void RuntimeFrameLifecycleState::incrementRenderedFrameCount()
	{
		++mImpl->renderedFrameCount;
	}

	RuntimeVerificationCaptureState& RuntimeFrameLifecycleState::verificationCaptureState()
	{
		return mImpl->verificationCaptureState;
	}
}
