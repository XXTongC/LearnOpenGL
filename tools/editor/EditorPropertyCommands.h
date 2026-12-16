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
	class LightComponent;
	class CameraComponent;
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
		// ISS-E39: non-root plain SceneComponents written into [scene.component.N]
		// rows of owners the document already has, and existing rows whose owner
		// actor vanished from the world.
		int componentsSynced{ 0 };
		int componentsMissing{ 0 };
		// ISS-E41 / F6-6: object rows appended for live actors that had no row,
		// supported rows dropped because their actor (or a duplicate row for the
		// same actor) is gone from the World, and matched rows whose persisted
		// name was refreshed from the actor.
		int objectsAdded{ 0 };
		int objectsRemoved{ 0 };
		int objectsRenamed{ 0 };
		// WA rework A03: how a newly appended Mesh row was tied to source rows.
		// A binding is only written when the geometry/material pointers (or the
		// strict " Copy" name suffix when no pointer evidence exists at all)
		// single out exactly one source row; otherwise the row stays unbound
		// (geometry=0, material=0) and meshSourceDiagnostic explains why.
		int meshSourcesResolved{ 0 };
		int meshSourcesRejected{ 0 };
		std::string meshSourceDiagnostic{};
	};

	WorldTransformWriteBackStats captureWorldTransformsIntoDocument(
		GLengine::World& world,
		GLengine::Serialization::SceneAsset& asset);

	// ---------------------------------------------------------------------
	// F4-4 / F4-5: Light and Camera property commands.
	//
	// Field matrix (edit-system 02-design §11.2): the World component (the
	// GLframework::Light / ::Camera owned by the World actor) is the single
	// authority for the editable values; the SceneAsset section
	// ([scene.light.N] / [scene.camera.N]) is the persisted projection written
	// back by captureLightAndCameraFieldsIntoDocument(). The runtime viewport
	// camera is never written by these commands: it is refreshed from the
	// document by GL_RUNTIME::applyDocumentCamera() on save/open/reload, so the
	// Inspector has exactly one write direction (World component -> document ->
	// runtime camera).
	// ---------------------------------------------------------------------
	enum class LightField
	{
		Name = 0,
		Color = 1,
		Intensity = 2,
		SpecularIntensity = 3,
		K0 = 4,
		K1 = 5,
		K2 = 6,
		CastShadow = 7,
	};

	inline constexpr std::size_t kLightFieldCount = 8;

	const char* lightFieldName(LightField field);

	// Snapshot of every editable field of a LightComponent. The engine's Light
	// has no separate Ambient/Diffuse pair: `color` is the single diffuse
	// colour, `intensity` scales it and `specularIntensity` scales the
	// specular term. k0/k1/k2 only exist on PointLight; SpotLight inner/outer
	// angles and AmbientLight have no persisted slot in [scene.light.N] and
	// stay runtime-only (documented in 05/06).
	struct LightFieldSnapshot
	{
		std::string actorName{};
		glm::vec3 color{ 1.0f, 1.0f, 1.0f };
		float intensity{ 1.0f };
		float specularIntensity{ 1.0f };
		float k0{ 0.0f };
		float k1{ 0.0f };
		float k2{ 1.0f };
		bool castShadow{ true };
	};

	LightFieldSnapshot readLightFieldSnapshot(const GLengine::LightComponent& component);
	bool lightFieldSnapshotIsValid(const LightFieldSnapshot& snapshot);
	bool lightFieldSnapshotsEqual(
		const LightFieldSnapshot& lhs,
		const LightFieldSnapshot& rhs,
		float epsilon = 1.0e-6f);
	unsigned int lightFieldChangeMask(const LightFieldSnapshot& before, const LightFieldSnapshot& after);
	// Default writer: validates the snapshot, writes the World Light (color,
	// intensity, specular, PointLight k0/k1/k2, cast shadow) and the owning
	// actor name. Returns false without touching anything when the snapshot is
	// invalid or the component has no light.
	bool writeLightFieldSnapshot(GLengine::LightComponent& component, const LightFieldSnapshot& snapshot);
	bool lightComponentHasAttenuation(const GLengine::LightComponent& component);

	class SetLightFieldCommand final : public EditCommand
	{
	public:
		using Resolver = std::function<GLengine::LightComponent*()>;
		using Writer = std::function<bool(GLengine::LightComponent&, const LightFieldSnapshot&)>;

		SetLightFieldCommand(
			std::string label,
			Resolver resolver,
			Writer writer,
			LightFieldSnapshot beforeSnapshot,
			LightFieldSnapshot afterSnapshot);

		CommandApplyResult apply() override;
		void undo() override;
		bool undoChecked() override;
		const char* name() const override
		{
			return "SetLightField";
		}
		std::size_t byteSize() const override;

		const std::string& label() const
		{
			return mLabel;
		}
		const LightFieldSnapshot& beforeSnapshot() const
		{
			return mBeforeSnapshot;
		}
		const LightFieldSnapshot& afterSnapshot() const
		{
			return mAfterSnapshot;
		}
		unsigned int changedFieldMask() const;

	private:
		std::string mLabel{};
		Resolver mResolver{};
		Writer mWriter{};
		LightFieldSnapshot mBeforeSnapshot{};
		LightFieldSnapshot mAfterSnapshot{};
	};

	std::unique_ptr<SetLightFieldCommand> makeSetLightFieldCommand(
		GLengine::LightComponent& component,
		DocumentGeneration generation,
		const LightFieldSnapshot& beforeSnapshot,
		const LightFieldSnapshot& afterSnapshot);

	enum class CameraField
	{
		Name = 0,
		Position = 1,
		Up = 2,
		Right = 3,
		Fov = 4,
		Aspect = 5,
		Near = 6,
		Far = 7,
	};

	inline constexpr std::size_t kCameraFieldCount = 8;

	const char* cameraFieldName(CameraField field);

	// Snapshot of the persisted [scene.camera.N] fields. Fov/Aspect only exist
	// on PerspectiveCamera; a plain Camera keeps its default projection pair
	// and those two fields stay read-only in the Inspector.
	struct CameraFieldSnapshot
	{
		std::string actorName{};
		glm::vec3 position{ 0.0f, 0.0f, 5.0f };
		glm::vec3 up{ 0.0f, 1.0f, 0.0f };
		glm::vec3 right{ 1.0f, 0.0f, 0.0f };
		float fov{ 45.0f };
		float aspect{ 16.0f / 9.0f };
		float nearClip{ 0.1f };
		float farClip{ 1000.0f };
	};

	CameraFieldSnapshot readCameraFieldSnapshot(const GLengine::CameraComponent& component);
	bool cameraFieldSnapshotIsValid(const CameraFieldSnapshot& snapshot, bool perspective);
	bool cameraFieldSnapshotsEqual(
		const CameraFieldSnapshot& lhs,
		const CameraFieldSnapshot& rhs,
		float epsilon = 1.0e-6f);
	unsigned int cameraFieldChangeMask(const CameraFieldSnapshot& before, const CameraFieldSnapshot& after);
	bool cameraComponentIsPerspective(const GLengine::CameraComponent& component);
	// Default writer: validates the snapshot and writes the World camera
	// (position/up/right/near/far, PerspectiveCamera fov/aspect) plus the
	// owning actor name. It never touches the runtime viewport camera.
	bool writeCameraFieldSnapshot(GLengine::CameraComponent& component, const CameraFieldSnapshot& snapshot);

	class SetCameraFieldCommand final : public EditCommand
	{
	public:
		using Resolver = std::function<GLengine::CameraComponent*()>;
		using Writer = std::function<bool(GLengine::CameraComponent&, const CameraFieldSnapshot&)>;

		SetCameraFieldCommand(
			std::string label,
			Resolver resolver,
			Writer writer,
			CameraFieldSnapshot beforeSnapshot,
			CameraFieldSnapshot afterSnapshot);

		CommandApplyResult apply() override;
		void undo() override;
		bool undoChecked() override;
		const char* name() const override
		{
			return "SetCameraField";
		}
		std::size_t byteSize() const override;

		const std::string& label() const
		{
			return mLabel;
		}
		const CameraFieldSnapshot& beforeSnapshot() const
		{
			return mBeforeSnapshot;
		}
		const CameraFieldSnapshot& afterSnapshot() const
		{
			return mAfterSnapshot;
		}
		unsigned int changedFieldMask() const;

	private:
		std::string mLabel{};
		Resolver mResolver{};
		Writer mWriter{};
		CameraFieldSnapshot mBeforeSnapshot{};
		CameraFieldSnapshot mAfterSnapshot{};
	};

	std::unique_ptr<SetCameraFieldCommand> makeSetCameraFieldCommand(
		GLengine::CameraComponent& component,
		DocumentGeneration generation,
		const CameraFieldSnapshot& beforeSnapshot,
		const CameraFieldSnapshot& afterSnapshot);

	// F4-4/F4-5 prompt-style staging: an Inspector input stages the whole
	// field snapshot in a pending edit; commit produces exactly one command.
	// Staging never writes the World component or the document.
	struct PendingLightEdit
	{
		bool active{ false };
		GLengine::LightComponent* component{ nullptr };
		std::string targetPersistentId{};
		DocumentGeneration documentGeneration{ kInitialDocumentGeneration };
		LightFieldSnapshot before{};
		LightFieldSnapshot pending{};
	};

	struct LightEditBridge
	{
		EditCommandStack* commands{ nullptr };
		PendingLightEdit* pending{ nullptr };
	};

	const LightFieldSnapshot& previewPendingLightSnapshot(
		const PendingLightEdit* pending,
		const GLengine::LightComponent& component,
		const LightFieldSnapshot& current);
	bool pendingLightEditIsStale(const PendingLightEdit& pending);
	bool stagePendingLightSnapshot(
		const LightEditBridge& bridge,
		GLengine::LightComponent& component,
		const LightFieldSnapshot& value);
	bool commitPendingLightEdit(const LightEditBridge& bridge);
	bool discardPendingLightEdit(const LightEditBridge& bridge);
	bool discardPendingLightEdit(PendingLightEdit& pending);

	struct PendingCameraEdit
	{
		bool active{ false };
		GLengine::CameraComponent* component{ nullptr };
		std::string targetPersistentId{};
		DocumentGeneration documentGeneration{ kInitialDocumentGeneration };
		CameraFieldSnapshot before{};
		CameraFieldSnapshot pending{};
	};

	struct CameraEditBridge
	{
		EditCommandStack* commands{ nullptr };
		PendingCameraEdit* pending{ nullptr };
	};

	const CameraFieldSnapshot& previewPendingCameraSnapshot(
		const PendingCameraEdit* pending,
		const GLengine::CameraComponent& component,
		const CameraFieldSnapshot& current);
	bool pendingCameraEditIsStale(const PendingCameraEdit& pending);
	bool stagePendingCameraSnapshot(
		const CameraEditBridge& bridge,
		GLengine::CameraComponent& component,
		const CameraFieldSnapshot& value);
	bool commitPendingCameraEdit(const CameraEditBridge& bridge);
	bool discardPendingCameraEdit(const CameraEditBridge& bridge);
	bool discardPendingCameraEdit(PendingCameraEdit& pending);

	// F4-4/F4-5 save-time writeback: World Light and CameraComponent fields are
	// authoritative; the document asset is their persisted projection. Matches
	// entries through the persistentId bridge
	// "component:preset:scene-asset:<light|camera>:<id>" and copies the editable
	// fields into [scene.light.N] / [scene.camera.N]. Entries without a live
	// World actor are left untouched and counted as missing.
	struct WorldPropertyWriteBackStats
	{
		int lightsSynced{ 0 };
		int lightsMissing{ 0 };
		int camerasSynced{ 0 };
		int camerasMissing{ 0 };
	};

	void syncViewportPosition(GLengine::World& world,
		const GLengine::Serialization::SceneAssetCamera& row, const glm::vec3& position);

	WorldPropertyWriteBackStats captureLightAndCameraFieldsIntoDocument(
		GLengine::World& world,
		GLengine::Serialization::SceneAsset& asset);
}
