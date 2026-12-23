#pragma once

// VFX effect system — solar ejection runtime host (task book 07 C4/C7, 10, 09 §C).
//
// Owns the committed ejection settings, the single automatic solar flight of
// the current period and its VfxSession. The host is CPU-side: it builds the
// stable BeltSnapshot from the generator's full positions/sizes (never from
// the camera-compacted visible matrices), replays the current period only (at
// most 900 fixed steps) and exposes a frozen frame snapshot for the renderer.
//
// Lifecycle expected from RuntimeSolarSystemVerification / RuntimeFrameRunner:
//   * applySceneState() after the solar build succeeded: validates settings +
//     recipe + geometry into a candidate and adopts a fresh generation; on
//     failure the previous generation stays active and |error| explains why.
//   * advance(build, beltEnabled): called once per simulation frame after
//     advanceSolarBodies(); synchronises the session to the integer tick.
//   * beginFrame(frameId, width, height): freezes the snapshot and returns the
//     FrameExtras pointer to keep in AppRuntimeContext::frameExtras for the
//     whole frame (nullptr while no VFX is active).
//   * shutdown(): releases the session and GL resources (idempotent).
//   * capture(settings): copies the committed ejection keys into a candidate
//     bag for the committed-state provider.

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "application/VfxSession.h"
#include "engine/frame/FrameTime.h"
#include "engine/serialization/PropertyBag.h"
#include "engine/vfx/EffectWorld.h"
#include "engine/vfx/RecipeStore.h"
#include "engine/vfx/VfxTypes.h"
#include "scene/solar/SolarEjectionSettings.h"
#include "scene/solar/SolarEjectionSource.h"

namespace GL_SOLAR
{
	struct SolarSystemBuildResult;
}

namespace GLframework
{
	class Mesh;
	struct AppRuntimeContext;
}

namespace GL_RUNTIME
{
	// Snapshot of one ejection period's runtime state at the frozen tick, for
	// verification and for the preview / UI display.
	struct SolarEjectionStatus
	{
		bool active{ false };
		bool enabled{ false };
		bool beltReady{ false };
		bool waiting{ false };
		std::int64_t currentTick{ 0 };
		std::int64_t periodIndex{ 0 };
		std::int64_t emitTick{ 0 };
		int durationTicks{ 0 };
		std::int64_t retireTick{ 0 };
		std::string outcome;
		bool bodyPresent{ false };
		bool draining{ false };
		GL_VFX::Vec3 bodyPosition{};
		double bodyRadius{ 0.0 };
		std::uint32_t referenceGroup{ 0 };
		std::uint32_t referenceIndex{ 0 };
		double bodyScale{ 0.0 };
		int effectLive{ 0 };
		int liveParticles{ 0 };
		int centerlineSamples{ 0 };
		std::uint64_t generation{ 0 };
		// Gap state only: the tick of the next planned emission, so the panel
		// can show how many simulated seconds remain before the next launch.
		bool hasNextEmit{ false };
		std::int64_t nextEmitTick{ 0 };
	};

	// Builds the stable belt sample from a solar build's full positions/sizes
	// arrays (generation order, never the camera-compacted visible matrices).
	GL_SOLAR::BeltSnapshot snapshotBeltFromBuild(const GL_SOLAR::SolarSystemBuildResult& build);

	std::shared_ptr<GLframework::Mesh> makeSolarEjectionRockMesh(const GL_SOLAR::SolarSystemBuildResult& build, std::uint32_t group);

	class VfxSolarHost
	{
	public:
		VfxSolarHost();
		~VfxSolarHost();

		VfxSolarHost(const VfxSolarHost&) = delete;
		VfxSolarHost& operator=(const VfxSolarHost&) = delete;

		static VfxSolarHost& instance();

		// Validates and adopts ejection settings for a freshly built solar
		// scene. |build| supplies the full belt (positions/sizes, sun radius,
		// inner/outer radius). On success the old generation is replaced and
		// the current period is reconstructed at the build's simulation tick.
		// On failure the previous committed state is preserved unchanged.
		GL_VFX::Result<void> applySceneState(
			const GL_SOLAR::EjectionSettings& settings,
			const GL_SOLAR::SolarSystemBuildResult& build,
			bool beltEnabled,
			double simulationSeconds,
			std::uint64_t beltSeed,
			bool preserveClock = false);

		// Prepare a complete replacement without mutating this host. Adoption
		// is infallible after the surrounding scene transaction succeeds.
		GL_VFX::Result<void> prepareSceneState(
			const GL_SOLAR::EjectionSettings& settings,
			const GL_SOLAR::SolarSystemBuildResult& build,
			bool beltEnabled, double simulationSeconds, std::uint64_t beltSeed,
			VfxSolarHost& prepared, bool preserveClock = false) const;
		void adoptPreparedScene(VfxSolarHost& prepared) noexcept;
		GL_VFX::Tick tickAt(double simulationSeconds) const;

		// Adopts decoded settings captured in RuntimeSolarSystemVerification's
		// committed state at startup (before any build is available). Keeps the
		// settings committed; the first advance()/apply() reconstructs.
		void setCommittedSettings(const GL_SOLAR::EjectionSettings& settings);

		// Writes the committed ejection keys into a candidate bag (no-op when
		// the document has no ejection group).
		GL_VFX::Result<void> capture(GLengine::Serialization::PropertyBag& candidate, double simulationSeconds) const;

		// Per-frame synchronisation. Reads the full belt arrays and the
		// simulation clock from |build| and advances the session to the integer
		// tick. When the phase of the current period changes (new period /
		// geometry rebuilt) the session is rebuilt in a new generation.
		void advance(
			const GL_SOLAR::SolarSystemBuildResult& build,
			bool beltEnabled,
			GLframework::AppRuntimeContext* context);

		// Freezes the current world snapshot for |frameId| and returns the
		// FrameExtras to publish on AppRuntimeContext::frameExtras. Returns
		// nullptr when no VFX session is active or no body / effect exists.
		const FrameExtras* beginFrame(std::uint64_t frameId);

		// Releases the session and any GL resources; idempotent.
		void shutdown();

		bool active() const;
		std::uint64_t generation() const;
		GL_VFX::Tick currentTick() const;
		// Borrowed until the next host mutation. Excludes the tail-only phase.
		const GL_SOLAR::FlightPlan* liveBodyPlan() const;
		// Fixed replay steps of the most recent rebuild (10 §4 budget: at most
		// 900 steps, i.e. target - emitTick <= 899; a seek beyond that window
		// fails with OutOfRange "replay budget exceeded").
		int lastReplaySteps() const;
		// Events collected for the current generation (Spawned / EmissionStopped
		// / Retired only for the current period; never fabricated for skipped
		// periods).
		const std::vector<GL_VFX::EffectEvent>& recentEvents() const;
		// Replay-budget guard (10 §2): a live plan may replay at most 900 fixed
		// steps (age = target - emitTick in [0, 899]). A live plan whose window
		// would need more steps is rejected with OutOfRange "replay budget
		// exceeded" instead of replaying; a target past the residue window
		// (age >= duration + residue) is an empty state and is accepted here
		// (the host rebuilds it with no plan). Exposed for V04 verification.
		static GL_VFX::Result<void> validateReplayTarget(const GL_SOLAR::FlightPlan& plan, GL_VFX::Tick targetTick);
		const GL_SOLAR::EjectionSettings& committedSettings() const;
		const GL_VFX::RecipeStore& recipes() const;
		// Current frozen snapshot (the one returned by the last beginFrame).
		const FrameExtras& lastFrameExtras() const;
		// Smooth presentation (design 10 §2): when enabled, beginFrame() also
		// derives the continuous anchor of the live flight at
		// u = continuousTick(simulationSeconds, clockOriginSeconds,
		// clockOriginTick) and publishes it in FrameExtras::smoothAnchor for
		// the renderer. The integer simulation (advance / seek / events) is
		// unchanged. Default false = exact path.
		void setSmoothSampling(bool enabled);
		bool smoothSampling() const;
		// Presentation sample computed by the most recent beginFrame(): the
		// continuous anchor when smooth sampling is on and the live flight is
		// valid, otherwise an invalid Sample. Never advances the simulation.
		GL_FRAME::Sample currentAnchor() const;
		// Continuous relative tick u of the most recent beginFrame() (0 when no
		// smooth anchor was computed).
		double currentAnchorU() const;
		// Stable key of the live flight plan of the most recent beginFrame()
		// (0 when no live plan exists). A changed key means a new flight.
		std::uint64_t currentPlanKey() const;
		// Clock origin the flight clock is anchored to (the simulation seconds
		// and integer tick captured when the host state was last applied).
		// Exposed so presentation code can derive the same continuous tick u.
		double clockOriginSeconds() const;
		std::int64_t clockOriginTick() const;
		SolarEjectionStatus status() const;

		// Preview support: begin() builds an independent copy of the host from a
		// draft settings value (without touching the official state and without
		// GL); the official host is frozen while a preview is active.
		// Applies a draft ejection state against an explicit belt snapshot on
		// *this* host instance (the official singleton is neither read nor
		// written by this call).
		GL_VFX::Result<void> applyPreviewState(
			const GL_SOLAR::EjectionSettings& settings,
			const GL_SOLAR::BeltSnapshot& belt,
			bool beltEnabled,
			double simulationSeconds);
		// Freeze/unfreeze the official host while an editor preview is
		// displayed. advance() only records the clock while frozen.
		void setFrozenByPreview(bool frozen);
		void copyBodyMeshesFrom(const VfxSolarHost& source);
		bool frozenByPreview() const;
		// Advances a host (the preview copy) to an absolute tick using its own
		// already-applied belt/parameters. Rebuilds only the current period.
		GL_VFX::Result<void> advancePreviewTo(GL_VFX::Tick target);
	private:
		friend class VfxPreview;
		GL_VFX::Result<void> applyPreviewStateAtTick(
			const GL_SOLAR::EjectionSettings& settings,
			const GL_SOLAR::BeltSnapshot& belt, bool beltEnabled, GL_VFX::Tick target);
		struct Impl;
		std::unique_ptr<Impl> mImpl;
	};
}
