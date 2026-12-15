#include "EditorDocument.h"

#include <algorithm>
#include <unordered_set>
#include "EditCommand.h"

namespace GL_EDITOR
{
	EditorDocument::EditorDocument(EditTransactionLog* transactions, EditCommandStack* commands)
		: mCommands(commands), mTransactions(transactions)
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

	void EditorDocument::setRuntimeHooks(Projection project, Adoption adopt, std::function<bool()> preview, Saved saved)
	{
		mProject = std::move(project);
		mAdopt = std::move(adopt);
		mPreview = std::move(preview);
		mSaved = std::move(saved);
	}

	EditorDocument::Asset EditorDocument::snapshot() const
	{
		Asset result = sceneAsset();
		if (mProject)
		{
			result.objects.insert(result.objects.end(), mRemovedObjects.begin(), mRemovedObjects.end());
			result.lights.insert(result.lights.end(), mRemovedLights.begin(), mRemovedLights.end());
			mProject(result);
		}
		return result;
	}

	bool EditorDocument::replace(GLengine::Serialization::SceneDocument candidate, std::string* error)
	{
		if (mAdopt && !mAdopt(candidate.asset(), error)) return false;
		mSceneDocument = std::move(candidate);
		mRemovedObjects.clear();
		mRemovedLights.clear();
		if (mTransactions) mTransactions->clear();
		if (mCommands) mCommands->clear();
		mSavedDepth = 0;
		mAutosavePending = false;
		addRecentPath(path());
		return true;
	}

	bool EditorDocument::newDocument(const std::string& name, std::string* error)
	{
		GLengine::Serialization::SceneDocument candidate;
		return candidate.newDocument(name, error) && replace(std::move(candidate), error);
	}

	bool EditorDocument::open(const std::string& path, std::string* error)
	{
		GLengine::Serialization::SceneDocument candidate;
		return candidate.open(path, error) && replace(std::move(candidate), error);
	}

	bool EditorDocument::save(const std::string& path, std::string* error)
	{
		if (previewActive())
		{
			if (error) *error = "Finish or cancel the active edit before saving";
			return false;
		}
		auto candidate = mSceneDocument;
		if (mProject) candidate.asset() = snapshot();
		if (!candidate.save(path, error)) return false;
		if (mProject)
		{
			const auto updateRemoved = [](auto& removed, const auto& previous, const auto& saved)
			{
				std::unordered_set<int> present;
				for (const auto& row : saved) present.insert(row.id);
				std::erase_if(removed, [&](const auto& row) { return present.contains(row.id); });
				for (const auto& row : previous)
					if (!present.contains(row.id)) removed.push_back(row);
			};
			updateRemoved(mRemovedObjects, sceneAsset().objects, candidate.asset().objects);
			updateRemoved(mRemovedLights, sceneAsset().lights, candidate.asset().lights);
		}
		mSceneDocument = std::move(candidate);
		if (mCommands) mCommands->markSaved();
		recordSavePoint();
		addRecentPath(mSceneDocument.path());
		if (mSaved) mSaved(sceneAsset());
		return true;
	}

	bool EditorDocument::save(std::string* error)
	{
		if (!hasPath()) return mSceneDocument.save(error);
		return save(path(), error);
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
		if (mCommands && mCommands->isDirty()) return true;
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
