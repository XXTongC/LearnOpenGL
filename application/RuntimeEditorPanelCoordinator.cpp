#include "RuntimeEditorPanelCoordinator.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <iostream>
#include <memory>
#include <string>

#include "AppRuntimeContext.h"
#include "RuntimeEditorLifecycleState.h"
#include "RuntimeEditorRenderResourceAdapter.h"
#include "RuntimeSceneDocumentReload.h"
#include "RuntimeSolarSystemVerification.h"
#include "VfxPreview.h"
#include "../engine/AssetSubsystem.h"
#include "../tools/editor/DebugControllerContext.h"
#include "../tools/editor/DebugControllerPanel.h"
#include "../tools/editor/EditCommand.h"
#include "../tools/editor/EditGesture.h"
#include "../tools/editor/EditorStructureCommands.h"
#include "../tools/editor/EditorInputRouter.h"
#include "../tools/editor/EditorGizmo.h"
#include "../tools/editor/EditorPanelContext.h"
#include "../tools/editor/EditorPanelFacades.h"
#include "../tools/editor/EditorFileMenu.h"
#include "../tools/editor/EditorDocument.h"
#include "../tools/editor/EditorBatchPropertyCommands.h"
#include "../tools/editor/EditorPropertyCommands.h"
#include "../camera/gamecameracontrol.h"
#include "../tools/Logger/LogManager.h"

#include "../third_party/GLFW/glfw3.h"
#include "../third_party/imgui/imgui.h"

namespace GL_RUNTIME
{
	namespace
	{
		// ISS-W04: the pose the viewport camera is bound to is the bound row's
		// position (bound once at document application). No bound row means no
		// document camera follows the viewport.
		glm::vec3 documentCameraPosition(
			const GLengine::Serialization::SceneAsset& asset,
			const GLframework::AppRuntimeContext& context
		)
		{
			const GLengine::Serialization::SceneAssetCamera* bound =
				findBoundCameraRow(asset, context);
			if (bound == nullptr)
			{
				return glm::vec3{ 0.0f };
			}

			return glm::vec3{ bound->position.x, bound->position.y, bound->position.z };
		}

		// The writer runs on every apply/undo/redo of a camera command. It
		// resolves the live viewport camera and the document-camera slot at call
		// time (instead of caching raw pointers) so a reload/replace between
		// recording and undo can never write into stale storage. The document is
		// cleared of its command history when New/Open/Reload replaces it.
		GL_EDITOR::SetVec3Command::Writer makeCameraWriter(
			GLframework::AppRuntimeContext& context,
			RuntimeEditorLifecycleState& editorState
		)
		{
			return [&context, &editorState](const glm::vec3& value)
			{
				if (auto* camera = context.cameraLights.camera)
				{
					camera->mPosition = value;
				}
				GLengine::Serialization::SceneAsset& asset = editorState.editorDocument().sceneAsset();
				// ISS-W04: resolve the bound row by identity at call time; an
				// unbound or parented row never follows the viewport camera.
				const GLengine::Serialization::SceneAssetCamera* bound =
					findBoundCameraRow(asset, context);
				if (bound != nullptr && cameraRowDrivesViewportPose(*bound))
				{
					GLengine::Serialization::SceneAssetCamera& row = asset.cameras[
						static_cast<std::size_t>(bound - asset.cameras.data())];
					row.position = GLengine::Vector3{ value.x, value.y, value.z };
					if (auto* world = context.engineAttachments.engineWorld;
						world && context.engineAttachments.engineWorldEditable)
						GL_EDITOR::syncViewportPosition(*world, row, value);
				}
			};
		}

    GL_EDITOR::EditCommandStack& cameraCommandStack(RuntimeEditorLifecycleState& editorState)
    {
      return editorState.editCommands();
    }

    // F4-1/F4-2: the inspector's staged relative-transform edit is session
    // state owned by the UI thread (same lifetime model as the camera gesture
    // above). The World SceneComponent is the authority; the legacy render
    // mirror is only updated together with a successful commit.
    GL_EDITOR::PendingRelativeTransformEdit& pendingRelativeTransformEdit()
    {
      static GL_EDITOR::PendingRelativeTransformEdit pending{};
      return pending;
    }

    GL_EDITOR::RelativeTransformEditBridge relativeTransformEditBridge(
      RuntimeEditorLifecycleState& editorState
    )
    {
      return GL_EDITOR::RelativeTransformEditBridge{
        &editorState.editCommands(),
        &pendingRelativeTransformEdit()
      };
    }

    // Commits a staged inspector value into exactly one
    // SetRelativeTransformCommand. Returns false only when the stack rejected
    // the write (the authority is left untouched and the status line explains
    // the rejection).
    bool flushPendingRelativeTransformEdit(RuntimeEditorLifecycleState& editorState)
    {
      GL_EDITOR::PendingRelativeTransformEdit& pending = pendingRelativeTransformEdit();
      if (!pending.active)
      {
        return true;
      }
      const std::string fieldName(
        GL_EDITOR::relativeTransformFieldName(pending.field)
      );
      const auto serialBefore = editorState.editCommands().getOperationSerial();
      if (!GL_EDITOR::commitPendingRelativeTransformEdit(relativeTransformEditBridge(editorState)))
      {
        editorState.setEditStatus("Transform edit rejected: " + fieldName + " write failed");
        LogError("Editor transform edit rejected: " + fieldName + " write failed");
        return false;
      }
      if (editorState.editCommands().getOperationSerial() != serialBefore)
      {
        editorState.markCommandEditDirty();
        const std::size_t depth = editorState.editCommands().getDepth();
        const std::size_t revision = editorState.editCommands().getStateRevision();
        editorState.setEditStatus(
          "Transform edit recorded (" + fieldName + ", commands=" + std::to_string(depth)
          + ", revision=" + std::to_string(revision) + ")"
        );
        LogInfo(
          "Editor transform command recorded: " + fieldName
          + " commands=" + std::to_string(depth)
          + " revision=" + std::to_string(revision)
        );
      }
      return true;
    }

    // Drops a staged value without touching the authority when a document
    // replacement takes over the edit session.
    bool discardPendingRelativeTransformEdit(RuntimeEditorLifecycleState& editorState)
    {
      return GL_EDITOR::discardPendingRelativeTransformEdit(relativeTransformEditBridge(editorState));
    }

    // F4-4/F4-5: staged Light/Camera inspector edits follow the same model as
    // the staged transform edit above: the inspector only previews what was
    // typed; the World component's Light or Camera is written together with a
    // successful commit, and the document is only persisted on save.
    GL_EDITOR::PendingLightEdit& pendingLightEdit()
    {
      static GL_EDITOR::PendingLightEdit pending{};
      return pending;
    }

    GL_EDITOR::PendingCameraEdit& pendingCameraEdit()
    {
      static GL_EDITOR::PendingCameraEdit pending{};
      return pending;
    }

    GL_EDITOR::LightEditBridge lightEditBridge(RuntimeEditorLifecycleState& editorState)
    {
      return GL_EDITOR::LightEditBridge{ &editorState.editCommands(), &pendingLightEdit() };
    }

    GL_EDITOR::CameraEditBridge cameraEditBridge(RuntimeEditorLifecycleState& editorState)
    {
      return GL_EDITOR::CameraEditBridge{ &editorState.editCommands(), &pendingCameraEdit() };
    }

    // F5-6: staged multi-selection batch edit. One pending field freezes the
    // selection version, the ordered targets and every target's old value; on
    // settle it becomes exactly one batch command (one undo step) and one
    // transaction Batch record. The World is never written while typing.
    GL_EDITOR::PendingBatchEdit& pendingBatchEdit()
    {
      static GL_EDITOR::PendingBatchEdit pending{};
      return pending;
    }

    GL_EDITOR::BatchEditBridge batchEditBridge(RuntimeEditorLifecycleState& editorState)
    {
      return GL_EDITOR::BatchEditBridge{
        &editorState.editCommands(),
        &editorState.editTransactions(),
        &pendingBatchEdit()
      };
    }

    bool flushPendingBatchEdit(RuntimeEditorLifecycleState& editorState)
    {
      GL_EDITOR::PendingBatchEdit& pending = pendingBatchEdit();
      if (!pending.active)
      {
        return true;
      }
      const auto serialBefore = editorState.editCommands().getOperationSerial();
      const GL_EDITOR::BatchEditOutcome outcome = GL_EDITOR::commitPendingBatchEdit(batchEditBridge(editorState));
      if (outcome == GL_EDITOR::BatchEditOutcome::Invalid)
      {
        editorState.setEditStatus("Batch edit rejected: " + pending.error);
        return false;
      }
      if (outcome == GL_EDITOR::BatchEditOutcome::Failed)
      {
        editorState.setEditStatus("Batch edit rejected: " + pending.error);
        LogError("Editor batch edit rejected: " + pending.error);
        return false;
      }
      if (editorState.editCommands().getOperationSerial() != serialBefore)
      {
        editorState.markCommandEditDirty();
        editorState.setEditStatus(pending.lastMessage);
        LogInfo("Editor batch command recorded: " + pending.lastMessage);
      }
      return true;
    }

    void discardPendingBatchEdit(RuntimeEditorLifecycleState& editorState)
    {
      GL_EDITOR::discardPendingBatchEdit(batchEditBridge(editorState));
    }

    bool flushPendingLightEdit(RuntimeEditorLifecycleState& editorState)
    {
      GL_EDITOR::PendingLightEdit& pending = pendingLightEdit();
      if (!pending.active)
      {
        return true;
      }
      const unsigned int changedMask = GL_EDITOR::lightFieldChangeMask(pending.before, pending.pending);
      std::string fieldName("Light");
      if (changedMask != 0 && (changedMask & (changedMask - 1)) == 0)
      {
        for (std::size_t i = 0; i < GL_EDITOR::kLightFieldCount; ++i)
        {
          if (changedMask == (1u << i))
          {
            fieldName = GL_EDITOR::lightFieldName(static_cast<GL_EDITOR::LightField>(i));
            break;
          }
        }
      }
      else if (changedMask != 0)
      {
        fieldName = "Light fields";
      }
      const auto serialBefore = editorState.editCommands().getOperationSerial();
      if (!GL_EDITOR::commitPendingLightEdit(lightEditBridge(editorState)))
      {
        editorState.setEditStatus("Light edit rejected: " + fieldName + " write failed");
        LogError("Editor light edit rejected: " + fieldName + " write failed");
        return false;
      }
      if (editorState.editCommands().getOperationSerial() != serialBefore)
      {
        editorState.markCommandEditDirty();
        const std::size_t depth = editorState.editCommands().getDepth();
        const std::size_t revision = editorState.editCommands().getStateRevision();
        editorState.setEditStatus(
          "Light edit recorded (" + fieldName + ", commands=" + std::to_string(depth)
          + ", revision=" + std::to_string(revision) + ")"
        );
        LogInfo(
          "Editor light command recorded: " + fieldName
          + " commands=" + std::to_string(depth)
          + " revision=" + std::to_string(revision)
        );
      }
      return true;
    }

    bool flushPendingCameraEdit(RuntimeEditorLifecycleState& editorState)
    {
      GL_EDITOR::PendingCameraEdit& pending = pendingCameraEdit();
      if (!pending.active)
      {
        return true;
      }
      const unsigned int changedMask = GL_EDITOR::cameraFieldChangeMask(pending.before, pending.pending);
      std::string fieldName("Camera");
      if (changedMask != 0 && (changedMask & (changedMask - 1)) == 0)
      {
        for (std::size_t i = 0; i < GL_EDITOR::kCameraFieldCount; ++i)
        {
          if (changedMask == (1u << i))
          {
            fieldName = GL_EDITOR::cameraFieldName(static_cast<GL_EDITOR::CameraField>(i));
            break;
          }
        }
      }
      else if (changedMask != 0)
      {
        fieldName = "Camera fields";
      }
      const auto serialBefore = editorState.editCommands().getOperationSerial();
      if (!GL_EDITOR::commitPendingCameraEdit(cameraEditBridge(editorState)))
      {
        editorState.setEditStatus("Camera edit rejected: " + fieldName + " write failed");
        LogError("Editor camera edit rejected: " + fieldName + " write failed");
        return false;
      }
      if (editorState.editCommands().getOperationSerial() != serialBefore)
      {
        editorState.markCommandEditDirty();
        const std::size_t depth = editorState.editCommands().getDepth();
        const std::size_t revision = editorState.editCommands().getStateRevision();
        editorState.setEditStatus(
          "Camera edit recorded (" + fieldName + ", commands=" + std::to_string(depth)
          + ", revision=" + std::to_string(revision) + ")"
        );
        LogInfo(
          "Editor camera command recorded: " + fieldName
          + " commands=" + std::to_string(depth)
          + " revision=" + std::to_string(revision)
        );
      }
      return true;
    }

    // Settles every staged inspector value into one command per changed field.
    void flushPendingPropertyEdits(RuntimeEditorLifecycleState& editorState)
    {
      flushPendingRelativeTransformEdit(editorState);
      flushPendingLightEdit(editorState);
      flushPendingCameraEdit(editorState);
      flushPendingBatchEdit(editorState);
    }

    // Drops staged Light/Camera values when the document is replaced.
    void discardPendingLightAndCameraEdits(RuntimeEditorLifecycleState& editorState)
    {
      GL_EDITOR::discardPendingLightEdit(lightEditBridge(editorState));
      GL_EDITOR::discardPendingCameraEdit(cameraEditBridge(editorState));
    }

		void flushPendingCameraCommand(
			GLframework::AppRuntimeContext& context, RuntimeEditorLifecycleState& state)
		{
			auto& gesture = state.cameraGesture();
			if (!gesture.isActive()) return;
			const auto result = gesture.endGesture();
			if (!result.ok)
			{
				state.setEditStatus("Camera edit rejected: " + result.reason);
				return;
			}
			if (result.reason == "no-change") return;
			captureCameraIntoDocument(context, state.editorDocument().sceneAsset());
			state.markCommandEditDirty();
			state.setEditStatus("Camera move recorded");
		}

		void syncRuntimeCameraIntoDocument(
			GLframework::AppRuntimeContext& context, RuntimeEditorLifecycleState& state)
		{
			auto& gesture = state.cameraGesture();
			auto* control = dynamic_cast<GameCameraControl*>(context.cameraLights.cameracontrol);
			auto* camera = context.cameraLights.camera;
			const bool edited = control && control->consumeEdited();
			auto& asset = state.editorDocument().sceneAsset();
			if (!camera) return;
			if (gesture.isActive() && (ImGui::IsKeyPressed(ImGuiKey_Escape, false)
				|| !state.editorInputRouter().captureState().windowFocused))
			{
				gesture.cancelGesture();
				return;
			}
			// ISS-W04: only a bound, unparented document camera row follows the
			// viewport. Without one, browsing changes the view only: no row is
			// created, no command is recorded and ordinary saves stay clean.
			const GLengine::Serialization::SceneAssetCamera* bound =
				findBoundCameraRow(asset, context);
			if (bound == nullptr || !cameraRowDrivesViewportPose(*bound))
			{
				if (gesture.isActive()) gesture.cancelGesture();
				return;
			}
			if (!edited)
			{
				if (gesture.isActive() && ImGui::GetFrameCount() - state.lastCameraInputFrame > 2)
					flushPendingCameraCommand(context, state);
				return;
			}
			if (!gesture.isActive())
			{
				const auto started = gesture.beginGesture("Camera Position", {},
					makeCameraWriter(context, state), documentCameraPosition(asset, context));
				if (!started.ok) return;
			}
			state.lastCameraInputFrame = ImGui::GetFrameCount();
			if (!gesture.updateGesture(camera->mPosition).ok) gesture.cancelGesture();
		}

    void performUndo(
      GLframework::AppRuntimeContext& context,
      RuntimeEditorLifecycleState& editorState
    )
    {
      // A02: a session quarantined by a committed-with-warning reload blocks
      // panel edits, shortcuts and history commands alike.
      if (editorState.editorInputRouter().inputQuarantined())
      {
        editorState.setEditStatus("Edit blocked: input quarantined (" + editorState.editorInputRouter().inputQuarantineReason() + ")");
        LogInfo("Editor undo blocked: input quarantined");
        return;
      }
      flushPendingCameraCommand(context, editorState);
      flushPendingPropertyEdits(editorState);
      GL_EDITOR::EditCommandStack& stack = cameraCommandStack(editorState);
			if (!stack.canUndo())
			{
				editorState.setEditStatus("Undo failed: nothing to undo");
				LogInfo("Editor undo: nothing to undo");
				return;
			}

			const std::size_t depthBefore = stack.getDepth();
			if (!stack.undo())
			{
				editorState.setEditStatus("Undo failed: command refused the rollback");
				LogError("Editor undo failed: command refused the rollback");
				return;
			}

			if (auto* world = context.engineAttachments.engineWorld)
			{
				GL_EDITOR::pruneMissingEditorSelection(editorState.selection(), *world);
			}
			editorState.reconcileDirtyAfterCommandStackChange();
			editorState.setEditStatus(
				"Undo ok (commands " + std::to_string(depthBefore) + " -> "
				+ std::to_string(stack.getDepth()) + ")"
			);
			LogInfo(
				"Editor undo ok: commands " + std::to_string(depthBefore) + " -> "
				+ std::to_string(stack.getDepth())
			);
		}

    void performRedo(
      GLframework::AppRuntimeContext& context,
      RuntimeEditorLifecycleState& editorState
    )
    {
      if (editorState.editorInputRouter().inputQuarantined())
      {
        editorState.setEditStatus("Edit blocked: input quarantined (" + editorState.editorInputRouter().inputQuarantineReason() + ")");
        LogInfo("Editor redo blocked: input quarantined");
        return;
      }
      flushPendingCameraCommand(context, editorState);
      flushPendingPropertyEdits(editorState);
      GL_EDITOR::EditCommandStack& stack = cameraCommandStack(editorState);
			if (!stack.canRedo())
			{
				editorState.setEditStatus("Redo failed: nothing to redo");
				LogInfo("Editor redo: nothing to redo");
				return;
			}

			const std::size_t depthBefore = stack.getDepth();
			if (!stack.redo())
			{
				editorState.setEditStatus("Redo failed: command could not be re-applied");
				LogError("Editor redo failed: command could not be re-applied");
				return;
			}

			if (auto* world = context.engineAttachments.engineWorld)
			{
				GL_EDITOR::pruneMissingEditorSelection(editorState.selection(), *world);
			}
			editorState.reconcileDirtyAfterCommandStackChange();
			editorState.setEditStatus(
				"Redo ok (commands " + std::to_string(depthBefore) + " -> "
				+ std::to_string(stack.getDepth()) + ")"
			);
			LogInfo(
				"Editor redo ok: commands " + std::to_string(depthBefore) + " -> "
				+ std::to_string(stack.getDepth())
			);
		}

		// Ctrl+Z / Ctrl+Y (or Ctrl+Shift+Z) must not reach the scene while an
		// InputText owns the keyboard or a modal popup is waiting for input.
		bool editorWantsTextKeyboard()
		{
			const ImGuiIO& io = ImGui::GetIO();
			if (io.WantTextInput)
			{
				return true;
			}
			return ImGui::IsPopupOpen(
				"",
				ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel
			);
		}

		void handleEditShortcuts(
			GLframework::AppRuntimeContext& context,
			RuntimeEditorLifecycleState& editorState
		)
		{
			if (editorWantsTextKeyboard())
			{
				return;
			}
			if (editorState.editorInputRouter().inputQuarantined())
			{
				return;
			}

			const ImGuiIO& io = ImGui::GetIO();
			if (!io.KeyCtrl || io.KeyAlt)
			{
				return;
			}

			if (!io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_Z, false))
			{
				performUndo(context, editorState);
			}
			else if (ImGui::IsKeyPressed(ImGuiKey_Y, false)
				|| (io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_Z, false)))
			{
				performRedo(context, editorState);
			}
		}

		// Drawn inside the File menu's main menu bar (the bar window is reused so
		// the Edit items continue right after File instead of overlapping it).
		void drawEditMenu(
			GLframework::AppRuntimeContext& context,
			RuntimeEditorLifecycleState& editorState, bool& resetLayout
		)
		{
      GL_EDITOR::EditCommandStack& stack = cameraCommandStack(editorState);
      const bool quarantined = editorState.editorInputRouter().inputQuarantined();
      static bool editMenuWasOpen = false;
      if (ImGui::BeginMenu("Edit"))
      {
        // Opening the menu settles any value still staged in an inspector
        // field, so Undo/Redo always operate on a complete command history.
        flushPendingPropertyEdits(editorState);
        if (!editMenuWasOpen)
				{
					LogInfo(
						"Editor Edit menu opened: commands=" + std::to_string(stack.getDepth())
						+ " redo=" + std::to_string(stack.getRedoDepth())
					);
				}
				editMenuWasOpen = true;
				if (ImGui::MenuItem("Undo", "Ctrl+Z", false, stack.canUndo() && !quarantined))
				{
					performUndo(context, editorState);
				}
				if (ImGui::MenuItem("Redo", "Ctrl+Y", false, stack.canRedo() && !quarantined))
				{
					performRedo(context, editorState);
				}
				if (ImGui::MenuItem("Box select", "Shift+Drag", false, !quarantined))
				{
					editorState.editorInputRouter().armNextBox();
					editorState.setEditStatus("Drag a selection box in the viewport");
				}
				if (ImGui::MenuItem("Reset Panel Layout")) resetLayout = true;
				ImGui::Separator();
				ImGui::TextDisabled(
					"commands=%llu redo=%llu revision=%llu",
					static_cast<unsigned long long>(stack.getDepth()),
					static_cast<unsigned long long>(stack.getRedoDepth()),
					static_cast<unsigned long long>(stack.getStateRevision())
				);
				ImGui::EndMenu();
			}
			else
			{
				editMenuWasOpen = false;
			}

			if (!editorState.editStatus().empty())
			{
				ImGui::TextDisabled("  %s", editorState.editStatus().c_str());
			}
		}
	}

	GL_EDITOR::DebugControllerContext RuntimeEditorPanelCoordinator::makeDebugControllerContext(
		GLframework::AppRuntimeContext& context,
		RuntimeEditorLifecycleState& editorState,
		float* orbitAngle
	)
	{
		GL_EDITOR::DebugControllerContext editorContext{};
		editorContext.directionalLight = &context.cameraLights.dirLight;
		editorContext.ambientLight = &context.cameraLights.ambientLight;
		editorContext.spotLight = &context.cameraLights.spotLight;
		editorContext.pointLights = &context.cameraLights.pointLights;
		editorContext.framePipelineProfile = &context.profiles.framePipelineProfile();
		editorContext.framePipelineProfilePath = &context.profiles.framePipelineProfilePath;
		editorContext.rendererFramePassProfilePath = &context.profiles.rendererFramePassProfilePath;
		editorContext.postProcessSettings = &context.profiles.postProcessSettings();
		editorContext.postProcessSettingsPath = &context.profiles.postProcessSettingsPath;
		editorContext.rendererSubsystem = context.engineAttachments.rendererSubsystem;
		editorContext.environmentProfile = &context.profiles.environmentProfile();
		editorContext.environmentProfilePath = &context.profiles.environmentProfilePath;
		editorContext.pbrPreviewProfile = &context.profiles.pbrPreviewProfile();
		editorContext.pbrPreviewProfilePath = &context.profiles.pbrPreviewProfilePath;
		editorContext.pbrExperimentProfilePath = &context.profiles.pbrExperimentProfilePath;
		editorContext.lightRigProfile = &context.profiles.pbrLightRigProfile();
		editorContext.cameraRigProfile = &context.profiles.pbrCameraRigProfile();
		editorContext.mainCamera = context.cameraLights.camera;
		editorContext.orbitAngle = orbitAngle;
		editorContext.engine = context.engineAttachments.engine;
		editorContext.engineWorld = context.engineAttachments.engineWorld;
		editorContext.assetSubsystem = context.engineAttachments.assetSubsystem;
		editorContext.editorUiModuleProfile = &context.profiles.editorUiModuleProfile();
		editorContext.editorUiModuleProfilePath = &context.profiles.editorUiModuleProfilePath;
		editorContext.requestEditorUiModuleProfileApply = [&editorState](const GL_EDITOR::EditorUiModuleProfile& profile)
		{
			return editorState.requestEditorUiModuleReconfiguration(profile);
		};
		editorContext.editorUiModules = &editorState.editorUiModules();
		editorContext.editorUiModulePolicyDiagnostics = &editorState.editorUiModulePolicyDiagnostics();
		RuntimeEditorRenderResourceAdapter::applyDebugControllerResources(context.renderResources, editorContext);
		return editorContext;
	}

	GL_EDITOR::EditorPanelContext RuntimeEditorPanelCoordinator::makeEditorPanelContext(
		GLframework::AppRuntimeContext& context,
		GL_EDITOR::EditTransactionLog& editTransactions,
		const GL_EDITOR::EditorUiModuleRegistries& editorUiModules
	)
	{
		GL_EDITOR::EditorPanelContext editorContext{};
		RuntimeEditorRenderResourceAdapter::applyEditorPanelResources(context.renderResources, editorContext);
		editorContext.directionalLight = context.cameraLights.dirLight;
		editorContext.spotLight = context.cameraLights.spotLight;
		editorContext.pointLights = &context.cameraLights.pointLights;
		editorContext.mainCamera = context.cameraLights.camera;
		editorContext.engineWorld = context.engineAttachments.engineWorld;
		editorContext.assetRegistry = context.engineAttachments.assetSubsystem ? &context.engineAttachments.assetSubsystem->getRegistry() : nullptr;
		editorContext.engineWorldEditable = context.engineAttachments.engineWorldEditable;
		editorContext.editTransactions = &editTransactions;
		editorContext.editorUiModules = &editorUiModules;
		return editorContext;
	}

	void RuntimeEditorPanelCoordinator::drawPanels(
		GLframework::AppRuntimeContext& context,
		RuntimeEditorLifecycleState& editorState,
		float* orbitAngle
	)
	{
		GL_EDITOR::setSelectionGeneration(editorState.selection(), GL_EDITOR::sharedDocumentGeneration());
		const bool solar = RuntimeSolarSystemVerification::isActive();
		if (!solar)
		{
			handleEditShortcuts(context, editorState);
			syncRuntimeCameraIntoDocument(context, editorState);
		}

		using Asset = GLengine::Serialization::SceneAsset;
		auto& document = editorState.editorDocument();
		// A01 / ISS-W07: the committed World of this editor session is the
		// export baseline even when the per-frame runtime hooks below are not
		// bound (autosave/save outside the menu, or hooks released explicitly).
		// The provider is registered as long as this session drives an editable
		// World; EditorDocument::replace() clears it when a new document session
		// starts and the next frame registers it again for the new session.
		// A missing World fails the export closed instead of writing stale rows.
		const auto sessionPreview = [&editorState]()
		{
			if (RuntimeSolarSystemVerification::isActive()) return false;
			return editorState.cameraGesture().isActive() || editorState.editorGizmo().active()
				|| pendingRelativeTransformEdit().active || pendingLightEdit().active
				|| pendingCameraEdit().active || pendingBatchEdit().active;
		};
		const auto sessionCommittedState = [&context](Asset& candidate, std::string* stateError)
		{
			auto* world = context.engineAttachments.engineWorld;
			if (world == nullptr || !context.engineAttachments.engineWorldEditable)
			{
				if (stateError) *stateError = "the editable World of this session is no longer available";
				return false;
			}
			if (!GL_EDITOR::projectWorldTransformsForExport(*world, candidate, stateError)) return false;
			const auto fields = GL_EDITOR::captureLightAndCameraFieldsIntoDocument(*world, candidate);
			if (fields.camerasSynced == 0)
			{
				captureCameraIntoDocument(context, candidate);
			}
			return true;
		};
		if (solar)
		{
			// A VFX outcome/drag preview keeps the document guarded: save,
			// replace and F5 refuse until the preview is exited (docs/09 §C).
			document.setCommittedStateProvider(
				RuntimeSolarSystemVerification::captureSceneState,
				[]() { return GL_RUNTIME::VfxPreview::instance().previewing(); });
		}
		else if (context.engineAttachments.engineWorld != nullptr && context.engineAttachments.engineWorldEditable)
		{
			document.setCommittedStateProvider(sessionCommittedState, sessionPreview);
		}
		else
		{
			// No editable committed World to project from: fail closed instead of
			// letting an old provider or the stale saved rows stand in for it.
			document.invalidateCommittedStateProvider();
		}
		document.setRuntimeHooks(
			{}, // The session provider handles projection and can reject an incomplete export.
			[&context, &editorState, &document](Asset& candidate, std::string* error)
			{
				if (editorState.editorGizmo().active() || editorState.cameraGesture().isActive())
				{
					if (error) *error = "Finish or cancel the current drag first";
					return false;
				}
				// A02: the production adoption path also stamps the live editor
				// session (document generation + both edit histories) and binds the
				// selection generation to the new generation before endPlay/beginPlay.
				GL_RUNTIME::EditorSessionHistorySource session{};
				session.commands = document.commands();
				session.transactions = document.transactions();
				session.selection = &editorState.selection();
				// Reject malformed recipes before the World transaction exchanges the session.
				if (candidate.hasSolarGenerator
					&& !RuntimeSolarSystemVerification::validateSceneState(candidate, context, error)) return false;
				if (candidate.hasSolarGenerator)
				{
					// VFX settings must decode before the World transaction is touched:
					// a bad ejection group (wrong type / range) rejects the open and
					// keeps the old scene, generation and effect (docs/09 §B.2/§C).
					const GL_VFX::Result<GL_SOLAR::EjectionSettings> ejectionCheck =
						GL_SOLAR::decodeEjection(candidate.settings);
					if (!ejectionCheck)
					{
						if (error) *error = ejectionCheck.error.toString();
						return false;
					}
				}
				// The candidate is valid: leave any VFX preview before the old
				// generation is replaced, so a preview can never leak into the
				// adopted scene. A failed reload keeps the old official effect.
				if (RuntimeSolarSystemVerification::isActive())
				{
					GL_RUNTIME::VfxPreview::instance().shutdown();
				}
				const auto reload = GL_RUNTIME::reloadEditorSceneFromDocument(context, candidate, session, true);
				if (!reload.ok)
				{
					if (error) *error = reload.error;
					LogError("Editor scene reload failed: " + reload.error);
					return false;
				}
				if (candidate.hasSolarGenerator)
				{
					std::string solarApplyError;
					if (!RuntimeSolarSystemVerification::applySceneState(candidate, context, &solarApplyError))
					{
						LogError("Editor scene reload: solar scene apply failed: " + solarApplyError);
						if (error != nullptr)
						{
							*error = solarApplyError;
						}
						return false;
					}
					document.setCommittedStateProvider(
						RuntimeSolarSystemVerification::captureSceneState,
						[]() { return GL_RUNTIME::VfxPreview::instance().previewing(); });
				}
				else if (RuntimeSolarSystemVerification::isActive())
				{
					RuntimeSolarSystemVerification::deactivate();
				}
				GL_EDITOR::setSelectionGeneration(editorState.selection(), reload.generation);
				editorState.editorInputRouter().setDocumentGeneration(reload.generation);
				if (reload.committedWithWarning)
				{
					// W6: the new document is live but the commit had a
					// post-commit warning (projection apply / hook failure).
					// Quarantine input until the next clean commit so edits
					// cannot stack on an uncertain session.
					editorState.editorInputRouter().setInputQuarantined(reload.quarantineRequired, reload.warning);
					// A02: the quarantine also blocks saves and panel edits.
					document.setSaveQuarantined(reload.quarantineRequired, reload.warning);
					editorState.setEditStatus("Reload committed with warnings: " + reload.warning
						+ (reload.quarantineRequired ? " (input quarantined)" : ""));
					LogError("Editor scene reload committed with warnings: " + reload.warning);
				}
				else
				{
					editorState.editorInputRouter().clearInputQuarantine();
					document.setSaveQuarantined(false);
				}
				return true;
			},
			sessionPreview,
			[&context](const Asset& saved)
			{
				// Inspector camera/light edits become visible only after the file
				// commit; the saved candidate's camera binding and light rows decide
				// what the runtime viewport and light rig use from now on.
				if (saved.hasSolarGenerator) return;
				applyDocumentCamera(saved, context);
				applyDocumentLights(saved, context);
			});

		bool resetLayout = false;
		GL_EDITOR::drawEditorFileMenu(
			document,
			editorState.editorRecentFiles(),
			&editorState.editorAutosave(),
			[&context, &editorState](GL_EDITOR::EditorDocument&)
			{
				if (RuntimeSolarSystemVerification::isActive()) return;
				flushPendingCameraCommand(context, editorState);
				flushPendingPropertyEdits(editorState);
			},
			[&editorState](GL_EDITOR::EditorDocument&)
			{
				discardPendingRelativeTransformEdit(editorState);
				discardPendingLightAndCameraEdits(editorState);
				discardPendingBatchEdit(editorState);
				// W6: a committed-with-warning session keeps its warning in the
				// status line; the generic "replaced" text must not hide it.
				if (!editorState.editorInputRouter().inputQuarantined())
				{
					editorState.setEditStatus("Document replaced: history cleared");
				}
			},
			[&editorState]()
			{
				return editorState.consumeCloseRequest();
			},
			[&editorState]()
			{
				if (auto* window = static_cast<GLFWwindow*>(editorState.closeWindow()))
				{
					glfwSetWindowShouldClose(window, GLFW_TRUE);
				}
			},
			[&context, &editorState, &resetLayout]()
			{
				if (!RuntimeSolarSystemVerification::isActive()) drawEditMenu(context, editorState, resetLayout);
			}
		);
		// Hooks borrow this frame's runtime context only.
		document.setRuntimeHooks({}, {}, {});
		if (RuntimeSolarSystemVerification::isActive()) return;
		// Keep the viewport clear on first run. Existing ImGui layouts win.
		const ImVec2 display = ImGui::GetIO().DisplaySize;
		const auto place = [resetLayout](float x, float y, float width, float height)
		{
			const auto when = resetLayout ? ImGuiCond_Always : ImGuiCond_FirstUseEver;
			ImGui::SetNextWindowPos(ImVec2(x, y), when);
			ImGui::SetNextWindowSize(ImVec2(width, height), when);
			if (resetLayout) ImGui::SetNextWindowCollapsed(false);
		};
		const float left = std::min(330.f, display.x * 0.26f);
		const float right = std::min(430.f, display.x * 0.33f);
		place(10, display.y * 0.78f, left, display.y * 0.22f - 10);
		GL_EDITOR::drawDebugControllerPanel(makeDebugControllerContext(context, editorState, orbitAngle));
    auto editorContext = makeEditorPanelContext(
      context,
      editorState.editTransactions(),
      editorState.editorUiModules()
    );
    editorContext.editCommands = &editorState.editCommands();
    editorContext.pendingTransformEdit = &pendingRelativeTransformEdit();
    editorContext.pendingLightEdit = &pendingLightEdit();
    editorContext.pendingCameraEdit = &pendingCameraEdit();
    editorContext.pendingBatchEdit = &pendingBatchEdit();
    // F6-3: structure actions report through the same status line and dirty
    // flag as the other editor commands.
    editorContext.setEditStatus = [&editorState](const std::string& status)
    {
      editorState.setEditStatus(status);
    };
    editorContext.markEditDirty = [&editorState]()
    {
      editorState.markCommandEditDirty();
    };
		auto& selection = editorState.selection();
		RuntimeEditorRenderResourceAdapter::ensureDefaultSelection(context.renderResources, selection);
		// A02: panels go read-only while the session is quarantined.
		const bool panelsQuarantined = editorState.editorInputRouter().inputQuarantined();
		if (panelsQuarantined)
		{
			ImGui::BeginDisabled(true);
		}
		place(10, 29, left, display.y * 0.56f - 39);
		GL_EDITOR::drawHierarchyPanel(editorContext, selection);
		place(10, display.y * 0.56f, left, display.y * 0.22f - 10);
		GL_EDITOR::drawAssetBrowserPanel(editorContext, selection);
		place(display.x - right - 10, 29, right, display.y - 39);
		GL_EDITOR::drawSelectionInspectorPanel(editorContext, selection);
		if (panelsQuarantined)
		{
			ImGui::EndDisabled();
		}

    // Prompt-style inspector fields commit when editing settles: Enter or
    // focus loss makes ImGui report no active item, then the staged value
    // becomes exactly one SetRelativeTransformCommand. Escape discards it.
    GL_EDITOR::PendingRelativeTransformEdit& pendingTransform = pendingRelativeTransformEdit();
    if (pendingTransform.active)
    {
      if (ImGui::IsKeyPressed(ImGuiKey_Escape, false))
      {
        discardPendingRelativeTransformEdit(editorState);
        editorState.setEditStatus("Transform edit discarded");
      }
      else if (!ImGui::IsAnyItemActive())
      {
        flushPendingRelativeTransformEdit(editorState);
      }
    }
    GL_EDITOR::PendingLightEdit& pendingLight = pendingLightEdit();
    if (pendingLight.active)
    {
      if (ImGui::IsKeyPressed(ImGuiKey_Escape, false))
      {
        GL_EDITOR::discardPendingLightEdit(lightEditBridge(editorState));
        editorState.setEditStatus("Light edit discarded");
      }
      else if (!ImGui::IsAnyItemActive())
      {
        flushPendingLightEdit(editorState);
      }
    }
    GL_EDITOR::PendingCameraEdit& pendingCamera = pendingCameraEdit();
    if (pendingCamera.active)
    {
      if (ImGui::IsKeyPressed(ImGuiKey_Escape, false))
      {
        GL_EDITOR::discardPendingCameraEdit(cameraEditBridge(editorState));
        editorState.setEditStatus("Camera edit discarded");
      }
      else if (!ImGui::IsAnyItemActive())
      {
        flushPendingCameraEdit(editorState);
      }
    }
    // F5-6: a pending batch edit belongs to the selection it was started on.
    // Selection changes are resolved after the panels ran: a valid changed
    // pending edit commits its frozen targets first and the new selection
    // stands; an unchanged one is dropped; an invalid or failed one restores
    // the frozen selection and keeps the error so the user can correct it.
    // Escape cancels the input without writing and keeps the frozen selection.
    GL_EDITOR::PendingBatchEdit& pendingBatch = pendingBatchEdit();
    if (pendingBatch.active && pendingBatch.selectionVersion != selection.selectionVersion)
    {
      const GL_EDITOR::BatchEditOutcome settleOutcome = GL_EDITOR::handleBatchSelectionChange(
        batchEditBridge(editorState),
        selection,
        editorContext.engineWorld,
        editorContext.engineWorldEditable
      );
      if (settleOutcome == GL_EDITOR::BatchEditOutcome::Committed)
      {
        editorState.markCommandEditDirty();
        editorState.setEditStatus(pendingBatch.lastMessage);
        LogInfo("Editor batch command recorded: " + pendingBatch.lastMessage);
      }
      else if (settleOutcome == GL_EDITOR::BatchEditOutcome::Failed || settleOutcome == GL_EDITOR::BatchEditOutcome::Invalid)
      {
        editorState.setEditStatus("Batch edit rejected: " + pendingBatch.error);
        if (settleOutcome == GL_EDITOR::BatchEditOutcome::Failed)
        {
          LogError("Editor batch edit rejected: " + pendingBatch.error);
        }
      }
    }
    if (pendingBatch.active)
    {
      if (ImGui::IsKeyPressed(ImGuiKey_Escape, false))
      {
        const GL_EDITOR::BatchFrozenSelection frozen = pendingBatch.frozenSelection;
        if (GL_EDITOR::discardPendingBatchEdit(batchEditBridge(editorState)))
        {
          GL_EDITOR::restoreBatchFrozenSelection(selection, frozen);
          editorState.setEditStatus("Batch edit discarded");
          LogInfo("Editor batch edit discarded");
        }
      }
      else if (!ImGui::IsAnyItemActive())
      {
        flushPendingBatchEdit(editorState);
      }
    }
  }
}
