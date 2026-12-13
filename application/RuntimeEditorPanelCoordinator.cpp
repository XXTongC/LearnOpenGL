#include "RuntimeEditorPanelCoordinator.h"

#include <functional>

#include "AppRuntimeContext.h"
#include "RuntimeEditorLifecycleState.h"
#include "RuntimeEditorRenderResourceAdapter.h"
#include "RuntimeSceneDocumentReload.h"
#include "../engine/AssetSubsystem.h"
#include "../tools/editor/DebugControllerContext.h"
#include "../tools/editor/DebugControllerPanel.h"
#include "../tools/editor/EditorPanelContext.h"
#include "../tools/editor/EditorPanelFacades.h"
#include "../tools/editor/EditorFileMenu.h"
#include "../tools/editor/EditorDocument.h"
#include "../camera/gamecameracontrol.h"
#include "../tools/Logger/LogManager.h"

#include "../third_party/GLFW/glfw3.h"

#include <cmath>

namespace GL_RUNTIME
{
	namespace
	{
		bool cameraFieldsDiffer(
			const GLengine::Serialization::SceneAssetCamera& a,
			const GLengine::Serialization::SceneAssetCamera& b
		)
		{
			constexpr float kEpsilon = 1.0e-4f;
			return std::fabs(a.position.x - b.position.x) > kEpsilon
				|| std::fabs(a.position.y - b.position.y) > kEpsilon
				|| std::fabs(a.position.z - b.position.z) > kEpsilon
				|| std::fabs(a.up.x - b.up.x) > kEpsilon
				|| std::fabs(a.up.y - b.up.y) > kEpsilon
				|| std::fabs(a.up.z - b.up.z) > kEpsilon
				|| std::fabs(a.right.x - b.right.x) > kEpsilon
				|| std::fabs(a.right.y - b.right.y) > kEpsilon
				|| std::fabs(a.right.z - b.right.z) > kEpsilon
				|| std::fabs(a.fov - b.fov) > kEpsilon
				|| std::fabs(a.nearClip - b.nearClip) > kEpsilon
				|| std::fabs(a.farClip - b.farClip) > kEpsilon;
		}

		// The camera section belongs to the document, so a viewport camera change
		// is a document edit: record one transaction (dirty marker + undo depth)
		// and refresh the document camera so Save writes the current view.
		void syncRuntimeCameraIntoDocument(
			GLframework::AppRuntimeContext& context,
			RuntimeEditorLifecycleState& editorState
		)
		{
			// Only input-driven camera changes count as edits; the camera also
			// drifts on framebuffer/aspect updates during startup, and those must
			// not mark a freshly opened document dirty.
			auto* gameControl = dynamic_cast<GameCameraControl*>(context.cameraLights.cameracontrol);
			const bool editedByInput = (gameControl != nullptr) && gameControl->consumeEdited();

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
				// camera so the first real edit has a baseline to diff against.
				GL_RUNTIME::captureCameraIntoDocument(context, asset);
			}

			if (!editedByInput)
			{
				return;
			}
			if (!hadCamera)
			{
				// First edit right after New: there is no previous camera to
				// diff against, but the edit still has to reach the undo log so
				// the dirty marker becomes visible.
				editorState.editTransactions().recordVec3(
					"Main Camera", "PerspectiveCamera", 0,
					reinterpret_cast<std::uintptr_t>(context.cameraLights.camera),
					nullptr, "camera.position",
					glm::vec3(probe.position.x, probe.position.y, probe.position.z),
					glm::vec3(probe.position.x, probe.position.y, probe.position.z));
				return;
			}

			const GLengine::Serialization::SceneAssetCamera& documentCamera = asset.cameras.front();
			if (!cameraFieldsDiffer(documentCamera, probe))
			{
				return;
			}

			// A drag delivers one edit per frame; coalesce the whole gesture into
			// a single undo entry. A new entry is forced once the save point sits
			// at the current depth (the document is clean again) or after a short
			// idle gap, so two separate drags stay separately undoable.
			static std::uint64_t sFrameCounter = 0;
			static std::uint64_t sLastCameraEditFrame = 0;
			++sFrameCounter;
			const std::size_t depth = editorState.editTransactions().getDepth();
			const bool gestureActive = sLastCameraEditFrame != 0
				&& sFrameCounter - sLastCameraEditFrame <= 2;
			const bool canAmend = gestureActive
				&& depth > document.savedDepth()
				&& depth > 0;
			const std::uintptr_t cameraAddress =
				reinterpret_cast<std::uintptr_t>(context.cameraLights.camera);
			// F1: bind a real writeback so undo/redo restore the viewport camera
			// (and the document camera) instead of only moving stack entries. The
			// targets outlive the record: the log is cleared on new/open before
			// the camera pointer or the asset storage can be replaced.
			auto* writebackCamera = context.cameraLights.camera;
			GLengine::Serialization::SceneAsset* writebackAsset = &asset;
			std::function<void(const glm::vec3&)> cameraWriteback =
				[writebackCamera, writebackAsset](const glm::vec3& value)
				{
					if (writebackCamera != nullptr)
					{
						writebackCamera->mPosition = value;
					}
					if (writebackAsset != nullptr && !writebackAsset->cameras.empty())
					{
						writebackAsset->cameras.front().position = GLengine::Vector3{ value.x, value.y, value.z };
					}
				};
			const bool amended = canAmend
				&& editorState.editTransactions().amendLatestVec3(
					cameraAddress, "camera.position",
					glm::vec3(probe.position.x, probe.position.y, probe.position.z));

			if (!amended)
			{
				editorState.editTransactions().recordVec3(
					"Main Camera", "PerspectiveCamera", 0,
					cameraAddress,
					nullptr, "camera.position",
					glm::vec3(documentCamera.position.x, documentCamera.position.y, documentCamera.position.z),
					glm::vec3(probe.position.x, probe.position.y, probe.position.z),
					cameraWriteback
				);
			}
			sLastCameraEditFrame = sFrameCounter;

			GL_RUNTIME::captureCameraIntoDocument(context, asset);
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
		syncRuntimeCameraIntoDocument(context, editorState);

		GL_EDITOR::drawEditorFileMenu(
			editorState.editorDocument(),
			editorState.editorRecentFiles(),
			&editorState.editorAutosave(),
			[&context](GL_EDITOR::EditorDocument& document)
			{
				GL_RUNTIME::captureCameraIntoDocument(context, document.sceneAsset());
			},
			[&context](GL_EDITOR::EditorDocument& document)
			{
				const GL_RUNTIME::SceneDocumentReloadStats reload =
					GL_RUNTIME::reloadSceneFromDocument(context, document.sceneAsset(), true);
				if (!reload.ok)
				{
					LogError("Editor scene reload failed: " + reload.error);
					return;
				}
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
			}
		);
		GL_EDITOR::drawDebugControllerPanel(makeDebugControllerContext(context, editorState, orbitAngle));
		const auto editorContext = makeEditorPanelContext(
			context,
			editorState.editTransactions(),
			editorState.editorUiModules()
		);
		auto& selection = editorState.selection();
		RuntimeEditorRenderResourceAdapter::ensureDefaultSelection(context.renderResources, selection);
		GL_EDITOR::drawHierarchyPanel(editorContext, selection);
		GL_EDITOR::drawAssetBrowserPanel(editorContext, selection);
		GL_EDITOR::drawSelectionInspectorPanel(editorContext, selection);
	}
}
