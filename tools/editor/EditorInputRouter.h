#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace GL_EDITOR
{
	// F5-3 (S3a): input arbitration and the "displayed frame" pick snapshot.
	// Normative behaviour lives in edit/selection-design.md (v1.0, S3/S4);
	// this header only encodes the engineering contract:
	//  - a press inside the content area does not move the camera immediately;
	//    it becomes a pending click until the pointer leaves a 4 logical-pixel
	//    threshold or the button is released;
	//  - a release below the threshold means "pick on the displayed frame", not
	//    "pick on the current object", so the click is accompanied by a
	//    PickFrame captured when the frame was submitted;
	//  - UI capture, wheel input, modal/UI opening, focus loss and layout
	//    changes cancel the pending click and swallow the matching release;
	//  - every routed event carries a strictly increasing serial so duplicate
	//    platform events cannot produce duplicate picks.

	// A rectangle in logical window coordinates (origin top-left).
	struct EditorRect
	{
		double x{ 0.0 };
		double y{ 0.0 };
		double width{ 0.0 };
		double height{ 0.0 };

		bool contains(double px, double py) const
		{
			return width > 0.0 && height > 0.0
				&& px >= x && px <= x + width
				&& py >= y && py <= y + height;
		}
	};

	// Snapshot of the frame that was actually displayed when the click happened.
	// It carries everything the picker needs, so a later render/update cannot
	// change what "what I clicked" means.
	struct PickFrame
	{
		bool valid{ false };
		std::uint64_t frameId{ 0 };
		std::uint64_t documentGeneration{ 0 };
		int contentWidth{ 0 };
		int contentHeight{ 0 };
		float dpiScale{ 1.0f };
		EditorRect contentRect{};
		// Row-major view / projection matrices of the displayed frame.
		std::array<float, 16> viewMatrix{};
		std::array<float, 16> projectionMatrix{};
		std::string contentKey;
		// WA rework A04: projection version the pick matrices were captured
		// from (GL_SCENE::worldProjectionVersion() at display time). A click or
		// box captured against an older projection is rejected as stale even
		// when the document generation and command state still match.
		std::uint64_t projectionVersion{ 0 };
		// M9 (P1-01): the complete frame ticket of the delivered frame this
		// snapshot belongs to. The GT copies these values when it records the
		// delivered frame; the router snapshots the whole PickFrame at press
		// time and never re-reads the current pick frame at release.
		std::uint64_t sceneEpoch{ 0 };
		std::uint64_t surfaceEpoch{ 0 };
		std::uint64_t publicationSeq{ 0 };
		// World commit stamp fields (stateRevision / operationSerial) frozen
		// with the displayed frame.
		std::uint64_t stateRevision{ 0 };
		std::uint64_t operationSerial{ 0 };
	};

	enum class EditorInputRouterState
	{
		Idle,
		PendingClick,
		CameraDrag,
		GizmoDrag,
		BoxDrag,
	};

	enum class EditorPointerButton
	{
		Left,
		Right,
		Middle,
	};

	enum class EditorPointerAction
	{
		None,
		PendingClickStarted,
		CameraDragStarted,
		CameraDragMoved,
		ClickCompleted,
		CameraDragEnded,
		Cancelled,
		BoxCompleted,
	};

	struct EditorPointerEvent
	{
		EditorPointerAction action{ EditorPointerAction::None };
		std::uint64_t serial{ 0 };
		EditorPointerButton button{ EditorPointerButton::Left };
		double x{ 0.0 };
		double y{ 0.0 };
		double startX{ 0.0 };
		double startY{ 0.0 };
		std::uint64_t frameId{ 0 };
		// M9 (P1-01): fixed gesture identity and the press-time frame ticket.
		// Every event of one gesture (click, box, camera drag, cancel) carries
		// the same gestureId and ticket fields, even when the displayed frame
		// advances between the press and the release.
		std::uint64_t gestureId{ 0 };
		std::uint64_t sceneEpoch{ 0 };
		std::uint64_t surfaceEpoch{ 0 };
		std::uint64_t publicationSeq{ 0 };
		std::uint64_t stateRevision{ 0 };
		std::uint64_t operationSerial{ 0 };
		// F5-4b: modifier keys held at the release that completed the click
		// (GLFW_MOD_CONTROL decides replace vs toggle / clear vs keep).
		int mods{ 0 };
		EditorRect box{};
		std::string reason;
	};

	// Per-frame capture state supplied by the UI host before routing any event.
	struct EditorInputCaptureState
	{
		bool uiCaptured{ false };      // ImGui wants the mouse (panel, menu, popup)
		bool windowFocused{ true };    // platform focus
		bool contentValid{ true };     // viewport has a drawable content rect
		bool allowBoxSelection{ true }; // camera-only views keep Shift + drag
	};

	struct EditorMouseRouting
	{
		bool forwardToCamera{ false };
		bool swallowed{ false };
		std::vector<EditorPointerEvent> events;
	};

	struct EditorCursorRouting
	{
		bool forwardToCamera{ false };
		std::vector<EditorPointerEvent> events;
	};

	class EditorInputRouter
	{
	public:
		// Logical pixels the pointer may travel before a press becomes a drag.
		static constexpr double kClickThresholdLogicalPixels = 4.0;

		void reset();

		// UI host updates this once per displayed frame, before platform events
		// for the next frame are processed.
		void setCaptureState(const EditorInputCaptureState& capture);
		EditorInputCaptureState captureState() const;

		// Called when the frame was submitted with the camera/rect it displayed.
		void capturePickFrame(const PickFrame& frame);
		void invalidatePickFrame(const std::string& reason);
		const PickFrame& pickFrame() const;

		// M9 (P1-01): press-time gesture snapshot. The gesture id and the
		// gesture PickFrame are fixed when a press starts a gesture and stay
		// unchanged while the displayed frame advances or is invalidated; the
		// release-time events and the box/click geometry use that snapshot,
		// never the current pickFrame().
		std::uint64_t activeGestureId() const { return mGestureActive ? mGestureId : 0; }
		bool gestureActive() const { return mGestureActive; }
		const PickFrame& gestureFrame() const { return mGestureFrame; }
		std::uint64_t gestureCount() const { return mGestureCounter; }
		const std::string& gestureInvalidReason() const { return mGestureInvalidReason; }

		// Document reloads mint a new generation; the previous pick frame must
		// not survive it.
		void setDocumentGeneration(std::uint64_t generation);

		// W6: after a commit with warnings the session quarantines input until
		// the next successful reload/commit or an explicit clear. While set,
		// pointer/wheel input is dropped and counted; nothing is routed.
		void setInputQuarantined(bool quarantined, const std::string& reason = {});
		bool inputQuarantined() const { return mInputQuarantined; }
		const std::string& inputQuarantineReason() const { return mInputQuarantineReason; }
		void noteQuarantinedInput();
		std::uint64_t quarantinedInputCount() const { return mQuarantinedInputCount; }
		void clearInputQuarantine();

		EditorInputRouterState state() const;
		EditorRect boxRect() const;
		void armNextBox() { mNextBox = true; }

		EditorMouseRouting onPointerDown(EditorPointerButton button, double x, double y, int mods);
		EditorMouseRouting onPointerUp(EditorPointerButton button, double x, double y, int mods);
		EditorCursorRouting onPointerMove(double x, double y);

		// Wheel input always cancels the pending click first.
		EditorMouseRouting onWheel();

		// Cancel for reasons outside the pointer (UI opened, focus lost, layout
		// changed, document swapped). Swallows the following release once.
		void cancel(const std::string& reason);

		// M9 (P1-01): a gesture cancelled from outside the pointer path (UI
		// capture, wheel, layout/generation change, invalidated frame) still
		// produces a Cancelled event carrying the snapshot gestureId/ticket.
		// cancel() returns void and most callers have nothing to return events
		// through, so such events are queued here. takePendingEvents() returns
		// and clears them; onWheel() already moves the event it caused into
		// its EditorMouseRouting.events instead of leaving it queued.
		std::vector<EditorPointerEvent> takePendingEvents();
		std::size_t pendingEventCount() const { return mPendingEvents.size(); }

		// True once when the next button release must not turn into a click.
		bool consumeSwallowedRelease();

		std::uint64_t lastEventSerial() const;
		std::uint64_t clickCount() const;
		std::uint64_t dragStartCount() const;
		std::uint64_t cancelCount() const;

		// Armed by verification / callers that start a gizmo drag.
		void beginGizmoDrag(const std::string& reason);
		void endGizmoDrag();

	private:
		[[nodiscard]] std::uint64_t nextSerial();
		[[nodiscard]] double thresholdPixels() const;
		bool shouldIgnorePress() const;
		void enterPendingClick(EditorPointerButton button, double x, double y);
		// M9 (P1-01) gesture snapshot helpers.
		void startGestureSnapshot();
		void finishGesture();
		void stampGesture(EditorPointerEvent& event) const;
		void queueCancelledEvent(const std::string& reason);

		EditorInputRouterState mState{ EditorInputRouterState::Idle };
		EditorInputCaptureState mCapture{};
		PickFrame mPickFrame{};
		std::string mPickFrameInvalidReason;
		// M9 (P1-01): press-time snapshot of the whole pick frame, including
		// the ticket fields; mGestureId == 0 means no gesture is active.
		PickFrame mGestureFrame{};
		std::uint64_t mGestureId{ 0 };
		std::uint64_t mGestureCounter{ 0 };
		bool mGestureActive{ false };
		std::string mGestureInvalidReason;
		std::vector<EditorPointerEvent> mPendingEvents{};

		EditorPointerButton mButton{ EditorPointerButton::Left };
		double mPressX{ 0.0 };
		double mPressY{ 0.0 };
		double mLastX{ 0.0 };
		double mLastY{ 0.0 };
		bool mBoxArmed{ false };
		bool mNextBox{ false };

		bool mSwallowNextRelease{ false };
		std::uint64_t mSerialCounter{ 0 };
		std::uint64_t mClickCount{ 0 };
		std::uint64_t mDragStartCount{ 0 };
		std::uint64_t mCancelCount{ 0 };
		std::uint64_t mDocumentGeneration{ 0 };
		bool mInputQuarantined{ false };
		std::string mInputQuarantineReason;
		std::uint64_t mQuarantinedInputCount{ 0 };
	};
}
