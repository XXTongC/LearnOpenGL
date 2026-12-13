#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "../../third_party/glm/glm.hpp"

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
		Lifecycle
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
			record.stateRevisionAfter = mStateRevision + 1;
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
			EditTransactionRecord record{};
			record.kind = EditTransactionRecordKind::Lifecycle;
			record.sequence = mNextSequence++;
			record.targetLabel = std::move(targetLabel);
			record.targetType = std::move(targetType);
			record.targetObjectId = targetObjectId;
			record.targetAddress = targetAddress;
			record.field = std::move(field);
			record.stateRevisionBefore = mStateRevision;
			record.stateRevisionAfter = mStateRevision + 1;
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
			record.stateRevisionAfter = mStateRevision + 1;
			mStateRevision = record.stateRevisionAfter;
			record.operationSerial = mOperationSerial++;
			mDirty = true;
			return true;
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
			if (record.writeback)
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
			if (record.writeback)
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
			mStateRevision += 1;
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
			mDirty = false;
			mStateRevision = 1;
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

	private:
		std::vector<EditTransactionRecord> mRecords{};
		std::vector<EditTransactionRecord> mRedoRecords{};
		std::uint64_t mNextSequence{ 1 };
		std::uint64_t mStateRevision{ 1 };
		std::uint64_t mSavedStateRevision{ 1 };
		std::uint64_t mOperationSerial{ 1 };
		bool mDirty{ false };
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

	struct SelectionContext
	{
		SelectionKind kind{ SelectionKind::None };
		std::weak_ptr<GLframework::Object> selectedObject{};
		std::weak_ptr<GLframework::Shadow> selectedShadow{};
		Camera* selectedCamera{ nullptr };
		GLengine::Actor* selectedActor{ nullptr };
		GLengine::ActorComponent* selectedComponent{ nullptr };
		std::string selectedAssetHandle{};
		std::string label{};
	};

	void ensureSelectionIsInitialized(SelectionContext& selection, const std::shared_ptr<GLframework::Object>& defaultObject);
	std::shared_ptr<GLframework::Object> getSelectedObject(const SelectionContext& selection);
	std::shared_ptr<GLframework::Shadow> getSelectedShadow(const SelectionContext& selection);
	Camera* getSelectedCamera(const SelectionContext& selection);
	GLengine::Actor* getSelectedActor(const SelectionContext& selection);
	GLengine::ActorComponent* getSelectedComponent(const SelectionContext& selection);
	const std::string& getSelectedAssetHandle(const SelectionContext& selection);

	void selectObject(SelectionContext& selection, const std::shared_ptr<GLframework::Object>& object);
	void selectShadow(SelectionContext& selection, const std::shared_ptr<GLframework::Shadow>& shadow, const std::string& label);
	void selectCamera(SelectionContext& selection, Camera* selectedCamera, const std::string& label);
	void selectActor(SelectionContext& selection, GLengine::Actor* actor, const std::string& label);
	void selectComponent(SelectionContext& selection, GLengine::ActorComponent* component, const std::string& label);
	void selectAsset(SelectionContext& selection, std::string assetHandle, const std::string& label);
}
