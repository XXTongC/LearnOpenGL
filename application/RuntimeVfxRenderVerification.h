#pragma once

// VFX effect system — `--verify-vfx-render` report (task book 06 V05, V06,
// V07, V08; F5).
//
// Runs against real GL objects created by the runtime: every check executes
// the real CPU view builder and the real additive VfxRenderer (direct render
// target cases) and, for V07, the full Renderer::render() path through the
// MSAA scene colour target. It prints `VFX check id=<V05|V06|V07|V08>
// case=<name> passed=yes|no` lines plus one `VFX render stats:` summary. Any
// failed check marks the shared verification outcome as failed so the process
// exits non-zero.

namespace GLframework
{
	struct AppRuntimeContext;
}

namespace GL_RUNTIME
{
	struct RuntimeVerificationConfig;

	class RuntimeVfxRenderVerification
	{
	public:
		static void report(GLframework::AppRuntimeContext& context, const RuntimeVerificationConfig& config);
	};
}
