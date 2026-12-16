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
		const EditorRect& rect = mPickFrame.contentRect;
		if (mBoxArmed && (!frame.valid || frame.documentGeneration != mPickFrame.documentGeneration
			|| frame.contentKey != mPickFrame.contentKey || frame.dpiScale != mPickFrame.dpiScale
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
		const auto& content = mPickFrame.contentRect;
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
		const double scale = mPickFrame.valid && mPickFrame.dpiScale > 0.0f
			? static_cast<double>(mPickFrame.dpiScale)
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
		event.frameId = mPickFrame.frameId;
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
			box.frameId = mPickFrame.frameId;
			box.mods = mods;
			box.box = boxRect();
			routing.events.push_back(std::move(box));
			mState = EditorInputRouterState::Idle;
			mBoxArmed = false;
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
				start.frameId = mPickFrame.frameId;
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
				click.frameId = mPickFrame.frameId;
				click.mods = mods;
				routing.events.push_back(std::move(click));
				routing.swallowed = false;
				routing.forwardToCamera = false;
			}
			mState = EditorInputRouterState::Idle;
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
			end.frameId = mPickFrame.frameId;
			routing.events.push_back(std::move(end));
			mState = EditorInputRouterState::Idle;
			routing.forwardToCamera = true;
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
				start.frameId = mPickFrame.frameId;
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
			moved.frameId = mPickFrame.frameId;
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
		cancel("wheel");
		routing.forwardToCamera = true;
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
		(void)reason;
		(void)nextSerial();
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
