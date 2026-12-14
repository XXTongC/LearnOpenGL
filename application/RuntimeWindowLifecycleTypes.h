#pragma once

struct GLFWwindow;

namespace GL_EDITOR
{
	class EditorInputRouter;
}

namespace GLframework
{
	struct AppRuntimeContext;
}

namespace GL_RUNTIME
{
	struct RuntimeWindowConfig
	{
		int width{ 1200 };
		int height{ 900 };
	};

	struct RuntimeWindowSnapshot
	{
		int width{ 0 };
		int height{ 0 };
		GLFWwindow* nativeWindow{ nullptr };
	};

	struct RuntimeWindowCallbackContext
	{
		GLframework::AppRuntimeContext* runtime{ nullptr };
		int* width{ nullptr };
		int* height{ nullptr };
		// F5-3: null until the editor lifecycle attaches its router. When set,
		// pointer events are arbitrated before they reach the camera control.
		GL_EDITOR::EditorInputRouter* editorInputRouter{ nullptr };
	};
}
