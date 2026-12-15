#pragma once

namespace GLframework
{
	struct AppRuntimeContext;
}

namespace GL_RUNTIME
{
	struct RuntimeScenePrepareConfig;

	// P1-6: --scene=<path> load. Reads the .scene document, replaces the engine
	// world content and logs one stats line. An empty path is a successful
	// no-op. The startup lifecycle treats only strict failures as fatal.
	bool prepareSceneAsset(
		GLframework::AppRuntimeContext& context,
		const RuntimeScenePrepareConfig& config);
}
