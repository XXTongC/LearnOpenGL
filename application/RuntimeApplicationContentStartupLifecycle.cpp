#include "RuntimeApplicationContentStartupLifecycle.h"

#include "RuntimeApplicationState.h"
#include "RuntimeApplicationConfig.h"
#include "RuntimeEditorLifecycleState.h"
#include "RuntimeSolarSystemVerification.h"
#include "../tools/editor/EditorDocument.h"
#include "RuntimeContentConfigPolicy.h"
#include "RuntimeContentLifecycle.h"
#include "RuntimeContentLifecycleConfig.h"
#include "RuntimeWindowLifecycleTypes.h"

namespace GL_RUNTIME
{
	bool RuntimeApplicationContentStartupLifecycle::prepareContent(
		RuntimeApplicationState& state,
		const RuntimeApplicationShellConfig& config,
		const RuntimeWindowSnapshot& window
	)
	{
		auto content = RuntimeContentConfigPolicy::makeContentLifecycleConfig(config, window.width, window.height);
		GLengine::Serialization::SceneDocument opened;
		if (config.enableGui) content.scene.openedDocument = &opened;
		if (!RuntimeContentLifecycle::prepare(state.runtime(), state.engine(), state.engineLifecycle(),
			state.legacyExperiments(), content)) return false;

		// Reuse exactly the snapshot used to construct the world. A second read
		// here could bind a different file revision to the live actors.
		if (config.enableGui && RuntimeSolarSystemVerification::isActive() && !opened.hasPath())
		{
			// Direct --solar-system launches have no file. Give them a clean,
			// restorable recipe and the same Save As flow as a new document.
			if (!opened.newDocument("Solar System")
				|| !RuntimeSolarSystemVerification::captureSceneState(opened.asset(), nullptr)) return false;
			return state.editorLifecycle().editorDocument().replace(std::move(opened), nullptr);
		}
		if (opened.hasPath())
			return state.editorLifecycle().editorDocument().replace(std::move(opened), nullptr);
		return true;
	}
}
