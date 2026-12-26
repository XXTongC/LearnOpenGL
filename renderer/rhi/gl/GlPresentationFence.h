#pragma once
#include "GlOwnerGate.h"

namespace GL_RHI
{
	// One timeline per presenting context. All operations, including reset
	// before context handoff, run on the GL owner.
	class GlPresentationFence
	{
	public:
		GlPresentationFence() = default;
		GlPresentationFence(const GlPresentationFence&) = delete;
		GlPresentationFence& operator=(const GlPresentationFence&) = delete;

		bool pending() const { return previous_ != nullptr; }
		bool beforeSwap();
		void reset();

	private:
		GLsync previous_{};
	};
}
