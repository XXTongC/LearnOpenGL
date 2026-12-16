#include "EditCommand.h"

#include <utility>

namespace GL_EDITOR
{
	SetVec3Command::SetVec3Command(
		std::string label,
		Resolver resolver,
		Writer writer,
		glm::vec3 beforeValue,
		glm::vec3 afterValue)
		: mLabel(std::move(label))
		, mResolver(std::move(resolver))
		, mWriter(std::move(writer))
		, mBeforeValue(beforeValue)
		, mAfterValue(afterValue)
	{
	}

	bool SetVec3Command::write(const glm::vec3& value) const
	{
		if (!mWriter)
		{
			return false;
		}
		try
		{
			mWriter(value);
			return true;
		}
		catch (...)
		{
			return false;
		}
	}

	CommandApplyResult SetVec3Command::apply()
	{
		CommandApplyResult result{};
		// Resolve at apply time: a command must not write through a handle that
		// died between begin and commit.
		if (mResolver && mResolver() == nullptr)
		{
			result.reason = "target-unavailable";
			return result;
		}
		if (!write(mAfterValue))
		{
			result.reason = "write-failed";
			return result;
		}
		result.ok = true;
		return result;
	}

	void SetVec3Command::undo()
	{
		if (!mResolver || mResolver() != nullptr)
		{
			write(mBeforeValue);
		}
	}

	std::size_t SetVec3Command::byteSize() const
	{
		return sizeof(*this) + mLabel.size();
	}

	void CompositeCommand::add(std::unique_ptr<EditCommand> command)
	{
		if (command)
		{
			mCommands.push_back(std::move(command));
		}
	}

	CommandApplyResult CompositeCommand::apply()
	{
		CommandApplyResult result{};
		for (std::size_t index = 0; index < mCommands.size(); ++index)
		{
			if (!mCommands[index])
			{
				continue;
			}
			const CommandApplyResult child = mCommands[index]->apply();
			if (!child.ok)
			{
				result.ok = false;
				result.failedIndex = index;
				result.reason = child.reason;
				result.rolledBack = index > 0;
				for (std::size_t undoIndex = index; undoIndex > 0; --undoIndex)
				{
					if (!mCommands[undoIndex - 1]->undoChecked()) result.rolledBack = false;
				}
				return result;
			}
		}
		result.ok = true;
		return result;
	}

	void CompositeCommand::undo()
	{
		(void)undoChecked();
	}

	bool CompositeCommand::undoChecked()
	{
		for (std::size_t index = mCommands.size(); index > 0; --index)
		{
			if (!mCommands[index - 1]->undoChecked())
			{
				// A refused restore leaves this stack entry on the applied side.
				// Replay the suffix already restored in this undo attempt.
				for (std::size_t replay = index; replay < mCommands.size(); ++replay)
					if (!mCommands[replay]->apply().ok) break;
				return false;
			}
		}
		return true;
	}

	bool CompositeCommand::requiresBudgetHeadroom() const
	{
		for (const auto& command : mCommands)
			if (command->requiresBudgetHeadroom()) return true;
		return false;
	}

	std::size_t CompositeCommand::byteSize() const
	{
		std::size_t bytes = sizeof(*this) + mCommands.capacity() * sizeof(std::unique_ptr<EditCommand>);
		for (const std::unique_ptr<EditCommand>& command : mCommands)
		{
			if (command)
			{
				bytes += command->byteSize();
			}
		}
		return bytes;
	}

	CommandApplyResult EditCommandStack::push(std::unique_ptr<EditCommand> command)
	{
		if (!command)
		{
			CommandApplyResult rejected{};
			rejected.reason = "null-command";
			return rejected;
		}
		// While a reload/structural transaction owns the scene, new commands are
		// refused instead of interleaving with the transaction.
		if (isTransacting())
		{
			++mBlockedWhileTransacting;
			CommandApplyResult rejected{};
			rejected.reason = "transacting";
			return rejected;
		}

		// ISS-E40: structure commands carry deep snapshots. They are admitted only
		// when the new command fits the current retention limits; over-limit pushes
		// are refused *before* apply() so the world, mirrors, selection, revisions
		// and dirty flag stay untouched and trim() never has to drop history.
		if (command->requiresBudgetHeadroom())
		{
			const std::size_t commandBytes = command->byteSize();
			const std::size_t usedBytes = recordBytes(mCommands);
			const bool bytesExceeded = commandBytes > mByteBudgetLimit
				|| usedBytes > mByteBudgetLimit - commandBytes;
			if (bytesExceeded)
			{
				CommandApplyResult rejected{};
				rejected.reason = "structure-budget-exceeded";
				return rejected;
			}
			if (mCommands.size() + 1 > mCommandLimit)
			{
				CommandApplyResult rejected{};
				rejected.reason = "structure-command-limit-exceeded";
				return rejected;
			}
		}

		const CommandApplyResult result = command->apply();
		if (!result.ok)
		{
			return result;
		}

		StackEntry entry{};
		entry.beforeRevision = mStateRevision;
		entry.command = std::move(command);
		mStateRevision = ++mLastIssuedRevision;
		entry.afterRevision = mStateRevision;
		mOperationSerial += 1;
		mRedoCommands.clear();
		mCommands.push_back(std::move(entry));
		trim();
		return result;
	}

	bool EditCommandStack::undo()
	{
		if (mCommands.empty())
		{
			return false;
		}
		StackEntry entry = std::move(mCommands.back());
		mCommands.pop_back();
		if (entry.command && !entry.command->undoChecked())
		{
			// F4-6: the command refused the rollback (write failure). Put the
			// entry back untouched so the stack state and the revision identity
			// stay exactly as they were.
			mCommands.push_back(std::move(entry));
			return false;
		}
		// Restore the historical identity verbatim; minting a new revision here
		// would make "undo back to the save point" dirty again.
		mStateRevision = entry.beforeRevision;
		mOperationSerial += 1;
		mRedoCommands.push_back(std::move(entry));
		return true;
	}

	bool EditCommandStack::redo()
	{
		if (mRedoCommands.empty())
		{
			return false;
		}
		StackEntry entry = std::move(mRedoCommands.back());
		mRedoCommands.pop_back();
		// ISS-E40: redo of a structure command goes through the same headroom gate
		// as push(); a refused redo leaves the entry, the undo stack and the
		// revision identity exactly as they were. (With unchanged limits a redo
		// always fits: the undo stack is a prefix of the accepted state.)
		if (entry.command && entry.command->requiresBudgetHeadroom())
		{
			const std::size_t commandBytes = entry.command->byteSize();
			const std::size_t usedBytes = recordBytes(mCommands);
			const bool bytesExceeded = commandBytes > mByteBudgetLimit
				|| usedBytes > mByteBudgetLimit - commandBytes;
			if (bytesExceeded || mCommands.size() + 1 > mCommandLimit)
			{
				mRedoCommands.push_back(std::move(entry));
				return false;
			}
		}
		const CommandApplyResult result = entry.command ? entry.command->apply() : CommandApplyResult{};
		if (!result.ok)
		{
			mRedoCommands.push_back(std::move(entry));
			return false;
		}
		mStateRevision = entry.afterRevision;
		mOperationSerial += 1;
		mCommands.push_back(std::move(entry));
		trim();
		return true;
	}

	void EditCommandStack::clear()
	{
		mCommands.clear();
		mRedoCommands.clear();
		mStateRevision = mLastIssuedRevision = 1;
		mSavedStateRevision = 1;
		mTrimmedCount = 0;
	}

	EditCommandStack::Snapshot EditCommandStack::detachState()
	{
		Snapshot snapshot{};
		snapshot.commands = std::move(mCommands);
		snapshot.redoCommands = std::move(mRedoCommands);
		snapshot.stateRevision = mStateRevision;
		snapshot.lastIssuedRevision = mLastIssuedRevision;
		snapshot.savedStateRevision = mSavedStateRevision;
		snapshot.operationSerial = mOperationSerial;
		snapshot.transactionDepth = mTransactionDepth;
		snapshot.blockedWhileTransacting = mBlockedWhileTransacting;
		snapshot.trimmedCount = mTrimmedCount;
		snapshot.byteBudgetLimit = mByteBudgetLimit;
		snapshot.commandLimit = mCommandLimit;
		mCommands.clear();
		mRedoCommands.clear();
		return snapshot;
	}

	void EditCommandStack::restoreState(Snapshot&& snapshot)
	{
		mCommands = std::move(snapshot.commands);
		mRedoCommands = std::move(snapshot.redoCommands);
		mStateRevision = snapshot.stateRevision;
		mLastIssuedRevision = snapshot.lastIssuedRevision;
		mSavedStateRevision = snapshot.savedStateRevision;
		mOperationSerial = snapshot.operationSerial;
		mTransactionDepth = snapshot.transactionDepth;
		mBlockedWhileTransacting = snapshot.blockedWhileTransacting;
		mTrimmedCount = snapshot.trimmedCount;
		mByteBudgetLimit = snapshot.byteBudgetLimit;
		mCommandLimit = snapshot.commandLimit;
	}

	std::size_t EditCommandStack::recordBytes(const std::vector<StackEntry>& entries) const
	{
		std::size_t bytes = 0;
		for (const StackEntry& entry : entries)
		{
			if (entry.command)
			{
				bytes += entry.command->byteSize();
			}
		}
		return bytes;
	}

	std::size_t EditCommandStack::byteBudget() const
	{
		return recordBytes(mCommands);
	}

	void EditCommandStack::trim()
	{
		// Retention policy (F1-8): drop the oldest commands once the stack is
		// over either limit. Dropping history never makes the document clean:
		// the state identity only moves forward, so a trimmed session stays
		// dirty until it is saved again.
		// ISS-E40: the limits are configurable (setByteBudget / setCommandLimit;
		// defaults stay kMaxCommands / kMaxBytes). This trim() policy now only
		// applies to legacy commands; structure commands are gated before apply()
		// in push()/redo() and never rely on trimming to fit.
		while (mCommands.size() > mCommandLimit
			|| (mCommands.size() > 1 && byteBudget() > mByteBudgetLimit))
		{
			mCommands.erase(mCommands.begin());
			++mTrimmedCount;
		}
	}
}
