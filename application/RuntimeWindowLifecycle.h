#pragma once

#include <vector>

namespace GL_EDITOR
{
	class EditorInputRouter;
	struct EditorPointerEvent;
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

		// F5-4b: ClickCompleted events produced by the router are queued here
		// (platform callback thread = main thread) and drained by the editor
		// frame callback, which owns the selection model and pick frame.
		static void consumeEditorClicks(std::vector<GL_EDITOR::EditorPointerEvent>& out);
		static void clearEditorClicks();

		// WA rework A04: verification replays real router events through the
		// same pending-click queue the window callbacks feed. Production never
		// calls this.
		static void enqueueEditorClicksForVerification(
			const std::vector<GL_EDITOR::EditorPointerEvent>& events
		);
	};
}
