#include "RuntimeSolarSystemVerification.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <iomanip>
#include <memory>
#include <sstream>
#include <vector>

#include "../camera/camera.h"
#include "../camera/perspectiveCamera.h"
#include "../engine/serialization/SceneAsset.h"
#include "../framework/scene.h"
#include "../light/ambientLight.h"
#include "../light/directionalLight.h"
#include "../light/pointLight.h"
#include "../light/spotLight.h"
#include "../scene/solar/OrbitCameraRig.h"
#include "../scene/solar/SolarSceneAdapter.h"
#include "../materials/material.h"
#include "../mesh/mesh.h"
#include "../scene/solar/SolarSystemScene.h"
#include "../renderer/PostProcessSettings.h"
#include "AppRuntimeContext.h"
#include "RuntimeRenderResourceState.h"
#include "RuntimeRendererStateResourceAdapter.h"
#include "../renderer/RendererFramePassProfile.h"
#include "../renderer/renderer.h"
#include "../framework/shader.h"
#include "../materials/MaterialTypes.h"
#include "RuntimeVerificationConfig.h"
#include "VfxPreview.h"
#include "VfxSolarHost.h"
#include "RuntimeFrameTimeScenario.h"
#include "RuntimeWindowLifecycle.h"
#include "RuntimeWindowLifecycleTypes.h"
#include "../engine/frame/FrameTime.h"
#include "../scene/solar/SolarPresentation.h"

namespace
{
	// Distance of the overview framing: the eye sits at (0, 62, 92) looking at
	// the origin, which is what placeOverviewCamera uses.
	constexpr float kOverviewDistance = 111.0f;
	// Yaw/pitch of that same eye position.
	constexpr float kOverviewYawDegrees = 90.0f;
	constexpr float kOverviewPitchDegrees = 34.0f;
	constexpr float kPi = 3.14159265358979323846f;
	constexpr float kMinTransitionSeconds = 0.9f;
	constexpr float kMaxTransitionSeconds = 3.0f;
	// Seconds added per unit of travel ratio (target displacement divided by the
	// framing distance). Without this term a hop between two similar-sized
	// planets used to hit the floor duration even when the target crossed the
	// whole system, which read as a cut instead of a flight.
	constexpr float kTravelRatioCap = 6.0f;
	// Runtime-tunable defaults (see the Solar System panel sliders).
	constexpr float kDefaultTravelSecondsPerRatio = 0.35f;
	constexpr float kDefaultMaxTransitionSeconds = 3.0f;
	// Below this travel ratio the eye never approaches the sun, so the
	// sun-clearance profile must not inflate the radius (that inflation is
	// what made re-clicking the focused body pull back and return).
	constexpr float kSunHoldTravelRatio = 1.2f;
	constexpr float kSunHoldTravelRatioFade = 1.5f;
	// Mid-flight the camera may not scrape the sun: the eye is pushed out to
	// this radius while a planet focus flight is underway.
	constexpr float kSunFlightClearance = 55.0f;
	constexpr float kOrbitDegreesPerPixel = 0.25f;

	// The inspection rig is transient. The normal orbit rig remains the saved
	// view and continues tracking its planet underneath the close-up.
	struct MeteorView
	{
		bool active{ false };
		GL_VFX::Tick emitTick{};
		GL_RUNTIME::PreviewToken preview{};
		GL_SOLAR::OrbitCameraRig rig{};
		// Look back along the orbit at a slight angle to expose the curved tail.
		float yawOffset{ 87.0f };
	};

	const GL_RUNTIME::VfxSolarHost& displayedHost()
	{
		auto& preview = GL_RUNTIME::VfxPreview::instance();
		return preview.previewing() ? *preview.previewHost() : GL_RUNTIME::VfxSolarHost::instance();
	}

	struct SolarCameraRuntime
	{
		bool ready{ false };
		GL_SOLAR::OrbitCameraRig rig{};
		MeteorView meteor{};
		const GL_SOLAR::OrbitCameraRig& visibleRig() const { return meteor.active ? meteor.rig : rig; }
		// -1 = overview, 0 = sun, 1..N = planets (index into bodyName).
		int focusIndex{ -1 };
		bool transitioning{ false };
		float transitionElapsedSeconds{ 0.0f };
		float transitionDurationSeconds{ 1.2f };
		float transitionArcDegrees{ 0.0f };
		float transitionTravelRatio{ 0.0f };
		float travelSecondsPerRatio{ kDefaultTravelSecondsPerRatio };
		float maxTransitionSeconds{ kDefaultMaxTransitionSeconds };
		GL_SOLAR::OrbitCameraRig transitionStart{};
		float desiredYawDegrees{ kOverviewYawDegrees };
		// Commanded yaw measured from the body-to-sun direction, so the
		// framing keeps its intended phase while the body orbits.
		float focusYawOffsetDegrees{ 135.0f };
		float desiredPitchDegrees{ kOverviewPitchDegrees };
	};

	// The solar-system scene is built once during scene preparation and then
	// animated from the frame lifecycle. The builder output lives here so the
	// animation path does not have to search the scene graph every frame.
	struct SolarSystemRuntimeState
	{
		bool active{ false };
		// The World reload projects its own directional and point lights. Put
		// shared objects and profile fields back when leaving a recipe.
		std::weak_ptr<GLframework::DirectionalLight> originalDirection{};
		float directionIntensity{}, spotIntensity{}, ambientIntensity{}, exposure{};
		bool directionShadows{};
		glm::vec3 ambientColor{};
		GLframework::ToneMappingMode toneMapping{};
		bool animationLogged{ false };
		bool beltCullLogged{ false };
		bool orbitFadeLogged{ false };
		int verificationFrameIndex{ 0 };
		bool baselineReplay{ false };
		bool baselineFollow{ false };
		bool baselineCaptureIds{ false };
		int baselineFollowFrames{ 0 };
		std::vector<std::vector<std::size_t>> baselineSourceIds;
		GL_SOLAR::SolarSystemBuildResult build{};
		// Post-process settings owned by AppRuntimeContext; the solar panel
		// edits them through the accessors below.
		GLframework::PostProcessSettings* postProcess{ nullptr };
		GLframework::AppRuntimeContext* context{ nullptr };
		bool realScale{ false };
		bool beltEnabled{ false };
		float beltDensity{ 1.0f };
		bool beltCastShadows{ false };
		// P1-4: the exact options used for the live build, so a save can
		// reproduce it (belt seed + layout factors are not derivable from the
		// built scene).
		GL_SOLAR::SolarSystemBuildOptions options{};
	};

	SolarSystemRuntimeState& runtimeState()
	{
		static SolarSystemRuntimeState state;
		return state;
	}

	SolarCameraRuntime& cameraRuntime()
	{
		static SolarCameraRuntime state;
		return state;
	}

	// ---- M2 T06: meteor presentation scenario state -------------------------
	//
	// One T06 process runs a fixed timeline: nine focus targets -> a fixed
	// emission (impact or escape) -> follow -> end/trail -> F5 rebuild ->
	// re-follow the new flight -> preview for five frames -> idle. One row is
	// recorded per rendered frame for RuntimeFrameTimeScenario, which owns the
	// CSV and the subchecks.
	constexpr std::uint64_t kT06PlanSeed = 2468;
	constexpr int kT06FocusTargets = 9;

	struct FrameTimeScenarioState
	{
		bool active{ false };
		bool smooth{ false };
		bool escape{ false };
		int phase{ 0 }; // 0 focus, 1 follow, 2 end, 3 f5, 4 preview, 5 idle
		int focusCursor{ 0 };
		bool focusRequested{ false };
		int followFrames{ 0 };
		int previewFrames{ 0 };
		int idleFrames{ 0 };
		bool hasFirstPlan{ false };
		std::uint64_t firstPlanKey{ 0 };
		std::int64_t firstEmitTick{ 0 };
		std::int64_t firstDurationTicks{ 0 };
		std::int64_t firstEndTick{ 0 };
		std::int64_t firstRetireTick{ 0 };
		int firstOutcome{ 0 };
		std::uint64_t lastPlanKey{ 0 };
		std::int64_t lastEmitTick{ 0 };
		std::int64_t lastDurationTicks{ 0 };
		std::int64_t lastEndTick{ 0 };
		std::int64_t lastRetireTick{ 0 };
		int lastOutcome{ 0 };
		int listExitCount{ 0 };
		bool listExitRecorded{ false };
		bool f5Rebuilt{ false };
		bool f5RefollowRequested{ false };
		bool f5Refollowed{ false };
		int f5Frames{ 0 };
		bool resetThisFrame{ false };
		double worldTime{ 0.0 };
	};

	FrameTimeScenarioState& frameTimeScenario()
	{
		static FrameTimeScenarioState state;
		return state;
	}

	std::uint64_t t06EventHash(const std::vector<GL_VFX::EffectEvent>& events)
	{
		std::uint64_t hash = 14695981039346656037ull;
		auto mix = [&hash](std::uint64_t value)
		{
			for (int i = 0; i < 8; ++i)
			{
				hash ^= (value >> (i * 8)) & 0xFFull;
				hash *= 1099511628211ull;
			}
		};
		for (const auto& event : events)
		{
			mix(static_cast<std::uint64_t>(event.kind) + 1u);
			mix(static_cast<std::uint64_t>(event.id.sessionGeneration));
			mix(static_cast<std::uint64_t>(event.id.slot));
			mix(static_cast<std::uint64_t>(event.id.slotGeneration));
			mix(static_cast<std::uint64_t>(event.tick));
			mix(static_cast<std::uint64_t>(event.reason) + 1u);
		}
		return hash;
	}

	const char* t06PhaseName(int phase)
	{
		switch (phase)
		{
		case 0: return "focus";
		case 1: return "follow";
		case 2: return "end";
		case 3: return "f5";
		case 4: return "preview";
		default: return "idle";
		}
	}

	// Build options come from the runtime state so every rebuild path (layout
	// switch, belt density, verification config) uses the same source.
	GL_SOLAR::SolarSystemBuildOptions buildOptionsFromState()
	{
		const auto& state = runtimeState();
		auto options = state.options;
		options.realScale = state.realScale;
		options.beltEnabled = state.beltEnabled;
		options.beltDensity = state.beltDensity;
		options.beltCastShadows = state.beltCastShadows;
		return options;
	}

	float wrapDegrees(float degrees)
	{
		float wrapped = std::fmod(degrees, 360.0f);
		if (wrapped < 0.0f)
		{
			wrapped += 360.0f;
		}
		return wrapped;
	}

	float shortestAngleDelta(float fromDegrees, float toDegrees)
	{
		float delta = std::fmod(toDegrees - fromDegrees, 360.0f);
		if (delta > 180.0f)
		{
			delta -= 360.0f;
		}
		else if (delta < -180.0f)
		{
			delta += 360.0f;
		}
		return delta;
	}

	glm::vec3 bodyPosition(int index)
	{
		const auto& build = runtimeState().build;
		if (index <= 0 || index > static_cast<int>(build.planets.size()))
		{
			return glm::vec3{ 0.0f };
		}
		return build.planets[static_cast<std::size_t>(index - 1)].position;
	}

	// Canonical framing for a focused body: the camera sits `offsetDegrees`
	// away from the body-to-sun direction. Around 135 degrees the terminator
	// crosses the disc, so the lit hemisphere and the night lights share the
	// frame instead of one of them falling off the limb.
	float canonicalFocusYaw(int index, float offsetDegrees)
	{
		const glm::vec3 body = bodyPosition(index);
		const glm::vec3 toSun = glm::normalize(glm::vec3{ 0.0f } - body);
		return wrapDegrees(glm::degrees(std::atan2(toSun.z, toSun.x)) + offsetDegrees);
	}

	// C2 ease: velocity and acceleration both reach zero at the ends, which
	// removes the visible jolt that a plain smoothstep has on long swings.
	float smootherStep(float t)
	{
		return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f);
	}

	glm::vec3 rigViewDirection(const GL_SOLAR::OrbitCameraRig& rig)
	{
		const glm::vec3 offset = GL_SOLAR::rigEyePosition(rig) - rig.target;
		const float length = glm::length(offset);
		if (length < 1e-4f)
		{
			return glm::vec3{ 0.0f, 0.0f, 1.0f };
		}
		return offset / length;
	}

	// Quadratic Bezier control point: bulges the look-at path away from the
	// system centre so the camera arcs around the sun instead of cutting
	// straight through it.
	glm::vec3 arcControlPoint(const glm::vec3& from, const glm::vec3& to)
	{
		const glm::vec3 span = to - from;
		const float spanLength = glm::length(span);
		const glm::vec3 midpoint = (from + to) * 0.5f;
		if (spanLength < 1e-4f)
		{
			return midpoint;
		}

		glm::vec3 outward = midpoint;
		if (glm::length(outward) < 1e-3f)
		{
			// Targets mirror each other across the sun: bulge sideways.
			outward = glm::cross(span, glm::vec3{ 0.0f, 1.0f, 0.0f });
			if (glm::length(outward) < 1e-3f)
			{
				outward = glm::vec3{ 0.0f, 1.0f, 0.0f };
			}
		}
		outward = glm::normalize(outward);
		return midpoint + outward * (0.25f * spanLength);
	}

	glm::vec3 quadraticBezier(
		const glm::vec3& from,
		const glm::vec3& control,
		const glm::vec3& to,
		float t
	)
	{
		const float inverse = 1.0f - t;
		return inverse * inverse * from + 2.0f * inverse * t * control + t * t * to;
	}

	// Long trips get more time; short hops stay snappy. The travel term is what
	// keeps a Mars -> Jupiter hop from finishing in the floor duration just
	// because both framings happen to be about the same distance away.
	float travelRatioFor(float travelDistance, float startDistance, float endDistance)
	{
		const float framing = std::max(0.5f * (startDistance + endDistance), 1.0f);
		return std::min(travelDistance / framing, kTravelRatioCap);
	}

	float transitionDurationSeconds(
		float arcDegrees,
		float startDistance,
		float endDistance,
		float travelRatio,
		float secondsPerRatio,
		float maxSeconds
	)
	{
		const float distanceRatio =
			std::max(endDistance, 1e-3f) / std::max(startDistance, 1e-3f);
		const float zoomTerm = std::fabs(std::log2(distanceRatio));
		const float upper = std::max(maxSeconds, kMinTransitionSeconds);
		return std::clamp(
			0.45f + 0.005f * arcDegrees + 0.35f * zoomTerm
				+ secondsPerRatio * travelRatio,
			kMinTransitionSeconds,
			upper
		);
	}

	// Mid-flight pull-back: small swings are unaffected, wide swings rise to
	// 1.9x the interpolated distance so the whole system stays readable.
	float transitionHumpScale(float arcDegrees, float travelRatio, float t)
	{
		// Wide swings and long translations both pull the eye back so the whole
		// system stays readable while the target crosses the frame.
		const float swing = std::clamp(
			std::max(arcDegrees / 90.0f, travelRatio / 3.0f),
			0.0f,
			1.0f
		);
		return 1.0f + 0.9f * swing * std::sin(kPi * t);
	}

	int findBodyIndex(const std::string& name)
	{
		const auto& build = runtimeState().build;
		for (std::size_t index = 0; index < build.planets.size(); ++index)
		{
			if (build.planets[index].name == name)
			{
				return static_cast<int>(index) + 1;
			}
		}
		return -1;
	}

	float bodyRadius(int index)
	{
		const auto& build = runtimeState().build;
		if (index <= 0)
		{
			return build.sunRadius;
		}
		if (index > static_cast<int>(build.planets.size()))
		{
			return 1.0f;
		}
		return build.planets[static_cast<std::size_t>(index - 1)].displayRadius;
	}

	GL_SOLAR::OrbitCameraRig destinationRig()
	{
		auto& camera = cameraRuntime();
		GL_SOLAR::OrbitCameraRig destination = camera.rig;
		destination.yawDegrees = wrapDegrees(camera.desiredYawDegrees);
		destination.pitchDegrees = std::clamp(camera.desiredPitchDegrees, -85.0f, 85.0f);

		if (camera.focusIndex >= 0)
		{
			const glm::vec3 target = bodyPosition(camera.focusIndex);
			const float radius = bodyRadius(camera.focusIndex);
			destination.target = target;
			destination.distance = std::clamp(
				std::max(radius * 6.0f, 0.5f),
				destination.minDistance,
				destination.maxDistance
			);
		}
		else
		{
			destination.target = glm::vec3{ 0.0f };
			// The real-scale layout keeps the camera outside Neptune's orbit,
			// so the overview distance comes from the build result.
			const float overviewDistance = runtimeState().build.overviewDistance;
			destination.distance = std::clamp(
				overviewDistance > 0.0f ? overviewDistance : kOverviewDistance,
				destination.minDistance,
				destination.maxDistance
			);
		}
		return destination;
	}

	void configureSunLighting(GLframework::AppRuntimeContext& context)
	{
		auto& cameraLights = context.cameraLights;
		auto& state = runtimeState();
		if (!cameraLights.lightDefaultsCaptured)
		{
			cameraLights.defaultDirLight = cameraLights.dirLight;
			cameraLights.defaultPointLights = cameraLights.pointLights;
			cameraLights.lightDefaultsCaptured = true;
		}
		if (!state.active)
		{
			state.originalDirection = cameraLights.dirLight;
			if (cameraLights.dirLight)
			{
				state.directionIntensity = cameraLights.dirLight->getIntensity();
				state.directionShadows = cameraLights.dirLight->getCastShadow();
			}
			if (cameraLights.spotLight) state.spotIntensity = cameraLights.spotLight->getIntensity();
			if (cameraLights.ambientLight)
			{
				state.ambientColor = cameraLights.ambientLight->getColor();
				state.ambientIntensity = cameraLights.ambientLight->getIntensity();
			}
			state.exposure = context.profiles.postProcessSettings().exposure;
			state.toneMapping = context.profiles.postProcessSettings().toneMappingMode;
		}

		auto sunLight = std::make_shared<GLframework::PointLight>();
		sunLight->setName("Sun Light");
		sunLight->setPosition({ 0.0f, 0.0f, 0.0f });
		// The PBR diffuse BRDF carries a 1/pi factor, so the analytical sun
		// needs a brighter irradiance than the old Lambert path to keep the
		// same albedo read.
		sunLight->setColor({ 6.0f, 5.76f, 5.40f });
		sunLight->setIntensity(1.0f);
		sunLight->setSpecularIntensity(0.0f);
		// Constant attenuation: the compressed solar-system table is not
		// physically scaled, so inverse-square falloff would leave the outer
		// planets black. The terminator still comes from the per-fragment
		// light direction, which is what this test project exercises.
		sunLight->setK(0.0f, 0.0f, 1.0f);
		cameraLights.pointLights.assign(1, sunLight);

		if (cameraLights.dirLight)
		{
			cameraLights.dirLight->setIntensity(0.0f);
			// Nothing in this scene is lit by it, so skip its CSM passes as well.
			cameraLights.dirLight->setCastShadow(false);
		}
		if (cameraLights.spotLight)
		{
			cameraLights.spotLight->setIntensity(0.0f);
		}
		if (cameraLights.ambientLight)
		{
			cameraLights.ambientLight->setColor({ 0.32f, 0.32f, 0.36f });
			cameraLights.ambientLight->setIntensity(1.0f);
		}
	}

	void placeInitialCamera(
		GLframework::AppRuntimeContext& context,
		const GL_RUNTIME::RuntimeSolarSystemVerificationConfig& solar
	)
	{
		Camera* camera = context.cameraLights.camera;
		if (!camera)
		{
			return;
		}

		camera->mNear = 0.1f;
		camera->mFar = 6000.0f;
		glm::vec3 initialTarget{ 0.0f };
		if (solar.earthFocus)
		{
			GL_SOLAR::placeEarthFocusCamera(*camera);
			initialTarget = bodyPosition(findBodyIndex("Earth"));
		}
		else if (solar.jupiterFocus)
		{
			GL_SOLAR::placeJupiterFocusCamera(*camera);
			initialTarget = bodyPosition(findBodyIndex("Jupiter"));
		}
		else if (solar.saturnFocus)
		{
			GL_SOLAR::placeSaturnFocusCamera(*camera);
			initialTarget = bodyPosition(findBodyIndex("Saturn"));
		}
		else
		{
			// The real-scale layout needs a much wider overview shot.
			GL_SOLAR::placeOverviewCamera(*camera, runtimeState().build.overviewDistance);
		}

		auto& rig = cameraRuntime();
		rig.rig = GL_SOLAR::rigFromCamera(*camera, initialTarget);
		rig.rig.minDistance = 0.5f;
		rig.rig.maxDistance = 6000.0f;
		rig.desiredYawDegrees = rig.rig.yawDegrees;
		rig.desiredPitchDegrees = rig.rig.pitchDegrees;
		rig.focusIndex = solar.earthFocus
			? findBodyIndex("Earth")
			: (solar.jupiterFocus
				? findBodyIndex("Jupiter")
				: (solar.saturnFocus ? findBodyIndex("Saturn") : -1));
		rig.transitioning = false;
		rig.ready = true;
	}

	void updateCamera(GLframework::AppRuntimeContext& context, float deltaSeconds)
	{
		auto& cameraState = cameraRuntime();
		Camera* camera = context.cameraLights.camera;
		if (!cameraState.ready || !camera)
		{
			return;
		}

		if (cameraState.transitioning)
		{
			cameraState.transitionElapsedSeconds += deltaSeconds;
			const float duration = std::max(cameraState.transitionDurationSeconds, 0.05f);
			const float rawT = std::clamp(
				cameraState.transitionElapsedSeconds / duration,
				0.0f,
				1.0f
			);
			const float smoothT = smootherStep(rawT);
			// The body keeps orbiting during the flight, so re-aim the
			// commanded yaw at its live sun angle; otherwise the settled view
			// drifts toward the day side by the angle swept during the flight.
			if (cameraState.focusIndex > 0)
			{
				cameraState.desiredYawDegrees = canonicalFocusYaw(cameraState.focusIndex, cameraState.focusYawOffsetDegrees);
			}
			const GL_SOLAR::OrbitCameraRig start = cameraState.transitionStart;
			// Recomputed every frame: the destination body keeps orbiting while
			// the transition runs, so the camera follows it instead of aiming at
			// a stale position.
			const GL_SOLAR::OrbitCameraRig destination = destinationRig();
			auto& rig = cameraState.rig;

			// Look-at target travels a Bezier arc around the sun and settles
			// before the final dolly, so the approach already frames the body
			// instead of dragging the sun across the screen.
			const float targetT = smootherStep(std::min(1.0f, smoothT / 0.8f));
			rig.target = quadraticBezier(
				start.target,
				arcControlPoint(start.target, destination.target),
				destination.target,
				targetT
			);

			// Distance is interpolated in log space (uniform perceived dolly)
			// and then multiplied by the mid-flight pull-back.
			const float startLog = std::log(std::max(start.distance, 1e-3f));
			const float endLog = std::log(std::max(destination.distance, 1e-3f));
			const float baseDistance = std::exp(startLog + (endLog - startLog) * smoothT);
			const float pulledBack = baseDistance
				* transitionHumpScale(
					cameraState.transitionArcDegrees,
					cameraState.transitionTravelRatio,
					smoothT
				);
			rig.distance = std::clamp(pulledBack, rig.minDistance, rig.maxDistance);

			rig.yawDegrees = wrapDegrees(
				start.yawDegrees
				+ shortestAngleDelta(start.yawDegrees, destination.yawDegrees) * smoothT
			);
			rig.pitchDegrees = start.pitchDegrees
				+ (destination.pitchDegrees - start.pitchDegrees) * smoothT;

			// Planet flights would otherwise scrape the sun, because the focus
			// pose sits on the sun-facing side. Hold the eye at a safe solar
			// radius for most of the flight, then dive in along the final radial
			// during the last stretch. Both endpoints keep their exact radius,
			// so the start pose and the final framing are unchanged.
			if (cameraState.focusIndex > 0)
			{
				// Only long hops that cross the system need the radial hold.
				// Local moves (including re-clicking the focused body) must keep
				// their current radius, otherwise the camera pulls back to the
				// clearance radius and dives in again for no reason.
				const float holdBlend = smootherStep(std::clamp(
					(cameraState.transitionTravelRatio - kSunHoldTravelRatio)
						/ kSunHoldTravelRatioFade,
					0.0f,
					1.0f
				));
				const float startRadius = glm::length(GL_SOLAR::rigEyePosition(start));
				const float endRadius = glm::length(GL_SOLAR::rigEyePosition(destination));
				const float holdRadius = std::max(endRadius, kSunFlightClearance);
				const float diveStart = 0.85f;
				const glm::vec3 eye = GL_SOLAR::rigEyePosition(rig);
				const float radial = glm::length(eye);
				float profileRadius = holdRadius;
				if (smoothT < diveStart)
				{
					profileRadius = startRadius
						+ (holdRadius - startRadius) * smootherStep(smoothT / diveStart);
				}
				else
				{
					profileRadius = holdRadius
						+ (endRadius - holdRadius) * smootherStep((smoothT - diveStart) / (1.0f - diveStart));
				}
				const float radiusGoal = radial + (profileRadius - radial) * holdBlend;
				if (holdBlend > 0.0f && radial > 1e-3f && radial < radiusGoal)
				{
					const glm::vec3 shaped = eye * (radiusGoal / radial);
					const glm::vec3 offset = shaped - rig.target;
					const float shapedDistance = std::max(glm::length(offset), 1e-4f);
					rig.distance = std::clamp(shapedDistance, rig.minDistance, rig.maxDistance);
					rig.pitchDegrees = glm::degrees(std::asin(std::clamp(
						offset.y / shapedDistance,
						-1.0f,
						1.0f
					)));
					rig.yawDegrees = wrapDegrees(glm::degrees(std::atan2(offset.z, offset.x)));
				}
			}

			if (rawT >= 1.0f)
			{
				cameraState.transitioning = false;
				rig = destination;
				const glm::vec3 settledEye = GL_SOLAR::rigEyePosition(rig);
				const glm::vec3 toEyeDir = glm::normalize(settledEye - rig.target);
				const glm::vec3 toSunDir = glm::normalize(glm::vec3{ 0.0f } - rig.target);
				const float sunAngle = glm::degrees(std::acos(std::clamp(
					glm::dot(toEyeDir, toSunDir), -1.0f, 1.0f)));
				std::cout << "Solar focus settled: target=(" << rig.target.x << ","
					<< rig.target.y << "," << rig.target.z << ") yaw=" << rig.yawDegrees
					<< " pitch=" << rig.pitchDegrees << " distance=" << rig.distance
					<< " sunAngle=" << sunAngle << std::endl;
			}
		}
		else if (cameraState.focusIndex >= 0)
		{
			// Keep the focused body centered while it orbits.
			cameraState.rig.target = bodyPosition(cameraState.focusIndex);
		}

		auto& meteor = cameraState.meteor;
		if (meteor.active)
		{
			const auto& host = displayedHost();
			const auto* plan = host.liveBodyPlan();
			// A long frame can skip the entire gap and land on a new flight.
			if (!plan || plan->emitTick != meteor.emitTick
				|| meteor.preview != GL_RUNTIME::VfxPreview::instance().token())
			{
				meteor.active = false;
			}
			else
			{
				// M2: smooth presentation samples the continuous anchor of the
				// same flight plan (u from the world clock); exact keeps the
				// integer SolarFlight::bodyPosition formula.
				GL_VFX::Vec3 presented{};
				bool havePosition = false;
				if (frameTimeScenario().active && frameTimeScenario().smooth)
				{
					const double u = GL_SOLAR::continuousTick(frameTimeScenario().worldTime,
						host.clockOriginSeconds(), host.clockOriginTick());
					const GL_SOLAR::FlightAnchor anchor = GL_SOLAR::anchorAtTick(*plan, u);
					if (anchor.valid)
					{
						presented = anchor.position;
						havePosition = true;
					}
				}
				else
				{
					const auto position = GL_SOLAR::SolarFlight(*plan).bodyPosition(host.currentTick());
					if (position)
					{
						presented = position.value;
						havePosition = true;
					}
				}
				if (havePosition)
				{
					const auto& p = presented;
					meteor.rig.target = glm::vec3(p.x, p.y, p.z);
					// Keep the user's viewing angle relative to the orbit.
					const float radial = static_cast<float>(std::atan2(p.z - plan->sunCenter.z, p.x - plan->sunCenter.x));
					meteor.rig.yawDegrees = wrapDegrees(glm::degrees(radial) + meteor.yawOffset);
				}
				else meteor.active = false;
			}
		}
		GL_SOLAR::applyRigToCamera(cameraState.visibleRig(), *camera);
	}

	// VFX solar ejection inspector state (task book 09 §C). The undo/redo
	// stacks hold committed EjectionSettings values (the host is the single
	// source of truth while the scene is alive); the drag fields hold the
	// staged baseline/draft while a slider is being dragged through the
	// independent preview host. The preview mode tracks the outcome preview
	// ("impact" / "escape") opened from the panel so Esc/Exit can close it.
	struct SolarEjectionEditingState
	{
		std::vector<GL_SOLAR::EjectionSettings> undo{};
		std::vector<GL_SOLAR::EjectionSettings> redo{};
		bool dragging{ false };
		GL_SOLAR::EjectionSettings dragBaseline{};
		GL_SOLAR::EjectionSettings dragDraft{};
		GL_RUNTIME::PreviewToken dragToken{};
		bool dragAnchorEpoch{ false };
		int previewMode{ -1 };
		std::string status{};
		std::uint64_t sceneGeneration{ 0 };
	};

	SolarEjectionEditingState& ejectionEditing()
	{
		static SolarEjectionEditingState state;
		return state;
	}

	GL_VFX::Tick ejectionNowTick()
	{
		return GL_RUNTIME::VfxSolarHost::instance().tickAt(runtimeState().build.simulationTimeSeconds);
	}

	void resetEjectionEditing()
	{
		auto& edit = ejectionEditing();
		++edit.sceneGeneration;
		edit.undo.clear();
		edit.redo.clear();
		edit.dragging = false;
		edit.dragBaseline = GL_SOLAR::EjectionSettings{};
		edit.dragDraft = GL_SOLAR::EjectionSettings{};
		edit.dragToken = GL_RUNTIME::PreviewToken{};
		edit.dragAnchorEpoch = false;
		edit.previewMode = -1;
		edit.status.clear();
	}
}

namespace GL_RUNTIME
{
	// Rebuilds the solar scene in place, keeping the simulation phase and the
	// live tuning values. |resetView| restores the overview pose (used by the
	// layout switch); otherwise the current orbit pose is kept so a density
	// change does not yank the camera away from a focused body.
	static void rebuildSolarScene(bool resetView, bool reanchorEjection);

	// M2 T06: drives one frame of the meteor presentation scenario (state
	// machine, host advance, camera update and one evidence row).
	static void runFrameTimeScenario(
		GLframework::AppRuntimeContext& context,
		const RuntimeVerificationConfig& verification,
		const GL_FRAME::FrameTime& time,
		unsigned int frameNumber
	);

	static void rebuildSolarScene(bool resetView, bool reanchorEjection)
	{
		auto& state = runtimeState();
		if (!state.active || state.context == nullptr)
		{
			return;
		}

		GLframework::AppRuntimeContext& context = *state.context;
		auto renderer = context.renderResources.renderer();
		if (!renderer)
		{
			return;
		}

		// Keep the simulation phase so a rebuild does not reset the planets.
		const float simulationTime = state.build.simulationTimeSeconds;
		const float timeScale = state.build.timeScale;
		const float orbitRadiusScale = state.build.orbitRadiusScale;
		const float orbitSpacing = state.build.orbitSpacing;

		auto scene = std::make_shared<GLframework::Scene>();
		scene->setName("Solar System Scene");
		context.renderResources.sceneOffScreen() = scene;

		state.options = buildOptionsFromState();
		GL_SOLAR::SolarSystemBuildResult build = GL_SOLAR::buildSolarSystem(
			*renderer,
			*scene,
			state.options
		);
		build.simulationTimeSeconds = simulationTime;
		build.timeScale = timeScale;
		build.orbitRadiusScale = orbitRadiusScale;
		build.orbitSpacing = orbitSpacing;
		state.build = build;

		// VFX ejection follows the rebuilt geometry (09 §C): a layout, belt
		// density or scale rebuild cancels the old flight and re-anchors the
		// committed plan at the current tick; a pure shadow-toggle rebuild keeps
		// the epoch. A disabled / absent plan simply keeps the host idle.
		{
			GL_SOLAR::EjectionSettings committed = VfxSolarHost::instance().committedSettings();
			if (committed.present && committed.enabled && reanchorEjection)
			{
				committed.epochTick = VfxSolarHost::instance().tickAt(build.simulationTimeSeconds);
			}
			const GL_VFX::Result<void> vfx = VfxSolarHost::instance().applySceneState(
				committed,
				state.build,
				state.beltEnabled,
				state.build.simulationTimeSeconds,
				state.options.beltSeed, true);
			if (!vfx)
			{
				std::cout << "VFX solar host: " << vfx.error.toString() << std::endl;
			}
		}

		auto& cameraState = cameraRuntime();
		if (resetView || reanchorEjection || !state.beltEnabled)
		{
			cameraState.meteor.active = false;
		}
		cameraState.transitioning = false;
		cameraState.transitionElapsedSeconds = 0.0f;
		cameraState.transitionDurationSeconds = 0.0f;
		if (resetView)
		{
			GL_SOLAR::OrbitCameraRig fresh{};
			fresh.distance = build.overviewDistance;
			fresh.minDistance = 0.05f;
			fresh.maxDistance = 20000.0f;
			cameraState.rig = fresh;
			cameraState.focusIndex = -1;
			cameraState.desiredYawDegrees = kOverviewYawDegrees;
			cameraState.desiredPitchDegrees = kOverviewPitchDegrees;
		}
		else if (cameraState.focusIndex > 0)
		{
			cameraState.rig.target = bodyPosition(cameraState.focusIndex);
		}
		else
		{
			cameraState.focusIndex = -1;
			cameraState.rig.distance = build.overviewDistance;
		}

		std::cout << GL_SOLAR::formatSolarSystemStats(build) << std::endl;
	}

	// ---- M2 T06: meteor presentation scenario --------------------------------
	//
	// One T06 process runs a fixed 90 Hz timeline (worldTime = frame / 90,
	// tick = floor(2 * frame / 3 + 0.5), u = worldTime * 60 = 2 * frame / 3):
	//
	//   frames    1.. 729  focus   nine 0.9 s focus flights; the next target is
	//                              requested only after the previous flight has
	//                              settled, so the block takes 9 * 81 frames
	//   frames  730..1179  follow  follow the fixed seed-2468 flight (emit 55,
	//                              end 789, retire 849) from tick 487
	//   frames 1180..1281  end     tick 787..854: the anchor matches the body
	//                              while the flight lives; from endTick on the
	//                              frozen trail only decays (no anchor, no core)
	//   frames 1282..2400  f5      F5 rebuild re-anchors the plan at tick 855;
	//                              the new flight (emit 910, end 1644, retire
	//                              1704) is followed from frame 1365
	//   frames 2401..2405  preview five frames of the forced outcome preview
	//                              (the official clock is frozen while previewing)
	//   frames 2406..2600  idle    the clock resumes after the preview
	//
	// The scenario owns the deterministic 1/90 s simulation step, the camera
	// requests and the evidence row; RuntimeFrameTimeScenario owns the CSV and
	// the eight subchecks.

	namespace
	{
		constexpr unsigned int kT06F5Frame = 1282;
		constexpr unsigned int kT06PreviewFirstFrame = 2401;
		constexpr unsigned int kT06PreviewFrames = 5;
		constexpr double kT06ViewportWidth = 1280.0;
		constexpr double kT06ViewportHeight = 720.0;

		struct T06Projected
		{
			bool valid{ false };
			double x{ 0.0 };
			double y{ 0.0 };
		};

		T06Projected t06Project(GLframework::AppRuntimeContext& context, const GL_VFX::Vec3& position)
		{
			T06Projected out{};
			Camera* camera = context.cameraLights.camera;
			if (camera == nullptr)
			{
				return out;
			}
			const glm::mat4 view = camera->getViewMatrix();
			const glm::mat4 projection = camera->getProjectionMatrix();
			const glm::vec4 clip = projection * view * glm::vec4(
				static_cast<float>(position.x),
				static_cast<float>(position.y),
				static_cast<float>(position.z),
				1.0f);
			if (!(clip.w > 1e-6f) || !std::isfinite(clip.x) || !std::isfinite(clip.y) || !std::isfinite(clip.w))
			{
				return out;
			}
			const double ndcX = static_cast<double>(clip.x / clip.w);
			const double ndcY = static_cast<double>(clip.y / clip.w);
			if (!std::isfinite(ndcX) || !std::isfinite(ndcY))
			{
				return out;
			}
			out.valid = true;
			out.x = (ndcX * 0.5 + 0.5) * kT06ViewportWidth;
			out.y = (ndcY * 0.5 + 0.5) * kT06ViewportHeight;
			return out;
		}

		GL_VFX::Vec3 t06Vec3(const glm::vec3& value)
		{
			return GL_VFX::Vec3{ static_cast<double>(value.x), static_cast<double>(value.y), static_cast<double>(value.z) };
		}

		void t06SetVec3(double (&out)[3], const GL_VFX::Vec3& value)
		{
			out[0] = value.x;
			out[1] = value.y;
			out[2] = value.z;
		}
	}

	static void runFrameTimeScenario(
		GLframework::AppRuntimeContext& context,
		const RuntimeVerificationConfig& verification,
		const GL_FRAME::FrameTime& time,
		unsigned int frameNumber
	)
	{
		(void)verification;
		auto& state = runtimeState();
		auto& cameraState = cameraRuntime();
		auto& scenario = frameTimeScenario();
		auto& host = VfxSolarHost::instance();
		const auto& request = RuntimeFramePipelineVerification::request();
		const bool smooth = request.sampling == "smooth";
		const bool escape = request.frameTimeOutcome == "escape";

		if (frameNumber == 1u)
		{
			RuntimeFrameTimeScenario::begin(request);
			scenario = FrameTimeScenarioState{};
			scenario.active = true;
			scenario.smooth = smooth;
			scenario.escape = escape;
			scenario.phase = 0;
			// Every focus flight is forced to the shortest transition (0.9 s =
			// 81 frames at 90 Hz) so the nine-target block fits before the
			// first flight ends.
			cameraState.maxTransitionSeconds = 0.9f;
			cameraState.transitioning = false;
			cameraState.transitionElapsedSeconds = 0.0f;
			cameraState.transitionDurationSeconds = 0.0f;
			// Anchor the fixed seed-2468 plan at the current epoch tick (0):
			// emit 55, end 789, retire 849. The requested ending is forced
			// through the fall probability so the first plan already has it.
			RuntimeSolarSystemVerification::SolarEjectionValues values = RuntimeSolarSystemVerification::ejectionValues();
			values.enabled = true;
			values.seed = static_cast<int>(kT06PlanSeed);
			values.fallProbability = escape ? 0.0f : 1.0f;
			std::string error;
			if (!RuntimeSolarSystemVerification::ejectionCommit(values, true, &error))
			{
				std::cout << "T06 ejection commit failed: " << error << std::endl;
			}
		}

		scenario.resetThisFrame = false;
		scenario.worldTime = time.worldTime;

		const bool previewActive = VfxPreview::instance().active();
		const bool paused = time.paused || previewActive;

		if (!paused)
		{
			// 1. Deterministic simulation advance: worldTime = frame / 90.
			const float timeScale = state.build.timeScale > 0.0f ? state.build.timeScale : 1.0f;
			state.build.deterministicTime = true;
			state.build.deterministicTimeSeconds = static_cast<float>(time.worldTime / static_cast<double>(timeScale));
			GL_SOLAR::advanceSolarBodies(state.build, static_cast<float>(time.gameDt));

			// 2. F5: rebuild the scene at tick 855. The rebuild keeps the
			//    simulation phase and re-anchors the committed plan at the
			//    current tick (epoch 855 -> emit 910, end 1644, retire 1704).
			if (frameNumber == kT06F5Frame)
			{
				rebuildSolarScene(false, true);
				scenario.f5Rebuilt = true;
				scenario.resetThisFrame = true;
				auto& fresh = runtimeState().build;
				const float freshScale = fresh.timeScale > 0.0f ? fresh.timeScale : 1.0f;
				fresh.deterministicTime = true;
				fresh.deterministicTimeSeconds = static_cast<float>(time.worldTime / static_cast<double>(freshScale));
				GL_SOLAR::advanceSolarBodies(fresh, 0.0f);
			}

			// 3. Step the official host to this frame's tick.
			host.advance(state.build, state.beltEnabled, &context);

			// 4. Phase machine and camera requests. Requests happen before
			//    updateCamera so the same frame already follows the new target.
			if (scenario.phase == 4)
			{
				// First frame after the preview: the clock resumes; idle.
				scenario.phase = 5;
			}
			if (scenario.phase == 5)
			{
				++scenario.idleFrames;
			}
			else if (scenario.focusCursor < kT06FocusTargets || (scenario.phase == 0 && cameraState.transitioning))
			{
				scenario.phase = 0;
				if (!cameraState.transitioning && scenario.focusCursor < kT06FocusTargets)
				{
					RuntimeSolarSystemVerification::requestFocus(scenario.focusCursor);
					++scenario.focusCursor;
				}
			}
			else if (!scenario.hasFirstPlan || time.tick < scenario.firstEndTick - 2)
			{
				scenario.phase = 1;
				++scenario.followFrames;
				if (!cameraState.meteor.active && host.liveBodyPlan() != nullptr)
				{
					RuntimeSolarSystemVerification::requestFocus(RuntimeSolarSystemVerification::planetCount() + 1);
				}
			}
			else if (time.tick < scenario.firstRetireTick + 6)
			{
				scenario.phase = 2;
			}
			else
			{
				scenario.phase = 3;
				++scenario.f5Frames;
				if (scenario.f5Rebuilt && !cameraState.meteor.active && host.liveBodyPlan() != nullptr)
				{
					RuntimeSolarSystemVerification::requestFocus(RuntimeSolarSystemVerification::planetCount() + 1);
					scenario.f5RefollowRequested = true;
				}
			}

			// 5. Camera: transitions, focus tracking, meteor follow, smooth anchor.
			updateCamera(context, static_cast<float>(time.gameDt));

			// 6. Frame 2400: leave the meteor view and start the five-frame
			//    outcome preview; the official clock freezes from frame 2401.
			if (frameNumber == kT06PreviewFirstFrame - 1u)
			{
				RuntimeSolarSystemVerification::requestFocus(-1);
				std::string error;
				if (!RuntimeSolarSystemVerification::ejectionBeginOutcomePreview(escape ? 1 : 0, &error))
				{
					std::cout << "T06 outcome preview failed: " << error << std::endl;
				}
			}

			// 7. Freeze this frame's VFX snapshot (also publishes the smooth anchor).
			host.beginFrame(frameNumber);
		}
		else
		{
			scenario.phase = 4;
			++scenario.previewFrames;
			if (frameNumber == kT06PreviewFirstFrame + kT06PreviewFrames - 1u)
			{
				// Last preview frame: close the preview so the clock resumes on
				// the next frame.
				RuntimeSolarSystemVerification::ejectionClosePreview();
			}
		}

		// ---- evidence row -------------------------------------------------
		FrameTimeScenarioFrame row{};
		row.frameId = frameNumber;
		row.paused = paused;
		row.clamped = time.clamped;
		row.rawElapsedNs = time.rawElapsed;
		row.gameDt = time.gameDt;
		row.worldTime = time.worldTime;
		row.tick = time.tick;
		row.reset = time.reset || scenario.resetThisFrame;
		row.phase = t06PhaseName(scenario.phase);
		row.view = cameraState.meteor.active ? 1 : 0;
		row.focusIndex = cameraState.focusIndex;
		row.meteorActive = cameraState.meteor.active;
		row.previewActive = VfxPreview::instance().active();

		const double u = smooth
			? GL_SOLAR::continuousTick(time.worldTime, host.clockOriginSeconds(), host.clockOriginTick())
			: static_cast<double>(time.tick);
		row.u = u;

		// Plan identity and timing of the period the host is currently showing.
		const SolarEjectionStatus status = host.status();
		const std::uint64_t planKey = host.currentPlanKey();
		row.planKey = planKey;
		if (planKey != 0)
		{
			row.emitTick = status.emitTick;
			row.durationTicks = status.durationTicks;
			row.endTick = status.emitTick + status.durationTicks;
			row.retireTick = status.retireTick;
			row.outcome = status.outcome == "escape" ? 1 : 0;
			if (!scenario.hasFirstPlan)
			{
				scenario.hasFirstPlan = true;
				scenario.firstPlanKey = planKey;
				scenario.firstEmitTick = row.emitTick;
				scenario.firstDurationTicks = row.durationTicks;
				scenario.firstEndTick = row.endTick;
				scenario.firstRetireTick = row.retireTick;
				scenario.firstOutcome = row.outcome;
			}
			scenario.lastPlanKey = planKey;
			scenario.lastEmitTick = row.emitTick;
			scenario.lastDurationTicks = row.durationTicks;
			scenario.lastEndTick = row.endTick;
			scenario.lastRetireTick = row.retireTick;
			scenario.lastOutcome = row.outcome;
		}
		if (scenario.hasFirstPlan && time.tick >= scenario.firstEndTick)
		{
			scenario.listExitCount = 1;
		}
		row.listExitCount = scenario.listExitCount;

		// Anchor, body and target of this frame. The anchor is only valid while
		// the meteor view follows a live flight: exact sampling uses the
		// integer-tick body position, smooth sampling the continuous anchor at u.
		GL_VFX::Vec3 anchorV{};
		GL_VFX::Vec3 bodyV{};
		GL_VFX::Vec3 targetV{};
		bool anchorValid = false;
		bool haveBody = false;
		bool haveTarget = false;

		const GL_SOLAR::FlightPlan* livePlan = host.liveBodyPlan();
		if (row.view == 1 && livePlan != nullptr)
		{
			anchorValid = true;
			if (smooth)
			{
				const GL_SOLAR::FlightAnchor anchor = GL_SOLAR::anchorAtTick(*livePlan, u);
				if (anchor.valid)
				{
					anchorV = anchor.position;
				}
				bodyV = anchorV;
			}
			else
			{
				const auto position = GL_SOLAR::SolarFlight(*livePlan).bodyPosition(time.tick);
				if (position)
				{
					anchorV = position.value;
				}
				bodyV = anchorV;
			}
			targetV = t06Vec3(cameraState.meteor.rig.target);
			haveBody = true;
			haveTarget = true;
		}
		else if (scenario.phase == 0 && row.focusIndex >= 0)
		{
			bodyV = t06Vec3(bodyPosition(row.focusIndex));
			targetV = t06Vec3(cameraState.rig.target);
			haveBody = true;
			haveTarget = true;
		}

		t06SetVec3(row.anchor, anchorV);
		t06SetVec3(row.body, bodyV);
		t06SetVec3(row.target, targetV);
		row.anchorValid = anchorValid;

		const T06Projected anchorPx = t06Project(context, anchorV);
		const T06Projected bodyPx = t06Project(context, bodyV);
		const T06Projected targetPx = t06Project(context, targetV);
		row.anchorPx[0] = anchorPx.x;
		row.anchorPx[1] = anchorPx.y;
		row.bodyPx[0] = bodyPx.x;
		row.bodyPx[1] = bodyPx.y;
		row.targetPx[0] = targetPx.x;
		row.targetPx[1] = targetPx.y;
		if (anchorValid)
		{
			row.projected = anchorPx.valid && bodyPx.valid && targetPx.valid;
		}
		else if (scenario.phase == 0 && haveBody)
		{
			row.projected = bodyPx.valid && targetPx.valid;
		}

		// Effect state of the frozen snapshot the host published this frame.
		const FrameExtras& extras = host.lastFrameExtras();
		if (extras.snapshot != nullptr)
		{
			for (const auto& effect : extras.snapshot->effects)
			{
				row.centerlinePoints += static_cast<int>(effect.centerline.size());
				row.coreActive = row.coreActive || effect.coreActive;
			}
		}
		const auto& events = host.recentEvents();
		row.eventCount = static_cast<int>(events.size());
		row.eventHash = t06EventHash(events);
		row.bodyPresent = status.bodyPresent;
		row.effectLive = status.effectLive > 0;
		row.currentTick = status.currentTick;
		row.snapshotValid = extras.snapshot != nullptr;

		RuntimeFrameTimeScenario::recordFrame(row);
	}

	bool RuntimeSolarSystemVerification::finishFrameTimeScenario()
	{
		return RuntimeFrameTimeScenario::finish();
	}

	void RuntimeSolarSystemVerification::applySolarSystemScene(
		GLframework::AppRuntimeContext& context,
		const RuntimeVerificationConfig& verification
	)
	{
		const auto& solar = verification.solarSystem;
		if (!solar.enabled)
		{
			return;
		}

		auto renderer = context.renderResources.renderer();
		if (!renderer)
		{
			return;
		}

		auto scene = std::make_shared<GLframework::Scene>();
		scene->setName("Solar System Scene");
		context.renderResources.sceneOffScreen() = scene;

		auto& state = runtimeState();
		state.realScale = solar.realScale;
		state.beltEnabled = solar.beltEnabled;
		state.beltDensity = solar.beltDensity;
		state.beltCastShadows = solar.beltCastShadows;

		state.options = buildOptionsFromState();
		GL_SOLAR::SolarSystemBuildResult build = GL_SOLAR::buildSolarSystem(
			*renderer,
			*scene,
			state.options
		);

		configureSunLighting(context);

		state.active = true;
		state.build = build;
		state.context = &context;
		state.realScale = solar.realScale;
		resetEjectionEditing();

		// A freshly built verification scene has no document of its own: the
		// default (absent) ejection group keeps the VFX host idle for it.
		{
			const GL_VFX::Result<void> vfx = VfxSolarHost::instance().applySceneState(
				GL_SOLAR::EjectionSettings{},
				state.build,
				state.beltEnabled,
				state.build.simulationTimeSeconds,
				state.options.beltSeed);
			if (!vfx)
			{
				std::cout << "VFX solar host: " << vfx.error.toString() << std::endl;
			}
		}

		// Solar tone mapping: Reinhard + a raised exposure keeps the sun disc
		// from flattening into a clipped white blob while leaving the PBR
		// scene defaults (Exposure, 1.0) untouched.
		auto& postProcess = context.profiles.postProcessSettings();
		state.postProcess = &postProcess;
		postProcess.toneMappingMode = GLframework::ToneMappingMode::Reinhard;
		postProcess.exposure = 1.0f;

		placeInitialCamera(context, solar);
		std::cout << GL_SOLAR::formatSolarSystemStats(build) << std::endl;

		if (solar.focusEarthTransition)
		{
			requestFocus(findBodyIndex("Earth"));
			if (solar.orbitYawOffsetDegrees != 0.0f)
			{
				orbitBy(solar.orbitYawOffsetDegrees, 0.0f);
			}
		}
	}

	bool RuntimeSolarSystemVerification::captureSceneState(
		GLengine::Serialization::SceneAsset& document,
		std::string* error)
	{
		auto& state = runtimeState();
		if (!state.active)
		{
			if (error != nullptr)
			{
				*error = "captureSceneState requires an active solar scene";
			}
			return false;
		}

		GLengine::Serialization::SceneAssetSolarGenerator generator =
			GL_SOLAR::generatorFromBuildOptions(buildOptionsFromState());
		generator.simTime = state.build.simulationTimeSeconds;
		generator.timeScale = state.build.timeScale;
		generator.orbitRadiusScale = state.build.orbitRadiusScale;
		generator.orbitSpacing = state.build.orbitSpacing;
		document.hasSolarGenerator = true;
		document.solarGenerator = generator;
		document.generator = "solar";
		document.settings.setFloat("postExposure", exposure());
		document.settings.setInt("postToneMapping", toneMappingMode());
		document.settings.setFloat("solarTravelSeconds", transitionTravelSecondsPerRatio());
		document.settings.setFloat("solarMaxTransition", maxTransitionSeconds());
		if (document.mode.empty())
		{
			document.mode = "hybrid";
		}

		float fov = 45.0f;
		float nearClip = 0.1f;
		float farClip = 6000.0f;
		if (state.context != nullptr && state.context->cameraLights.camera != nullptr)
		{
			Camera& camera = *state.context->cameraLights.camera;
			nearClip = camera.mNear;
			farClip = camera.mFar;
			if (auto* perspective = dynamic_cast<PerspectiveCamera*>(&camera))
			{
				fov = perspective->mFovy;
			}
		}

		const auto& cameraState = cameraRuntime();
		document.hasCameraRig = true;
		document.cameraRig = GL_SOLAR::cameraRigFromOrbit(
			cameraState.rig,
			cameraState.focusIndex,
			cameraState.focusYawOffsetDegrees,
			fov,
			nearClip,
			farClip);

		// Committed-state provider: the document that is about to be saved must
		// carry the ejection settings the VFX host has actually committed (09
		// §B), never a stale copy from the last edit.
		if (VfxSolarHost::instance().committedSettings().present)
		{
			const GL_VFX::Result<void> captured = VfxSolarHost::instance().capture(
				document.settings,
				state.build.simulationTimeSeconds);
			if (!captured)
			{
				if (error != nullptr)
				{
					*error = captured.error.toString();
				}
				return false;
			}
		}

		if (error != nullptr)
		{
			error->clear();
		}
		return true;
	}

	bool RuntimeSolarSystemVerification::validateSceneState(
		const GLengine::Serialization::SceneAsset& document,
		GLframework::AppRuntimeContext& context,
		std::string* error)
	{
		if (!document.hasSolarGenerator)
		{
			if (error != nullptr)
			{
				*error = "applySceneState requires a [scene.generator.solar] section";
			}
			return false;
		}

		auto renderer = context.renderResources.renderer();
		if (!renderer)
		{
			if (error != nullptr)
			{
				*error = "applySceneState requires a renderer";
			}
			return false;
		}

		const auto& g = document.solarGenerator;
		if (!std::isfinite(g.simTime) || !std::isfinite(g.timeScale) || g.timeScale < 0
			|| !(g.beltDensity >= 0 && g.beltDensity <= 5) || !(g.orbitRadiusScale > 0)
			|| !(g.orbitSpacing > 0))
		{
			if (error) *error = "Invalid solar generator settings";
			return false;
		}
		if (document.hasCameraRig)
		{
			const auto& camera = document.cameraRig;
			GL_SOLAR::OrbitCameraRig rig{};
			int index = -1;
			float offset = 0;
			if (!GL_SOLAR::orbitFromCameraRig(camera, &rig, &index, &offset)
				|| index < -1 || index > 8 || camera.distance <= 0 || !(camera.fov > 0 && camera.fov < 180)
				|| !(camera.nearClip > 0 && camera.nearClip < camera.farClip))
			{
				if (error) *error = "Invalid solar orbit camera";
				return false;
			}
		}
		return true;
	}

	bool RuntimeSolarSystemVerification::prepareSceneState(
		const GLengine::Serialization::SceneAsset& document,
		GLframework::AppRuntimeContext& context, PreparedSolarScene& prepared, std::string* error)
	{
		if (!validateSceneState(document, context, error)) return false;
		const GL_VFX::Result<GL_SOLAR::EjectionSettings> ejection =
			GL_SOLAR::decodeEjection(document.settings);
		if (!ejection)
		{
			if (error != nullptr)
			{
				*error = ejection.error.toString();
			}
			return false;
		}
		auto renderer = context.renderResources.renderer();
		const auto options = GL_SOLAR::buildOptionsFromDocument(document.solarGenerator);

		auto scene = std::make_shared<GLframework::Scene>();
		scene->setName("Solar System Scene");

		GL_SOLAR::SolarSystemBuildResult build = GL_SOLAR::buildSolarSystem(
			*renderer,
			*scene,
			options);
		build.simulationTimeSeconds = document.solarGenerator.simTime;
		build.timeScale = document.solarGenerator.timeScale;
		build.orbitRadiusScale = document.solarGenerator.orbitRadiusScale;
		build.orbitSpacing = document.solarGenerator.orbitSpacing;
		GL_SOLAR::advanceSolarBodies(build, 0.0f);

		const auto vfx = VfxSolarHost::instance().prepareSceneState(
			ejection.value, build, options.beltEnabled, build.simulationTimeSeconds,
			options.beltSeed, prepared.vfx);
		if (!vfx)
		{
			if (error) *error = vfx.error.toString();
			return false;
		}
		prepared.scene = std::move(scene);
		prepared.build = std::move(build);
		prepared.options = options;
		if (error) error->clear();
		return true;
	}

	bool RuntimeSolarSystemVerification::applySceneState(
		const GLengine::Serialization::SceneAsset& document,
		GLframework::AppRuntimeContext& context, std::string* error)
	{
		PreparedSolarScene prepared;
		if (!prepareSceneState(document, context, prepared, error)) return false;
		adoptSceneState(document, context, prepared);
		return true;
	}

	void RuntimeSolarSystemVerification::adoptSceneState(
		const GLengine::Serialization::SceneAsset& document,
		GLframework::AppRuntimeContext& context, PreparedSolarScene& prepared)
	{
		auto& build = prepared.build;
		const auto& options = prepared.options;
		context.frameExtras = nullptr;
		context.renderResources.sceneOffScreen() = std::move(prepared.scene);
		VfxSolarHost::instance().adoptPreparedScene(prepared.vfx);

		configureSunLighting(context);

		auto& state = runtimeState();
		state.active = true;
		state.build = build;
		state.context = &context;
		state.realScale = options.realScale;
		state.beltEnabled = options.beltEnabled;
		state.beltDensity = options.beltDensity;
		state.beltCastShadows = options.beltCastShadows;
		state.options = options;

		state.postProcess = &context.profiles.postProcessSettings();
		const auto settings = GLengine::Serialization::SceneSettings::readFrom(document.settings);
		setToneMappingMode(document.settings.find("postToneMapping") ? settings.postToneMapping : 1);
		setExposure(settings.postExposure);

		auto& cameraState = cameraRuntime();
		cameraState = SolarCameraRuntime{};
		cameraState.ready = true;
		float value = 0;
		if (document.settings.getFloat("solarTravelSeconds", &value)) setTransitionTravelSecondsPerRatio(value);
		if (document.settings.getFloat("solarMaxTransition", &value)) setMaxTransitionSeconds(value);

		GL_SOLAR::OrbitCameraRig rig{};
		rig.minDistance = 0.05f;
		rig.maxDistance = 20000.0f;
		int focusIndex = -1;
		float focusYawOffset = cameraState.focusYawOffsetDegrees;
		if (document.hasCameraRig)
		{
			GL_SOLAR::orbitFromCameraRig(document.cameraRig, &rig, &focusIndex, &focusYawOffset);
		}
		else
		{
			rig.distance = build.overviewDistance;
			rig.yawDegrees = kOverviewYawDegrees;
			rig.pitchDegrees = kOverviewPitchDegrees;
			focusIndex = -1;
		}

		cameraState.rig = rig;
		cameraState.focusIndex = focusIndex;
		cameraState.focusYawOffsetDegrees = focusYawOffset;
		cameraState.desiredYawDegrees = rig.yawDegrees;
		cameraState.desiredPitchDegrees = rig.pitchDegrees;
		if (focusIndex >= 0)
		{
			cameraState.rig.target = bodyPosition(focusIndex);
		}

		if (context.cameraLights.camera != nullptr)
		{
			Camera& camera = *context.cameraLights.camera;
			camera.mNear = document.hasCameraRig ? document.cameraRig.nearClip : 0.1f;
			camera.mFar = document.hasCameraRig ? document.cameraRig.farClip : 6000.0f;
			if (auto* perspective = dynamic_cast<PerspectiveCamera*>(&camera))
			{
				perspective->mFovy = document.hasCameraRig ? document.cameraRig.fov : 45.0f;
			}
			GL_SOLAR::applyRigToCamera(cameraState.rig, camera);
		}

		GL_SOLAR::prepareSolarBelt(state.build, context.cameraLights.camera);
		// A new document starts a fresh ejection editing history; the committed
		// settings live in the host from here on.
		resetEjectionEditing();
		std::cout << GL_SOLAR::formatSolarSystemStats(build) << std::endl;
	}

	bool RuntimeSolarSystemVerification::loadSolarSceneDocument(
		GLframework::AppRuntimeContext& context,
		const std::string& path,
		GL_SOLAR::SolarSystemBuildResult* build,
		std::string* error)
	{
		GLengine::Serialization::SceneAsset document{};
		std::string readError;
		if (!GLengine::Serialization::SceneAsset::read(path, document, &readError))
		{
			if (error != nullptr)
			{
				*error = readError;
			}
			return false;
		}
		if (!document.hasSolarGenerator)
		{
			if (error != nullptr)
			{
				*error = "scene '" + path + "' has no [scene.generator.solar] section";
			}
			return false;
		}
		if (!applySceneState(document, context, error))
		{
			return false;
		}
		if (build != nullptr)
		{
			*build = runtimeState().build;
		}
		return true;
	}

	void RuntimeSolarSystemVerification::enableGpuTimingProbe(
		GLframework::AppRuntimeContext& context,
		const RuntimeVerificationConfig& verification
	)
	{
		if (!verification.solarSystem.enabled || !verification.renderer.enableGpuTimingProbe)
		{
			return;
		}

		auto* passProfile = GL_RUNTIME::RuntimeRendererStateResourceAdapter::rendererFramePassProfile(context.renderResources);
		if (passProfile != nullptr)
		{
			passProfile->rendererGpuTimingEnabled = true;
		}
	}

	void RuntimeSolarSystemVerification::advanceFrame(
		GLframework::AppRuntimeContext& context,
		const RuntimeVerificationConfig& verification,
		float deltaSeconds,
		unsigned int frameNumber,
		const GL_FRAME::FrameTime* time
	)
	{
		// --scene recipes animate without the legacy --solar-system switch.
		auto& state = runtimeState();
		if (!state.active)
		{
			return;
		}

		// M2 T06: the meteor presentation scenario owns the frame timeline
		// (focus probes, fixed emission, follow, end/trail, F5 rebuild,
		// preview) and records one evidence row per frame.
		if (verification.framePipelineTime && verification.frameTimeCase == "T06" && time != nullptr)
		{
			runFrameTimeScenario(context, verification, *time, frameNumber);
			return;
		}

		if (!state.animationLogged)
		{
			state.animationLogged = true;
			std::cout << "Solar system animation: advancing with delta=" << deltaSeconds << std::endl;
		}

		// Verification captures compare against golden hashes, so the animated
		// state is pinned to the frame index instead of the accumulated clock:
		// the startup path can tick a different number of frames before the
		// capture and a one-tick drift is enough to move stars and belt rocks
		// by a pixel.
		if (verification.enabled && verification.solarSystem.enabled)
		{
			state.verificationFrameIndex = static_cast<int>(frameNumber);
			state.build.deterministicTime = true;
			state.build.deterministicTimeSeconds =
				static_cast<float>(frameNumber) * (1.0f / 60.0f);
		}
		state.baselineCaptureIds = state.baselineReplay
			&& frameNumber == static_cast<unsigned int>(verification.captureFrame);

		if (VfxPreview::instance().active())
		{
			// Editor preview: only the independent preview host's clock moves.
			// The official VFX host stays frozen until the preview closes.
			if (VfxPreview::instance().previewing())
			{
				VfxPreview::instance().advance(deltaSeconds);
			}
		}
		else
		{
			GL_SOLAR::advanceSolarBodies(state.build, deltaSeconds);
			VfxSolarHost::instance().advance(state.build, state.beltEnabled, &context);
		}
		if (state.baselineFollow && displayedHost().liveBodyPlan() && !cameraRuntime().meteor.active)
		{
			requestFocus(planetCount() + 1);
			std::cout << "FrameBaselineSolarAction frame=" << frameNumber
				<< " action=follow-meteor" << std::endl;
		}
		updateCamera(context, deltaSeconds);
		if (state.baselineFollow && cameraRuntime().meteor.active)
			++state.baselineFollowFrames;
	}

	bool RuntimeSolarSystemVerification::configureBaselineReplay(bool follow)
	{
		auto& state = runtimeState();
		if (!state.active || !state.beltEnabled || state.build.asteroidCount != 1200)
			return false;
		state.baselineReplay = true;
		state.baselineFollow = follow;
		state.baselineFollowFrames = 0;
		state.baselineSourceIds.clear();
		if (follow)
		{
			GL_SOLAR::EjectionSettings settings{};
			settings.present = true;
			settings.enabled = true;
			settings.seed = GL_SOLAR::kEjectDefaultSeed;
			const auto result = VfxSolarHost::instance().applySceneState(settings, state.build,
				state.beltEnabled, state.build.simulationTimeSeconds, state.options.beltSeed);
			if (!result)
			{
				std::cerr << "Baseline solar ejection: " << result.error.toString() << std::endl;
				return false;
			}
			std::cout << "FrameBaselineSolarAction frame=0 action=enable-ejection seed="
				<< settings.seed << " beltShadows=" << (state.beltCastShadows ? 1 : 0) << std::endl;
		}
		return true;
	}

	bool RuntimeSolarSystemVerification::reportBaselineFrame(GLframework::AppRuntimeContext& context)
	{
		const auto& state = runtimeState();
		const auto* eye = context.cameraLights.camera;
		const auto renderer = context.renderResources.renderer();
		if (!state.baselineReplay || !state.active || state.context != &context || !eye || !renderer)
			return false;

		std::size_t submittedCount = 0;
		const auto& sourceIds = state.baselineSourceIds;
		if (sourceIds.size() != state.build.asteroidGroups.size()) return false;
		for (std::size_t groupIndex = 0; groupIndex < sourceIds.size(); ++groupIndex)
		{
			const auto& indices = sourceIds[groupIndex];
			const auto& group = state.build.asteroidGroups[groupIndex];
			if (indices.size() != (state.beltCastShadows ? group.matrices.size() : group.visibleMatrices.size()))
				return false;
			std::ostringstream line;
			line << "FrameBaselineSolarIds group=" << groupIndex << " count=" << indices.size() << " ids=";
			for (std::size_t i = 0; i < indices.size(); ++i)
			{
				if (indices[i] >= group.positions.size() || (i && indices[i - 1] >= indices[i]))
					return false;
				if (i) line << ',';
				line << indices[i];
			}
			submittedCount += indices.size();
			std::cout << line.str() << std::endl;
		}
		if (submittedCount != static_cast<std::size_t>(state.build.beltVisibleInstances)) return false;
		const auto status = displayedHost().status();
		std::ostringstream summary;
		summary << std::setprecision(9) << "FrameBaselineSolar frame=" << state.verificationFrameIndex
			<< " simulationTime=" << state.build.simulationTimeSeconds
			<< " beltSeed=" << state.options.beltSeed << " submitted=" << submittedCount
			<< " beltShadows=" << (state.beltCastShadows ? 1 : 0)
			<< " gpuTiming=" << (renderer->getFramePassProfile().rendererGpuTimingEnabled ? 1 : 0)
			<< " eye=" << eye->mPosition.x << ',' << eye->mPosition.y << ',' << eye->mPosition.z
			<< " right=" << eye->mRight.x << ',' << eye->mRight.y << ',' << eye->mRight.z
			<< " up=" << eye->mUp.x << ',' << eye->mUp.y << ',' << eye->mUp.z
			<< " followFrames=" << state.baselineFollowFrames << " bodyPresent=" << status.bodyPresent
			<< " effectLive=" << status.effectLive << " emitTick=" << status.emitTick
			<< " currentTick=" << status.currentTick << " durationTicks=" << status.durationTicks;
		std::cout << summary.str() << std::endl;

		// Observe the actual linked-program uniform rather than assuming the
		// binder's glfwGetTime() argument is consumed by every material.
		using GLframework::MaterialType;
		const MaterialType materialTypes[] = {
			MaterialType::PBRMaterial, MaterialType::PBRCelestialMaterial,
			MaterialType::PBRInstancedMaterial, MaterialType::UnlitTexturedMaterial,
			MaterialType::AtmosphereMaterial
		};
		for (const auto type : materialTypes)
		{
			const auto shader = renderer->getShader(type);
			if (!shader) return false;
			const auto location = glGetUniformLocation(shader->getProgram(), "time");
			std::ostringstream time;
			time << "FrameBaselineMaterialTime type=" << static_cast<int>(type)
				<< " active=" << (location >= 0 ? 1 : 0);
			if (location >= 0)
			{
				GLfloat value = 0.0f;
				glGetUniformfv(shader->getProgram(), location, &value);
				time << " value=" << std::setprecision(9) << value;
			}
			std::cout << time.str() << std::endl;
		}
		return !state.baselineFollow || (status.bodyPresent && status.effectLive > 0
			&& cameraRuntime().meteor.active && state.baselineFollowFrames > 0);
	}

	void RuntimeSolarSystemVerification::prepareView(GLframework::AppRuntimeContext& context)
	{
		auto& state = runtimeState();
		if (!state.active || state.context != &context) return;
		GL_SOLAR::prepareSolarBelt(state.build, context.cameraLights.camera,
			state.baselineCaptureIds ? &state.baselineSourceIds : nullptr);
		if (!state.beltCullLogged && state.build.asteroidCount > 0)
		{
			state.beltCullLogged = true;
			std::cout << "Belt culling: visible " << state.build.beltVisibleInstances
				<< " / " << state.build.asteroidCount << " instances" << std::endl;
		}

		// Up close the orbit tubes sweep across the frame and hide the body, so
		// they fade out as the camera approaches the system center.
		auto* orbitCamera = context.cameraLights.camera;
		if (orbitCamera != nullptr && state.build.orbitMaterial != nullptr)
		{
			const float distanceToTarget = glm::length(orbitCamera->mPosition - cameraRuntime().visibleRig().target);
			const float opacity = glm::clamp((distanceToTarget - 30.0f) / 30.0f, 0.0f, 0.85f);
			state.build.orbitMaterial->setOpacity(opacity);
			if (!state.orbitFadeLogged)
			{
				state.orbitFadeLogged = true;
				std::cout << "Solar orbit fade: distanceToTarget=" << distanceToTarget << " opacity=" << opacity << std::endl;
			}
		}
	}

	void RuntimeSolarSystemVerification::deactivate()
	{
		VfxPreview::instance().shutdown();
		VfxSolarHost::instance().shutdown();
		resetEjectionEditing();
		auto& state = runtimeState();
		if (state.context)
		{
			auto& lights = state.context->cameraLights;
			if (auto direction = state.originalDirection.lock())
			{
				direction->setIntensity(state.directionIntensity);
				direction->setCastShadow(state.directionShadows);
			}
			if (lights.spotLight) lights.spotLight->setIntensity(state.spotIntensity);
			if (lights.ambientLight)
			{
				lights.ambientLight->setColor(state.ambientColor);
				lights.ambientLight->setIntensity(state.ambientIntensity);
			}
			state.postProcess->exposure = state.exposure;
			state.postProcess->toneMappingMode = state.toneMapping;
		}
		state = SolarSystemRuntimeState{};
		cameraRuntime() = SolarCameraRuntime{};
	}

	bool RuntimeSolarSystemVerification::isActive()
	{
		return runtimeState().active;
	}

	int RuntimeSolarSystemVerification::planetCount()
	{
		return static_cast<int>(runtimeState().build.planets.size());
	}

	int RuntimeSolarSystemVerification::bodyCount()
	{
		return 1 + planetCount() + (displayedHost().liveBodyPlan() ? 1 : 0);
	}

	std::string RuntimeSolarSystemVerification::bodyName(int index)
	{
		const auto& build = runtimeState().build;
		if (index <= 0)
		{
			return "Sun";
		}
		if (index > static_cast<int>(build.planets.size()))
		{
			return index < bodyCount() ? "Meteor  (follow)" : std::string{};
		}
		return build.planets[static_cast<std::size_t>(index - 1)].name;
	}

	int RuntimeSolarSystemVerification::focusedBody()
	{
		return cameraRuntime().meteor.active ? planetCount() + 1 : cameraRuntime().focusIndex;
	}

	float RuntimeSolarSystemVerification::focusedDistance()
	{
		return cameraRuntime().visibleRig().distance;
	}

	void RuntimeSolarSystemVerification::requestFocus(int index)
	{
		auto& camera = cameraRuntime();
		if (!camera.ready)
		{
			return;
		}

		auto& meteor = camera.meteor;
		if (index > planetCount())
		{
			const auto* plan = displayedHost().liveBodyPlan();
			if (index != planetCount() + 1 || !plan || meteor.active) return;
			meteor = MeteorView{};
			meteor.active = true;
			meteor.emitTick = plan->emitTick;
			meteor.preview = VfxPreview::instance().token();
			const float radius = static_cast<float>(plan->bodyRadius);
			const auto* context = runtimeState().context;
			const auto* eye = context ? context->cameraLights.camera : nullptr;
			meteor.rig.minDistance = (eye ? eye->mNear : 0.1f) + radius * 1.5f;
			meteor.rig.maxDistance = camera.rig.maxDistance;
			meteor.rig.distance = std::max(meteor.rig.minDistance * 2.0f, radius * 36.0f);
			meteor.rig.pitchDegrees = 14.0f;
			return;
		}
		if (meteor.active)
		{
			meteor.active = false;
			if (index == camera.focusIndex) return;
			meteor.rig.minDistance = camera.rig.minDistance;
			camera.rig = meteor.rig;
		}

		// Re-selecting the body that is already framed is a pure no-op. The
		// canonical framing (sun-facing + 135 deg) keeps drifting as the body
		// orbits, so recomputing it would swing the camera around for no
		// reason, and the arc-based pull-back would zoom out and back in.
		// Use Esc then the body key to recentre deliberately.
		if (index >= 0 && index == camera.focusIndex)
		{
			return;
		}

		camera.focusIndex = index;

		if (index > 0)
		{
			// Park the destination pose on the sun-facing side so the lit
			// hemisphere fills the frame, with a small offset that keeps the
			// terminator visible.
			camera.focusYawOffsetDegrees = 135.0f;
			camera.desiredYawDegrees = canonicalFocusYaw(index, camera.focusYawOffsetDegrees);
			camera.desiredPitchDegrees = 18.0f;
		}
		else if (index == 0)
		{
			camera.desiredPitchDegrees = 20.0f;
		}
		else
		{
			// Back to the overview: restore the canonical pose instead of
			// keeping the elevated pitch of a planet close-up.
			camera.desiredYawDegrees = kOverviewYawDegrees;
			camera.desiredPitchDegrees = kOverviewPitchDegrees;
		}

		// Duration and arc are latched once per request so the motion cannot
		// stretch or shrink while the destination body drifts.
		const GL_SOLAR::OrbitCameraRig destination = destinationRig();
		const glm::vec3 startDirection = rigViewDirection(camera.rig);
		const glm::vec3 endDirection = rigViewDirection(destination);
		const float directionDot = std::clamp(
			glm::dot(startDirection, endDirection),
			-1.0f,
			1.0f
		);
		const float arcDegrees = glm::degrees(std::acos(directionDot));

		const float travelDistance = glm::length(destination.target - camera.rig.target);
		const float travelRatio = travelRatioFor(
			travelDistance,
			camera.rig.distance,
			destination.distance
		);

		// Re-selecting the body that is already framed is a no-op: no
		// transition, no radius shaping, no camera movement at all.
		const float yawDelta = shortestAngleDelta(
			camera.rig.yawDegrees,
			destination.yawDegrees
		);
		const bool samePose = travelDistance < 1e-2f
			&& arcDegrees < 0.05f
			&& std::fabs(destination.distance - camera.rig.distance) < 1e-2f
			&& std::fabs(yawDelta) < 0.05f
			&& std::fabs(destination.pitchDegrees - camera.rig.pitchDegrees) < 0.05f;
		if (samePose)
		{
			camera.transitioning = false;
			camera.rig = destination;
			return;
		}

		camera.transitionStart = camera.rig;
		camera.transitionElapsedSeconds = 0.0f;
		camera.transitionArcDegrees = arcDegrees;
		camera.transitionTravelRatio = travelRatio;
		camera.transitionDurationSeconds = transitionDurationSeconds(
			arcDegrees,
			camera.rig.distance,
			destination.distance,
			travelRatio,
			camera.travelSecondsPerRatio,
			camera.maxTransitionSeconds
		);
		camera.transitioning = true;
		std::cout << "Solar focus request: body=" << index << " arc=" << arcDegrees
			<< " startDistance=" << camera.rig.distance
			<< " endDistance=" << destination.distance
			<< " travel=" << travelDistance
			<< " duration=" << camera.transitionDurationSeconds << std::endl;
	}

	void RuntimeSolarSystemVerification::requestOverview()
	{
		requestFocus(-1);
	}

	void RuntimeSolarSystemVerification::orbitBy(float deltaYawDegrees, float deltaPitchDegrees)
	{
		auto& camera = cameraRuntime();
		if (!camera.ready)
		{
			return;
		}

		if (camera.meteor.active)
		{
			auto& meteor = camera.meteor;
			meteor.yawOffset = wrapDegrees(meteor.yawOffset + deltaYawDegrees);
			GL_SOLAR::orbitRig(meteor.rig, deltaYawDegrees, deltaPitchDegrees);
			return;
		}
		GL_SOLAR::OrbitCameraRig target = camera.rig;
		target.yawDegrees = camera.desiredYawDegrees;
		target.pitchDegrees = camera.desiredPitchDegrees;
		GL_SOLAR::orbitRig(target, deltaYawDegrees, deltaPitchDegrees);
		camera.desiredYawDegrees = target.yawDegrees;
		camera.desiredPitchDegrees = target.pitchDegrees;
		if (camera.focusIndex > 0)
		{
			// Manual orbit edits are remembered relative to the body-to-sun
			// angle, so the next flight re-aims at the edited phase instead of
			// snapping back to the canonical framing.
			camera.focusYawOffsetDegrees = wrapDegrees(
				camera.focusYawOffsetDegrees + deltaYawDegrees);
		}

		if (!camera.transitioning)
		{
			GL_SOLAR::orbitRig(camera.rig, deltaYawDegrees, deltaPitchDegrees);
		}
	}

	void RuntimeSolarSystemVerification::zoomBy(float wheelSteps)
	{
		auto& camera = cameraRuntime();
		if (camera.meteor.active)
		{
			GL_SOLAR::zoomRig(camera.meteor.rig, wheelSteps);
			return;
		}
		if (!camera.ready || camera.transitioning)
		{
			return;
		}
		GL_SOLAR::zoomRig(camera.rig, wheelSteps);
	}

	float RuntimeSolarSystemVerification::transitionTravelSecondsPerRatio()
	{
		return cameraRuntime().travelSecondsPerRatio;
	}

	void RuntimeSolarSystemVerification::setTransitionTravelSecondsPerRatio(float value)
	{
		cameraRuntime().travelSecondsPerRatio = std::clamp(value, 0.0f, 4.0f);
	}

	float RuntimeSolarSystemVerification::maxTransitionSeconds()
	{
		return cameraRuntime().maxTransitionSeconds;
	}

	void RuntimeSolarSystemVerification::setMaxTransitionSeconds(float value)
	{
		cameraRuntime().maxTransitionSeconds = std::clamp(value, 0.5f, 10.0f);
	}

	float RuntimeSolarSystemVerification::simulationTimeScale()
	{
		return runtimeState().build.timeScale;
	}

	void RuntimeSolarSystemVerification::setSimulationTimeScale(float value)
	{
		runtimeState().build.timeScale = std::clamp(value, 0.0f, 10.0f);
	}

	float RuntimeSolarSystemVerification::orbitRadiusScale()
	{
		return runtimeState().build.orbitRadiusScale;
	}

	void RuntimeSolarSystemVerification::setOrbitRadiusScale(float value)
	{
		runtimeState().build.orbitRadiusScale = std::clamp(value, 0.25f, 4.0f);
	}

	bool RuntimeSolarSystemVerification::realScale()
	{
		return runtimeState().realScale;
	}

	void RuntimeSolarSystemVerification::setRealScale(bool enabled)
	{
		auto& state = runtimeState();
		if (state.realScale == enabled)
		{
			return;
		}
		state.realScale = enabled;
		rebuildSolarScene(true, true);
	}

	bool RuntimeSolarSystemVerification::beltEnabled()
	{
		return runtimeState().beltEnabled;
	}

	void RuntimeSolarSystemVerification::setBeltEnabled(bool enabled)
	{
		auto& state = runtimeState();
		if (state.beltEnabled == enabled)
		{
			return;
		}
		state.beltEnabled = enabled;
		rebuildSolarScene(false, enabled);
	}

	float RuntimeSolarSystemVerification::beltDensity()
	{
		return runtimeState().beltDensity;
	}

	void RuntimeSolarSystemVerification::setBeltDensity(float value)
	{
		auto& state = runtimeState();
		const float density = std::clamp(value, 0.05f, 5.0f);
		if (std::abs(state.beltDensity - density) < 1e-4f)
		{
			return;
		}
		state.beltDensity = density;
		if (state.beltEnabled)
		{
			rebuildSolarScene(false, true);
		}
	}

	bool RuntimeSolarSystemVerification::beltCastShadows()
	{
		return runtimeState().beltCastShadows;
	}

	void RuntimeSolarSystemVerification::setBeltCastShadows(bool enabled)
	{
		auto& state = runtimeState();
		if (state.beltCastShadows == enabled)
		{
			return;
		}
		state.beltCastShadows = enabled;
		if (state.beltEnabled)
		{
			rebuildSolarScene(false, false);
		}
	}

	int RuntimeSolarSystemVerification::asteroidCount()
	{
		return runtimeState().build.asteroidCount;
	}

	float RuntimeSolarSystemVerification::orbitSpacing()
	{
		return runtimeState().build.orbitSpacing;
	}

	void RuntimeSolarSystemVerification::setOrbitSpacing(float value)
	{
		runtimeState().build.orbitSpacing = std::clamp(value, 0.5f, 1.8f);
	}

	float RuntimeSolarSystemVerification::exposure()
	{
		auto* postProcess = runtimeState().postProcess;
		return postProcess ? postProcess->exposure : 1.0f;
	}

	void RuntimeSolarSystemVerification::setExposure(float value)
	{
		auto* postProcess = runtimeState().postProcess;
		if (postProcess)
		{
			postProcess->exposure = std::clamp(value, 0.1f, 4.0f);
		}
	}

	int RuntimeSolarSystemVerification::toneMappingMode()
	{
		auto* postProcess = runtimeState().postProcess;
		if (postProcess == nullptr)
		{
			return 0;
		}
		return postProcess->toneMappingMode == GLframework::ToneMappingMode::Reinhard ? 1 : 0;
	}

	void RuntimeSolarSystemVerification::setToneMappingMode(int value)
	{
		auto* postProcess = runtimeState().postProcess;
		if (postProcess)
		{
			postProcess->toneMappingMode =
				value == 1 ? GLframework::ToneMappingMode::Reinhard : GLframework::ToneMappingMode::Exposure;
		}
	}

	// =========================================================================
	// VFX solar ejection panel (task book 09 §B/§C, 05/06 V10)
	// =========================================================================

	namespace
	{
		GL_SOLAR::EjectionSettings ejectionSettingsFromValues(
			const GL_SOLAR::EjectionSettings& committed,
			const RuntimeSolarSystemVerification::SolarEjectionValues& values)
		{
			GL_SOLAR::EjectionSettings next = committed;
			next.present = true;
			next.version = GL_SOLAR::kEjectVersion;
			next.enabled = values.enabled;
			next.seed = values.seed;
			next.intervalTicks = values.intervalTicks;
			next.fallProbability = values.fallProbability;
			next.sizeRatio = values.sizeRatio;
			next.intensity = values.intensity;
			return next;
		}

		// Commits |candidate| to the official host. The host validates the
		// settings (range checks, recipe path) before it adopts them, so a
		// rejected value leaves the previous committed state untouched.
		bool ejectionApplyToHost(const GL_SOLAR::EjectionSettings& candidate, bool recordUndo, std::string* error)
		{
			auto& state = runtimeState();
			auto& edit = ejectionEditing();
			const GL_SOLAR::EjectionSettings previous = VfxSolarHost::instance().committedSettings();
			const GL_VFX::Result<void> applied = VfxSolarHost::instance().applySceneState(
				candidate,
				state.build,
				state.beltEnabled,
				state.build.simulationTimeSeconds,
				state.options.beltSeed, true);
			if (!applied)
			{
				if (error != nullptr) *error = applied.error.toString();
				return false;
			}
			if (recordUndo)
			{
				edit.undo.push_back(previous);
				edit.redo.clear();
			}
			return true;
		}
	}

	RuntimeSolarSystemVerification::SolarEjectionValues RuntimeSolarSystemVerification::ejectionValues()
	{
		const auto& edit = ejectionEditing();
		const GL_SOLAR::EjectionSettings source = edit.dragging
			? edit.dragDraft
			: VfxSolarHost::instance().committedSettings();
		SolarEjectionValues values;
		values.enabled = source.enabled;
		values.seed = source.seed;
		values.intervalTicks = source.intervalTicks;
		values.fallProbability = source.fallProbability;
		values.sizeRatio = source.sizeRatio;
		values.intensity = source.intensity;
		return values;
	}

	bool RuntimeSolarSystemVerification::ejectionCommit(const SolarEjectionValues& values, bool anchorEpoch, std::string* error)
	{
		auto& state = runtimeState();
		if (!state.active)
		{
			if (error != nullptr) *error = "no active solar scene";
			return false;
		}
		auto& edit = ejectionEditing();
		if (edit.dragging)
		{
			ejectionEndDrag(false, nullptr);
		}
		GL_SOLAR::EjectionSettings next = ejectionSettingsFromValues(
			VfxSolarHost::instance().committedSettings(), values);
		if (anchorEpoch)
		{
			next.epochTick = ejectionNowTick();
		}
		next.savedTickExplicit = false;
		std::string failure;
		if (!ejectionApplyToHost(next, true, &failure))
		{
			edit.status = "Rejected: " + failure;
			if (error != nullptr) *error = failure;
			return false;
		}
		edit.status = "Committed";
		if (error != nullptr) error->clear();
		return true;
	}

	bool RuntimeSolarSystemVerification::ejectionPreviewDraft(const SolarEjectionValues& values, bool anchorEpoch, std::string* error)
	{
		auto& state = runtimeState();
		if (!state.active)
		{
			if (error != nullptr) *error = "no active solar scene";
			return false;
		}
		auto& edit = ejectionEditing();
		const GL_SOLAR::EjectionSettings committed = VfxSolarHost::instance().committedSettings();
		if (!edit.dragging)
		{
			edit.dragging = true;
			edit.dragBaseline = committed;
			edit.dragDraft = committed;
			edit.dragToken = GL_RUNTIME::PreviewToken{};
			edit.dragAnchorEpoch = anchorEpoch;
			edit.previewMode = -1;
			// A drag preview needs an asteroid belt. Without one the values are
			// still staged and committed on release; nothing is previewed.
			if (state.beltEnabled)
			{
				const GL_SOLAR::BeltSnapshot belt = snapshotBeltFromBuild(state.build);
				const GL_VFX::Result<GL_RUNTIME::PreviewToken> begun = VfxPreview::instance().beginDrag(
					committed,
					belt,
					state.build.simulationTimeSeconds,
					edit.sceneGeneration);
				if (begun)
				{
					edit.dragToken = begun.value;
				}
			}
		}
		edit.dragAnchorEpoch = edit.dragAnchorEpoch || anchorEpoch;

		GL_SOLAR::EjectionSettings draft = ejectionSettingsFromValues(committed, values);
		draft.epochTick = edit.dragAnchorEpoch ? ejectionNowTick() : committed.epochTick;
		draft.savedTickExplicit = false;
		edit.dragDraft = draft;

		if (edit.dragToken.valid)
		{
			const GL_VFX::Result<GL_RUNTIME::PreviewToken> updated = VfxPreview::instance().updateDrag(
				edit.dragToken, draft, state.build.simulationTimeSeconds);
			if (!updated)
			{
				const std::string failure = updated.error.toString();
				edit.status = "Preview failed: " + failure;
				if (error != nullptr) *error = failure;
				return false;
			}
			edit.dragToken = updated.value;
		}
		edit.status = edit.dragToken.valid ? "Previewing draft..." : "Staging draft (belt off: no preview)";
		if (error != nullptr) error->clear();
		return true;
	}

	bool RuntimeSolarSystemVerification::ejectionEndDrag(bool commit, std::string* error)
	{
		auto& edit = ejectionEditing();
		if (!edit.dragging)
		{
			if (error != nullptr) error->clear();
			return true;
		}
		const GL_RUNTIME::PreviewToken token = edit.dragToken;
		edit.dragging = false;
		edit.dragToken = GL_RUNTIME::PreviewToken{};
		if (!commit)
		{
			if (token.valid)
			{
				VfxPreview::instance().cancelDrag(token);
			}
			edit.dragDraft = edit.dragBaseline;
			edit.status = "Drag cancelled; previous values restored";
			if (error != nullptr) error->clear();
			return true;
		}
		if (!token.valid)
		{
			const bool unchanged = edit.dragBaseline.present
				&& edit.dragDraft.enabled == edit.dragBaseline.enabled
				&& edit.dragDraft.seed == edit.dragBaseline.seed
				&& edit.dragDraft.intervalTicks == edit.dragBaseline.intervalTicks
				&& edit.dragDraft.fallProbability == edit.dragBaseline.fallProbability
				&& edit.dragDraft.sizeRatio == edit.dragBaseline.sizeRatio
				&& edit.dragDraft.intensity == edit.dragBaseline.intensity;
			if (unchanged)
			{
				// Dragged back to the committed values: nothing to commit and
				// nothing to record in the undo history.
				edit.dragDraft = edit.dragBaseline;
				edit.status = "No change";
				if (error != nullptr) error->clear();
				return true;
			}
			// No preview host (for example the belt is disabled): commit the
			// staged draft directly.
			GL_SOLAR::EjectionSettings next = edit.dragDraft;
			next.present = true;
			next.version = GL_SOLAR::kEjectVersion;
			std::string failure;
			if (!ejectionApplyToHost(next, true, &failure))
			{
				edit.dragDraft = edit.dragBaseline;
				edit.status = "Rejected: " + failure;
				if (error != nullptr) *error = failure;
				return false;
			}
			edit.status = "Committed";
			if (error != nullptr) error->clear();
			return true;
		}

		// Merge the whole drag into ONE undoable commit. The callback receives
		// the validated effective draft (preview forces present/enabled = true
		// and anchors the epoch); the panel's own enabled flag and epoch rule
		// win over that preview-only forcing.
		const GL_SOLAR::EjectionSettings draft = edit.dragDraft;
		const bool unchanged = edit.dragBaseline.present
			&& draft.enabled == edit.dragBaseline.enabled
			&& draft.seed == edit.dragBaseline.seed
			&& draft.intervalTicks == edit.dragBaseline.intervalTicks
			&& draft.fallProbability == edit.dragBaseline.fallProbability
			&& draft.sizeRatio == edit.dragBaseline.sizeRatio
			&& draft.intensity == edit.dragBaseline.intensity;
		const auto commitCallback = [](const GL_SOLAR::EjectionSettings& effective, std::string* commitError) -> bool
		{
			auto& state = ejectionEditing();
			GL_SOLAR::EjectionSettings next = effective;
			next.present = true;
			next.version = GL_SOLAR::kEjectVersion;
			next.enabled = state.dragDraft.enabled;
			next.epochTick = state.dragAnchorEpoch ? ejectionNowTick() : state.dragBaseline.epochTick;
			next.savedTickExplicit = false;
			// The preview forces enabled = true for display. When the panel is
			// still disabled and nothing else changed, the forced enable must
			// not turn into a commit or an undo entry.
			const GL_SOLAR::EjectionSettings& baseline = state.dragBaseline;
			const bool sameAsBaseline = baseline.present
				&& next.enabled == baseline.enabled
				&& next.seed == baseline.seed
				&& next.intervalTicks == baseline.intervalTicks
				&& next.fallProbability == baseline.fallProbability
				&& next.sizeRatio == baseline.sizeRatio
				&& next.intensity == baseline.intensity
				&& next.epochTick == baseline.epochTick;
			if (sameAsBaseline)
			{
				return true;
			}
			return ejectionApplyToHost(next, true, commitError);
		};
		std::string failure;
		const GL_VFX::Result<void> ended = VfxPreview::instance().endDrag(token, draft, commitCallback, &failure);
		if (!ended)
		{
			edit.dragDraft = edit.dragBaseline;
			edit.status = "Rejected: " + failure;
			if (error != nullptr) *error = failure;
			return false;
		}
		edit.status = unchanged ? "No change" : "Committed";
		if (error != nullptr) error->clear();
		return true;
	}

	bool RuntimeSolarSystemVerification::ejectionBeginOutcomePreview(int mode, std::string* error)
	{
		auto& state = runtimeState();
		if (!state.active)
		{
			if (error != nullptr) *error = "no active solar scene";
			return false;
		}
		auto& edit = ejectionEditing();
		if (edit.dragging)
		{
			ejectionEndDrag(false, nullptr);
		}
		const GL_SOLAR::EjectionSettings committed = VfxSolarHost::instance().committedSettings();
		const PreviewMode previewMode = mode == 1 ? PreviewMode::Escape : PreviewMode::Impact;
		const GL_VFX::Result<GL_RUNTIME::PreviewToken> begun = VfxPreview::instance().begin(
			committed,
			previewMode,
			state.build,
			state.build.simulationTimeSeconds,
			edit.sceneGeneration);
		if (!begun)
		{
			const std::string failure = begun.error.toString();
			edit.status = "Preview failed: " + failure;
			if (error != nullptr) *error = failure;
			return false;
		}
		edit.previewMode = mode == 1 ? 1 : 0;
		edit.status = std::string("Previewing ") + previewModeName(previewMode) + " ending";
		if (error != nullptr) error->clear();
		return true;
	}

	void RuntimeSolarSystemVerification::ejectionClosePreview()
	{
		auto& edit = ejectionEditing();
		VfxPreview::instance().shutdown();
		edit.previewMode = -1;
		edit.dragging = false;
		edit.dragToken = GL_RUNTIME::PreviewToken{};
		edit.status = "Preview closed";
	}

	bool RuntimeSolarSystemVerification::ejectionUndo(std::string* error)
	{
		auto& edit = ejectionEditing();
		if (edit.dragging)
		{
			ejectionEndDrag(false, nullptr);
		}
		if (edit.undo.empty())
		{
			if (error != nullptr) *error = "nothing to undo";
			return false;
		}
		const GL_SOLAR::EjectionSettings target = edit.undo.back();
		const GL_SOLAR::EjectionSettings current = VfxSolarHost::instance().committedSettings();
		std::string failure;
		if (!ejectionApplyToHost(target, false, &failure))
		{
			edit.status = "Undo rejected: " + failure;
			if (error != nullptr) *error = failure;
			return false;
		}
		edit.undo.pop_back();
		edit.redo.push_back(current);
		edit.status = "Undone";
		if (error != nullptr) error->clear();
		return true;
	}

	bool RuntimeSolarSystemVerification::ejectionRedo(std::string* error)
	{
		auto& edit = ejectionEditing();
		if (edit.dragging)
		{
			ejectionEndDrag(false, nullptr);
		}
		if (edit.redo.empty())
		{
			if (error != nullptr) *error = "nothing to redo";
			return false;
		}
		const GL_SOLAR::EjectionSettings target = edit.redo.back();
		const GL_SOLAR::EjectionSettings current = VfxSolarHost::instance().committedSettings();
		std::string failure;
		if (!ejectionApplyToHost(target, false, &failure))
		{
			edit.status = "Redo rejected: " + failure;
			if (error != nullptr) *error = failure;
			return false;
		}
		edit.redo.pop_back();
		edit.undo.push_back(current);
		edit.status = "Redone";
		if (error != nullptr) error->clear();
		return true;
	}

	bool RuntimeSolarSystemVerification::ejectionCanUndo()
	{
		return !ejectionEditing().undo.empty();
	}

	bool RuntimeSolarSystemVerification::ejectionCanRedo()
	{
		return !ejectionEditing().redo.empty();
	}

	bool RuntimeSolarSystemVerification::ejectionDragging()
	{
		return ejectionEditing().dragging;
	}

	bool RuntimeSolarSystemVerification::ejectionPreviewActive()
	{
		return VfxPreview::instance().active();
	}

	int RuntimeSolarSystemVerification::ejectionPreviewMode()
	{
		auto& edit = ejectionEditing();
		if (!VfxPreview::instance().active() || edit.previewMode < 0)
		{
			return -1;
		}
		return edit.previewMode;
	}

	std::string RuntimeSolarSystemVerification::ejectionStatus()
	{
		return ejectionEditing().status;
	}
}





