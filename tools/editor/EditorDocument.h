#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

#include "../../engine/serialization/SceneDocument.h"
#include "EditorSelectionState.h"

namespace GL_EDITOR
{
	class EditCommandStack;

	// File actions stage a SceneDocument before publishing a new document or
	// moving the command and transaction save points. Headless use needs no hooks.
	class EditorDocument
	{
	public:
		static constexpr std::size_t kMaxRecentPaths = 8;

		EditorDocument() = default;
		explicit EditorDocument(EditTransactionLog* transactions, EditCommandStack* commands = nullptr);

		using Asset = GLengine::Serialization::SceneAsset;
		using Projection = std::function<void(Asset&)>;
		using Adoption = std::function<bool(Asset&, std::string*)>;
		using Saved = std::function<void(const Asset&)>;
		void setRuntimeHooks(Projection project, Adoption adopt, std::function<bool()> preview, Saved saved = {});
		bool previewActive() const { return mPreview && mPreview(); }
		Asset snapshot() const;
		bool replace(GLengine::Serialization::SceneDocument candidate, std::string* error);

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
		// Retain only metadata dropped by a successful save. Undo can restore
		// the live actor, but it cannot reconstruct its original asset row.
		std::vector<GLengine::Serialization::SceneAssetObject> mRemovedObjects;
		std::vector<GLengine::Serialization::SceneAssetLight> mRemovedLights;
		Projection mProject{};
		Adoption mAdopt{};
		Saved mSaved{};
		std::function<bool()> mPreview{};
		EditCommandStack* mCommands{};
		void syncDirtyFlag();

		GLengine::Serialization::SceneDocument mSceneDocument{};
		EditTransactionLog* mTransactions{ nullptr };
		std::vector<std::string> mRecentPaths{};
		std::size_t mSavedDepth{ 0 };
		bool mAutosavePending{ false };
	};
}
