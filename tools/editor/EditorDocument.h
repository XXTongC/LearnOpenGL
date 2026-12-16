#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "../../engine/serialization/ProjectPaths.h"
#include "../../engine/serialization/SceneDocument.h"
#include "EditorSelectionState.h"

namespace GL_EDITOR
{
	class EditCommandStack;

	// ISS-W05: which document-level state a committed candidate is published as.
	// Save keeps the path, SaveAs adopts the new path, Autosave only publishes a
	// copy and never moves the path, the save point or the dirty flag.
	enum class EditorSaveMode
	{
		Save,
		SaveAs,
		Autosave
	};

	// ISS-W05: one immutable export candidate produced from the committed
	// document plus the live World projection. Producing it has no side effects
	// on the document; it only reserves the [scene.ids] high-water marks that the
	// next export of the same state will reuse identically.
	struct EditorExportCandidate
	{
		GLengine::Serialization::SceneAsset asset{};
		std::string targetPath{};
		std::uint64_t stateToken{ 0 };
		std::uint64_t serial{ 0 };
		GLengine::Serialization::FileStamp targetStamp{};
		bool valid{ false };
	};

	struct EditorSaveReceipt
	{
		bool ok{ false };
		std::string error{};
		std::string path{};
		std::vector<std::string> warnings{};
	};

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

		// ISS-W05: export and commit are separate steps. exportCommitted builds
		// the candidate for targetPath (recording any row the projection drops so
		// a later undo can restore it at its original index) and validates that
		// it can be reopened. commitCandidate publishes it at targetPath only when
		// the document state and the target stamp are still the ones recorded in
		// the candidate. commitCandidate copies the candidate asset into the
		// document only after the new file was written and re-read.
		bool exportCommitted(const std::string& targetPath, EditorExportCandidate* out, std::string* error = nullptr);
		EditorSaveReceipt commitCandidate(
			const EditorExportCandidate& candidate,
			const std::string& path,
			EditorSaveMode mode,
			std::string* error = nullptr);
		std::uint64_t exportStateToken() const;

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
		struct RemovedObjectRow
		{
			std::size_t index{ 0 };
			GLengine::Serialization::SceneAssetObject row{};
		};
		struct RemovedLightRow
		{
			std::size_t index{ 0 };
			GLengine::Serialization::SceneAssetLight row{};
		};
		// ISS-W05: recorded asset rows of actors deleted from the live World. The
		// ledger is filled when an export sees a supported baseline row disappear
		// from the projection; the stored index is where the row sat in the asset
		// at that moment. Mutated only by the const export path, so it is mutable.
		void clearRemovedRows() const;
		bool buildProjectedAsset(Asset& out, std::string* error) const;
		bool validateExportAsset(const Asset& asset, std::string* error) const;
		mutable std::vector<RemovedObjectRow> mRemovedObjectRows;
		mutable std::vector<RemovedLightRow> mRemovedLightRows;
		mutable std::uint64_t mNextCandidateSerial{ 0 };
		mutable std::uint64_t mLastExportedSerial{ 0 };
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
