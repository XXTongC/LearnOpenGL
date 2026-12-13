#include "EditorDocument.h"

#include <algorithm>

namespace GL_EDITOR
{
	EditorDocument::EditorDocument(EditTransactionLog* transactions)
		: mTransactions(transactions)
	{
		if (mTransactions != nullptr)
		{
			mSavedDepth = mTransactions->getDepth();
		}
	}

	void EditorDocument::attachTransactions(EditTransactionLog* transactions)
	{
		mTransactions = transactions;
		mSavedDepth = mTransactions != nullptr ? mTransactions->getDepth() : 0;
	}

	bool EditorDocument::newDocument(const std::string& name, std::string* error)
	{
		if (!mSceneDocument.newDocument(name, error))
		{
			return false;
		}

		if (mTransactions != nullptr)
		{
			mTransactions->clear();
		}
		mSavedDepth = 0;
		mAutosavePending = false;
		return true;
	}

	bool EditorDocument::open(const std::string& path, std::string* error)
	{
		if (!mSceneDocument.open(path, error))
		{
			return false;
		}

		if (mTransactions != nullptr)
		{
			mTransactions->clear();
		}
		mSavedDepth = 0;
		mAutosavePending = false;
		addRecentPath(mSceneDocument.path());
		return true;
	}

	bool EditorDocument::save(const std::string& path, std::string* error)
	{
		if (!mSceneDocument.save(path, error))
		{
			return false;
		}

		recordSavePoint();
		addRecentPath(mSceneDocument.path());
		return true;
	}

	bool EditorDocument::save(std::string* error)
	{
		if (!mSceneDocument.save(error))
		{
			return false;
		}

		recordSavePoint();
		addRecentPath(mSceneDocument.path());
		return true;
	}

	void EditorDocument::markDirty()
	{
		mSceneDocument.markDirty();
		if (mTransactions != nullptr)
		{
			mTransactions->markDirty();
		}
	}

	bool EditorDocument::isDirty() const
	{
		// F1: dirty is the transaction log's state-identity comparison. The
		// saved stack depth is still tracked for the existing probes, but it is
		// no longer the source of truth.
		if (mTransactions != nullptr)
		{
			return mTransactions->isDirty();
		}

		return mSceneDocument.isDirty();
	}

	bool EditorDocument::canUndo() const
	{
		return mTransactions != nullptr && mTransactions->canUndo();
	}

	bool EditorDocument::canRedo() const
	{
		return mTransactions != nullptr && mTransactions->canRedo();
	}

	bool EditorDocument::undo()
	{
		if (!canUndo())
		{
			return false;
		}

		mTransactions->undoLatest();
		syncDirtyFlag();
		return true;
	}

	bool EditorDocument::redo()
	{
		if (!canRedo())
		{
			return false;
		}

		mTransactions->redoLatest();
		syncDirtyFlag();
		return true;
	}

	void EditorDocument::addRecentPath(const std::string& path)
	{
		if (path.empty())
		{
			return;
		}

		mRecentPaths.erase(
			std::remove(mRecentPaths.begin(), mRecentPaths.end(), path),
			mRecentPaths.end()
		);
		mRecentPaths.insert(mRecentPaths.begin(), path);
		if (mRecentPaths.size() > kMaxRecentPaths)
		{
			mRecentPaths.resize(kMaxRecentPaths);
		}
	}

	void EditorDocument::recordSavePoint()
	{
		if (mTransactions != nullptr)
		{
			mTransactions->markSaved();
			mSavedDepth = mTransactions->getDepth();
		}
		else
		{
			mSavedDepth = 0;
		}

		mSceneDocument.clearDirty();
		mAutosavePending = false;
	}

	void EditorDocument::syncDirtyFlag()
	{
		if (isDirty())
		{
			mSceneDocument.markDirty();
		}
		else
		{
			mSceneDocument.clearDirty();
		}
	}
}
