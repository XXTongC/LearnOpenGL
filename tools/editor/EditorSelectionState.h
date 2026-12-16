#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "../../third_party/glm/glm.hpp"

#include "DocumentGeneration.h"
#include "ObjectSelectionModel.h"

class Camera;

namespace GLengine
{
	class Actor;
	class ActorComponent;
	class SceneComponent;
}

namespace GLframework
{
	class Object;
	class Shadow;
}

namespace GL_EDITOR
{
	enum class EditTransactionRecordKind
	{
		TransformVec3,
		Lifecycle,
		// F5-6: one history entry that groups the underlying writes staged while
		// a batch was open, so a batch edit is a single undo step and a single
		// state revision.
		Batch
	};

	// F5-6: one underlying write staged inside a batch. It keeps the same
	// target/field/before/after/writeback payload a standalone record has.
	struct EditTransactionBatchEntry
	{
		std::string targetLabel{};
		std::string targetType{};
		std::uint64_t targetObjectId{ 0 };
		std::uintptr_t targetAddress{ 0 };
		GLengine::SceneComponent* sceneComponent{ nullptr };
		std::string field{};
		glm::vec3 beforeValue{};
		glm::vec3 afterValue{};
		std::function<void(const glm::vec3&)> writeback{};
	};

	struct EditTransactionRecord
	{
		EditTransactionRecordKind kind{ EditTransactionRecordKind::TransformVec3 };
		std::uint64_t sequence{ 0 };
		std::string targetLabel{};
		std::string targetType{};
		std::uint64_t targetObjectId{ 0 };
		std::uintptr_t targetAddress{ 0 };
		GLengine::SceneComponent* sceneComponent{ nullptr };
		std::string field{};
		glm::vec3 beforeValue{};
		glm::vec3 afterValue{};
		// F1: identity bookkeeping. stateRevision is the editable-state identity
		// that undo/redo restore verbatim (never reminted); operationSerial is a
		// monotonic "when did this command happen" counter that never takes part
		// in the dirty identity comparison.
		std::uint64_t stateRevisionBefore{ 0 };
		std::uint64_t stateRevisionAfter{ 0 };
		std::uint64_t operationSerial{ 0 };
		// F1: minimal real writeback so undo/redo restore the edited value
		// instead of only moving stacks. Empty for records that never bound a
		// live target (probe/verification records).
		std::function<void(const glm::vec3&)> writeback{};
		// F5-6: only populated for kind == Batch. Undo replays the entries in
		// reverse order with beforeValue, redo replays them forward with
		// afterValue.
		std::vector<EditTransactionBatchEntry> batchEntries{};
	};

	class EditTransactionLog
	{
	public:
		void recordVec3(
			std::string targetLabel,
			std::string targetType,
			std::uint64_t targetObjectId,
			std::uintptr_t targetAddress,
			GLengine::SceneComponent* sceneComponent,
			std::string field,
			glm::vec3 beforeValue,
			glm::vec3 afterValue,
			std::function<void(const glm::vec3&)> writeback = {}
		)
		{
			if (mBatchDepth > 0)
			{
				EditTransactionBatchEntry entry{};
				entry.targetLabel = std::move(targetLabel);
				entry.targetType = std::move(targetType);
				entry.targetObjectId = targetObjectId;
				entry.targetAddress = targetAddress;
				entry.sceneComponent = sceneComponent;
				entry.field = std::move(field);
				entry.beforeValue = beforeValue;
				entry.afterValue = afterValue;
				entry.writeback = std::move(writeback);
				mBatchEntries.push_back(std::move(entry));
				return;
			}
			EditTransactionRecord record{};
			record.kind = EditTransactionRecordKind::TransformVec3;
			record.sequence = mNextSequence++;
			record.targetLabel = std::move(targetLabel);
			record.targetType = std::move(targetType);
			record.targetObjectId = targetObjectId;
			record.targetAddress = targetAddress;
			record.sceneComponent = sceneComponent;
			record.field = std::move(field);
			record.beforeValue = beforeValue;
			record.afterValue = afterValue;
			record.stateRevisionBefore = mStateRevision;
			record.stateRevisionAfter = ++mLastIssuedRevision;
			mStateRevision = record.stateRevisionAfter;
			record.operationSerial = mOperationSerial++;
			record.writeback = std::move(writeback);
			mRedoRecords.clear();
			mRecords.push_back(std::move(record));
			mDirty = true;
		}

		void recordLifecycle(
			std::string targetLabel,
			std::string targetType,
			std::uint64_t targetObjectId,
			std::uintptr_t targetAddress,
			std::string field
		)
		{
			if (mBatchDepth > 0)
			{
				EditTransactionBatchEntry entry{};
				entry.targetLabel = std::move(targetLabel);
				entry.targetType = std::move(targetType);
				entry.targetObjectId = targetObjectId;
				entry.targetAddress = targetAddress;
				entry.field = std::move(field);
				mBatchEntries.push_back(std::move(entry));
				return;
			}
			EditTransactionRecord record{};
			record.kind = EditTransactionRecordKind::Lifecycle;
			record.sequence = mNextSequence++;
			record.targetLabel = std::move(targetLabel);
			record.targetType = std::move(targetType);
			record.targetObjectId = targetObjectId;
			record.targetAddress = targetAddress;
			record.field = std::move(field);
			record.stateRevisionBefore = mStateRevision;
			record.stateRevisionAfter = ++mLastIssuedRevision;
			mStateRevision = record.stateRevisionAfter;
			record.operationSerial = mOperationSerial++;
			mRedoRecords.clear();
			mRecords.push_back(std::move(record));
			mDirty = true;
		}

		// P3-6: continuous edits (e.g. dragging the camera) produce one record
		// per frame. Rewriting the latest record's after value keeps a single
		// undo entry for the whole gesture; returns false when the latest
		// record is not the same target/field, so the caller records a new one.
		bool amendLatestVec3(std::uintptr_t targetAddress, const std::string& field, glm::vec3 afterValue)
		{
			if (mBatchDepth > 0)
			{
				if (mBatchEntries.empty())
				{
					return false;
				}
				EditTransactionBatchEntry& entry = mBatchEntries.back();
				if (entry.targetAddress != targetAddress || entry.field != field)
				{
					return false;
				}
				entry.afterValue = afterValue;
				return true;
			}
			if (mRecords.empty())
			{
				return false;
			}
			EditTransactionRecord& record = mRecords.back();
			if (record.kind != EditTransactionRecordKind::TransformVec3
				|| record.targetAddress != targetAddress
				|| record.field != field)
			{
				return false;
			}
			record.afterValue = afterValue;
			record.stateRevisionAfter = ++mLastIssuedRevision;
			mStateRevision = record.stateRevisionAfter;
			record.operationSerial = mOperationSerial++;
			mDirty = true;
			return true;
		}

		// F5-6 batch switch. beginBatch/endBatch are nested: only the outermost
		// endBatch commits. While a batch is open recordVec3/recordLifecycle/
		// amendLatestVec3 stage into mBatchEntries without touching the history,
		// the state revision or the dirty flag; endBatch merges every staged
		// entry into one Batch record (one history entry, one revision, one
		// dirty transition). abortBatch drops the staged entries and restores
		// the depth to zero, so a failed batch leaves no partial history.
		// UI thread only; no waits or locks are taken.
		void beginBatch()
		{
			if (mBatchDepth == 0)
			{
				mBatchEntries.clear();
			}
			++mBatchDepth;
		}

		bool endBatch()
		{
			if (mBatchDepth == 0)
			{
				return false;
			}
			--mBatchDepth;
			if (mBatchDepth > 0)
			{
				return false;
			}
			if (mBatchEntries.empty())
			{
				return false;
			}
			EditTransactionRecord record{};
			record.kind = EditTransactionRecordKind::Batch;
			record.sequence = mNextSequence++;
			record.targetLabel = "Batch (" + std::to_string(mBatchEntries.size()) + " edits)";
			record.targetType = "Batch";
			record.targetObjectId = mBatchEntries.front().targetObjectId;
			record.targetAddress = mBatchEntries.front().targetAddress;
			record.sceneComponent = mBatchEntries.front().sceneComponent;
			record.field = mBatchEntries.front().field;
			record.beforeValue = mBatchEntries.front().beforeValue;
			record.afterValue = mBatchEntries.back().afterValue;
			record.stateRevisionBefore = mStateRevision;
			record.stateRevisionAfter = ++mLastIssuedRevision;
			mStateRevision = record.stateRevisionAfter;
			record.operationSerial = mOperationSerial++;
			record.batchEntries = std::move(mBatchEntries);
			mBatchEntries.clear();
			mRedoRecords.clear();
			mRecords.push_back(std::move(record));
			mDirty = true;
			return true;
		}

		void abortBatch()
		{
			mBatchDepth = 0;
			mBatchEntries.clear();
		}

		std::size_t getBatchDepth() const
		{
			return mBatchDepth;
		}

		const std::vector<EditTransactionRecord>& getRecords() const
		{
			return mRecords;
		}

		const EditTransactionRecord* getLatestRecord() const
		{
			return mRecords.empty() ? nullptr : &mRecords.back();
		}

		std::size_t getDepth() const
		{
			return mRecords.size();
		}

		std::size_t getRedoDepth() const
		{
			return mRedoRecords.size();
		}

		bool canUndo() const
		{
			return !mRecords.empty();
		}

		bool canRedo() const
		{
			return !mRedoRecords.empty();
		}

		// P3-1: undo/redo stacks let the editor document compare the current
		// depth with the depth captured at its last save point. Undoing back to
		// that depth restores the clean state without discarding the redo stack.
		EditTransactionRecord undoLatest()
		{
			EditTransactionRecord record{};
			if (mRecords.empty())
			{
				return record;
			}

			record = mRecords.back();
			mRecords.pop_back();
			mRedoRecords.push_back(record);
			// F1: undo restores the historical state identity; it must never
			// mint a new revision (that would make "undo back to the save point"
			// dirty again).
			mStateRevision = record.stateRevisionBefore;
			if (record.kind == EditTransactionRecordKind::Batch)
			{
				for (auto it = record.batchEntries.rbegin(); it != record.batchEntries.rend(); ++it)
				{
					if (it->writeback)
					{
						try
						{
							it->writeback(it->beforeValue);
						}
						catch (...)
						{
						}
					}
				}
			}
			else if (record.writeback)
			{
				try
				{
					record.writeback(record.beforeValue);
				}
				catch (...)
				{
				}
			}
			mDirty = !mRecords.empty();
			return record;
		}

		EditTransactionRecord redoLatest()
		{
			EditTransactionRecord record{};
			if (mRedoRecords.empty())
			{
				return record;
			}

			record = mRedoRecords.back();
			mRedoRecords.pop_back();
			mRecords.push_back(record);
			mStateRevision = record.stateRevisionAfter;
			if (record.kind == EditTransactionRecordKind::Batch)
			{
				for (EditTransactionBatchEntry& entry : record.batchEntries)
				{
					if (entry.writeback)
					{
						try
						{
							entry.writeback(entry.afterValue);
						}
						catch (...)
						{
						}
					}
				}
			}
			else if (record.writeback)
			{
				try
				{
					record.writeback(record.afterValue);
				}
				catch (...)
				{
				}
			}
			mDirty = true;
			return record;
		}

		EditTransactionRecord popLatestRecord()
		{
			return undoLatest();
		}

		// F1: a direct mutation that cannot go through a command still has to
		// change the dirty identity, so it mints a fresh state revision.
		void markDirty()
		{
			mDirty = true;
			mStateRevision = ++mLastIssuedRevision;
		}

		// F1: saving only captures the current state identity as the clean
		// baseline; the undo/redo history (and therefore the user's ability to
		// undo across a save) is deliberately kept.
		void markSaved()
		{
			mDirty = false;
			mSavedStateRevision = mStateRevision;
		}

		void clear()
		{
			mRecords.clear();
			mRedoRecords.clear();
			mBatchEntries.clear();
			mBatchDepth = 0;
			mDirty = false;
			mStateRevision = mLastIssuedRevision = 1;
			mSavedStateRevision = 1;
		}

		// F1: dirty is an identity comparison, not a stack-depth comparison, so
		// it survives command merges and never depends on how the stack is
		// shaped. operationSerial is not consulted here on purpose.
		bool isDirty() const
		{
			return mStateRevision != mSavedStateRevision;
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

		// A02: full copy of the log for EditorDocument::replace() rollback. The
		// records carry copyable writeback callbacks, so a snapshot can be taken
		// before the new document session clears the log and moved back verbatim
		// when the World adoption is rejected.
		struct Snapshot
		{
			std::vector<EditTransactionRecord> records{};
			std::vector<EditTransactionRecord> redoRecords{};
			std::uint64_t nextSequence{ 1 };
			std::uint64_t stateRevision{ 1 };
			std::uint64_t lastIssuedRevision{ 1 };
			std::uint64_t savedStateRevision{ 1 };
			std::uint64_t operationSerial{ 1 };
			bool dirty{ false };
			std::size_t batchDepth{ 0 };
			std::vector<EditTransactionBatchEntry> batchEntries{};
		};
		Snapshot snapshotState() const
		{
			Snapshot snapshot{};
			snapshot.records = mRecords;
			snapshot.redoRecords = mRedoRecords;
			snapshot.nextSequence = mNextSequence;
			snapshot.stateRevision = mStateRevision;
			snapshot.lastIssuedRevision = mLastIssuedRevision;
			snapshot.savedStateRevision = mSavedStateRevision;
			snapshot.operationSerial = mOperationSerial;
			snapshot.dirty = mDirty;
			snapshot.batchDepth = mBatchDepth;
			snapshot.batchEntries = mBatchEntries;
			return snapshot;
		}
		void restoreState(Snapshot&& snapshot)
		{
			mRecords = std::move(snapshot.records);
			mRedoRecords = std::move(snapshot.redoRecords);
			mNextSequence = snapshot.nextSequence;
			mStateRevision = snapshot.stateRevision;
			mLastIssuedRevision = snapshot.lastIssuedRevision;
			mSavedStateRevision = snapshot.savedStateRevision;
			mOperationSerial = snapshot.operationSerial;
			mDirty = snapshot.dirty;
			mBatchDepth = snapshot.batchDepth;
			mBatchEntries = std::move(snapshot.batchEntries);
		}

	private:
		std::vector<EditTransactionRecord> mRecords{};
		std::vector<EditTransactionRecord> mRedoRecords{};
		std::uint64_t mNextSequence{ 1 };
		std::uint64_t mStateRevision{ 1 };
		std::uint64_t mLastIssuedRevision{ 1 };
		std::uint64_t mSavedStateRevision{ 1 };
		std::uint64_t mOperationSerial{ 1 };
		bool mDirty{ false };
		std::size_t mBatchDepth{ 0 };
		std::vector<EditTransactionBatchEntry> mBatchEntries{};
	};

	enum class SelectionKind
	{
		None,
		Object,
		Camera,
		Shadow,
		Actor,
		Component,
		Asset,
	};

	// F2-4: a selection handle stores the target plus the document generation it
	// was minted in. Resolving it is a three-way comparison: the pointer must
	// match the live object, the generation must match the current document and
	// the object must still be alive (weak ref). Handles from the previous
	// generation are stale even when they point at a still-valid object.
	struct SelectionHandle
	{
		GLframework::Object* target{ nullptr };
		std::weak_ptr<GLframework::Object> targetRef{};
		DocumentGeneration documentGeneration{ kInitialDocumentGeneration };
		std::string label{};
	};

	struct ResolvedTarget
	{
		SelectionKind kind{ SelectionKind::None };
		const void* pointer{ nullptr };
		std::string label{};

		bool isValid() const
		{
			return kind != SelectionKind::None && pointer != nullptr;
		}
	};

	inline SelectionHandle makeObjectSelectionHandle(
		const std::shared_ptr<GLframework::Object>& object,
		DocumentGeneration documentGeneration)
	{
		SelectionHandle handle{};
		handle.target = object.get();
		handle.targetRef = object;
		handle.documentGeneration = documentGeneration;
		return handle;
	}

	// F2-4: owns the current document generation and the object selection. Every
	// read goes through resolve(); committing a new generation invalidates and
	// clears every handle minted in the previous one.
	class SelectionModel
	{
	public:
		DocumentGeneration generation() const
		{
			return mGeneration;
		}

		// Commit path: new/open/reload succeeded. The next generation is adopted
		// and everything selected in the old document is dropped.
		DocumentGeneration advanceGeneration()
		{
			mGeneration = nextDocumentGeneration(mGeneration);
			clear();
			return mGeneration;
		}

		// Explicit form for callers that already know the committed generation
		// (for example a reload transaction that reserved it before commit).
		void setGeneration(DocumentGeneration documentGeneration)
		{
			if (mGeneration == documentGeneration)
			{
				return;
			}
			mGeneration = documentGeneration;
			clear();
		}

		void clear()
		{
			mSelection.clear();
		}

		SelectionHandle makeHandle(const std::shared_ptr<GLframework::Object>& object) const
		{
			return makeObjectSelectionHandle(object, mGeneration);
		}

		void selectObject(const std::shared_ptr<GLframework::Object>& object)
		{
			if (!object)
			{
				return;
			}
			for (const SelectionHandle& existing : mSelection)
			{
				if (existing.target == object.get())
				{
					return;
				}
			}
			mSelection.push_back(makeHandle(object));
		}

		const std::vector<SelectionHandle>& handles() const
		{
			return mSelection;
		}

		std::size_t selectionCount() const
		{
			return mSelection.size();
		}

		// Three-way resolve (generation + pointer + liveness). Never mutates the
		// selection, so a caller can report "stale" without side effects.
		bool resolve(const SelectionHandle& handle, ResolvedTarget& target) const
		{
			target = ResolvedTarget{};
			if (handle.documentGeneration != mGeneration)
			{
				return false;
			}
			const std::shared_ptr<GLframework::Object> alive = handle.targetRef.lock();
			if (!alive || alive.get() != handle.target || handle.target == nullptr)
			{
				return false;
			}
			target.kind = SelectionKind::Object;
			target.pointer = alive.get();
			target.label = handle.label;
			return true;
		}

		// Inspector/panel read path: resolve, and drop the handle from the
		// selection when it turned stale instead of leaving a dead entry behind.
		bool resolveAndPrune(const SelectionHandle& handle, ResolvedTarget& target)
		{
			if (resolve(handle, target))
			{
				return true;
			}
			for (auto it = mSelection.begin(); it != mSelection.end(); ++it)
			{
				if (it->target == handle.target)
				{
					mSelection.erase(it);
					break;
				}
			}
			return false;
		}

		// Generation-change cleanup: returns how many handles were dropped.
		std::size_t removeStale(DocumentGeneration current)
		{
			const std::size_t before = mSelection.size();
			mSelection.erase(
				std::remove_if(
					mSelection.begin(),
					mSelection.end(),
					[&](const SelectionHandle& handle)
					{
						return handle.documentGeneration != current;
					}),
				mSelection.end());
			return before - mSelection.size();
		}

		// Target-lifetime cleanup: drops handles whose object was destroyed.
		std::size_t pruneExpired()
		{
			const std::size_t before = mSelection.size();
			mSelection.erase(
				std::remove_if(
					mSelection.begin(),
					mSelection.end(),
					[](const SelectionHandle& handle)
					{
						return handle.targetRef.expired();
					}),
				mSelection.end());
			return before - mSelection.size();
		}

	private:
		DocumentGeneration mGeneration{ kInitialDocumentGeneration };
		std::vector<SelectionHandle> mSelection{};
	};

	struct SelectionContext
	{
		SelectionKind kind{ SelectionKind::None };
		std::weak_ptr<GLframework::Object> selectedObject{};
		std::weak_ptr<GLframework::Shadow> selectedShadow{};
		Camera* selectedCamera{ nullptr };
		GLengine::Actor* selectedActor{ nullptr };
		GLengine::ActorComponent* selectedComponent{ nullptr };
		// F5-6: multi-selection of same-type components (Ctrl+click in the
		// Hierarchy). When non-empty it is the authority for component batch
		// editing; selectedComponent stays the primary (last clicked) entry.
		std::vector<GLengine::ActorComponent*> selectedComponents{};
		std::string selectedAssetHandle{};
		std::string label{};
		// F5-6: bumped on every selection mutation so stale Inspector callbacks
		// (deactivated fields, closing popups) can prove which selection they
		// were created for and refuse to write into a newer one.
		std::uint64_t selectionVersion{ 0 };
		// F5-2: ordered object selection (primary = last). The legacy fields
		// above stay for camera/actor/component/asset targets and for panels
		// that still read selectedObject directly; object clicks are written
		// through this model so the identity/order rules live in one place.
		ObjectSelectionModel objectSelection{};
		// F2-4: the generation the selection was made in. A selection from an
		// older generation is stale and must be resolved (and cleared) through
		// the helpers below instead of being dereferenced directly.
		DocumentGeneration documentGeneration{ kInitialDocumentGeneration };
	};

	// F2-4: generation-aware view of the legacy SelectionContext. Panels keep
	// their existing accessors; stale selections are rejected and cleared here
	// before a panel can dereference them.
	inline DocumentGeneration selectionGeneration(const SelectionContext& selection)
	{
		return selection.documentGeneration;
	}

	inline void setSelectionGeneration(SelectionContext& selection, DocumentGeneration documentGeneration)
	{
		if (selection.documentGeneration == documentGeneration)
		{
			return;
		}
		selection.documentGeneration = documentGeneration;
		selection.kind = SelectionKind::None;
		selection.selectedObject.reset();
		selection.selectedShadow.reset();
		selection.selectedCamera = nullptr;
		selection.selectedActor = nullptr;
		selection.selectedComponent = nullptr;
		selection.selectedComponents.clear();
		selection.selectedAssetHandle.clear();
		selection.label.clear();
		selection.selectionVersion += 1;
		selection.objectSelection.setGeneration(documentGeneration, SelectionSource::Reload);
	}

	inline bool resolveSelection(
		const SelectionContext& selection,
		DocumentGeneration documentGeneration,
		ResolvedTarget& target)
	{
		target = ResolvedTarget{};
		if (selection.kind == SelectionKind::None || selection.documentGeneration != documentGeneration)
		{
			return false;
		}
		switch (selection.kind)
		{
		case SelectionKind::Object:
		{
			const std::shared_ptr<GLframework::Object> object = selection.selectedObject.lock();
			if (!object)
			{
				return false;
			}
			target.kind = SelectionKind::Object;
			target.pointer = object.get();
			target.label = selection.label;
			return true;
		}
		case SelectionKind::Shadow:
		{
			const std::shared_ptr<GLframework::Shadow> shadow = selection.selectedShadow.lock();
			if (!shadow)
			{
				return false;
			}
			target.kind = SelectionKind::Shadow;
			target.pointer = shadow.get();
			target.label = selection.label;
			return true;
		}
		case SelectionKind::Camera:
			if (selection.selectedCamera == nullptr)
			{
				return false;
			}
			target.kind = SelectionKind::Camera;
			target.pointer = selection.selectedCamera;
			target.label = selection.label;
			return true;
		case SelectionKind::Actor:
			if (selection.selectedActor == nullptr)
			{
				return false;
			}
			target.kind = SelectionKind::Actor;
			target.pointer = selection.selectedActor;
			target.label = selection.label;
			return true;
		case SelectionKind::Component:
			if (selection.selectedComponent == nullptr)
			{
				return false;
			}
			target.kind = SelectionKind::Component;
			target.pointer = selection.selectedComponent;
			target.label = selection.label;
			return true;
		case SelectionKind::Asset:
			if (selection.selectedAssetHandle.empty())
			{
				return false;
			}
			target.kind = SelectionKind::Asset;
			target.pointer = selection.selectedAssetHandle.c_str();
			target.label = selection.label;
			return true;
		default:
			return false;
		}
	}

	void ensureSelectionIsInitialized(SelectionContext& selection, const std::shared_ptr<GLframework::Object>& defaultObject);
	std::shared_ptr<GLframework::Object> getSelectedObject(const SelectionContext& selection);
	std::shared_ptr<GLframework::Shadow> getSelectedShadow(const SelectionContext& selection);
	Camera* getSelectedCamera(const SelectionContext& selection);
	GLengine::Actor* getSelectedActor(const SelectionContext& selection);
	GLengine::ActorComponent* getSelectedComponent(const SelectionContext& selection);
	const std::string& getSelectedAssetHandle(const SelectionContext& selection);

	void selectObject(SelectionContext& selection, const std::shared_ptr<GLframework::Object>& object);
	struct EditorBoxPickResult;
	void syncObjectSelection(SelectionContext& selection);
	bool applyViewportBox(SelectionContext& selection, const EditorBoxPickResult& result, bool toggle);
	bool navigateObjectSelection(SelectionContext& selection, bool forward);
	// F5-2: Ctrl+click toggles one object in the ordered object selection.
	void toggleObjectSelection(SelectionContext& selection, const std::shared_ptr<GLframework::Object>& object);
	bool isObjectSelected(const SelectionContext& selection, const std::shared_ptr<GLframework::Object>& object);
	std::vector<std::shared_ptr<GLframework::Object>> getSelectedObjects(const SelectionContext& selection);
	void selectShadow(SelectionContext& selection, const std::shared_ptr<GLframework::Shadow>& shadow, const std::string& label);
	void selectCamera(SelectionContext& selection, Camera* selectedCamera, const std::string& label);
	void selectActor(SelectionContext& selection, GLengine::Actor* actor, const std::string& label);
	void selectComponent(SelectionContext& selection, GLengine::ActorComponent* component, const std::string& label);
	void selectAsset(SelectionContext& selection, std::string assetHandle, const std::string& label);
	// F5-6: Ctrl+click toggles a same-type component in the component
	// multi-selection; the last clicked component stays the primary
	// selectedComponent so single-selection panels keep working.
	void toggleComponentSelection(SelectionContext& selection, GLengine::ActorComponent* component, const std::string& label);
	bool isComponentMultiSelected(const SelectionContext& selection, GLengine::ActorComponent* component);
	std::vector<GLengine::ActorComponent*> getSelectedComponents(const SelectionContext& selection);
}
