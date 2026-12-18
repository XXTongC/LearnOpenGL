#pragma once

namespace GL_RUNTIME
{
	// Returns true only for user edits. Advancing simulation time is not an edit.
	class RuntimeSolarSystemUi
	{
	public:
		static bool draw();
	};
}
