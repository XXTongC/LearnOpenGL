#include "EditorInputRouter.h"
#include "../../third_party/GLFW/glfw3.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace GL_EDITOR
{
	void EditorInputRouter::reset()
	{
		mState = EditorInputRouterState::Idle;
		mCapture = {};
		mPickFrame = {};
		mPickFrameInvalidReason.clear();
		mButton = EditorPointerButton::Left;
		mPressX = 0.0;
		mPressY = 0.0;
		mLastX = 0.0;
		mLastY = 0.0;
		mBoxArmed = false;
		mNextBox = false;
		mSwallowNextRelease = false;
		mSerialCounter = 0;
		mClickCount = 0;
		mDragStartCount = 0;
		mCancelCount = 0;
		mDocumentGeneration = 0;
		mInputQuarantined = false;
		mInputQuarantineReason.clear();
		mQuarantinedInputCount = 0;
		// M9 (P1-01): clear every gesture field, including the counter.
		mGestureFrame = {};
		mGestureId = 0;
		mGestureCounter = 0;
		mGestureActive = false;
		mGestureInvalidReason.clear();
		mPendingEvents.clear();
	}

	void EditorInputRouter::setCaptureState(const EditorInputCaptureState& capture)
	{
		const bool capturedNow = capture.uiCaptured || !capture.windowFocused || !capture.contentValid;
		const bool capturedBefore = mCapture.uiCaptured || !mCapture.windowFocused || !mCapture.contentValid;
		mCapture = capture;
		if (!capture.allowBoxSelection && mBoxArmed) cancel("box-selection-disabled");
		if (capturedNow && !capturedBefore)
		{
			if (mState == EditorInputRouterState::PendingClick || mState == EditorInputRouterState::BoxDrag)
			{
				cancel(capture.uiCaptured ? "ui-captured" : "capture-lost");
			}
		}
	}

	EditorInputCaptureState EditorInputRouter::captureState() const
	{
		return mCapture;
	}

	void EditorInputRouter::capturePickFrame(const PickFrame& frame)
	{
		// M9 (P1-01): a gesture keeps the frame snapshot taken at press time.
		// Layout changes are compared against that snapshot, never against a
		// frame that arrived after the press.
		const PickFrame& anchor = mGestureActive ? mGestureFrame : mPickFrame;
		const EditorRect& rect = anchor.contentRect;
		if (mBoxArmed && (!frame.valid || frame.documentGeneration != anchor.documentGeneration
			|| frame.contentKey != anchor.contentKey || frame.dpiScale != anchor.dpiScale
			|| frame.contentRect.x != rect.x || frame.contentRect.y != rect.y
			|| frame.contentRect.width != rect.width || frame.contentRect.height != rect.height))
		{
			cancel("box-layout-changed");
		}
		mPickFrame = frame;
		mPickFrameInvalidReason.clear();
	}

	void EditorInputRouter::invalidatePickFrame(const std::string& reason)
	{
		if (mState == EditorInputRouterState::PendingClick || mState == EditorInputRouterState::BoxDrag)
			cancel(reason);
		if (mGestureActive)
		{
			// The gesture snapshot itself stays untouched; only the reason is
			// recorded (a camera drag keeps its snapshot ticket to the end).
			mGestureInvalidReason = reason;
		}
		mPickFrame.valid = false;
		mPickFrameInvalidReason = reason;
	}

	const PickFrame& EditorInputRouter::pickFrame() const
	{
		return mPickFrame;
	}

	void EditorInputRouter::setDocumentGeneration(std::uint64_t generation)
	{
		const bool generationChanged = mDocumentGeneration != generation;
		mDocumentGeneration = generation;
		if (generationChanged)
		{
			// W6: a session swap invalidates the displayed-frame snapshot and
			// cancels every gesture that still refers to the old document
			// (pending click, camera drag, box drag). The matching release is
			// swallowed so an old press can never land on the new document.
			// A gizmo drag is owned by the gizmo controller, which has its own
			// onDocumentGeneration path; its release is swallowed the same way
			// by cancel()'s hadDrag handling when the router owns the state.
			if (mState == EditorInputRouterState::PendingClick
				|| mState == EditorInputRouterState::CameraDrag
				|| mState == EditorInputRouterState::BoxDrag)
			{
				cancel("document-generation-changed");
			}
			const bool hadGizmoDrag = mState == EditorInputRouterState::GizmoDrag;
			if (hadGizmoDrag)
			{
				mState = EditorInputRouterState::Idle;
				mSwallowNextRelease = true;
				++mCancelCount;
			}
			// A frame captured for the new generation (the coordinator sets
			// the generation after the swap, while the router may already hold
			// such a frame) stays valid; only a frame of an older generation
			// is invalidated.
			if (mPickFrame.valid && mPickFrame.documentGeneration != generation)
			{
				invalidatePickFrame("document-generation-changed");
			}
		}
	}

	void EditorInputRouter::setInputQuarantined(bool quarantined, const std::string& reason)
	{
		mInputQuarantined = quarantined;
		mInputQuarantineReason = quarantined ? reason : std::string();
	}

	void EditorInputRouter::clearInputQuarantine()
	{
		mInputQuarantined = false;
		mInputQuarantineReason.clear();
	}

	void EditorInputRouter::noteQuarantinedInput()
	{
		++mQuarantinedInputCount;
	}

	EditorInputRouterState EditorInputRouter::state() const
	{
		return mState;
	}

	EditorRect EditorInputRouter::boxRect() const
	{
		if (mState != EditorInputRouterState::BoxDrag) return {};
		// M9 (P1-01): the drag rectangle is anchored on the press-time frame.
		const auto& content = mGestureActive ? mGestureFrame.contentRect : mPickFrame.contentRect;
		const double x = std::clamp(mLastX, content.x, content.x + content.width);
		const double y = std::clamp(mLastY, content.y, content.y + content.height);
		return { std::min(mPressX, x), std::min(mPressY, y), std::abs(x - mPressX), std::abs(y - mPressY) };
	}

	std::uint64_t EditorInputRouter::nextSerial()
	{
		++mSerialCounter;
		return mSerialCounter;
	}

	double EditorInputRouter::thresholdPixels() const
	{
		// M9 (P1-01): the threshold uses the frame the gesture was frozen on.
		const PickFrame& anchor = mGestureActive ? mGestureFrame : mPickFrame;
		const double scale = anchor.valid && anchor.dpiScale > 0.0f
			? static_cast<double>(anchor.dpiScale)
			: 1.0;
		return kClickThresholdLogicalPixels * scale;
	}

	bool EditorInputRouter::shouldIgnorePress() const
	{
		return mCapture.uiCaptured
			|| !mCapture.windowFocused
			|| !mCapture.contentValid
			|| mState != EditorInputRouterState::Idle;
	}

	void EditorInputRouter::enterPendingClick(EditorPointerButton button, double x, double y)
	{
		mState = EditorInputRouterState::PendingClick;
		mButton = button;
		mPressX = x;
		mPressY = y;
		mLastX = x;
		mLastY = y;
		startGestureSnapshot();
	}

	void EditorInputRouter::startGestureSnapshot()
	{
		// M9 (P1-01): freeze the whole displayed frame (matrices, content rect,
		// frameId and the five ticket fields) at press time.
		mGestureFrame = mPickFrame;
		mGestureId = ++mGestureCounter;
		mGestureActive = true;
		mGestureInvalidReason.clear();
	}

	void EditorInputRouter::finishGesture()
	{
		// mGestureFrame stays as the most recent snapshot for diagnostics.
		mGestureActive = false;
		mGestureId = 0;
	}

	void EditorInputRouter::stampGesture(EditorPointerEvent& event) const
	{
		if (mGestureActive)
		{
			event.gestureId = mGestureId;
			event.frameId = mGestureFrame.frameId;
			event.sceneEpoch = mGestureFrame.sceneEpoch;
			event.surfaceEpoch = mGestureFrame.surfaceEpoch;
			event.publicationSeq = mGestureFrame.publicationSeq;
			event.stateRevision = mGestureFrame.stateRevision;
			event.operationSerial = mGestureFrame.operationSerial;
		}
		else
		{
			// Non-gesture event: old frameId behaviour, no gesture identity.
			event.gestureId = 0;
			event.frameId = mPickFrame.frameId;
		}
	}

	void EditorInputRouter::queueCancelledEvent(const std::string& reason)
	{
		EditorPointerEvent event;
		event.action = EditorPointerAction::Cancelled;
		event.serial = nextSerial();
		event.button = mButton;
		event.x = mLastX;
		event.y = mLastY;
		event.startX = mPressX;
		event.startY = mPressY;
		event.reason = reason;
		stampGesture(event);
		mPendingEvents.push_back(std::move(event));
	}

	std::vector<EditorPointerEvent> EditorInputRouter::takePendingEvents()
	{
		std::vector<EditorPointerEvent> events;
		events.swap(mPendingEvents);
		return events;
	}

	EditorMouseRouting EditorInputRouter::onPointerDown(EditorPointerButton button, double x, double y, int mods)
	{
		EditorMouseRouting routing;
		if (mInputQuarantined)
		{
			noteQuarantinedInput();
			routing.swallowed = true;
			return routing;
		}
		if (button != EditorPointerButton::Left)
		{
			routing.forwardToCamera = true;
			return routing;
		}

		if (shouldIgnorePress())
		{
			// UI owns the pointer. Swallow the matching release so a menu click
			// can never turn into a scene pick.
			mSwallowNextRelease = mSwallowNextRelease || mCapture.uiCaptured;
			routing.swallowed = true;
			return routing;
		}

		if (mPickFrame.valid && !mPickFrame.contentRect.contains(x, y))
		{
			// Outside the viewport content: nothing to pick, no camera drag.
			return routing;
		}

		enterPendingClick(button, x, y);
		mSwallowNextRelease = false;
		mBoxArmed = mCapture.allowBoxSelection && mPickFrame.valid && (mNextBox || (mods & GLFW_MOD_SHIFT) != 0);
		mNextBox = false;
		EditorPointerEvent event;
		event.action = EditorPointerAction::PendingClickStarted;
		event.serial = nextSerial();
		event.button = button;
		event.x = x;
		event.y = y;
		event.startX = x;
		event.startY = y;
		stampGesture(event);
		routing.events.push_back(std::move(event));
		return routing;
	}

	EditorMouseRouting EditorInputRouter::onPointerUp(EditorPointerButton button, double x, double y, int mods)
	{
		EditorMouseRouting routing;
		if (mInputQuarantined)
		{
			noteQuarantinedInput();
			mSwallowNextRelease = false;
			mState = EditorInputRouterState::Idle;
			mBoxArmed = false;
			routing.swallowed = true;
			return routing;
		}
		if (button != EditorPointerButton::Left)
		{
			routing.forwardToCamera = true;
			return routing;
		}

		if (consumeSwallowedRelease())
		{
			mState = EditorInputRouterState::Idle;
			routing.swallowed = true;
			return routing;
		}

		if (mBoxArmed && (mState == EditorInputRouterState::BoxDrag
			|| (mState == EditorInputRouterState::PendingClick && std::hypot(x - mPressX, y - mPressY) >= thresholdPixels())))
		{
			mState = EditorInputRouterState::BoxDrag;
			mLastX = x;
			mLastY = y;
			EditorPointerEvent box;
			box.action = EditorPointerAction::BoxCompleted;
			box.serial = nextSerial();
			box.startX = mPressX;
			box.startY = mPressY;
			box.x = x;
			box.y = y;
			box.mods = mods;
			box.box = boxRect();
			stampGesture(box);
			routing.events.push_back(std::move(box));
			mState = EditorInputRouterState::Idle;
			mBoxArmed = false;
			finishGesture();
			return routing;
		}
		mBoxArmed = false;
		if (mState == EditorInputRouterState::PendingClick)
		{
			const double dx = x - mPressX;
			const double dy = y - mPressY;
			if (std::sqrt(dx * dx + dy * dy) > thresholdPixels())
			{
				// The click turned into a camera drag without a move event
				// crossing the threshold first (fast release). Keep it a drag.
				++mDragStartCount;
				EditorPointerEvent start;
				start.action = EditorPointerAction::CameraDragStarted;
				start.serial = nextSerial();
				start.button = button;
				start.x = mPressX;
				start.y = mPressY;
				start.startX = mPressX;
				start.startY = mPressY;
				stampGesture(start);
				routing.events.push_back(std::move(start));
				routing.forwardToCamera = true;
			}
			else
			{
				++mClickCount;
				EditorPointerEvent click;
				click.action = EditorPointerAction::ClickCompleted;
				click.serial = nextSerial();
				click.button = button;
				click.x = x;
				click.y = y;
				click.startX = mPressX;
				click.startY = mPressY;
				click.mods = mods;
				stampGesture(click);
				routing.events.push_back(std::move(click));
				routing.swallowed = false;
				routing.forwardToCamera = false;
			}
			mState = EditorInputRouterState::Idle;
			finishGesture();
			return routing;
		}

		if (mState == EditorInputRouterState::CameraDrag)
		{
			EditorPointerEvent end;
			end.action = EditorPointerAction::CameraDragEnded;
			end.serial = nextSerial();
			end.button = button;
			end.x = x;
			end.y = y;
			end.startX = mPressX;
			end.startY = mPressY;
			stampGesture(end);
			routing.events.push_back(std::move(end));
			mState = EditorInputRouterState::Idle;
			routing.forwardToCamera = true;
			finishGesture();
			return routing;
		}

		// Release without press: ignore, but keep the camera contract untouched.
		return routing;
	}

	EditorCursorRouting EditorInputRouter::onPointerMove(double x, double y)
	{
		EditorCursorRouting routing;
		if (mInputQuarantined)
		{
			noteQuarantinedInput();
			return routing;
		}
		mLastX = x;
		mLastY = y;

		if (mState == EditorInputRouterState::BoxDrag) return routing;
		if (mState == EditorInputRouterState::PendingClick)
		{
			const double dx = x - mPressX;
			const double dy = y - mPressY;
			if (std::sqrt(dx * dx + dy * dy) >= thresholdPixels())
			{
				if (mBoxArmed)
				{
					mState = EditorInputRouterState::BoxDrag;
					return routing;
				}
				mState = EditorInputRouterState::CameraDrag;
				++mDragStartCount;
				EditorPointerEvent start;
				start.action = EditorPointerAction::CameraDragStarted;
				start.serial = nextSerial();
				start.button = mButton;
				start.x = x;
				start.y = y;
				start.startX = mPressX;
				start.startY = mPressY;
				stampGesture(start);
				routing.events.push_back(std::move(start));
				routing.forwardToCamera = true;
				return routing;
			}
			return routing;
		}

		if (mState == EditorInputRouterState::CameraDrag)
		{
			EditorPointerEvent moved;
			moved.action = EditorPointerAction::CameraDragMoved;
			moved.serial = nextSerial();
			moved.button = mButton;
			moved.x = x;
			moved.y = y;
			moved.startX = mPressX;
			moved.startY = mPressY;
			stampGesture(moved);
			routing.events.push_back(std::move(moved));
			routing.forwardToCamera = true;
			return routing;
		}

		routing.forwardToCamera = true;
		return routing;
	}

	EditorMouseRouting EditorInputRouter::onWheel()
	{
		EditorMouseRouting routing;
		if (mInputQuarantined)
		{
			noteQuarantinedInput();
			routing.swallowed = true;
			return routing;
		}
		const std::size_t pendingBefore = mPendingEvents.size();
		cancel("wheel");
		routing.forwardToCamera = true;
		// The Cancelled event caused by this wheel is delivered through the
		// routing result (a gesture cancelled by an external reason stays in
		// the pending queue instead; see takePendingEvents()).
		for (std::size_t index = pendingBefore; index < mPendingEvents.size(); ++index)
		{
			routing.events.push_back(std::move(mPendingEvents[index]));
		}
		if (mPendingEvents.size() > pendingBefore)
		{
			mPendingEvents.resize(pendingBefore);
		}
		return routing;
	}

	void EditorInputRouter::cancel(const std::string& reason)
	{
		const bool hadPending = mState == EditorInputRouterState::PendingClick || mState == EditorInputRouterState::BoxDrag;
		const bool hadDrag = mState == EditorInputRouterState::CameraDrag;
		if (!hadPending && !hadDrag)
		{
			return;
		}

		++mCancelCount;
		mBoxArmed = false;
		mState = EditorInputRouterState::Idle;
		if (hadPending)
		{
			mSwallowNextRelease = true;
		}
		if (hadDrag)
		{
			// A drag cancelled by the UI still needs its synthetic release
			// swallowed so the camera does not stay "pressed".
			mSwallowNextRelease = true;
		}
		if (mGestureActive)
		{
			// M9 (P1-01): one Cancelled event with the snapshot gestureId and
			// ticket; the serial consumption of the old code is preserved by
			// queueCancelledEvent() calling nextSerial().
			mGestureInvalidReason = reason;
			queueCancelledEvent(reason);
			finishGesture();
		}
		else
		{
			(void)nextSerial();
		}
	}

	bool EditorInputRouter::consumeSwallowedRelease()
	{
		if (!mSwallowNextRelease)
		{
			return false;
		}
		mSwallowNextRelease = false;
		return true;
	}

	std::uint64_t EditorInputRouter::lastEventSerial() const
	{
		return mSerialCounter;
	}

	std::uint64_t EditorInputRouter::clickCount() const
	{
		return mClickCount;
	}

	std::uint64_t EditorInputRouter::dragStartCount() const
	{
		return mDragStartCount;
	}

	std::uint64_t EditorInputRouter::cancelCount() const
	{
		return mCancelCount;
	}

	void EditorInputRouter::beginGizmoDrag(const std::string& reason)
	{
		(void)reason;
		if (mState == EditorInputRouterState::Idle)
		{
			mState = EditorInputRouterState::GizmoDrag;
		}
	}

	void EditorInputRouter::endGizmoDrag()
	{
		if (mState == EditorInputRouterState::GizmoDrag)
		{
			mState = EditorInputRouterState::Idle;
		}
	}
}
