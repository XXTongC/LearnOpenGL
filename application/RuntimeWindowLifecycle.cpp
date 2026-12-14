#include "RuntimeWindowLifecycle.h"

#include <iostream>
#include <vector>

#include "Application.h"
#include "AppRuntimeContext.h"
#include "RuntimeInputController.h"
#include "RuntimeWindowLifecycleTypes.h"
#include "RuntimeWindowRenderResourceAdapter.h"
#include "../tools/editor/EditorInputRouter.h"
#include "../third_party/GLFW/glfw3.h"
#include "../tools/Logger/LogManager.h"

namespace GL_RUNTIME
{
	namespace
	{
		RuntimeWindowCallbackContext gCallbackContext{};
		// F5-4b: click completions from the router wait here for the editor
		// frame callback (same thread, consumed in the next renderUi call).
		std::vector<GL_EDITOR::EditorPointerEvent> gPendingEditorClicks{};

		RuntimeInputContext makeInputContext()
		{
			if (gCallbackContext.runtime == nullptr)
			{
				return {};
			}

			return {
				gCallbackContext.runtime->cameraLights.camera,
				gCallbackContext.runtime->cameraLights.cameracontrol
			};
		}

		void onScroll(double offset)
		{
			if (gCallbackContext.editorInputRouter != nullptr)
			{
				// F5-3: wheel input always cancels a pending click first.
				gCallbackContext.editorInputRouter->onWheel();
			}
			RuntimeInputController::handleScroll(offset, makeInputContext());
		}

		void onResize(int newWidth, int newHeight)
		{
			if (gCallbackContext.runtime == nullptr)
			{
				return;
			}

			const bool resizeAccepted = RuntimeWindowRenderResourceAdapter::applyResize(
				gCallbackContext.runtime->renderResources,
				gCallbackContext.runtime->cameraLights.camera,
				gCallbackContext.width,
				gCallbackContext.height,
				newWidth,
				newHeight
			);

#ifdef _DEBUG
			if (resizeAccepted)
			{
				std::cout << "OnResize" << std::endl;
			}
#endif
		}

		void onKeyboard(int key, int action, int mods)
		{
			RuntimeInputController::handleKey(key, action, mods, makeInputContext());
#ifdef _DEBUG
			std::cout << "OnKeyboardCallback Pressed: " << key << " " << action << " " << mods << std::endl;
#endif
		}

		void onMouse(int button, int action, int mods)
		{
			double x = 0.0;
			double y = 0.0;
			GL_APP->getCursorPosition(&x, &y);
#ifdef _DEBUG
			std::cout << "OnMouseCallback : " << button << " " << action << " " << mods << std::endl;
#endif
			if (gCallbackContext.editorInputRouter != nullptr && button == GLFW_MOUSE_BUTTON_LEFT)
			{
				if (action == GLFW_PRESS)
				{
					const GL_EDITOR::EditorMouseRouting routing =
						gCallbackContext.editorInputRouter->onPointerDown(
							GL_EDITOR::EditorPointerButton::Left,
							x,
							y,
							mods
						);
					if (!routing.forwardToCamera)
					{
						return;
					}
				}
				else if (action == GLFW_RELEASE)
				{
					const GL_EDITOR::EditorMouseRouting routing =
						gCallbackContext.editorInputRouter->onPointerUp(
							GL_EDITOR::EditorPointerButton::Left,
							x,
							y,
							mods
						);
					for (const GL_EDITOR::EditorPointerEvent& event : routing.events)
					{
						if (event.action == GL_EDITOR::EditorPointerAction::ClickCompleted)
						{
							gPendingEditorClicks.push_back(event);
						}
					}
					if (!routing.forwardToCamera)
					{
						return;
					}
				}
			}
			RuntimeInputController::handleMouse(button, action, x, y, makeInputContext());
		}

		void onCursor(double xpos, double ypos)
		{
			if (gCallbackContext.editorInputRouter != nullptr)
			{
				const GL_EDITOR::EditorInputRouterState before =
					gCallbackContext.editorInputRouter->state();
				const GL_EDITOR::EditorCursorRouting routing =
					gCallbackContext.editorInputRouter->onPointerMove(xpos, ypos);
				if (before == GL_EDITOR::EditorInputRouterState::PendingClick
					&& gCallbackContext.editorInputRouter->state() == GL_EDITOR::EditorInputRouterState::CameraDrag
					&& !routing.events.empty())
				{
					// The camera drag begins at the press point, not where the
					// pointer crossed the click threshold.
					RuntimeInputController::handleMouse(
						GLFW_MOUSE_BUTTON_LEFT,
						GLFW_PRESS,
						routing.events.front().startX,
						routing.events.front().startY,
						makeInputContext()
					);
				}
				if (!routing.forwardToCamera)
				{
					return;
				}
			}
			RuntimeInputController::handleCursor(xpos, ypos, makeInputContext());
		}
	}

	bool RuntimeWindowLifecycle::initialize(
		const RuntimeWindowConfig& config,
		const RuntimeWindowCallbackContext& callbackContext
	)
	{
		LogInfo("Window Initializing...");
		if (!GL_APP->init(config.width, config.height))
		{
			return false;
		}

		gCallbackContext = callbackContext;
		GL_APP->setResizeCallback(onResize);
		GL_APP->setKeyboardCallback(onKeyboard);
		GL_APP->setMouseCallback(onMouse);
		GL_APP->setCursorCallback(onCursor);
		GL_APP->setScrollCallback(onScroll);

		LogInfo("Window Initialized");
		return true;
	}

	RuntimeWindowSnapshot RuntimeWindowLifecycle::captureSnapshot()
	{
		return {
			static_cast<int>(GL_APP->getWidth()),
			static_cast<int>(GL_APP->getHeight()),
			GL_APP->getWindow()
		};
	}

	void RuntimeWindowLifecycle::setEditorInputRouter(GL_EDITOR::EditorInputRouter* router)
	{
		gCallbackContext.editorInputRouter = router;
	}

	void RuntimeWindowLifecycle::consumeEditorClicks(std::vector<GL_EDITOR::EditorPointerEvent>& out)
	{
		out.insert(out.end(), gPendingEditorClicks.begin(), gPendingEditorClicks.end());
		gPendingEditorClicks.clear();
	}

	void RuntimeWindowLifecycle::clearEditorClicks()
	{
		gPendingEditorClicks.clear();
	}

	void RuntimeWindowLifecycle::destroy()
	{
		gPendingEditorClicks.clear();
		GL_APP->destroy();
	}
}
