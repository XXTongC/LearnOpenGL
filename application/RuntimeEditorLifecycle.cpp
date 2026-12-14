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

#include "../third_party/GLFW/glfw3.h"
#include "../third_party/imgui/imgui.h"
#include "../tools/editor/DocumentGeneration.h"
#include "../tools/editor/EditorInputRouter.h"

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
		std::memcpy(frame.viewMatrix.data(), &view[0][0], sizeof(float) * frame.viewMatrix.size());
		std::memcpy(frame.projectionMatrix.data(), &projection[0][0], sizeof(float) * frame.projectionMatrix.size());
		frame.contentKey = "editor-scene";
		router.capturePickFrame(frame);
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
