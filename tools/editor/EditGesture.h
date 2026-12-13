#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "EditCommand.h"

namespace GL_EDITOR
{
	// F1-5: a drag/gizmo gesture previews the edited value on every frame (what
	// the user sees is the edited field) but becomes exactly one command when it
	// ends. Preview therefore never touches the command stack, the state
	// revision or the saved baseline: autosave can only capture the last
	// committed state, and the upper layer must not run autosave while
	// isActive()/isPreviewing() is true (preview is not persisted anywhere). The
	// UI dirty indicator is stack.isDirty() || isActive(); autosave keeps using
	// the stack baseline only, so it always saves the last committed state and
	// endGesture() commits (and the next autosave tick persists) the preview.
	//
	// State machine:
	//   Idle --beginGesture--> Dragging(preview) --endGesture--> Committed
	//                                              --cancelGesture--> RolledBack
	// A rejected event (duplicate end, update while idle, begin while dragging)
	// leaves the state unchanged; every call still advances the monotonic event
	// serial so logs and assertions can order events without frame counters.
	enum class EditGestureState
	{
		Idle,
		Dragging,
		Committed,
		RolledBack,
	};

	const char* editGestureStateName(EditGestureState state);

	class EditGesture
	{
	public:
		using Resolver = SetVec3Command::Resolver;
		using Writer = SetVec3Command::Writer;
		// A gesture may commit more than a single vec3 (a gizmo edit can be a
		// composite); the factory receives the captured start value and the last
		// previewed value and must return a command applying that transition.
		using CommandFactory = std::function<std::unique_ptr<EditCommand>(
			const glm::vec3& before,
			const glm::vec3& after)>;

		explicit EditGesture(EditCommandStack& stack);

		EditGesture(const EditGesture&) = delete;
		EditGesture& operator=(const EditGesture&) = delete;

		// Start a gesture for one vec3 field; the caller passes the value the
		// field has right now, which becomes the rollback target.
		CommandApplyResult beginGesture(
			std::string label,
			Resolver resolver,
			Writer writer,
			glm::vec3 currentValue);
		CommandApplyResult beginGesture(
			CommandFactory factory,
			Writer writer,
			glm::vec3 currentValue);

		// Writes the preview value immediately (scene + mirror stay in sync) and
		// remembers it as the value endGesture() will commit. Nothing is pushed.
		CommandApplyResult updateGesture(const glm::vec3& value);

		// Commits exactly one command built from begin -> last preview. A second
		// end without a new begin is rejected ("no-active-gesture") and does not
		// apply anything again. A failed commit restores the begin value.
		CommandApplyResult endGesture();

		// Restores the value captured by beginGesture() and drops the preview
		// without touching the stack.
		CommandApplyResult cancelGesture();

		EditGestureState getState() const
		{
			return mState;
		}
		bool isActive() const
		{
			return mState == EditGestureState::Dragging;
		}
		bool isPreviewing() const
		{
			return isActive() && mUpdateCount > 0u;
		}
		const glm::vec3& getBeginValue() const
		{
			return mBeginValue;
		}
		const glm::vec3& getPreviewValue() const
		{
			return mPreviewValue;
		}
		const std::string& getLabel() const
		{
			return mLabel;
		}
		std::size_t getUpdateCount() const
		{
			return mUpdateCount;
		}
		std::uint64_t getEventSerial() const
		{
			return mEventSerial;
		}
		std::uint64_t getCommittedCount() const
		{
			return mCommittedCount;
		}

	private:
		void advanceEvent();
		bool restoreBeginValue();
		CommandApplyResult reject(const char* reason) const;

		EditCommandStack* mStack{ nullptr };
		EditGestureState mState{ EditGestureState::Idle };
		CommandFactory mFactory{};
		Writer mWriter{};
		std::string mLabel{};
		glm::vec3 mBeginValue{ 0.0f };
		glm::vec3 mPreviewValue{ 0.0f };
		std::uint64_t mEventSerial{ 0 };
		std::uint64_t mCommittedCount{ 0 };
		std::size_t mUpdateCount{ 0 };
	};
}
