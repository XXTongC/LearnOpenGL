#pragma once

namespace GL_EDITOR
{
	class EditorInputRouter;
}

namespace GL_RUNTIME
{
	struct RuntimeWindowCallbackContext;
	struct RuntimeWindowConfig;
	struct RuntimeWindowSnapshot;

	class RuntimeWindowLifecycle
	{
	public:
		static bool initialize(
			const RuntimeWindowConfig& config,
			const RuntimeWindowCallbackContext& callbackContext
		);

		static RuntimeWindowSnapshot captureSnapshot();
		static void destroy();

		// F5-3: attach/detach the editor input router that should arbitrate
		// pointer events before they reach the camera control.
		static void setEditorInputRouter(GL_EDITOR::EditorInputRouter* router);
	};
}
