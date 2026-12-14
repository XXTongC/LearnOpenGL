#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include <glm/glm.hpp>

#include "DocumentGeneration.h"
#include "EditCommand.h"
#include "EditGesture.h"
#include "../../engine/Transform.h"
#include "../../engine/serialization/SceneAsset.h"

namespace GLengine
{
	class SceneComponent;
	class World;
}

namespace GL_EDITOR
{
	// F4-1: the three editable relative transform fields. The engine component
	// (GLengine::SceneComponent) is the single authority; the legacy framework
	// object that feeds the renderer is only a mirror kept in sync on every
	// write, apply, undo and redo.
	enum class RelativeTransformField
	{
		Location = 0,
		Rotation = 1,
		Scale = 2,
	};

	inline constexpr std::size_t kRelativeTransformFieldCount = 3;

	const char* relativeTransformFieldName(RelativeTransformField field);
	GLengine::Vector3 readRelativeTransformField(const GLengine::Transform& transform, RelativeTransformField field);
	void writeRelativeTransformField(GLengine::Transform& transform, RelativeTransformField field, const GLengine::Vector3& value);
	glm::vec3 toGlmVec3(const GLengine::Vector3& value);
	GLengine::Vector3 toEngineVector3(const glm::vec3& value);
	bool relativeTransformFieldEquals(const GLengine::Vector3& lhs, const GLengine::Vector3& rhs, float epsilon = 1.0e-6f);
	bool relativeTransformsEqual(const GLengine::Transform& lhs, const GLengine::Transform& rhs, float epsilon = 1.0e-6f);

	// True when the component owns a legacy render object (mesh, light or legacy
	// object adapter). A plain SceneComponent (an Object node) or a camera
	// component has no mirror.
	bool hasLegacyRenderMirror(const GLengine::SceneComponent& component);

	// Copies the relative transform onto the legacy render object that the
	// adapter component owns. Returns false when the adapter exists but its
	// object is missing (the mirror cannot follow and the caller must roll back).
	bool syncLegacyRenderMirror(GLengine::SceneComponent& component, const GLengine::Transform& transform);

	// F4-1 writeback: the component is written first, then the render mirror is
	// synced. When the mirror refuses the write the component is restored to its
	// previous transform, so a failed write never leaves authority and mirror
	// out of sync.
	bool applySceneComponentRelativeTransform(GLengine::SceneComponent& component, const GLengine::Transform& transform);

	// F4-1 command: one relative transform transition (three vec3 fields) on a
	// component resolved at apply/undo time. A resolver that yields null (stale
	// generation, released world, dead actor) rejects the command with
	// "target-unavailable"; a writer that returns false rejects it with
	// "write-failed" and the component keeps its previous transform.
	class SetRelativeTransformCommand final : public EditCommand
	{
	public:
		using Resolver = std::function<GLengine::SceneComponent*()>;
		using Writer = std::function<bool(GLengine::SceneComponent&, const GLengine::Transform&)>;

		SetRelativeTransformCommand(
			std::string label,
			Resolver resolver,
			Writer writer,
			GLengine::Transform beforeTransform,
			GLengine::Transform afterTransform);

		CommandApplyResult apply() override;
		void undo() override;
		const char* name() const override
		{
			return "SetRelativeTransform";
		}
		std::size_t byteSize() const override;

		const std::string& label() const
		{
			return mLabel;
		}
		const GLengine::Transform& beforeTransform() const
		{
			return mBeforeTransform;
		}
		const GLengine::Transform& afterTransform() const
		{
			return mAfterTransform;
		}
		// Bit mask over RelativeTransformField: which fields actually differ.
		unsigned int changedFieldMask() const;

	private:
		bool writeTo(GLengine::SceneComponent& component, const GLengine::Transform& transform) const;

		std::string mLabel{};
		Resolver mResolver{};
		Writer mWriter{};
		GLengine::Transform mBeforeTransform{};
		GLengine::Transform mAfterTransform{};
	};

	// The production writer: authority write + mirror sync with rollback.
	SetRelativeTransformCommand::Writer makeSceneComponentTransformWriter();

	// Editor-facing command factory bound to one live component. The resolver
	// re-checks the document generation so a command recorded before a reload can
	// never write into the released world.
	std::unique_ptr<SetRelativeTransformCommand> makeSetRelativeTransformCommand(
		GLengine::SceneComponent& component,
		DocumentGeneration generation,
		RelativeTransformField field,
		const GLengine::Transform& beforeTransform,
		const GLengine::Transform& afterTransform);

	// F4-1 merge semantics: a continuous drag/gizmo gesture previews every frame
	// through the writeback path and commits exactly one command at the end.
	// Internally this is EditGesture (one pending preview, no stack touch until
	// endGesture); the command produced by the factory is a
	// SetRelativeTransformCommand carrying the whole before/after transform.
	class RelativeTransformGesture
	{
	public:
		using AliveTest = std::function<bool(const GLengine::SceneComponent*)>;

		RelativeTransformGesture(EditCommandStack& commands, RelativeTransformField field);

		RelativeTransformGesture(const RelativeTransformGesture&) = delete;
		RelativeTransformGesture& operator=(const RelativeTransformGesture&) = delete;

		CommandApplyResult begin(
			GLengine::SceneComponent& component,
			const AliveTest& isAlive = {});
		CommandApplyResult update(const glm::vec3& value);
		CommandApplyResult end();
		CommandApplyResult cancel();

		bool isActive() const
		{
			return mGesture.isActive();
		}
		RelativeTransformField getField() const
		{
			return mField;
		}
		const GLengine::Transform& getBeginTransform() const
		{
			return mBaseTransform;
		}
		GLengine::Transform getPreviewTransform() const;
		const std::string& getLabel() const;
		EditGestureState getState() const
		{
			return mGesture.getState();
		}
		std::size_t getUpdateCount() const
		{
			return mGesture.getUpdateCount();
		}

	private:
		GLengine::SceneComponent* resolveTarget() const;

		RelativeTransformField mField{ RelativeTransformField::Location };
		GLengine::Transform mBaseTransform{};
		GLengine::SceneComponent* mComponent{ nullptr };
		DocumentGeneration mGeneration{ kInitialDocumentGeneration };
		AliveTest mIsAlive{};
		EditGesture mGesture;
	};

	// F4-2 prompt-style editing: an inspector input field stages the typed value
	// in a pending edit and the authority is written when the field is settled
	// (focus lost / Enter / save / undo), not on every keystroke. A stage call on
	// another field or component commits the pending edit first, so edits can
	// never leak across targets; a generation change makes the pending edit stale
	// and it is discarded without writing.
	struct PendingRelativeTransformEdit
	{
		bool active{ false };
		RelativeTransformField field{ RelativeTransformField::Location };
		GLengine::SceneComponent* component{ nullptr };
		std::string targetPersistentId{};
		DocumentGeneration documentGeneration{ kInitialDocumentGeneration };
		GLengine::Transform before{};
		GLengine::Transform pending{};
	};

	struct RelativeTransformEditBridge
	{
		EditCommandStack* commands{ nullptr };
		PendingRelativeTransformEdit* pending{ nullptr };
	};

	// Value shown by the inspector: the staged value while this component/field
	// owns an active pending edit in the current generation, otherwise current.
	glm::vec3 previewPendingRelativeTransformField(
		const PendingRelativeTransformEdit* pending,
		const GLengine::SceneComponent& component,
		RelativeTransformField field,
		const glm::vec3& currentValue);

	bool hasPendingRelativeTransformEdit(const PendingRelativeTransformEdit& pending);
	bool pendingRelativeTransformIsStale(const PendingRelativeTransformEdit& pending);

	// Stages a typed value. Returns false only when the bridge is incomplete or
	// the previous pending edit could not be committed.
	bool stagePendingRelativeTransformField(
		const RelativeTransformEditBridge& bridge,
		GLengine::SceneComponent& component,
		RelativeTransformField field,
		const glm::vec3& value);

	// Commits the pending edit as exactly one SetRelativeTransformCommand
	// (resolver checks the generation captured when staging). A no-change pending
	// edit is dropped without pushing. Stale pending edits are discarded. Returns
	// true when nothing remains pending (committed, unchanged or discarded).
	bool commitPendingRelativeTransformEdit(const RelativeTransformEditBridge& bridge);

	// Drops the pending edit without touching the authority (Ctrl+Z / reload /
	// New / Open). Returns true when a pending value was actually discarded.
	bool discardPendingRelativeTransformEdit(const RelativeTransformEditBridge& bridge);
	bool discardPendingRelativeTransformEdit(PendingRelativeTransformEdit& pending);

	// F4-2 save-time writeback: World components are authoritative, the document
	// asset is the persisted projection. Matches components to document sections
	// through the persistentId bridge
	// "<kind>:preset:scene-asset:<namespace>:<id>" and copies the relative
	// transform into the asset before SceneDocument::save. Cameras are skipped
	// (the camera document slot is owned by the camera command path).
	struct WorldTransformWriteBackStats
	{
		int objectsSynced{ 0 };
		int lightsSynced{ 0 };
		int camerasSkipped{ 0 };
		int objectsMissing{ 0 };
		int lightsMissing{ 0 };
	};

	WorldTransformWriteBackStats captureWorldTransformsIntoDocument(
		GLengine::World& world,
		GLengine::Serialization::SceneAsset& asset);
}
