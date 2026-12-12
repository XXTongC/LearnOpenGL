#pragma once

namespace GLframework
{
	struct AppRuntimeContext;
}

namespace GL_RUNTIME
{
	struct RuntimeScenePrepareConfig;

	// P1-6: --scene=<path> load. Reads the .scene document, replaces the engine
	// world content and logs one stats line. A load failure is logged but never
	// aborts the run: the rendering scene stays exactly what the setup pipeline
	// prepared (no render behaviour change).
	void prepareSceneAsset(
		GLframework::AppRuntimeContext& context,
		const RuntimeScenePrepareConfig& config);
}
