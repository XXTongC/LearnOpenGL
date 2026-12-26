#include "RuntimeEditorLifecycle.h"
#include "Application.h"

#include "RuntimeEditorLifecycleConfig.h"
#include "RuntimeEditorLifecycleState.h"
#include "AppRuntimeContext.h"
#include "RuntimeFrameCallbacks.h"
#include "RuntimeFrameRunner.h"
#include "RuntimeEditorPanelCoordinator.h"
#include "RuntimeSceneDocumentReload.h"
#include "RuntimeSolarSystemUi.h"
#include "RuntimeSolarSystemVerification.h"
#include "RuntimeGuiHost.h"
#include "RuntimeGuiHostTypes.h"
#include "RuntimeWindowLifecycle.h"

#include "camera/camera.h"

#include "../framework/object.h"
#include "../mesh/mesh.h"
#include "../renderer/RendererFrameStats.h"
#include "../renderer/renderer.h"
#include "../tools/Logger/LogManager.h"
#include "../engine/frame/FrameTrace.h"

#include "../third_party/GLFW/glfw3.h"
#include "../third_party/imgui/imgui.h"
#include "../tools/editor/DocumentGeneration.h"
#include "../tools/editor/EditCommand.h"
#include "../tools/editor/EditorDocument.h"
#include "../tools/editor/EditorGizmo.h"
#include "../tools/editor/EditorInputRouter.h"
#include "../tools/editor/EditorPicking.h"
#include "../tools/editor/EditorSelectionOverlay.h"
#include "../tools/editor/EditorSelectionState.h"
#include "../tools/editor/ObjectSelectionModel.h"
#include "../tools/editor/WorldAuthority.h"
#include "../tools/sceneSetup/WorldSceneBuilder.h"

#include <cstring>

namespace
{
	GL_RUNTIME::RuntimeEditorLifecycleState* gCloseRequestState = nullptr;
	// F5-G: the gizmo controller lives in the editor state; these pointers let
	// the window layer and the close callback reach the current session
	// without threading the whole context through GLFW callbacks.
	GL_RUNTIME::RuntimeEditorLifecycleState* gGizmoState = nullptr;
	GLframework::AppRuntimeContext* gGizmoContext = nullptr;
	// W1: the world mapping captured for the frame being displayed. A click in
	// the next frames is validated against this exact commit, so a pick that
	// raced a command/undo is dropped instead of being applied to a new world.
	GL_EDITOR::WorldIndex gDisplayedWorldIndex{};

	GL_RUNTIME::RuntimeDisplayWork freezeDisplayedPickFrame(
		GLframework::AppRuntimeContext& context,
		GL_RUNTIME::RuntimeEditorLifecycleState& state,
		GL_EDITOR::EditorInputRouter& router,
		GLFWwindow* window, std::uint64_t ticket
	)
	{
		if (window == nullptr || context.cameraLights.camera == nullptr)
		{
			return { {}, [&router] { gDisplayedWorldIndex = {}; router.invalidatePickFrame("no-camera"); } };
		}

		int windowWidth = 0;
		int windowHeight = 0;
		glfwGetWindowSize(window, &windowWidth, &windowHeight);
		int framebufferWidth = 0;
		int framebufferHeight = 0;
		glfwGetFramebufferSize(window, &framebufferWidth, &framebufferHeight);
		if (windowWidth <= 0 || windowHeight <= 0)
		{
			return { {}, [&router] { gDisplayedWorldIndex = {}; router.invalidatePickFrame("invalid-content-size"); } };
		}

		GL_EDITOR::PickFrame frame;
		frame.valid = true;
		frame.frameId = ticket;
		frame.documentGeneration = GL_EDITOR::sharedDocumentGeneration();
		frame.contentWidth = windowWidth;
		frame.contentHeight = windowHeight;
		frame.dpiScale = static_cast<float>(framebufferWidth) / static_cast<float>(windowWidth);
		frame.contentRect = GL_EDITOR::EditorRect{
			0.0,
			0.0,
			static_cast<double>(windowWidth),
			static_cast<double>(windowHeight)
		};

		const glm::mat4 view = context.cameraLights.camera->getViewMatrix();
		const glm::mat4 projection = context.cameraLights.camera->getProjectionMatrix();
		// PickFrame stores its matrices row-major (frame[row * 4 + column] is
		// matrix element (row, column)); buildPickRay and the overlay builder
		// both reconstruct glm column-major matrices from that layout. A raw
		// memcpy of a glm matrix is column-major and would silently transpose
		// the view, so fill element by element.
		for (int row = 0; row < 4; ++row)
		{
			for (int column = 0; column < 4; ++column)
			{
				frame.viewMatrix[row * 4 + column] = view[column][row];
				frame.projectionMatrix[row * 4 + column] = projection[column][row];
			}
		}
		frame.contentKey = "editor-scene";
		// WA rework A04: the pick frame carries the projection version of the
		// frame that was actually displayed (the runner records it post-tick,
		// pre-submit). A projection republish while the same command state
		// stays current (scene reload, geometry/material swap, ...) therefore
		// makes every click/box captured against this frame Stale instead of
		// being resolved against the new projection. Without a display record
		// (verification or a render path that skips the runner) fall back to
		// the live projection version.
		const GL_RUNTIME::RuntimeFrameDisplaySnapshot displaySnapshot =
			GL_RUNTIME::RuntimeFrameDisplayRecorder::snapshot();
		frame.projectionVersion = displaySnapshot.valid
			? displaySnapshot.projectionVersion
			: GL_SCENE::worldProjectionVersion();
		GL_RUNTIME::RuntimeDisplayWork work;
		auto index = std::make_shared<GL_EDITOR::WorldIndex>();
		if (const GLengine::World* world = context.engineAttachments.engineWorld)
		{
			const auto stamp = GL_EDITOR::makeWorldCommitStamp(
				frame.documentGeneration, &state.editCommands(), frame.projectionVersion);
			const auto access = GL_EDITOR::makeWorldSessionAccess(
				context.engineAttachments.engineWorldEditable, GL_EDITOR::WorldSceneOrigin::Document, true);
			// This pure CPU lookup is not a render dependency. Only the short-lived
			// build closure borrows the live world, never the render packet.
			work.build = [world, stamp, access, index] {
				*index = GL_EDITOR::WorldIndex::build(*world, stamp, access);
			};
		}
		// FIX-3 / selection-design §6.4: warm geometry bounds here on the frame
		// path (resource-ready) instead of lazily inside a click. The first click
		// on a freshly loaded scene therefore never triggers the synchronous GPU
		// readback; repeated calls are no-ops once the bounds are cached.
		if (const std::shared_ptr<GLframework::Scene> displayedScene = context.renderResources.sceneOffScreen())
		{
			(void)GL_EDITOR::prewarmScenePickBounds(displayedScene);
		}
		work.commit = [&router, frame = std::move(frame), index = std::move(index)]
		{
			gDisplayedWorldIndex = std::move(*index);
			router.capturePickFrame(frame);
		};
		return work;
	}

	// F5-4b: a completed viewport click is resolved against the frame snapshot
	// captured when that frame was displayed, then applied to the ordered object
	// selection (design 2.1 / S08-S10, S16). Events are queued by the window
	// layer so the platform callback never touches the selection model directly.
	//
	// WA rework A04: the displayed-frame WorldIndex is passed in explicitly and
	// a click/box is only applied when the frame's projection version and the
	// displayed world commit both still match the live world. Hit, Miss and Box
	// paths share that gate, so a stale frame can never clear or rewrite the
	// selection, and a rejected click never reaches the command stack.
	void applyEditorViewportClicks(
		GLframework::AppRuntimeContext& context,
		GL_RUNTIME::RuntimeEditorLifecycleState& state,
		const GL_EDITOR::WorldIndex& displayedIndex
	)
	{
		std::vector<GL_EDITOR::EditorPointerEvent> clicks;
		GL_RUNTIME::RuntimeWindowLifecycle::consumeEditorClicks(clicks);
		if (clicks.empty())
		{
			return;
		}
		if (GL_RUNTIME::RuntimeSolarSystemVerification::isActive())
		{
			// The solar-system demo owns the pointer; it has no scene selection.
			return;
		}

		GL_EDITOR::EditorInputRouter& router = state.editorInputRouter();
		GL_EDITOR::SelectionContext& selection = state.selection();
		for (const GL_EDITOR::EditorPointerEvent& click : clicks)
		{
			const GL_EDITOR::PickFrame& frame = router.pickFrame();
			const bool ctrl = (click.mods & GLFW_MOD_CONTROL) != 0;
			if (!frame.valid || click.frameId != frame.frameId || frame.documentGeneration != selection.documentGeneration)
			{
				state.setEditStatus("Pick ignored (stale frame)");
				continue;
			}
			// WA rework A04: the live projection version is the ground truth for
			// what is on screen now. A frame captured before a projection
			// republish is stale even when generation, stateRevision and
			// operationSerial are unchanged; reject it before any hit/miss/box
			// decision so the selection and history stay untouched.
			const std::uint64_t liveProjectionVersion = GL_SCENE::worldProjectionVersion();
			if (frame.projectionVersion != liveProjectionVersion)
			{
				state.setEditStatus(click.action == GL_EDITOR::EditorPointerAction::BoxCompleted
					? "Box selection ignored (stale world projection)"
					: "Pick ignored (stale world projection)");
				continue;
			}
			const GL_EDITOR::WorldCommitStamp currentWorldCommit = GL_EDITOR::makeWorldCommitStamp(
				frame.documentGeneration,
				&state.editCommands(),
				liveProjectionVersion
			);
			const bool worldIndexBuilt = displayedIndex.built();
			const bool staleWorldMapping = worldIndexBuilt && !displayedIndex.matchesCommit(currentWorldCommit);
			const auto scene = context.renderResources.sceneOffScreen();
			if (click.action == GL_EDITOR::EditorPointerAction::BoxCompleted)
			{
				const auto capture = router.captureState();
				if (capture.uiCaptured || !capture.windowFocused || !capture.contentValid) continue;
				if (staleWorldMapping)
				{
					state.setEditStatus("Box selection ignored (stale world mapping)");
					continue;
				}
				std::vector<GL_EDITOR::EditorPickCandidate> candidates;
				std::string error;
				if (!GL_EDITOR::collectScenePickCandidates(scene, frame.documentGeneration, candidates, &error))
				{
					state.setEditStatus("Box selection ignored (" + error + ")");
					continue;
				}
				const auto result = GL_EDITOR::pickBox(frame, click.box, candidates);
				const bool changed = GL_EDITOR::applyViewportBox(selection, result, ctrl);
				state.setEditStatus(changed ? "Box selection (" + std::to_string(selection.objectSelection.selectionCount()) + " selected)"
					: "Box selection unchanged");
				continue;
			}
			// WA rework A04: the stale-world gate also covers the Miss / Invalid
			// path: an old frame's empty-space click must not clear the
			// selection in a tree that has moved on since the frame was captured.
			if (staleWorldMapping)
			{
				state.setEditStatus("Pick ignored (stale world mapping)");
				continue;
			}
			const auto outcome = GL_EDITOR::pickSceneAt(frame, click.x, click.y, scene);
			if (outcome.result.status == GL_EDITOR::ResolveStatus::Hit && outcome.object && worldIndexBuilt)
			{
				GL_EDITOR::WorldResolvedTarget mapped{};
				const GL_EDITOR::WorldPickStamp pickStamp = GL_EDITOR::makeWorldPickStamp(
					currentWorldCommit, frame.frameId, frame.contentKey, frame.projectionVersion);
				const GL_EDITOR::WorldResolveOutcome mappedOutcome = displayedIndex.fromPick(
					outcome.object.get(), pickStamp, &mapped);
				if (mappedOutcome == GL_EDITOR::WorldResolveOutcome::Stale)
				{
					state.setEditStatus("Pick ignored (stale world mapping)");
					continue;
				}
				if (mappedOutcome == GL_EDITOR::WorldResolveOutcome::Invalid)
				{
					state.setEditStatus("Pick ignored (" + mapped.reason + ")");
					continue;
				}
			}
			const GL_EDITOR::ViewportPickEffect effect = selection.objectSelection.applyViewportPick(
				outcome.result,
				outcome.object,
				ctrl,
				GL_EDITOR::SelectionSource::Viewport
			);

			if (outcome.result.status == GL_EDITOR::ResolveStatus::Hit && outcome.object)
			{
				std::string text = "Pick: ";
				if (outcome.hasInstance)
				{
					text += outcome.object->getName() + " instance #"
						+ std::to_string(outcome.stableInstanceIndex) + " (host)";
				}
				else
				{
					text += outcome.object->getName();
				}
				if (effect == GL_EDITOR::ViewportPickEffect::Toggled)
				{
					text += " (toggled)";
				}
				text += " [" + std::to_string(outcome.result.candidateCount) + " candidates, "
					+ std::to_string(static_cast<long long>(outcome.result.pickMicroseconds)) + " us]";
				state.setEditStatus(text);
			}
			else if (outcome.result.status == GL_EDITOR::ResolveStatus::Miss)
			{
				state.setEditStatus(effect == GL_EDITOR::ViewportPickEffect::Cleared
					? "Pick: empty (selection cleared)"
					: "Pick: empty (selection kept)");
			}
			else
			{
				state.setEditStatus("Pick: ignored (" + outcome.result.reason + ")");
			}

			if (effect != GL_EDITOR::ViewportPickEffect::Kept)
			{
				GL_EDITOR::syncObjectSelection(selection);
				LogInfo("Editor viewport " + std::string(effect == GL_EDITOR::ViewportPickEffect::Replaced ? "replace"
					: effect == GL_EDITOR::ViewportPickEffect::Toggled ? "toggle" : "clear")
					+ " selection (count=" + std::to_string(selection.objectSelection.selectionCount()) + ")");
			}
		}
	}

	void handleEditorClose()
	{
		// Defer the decision to the editor UI: keep the window alive until the
		// File menu has resolved unsaved changes.
		if (gCloseRequestState != nullptr)
		{
			if (gGizmoState != nullptr && gGizmoState->editorGizmo().active())
			{
				// F5-G: closing a window cancels the active drag and rolls the
				// preview back before the unsaved-changes question is asked.
				gGizmoState->editorGizmo().cancelDrag("window-close");
				if (gGizmoState->editorInputRouter().state() == GL_EDITOR::EditorInputRouterState::GizmoDrag)
				{
					gGizmoState->editorInputRouter().endGizmoDrag();
				}
				gGizmoState->setEditStatus("Gizmo drag cancelled: window close");
			}
			gCloseRequestState->setCloseRequested(true);
		}
	}

	void editorWindowCloseCallback(GLFWwindow* window)
	{
		glfwSetWindowShouldClose(window, GLFW_FALSE);
		GL_APP->onInput(handleEditorClose);
	}

	// F5-5b: draw the selection outline for the current ordered selection using
	// the same displayed-frame snapshot that viewport picking uses. Secondary
	// boxes are passed before the primary one; the overlay builder orders and
	// clips the segments, the submitter only touches ImGui's background list.
	void drawEditorSelectionOverlay(
		GLframework::AppRuntimeContext& context,
		GL_RUNTIME::RuntimeEditorLifecycleState& state
	)
	{
		(void)context;
		const GL_EDITOR::PickFrame& frame = state.editorInputRouter().pickFrame();
		if (!frame.valid)
		{
			return;
		}
		GL_EDITOR::SelectionContext& selection = state.selection();
		const std::vector<std::shared_ptr<GLframework::Object>> objects =
			selection.objectSelection.orderedObjects();
		if (objects.empty())
		{
			return;
		}

		std::vector<GL_EDITOR::EditorOverlayBox> boxes;
		boxes.reserve(objects.size());
		for (std::size_t index = 0; index < objects.size(); ++index)
		{
			const std::shared_ptr<GLframework::Object>& object = objects[index];
			if (!object)
			{
				continue;
			}
			const GLframework::ObjectType type = object->getType();
			if (type != GLframework::ObjectType::Mesh && type != GLframework::ObjectType::InstancedMesh)
			{
				continue;
			}
			const std::shared_ptr<GLframework::Mesh> mesh = std::static_pointer_cast<GLframework::Mesh>(object);
			const std::shared_ptr<GLframework::Geometry> geometry = mesh->getGeometry();
			if (!geometry)
			{
				continue;
			}
			GL_EDITOR::EditorOverlayBox box{};
			box.localMin = geometry->getBoundsMin();
			box.localMax = geometry->getBoundsMax();
			box.worldMatrix = object->getModelMatrix();
			box.primary = (index + 1 == objects.size());
			boxes.push_back(box);
		}
		if (boxes.empty())
		{
			return;
		}

		glm::mat4 view(1.0f);
		glm::mat4 projection(1.0f);
		for (int row = 0; row < 4; ++row)
		{
			for (int column = 0; column < 4; ++column)
			{
				view[column][row] = frame.viewMatrix[row * 4 + column];
				projection[column][row] = frame.projectionMatrix[row * 4 + column];
			}
		}
		const glm::mat4 viewProjection = projection * view;
		const GL_EDITOR::EditorRect contentRect{
			frame.contentRect.x,
			frame.contentRect.y,
			frame.contentRect.width,
			frame.contentRect.height
		};
		const std::vector<GL_EDITOR::EditorOverlaySegment> segments =
			GL_EDITOR::buildSelectionOverlaySegments(viewProjection, contentRect, boxes);
		GL_EDITOR::drawSelectionOverlay(segments);
	}

	// F5-G: the current gizmo view/target for the displayed frame. True only
	// for a single selected writable object owned by a World SceneComponent.
	bool buildEditorGizmoContext(
		GLframework::AppRuntimeContext& context,
		GL_RUNTIME::RuntimeEditorLifecycleState& state,
		GL_EDITOR::EditorGizmoView& view,
		GL_EDITOR::EditorGizmoTarget& target
	)
	{
		view = GL_EDITOR::EditorGizmoView{};
		target = GL_EDITOR::EditorGizmoTarget{};
		const GL_EDITOR::PickFrame& frame = state.editorInputRouter().pickFrame();
		if (!frame.valid)
		{
			return false;
		}
		view = GL_EDITOR::makeEditorGizmoView(frame);
		if (!view.valid)
		{
			return false;
		}
		const GL_EDITOR::SelectionContext& selection = state.selection();
		if (selection.objectSelection.selectionCount() != 1)
		{
			return false;
		}
		const std::shared_ptr<GLframework::Object> primary = selection.objectSelection.primaryObject();
		if (!primary)
		{
			return false;
		}
		if (!GL_EDITOR::resolveEditorGizmoTarget(
			context.engineAttachments.engineWorld,
			context.engineAttachments.engineWorldEditable,
			primary,
			&target
		))
		{
			return false;
		}
		if (target.writable)
		{
			// WA rework A04: the gizmo may only write through a displayed world
			// mapping whose projection version is still the live one.
			const GL_EDITOR::WorldCommitStamp currentWorldCommit = GL_EDITOR::makeWorldCommitStamp(
				GL_EDITOR::sharedDocumentGeneration(), &state.editCommands(), GL_SCENE::worldProjectionVersion());
			if (!gDisplayedWorldIndex.built() || !gDisplayedWorldIndex.matchesCommit(currentWorldCommit))
			{
				target.writable = false;
			}
			else
			{
				const GL_EDITOR::WorldPickStamp pickStamp = GL_EDITOR::makeWorldPickStamp(
					currentWorldCommit, frame.frameId, frame.contentKey, frame.projectionVersion);
				if (gDisplayedWorldIndex.fromPick(primary.get(), pickStamp, nullptr) != GL_EDITOR::WorldResolveOutcome::Hit)
				{
					target.writable = false;
				}
			}
		}
		return true;
	}

	void drawEditorGizmoOverlay(
		GLframework::AppRuntimeContext& context,
		GL_RUNTIME::RuntimeEditorLifecycleState& state
	)
	{
		GL_EDITOR::EditorGizmoView view{};
		GL_EDITOR::EditorGizmoTarget target{};
		if (!buildEditorGizmoContext(context, state, view, target) || !target.writable)
		{
			return;
		}
		GL_EDITOR::EditorGizmoController& gizmo = state.editorGizmo();
		const GL_EDITOR::EditorGizmoHandle activeHandle = gizmo.active()
			&& gizmo.activeObjectSerial() == target.objectSerial
			? gizmo.activeHandle()
			: GL_EDITOR::EditorGizmoHandle::None;
		GL_EDITOR::drawEditorGizmo(view, gizmo.mode(), target.worldPosition, activeHandle);
	}
}

namespace GL_EDITOR
{
	// W1 (task-22): read-only access to the WorldIndex captured for the frame
	// currently displayed; the hierarchy tree resolves row clicks against it.
	const WorldIndex& displayedWorldIndex()
	{
		return gDisplayedWorldIndex;
	}
}

namespace GL_RUNTIME
{
	// WA rework A04: verification replays real EditorInputRouter events queued
	// by the window layer through the exact production pick/box path. The
	// displayed-frame index is supplied explicitly because no frame was
	// rendered (and no window was created) in verification modes.
	void RuntimeEditorLifecycle::applyQueuedEditorClicksForVerification(
		GLframework::AppRuntimeContext& context,
		RuntimeEditorLifecycleState& state,
		const GL_EDITOR::WorldIndex& displayedIndex
	)
	{
		applyEditorViewportClicks(context, state, displayedIndex);
	}

	void RuntimeEditorLifecycle::initialize(
		RuntimeEditorLifecycleState& state,
		const RuntimeEditorLifecycleConfig& config
	)
	{
		gGizmoState = &state;
		gGizmoContext = nullptr;
		state.configureEditorUiModules(config.editorUiModulePolicy);

		if (!config.enableGui)
		{
			return;
		}

		RuntimeGuiHost::initialize({ config.window });
		state.markEditorSessionActive();

		if (config.window != nullptr)
		{
			state.attachCloseWindow(config.window);
			gCloseRequestState = &state;
			glfwSetWindowCloseCallback(config.window, editorWindowCloseCallback);
			GL_RUNTIME::RuntimeWindowLifecycle::setEditorInputRouter(&state.editorInputRouter());
		}
	}

	RuntimeFrameCallbacks RuntimeEditorLifecycle::makeFrameCallbacks(
		GLframework::AppRuntimeContext& context,
		RuntimeEditorLifecycleState& state,
		const RuntimeEditorLifecycleConfig& config
	)
	{
		RuntimeFrameCallbacks callbacks{};
		gGizmoState = &state;
		gGizmoContext = &context;
		if (!config.enableGui)
		{
			return callbacks;
		}

		callbacks.makeUi = [&context, &state, config]()
		{
			// C02: the GPU results shown by this frame's stats may come from an
			// earlier source frame; the debug badge shows both ids side by side.
			unsigned int gpuSourceFrameId = 0;
			if (const auto& renderer = context.renderResources.renderer())
			{
				gpuSourceFrameId = static_cast<unsigned int>(
					renderer->getLastFrameStats().rendererGpuSourceFrameId);
			}
			// M6: the UI frame is frozen into a UiPacket by the platform half
			// and drawn through GlUiDraw by the owner half; the CPU frame id
			// flows into the packet and the trace debug badge.
			const std::uint64_t frameId = static_cast<std::uint64_t>(
				GL_FRAME::FrameTrace::instance().currentFrameId());
			return RuntimeGuiFrameContext{
				config.window,
				[&context, &state, config]()
				{
					GL_EDITOR::EditorInputRouter& inputRouter = state.editorInputRouter();
					const ImGuiIO& io = ImGui::GetIO();
					const bool windowFocused = config.window != nullptr
						? glfwGetWindowAttrib(config.window, GLFW_FOCUSED) != 0
						: true;
					const bool focusLostNow = inputRouter.captureState().windowFocused && !windowFocused;
					inputRouter.setCaptureState(GL_EDITOR::EditorInputCaptureState{
						io.WantCaptureMouse,
						windowFocused,
						config.window != nullptr,
						!RuntimeSolarSystemVerification::isActive()
					});
					inputRouter.setDocumentGeneration(GL_EDITOR::sharedDocumentGeneration());

					// F5-G: keep an active gizmo drag honest across frame
					// boundaries. The pointer hooks run in the window layer;
					// these checks cover state that can change without pointer
					// input: a document reload (generation), losing window
					// focus, a selection change or the target disappearing.
					GL_EDITOR::EditorGizmoController& gizmo = state.editorGizmo();
					if (gizmo.active())
					{
						if (gizmo.onDocumentGeneration(GL_EDITOR::sharedDocumentGeneration()))
						{
							inputRouter.endGizmoDrag();
							state.setEditStatus("Gizmo drag cancelled: document generation changed");
						}
						else if (focusLostNow)
						{
							gizmo.cancelDrag("window-focus-lost");
							inputRouter.endGizmoDrag();
							state.setEditStatus("Gizmo drag cancelled: window focus lost");
						}
						else
						{
							GL_EDITOR::EditorGizmoView gizmoView{};
							GL_EDITOR::EditorGizmoTarget gizmoTarget{};
							if (!buildEditorGizmoContext(context, state, gizmoView, gizmoTarget)
								|| !gizmoTarget.writable
								|| gizmoTarget.objectSerial != gizmo.activeObjectSerial()
								|| gizmoTarget.documentGeneration != gizmo.activeGeneration())
							{
								gizmo.cancelDrag("target-unavailable");
								inputRouter.endGizmoDrag();
								state.setEditStatus("Gizmo drag cancelled: target unavailable");
							}
						}
					}
					if (!gizmo.active() && !RuntimeSolarSystemVerification::isActive()
						&& !io.WantTextInput && !io.KeyCtrl && !io.KeyAlt)
					{
						GL_EDITOR::EditorGizmoMode nextMode = gizmo.mode();
						if (ImGui::IsKeyPressed(ImGuiKey_W, false))
						{
							nextMode = GL_EDITOR::EditorGizmoMode::Translate;
						}
						else if (ImGui::IsKeyPressed(ImGuiKey_E, false))
						{
							nextMode = GL_EDITOR::EditorGizmoMode::Rotate;
						}
						else if (ImGui::IsKeyPressed(ImGuiKey_R, false))
						{
							nextMode = GL_EDITOR::EditorGizmoMode::Scale;
						}
						if (nextMode != gizmo.mode())
						{
							gizmo.setMode(nextMode);
							state.setEditStatus(std::string("Gizmo mode: ") + GL_EDITOR::editorGizmoModeName(nextMode));
						}
					}

					// F5-4b: consume click completions queued by the window layer.
					applyEditorViewportClicks(context, state, gDisplayedWorldIndex);

					RuntimeEditorPanelCoordinator::drawPanels(context, state, config.editorOrbitAngle);
					if (RuntimeSolarSystemVerification::isActive())
					{
						if (RuntimeSolarSystemUi::draw()) state.editorDocument().markDirty();
					}
					else
					{
						state.applyPendingEditorUiModuleReconfiguration();
						drawEditorSelectionOverlay(context, state);
						drawEditorGizmoOverlay(context, state);
						GL_EDITOR::drawSelectionRect(inputRouter.boxRect());
						// A07: render inputs follow the committed World every
						// frame. Commands, undo and redo change the World inside
						// drawPanels above; projecting here makes the next frame's
						// lights/camera agree without waiting for a save.
						GL_RUNTIME::applyEditorCommittedRenderState(context, state.editorDocument().sceneAsset());
					}
				},
				gpuSourceFrameId,
				frameId
			};
		};
		callbacks.recordDisplay = [&context, &state, window = config.window]()
		{
			auto work = freezeDisplayedPickFrame(context, state, state.editorInputRouter(), window, ImGui::GetFrameCount());
			if (work.build) work.build();
			work.commit();
		};
		callbacks.freezeDisplay = [&context, &state, window = config.window](std::uint64_t ticket)
		{
			return freezeDisplayedPickFrame(context, state, state.editorInputRouter(), window, ticket);
		};
		return callbacks;
	}

	// F5-G: pointer hooks for the window layer. Press-time hit testing and drag
	// startup happen here so the router never enters PendingClick for a handle
	// and the camera is never fed while the router is in GizmoDrag.
	bool RuntimeEditorLifecycle::tryBeginEditorGizmoDrag(double x, double y)
	{
		if (gGizmoState == nullptr || gGizmoContext == nullptr)
		{
			return false;
		}
		GL_EDITOR::EditorInputRouter& router = gGizmoState->editorInputRouter();
		if (router.state() != GL_EDITOR::EditorInputRouterState::Idle)
		{
			return false;
		}
		const GL_EDITOR::EditorInputCaptureState capture = router.captureState();
		if (capture.uiCaptured || !capture.windowFocused || !capture.contentValid)
		{
			return false;
		}
		if (RuntimeSolarSystemVerification::isActive())
		{
			return false;
		}
		GL_EDITOR::EditorGizmoView view{};
		GL_EDITOR::EditorGizmoTarget target{};
		if (!buildEditorGizmoContext(*gGizmoContext, *gGizmoState, view, target))
		{
			return false;
		}
		GL_EDITOR::EditorGizmoController& controller = gGizmoState->editorGizmo();
		const GL_EDITOR::EditorGizmoHit hit = controller.hitTest(view, target, x, y);
		if (!hit.hit())
		{
			return false;
		}
		std::string error{};
		if (!controller.beginDrag(view, target, hit.handle, x, y, &error))
		{
			return false;
		}
		router.beginGizmoDrag("gizmo-handle");
		gGizmoState->setEditStatus(std::string("Gizmo drag: ") + GL_EDITOR::editorGizmoHandleName(hit.handle));
		LogInfo(std::string("Editor gizmo drag started: mode=") + GL_EDITOR::editorGizmoModeName(controller.mode())
			+ " handle=" + GL_EDITOR::editorGizmoHandleName(hit.handle)
			+ " objectSerial=" + std::to_string(target.objectSerial));
		return true;
	}

	void RuntimeEditorLifecycle::updateEditorGizmoDrag(double x, double y)
	{
		if (gGizmoState == nullptr)
		{
			return;
		}
		GL_EDITOR::EditorGizmoController& controller = gGizmoState->editorGizmo();
		if (!controller.active())
		{
			return;
		}
		{
			// WA rework A04: cancelling when the projection version moved keeps
			// a drag from writing through a mapping built for an older screen.
			const GL_EDITOR::WorldCommitStamp currentWorldCommit = GL_EDITOR::makeWorldCommitStamp(
				GL_EDITOR::sharedDocumentGeneration(), &gGizmoState->editCommands(), GL_SCENE::worldProjectionVersion());
			if (gDisplayedWorldIndex.built() && !gDisplayedWorldIndex.matchesCommit(currentWorldCommit))
			{
				controller.cancelDrag("world-mapping-changed");
				gGizmoState->editorInputRouter().endGizmoDrag();
				gGizmoState->setEditStatus("Gizmo drag cancelled: world mapping changed");
				return;
			}
		}
		if (controller.onDocumentGeneration(GL_EDITOR::sharedDocumentGeneration()))
		{
			gGizmoState->editorInputRouter().endGizmoDrag();
			gGizmoState->setEditStatus("Gizmo drag cancelled: document generation changed");
			return;
		}
		const GL_EDITOR::EditorGizmoDragResult result = controller.updateDrag(x, y);
		if (!result.ok)
		{
			gGizmoState->setEditStatus("Gizmo drag rejected: " + result.reason);
		}
	}

	void RuntimeEditorLifecycle::endEditorGizmoDrag()
	{
		if (gGizmoState == nullptr)
		{
			return;
		}
		GL_EDITOR::EditorGizmoController& controller = gGizmoState->editorGizmo();
		const GL_EDITOR::EditorGizmoMode mode = controller.mode();
		const GL_EDITOR::EditorGizmoDragResult result = controller.endDrag();
		GL_EDITOR::EditorInputRouter& router = gGizmoState->editorInputRouter();
		if (router.state() == GL_EDITOR::EditorInputRouterState::GizmoDrag)
		{
			router.endGizmoDrag();
		}
		if (result.ok && result.changed)
		{
			gGizmoState->markCommandEditDirty();
			gGizmoState->setEditStatus(std::string("Gizmo ") + GL_EDITOR::editorGizmoModeName(mode)
				+ " recorded (commands=" + std::to_string(gGizmoState->editCommands().getDepth())
				+ ", revision=" + std::to_string(gGizmoState->editCommands().getStateRevision()) + ")");
			LogInfo(std::string("Editor gizmo drag committed: mode=") + GL_EDITOR::editorGizmoModeName(mode)
				+ " commands=" + std::to_string(gGizmoState->editCommands().getDepth()));
		}
		else if (result.ok)
		{
			gGizmoState->setEditStatus("Gizmo drag: no change");
		}
		else
		{
			gGizmoState->setEditStatus("Gizmo drag rejected: " + result.reason);
			LogWarning("Editor gizmo drag rejected: " + result.reason);
		}
	}

	void RuntimeEditorLifecycle::cancelEditorGizmoDrag(const std::string& reason)
	{
		if (gGizmoState == nullptr)
		{
			return;
		}
		GL_EDITOR::EditorGizmoController& controller = gGizmoState->editorGizmo();
		if (!controller.active())
		{
			return;
		}
		controller.cancelDrag(reason);
		if (gGizmoState->editorInputRouter().state() == GL_EDITOR::EditorInputRouterState::GizmoDrag)
		{
			gGizmoState->editorInputRouter().endGizmoDrag();
		}
		gGizmoState->setEditStatus("Gizmo drag cancelled: " + reason);
		LogInfo("Editor gizmo drag cancelled: " + reason);
	}

	bool RuntimeEditorLifecycle::isEditorGizmoDragging()
	{
		return gGizmoState != nullptr && gGizmoState->editorGizmo().active();
	}
}
