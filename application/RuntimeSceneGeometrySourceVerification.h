#pragma once

#include "RuntimeVerificationConfig.h"

namespace GLframework
{
	struct AppRuntimeContext;
}

namespace GL_RUNTIME
{
	// P0-4 acceptance: every procedural Geometry factory must be describable as
	// a GeometrySource record and rebuilt from that record with identical index
	// count and bounds. Runs inside --verify-scene-geometry-source.
	class RuntimeSceneGeometrySourceVerification
	{
	public:
		static void reportPreparedScene(
			GLframework::AppRuntimeContext& context,
			const RuntimeVerificationConfig& config
		);
	};
}
