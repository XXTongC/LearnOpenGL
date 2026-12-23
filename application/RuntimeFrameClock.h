#pragma once

#include <memory>

#include "../engine/frame/FrameTime.h"

namespace GL_RUNTIME
{
	struct RuntimeFrameClockConfig;

	class RuntimeFrameClock
	{
	public:
		RuntimeFrameClock();
		~RuntimeFrameClock();

		RuntimeFrameClock(const RuntimeFrameClock&) = delete;
		RuntimeFrameClock& operator=(const RuntimeFrameClock&) = delete;
		RuntimeFrameClock(RuntimeFrameClock&&) noexcept;
		RuntimeFrameClock& operator=(RuntimeFrameClock&&) noexcept;

		void reset();
		float tick(const RuntimeFrameClockConfig& config);

		// M2 derived clock (07 C02): derives the frame time from the accepted
		// sample and commits the new clock state exactly once.
		GL_FRAME::FrameTime tickFrame(
			const RuntimeFrameClockConfig& config,
			const GL_FRAME::ClockInput& input
		);

	private:
		struct Impl;
		std::unique_ptr<Impl> mImpl;
	};
}
