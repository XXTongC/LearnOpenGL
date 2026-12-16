#include "RuntimeWindowLifecycle.h"

#include <iostream>
#include <vector>

#include "Application.h"
#include "AppRuntimeContext.h"
#include "RuntimeEditorLifecycle.h"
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
		// GLFW may deliver a full drag in a single poll. A fresh cursor query
		// inside the press callback would already see the release position.
		double gCursorX{};
		double gCursorY{};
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
				if (gCallbackContext.editorInputRouter->inputQuarantined())
				{
					// W6: a committed-with-warning session drops input until a
					// successful reload/commit or an explicit clear.
					gCallbackContext.editorInputRouter->noteQuarantinedInput();
					return;
				}
				// F5-3: wheel input always cancels a pending click first.
				gCallbackContext.editorInputRouter->onWheel();
				if (gCallbackContext.editorInputRouter->state() == GL_EDITOR::EditorInputRouterState::GizmoDrag)
				{
					// F5-G: wheel during a gizmo drag must not zoom the camera.
					return;
				}
			}
			RuntimeInputController::handleScroll(offset, makeInputContext());
		}

		void onResize(int newWidth, int newHeight)
		{
			if (gCallbackContext.editorInputRouter != nullptr)
				gCallbackContext.editorInputRouter->invalidatePickFrame("resize");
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
			if (gCallbackContext.editorInputRouter != nullptr
				&& gCallbackContext.editorInputRouter->inputQuarantined())
			{
				gCallbackContext.editorInputRouter->noteQuarantinedInput();
				return;
			}
			if (key == GLFW_KEY_ESCAPE && action == GLFW_PRESS && gCallbackContext.editorInputRouter != nullptr
				&& (gCallbackContext.editorInputRouter->state() == GL_EDITOR::EditorInputRouterState::BoxDrag
					|| gCallbackContext.editorInputRouter->state() == GL_EDITOR::EditorInputRouterState::PendingClick))
			{
				gCallbackContext.editorInputRouter->cancel("escape");
				return;
			}
			if (key == GLFW_KEY_ESCAPE && action == GLFW_PRESS
				&& gCallbackContext.editorInputRouter != nullptr
				&& gCallbackContext.editorInputRouter->state() == GL_EDITOR::EditorInputRouterState::GizmoDrag)
			{
				// F5-G: Escape cancels the drag, rolls the preview back and
				// leaves the router idle before the app-level key handler runs.
				RuntimeEditorLifecycle::cancelEditorGizmoDrag("escape");
				gCallbackContext.editorInputRouter->endGizmoDrag();
			}
			RuntimeInputController::handleKey(key, action, mods, makeInputContext());
#ifdef _DEBUG
			std::cout << "OnKeyboardCallback Pressed: " << key << " " << action << " " << mods << std::endl;
#endif
		}

		void onMouse(int button, int action, int mods)
		{
			const double x = gCursorX;
			const double y = gCursorY;
			if (gCallbackContext.editorInputRouter != nullptr
				&& gCallbackContext.editorInputRouter->inputQuarantined())
			{
				gCallbackContext.editorInputRouter->noteQuarantinedInput();
				return;
			}
#ifdef _DEBUG
			std::cout << "OnMouseCallback : " << button << " " << action << " " << mods << std::endl;
#endif
			if (gCallbackContext.editorInputRouter != nullptr && button == GLFW_MOUSE_BUTTON_LEFT)
			{
				if (action == GLFW_PRESS)
				{
					// F5-G: a press on a gizmo handle starts a drag before the
					// router sees the pointer; the camera is never fed.
					if (gCallbackContext.editorInputRouter->state() == GL_EDITOR::EditorInputRouterState::Idle
						&& RuntimeEditorLifecycle::tryBeginEditorGizmoDrag(x, y))
					{
						return;
					}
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
					if (gCallbackContext.editorInputRouter->state() == GL_EDITOR::EditorInputRouterState::GizmoDrag)
					{
						// F5-G: finish the drag; the router leaves GizmoDrag and
						// the camera never sees this release.
						RuntimeEditorLifecycle::endEditorGizmoDrag();
						gCallbackContext.editorInputRouter->endGizmoDrag();
						return;
					}
					const GL_EDITOR::EditorMouseRouting routing =
						gCallbackContext.editorInputRouter->onPointerUp(
							GL_EDITOR::EditorPointerButton::Left,
							x,
							y,
							mods
						);
					for (const GL_EDITOR::EditorPointerEvent& event : routing.events)
					{
						if (event.action == GL_EDITOR::EditorPointerAction::ClickCompleted
							|| event.action == GL_EDITOR::EditorPointerAction::BoxCompleted)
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
			gCursorX = xpos;
			gCursorY = ypos;
			if (gCallbackContext.editorInputRouter != nullptr
				&& gCallbackContext.editorInputRouter->inputQuarantined())
			{
				gCallbackContext.editorInputRouter->noteQuarantinedInput();
				return;
			}
			if (gCallbackContext.editorInputRouter != nullptr)
			{
				if (gCallbackContext.editorInputRouter->state() == GL_EDITOR::EditorInputRouterState::GizmoDrag)
				{
					// F5-G: pointer moves (and capture-loss moves) update the
					// drag only; the camera must not orbit while a handle is held.
					RuntimeEditorLifecycle::updateEditorGizmoDrag(xpos, ypos);
					gCallbackContext.editorInputRouter->onPointerMove(xpos, ypos);
					return;
				}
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
		GL_APP->getCursorPosition(&gCursorX, &gCursorY);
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

	void RuntimeWindowLifecycle::enqueueEditorClicksForVerification(
		const std::vector<GL_EDITOR::EditorPointerEvent>& events
	)
	{
		gPendingEditorClicks.insert(gPendingEditorClicks.end(), events.begin(), events.end());
	}

	void RuntimeWindowLifecycle::destroy()
	{
		gPendingEditorClicks.clear();
		GL_APP->destroy();
	}
}
