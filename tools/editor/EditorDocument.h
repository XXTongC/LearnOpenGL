#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "../../engine/serialization/SceneDocument.h"
#include "EditorSelectionState.h"

namespace GL_EDITOR
{
	// P3-1: editor-facing document wrapper. It owns the editor state the File
	// menu and autosave work need (recent path list, autosave marker) on top of
	// the World-decoupled SceneDocument, and links the dirty flag to the undo
	// log: the document is clean exactly when the undo stack depth equals the
	// depth captured at the last save point, so undoing back to that point makes
	// the document clean again without a separate snapshot.
	class EditorDocument
	{
	public:
		static constexpr std::size_t kMaxRecentPaths = 8;

		EditorDocument() = default;
		explicit EditorDocument(EditTransactionLog* transactions);

		void attachTransactions(EditTransactionLog* transactions);
		EditTransactionLog* transactions() { return mTransactions; }
		const EditTransactionLog* transactions() const { return mTransactions; }

		// Starts a fresh clean document, drops the current path and clears the
		// undo history (a new document has no edits to undo).
		bool newDocument(const std::string& name, std::string* error = nullptr);

		// Loads path, clears the undo history and pushes the path into the recent
		// list.
		bool open(const std::string& path, std::string* error = nullptr);

		// Save As / Save. A successful save records the current undo depth as the
		// new clean point.
		bool save(const std::string& path, std::string* error = nullptr);
		bool save(std::string* error = nullptr);

		GLengine::Serialization::SceneDocument& sceneDocument() { return mSceneDocument; }
		const GLengine::Serialization::SceneDocument& sceneDocument() const { return mSceneDocument; }

		GLengine::Serialization::SceneAsset& sceneAsset() { return mSceneDocument.asset(); }
		const GLengine::Serialization::SceneAsset& sceneAsset() const { return mSceneDocument.asset(); }

		const std::string& path() const { return mSceneDocument.path(); }
		bool hasPath() const { return mSceneDocument.hasPath(); }
		const std::string& lastError() const { return mSceneDocument.lastError(); }

		void markDirty();
		bool isDirty() const;
		bool isClean() const { return !isDirty(); }

		bool canUndo() const;
		bool canRedo() const;
		bool undo();
		bool redo();

		void markAutosavePending() { mAutosavePending = true; }
		void clearAutosavePending() { mAutosavePending = false; }
		bool isAutosavePending() const { return mAutosavePending; }

		const std::vector<std::string>& recentPaths() const { return mRecentPaths; }
		void addRecentPath(const std::string& path);
		void clearRecentPaths() { mRecentPaths.clear(); }

		std::size_t savedDepth() const { return mSavedDepth; }

	private:
		void recordSavePoint();
		void syncDirtyFlag();

		GLengine::Serialization::SceneDocument mSceneDocument{};
		EditTransactionLog* mTransactions{ nullptr };
		std::vector<std::string> mRecentPaths{};
		std::size_t mSavedDepth{ 0 };
		bool mAutosavePending{ false };
	};
}
