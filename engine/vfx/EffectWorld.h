#pragma once

// VFX effect system — pure CPU effect simulation (task book 07 C0/C3, 09 §A).
//
// EffectWorld owns the fixed pools of effect handles and sparks, the per-effect
// trail history, the emission accumulators and the pending event queue. It has
// no GL, no scene, no camera and no real clock: callers drive it one integer
// tick at a time and read immutable WorldSnapshot values. See 07 C3 for the
// exact contract (reset/spawn/step/stop/snapshot/drainEvents).
//
// Shared value types (Vec3, Tick, Error/Result, EffectRecipe, Sample,
// TrailHistory) live in engine/vfx/VfxTypes.h, VfxVec3.h, EffectRecipe.h and
// engine/trajectory/Trajectory.h.

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "engine/vfx/EffectRecipe.h"
#include "engine/vfx/VfxTypes.h"
#include "engine/vfx/VfxVec3.h"
#include "engine/trajectory/Trajectory.h"

namespace GL_VFX
{
	// Fixed capacities (task book 05-issues "容量与初始质量"): 32 handles in a
	// formal session, at most 256 sparks per source.
	inline constexpr std::uint32_t kEffectSlotCapacity = 32u;
	inline constexpr std::uint32_t kMaxSparksPerEffect = 256u;

	enum class TimeDomain
	{
		Simulation = 0,
		Preview = 1,
	};

	enum class StopMode
	{
		Drain = 0,
		Immediate = 1,
	};

	enum class StopReason
	{
		None = 0,
		Completed,
		Cancelled,
		OwnerRemoved,
	};

	inline const char* stopReasonName(StopReason reason)
	{
		switch (reason)
		{
		case StopReason::None: return "None";
		case StopReason::Completed: return "Completed";
		case StopReason::Cancelled: return "Cancelled";
		case StopReason::OwnerRemoved: return "OwnerRemoved";
		default: return "Unknown";
		}
	}

	enum class EffectEventKind
	{
		Spawned = 0,
		EmissionStopped,
		Retired,
	};

	inline const char* effectEventKindName(EffectEventKind kind)
	{
		switch (kind)
		{
		case EffectEventKind::Spawned: return "Spawned";
		case EffectEventKind::EmissionStopped: return "EmissionStopped";
		case EffectEventKind::Retired: return "Retired";
		default: return "Unknown";
		}
	}

	// Full handle: session generation (reset generation), pool slot and slot
	// generation (incremented every time a slot is reallocated). Both
	// generations start at 1; zero is never valid. Addresses / positions never
	// stand in for a handle.
	struct EffectId
	{
		std::uint64_t sessionGeneration{ 0 };
		std::uint32_t slot{ 0 };
		std::uint32_t slotGeneration{ 0 };

		bool valid() const
		{
			return sessionGeneration != 0 && slotGeneration != 0 && slot < kEffectSlotCapacity;
		}
		bool operator==(const EffectId& o) const
		{
			return sessionGeneration == o.sessionGeneration && slot == o.slot && slotGeneration == o.slotGeneration;
		}
		bool operator!=(const EffectId& o) const { return !(*this == o); }
	};

	// Spawn description (07 C0). recipe is the validated immutable resource;
	// seed drives the source-local random stream; startTick is the first global
	// simulation tick at which the effect exists and needs a source sample.
	struct EffectDesc
	{
		std::shared_ptr<const EffectRecipe> recipe;
		EffectKey key;                       // optional identity; not used by the simulation
		std::uint32_t seed{ 0 };
		Tick startTick{ 0 };
		TimeDomain timeDomain{ TimeDomain::Simulation };
		float intensity{ 1.0f };             // committed per-effect brightness multiplier [0,16]
		float spatialScale{ 1.0f };          // host spatial scale b (> 0)
		std::string emitterKey;              // stable source key ("solar:eject", "cube", ...)
	};

	// One source input for the tick being stepped (07 C0). emitScale and
	// radianceScale are finite non-negative multipliers that only scale newly
	// born samples; the emitterKey is optional and used only by the session
	// adapter to resolve a handle before the frame reaches the world.
	struct SourceFrame
	{
		EffectId id;
		Sample sample;
		float emitScale{ 1.0f };
		float radianceScale{ 1.0f };
		bool breakBefore{ false };
		std::string emitterKey;
	};

	// One centerline sample of an effect snapshot. arcLength is cumulative in
	// world units within the segment (the first point of a segment is 0);
	// segmentId starts at 1; a breakBefore sample opens the next segment.
	struct CenterlinePoint
	{
		Tick tick{ 0 };
		Vec3 position{};
		Vec3 velocity{};
		double arcLength{ 0.0 };
		std::uint32_t segmentId{ 0 };
		float emitScale{ 1.0f };
		float radianceScale{ 1.0f };
	};

	// One live spark (07 C0, C5). radius is already a world radius
	// (0.5 * diameter * spatialScale). radianceScale carries only the birth
	// sample multiplier; recipe/effect intensity is applied by the view layer:
	//   linearColor = color(age) * recipe.intensity * effect.intensity * radianceScale
	//   coverage    = radiance(age) (clamped to [0,1])
	struct ParticleSnapshot
	{
		std::uint32_t particleIndex{ 0 };
		Tick birthTick{ 0 };
		std::uint32_t lifeTicks{ 0 };
		Vec3 position{};
		Vec3 velocity{};
		float radius{ 0.0f };
		float emitScale{ 1.0f };
		float radianceScale{ 1.0f };
		float ageNormalized{ 0.0f };
	};

	// Deep-copied view of one live effect. Every container owns its data and
	// no pointer refers to a slot the next step may reuse. The recipe shared
	// pointer keeps the read-only resource alive across reloads.
	struct EffectSnapshot
	{
		EffectId id;
		std::uint32_t effectOrdinal{ 0 };
		std::shared_ptr<const EffectRecipe> recipe;
		std::string emitterKey;
		Tick startTick{ 0 };
		Tick stopTick{ 0 };
		std::uint32_t seed{ 0 };
		TimeDomain timeDomain{ TimeDomain::Simulation };
		float intensity{ 1.0f };
		float spatialScale{ 1.0f };
		bool started{ false };
		bool draining{ false };
		bool coreActive{ false };
		Vec3 corePosition{};
		float coreRadius{ 0.0f };
		float coreAgeNormalized{ 0.0f };
		float coreEmitScale{ 1.0f };
		float coreRadianceScale{ 1.0f };
		bool hasSample{ false };
		Tick sampleTick{ 0 };
		Vec3 samplePosition{};
		Vec3 sampleVelocity{};
		std::vector<CenterlinePoint> centerline;
		std::vector<ParticleSnapshot> particles;
		std::uint64_t emittedParticles{ 0 };
		std::uint64_t droppedParticles{ 0 };
	};

	struct WorldBounds
	{
		bool valid{ false };
		Vec3 min{};
		Vec3 max{};
	};

	struct WorldStats
	{
		std::uint32_t slotCapacity{ kEffectSlotCapacity };
		std::uint32_t liveEffects{ 0 };
		std::uint32_t activeEffects{ 0 };
		std::uint32_t emittingEffects{ 0 };
		std::uint32_t drainingEffects{ 0 };
		std::uint64_t liveParticles{ 0 };
		std::uint64_t emittedParticles{ 0 };
		std::uint64_t droppedParticles{ 0 };
		std::uint64_t retiredEffects{ 0 };
		std::uint64_t eventCount{ 0 };
	};

	struct EffectEvent
	{
		EffectEventKind kind{ EffectEventKind::Spawned };
		EffectId id;
		Tick tick{ 0 };
		StopReason reason{ StopReason::None };
	};

	// Owning, read-only value returned by snapshot()/freeze(). self contained:
	// arrays are copied, nothing references live pools.
	struct WorldSnapshot
	{
		std::uint64_t sessionGeneration{ 0 };
		Tick tick{ 0 };        // last processed tick (nextTick - 1 before the first step)
		Tick nextTick{ 0 };    // tick the next step() must pass
		bool initialized{ false };
		std::vector<EffectSnapshot> effects;
		std::vector<EffectEvent> events; // pending events at snapshot time (drainEvents clears them)
		WorldBounds bounds;
		WorldStats stats;
	};

	struct EventSink
	{
		virtual void onEvent(const EffectEvent& event) = 0;
		virtual ~EventSink() = default;
	};

	// Snapshot sink used by drainEvents when the caller only wants the values.
	struct VectorEventSink : EventSink
	{
		std::vector<EffectEvent> events;
		void onEvent(const EffectEvent& event) override { events.push_back(event); }
	};

	// Pure CPU effect world. Not thread safe; one host drives it.
	class EffectWorld
	{
	public:
		EffectWorld();
		~EffectWorld();

		// Spawns one effect. startTick must be >= the next tick to execute.
		// Capacity exhaustion returns CapacityExceeded and commits nothing.
		Result<EffectId> spawn(const EffectDesc& desc);

		// Advances exactly one tick. All sources are validated before anything
		// is mutated; a rejected step leaves the previous state untouched.
		Result<void> step(Tick tick, const std::vector<SourceFrame>& sources);

		// Stops an effect. Drain keeps the residual trail/particles and removes
		// the core; Immediate clears everything now. A repeated Drain is a
		// no-op; Drain can be upgraded to Immediate. Retired handles return
		// StaleHandle.
		Result<void> stop(EffectId id, StopMode mode, StopReason reason);

		// Deep, owning copy. Does not advance time and does not clear events.
		WorldSnapshot snapshot() const;

		// Clears every handle, particle, history, event and emission remainder;
		// newGeneration becomes the session generation and firstTick the tick
		// the next step must pass. g must be a new (different, non-zero)
		// generation; an invalid call keeps the existing world untouched.
		void reset(std::uint64_t newGeneration, Tick firstTick);

		// Moves pending events to the sink in occurrence order and clears the
		// pending queue.
		void drainEvents(EventSink& sink);

		// Read-only accessors used by the session adapter.
		std::uint64_t generation() const { return mGeneration; }
		Tick nextTick() const { return mNextTick; }
		bool hasStepped() const { return mHasStepped; }
		bool liveSlot(std::uint32_t slot) const;
		EffectId idForSlot(std::uint32_t slot) const;
		std::optional<EffectId> findLiveByEmitterKey(const std::string& emitterKey) const;
		std::uint32_t liveCount() const { return mLiveCount; }

	private:
		struct Spark
		{
			bool live{ false };
			Tick birthTick{ 0 };
			std::uint32_t lifeTicks{ 0 };
			Vec3 position{};
			Vec3 velocity{};
			float radius{ 0.0f };
			float emitScale{ 1.0f };
			float radianceScale{ 1.0f };
			std::uint32_t particleIndex{ 0 };
		};

		struct Slot
		{
			bool live{ false };
			std::uint32_t slotGeneration{ 0 };
			EffectDesc desc;
			EffectId id;
			bool started{ false };
			bool draining{ false };
			bool coreActive{ false };
			bool sampleSeen{ false };
			Tick stopTick{ 0 };
			StopReason stopReason{ StopReason::None };
			Tick sampleTick{ 0 };
			Sample sample;
			float lastEmitScale{ 1.0f };
			float lastRadianceScale{ 1.0f };
			bool spawnedEventSent{ false };
			bool emissionStoppedEventSent{ false };
			bool retiredEventSent{ false };
			std::vector<Spark> sparks; // fixed capacity vector, live flags
			std::uint32_t liveParticles{ 0 };
			std::uint64_t emittedParticles{ 0 };
			std::uint64_t droppedParticles{ 0 };
			double emissionRemainder{ 0.0 };
			std::uint32_t rngState{ 0 }; // xorshift32 stream, one per effect
			TrailHistory history;
			// emitScale / radianceScale of each retained trail sample, keyed by tick.
			std::map<Tick, std::pair<float, float>> historyScales;
		};

		Spark* findFreeSpark(Slot& slot);
		void emitSpark(Slot& slot, Tick tick, const Sample& sample, float emitScale, float radianceScale);
		void retireSlot(Slot& slot, Tick tick, StopReason reason);
		void appendEvent(EffectEventKind kind, const EffectId& id, Tick tick, StopReason reason);
		std::uint32_t nextRandom(Slot& slot);
		std::uint32_t rngReset(std::uint32_t seed) const;

		std::uint64_t mGeneration{ 0 };
		Tick mFirstTick{ 0 };
		Tick mNextTick{ 0 };
		Tick mLastTick{ -1 };
		bool mHasStepped{ false };
		std::uint32_t mLiveCount{ 0 };
		std::uint32_t mActiveCount{ 0 };
		std::uint32_t mRetiredCount{ 0 };
		std::vector<Slot> mSlots;
		std::vector<EffectEvent> mEvents;
	};
}
