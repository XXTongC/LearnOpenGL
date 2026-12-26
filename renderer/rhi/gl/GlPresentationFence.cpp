#include "GlPresentationFence.h"

namespace GL_RHI
{
	bool GlPresentationFence::beforeSwap()
	{
		// The previous swap flushed the marker. Submit this frame's draws
		// first so CPU work can still overlap the GPU's previous frame.
		if (previous_)
		{
			const auto status = glClientWaitSync(previous_, 0, 1'000'000'000ULL);
			reset();
			if (status != GL_ALREADY_SIGNALED && status != GL_CONDITION_SATISFIED)
				return false;
		}
		previous_ = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
		return pending();
	}

	void GlPresentationFence::reset()
	{
		if (previous_) glDeleteSync(previous_);
		previous_ = nullptr;
	}
}
