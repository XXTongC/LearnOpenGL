#include "RuntimeEditorLifecycle.h"

#include "RuntimeEditorLifecycleConfig.h"
#include "RuntimeEditorLifecycleState.h"
#include "RuntimeFrameCallbacks.h"
#include "RuntimeEditorPanelCoordinator.h"
#include "RuntimeSolarSystemUi.h"
#include "RuntimeSolarSystemVerification.h"
#include "RuntimeGuiHost.h"
#include "RuntimeGuiHostTypes.h"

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
					if (RuntimeSolarSystemVerification::isActive())
					{
						// The solar-system demo replaces the editor panels with its
						// own overlay; the two would overlap otherwise.
						RuntimeSolarSystemUi::draw();
						return;
					}
					RuntimeEditorPanelCoordinator::drawPanels(
						context,
						state,
						config.editorOrbitAngle
					);
					state.applyPendingEditorUiModuleReconfiguration();
				}
			});
		};
		return callbacks;
	}
}

