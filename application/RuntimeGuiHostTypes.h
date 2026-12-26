#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include "RuntimeUiPacket.h"

struct GLFWwindow;

namespace GL_RUNTIME
{
	struct RuntimeGuiInitContext
	{
		GLFWwindow* window{ nullptr };
		const char* glslVersion{ "#version 460" };
	};

	struct RuntimeGuiFrameContext
	{
		GLFWwindow* window{ nullptr };
		std::function<void()> drawPanels{};
		// C02: source frame of the GPU results read back into this frame's
		// stats. Shown next to the CPU frame id by the trace debug badge.
		unsigned int gpuSourceFrameId{ 0 };
		// M6: the CPU frame id being produced. Becomes UiPacket::frameId and the
		// trace badge's frame id. 0 keeps the legacy FrameTrace::currentFrameId().
		std::uint64_t frameId{ 0 };
		bool fixedDelta{ false };
	};

	// M6 result of freezing one UI frame. On failure ok is false, error holds a
	// stable token ("not-initialized", "wrong-thread", or a freezeUi token such
	// as "unsupported-callback"/"unsupported-viewport"/"unknown-texture") and
	// packet is left empty.
	struct RuntimeGuiFrameResult
	{
		bool ok{ false };
		std::string error;
		UI::UiPacket packet;
	};
}
