#pragma once

namespace GL_RUNTIME
{
	// ImGui overlay of the solar-system demo: body list with focus buttons plus
	// orbit/zoom hint. Also translates mouse and keyboard input into orbit
	// camera requests. Only drawn when the runtime GUI is enabled, which the
	// interactive --solar-system mode turns on.
	class RuntimeSolarSystemUi
	{
	public:
		static void draw();
	};
}
