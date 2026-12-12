#pragma once

#include <string>

namespace GL_RUNTIME
{
	struct RuntimeApplicationShellConfig;

	// P1-8: project root wiring. --project=<dir> (or TEXT2_PROJECT_ROOT) makes
	// "game:/" virtual scene paths resolvable; without a project root the
	// runtime keeps the pre-P1-8 behaviour (plain file paths only).
	bool initializeProjectPathsFromShellConfig(
		const RuntimeApplicationShellConfig& config,
		std::string* error);

	// Resolves a configured --scene= path: virtual paths go through ProjectPaths
	// (diagnostic error when no project root is initialized), plain paths pass
	// through unchanged.
	bool resolveSceneAssetConfiguredPath(
		const std::string& configuredPath,
		std::string* resolvedPath,
		std::string* error);
}
