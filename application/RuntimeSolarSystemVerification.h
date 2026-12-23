#pragma once

#include <string>
#include <vector>
#include "scene/solar/SolarSystemScene.h"
#include "application/VfxSolarHost.h"

namespace GLframework
{
	struct AppRuntimeContext;
	class Scene;
	struct PostProcessSettings;
}

namespace GLengine
{
	namespace Serialization
	{
		struct SceneAsset;
	}
}

namespace GL_SOLAR
{
	struct SolarSystemBuildResult;
}

namespace GL_FRAME
{
	struct FrameTime;
}

namespace GL_RUNTIME
{
	struct RuntimeVerificationConfig;

	struct PreparedSolarScene
	{
		std::shared_ptr<GLframework::Scene> scene;
		GL_SOLAR::SolarSystemBuildResult build;
		GL_SOLAR::SolarSystemBuildOptions options;
		VfxSolarHost vfx;
	};

	class RuntimeSolarSystemVerification
	{
	public:
		// Replaces the off-screen scene with the solar-system scene when the
		// verification config asks for it. Must run after scene infrastructure
		// preparation and before probes/stats are reported.
		static void applySolarSystemScene(
			GLframework::AppRuntimeContext& context,
			const RuntimeVerificationConfig& verification
		);

		static void prepareView(GLframework::AppRuntimeContext& context);
		// M0 deterministic replay. The overview capture stays on the old
		// verification path. Follow explicitly enables the ordinary VFX host.
		static bool configureBaselineReplay(bool follow);
		static bool reportBaselineFrame(GLframework::AppRuntimeContext& context);

		// Advances the orbital/spin animation and the orbit camera. Called once
		// per frame with the frame delta, before rendering, so captures stay
		// deterministic. |frameNumber| is 1-based for the frame being rendered;
		// verification pins the animation clock to it so a different number of
		// startup ticks cannot move the stars or the belt by a pixel.
		static void advanceFrame(
			GLframework::AppRuntimeContext& context,
			const RuntimeVerificationConfig& verification,
			float deltaSeconds,
			unsigned int frameNumber,
			const GL_FRAME::FrameTime* time = nullptr
		);

		// M2 T06: finishes the meteor presentation scenario (idempotent).
		static bool finishFrameTimeScenario();

		// Re-enables the renderer's per-pass GPU queries for the solar timing
		// probe. Must run after the PBR pass-profile verification step, which
		// resets the profile to its defaults.
		static void enableGpuTimingProbe(
			GLframework::AppRuntimeContext& context,
			const RuntimeVerificationConfig& verification
		);

		static bool isActive();
		static void deactivate();
		static bool validateSceneState(const GLengine::Serialization::SceneAsset& document,
			GLframework::AppRuntimeContext& context, std::string* error);

		static bool prepareSceneState(const GLengine::Serialization::SceneAsset& document,
			GLframework::AppRuntimeContext& context, PreparedSolarScene& prepared, std::string* error);
		static void adoptSceneState(const GLengine::Serialization::SceneAsset& document,
			GLframework::AppRuntimeContext& context, PreparedSolarScene& prepared);

		// 0 is the sun, 1..N are planets. A live meteor temporarily occupies N+1.
		static int planetCount();
		static int bodyCount();
		static std::string bodyName(int index);
		static int focusedBody();
		static float focusedDistance();

		// index >= 0 focuses that body (0 = sun), -1 returns to the overview.
		static void requestFocus(int index);
		static void requestOverview();
		static void orbitBy(float deltaYawDegrees, float deltaPitchDegrees);
		static void zoomBy(float wheelSteps);

		// Runtime tuning for the focus-flight duration model, exposed by the
		// Solar System panel so the feel can be dialled in without a rebuild.
		static float transitionTravelSecondsPerRatio();
		static void setTransitionTravelSecondsPerRatio(float value);
		static float maxTransitionSeconds();
		static void setMaxTransitionSeconds(float value);
		// Live simulation controls (default 1): animation speed, orbit
		// distance multiplier, and the spacing exponent between planets
		// around Earth.
		static float simulationTimeScale();
		static void setSimulationTimeScale(float value);
		static float orbitRadiusScale();
		static void setOrbitRadiusScale(float value);

		// ISS-009: swap between the compressed demo layout and the real-scale
		// layout (R = 40 * aAU^0.75, r = 1.2 * sqrt(rEarth)). Rebuilds the scene
		// in place, keeps the simulation clock and resets the camera to the
		// overview pose that fits the new layout.
		static void setRealScale(bool enabled);
		static bool realScale();
		static float orbitSpacing();
		static void setOrbitSpacing(float value);

		// Asteroid belt stress case. Enabling it rebuilds the scene (like the
		// real-scale switch); the density slider maps 1.0 to ~1200 rocks.
		static bool beltEnabled();
		static void setBeltEnabled(bool enabled);
		static float beltDensity();
		static void setBeltDensity(float value);
		static bool beltCastShadows();
		static void setBeltCastShadows(bool enabled);
		static int asteroidCount();

		// Post-process controls (solar scene only). The solar profile starts
		// on Reinhard tone mapping so the sun keeps highlight detail, and the
		// panel can retune exposure without touching the PBR scene defaults.
		static float exposure();
		static void setExposure(float value);
		static int toneMappingMode();
		static void setToneMappingMode(int value);

		// VFX solar ejection controls (docs/09 §B/§C). The inspector edits a
		// staged copy of the committed plan; a single edit is one undoable
		// commit, a slider drag previews through the independent preview host
		// and is committed once on release (cancelled on Esc or failure). The
		// outcome previews force a guaranteed impact or escape on a copy and
		// never touch the document or the official simulation.
		struct SolarEjectionValues
		{
			bool enabled = false;
			int seed = 2468;
			int intervalTicks = 1080;
			float fallProbability = 0.5f;
			float sizeRatio = 0.15f;
			float intensity = 1.0f;
		};

		static SolarEjectionValues ejectionValues();
		static bool ejectionCommit(const SolarEjectionValues& values, bool anchorEpoch, std::string* error);
		static bool ejectionPreviewDraft(const SolarEjectionValues& values, bool anchorEpoch, std::string* error);
		static bool ejectionEndDrag(bool commit, std::string* error);
		static bool ejectionBeginOutcomePreview(int mode, std::string* error);
		static void ejectionClosePreview();
		static bool ejectionUndo(std::string* error);
		static bool ejectionRedo(std::string* error);
		static bool ejectionCanUndo();
		static bool ejectionCanRedo();
		static bool ejectionDragging();
		static bool ejectionPreviewActive();
		static int ejectionPreviewMode();
		static std::string ejectionStatus();

		// P1-4: [scene.generator.solar] + [scene.camera] persistence.
		// captureSceneState writes the live generator parameters (options, belt
		// seed, layout factors), the simulation clock and the orbit rig into
		// |document|. applySceneState rebuilds the off-screen scene from the
		// document's generator section and restores the camera rig; it works for
		// a cold load (no solar scene built yet) as well as a reload.
		// loadSolarSceneDocument reads a SceneAsset file and applies it, so the
		// editor open path and the --scene= path share one implementation.
		static bool captureSceneState(
			GLengine::Serialization::SceneAsset& document,
			std::string* error);
		static bool applySceneState(
			const GLengine::Serialization::SceneAsset& document,
			GLframework::AppRuntimeContext& context,
			std::string* error);
		static bool loadSolarSceneDocument(
			GLframework::AppRuntimeContext& context,
			const std::string& path,
			GL_SOLAR::SolarSystemBuildResult* build,
			std::string* error);
	};
}
