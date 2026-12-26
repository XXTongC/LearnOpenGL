#pragma once

#include <functional>
#include "RuntimeGuiHostTypes.h"

namespace GL_RUNTIME
{
	// GT only. Freeze captures the display metadata. Build must finish
	// before the next event pump or world mutation. Only commit survives
	// until the matching successful swap receipt.
	struct RuntimeDisplayWork
	{
		std::function<void()> build;
		std::function<void()> commit;
	};

	struct RuntimeFrameCallbacks
	{
		std::function<RuntimeGuiFrameContext()> makeUi{};
		std::function<void()> recordDisplay{};
		std::function<RuntimeDisplayWork(std::uint64_t)> freezeDisplay{};
	};
}
