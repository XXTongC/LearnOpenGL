#include "EditGesture.h"

#include <utility>

namespace GL_EDITOR
{
	const char* editGestureStateName(EditGestureState state)
	{
		switch (state)
		{
		case EditGestureState::Idle:
			return "idle";
		case EditGestureState::Dragging:
			return "dragging";
		case EditGestureState::Committed:
			return "committed";
		case EditGestureState::RolledBack:
			return "rolled_back";
		}
		return "unknown";
	}

	EditGesture::EditGesture(EditCommandStack& stack)
		: mStack(&stack)
	{
	}

	CommandApplyResult EditGesture::reject(const char* reason) const
	{
		CommandApplyResult result{};
		result.ok = false;
		result.reason = reason;
		return result;
	}

	void EditGesture::advanceEvent()
	{
		// Monotonic event serial: real gesture events (pointer down/move/up,
		// Esc, focus loss) are ordered by this counter, not by frame index.
		mEventSerial += 1;
	}

	bool EditGesture::restoreBeginValue()
	{
		if (!mWriter)
		{
			return false;
		}
		try
		{
			mWriter(mBeginValue);
			mPreviewValue = mBeginValue;
			return true;
		}
		catch (...)
		{
			return false;
		}
	}

	CommandApplyResult EditGesture::beginGesture(
		std::string label,
		Resolver resolver,
		Writer writer,
		glm::vec3 currentValue)
	{
		// Copy the writer for the preview path; the factory keeps its own copy
		// for the committed command so undo/redo still work after the gesture.
		Writer previewWriter = writer;
		CommandFactory factory =
			[label, resolver, writer](const glm::vec3& before, const glm::vec3& after)
			{
				return std::make_unique<SetVec3Command>(
					label,
					resolver,
					writer,
					before,
					after);
			};
		CommandApplyResult result =
			beginGesture(std::move(factory), std::move(previewWriter), currentValue);
		if (result.ok)
		{
			// Keep the human readable label for status lines / logs; the factory
			// captured its own copy for the committed command.
			mLabel = label;
		}
		return result;
	}

	CommandApplyResult EditGesture::beginGesture(
		CommandFactory factory,
		Writer writer,
		glm::vec3 currentValue)
	{
		advanceEvent();
		if (!factory || !writer)
		{
			return reject("command-unavailable");
		}
		if (isActive())
		{
			// Starting a second gesture would silently drop the first preview.
			return reject("gesture-active");
		}
		if (!mStack)
		{
			return reject("no-command-stack");
		}

		mFactory = std::move(factory);
		mWriter = std::move(writer);
		mLabel = std::string{};
		mBeginValue = currentValue;
		mPreviewValue = currentValue;
		mUpdateCount = 0u;
		mState = EditGestureState::Dragging;

		CommandApplyResult result{};
		result.ok = true;
		return result;
	}

	CommandApplyResult EditGesture::updateGesture(const glm::vec3& value)
	{
		advanceEvent();
		if (!isActive())
		{
			return reject("no-active-gesture");
		}
		// Preview is written straight through so the scene and the mirror show
		// the value the user is dragging. The stack is untouched: this is not a
		// formal command yet and autosave must not capture it.
		try
		{
			mWriter(value);
		}
		catch (...)
		{
			return reject("write-failed");
		}
		mPreviewValue = value;
		mUpdateCount += 1u;

		CommandApplyResult result{};
		result.ok = true;
		return result;
	}

	CommandApplyResult EditGesture::endGesture()
	{
		advanceEvent();
		if (!isActive())
		{
			// Duplicate end (or end after cancel) must not apply anything again.
			return reject("no-active-gesture");
		}

		if (mUpdateCount == 0u || mPreviewValue == mBeginValue)
		{
			// A click without movement (or a drag that ended exactly where it
			// started) must not create an undo entry or dirty the document.
			mState = EditGestureState::Committed;
			CommandApplyResult result{};
			result.ok = true;
			result.reason = "no-change";
			return result;
		}

		const auto rollback = [this](const char* reason, bool rollbackFailed)
		{
			const bool restored = restoreBeginValue();
			mState = EditGestureState::RolledBack;
			CommandApplyResult result{};
			result.ok = false;
			result.reason = reason;
			result.rolledBack = restored && !rollbackFailed;
			return result;
		};

		std::unique_ptr<EditCommand> command{};
		try
		{
			command = mFactory ? mFactory(mBeginValue, mPreviewValue) : nullptr;
		}
		catch (...)
		{
			command.reset();
		}
		if (!command)
		{
			return rollback("command-unavailable", false);
		}

		// Preview already wrote mPreviewValue; push() applies the command again
		// with the same value, so the commit is idempotent on the field. If the
		// push is refused (reload transaction, dead target) the preview is rolled
		// back to the value captured at begin.
		const CommandApplyResult pushed = mStack
			? mStack->push(std::move(command))
			: reject("no-command-stack");
		if (!pushed.ok)
		{
			return rollback(pushed.reason.empty() ? "commit-failed" : pushed.reason.c_str(), false);
		}

		mCommittedCount += 1u;
		mState = EditGestureState::Committed;

		CommandApplyResult result{};
		result.ok = true;
		return result;
	}

	CommandApplyResult EditGesture::cancelGesture()
	{
		advanceEvent();
		if (!isActive())
		{
			return reject("no-active-gesture");
		}
		const bool restored = restoreBeginValue();
		mState = EditGestureState::RolledBack;

		CommandApplyResult result{};
		result.ok = restored;
		result.rolledBack = restored;
		result.reason = restored ? std::string{} : std::string{ "write-failed" };
		return result;
	}
}
