#include "RuntimeVerificationPreparedSceneLifecycle.h"

#include "RuntimeEngineWorldVerification.h"
#include "RuntimeImportedAssetVerification.h"
#include "RuntimePBRPassProfileVerification.h"
#include "RuntimePBRPreparedSceneStatsVerification.h"
#include "RuntimePBRSceneProbeVerification.h"
#include "RuntimeSceneGeometrySourceVerification.h"
#include "RuntimeScenePathLayerVerification.h"
#include "RuntimeSolarSystemVerification.h"
#include "RuntimeVerificationConfig.h"
#if __has_include("RuntimeVfxVerification.h")
#include "RuntimeVfxVerification.h"
#endif
#if __has_include("RuntimeVfxRenderVerification.h")
#include "RuntimeVfxRenderVerification.h"
#endif
#if __has_include("RuntimeVfxSolarVerification.h")
#include "RuntimeVfxSolarVerification.h"
#endif
// The editor report is only linked once its translation unit exists on disk;
// combining both guards keeps the build linkable while the author is still
// landing RuntimeVfxEditorVerification.cpp (touch this file afterwards).
#if __has_include("RuntimeVfxEditorVerification.h") && __has_include("RuntimeVfxEditorVerification.cpp")
#include "RuntimeVfxEditorVerification.h"
#endif
#if __has_include("RuntimeVfxPerfVerification.h")
#include "RuntimeVfxPerfVerification.h"
#endif

namespace GL_RUNTIME
{
	void RuntimeVerificationPreparedSceneLifecycle::reportPreparedScene(
		GLframework::AppRuntimeContext& context,
		const RuntimeVerificationConfig& config
	)
	{
		if (!config.enabled)
		{
			return;
		}

		RuntimeSolarSystemVerification::applySolarSystemScene(context, config);
		RuntimeEngineWorldVerification::addVerificationSceneProbes(context, config);
		RuntimePBRSceneProbeVerification::addVerificationSceneProbes(context, config);
		RuntimeImportedAssetVerification::addVerificationSceneProbes(context, config);
		RuntimePBRPassProfileVerification::applyRendererPassProfile(context, config);
		RuntimeSolarSystemVerification::enableGpuTimingProbe(context, config);
		RuntimePBRPreparedSceneStatsVerification::reportPreparedScene(context, config);
		RuntimeEngineWorldVerification::reportPreparedScene(context, config);
		RuntimeSceneGeometrySourceVerification::reportPreparedScene(context, config);
		RuntimeScenePathLayerVerification::reportPreparedScene(context, config);
		RuntimeScenePathLayerVerification::reportProjectRoot(context, config);
		// VFX system phase 1 (docs/vfx-system, V01-V14): each mode is its own
		// process and prints `VFX check id=... case=... passed=yes/no` lines.
#if __has_include("RuntimeVfxVerification.h")
		if (config.scene.enableVfxCore)
		{
			RuntimeVfxVerification::report(context, config);
		}
#endif
#if __has_include("RuntimeVfxRenderVerification.h")
		if (config.scene.enableVfxRender)
		{
			RuntimeVfxRenderVerification::report(context, config);
		}
#endif
#if __has_include("RuntimeVfxSolarVerification.h")
		if (config.scene.enableVfxSolar)
		{
			RuntimeVfxSolarVerification::report(context, config);
		}
#endif
#if __has_include("RuntimeVfxEditorVerification.h") && __has_include("RuntimeVfxEditorVerification.cpp")
		if (config.scene.enableVfxEditor)
		{
			RuntimeVfxEditorVerification::report(context, config);
		}
#endif
#if __has_include("RuntimeVfxPerfVerification.h")
		if (config.scene.enableVfxPerf)
		{
			RuntimeVfxPerfVerification::report(context, config);
		}
#endif
	}
}
