#pragma once

// VFX effect system — `--verify-vfx-solar` report entry (task book 06 V03, V04).
//
// Pure CPU: solar ejection planning, RNG v1, the hand-computed reference
// fixture, endpoint sampling, body state, terminal presentation and seek
// reconstruction cases. Prints `VFX check id=V03|V04 case=... passed=yes|no`
// and a final `VFX solar stats:` summary; any failure calls
// RuntimeVerificationOutcome::markFailed().
//
// Wiring note: the entry is called by RuntimeVerificationPreparedSceneLifecycle
// when config.scene.enableVfxSolar is set (same as RuntimeVfxVerification).

namespace GLframework
{
	struct AppRuntimeContext;
}

namespace GL_RUNTIME
{
	struct RuntimeVerificationConfig;

	class RuntimeVfxSolarVerification
	{
	public:
		static void report(GLframework::AppRuntimeContext& context, const RuntimeVerificationConfig& config);
	};
}
