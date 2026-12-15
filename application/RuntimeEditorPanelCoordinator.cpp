#include "RuntimeEditorPanelCoordinator.h"

#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "AppRuntimeContext.h"
#include "RuntimeEditorLifecycleState.h"
#include "RuntimeEditorRenderResourceAdapter.h"
#include "RuntimeSceneDocumentReload.h"
#include "../engine/AssetSubsystem.h"
#include "../tools/editor/DebugControllerContext.h"
#include "../tools/editor/DebugControllerPanel.h"
#include "../tools/editor/EditCommand.h"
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
		constexpr float kCameraEpsilon = 1.0e-4f;

		// One camera drag delivers one edit per frame. The gesture state below
		// coalesces the whole drag into a single command: the frame counter never
		// leaves the UI thread, and a gesture is flushed once input has been idle
		// for a couple of frames (or immediately before undo/redo/save).
		struct PendingCameraGesture
		{
			bool active{ false };
			// A fresh document has no camera baseline to diff against; the edit is
			// recorded even when the camera ends where it started, so the first
			// edit still reaches the undo log and the dirty marker.
			bool forceRecord{ false };
			glm::vec3 beforeValue{ 0.0f };
			std::uint64_t lastEditFrame{ 0 };
		};

		PendingCameraGesture& pendingCameraGesture()
		{
			static PendingCameraGesture gesture{};
			return gesture;
		}

		std::uint64_t& cameraFrameCounter()
		{
			static std::uint64_t counter = 0;
			return counter;
		}

		glm::vec3 documentCameraPosition(const GLengine::Serialization::SceneAsset& asset)
		{
			if (asset.cameras.empty())
			{
				return glm::vec3{ 0.0f };
			}

			const GLengine::Serialization::SceneAssetCamera& camera = asset.cameras.front();
			return glm::vec3{ camera.position.x, camera.position.y, camera.position.z };
		}

		bool cameraPositionDiffers(const glm::vec3& lhs, const glm::vec3& rhs)
		{
			return std::fabs(lhs.x - rhs.x) > kCameraEpsilon
				|| std::fabs(lhs.y - rhs.y) > kCameraEpsilon
				|| std::fabs(lhs.z - rhs.z) > kCameraEpsilon;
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
				if (!asset.cameras.empty())
				{
					asset.cameras.front().position = GLengine::Vector3{ value.x, value.y, value.z };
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
      const std::size_t depthBefore = editorState.editCommands().getDepth();
      if (!GL_EDITOR::commitPendingRelativeTransformEdit(relativeTransformEditBridge(editorState)))
      {
        editorState.setEditStatus("Transform edit rejected: " + fieldName + " write failed");
        LogError("Editor transform edit rejected: " + fieldName + " write failed");
        return false;
      }
      if (editorState.editCommands().getDepth() != depthBefore)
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
      const std::size_t depthBefore = editorState.editCommands().getDepth();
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
      if (editorState.editCommands().getDepth() != depthBefore)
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
      const std::size_t depthBefore = editorState.editCommands().getDepth();
      if (!GL_EDITOR::commitPendingLightEdit(lightEditBridge(editorState)))
      {
        editorState.setEditStatus("Light edit rejected: " + fieldName + " write failed");
        LogError("Editor light edit rejected: " + fieldName + " write failed");
        return false;
      }
      if (editorState.editCommands().getDepth() != depthBefore)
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
      const std::size_t depthBefore = editorState.editCommands().getDepth();
      if (!GL_EDITOR::commitPendingCameraEdit(cameraEditBridge(editorState)))
      {
        editorState.setEditStatus("Camera edit rejected: " + fieldName + " write failed");
        LogError("Editor camera edit rejected: " + fieldName + " write failed");
        return false;
      }
      if (editorState.editCommands().getDepth() != depthBefore)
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
			GLframework::AppRuntimeContext& context,
			RuntimeEditorLifecycleState& editorState
		)
		{
			PendingCameraGesture& pending = pendingCameraGesture();
			if (!pending.active)
			{
				return;
			}
			pending.active = false;

			glm::vec3 afterValue = pending.beforeValue;
			if (auto* camera = context.cameraLights.camera)
			{
				afterValue = camera->mPosition;
			}
			if (!pending.forceRecord && !cameraPositionDiffers(pending.beforeValue, afterValue))
			{
				return;
			}

			GL_EDITOR::EditCommandStack& stack = cameraCommandStack(editorState);
			auto command = std::make_unique<GL_EDITOR::SetVec3Command>(
				"Camera Position",
				// The camera has no SceneComponent target: the writer resolves the
				// live camera and document slot, so the resolver stays empty (the
				// command only fails when the writer itself cannot apply).
				GL_EDITOR::SetVec3Command::Resolver{},
				makeCameraWriter(context, editorState),
				pending.beforeValue,
				afterValue
			);
			const GL_EDITOR::CommandApplyResult result = stack.push(std::move(command));
			if (!result.ok)
			{
				editorState.setEditStatus("Camera edit rejected: " + result.reason);
				LogError("Editor camera edit rejected: " + result.reason);
				return;
			}

			editorState.markCommandEditDirty();
			editorState.setEditStatus(
				"Camera move recorded (commands=" + std::to_string(stack.getDepth())
				+ ", revision=" + std::to_string(static_cast<unsigned long long>(stack.getStateRevision())) + ")"
			);
			LogInfo(
				"Editor camera command recorded: commands="
				+ std::to_string(stack.getDepth())
			);
		}

		void syncRuntimeCameraIntoDocument(
			GLframework::AppRuntimeContext& context,
			RuntimeEditorLifecycleState& editorState
		)
		{
			PendingCameraGesture& pending = pendingCameraGesture();
			const std::uint64_t frame = ++cameraFrameCounter();

			// Only input-driven camera changes count as edits; the camera also
			// drifts on framebuffer/aspect updates during startup, and those must
			// not mark a freshly opened document dirty.
			auto* gameControl = dynamic_cast<GameCameraControl*>(context.cameraLights.cameracontrol);
			const bool editedByInput = (gameControl != nullptr) && gameControl->consumeEdited();

			if (!editedByInput)
			{
				if (pending.active && frame - pending.lastEditFrame > 2u)
				{
					flushPendingCameraCommand(context, editorState);
				}
				return;
			}

			GLengine::Serialization::SceneAssetCamera probe{};
			if (!GL_RUNTIME::describeRuntimeCamera(context, probe))
			{
				return;
			}

			GL_EDITOR::EditorDocument& document = editorState.editorDocument();
			GLengine::Serialization::SceneAsset& asset = document.sceneAsset();
			const bool hadCamera = !asset.cameras.empty();
			if (!hadCamera)
			{
				// A new document has no camera section yet; mirror the runtime
				// camera so the gesture has a baseline and the first edit is not
				// reported as "no change".
				GL_RUNTIME::captureCameraIntoDocument(context, asset);
			}

			if (!pending.active)
			{
				pending.active = true;
				pending.forceRecord = !hadCamera;
				pending.beforeValue = documentCameraPosition(asset);
			}
			pending.lastEditFrame = frame;

			GL_RUNTIME::captureCameraIntoDocument(context, asset);
		}

    void performUndo(
      GLframework::AppRuntimeContext& context,
      RuntimeEditorLifecycleState& editorState
    )
    {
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
			RuntimeEditorLifecycleState& editorState
		)
		{
      GL_EDITOR::EditCommandStack& stack = cameraCommandStack(editorState);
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
				if (ImGui::MenuItem("Undo", "Ctrl+Z", false, stack.canUndo()))
				{
					performUndo(context, editorState);
				}
				if (ImGui::MenuItem("Redo", "Ctrl+Y", false, stack.canRedo()))
				{
					performRedo(context, editorState);
				}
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
		handleEditShortcuts(context, editorState);
		syncRuntimeCameraIntoDocument(context, editorState);

		GL_EDITOR::drawEditorFileMenu(
			editorState.editorDocument(),
			editorState.editorRecentFiles(),
			&editorState.editorAutosave(),
			[&context, &editorState](GL_EDITOR::EditorDocument& document)
			{
        // Saving: commit the open camera gesture, then move the command
        // stack's clean point together with the document's save point.
        flushPendingCameraCommand(context, editorState);
        flushPendingPropertyEdits(editorState);
        if (context.engineAttachments.engineWorld)
        {
          // F4-2 save-time writeback: World components are authoritative and
          // the document asset is their persisted projection.
          GL_EDITOR::captureWorldTransformsIntoDocument(
            *context.engineAttachments.engineWorld,
            document.sceneAsset()
          );
          // F4-4/F4-5 save-time writeback for Light / Camera fields: the
          // inspector edits World components (Light / Camera objects), the
          // document camera section is their persisted projection, and the
          // runtime camera then follows the document (single direction).
          const GL_EDITOR::WorldPropertyWriteBackStats propertyWriteBack =
            GL_EDITOR::captureLightAndCameraFieldsIntoDocument(
              *context.engineAttachments.engineWorld,
              document.sceneAsset()
            );
          if (propertyWriteBack.camerasSynced > 0)
          {
            // F4-5: runtime camera is not an independent authority. Edits made
            // on the World CameraComponent were captured into the document
            // above; the runtime camera follows that document instead of
            // overwriting it with the stale runtime camera.
            GL_RUNTIME::applyDocumentCamera(document.sceneAsset(), context);
          }
          else
          {
            // Legacy documents without a World CameraComponent keep the
            // previous runtime-camera capture behavior on save.
            GL_RUNTIME::captureCameraIntoDocument(context, document.sceneAsset());
          }
        }
        else
        {
          GL_RUNTIME::captureCameraIntoDocument(context, document.sceneAsset());
        }
        cameraCommandStack(editorState).markSaved();
			},
			[&context, &editorState](GL_EDITOR::EditorDocument& document)
			{
				const GL_RUNTIME::SceneDocumentReloadStats reload =
					GL_RUNTIME::reloadSceneFromDocument(context, document.sceneAsset(), true);
				if (!reload.ok)
				{
					LogError("Editor scene reload failed: " + reload.error);
					return;
				}
				// New/Open/reload replaced the document: the previous camera undo
				// history no longer describes the live viewport, so drop both the
        // pending gesture and the command history.
        pendingCameraGesture() = PendingCameraGesture{};
        discardPendingRelativeTransformEdit(editorState);
        discardPendingLightAndCameraEdits(editorState);
        discardPendingBatchEdit(editorState);
        cameraCommandStack(editorState).clear();
				editorState.setEditStatus("Document replaced: camera undo history cleared");
				LogInfo("Editor document replaced: camera undo history cleared");
				// reloadSceneFromDocument restores the document camera (or the
				// default overview camera when the document has none). Mirror that
				// final camera back into the document so the per-frame camera edit
				// detector does not report the load itself as an unsaved edit.
				GL_RUNTIME::captureCameraIntoDocument(context, document.sceneAsset());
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
			[&context, &editorState]()
			{
				drawEditMenu(context, editorState);
			}
		);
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
    GL_EDITOR::drawHierarchyPanel(editorContext, selection);
    GL_EDITOR::drawAssetBrowserPanel(editorContext, selection);
    GL_EDITOR::drawSelectionInspectorPanel(editorContext, selection);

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
