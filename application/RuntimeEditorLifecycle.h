#pragma once

#include <string>

namespace GLframework
{
	struct AppRuntimeContext;
}

namespace GL_EDITOR
{
	class WorldIndex;
}

namespace GL_RUNTIME
{
	struct RuntimeFrameCallbacks;
	struct RuntimeEditorLifecycleConfig;
	class RuntimeEditorLifecycleState;

	class RuntimeEditorLifecycle
	{
	public:
		static void initialize(
			RuntimeEditorLifecycleState& state,
			const RuntimeEditorLifecycleConfig& config
		);

		static RuntimeFrameCallbacks makeFrameCallbacks(
			GLframework::AppRuntimeContext& context,
			RuntimeEditorLifecycleState& state,
			const RuntimeEditorLifecycleConfig& config
		);

		// F5-G: pointer hooks called by the window layer. A press that hits a
		// gizmo handle starts a drag here (the router never enters PendingClick
		// and the camera is never fed); moves/release/escape/focus-loss route
		// through the same controller. All return false / no-op when no drag is
		// active or the editor has not been wired yet.
		static bool tryBeginEditorGizmoDrag(double x, double y);
		static void updateEditorGizmoDrag(double x, double y);
		static void endEditorGizmoDrag();
		static void cancelEditorGizmoDrag(const std::string& reason);
		static bool isEditorGizmoDragging();

		// WA rework A04: drains the editor pointer events queued by the window
		// layer through the same pick/box validation the render-ui callback
		// uses, against an explicitly supplied displayed-frame WorldIndex.
		// Verification replays real EditorInputRouter events through the
		// pending-click queue without a window; production passes the index it
		// captured for the frame being displayed.
		static void applyQueuedEditorClicksForVerification(
			GLframework::AppRuntimeContext& context,
			RuntimeEditorLifecycleState& state,
			const GL_EDITOR::WorldIndex& displayedIndex
		);
	};
}
