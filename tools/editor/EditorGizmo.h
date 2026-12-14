#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <glm/glm.hpp>

#include "EditorInputRouter.h"

namespace GLengine
{
	class World;
	class SceneComponent;
}

namespace GLframework
{
	class Object;
}

namespace GL_EDITOR
{
	class EditCommandStack;
	class EditGesture;

	// F5-G (02-design.md §12; edit/selection-design.md §4/§5/§8 S07/S18).
	//
	// Engineering contract:
	//  - the gizmo is a pure screen-space layout + hit-test + drag-math module
	//    plus a thin ImGui background-draw-list submitter. All handles are
	//    drawn in world space through the displayed PickFrame's view/projection
	//    and edited through the existing EditGesture/EditCommandStack path, so
	//    one drag = exactly one SetVec3Command (preview never touches the
	//    stack, a duplicate end never commits twice, cancel/escape/focus loss
	//    roll the component back to the begin value);
	//  - it is only armed for a single writable target: exactly one selected
	//    object, World editable, object owned by a SceneComponent of a live
	//    Actor, not an InstancedMesh. Selection changes, document generation
	//    changes and target removal cancel the drag;
	//  - while the router is in EditorInputRouterState::GizmoDrag the window
	//    layer must not forward pointer input to the camera: a press that hits
	//    a handle never enters PendingClick and drags never start a camera
	//    orbit/pan.

	enum class EditorGizmoMode
	{
		Translate,
		Rotate,
		Scale,
	};

	enum class EditorGizmoHandle
	{
		None,
		TranslateX,
		TranslateY,
		TranslateZ,
		TranslateXY,
		TranslateXZ,
		TranslateYZ,
		RotateX,
		RotateY,
		RotateZ,
		ScaleX,
		ScaleY,
		ScaleZ,
		ScaleUniform,
	};

	// The SceneComponent relative transform field a drag writes.
	enum class EditorGizmoField
	{
		Location,
		Rotation,
		Scale,
	};

	const char* editorGizmoModeName(EditorGizmoMode mode);
	const char* editorGizmoHandleName(EditorGizmoHandle handle);
	const char* editorGizmoFieldName(EditorGizmoField field);
	bool editorGizmoHandleIsTranslate(EditorGizmoHandle handle);
	bool editorGizmoHandleIsRotate(EditorGizmoHandle handle);
	bool editorGizmoHandleIsScale(EditorGizmoHandle handle);
	bool editorGizmoHandleMatchesMode(EditorGizmoHandle handle, EditorGizmoMode mode);
	// World axis index for the single-axis and rotation/scale handles
	// (0 = X, 1 = Y, 2 = Z); plane handles return the plane normal index;
	// ScaleUniform and None return -1.
	int editorGizmoHandleAxis(EditorGizmoHandle handle);

	// Logical-pixel metrics of the screen-space gizmo (independent of DPI so
	// the on-screen size stays constant).
	constexpr float kEditorGizmoAxisLogicalPixels = 84.0f;
	constexpr float kEditorGizmoRingLogicalPixels = 62.0f;
	constexpr float kEditorGizmoHandleToleranceLogicalPixels = 9.0f;
	constexpr float kEditorGizmoPlaneInnerFactor = 0.30f;
	constexpr float kEditorGizmoPlaneOuterFactor = 0.56f;
	constexpr float kEditorGizmoCenterHalfLogicalPixels = 10.0f;

	// View/projection of the displayed frame (reconstructed from PickFrame).
	struct EditorGizmoView
	{
		bool valid{ false };
		std::uint64_t documentGeneration{ 0 };
		EditorRect contentRect{};
		glm::mat4 view{ 1.0f };
		glm::mat4 projection{ 1.0f };
	};

	EditorGizmoView makeEditorGizmoView(const PickFrame& frame);

	// The edit target snapshot for one drag. Resolved from the selected
	// object; carries the closures the command/gesture need.
	struct EditorGizmoTarget
	{
		bool writable{ false };
		std::uint64_t objectSerial{ 0 };
		std::uint64_t documentGeneration{ 0 };
		std::string persistentId{};
		glm::vec3 worldPosition{ 0.0f };
		glm::vec3 relativeLocation{ 0.0f };
		glm::vec3 relativeRotation{ 0.0f };
		glm::vec3 relativeScale{ 1.0f };
		glm::mat4 parentWorld{ 1.0f };
		glm::mat4 parentWorldInverse{ 1.0f };
		// Resolves the SceneComponent again at apply/undo time (the command
		// stack must never hold a raw pointer); returns nullptr if the
		// component no longer exists.
		std::function<GLengine::SceneComponent*()> resolveComponent{};
		std::function<void(EditorGizmoField, const glm::vec3&)> writeField{};
	};

	// Scans the world for the SceneComponent that owns `object`
	// (LegacyObjectComponent::getObject / MeshComponent::getMesh /
	// LightComponent::getLight). writable requires worldEditable and a
	// non-instanced object. `out` is always reset first.
	bool resolveEditorGizmoTarget(
		GLengine::World* world,
		bool worldEditable,
		const std::shared_ptr<GLframework::Object>& object,
		EditorGizmoTarget* out);

	// Writes one relative transform field on the component and keeps the
	// legacy render mirror in sync (the same TRS setters the Inspector edit
	// path uses, so the world-matrix override is cleared). Returns false when
	// `mirrorObject` is null or the value is not finite.
	bool applyEditorGizmoField(
		GLengine::SceneComponent& component,
		GLframework::Object* mirrorObject,
		EditorGizmoField field,
		const glm::vec3& value);

	// Pure screen-space layout of the handles for the current view/pivot.
	struct EditorGizmoScreenLayout
	{
		bool valid{ false };
		glm::vec2 pivot{ 0.0f };
		glm::vec2 axisTip[3]{};
		float pixelsPerWorldUnit{ 0.0f };
		float axisWorldLength{ 0.0f };
		float ringRadiusWorld{ 0.0f };
	};

	bool computeEditorGizmoScreenLayout(
		const EditorGizmoView& view,
		const glm::vec3& pivotWorld,
		EditorGizmoScreenLayout* out);

	struct EditorGizmoHit
	{
		EditorGizmoHandle handle{ EditorGizmoHandle::None };
		float distance{ 0.0f };
		bool hit() const
		{
			return handle != EditorGizmoHandle::None;
		}
	};

	// Screen-space hit test in logical pixels (same coordinate space as the
	// content rect: origin top-left). Picks the nearest handle within the
	// tolerance; plane squares and the uniform-scale centre take priority
	// over the axis segments when their distance is not larger.
	EditorGizmoHit pickEditorGizmoHandle(
		const EditorGizmoView& view,
		EditorGizmoMode mode,
		const glm::vec3& pivotWorld,
		double x,
		double y);

	// Submits the gizmo to ImGui's background draw list (above the scene image
	// and the selection overlay). X red, Y green, Z blue; the active handle is
	// orange. No-op when the view is invalid or the layout cannot be projected.
	void drawEditorGizmo(
		const EditorGizmoView& view,
		EditorGizmoMode mode,
		const glm::vec3& pivotWorld,
		EditorGizmoHandle activeHandle);

	struct EditorGizmoDragResult
	{
		bool ok{ false };
		bool changed{ false };
		glm::vec3 value{ 0.0f };
		glm::vec3 worldDelta{ 0.0f };
		std::string reason{};
	};

	// One gizmo drag session (press -> updates -> end/cancel). Drives an
	// EditGesture so preview writes the component + render mirror immediately
	// while a single command is pushed on end.
	class EditorGizmoController
	{
	public:
		explicit EditorGizmoController(EditCommandStack& stack);

		EditorGizmoController(const EditorGizmoController&) = delete;
		EditorGizmoController& operator=(const EditorGizmoController&) = delete;
		~EditorGizmoController();

		EditorGizmoMode mode() const
		{
			return mMode;
		}
		void setMode(EditorGizmoMode mode)
		{
			mMode = mode;
		}

		bool active() const
		{
			return mActive;
		}
		EditorGizmoHandle activeHandle() const
		{
			return mHandle;
		}
		EditorGizmoField activeField() const
		{
			return mField;
		}
		std::uint64_t activeObjectSerial() const
		{
			return mObjectSerial;
		}
		std::uint64_t activeGeneration() const
		{
			return mDocumentGeneration;
		}
		glm::vec3 currentValue() const
		{
			return mCurrentValue;
		}
		glm::vec3 lastWorldDelta() const
		{
			return mLastWorldDelta;
		}
		const EditorGizmoDragResult& lastDragResult() const
		{
			return mLastResult;
		}
		const std::string& lastCancelReason() const
		{
			return mLastCancelReason;
		}
		std::uint32_t dragCount() const
		{
			return mDragCount;
		}
		std::uint32_t commitCount() const
		{
			return mCommitCount;
		}
		std::uint32_t cancelCount() const
		{
			return mCancelCount;
		}
		std::uint32_t rejectedCount() const
		{
			return mRejectedCount;
		}

		EditorGizmoHit hitTest(
			const EditorGizmoView& view,
			const EditorGizmoTarget& target,
			double x,
			double y) const;

		// Starts a drag from a press at (x, y). Returns false and fills
		// `error` (when given) for any rejection; the stack is untouched.
		bool beginDrag(
			const EditorGizmoView& view,
			const EditorGizmoTarget& target,
			EditorGizmoHandle handle,
			double x,
			double y,
			std::string* error = nullptr);

		// Writes the preview value for the current pointer position.
		EditorGizmoDragResult updateDrag(double x, double y);

		// Commits one command. A second end without a new begin is rejected
		// ("no-active-drag") and never pushes or writes again.
		EditorGizmoDragResult endDrag();

		// Rolls the component back to the begin value and drops the preview
		// without touching the stack. Returns false when no drag is active.
		bool cancelDrag(const std::string& reason);

		// Cancels the active drag when the shared document generation moved.
		bool onDocumentGeneration(std::uint64_t generation);

	private:
		bool computeDragValue(double x, double y, glm::vec3* value, glm::vec3* worldDelta) const;
		void clearActive();

		EditCommandStack* mStack{ nullptr };
		std::unique_ptr<EditGesture> mGesture{};
		EditorGizmoMode mMode{ EditorGizmoMode::Translate };
		EditorGizmoHandle mHandle{ EditorGizmoHandle::None };
		EditorGizmoField mField{ EditorGizmoField::Location };
		bool mActive{ false };

		EditorGizmoView mView{};
		std::uint64_t mObjectSerial{ 0 };
		std::uint64_t mDocumentGeneration{ 0 };
		glm::vec3 mStartWorldPosition{ 0.0f };
		glm::vec3 mStartLocation{ 0.0f };
		glm::vec3 mStartRotation{ 0.0f };
		glm::vec3 mStartScale{ 1.0f };
		glm::mat4 mParentWorldInverse{ 1.0f };
		glm::vec3 mAxisWorld{ 1.0f, 0.0f, 0.0f };
		int mAxisIndex{ -1 };
		double mStartX{ 0.0 };
		double mStartY{ 0.0 };
		EditorGizmoScreenLayout mLayout{};
		glm::vec3 mCurrentValue{ 0.0f };
		glm::vec3 mLastWorldDelta{ 0.0f };
		EditorGizmoDragResult mLastResult{};
		std::string mLastCancelReason{};
		std::uint32_t mDragCount{ 0 };
		std::uint32_t mCommitCount{ 0 };
		std::uint32_t mCancelCount{ 0 };
		std::uint32_t mRejectedCount{ 0 };
	};
}
