#include "RuntimeEditorLifecycle.h"

#include "RuntimeEditorLifecycleConfig.h"
#include "RuntimeEditorLifecycleState.h"
#include "AppRuntimeContext.h"
#include "RuntimeFrameCallbacks.h"
#include "RuntimeEditorPanelCoordinator.h"
#include "RuntimeSolarSystemUi.h"
#include "RuntimeSolarSystemVerification.h"
#include "RuntimeGuiHost.h"
#include "RuntimeGuiHostTypes.h"
#include "RuntimeWindowLifecycle.h"

#include "camera/camera.h"

#include "../framework/object.h"
#include "../mesh/mesh.h"
#include "../tools/Logger/LogManager.h"

#include "../third_party/GLFW/glfw3.h"
#include "../third_party/imgui/imgui.h"
#include "../tools/editor/DocumentGeneration.h"
#include "../tools/editor/EditorInputRouter.h"
#include "../tools/editor/EditorPicking.h"
#include "../tools/editor/EditorSelectionOverlay.h"
#include "../tools/editor/EditorSelectionState.h"
#include "../tools/editor/ObjectSelectionModel.h"

#include <cstring>

namespace
{
	GL_RUNTIME::RuntimeEditorLifecycleState* gCloseRequestState = nullptr;

	void captureDisplayedPickFrame(
		GLframework::AppRuntimeContext& context,
		GL_EDITOR::EditorInputRouter& router,
		GLFWwindow* window
	)
	{
		if (window == nullptr || context.cameraLights.camera == nullptr)
		{
			router.invalidatePickFrame("no-camera");
			return;
		}

		int windowWidth = 0;
		int windowHeight = 0;
		glfwGetWindowSize(window, &windowWidth, &windowHeight);
		int framebufferWidth = 0;
		int framebufferHeight = 0;
		glfwGetFramebufferSize(window, &framebufferWidth, &framebufferHeight);
		if (windowWidth <= 0 || windowHeight <= 0)
		{
			router.invalidatePickFrame("invalid-content-size");
			return;
		}

		GL_EDITOR::PickFrame frame;
		frame.valid = true;
		frame.frameId = static_cast<std::uint64_t>(ImGui::GetFrameCount());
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
		router.capturePickFrame(frame);
	}

	// F5-4b: a completed viewport click is resolved against the frame snapshot
	// captured when that frame was displayed, then applied to the ordered object
	// selection (design 2.1 / S08-S10, S16). Events are queued by the window
	// layer so the platform callback never touches the selection model directly.
	void applyEditorViewportClicks(
		GLframework::AppRuntimeContext& context,
		GL_RUNTIME::RuntimeEditorLifecycleState& state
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
			GL_EDITOR::EditorPickClickOutcome outcome{};
			if (!frame.valid)
			{
				// A document swap or a lost frame invalidates the snapshot; the
				// click is dropped as Invalid and must never clear the selection.
				outcome.result.status = GL_EDITOR::ResolveStatus::Invalid;
				outcome.result.reason = "pick-frame-invalid";
			}
			else
			{
				const std::shared_ptr<GLframework::Scene> scene = context.renderResources.sceneOffScreen();
				outcome = GL_EDITOR::pickSceneAt(frame, click.x, click.y, scene);
			}

			const bool ctrl = (click.mods & GLFW_MOD_CONTROL) != 0;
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
				// Selection changes are not undoable; the panels follow the model
				// through its change listeners.
				LogInfo("Editor viewport " + std::string(effect == GL_EDITOR::ViewportPickEffect::Replaced ? "replace"
					: effect == GL_EDITOR::ViewportPickEffect::Toggled ? "toggle" : "clear")
					+ " selection (count=" + std::to_string(selection.objectSelection.selectionCount()) + ")");
			}
		}
	}

	void editorWindowCloseCallback(GLFWwindow* window)
	{
		// Defer the decision to the editor UI: keep the window alive until the
		// File menu has resolved unsaved changes.
		glfwSetWindowShouldClose(window, GLFW_FALSE);
		if (gCloseRequestState != nullptr)
		{
			gCloseRequestState->setCloseRequested(true);
		}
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
}

namespace GL_RUNTIME
{
	void RuntimeEditorLifecycle::initialize(
		RuntimeEditorLifecycleState& state,
		const RuntimeEditorLifecycleConfig& config
	)
	{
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
		if (!config.enableGui)
		{
			return callbacks;
		}

		callbacks.renderUi = [&context, &state, config]()
		{
			RuntimeGuiHost::renderFrame({
				config.window,
				[&context, &state, config]()
				{
					GL_EDITOR::EditorInputRouter& inputRouter = state.editorInputRouter();
					const ImGuiIO& io = ImGui::GetIO();
					const bool windowFocused = config.window != nullptr
						? glfwGetWindowAttrib(config.window, GLFW_FOCUSED) != 0
						: true;
					inputRouter.setCaptureState(GL_EDITOR::EditorInputCaptureState{
						io.WantCaptureMouse,
						windowFocused,
						config.window != nullptr
					});
					inputRouter.setDocumentGeneration(GL_EDITOR::sharedDocumentGeneration());

					// F5-4b: consume click completions queued by the window layer.
					applyEditorViewportClicks(context, state);

					if (RuntimeSolarSystemVerification::isActive())
					{
						// The solar-system demo replaces the editor panels with its
						// own overlay; the two would overlap otherwise.
						RuntimeSolarSystemUi::draw();
					}
					else
					{
						RuntimeEditorPanelCoordinator::drawPanels(
							context,
							state,
							config.editorOrbitAngle
						);
						state.applyPendingEditorUiModuleReconfiguration();
						drawEditorSelectionOverlay(context, state);
					}

					// Snapshot the frame that is being displayed so a click in
					// the next frames picks against exactly these matrices.
					captureDisplayedPickFrame(context, inputRouter, config.window);
				}
			});
		};
		return callbacks;
	}
}
