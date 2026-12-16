#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "../../third_party/glm/glm.hpp"

namespace GLengine
{
	class SceneComponent;
}

namespace GL_EDITOR
{
	// F1: every editable mutation is a command. apply() is the only way a
	// command changes the scene; undo() must restore the exact previous value and
	// redo() must be able to apply the command again. Commands report failures
	// instead of throwing, so callers can decide whether to roll back.
	struct CommandApplyResult
	{
		bool ok{ false };
		std::size_t failedIndex{ 0 };
		bool rolledBack{ false };
		std::string reason{};
	};

	class EditCommand
	{
	public:
		virtual ~EditCommand() = default;

		virtual CommandApplyResult apply() = 0;
		virtual void undo() = 0;
		// F4-6: undo() has no result channel, so commands that can refuse a
		// rollback (for example a writeback that fails) override this and
		// return false. EditCommandStack::undo() then keeps the entry, the
		// state revision and the operation serial untouched.
		virtual bool undoChecked()
		{
			undo();
			return true;
		}
		virtual const char* name() const = 0;
		virtual std::size_t byteSize() const
		{
			return sizeof(*this);
		}
		// ISS-E40: structure commands carry a deep EditorStructureSnapshot. When
		// true, EditCommandStack refuses the push before apply() if the new
		// command would exceed the retention limits: nothing is mutated, nothing
		// is trimmed. Legacy commands keep the post-push trim() policy.
		virtual bool requiresBudgetHeadroom() const
		{
			return false;
		}
	};

	// A single vec3 field (location/rotation/scale/camera position). The target
	// is resolved at apply time so a command created against a stale handle
	// fails cleanly instead of writing through a dead pointer.
	class SetVec3Command final : public EditCommand
	{
	public:
		using Resolver = std::function<GLengine::SceneComponent*()>;
		using Writer = std::function<void(const glm::vec3&)>;

		SetVec3Command(
			std::string label,
			Resolver resolver,
			Writer writer,
			glm::vec3 beforeValue,
			glm::vec3 afterValue);

		CommandApplyResult apply() override;
		void undo() override;
		const char* name() const override
		{
			return "SetVec3";
		}
		std::size_t byteSize() const override;

		const glm::vec3& beforeValue() const
		{
			return mBeforeValue;
		}
		const glm::vec3& afterValue() const
		{
			return mAfterValue;
		}

	private:
		bool write(const glm::vec3& value) const;

		std::string mLabel{};
		Resolver mResolver{};
		Writer mWriter{};
		glm::vec3 mBeforeValue{};
		glm::vec3 mAfterValue{};
	};

	// Multi-field edit. apply() stops at the first failure and rolls the already
	// applied children back in reverse order; undo() unwinds in reverse order.
	class CompositeCommand final : public EditCommand
	{
	public:
		void add(std::unique_ptr<EditCommand> command);
		bool undoChecked() override;
		bool requiresBudgetHeadroom() const override;
		std::size_t size() const
		{
			return mCommands.size();
		}

		CommandApplyResult apply() override;
		void undo() override;
		const char* name() const override
		{
			return "Composite";
		}
		std::size_t byteSize() const override;

	private:
		std::vector<std::unique_ptr<EditCommand>> mCommands{};
	};

	// F1 command stack: the single source of truth for "can the user undo this".
	// It owns the state identity (stateRevision restores history verbatim, the
	// operation serial only records order), the save baseline, the transaction
	// gate and the retention limits.
	class EditCommandStack
	{
	public:
		static constexpr std::size_t kMaxCommands{ 200 };
		static constexpr std::size_t kMaxBytes{ 8u * 1024u * 1024u };

		CommandApplyResult push(std::unique_ptr<EditCommand> command);

		bool undo();
		bool redo();
		void clear();

		bool canUndo() const
		{
			return !mCommands.empty();
		}
		bool canRedo() const
		{
			return !mRedoCommands.empty();
		}
		std::size_t getDepth() const
		{
			return mCommands.size();
		}
		std::size_t getRedoDepth() const
		{
			return mRedoCommands.size();
		}
		std::uint64_t getStateRevision() const
		{
			return mStateRevision;
		}
		std::uint64_t getSavedStateRevision() const
		{
			return mSavedStateRevision;
		}
		std::uint64_t getOperationSerial() const
		{
			return mOperationSerial;
		}
		bool isDirty() const
		{
			return mStateRevision != mSavedStateRevision;
		}
		void markSaved()
		{
			mSavedStateRevision = mStateRevision;
		}

		void beginTransaction()
		{
			++mTransactionDepth;
		}
		void endTransaction()
		{
			if (mTransactionDepth > 0)
			{
				--mTransactionDepth;
			}
		}
		bool isTransacting() const
		{
			return mTransactionDepth > 0;
		}
		std::uint64_t getBlockedWhileTransactingCount() const
		{
			return mBlockedWhileTransacting;
		}

		std::size_t byteBudget() const;
		std::size_t trimmedCount() const
		{
			return mTrimmedCount;
		}

		// ISS-E40: configurable retention limits (defaults keep kMaxCommands /
		// kMaxBytes). Structure commands are gated against these limits before
		// apply(); legacy commands still use the post-push trim() policy.
		void setByteBudget(std::size_t maxBytes)
		{
			mByteBudgetLimit = maxBytes;
		}
		std::size_t byteBudgetLimit() const
		{
			return mByteBudgetLimit;
		}
		void setCommandLimit(std::size_t maxCommands)
		{
			mCommandLimit = maxCommands;
		}
		std::size_t commandLimit() const
		{
			return mCommandLimit;
		}

		// A02: one stack slot keeps the command together with the identity on both
		// sides, so undo/redo can restore the historical revision verbatim.
		struct StackEntry
		{
			std::unique_ptr<EditCommand> command{};
			std::uint64_t beforeRevision{ 0 };
			std::uint64_t afterRevision{ 0 };
		};

		// A02: whole-stack snapshot for EditorDocument::replace() rollback. The
		// stack owns commands through unique_ptrs, so the snapshot is move-only:
		// detachState() moves the entries out and copies every counter; the caller
		// is expected to clear() the stack next. restoreState() puts the detached
		// state back verbatim when the World adoption was rejected.
		struct Snapshot
		{
			std::vector<StackEntry> commands{};
			std::vector<StackEntry> redoCommands{};
			std::uint64_t stateRevision{ 1 };
			std::uint64_t lastIssuedRevision{ 1 };
			std::uint64_t savedStateRevision{ 1 };
			std::uint64_t operationSerial{ 1 };
			std::size_t transactionDepth{ 0 };
			std::uint64_t blockedWhileTransacting{ 0 };
			std::size_t trimmedCount{ 0 };
			std::size_t byteBudgetLimit{ kMaxBytes };
			std::size_t commandLimit{ kMaxCommands };
		};
		Snapshot detachState();
		void restoreState(Snapshot&& snapshot);

	private:
		void trim();
		std::size_t recordBytes(const std::vector<StackEntry>& entries) const;

		std::vector<StackEntry> mCommands{};
		std::vector<StackEntry> mRedoCommands{};
		std::uint64_t mStateRevision{ 1 };
		std::uint64_t mLastIssuedRevision{ 1 };
		std::uint64_t mSavedStateRevision{ 1 };
		std::uint64_t mOperationSerial{ 1 };
		std::size_t mTransactionDepth{ 0 };
		std::uint64_t mBlockedWhileTransacting{ 0 };
		std::size_t mTrimmedCount{ 0 };
		std::size_t mByteBudgetLimit{ kMaxBytes };
		std::size_t mCommandLimit{ kMaxCommands };
	};
}
