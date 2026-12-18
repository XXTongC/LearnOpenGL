#pragma once

// VFX effect system — `--verify-vfx-perf` report (task book 06 V12 perf and
// V14 core/editor lifecycle checks).

namespace GLframework
{
	struct AppRuntimeContext;
}

namespace GL_RUNTIME
{
	struct RuntimeVerificationConfig;

	class RuntimeVfxPerfVerification
	{
	public:
		static void report(GLframework::AppRuntimeContext& context, const RuntimeVerificationConfig& config);
	};
}
