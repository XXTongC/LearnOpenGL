#pragma once

#include <string>

#include "../engine/serialization/SceneAssetWorldBuilder.h"
#include "../tools/sceneSetup/SceneSetupPipelineConfig.h"

namespace GLengine::Serialization { class SceneDocument; }

namespace GL_RUNTIME
{
	struct RuntimeScenePrepareConfig
	{
		int width{ 0 };
		int height{ 0 };
		std::string texturePath{};
		int legacyGrassRows{ 30 };
		int legacyGrassColumns{ 30 };
		GL_SCENE::SceneSetupPipelineConfig sceneSetupPipeline{};
		// Empty unless --scene=<path> was passed; loaded after the setup
		// pipeline so it owns the final engine world content.
		std::string sceneAssetPath{};
		// P2-4: --use-world-scene-builder maps the built engine world to the
		// render Scene through WorldSceneBuilder. Default off (legacy hand-built
		// scene stays untouched).
		bool useWorldSceneBuilder{ false };
		// Optional startup output. Publish only after the editable scene is live.
		GLengine::Serialization::SceneDocument* openedDocument{ nullptr };
		GLengine::Serialization::LoadPolicy loadPolicy{ GLengine::Serialization::LoadPolicy::RuntimeCompat };
	};
}
