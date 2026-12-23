#pragma once

// VFX effect system — scene session adapter (task book 07 C4, C7).
//
// VfxSession owns the current-generation EffectWorld, the ready-only recipes
// prepared for that generation and the frozen frame snapshot handed to the
// renderer. It has no GL: hosts pass a SourceProvider that yields per-tick
// spawn descriptions / source samples / post-step stop requests.
//
// Scene adoption is two phase (07 C4): prepareVfx() does file I/O, validation
// and allocation into a PreparedVfx candidate (on failure the old session is
// untouched); VfxSession::adopt() only exchanges ready state. The engine phase
// one has no VFX section in SceneAsset yet (task-30 adds serialization), so a
// prepared candidate is empty unless recipes were injected explicitly; the
// solar host builds its spawn descriptions directly from the ejected recipe.

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "engine/serialization/ProjectPaths.h"
#include "engine/serialization/SceneAsset.h"
#include "engine/vfx/EffectRecipe.h"
#include "engine/vfx/EffectWorld.h"
#include "engine/vfx/VfxTypes.h"
#include "renderer/vfx/VfxViewBuilder.h"

namespace GLframework
{
	class Mesh;
}

namespace GL_RUNTIME
{
	// A post-step stop request returned by the source provider.
	struct StopRequest
	{
		GL_VFX::EffectId id;
		GL_VFX::StopMode mode{ GL_VFX::StopMode::Drain };
		GL_VFX::StopReason reason{ GL_VFX::StopReason::Completed };
	};

	// Per-tick source adapter. The session drives the order:
	//   spawnsAt(tick) -> spawn -> onEffectSpawned(id, desc)
	//   sourcesAt(tick) -> step(tick, sources)
	//   onAfterStep(tick, stops) -> session.stop(...) for each stop
	//   events drained after the step -> onEvents(events)
	//
	// onEffectSpawned tells the adapter which EffectId was assigned so that it
	// can put the id into later SourceFrames and into stop requests. On a
	// seek/reconstruction the provider receives a fresh sequence of
	// onEffectSpawned calls for the rebuilt generation.
	struct SourceProvider
	{
		virtual ~SourceProvider() = default;

		// Optional per-tick preparation hook (called before spawnsAt).
		virtual GL_VFX::Result<void> prepareTick(GL_VFX::Tick /*tick*/) { return GL_VFX::Result<void>::success(); }

		// Effects to spawn at this tick. Every desc.startTick must equal tick.
		virtual std::vector<GL_VFX::EffectDesc> spawnsAt(GL_VFX::Tick tick) = 0;

		// Source frames for every active (started, not draining) effect at this
		// tick. May be empty when nothing is emitting.
		virtual GL_VFX::Result<std::vector<GL_VFX::SourceFrame>> sourcesAt(GL_VFX::Tick tick) = 0;

		// Called right after a successful spawn with the assigned handle.
		virtual void onEffectSpawned(const GL_VFX::EffectId& /*id*/, const GL_VFX::EffectDesc& /*desc*/) {}

		// Post-step stop requests (end of a solar flight etc.). The session
		// applies them in order with EffectWorld::stop.
		virtual void onAfterStep(GL_VFX::Tick /*tick*/, std::vector<StopRequest>& /*stops*/) {}

		// Events produced while stepping toward this tick (after drainEvents).
		virtual void onEvents(const std::vector<GL_VFX::EffectEvent>& /*events*/) {}

		// Seek support. A provider with recorded / analytic history returns the
		// first tick to replay from; a live-only provider leaves supportsSeek()
		// false and seek() returns SeekUnsupported without touching the session.
		virtual bool supportsSeek() const { return false; }
		virtual GL_VFX::Result<GL_VFX::Tick> seekStartTick(GL_VFX::Tick /*target*/) const
		{
			return GL_VFX::Result<GL_VFX::Tick>::failure(
				GL_VFX::makeError(GL_VFX::ErrorCode::SeekUnsupported, "session", "seek", "this source has no history to rebuild from"));
		}

		// Called once before seek() replays the ticks from seekStartTick(target)
		// in a new generation. The provider must drop the handles and emission
		// state of the old generation and re-derive everything from the ticks it
		// is replayed through (spawnsAt / sourcesAt / onAfterStep). Ticks before
		// seekStartTick still pass through prepareTick / spawnsAt / sourcesAt and
		// must yield nothing there.
		virtual void onSeekStart() {}

		// Called after a new generation is adopted (initial adopt or seek
		// commit) so the adapter can drop per-generation handles.
		virtual void onAdopted(std::uint64_t /*generation*/, GL_VFX::Tick /*currentTick*/) {}

		// Called when the session is shut down (release provider-side handles).
		virtual void onShutdown() {}
	};

	// Ready-to-adopt session candidate produced by prepareVfx(). Holds the
	// read-only recipes prepared for the generation; the world state itself is
	// created by adopt().
	struct PreparedVfx
	{
		std::vector<std::shared_ptr<const GL_VFX::EffectRecipe>> recipes;
		std::vector<GL_VFX::EffectKey> keys;
		bool fromScene{ false };

		bool empty() const { return recipes.empty(); }
	};

	// Prepares a candidate for the given scene document. Phase one has no VFX
	// section in SceneAsset, so this validates the document-independent inputs
	// and returns an empty candidate; recipes arrive via PreparedVfx injection
	// (VfxSession::adoptRecipes / PreparedVfx::recipes) or the solar host.
	GL_VFX::Result<PreparedVfx> prepareVfx(const GLengine::Serialization::SceneAsset& candidate,
		const GLengine::Serialization::ProjectPaths& paths);

	// Frame-level optional input for the renderer (07 C7). snapshotOwner keeps
	// the frozen value alive for every view of the frame; extraMeshes are
	// opaque temporary meshes merged by the render queue as frame-level add-ons
	// (never registered in the scene tree or shadow candidates).
	struct FrameExtras
	{
		std::uint64_t sceneGeneration{ 0 };
		std::uint64_t frameId{ 0 };
		const GL_VFX::WorldSnapshot* snapshot{ nullptr };
		std::shared_ptr<const GL_VFX::WorldSnapshot> snapshotOwner;
		std::vector<std::shared_ptr<GLframework::Mesh>> extraMeshes;
		// Smooth presentation anchor of the solar ejection (design 10 §2).
		// Inactive on the exact path; the renderer forwards it into ViewInput.
		GL_VFX::SmoothAnchor smoothAnchor{};

		bool hasVfx() const { return snapshot != nullptr; }
	};

	// Fixed-step session adapter around the pure CPU EffectWorld.
	class VfxSession
	{
	public:
		VfxSession();

		// Exchanges ready-only state: the prepared recipes and a fresh world at
		// the new generation (the first step expects tick 0). An invalid
		// generation (0 or equal to the current one) is ignored. Noexcept: all
		// allocation/I/O happened in prepareVfx; the old world is destroyed.
		void adopt(PreparedVfx&& prepared, std::uint64_t generation) noexcept;

		// Direct recipe injection for hosts that build the candidate themselves
		// (solar host). Replaces the prepared set for the next adopt().
		void setPrepared(PreparedVfx&& prepared);

		// Advances to target tick by stepping every fixed tick. Same tick is a
		// no-op. A backwards target or a jump wider than kMaxCatchUpTicks calls
		// seek(). Returns the provider/step error and keeps the previous state
		// on failure (the world validates a whole step before mutating).
		GL_VFX::Result<void> advanceTo(GL_VFX::Tick target, SourceProvider& source);

		// Rebuilds the state at target in a new generation. Requires
		// source.supportsSeek(); otherwise returns SeekUnsupported and leaves
		// the session untouched. Old events/history are dropped; the provider
		// is replayed from seekStartTick(target) without emitting historical
		// notifications for skipped ticks.
		GL_VFX::Result<void> seek(GL_VFX::Tick target, SourceProvider& source);

		// Releases the world and prepared recipes; repeatable. The generation
		// stays the last committed one so old handles remain stale.
		void shutdown();

		// Freezes an owning snapshot for a frame. Repeated calls with the same
		// frameId return an identical snapshot; the returned pointer stays valid
		// through the shared_ptr inside FrameExtras until the next freeze()
		// replaces the cache.
		FrameExtras freeze(std::uint64_t frameId) const;

		bool active() const { return mActive; }
		std::uint64_t generation() const { return mGeneration; }
		GL_VFX::Tick currentTick() const { return mCurrentTick; }
		bool hasStepped() const { return mWorld.hasStepped(); }
		const GL_VFX::EffectWorld& world() const { return mWorld; }

		// Convenience wrappers forwarded to the current world.
		GL_VFX::Result<GL_VFX::EffectId> spawn(const GL_VFX::EffectDesc& desc) { return mWorld.spawn(desc); }
		GL_VFX::Result<void> step(GL_VFX::Tick tick, const std::vector<GL_VFX::SourceFrame>& sources) { return mWorld.step(tick, sources); }
		GL_VFX::Result<void> stop(GL_VFX::EffectId id, GL_VFX::StopMode mode, GL_VFX::StopReason reason) { return mWorld.stop(id, mode, reason); }
		GL_VFX::WorldSnapshot snapshot() const { return mWorld.snapshot(); }
		void drainEvents(GL_VFX::EventSink& sink) { mWorld.drainEvents(sink); }

	private:
		GL_VFX::Result<void> stepOnce(GL_VFX::Tick tick, SourceProvider& source, std::vector<GL_VFX::EffectEvent>& eventsOut);

		GL_VFX::EffectWorld mWorld;
		std::uint64_t mGeneration{ 0 };
		GL_VFX::Tick mCurrentTick{ -1 };
		bool mActive{ false };
		PreparedVfx mPrepared;
		mutable std::shared_ptr<const GL_VFX::WorldSnapshot> mFrozenSnapshot;
		mutable std::uint64_t mFrozenFrameId{ 0 };
		mutable bool mHasFrozenFrame{ false };
	};
}
