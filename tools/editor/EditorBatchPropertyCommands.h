#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "../../third_party/glm/glm.hpp"

#include "DocumentGeneration.h"
#include "EditCommand.h"
#include "EditorPropertyCommands.h"
#include "EditorSelectionState.h"
#include "../../engine/Transform.h"

class Camera;

namespace GLengine
{
	class World;
	class SceneComponent;
	class LightComponent;
	class CameraComponent;
}

namespace GLframework
{
	class Object;
	class Shadow;
}

namespace GL_EDITOR
{
	// ---------------------------------------------------------------------
	// F5-6: multi-selection batch property editing (S14 / S15).
	//
	// One batch edit is one EditCommand (one undo step, one state revision)
	// and one EditTransactionLog Batch record (one history entry, one dirty
	// transition for all targets). The batch command carries the old and new
	// value of every target; a failing target rolls the already written
	// targets back in reverse order and reports which target failed.
	//
	// Fields are grouped by what a target supports:
	//   Transform: Location / Rotation / Scale  (targets with a legacy mirror)
	//   Light:     Color / Intensity / SpecularIntensity / k0 / k1 / k2 /
	//              CastShadow                   (targets with a bound Light)
	//   Camera:    Fov / Aspect / Near / Far    (targets with a bound Camera)
	// A selection that contains a read-only target (not mapped to a
	// SceneComponent, no mirror, no bound Light/Camera, read-only World, no
	// command stack) disables every batch group with an explicit reason instead
	// of silently skipping that target.
	// ---------------------------------------------------------------------
	enum class BatchEditGroup
	{
		Transform = 0,
		Light = 1,
		Camera = 2,
	};

	inline constexpr std::size_t kBatchEditGroupCount = 3;

	enum class BatchEditField
	{
		Location = 0,
		Rotation = 1,
		Scale = 2,
		LightColor = 3,
		LightIntensity = 4,
		LightSpecularIntensity = 5,
		LightK0 = 6,
		LightK1 = 7,
		LightK2 = 8,
		LightCastShadow = 9,
		CameraFov = 10,
		CameraAspect = 11,
		CameraNear = 12,
		CameraFar = 13,
	};

	inline constexpr std::size_t kBatchEditFieldCount = 14;

	enum class BatchFieldKind
	{
		Vector3 = 0,
		Float = 1,
		Bool = 2,
	};

	enum class BatchEditOutcome
	{
		None = 0,
		Staged = 1,
		Committed = 2,
		Unchanged = 3,
		Invalid = 4,
		Stale = 5,
		Failed = 6,
		Discarded = 7,
	};

	BatchEditGroup batchEditGroup(BatchEditField field);
	BatchFieldKind batchEditFieldKind(BatchEditField field);
	const char* batchEditFieldName(BatchEditField field);
	const char* batchEditFieldPath(BatchEditField field);
	const char* batchEditGroupName(BatchEditGroup group);
	const char* batchEditOutcomeName(BatchEditOutcome outcome);

	// One selected item resolved against the live World. The same struct is
	// used for objects (mapped back through their legacy render mirror) and for
	// ActorComponent selections.
	struct BatchEditTarget
	{
		std::string label{};
		std::string typeName{};
		std::string persistentId{};
		GLengine::SceneComponent* component{ nullptr };
		GLengine::LightComponent* light{ nullptr };
		GLengine::CameraComponent* camera{ nullptr };
		bool transformWritable{ false };
		bool lightWritable{ false };
		bool cameraWritable{ false };
		bool readOnly{ false };
		std::string readOnlyReason{};
	};

	struct BatchEditTargetSet
	{
		std::vector<BatchEditTarget> targets{};
		std::vector<std::string> readOnlyLabels{};
		std::vector<std::string> readOnlyReasons{};
		std::size_t transformScope{ 0 };
		std::size_t lightScope{ 0 };
		std::size_t cameraScope{ 0 };
		bool allLightAttenuated{ true };
		bool allCamerasPerspective{ true };
		bool hasReadOnly{ false };
	};

	// Resolves the selection into batch targets. Object selections are mapped
	// back to the World SceneComponent that owns the object as its legacy render
	// mirror; component selections use the same-type component list (with the
	// primary fallback).
	BatchEditTargetSet collectBatchEditTargets(
		const SelectionContext& selection,
		GLengine::World* world,
		const EditCommandStack* commands,
		bool engineWorldEditable,
		DocumentGeneration generation);

	// What the Inspector shows for one batch field: availability, the concrete
	// reason when unavailable, whether the applicable targets hold mixed values
	// and the first applicable value (placeholder source).
	struct BatchFieldView
	{
		BatchEditGroup group{ BatchEditGroup::Transform };
		BatchEditField field{ BatchEditField::Location };
		const char* label{ "" };
		bool available{ false };
		std::string unavailableReason{};
		bool mixed{ false };
		glm::bvec3 mixedAxes{ false };
		glm::vec3 value{ 0.0f };
		std::size_t applicableCount{ 0 };
	};

	// Builds the ordered field list offered for a target set. A group is enabled
	// only when it covers at least two writable targets of that kind; k0/k1/k2
	// need every Light target to be a PointLight and Fov/Aspect need every
	// Camera target to be a PerspectiveCamera.
	std::vector<BatchFieldView> buildBatchEditFields(const BatchEditTargetSet& set);

	// Current field value on a target: vec3 for vector fields, the scalar in .x
	// for Float fields and 0/1 in .x for Bool fields.
	glm::vec3 readBatchFieldValue(const BatchEditTarget& target, BatchEditField field);

	// ---------------------------------------------------------------------
	// Batch commands. Each target carries its own old/new value so apply() can
	// roll the already written targets back in reverse order when one target
	// fails, and undo() restores every target in reverse order.
	// ---------------------------------------------------------------------
	struct BatchTransformTarget
	{
		std::string label{};
		std::string persistentId{};
		GLengine::SceneComponent* fallback{ nullptr };
		GLengine::Transform before{};
		GLengine::Transform after{};
		std::uint64_t objectId{ 0 };
	};

	class EditorBatchSetRelativeTransformCommand final : public EditCommand
	{
	public:
		using Writer = std::function<bool(GLengine::SceneComponent&, const GLengine::Transform&)>;

		EditorBatchSetRelativeTransformCommand(
			std::string label,
			GLengine::World* world,
			DocumentGeneration generation,
			std::vector<BatchTransformTarget> targets,
			Writer writer = {});

		CommandApplyResult apply() override;
		void undo() override;
		bool undoChecked() override;
		const char* name() const override
		{
			return "BatchSetRelativeTransform";
		}
		std::size_t byteSize() const override;

		const std::string& label() const
		{
			return mLabel;
		}
		const std::vector<BatchTransformTarget>& targets() const
		{
			return mTargets;
		}
		const std::string& failedTargetLabel() const
		{
			return mFailedTargetLabel;
		}

	private:
		GLengine::SceneComponent* resolveTarget(const BatchTransformTarget& target) const;
		bool write(GLengine::SceneComponent& component, const GLengine::Transform& transform) const;

		std::string mLabel{};
		GLengine::World* mWorld{ nullptr };
		DocumentGeneration mGeneration{ kInitialDocumentGeneration };
		std::vector<BatchTransformTarget> mTargets{};
		Writer mWriter{};
		std::string mFailedTargetLabel{};
	};

	struct BatchLightTarget
	{
		std::string label{};
		std::string persistentId{};
		GLengine::LightComponent* fallback{ nullptr };
		LightFieldSnapshot before{};
		LightFieldSnapshot after{};
		std::uint64_t objectId{ 0 };
	};

	class EditorBatchSetLightFieldCommand final : public EditCommand
	{
	public:
		using Writer = std::function<bool(GLengine::LightComponent&, const LightFieldSnapshot&)>;

		EditorBatchSetLightFieldCommand(
			std::string label,
			GLengine::World* world,
			DocumentGeneration generation,
			std::vector<BatchLightTarget> targets,
			Writer writer = {});

		CommandApplyResult apply() override;
		void undo() override;
		bool undoChecked() override;
		const char* name() const override
		{
			return "BatchSetLightField";
		}
		std::size_t byteSize() const override;

		const std::string& label() const
		{
			return mLabel;
		}
		const std::vector<BatchLightTarget>& targets() const
		{
			return mTargets;
		}
		const std::string& failedTargetLabel() const
		{
			return mFailedTargetLabel;
		}

	private:
		GLengine::LightComponent* resolveTarget(const BatchLightTarget& target) const;
		bool write(GLengine::LightComponent& component, const LightFieldSnapshot& snapshot) const;

		std::string mLabel{};
		GLengine::World* mWorld{ nullptr };
		DocumentGeneration mGeneration{ kInitialDocumentGeneration };
		std::vector<BatchLightTarget> mTargets{};
		Writer mWriter{};
		std::string mFailedTargetLabel{};
	};

	struct BatchCameraTarget
	{
		std::string label{};
		std::string persistentId{};
		GLengine::CameraComponent* fallback{ nullptr };
		CameraFieldSnapshot before{};
		CameraFieldSnapshot after{};
		std::uint64_t objectId{ 0 };
	};

	class EditorBatchSetCameraFieldCommand final : public EditCommand
	{
	public:
		using Writer = std::function<bool(GLengine::CameraComponent&, const CameraFieldSnapshot&)>;

		EditorBatchSetCameraFieldCommand(
			std::string label,
			GLengine::World* world,
			DocumentGeneration generation,
			std::vector<BatchCameraTarget> targets,
			Writer writer = {});

		CommandApplyResult apply() override;
		void undo() override;
		bool undoChecked() override;
		const char* name() const override
		{
			return "BatchSetCameraField";
		}
		std::size_t byteSize() const override;

		const std::string& label() const
		{
			return mLabel;
		}
		const std::vector<BatchCameraTarget>& targets() const
		{
			return mTargets;
		}
		const std::string& failedTargetLabel() const
		{
			return mFailedTargetLabel;
		}

	private:
		GLengine::CameraComponent* resolveTarget(const BatchCameraTarget& target) const;
		bool write(GLengine::CameraComponent& component, const CameraFieldSnapshot& snapshot) const;

		std::string mLabel{};
		GLengine::World* mWorld{ nullptr };
		DocumentGeneration mGeneration{ kInitialDocumentGeneration };
		std::vector<BatchCameraTarget> mTargets{};
		Writer mWriter{};
		std::string mFailedTargetLabel{};
	};

	// ---------------------------------------------------------------------
	// Inspector staging (S15). A field freezes the generation, selection
	// version, the ordered target list and every target's original value when
	// its edit starts; typing only stages an in-memory value. The authority is
	// written when the field settles (Enter / focus loss / save / undo) and the
	// whole batch becomes one command and one transaction record.
	//
	// A read-only target or a group with fewer than two writable targets never
	// stages. Invalid input keeps the pending value and the error so the user
	// can correct it; switching selection commits a valid pending edit for its
	// frozen targets first and restores the frozen selection when the pending
	// input is invalid or the commit fails. A late callback whose epoch does not
	// match the current pending edit is rejected without touching any target.
	// ---------------------------------------------------------------------
	struct BatchFrozenSelection
	{
		SelectionKind kind{ SelectionKind::None };
		std::weak_ptr<GLframework::Object> primaryObject{};
		std::vector<std::shared_ptr<GLframework::Object>> orderedObjects{};
		std::vector<GLengine::ActorComponent*> components{};
		std::vector<std::uint64_t> componentIds{};
		GLengine::Actor* actor{ nullptr };
		Camera* camera{ nullptr };
		std::weak_ptr<GLframework::Shadow> shadow{};
		std::string assetHandle{};
		std::string label{};
		std::uint64_t selectionVersion{ 0 };
		DocumentGeneration documentGeneration{ kInitialDocumentGeneration };
	};

	// Frozen per-target state for one pending batch field. Only the members of
	// the target's own group (and the transform before/after) are populated.
	struct BatchEditTargetValue
	{
		std::string label{};
		std::string typeName{};
		std::string persistentId{};
		GLengine::SceneComponent* component{ nullptr };
		GLengine::LightComponent* light{ nullptr };
		GLengine::CameraComponent* camera{ nullptr };
		GLengine::Transform beforeTransform{};
		GLengine::Transform afterTransform{};
		LightFieldSnapshot beforeLight{};
		LightFieldSnapshot afterLight{};
		CameraFieldSnapshot beforeCamera{};
		CameraFieldSnapshot afterCamera{};
		bool lightAttenuated{ false };
		bool cameraPerspective{ false };
		std::uint64_t objectId{ 0 };
	};

	struct PendingBatchEdit
	{
		bool active{ false };
		std::uint64_t fieldEpoch{ 0 };
		int axis{ -1 };
		BatchEditField field{ BatchEditField::Location };
		glm::vec3 requestedValue{ 0.0f };
		bool valid{ true };
		bool changed{ false };
		std::string error{};
		BatchEditOutcome lastOutcome{ BatchEditOutcome::None };
		std::string lastMessage{};
		int committedCount{ 0 };
		int staleCallbackCount{ 0 };
		std::string failedTargetLabel{};
		std::uint64_t selectionVersion{ 0 };
		DocumentGeneration documentGeneration{ kInitialDocumentGeneration };
		GLengine::World* world{ nullptr };
		std::size_t selectedCount{ 0 };
		std::string primaryLabel{};
		std::vector<std::string> targetLabels{};
		BatchFrozenSelection frozenSelection{};
		std::vector<BatchEditTargetValue> targets{};
	};

	struct BatchEditBridge
	{
		EditCommandStack* commands{ nullptr };
		EditTransactionLog* transactions{ nullptr };
		PendingBatchEdit* pending{ nullptr };
	};

	// Restores a frozen selection snapshot onto the live SelectionContext. Used
	// when a selection change is refused because the pending batch input is
	// invalid or its commit failed, and when Esc cancels a pending batch edit.
	void restoreBatchFrozenSelection(SelectionContext& selection, const BatchFrozenSelection& frozen);

	// Stages a typed value for a batch field. When another field of the same
	// selection is pending it is committed first; when the selection moved on,
	// the old pending edit is committed for its frozen targets first (or the
	// frozen selection is restored when it is invalid or fails). Returns
	// Invalid/Failed without touching the new selection in those refusal cases.
	// For vector fields an axis of 0..2 changes only that component on each
	// target. The default -1 replaces the whole value.
	BatchEditOutcome stagePendingBatchField(
		const BatchEditBridge& bridge,
		SelectionContext& selection,
		GLengine::World* world,
		bool engineWorldEditable,
		BatchEditField field,
		const glm::vec3& value,
		int axis = -1);

	// Field settled (Enter / focus loss / deactivation callback). Commits the
	// pending edit when the epoch still matches; a late callback with an older
	// epoch is rejected as Stale and never writes into the current selection.
	BatchEditOutcome finishPendingBatchField(const BatchEditBridge& bridge, std::uint64_t fieldEpoch);

	// Coordinator-driven commit (focus loss / save / undo / redo). Does not
	// check an epoch; returns None when nothing is pending.
	BatchEditOutcome commitPendingBatchEdit(const BatchEditBridge& bridge);

	// Drops the pending edit without writing the World, the command stack or
	// the transaction log. Returns true when an active pending edit was dropped.
	bool discardPendingBatchEdit(const BatchEditBridge& bridge);
	bool discardPendingBatchEdit(PendingBatchEdit& pending);

	// Selection gate: called after panels drew and a pending edit belongs to an
	// older selection version. A valid changed pending edit is committed for its
	// frozen targets (the new selection stands); an unchanged one is dropped; an
	// invalid or failed one restores the frozen selection and keeps its error.
	BatchEditOutcome handleBatchSelectionChange(
		const BatchEditBridge& bridge,
		SelectionContext& selection,
		GLengine::World* world,
		bool engineWorldEditable);
}
