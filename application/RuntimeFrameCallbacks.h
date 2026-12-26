#pragma once

#include <functional>
#include "RuntimeGuiHostTypes.h"

namespace GL_RUNTIME
{
	struct RuntimeFrameCallbacks
	{
		std::function<RuntimeGuiFrameContext()> makeUi{};
		std::function<void()> recordDisplay{};
		std::function<std::function<void()>(std::uint64_t)> freezeDisplay{};
	};
}
