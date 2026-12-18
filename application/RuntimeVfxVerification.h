#pragma once

// VFX effect system — `--verify-vfx-core` report entry (task book 06 V01,
// V11 recipe resource cases; drives the shared core cases for V02/V06).
//
// Prints one `VFX check id=Vxx case=... passed=yes|no` line per case and a
// final `VFX core stats:` summary. Any failure calls
// RuntimeVerificationOutcome::markFailed() so the process exits non-zero.

namespace GLframework
{
	struct AppRuntimeContext;
}

namespace GL_RUNTIME
{
	struct RuntimeVerificationConfig;

	class RuntimeVfxVerification
	{
	public:
		static void report(GLframework::AppRuntimeContext& context, const RuntimeVerificationConfig& config);
	};
}
