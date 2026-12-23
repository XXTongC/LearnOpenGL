#pragma once

#include <functional>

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
	};
}
