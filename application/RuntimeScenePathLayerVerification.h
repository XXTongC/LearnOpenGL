#pragma once

#include "RuntimeVerificationConfig.h"

namespace GLframework
{
	struct AppRuntimeContext;
}

namespace GL_RUNTIME
{
	// P0.5 acceptance: project root discovery (marker file), "game:/" virtual paths
	// with escape/case rejection, atomic writes with Backup rotation, stale *.tmp
	// cleanup and content-hashed asset references. Runs inside
	// --verify-scene-path-layer.
	class RuntimeScenePathLayerVerification
	{
	public:
		static void reportPreparedScene(
			GLframework::AppRuntimeContext& context,
			const RuntimeVerificationConfig& config
		);
	};
}
