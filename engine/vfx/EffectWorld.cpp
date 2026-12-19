// VFX effect system — pure CPU effect simulation implementation (07 C3, 09 §A).

#include "engine/vfx/EffectWorld.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace GL_VFX
{
	namespace
	{
		constexpr double kPi = 3.14159265358979323846;
		constexpr double kTickSeconds = 1.0 / kVfxTicksPerSecond;

		bool finiteNonNegative(float value)
		{
			return std::isfinite(value) && value >= 0.0f;
		}

		void includePoint(WorldBounds& bounds, const Vec3& position)
		{
			if (!bounds.valid)
			{
				bounds.valid = true;
				bounds.min = position;
				bounds.max = position;
				return;
			}
			bounds.min.x = std::min(bounds.min.x, position.x);
			bounds.min.y = std::min(bounds.min.y, position.y);
			bounds.min.z = std::min(bounds.min.z, position.z);
			bounds.max.x = std::max(bounds.max.x, position.x);
			bounds.max.y = std::max(bounds.max.y, position.y);
			bounds.max.z = std::max(bounds.max.z, position.z);
		}
	}

	EffectWorld::EffectWorld()
	{
		mSlots.resize(kEffectSlotCapacity);
	}

	EffectWorld::~EffectWorld() = default;

	std::uint32_t EffectWorld::rngReset(std::uint32_t seed) const
	{
		// xorshift32 must never hold zero; seed 0 maps to the golden-ratio
		// constant so two effects with seeds 0 and 0x9E3779B9 differ while
		// every non-zero seed is used literally.
		return seed == 0u ? 0x9E3779B9u : seed;
	}

	std::uint32_t EffectWorld::nextRandom(Slot& slot)
	{
		std::uint32_t x = slot.rngState;
		x ^= x << 13;
		x ^= x >> 17;
		x ^= x << 5;
		slot.rngState = x;
		return x;
	}

	void EffectWorld::appendEvent(EffectEventKind kind, const EffectId& id, Tick tick, StopReason reason)
	{
		EffectEvent event{};
		event.kind = kind;
		event.id = id;
		event.tick = tick;
		event.reason = reason;
		mEvents.push_back(event);
	}

	bool EffectWorld::liveSlot(std::uint32_t slot) const
	{
		return slot < mSlots.size() && mSlots[slot].live;
	}

	EffectId EffectWorld::idForSlot(std::uint32_t slot) const
	{
		if (slot < mSlots.size() && mSlots[slot].live)
		{
			return mSlots[slot].id;
		}
		return EffectId{};
	}

	std::optional<EffectId> EffectWorld::findLiveByEmitterKey(const std::string& emitterKey) const
	{
		if (emitterKey.empty())
		{
			return std::nullopt;
		}
		for (const Slot& slot : mSlots)
		{
			if (slot.live && slot.desc.emitterKey == emitterKey)
			{
				return slot.id;
			}
		}
		return std::nullopt;
	}

	void EffectWorld::reset(std::uint64_t newGeneration, Tick firstTick)
	{
		// g must be a new (different, non-zero) generation; invalid calls leave
		// the existing world untouched (void entry point, no partial mutation).
		if (newGeneration == 0 || newGeneration == mGeneration || firstTick < 0)
		{
			return;
		}
		mSlots.assign(kEffectSlotCapacity, Slot{});
		mEvents.clear();
		mGeneration = newGeneration;
		mFirstTick = firstTick;
		mNextTick = firstTick;
		mLastTick = firstTick - 1;
		mHasStepped = false;
		mLiveCount = 0;
		mActiveCount = 0;
		mRetiredCount = 0;
	}

	Result<EffectId> EffectWorld::spawn(const EffectDesc& desc)
	{
		if (!desc.recipe)
		{
			return Result<EffectId>::failure(makeError(ErrorCode::InvalidField, "spawn", "recipe", "missing recipe"));
		}
		const Result<void> validated = validateRecipe(*desc.recipe);
		if (!validated)
		{
			return Result<EffectId>::failure(validated.error);
		}
		if (!std::isfinite(desc.intensity) || desc.intensity < 0.0f || desc.intensity > 16.0f)
		{
			return Result<EffectId>::failure(makeError(ErrorCode::InvalidField, "spawn", "intensity", "intensity must be finite and in [0,16]"));
		}
		if (!std::isfinite(desc.spatialScale) || !(desc.spatialScale > 0.0f))
		{
			return Result<EffectId>::failure(makeError(ErrorCode::InvalidField, "spawn", "spatialScale", "spatialScale must be finite and > 0"));
		}
		if (desc.startTick < 0 || desc.startTick < mNextTick)
		{
			return Result<EffectId>::failure(makeError(ErrorCode::OutOfRange, "spawn", "startTick", "startTick must be >= the next tick to execute"));
		}
		if (!desc.emitterKey.empty())
		{
			for (const Slot& slot : mSlots)
			{
				if (slot.live && slot.desc.emitterKey == desc.emitterKey)
				{
					return Result<EffectId>::failure(makeError(ErrorCode::InvalidField, "spawn", "emitterKey", "an effect with this emitterKey is already live"));
				}
			}
		}

		std::uint32_t chosen = kEffectSlotCapacity;
		for (std::uint32_t i = 0; i < mSlots.size(); ++i)
		{
			if (!mSlots[i].live)
			{
				chosen = i;
				break;
			}
		}
		if (chosen == kEffectSlotCapacity)
		{
			return Result<EffectId>::failure(makeError(ErrorCode::CapacityExceeded, "spawn", "slots", "all effect slots are live"));
		}

		Slot& slot = mSlots[chosen];
		const std::uint32_t previousSlotGeneration = slot.slotGeneration;
		slot = Slot{};
		slot.live = true;
		slot.slotGeneration = previousSlotGeneration + 1; // 0 -> 1 for a fresh slot; bumped every reuse
		slot.desc = desc;
		slot.id.sessionGeneration = mGeneration;
		slot.id.slot = chosen;
		slot.id.slotGeneration = slot.slotGeneration;
		slot.rngState = rngReset(desc.seed);
		slot.lastEmitScale = 1.0f;
		slot.lastRadianceScale = 1.0f;
		if (desc.recipe->sparks.has_value())
		{
			slot.sparks.resize(static_cast<std::size_t>(desc.recipe->sparks->capacity));
		}
		mLiveCount += 1;
		appendEvent(EffectEventKind::Spawned, slot.id, desc.startTick, StopReason::None);
		return Result<EffectId>::success(slot.id);
	}

	EffectWorld::Spark* EffectWorld::findFreeSpark(Slot& slot)
	{
		for (Spark& spark : slot.sparks)
		{
			if (!spark.live)
			{
				return &spark;
			}
		}
		return nullptr;
	}

	void EffectWorld::emitSpark(Slot& slot, Tick tick, const Sample& sample, float emitScale, float radianceScale)
	{
		const SparksConfig& config = *slot.desc.recipe->sparks;

		// Every particle consumes exactly four random numbers in a fixed order:
		// lifetime (inclusive integer range), azimuth, height, speed magnitude.
		// The draws happen even when the pool is full so a full pool never
		// banks randomness for a later burst (09 §A).
		const std::uint32_t rLife = nextRandom(slot);
		const std::uint32_t rAzimuth = nextRandom(slot);
		const std::uint32_t rHeight = nextRandom(slot);
		const std::uint32_t rSpeed = nextRandom(slot);

		Spark* spark = findFreeSpark(slot);
		if (!spark)
		{
			slot.droppedParticles += 1;
			return;
		}

		const std::uint32_t lifeSpan = static_cast<std::uint32_t>(config.lifeMax - config.lifeMin + 1);
		const std::uint32_t lifeTicks = static_cast<std::uint32_t>(config.lifeMin) + (rLife % lifeSpan);
		const double azimuth = (static_cast<double>(rAzimuth) / 4294967296.0) * 2.0 * kPi;
		const double z = (static_cast<double>(rHeight) / 4294967296.0) * 2.0 - 1.0;
		const double radial = std::sqrt(std::max(0.0, 1.0 - z * z));
		const double speed = static_cast<double>(config.speedMin)
			+ (static_cast<double>(rSpeed) / 4294967296.0) * static_cast<double>(config.speedMax - config.speedMin);

		const Vec3 direction(radial * std::cos(azimuth), radial * std::sin(azimuth), z);
		const Vec3 inherited = sample.velocity * static_cast<double>(config.inheritVelocity);

		*spark = Spark{};
		spark->live = true;
		spark->birthTick = tick;
		spark->lifeTicks = lifeTicks;
		spark->position = sample.worldPosition;
		spark->velocity = inherited + direction * speed;
		spark->radius = 0.5f * config.diameter * slot.desc.spatialScale;
		spark->emitScale = emitScale;
		spark->radianceScale = radianceScale;
		spark->particleIndex = static_cast<std::uint32_t>(spark - slot.sparks.data());
		slot.liveParticles += 1;
		slot.emittedParticles += 1;
	}

	void EffectWorld::retireSlot(Slot& slot, Tick tick, StopReason reason)
	{
		if (!slot.live)
		{
			return;
		}
		const EffectId id = slot.id;
		slot.live = false;
		slot.draining = true;
		slot.coreActive = false;
		slot.liveParticles = 0;
		for (Spark& spark : slot.sparks)
		{
			spark.live = false;
		}
		slot.sparks.clear();
		slot.history.clear();
		slot.historyScales.clear();
		mLiveCount -= 1;
		mRetiredCount += 1;
		if (!slot.retiredEventSent)
		{
			slot.retiredEventSent = true;
			appendEvent(EffectEventKind::Retired, id, tick, reason);
		}
	}

	Result<void> EffectWorld::step(Tick tick, const std::vector<SourceFrame>& sources)
	{
		if (tick < 0)
		{
			return Result<void>::failure(makeError(ErrorCode::OutOfRange, "step", "tick", "tick must be non-negative"));
		}
		if (tick != mNextTick || (mHasStepped && tick == mLastTick))
		{
			return Result<void>::failure(makeError(ErrorCode::NonMonotonic, "step", "tick",
				"expected tick " + std::to_string(mNextTick) + " but got " + std::to_string(tick)));
		}

		// ---- validation (no mutation until everything is accepted) ----
		// Sources keyed by slot, then processed in slot order (stable key).
		std::vector<const SourceFrame*> bySlot(kEffectSlotCapacity, nullptr);
		for (const SourceFrame& frame : sources)
		{
			const EffectId& id = frame.id;
			if (!id.valid() || id.sessionGeneration != mGeneration)
			{
				return Result<void>::failure(makeError(ErrorCode::StaleHandle, "step", "sources", "source handle belongs to another session generation"));
			}
			if (!mSlots[id.slot].live || mSlots[id.slot].id != id)
			{
				return Result<void>::failure(makeError(ErrorCode::StaleHandle, "step", "sources", "source handle is stale or already retired"));
			}
			if (bySlot[id.slot] != nullptr)
			{
				return Result<void>::failure(makeError(ErrorCode::InvalidField, "step", "sources", "duplicate source id in one step"));
			}
			const Slot& slot = mSlots[id.slot];
			if (slot.draining)
			{
				return Result<void>::failure(makeError(ErrorCode::InvalidField, "step", "sources", "a draining effect must not receive a source sample"));
			}
			if (!(slot.desc.startTick == tick || slot.started))
			{
				return Result<void>::failure(makeError(ErrorCode::InvalidField, "step", "sources", "source provided before the effect start tick"));
			}
			if (!frame.sample.finite())
			{
				return Result<void>::failure(makeError(ErrorCode::InvalidField, "step", "sample", "non-finite world sample"));
			}
			if (frame.sample.tick != tick)
			{
				return Result<void>::failure(makeError(ErrorCode::NonMonotonic, "step", "sample.tick", "source sample tick does not match the stepped tick"));
			}
			if (!finiteNonNegative(frame.emitScale) || !finiteNonNegative(frame.radianceScale))
			{
				return Result<void>::failure(makeError(ErrorCode::InvalidField, "step", "scale", "emitScale and radianceScale must be finite and non-negative"));
			}
			bySlot[id.slot] = &frame;
		}

		for (std::uint32_t i = 0; i < mSlots.size(); ++i)
		{
			const Slot& slot = mSlots[i];
			if (!slot.live || slot.draining)
			{
				continue;
			}
			const bool activeNow = slot.started || slot.desc.startTick <= tick;
			if (activeNow && bySlot[i] == nullptr)
			{
				return Result<void>::failure(makeError(ErrorCode::InvalidField, "step", "sources",
					"missing source sample for active effect slot " + std::to_string(i)));
			}
			if (slot.started && slot.desc.startTick > tick)
			{
				return Result<void>::failure(makeError(ErrorCode::Internal, "step", "sources", "started flag inconsistent with startTick"));
			}
		}

		// ---- execute tick ----
		for (std::uint32_t index = 0; index < mSlots.size(); ++index)
		{
			Slot& slot = mSlots[index];
			if (!slot.live)
			{
				continue;
			}
			const EffectRecipe& recipe = *slot.desc.recipe;

			if (slot.draining)
			{
				// Residual trail/particles age; the frozen emission position and
				// the old sample stay in the snapshot for the view to fade them.
			}
			else
			{
				const SourceFrame& frame = *bySlot[index];
				slot.started = true;
				slot.sampleSeen = true;
				slot.sampleTick = tick;
				slot.sample = frame.sample;
				slot.lastEmitScale = frame.emitScale;
				slot.lastRadianceScale = frame.radianceScale;

				// Trail history: first sample / breakBefore opens a new segment.
				if (recipe.ribbon.has_value())
				{
					const Result<void> appended = slot.history.append(frame.sample, frame.breakBefore);
					if (!appended)
					{
						return Result<void>::failure(appended.error);
					}
					slot.historyScales[tick] = std::make_pair(frame.emitScale, frame.radianceScale);
					// Drop scale keys that no longer correspond to retained samples.
					const Tick oldest = slot.history.samples().empty() ? tick : slot.history.samples().front().tick;
					for (auto it = slot.historyScales.begin(); it != slot.historyScales.end();)
					{
						if (it->first < oldest || it->first > tick)
						{
							it = slot.historyScales.erase(it);
						}
						else
						{
							++it;
						}
					}
					const Tick windowStart = tick - static_cast<Tick>(recipe.ribbon->lifeTicks);
					slot.history.expireBefore(windowStart);
					const Tick kept = slot.history.samples().empty() ? tick : slot.history.samples().front().tick;
					for (auto it = slot.historyScales.begin(); it != slot.historyScales.end();)
					{
						if (it->first < kept)
						{
							it = slot.historyScales.erase(it);
						}
						else
						{
							++it;
						}
					}
				}

				// Core: visible only while the source is emitting.
				if (recipe.core.has_value())
				{
					slot.coreActive = true;
				}

				// Sparks: accumulate rate * emitScale / 60, emit the integer part.
				if (recipe.sparks.has_value())
				{
					slot.emissionRemainder += static_cast<double>(recipe.sparks->rate)
						* static_cast<double>(frame.emitScale) / kVfxTicksPerSecond;
					std::uint32_t count = 0;
					if (slot.emissionRemainder > 0.0)
					{
						count = static_cast<std::uint32_t>(std::floor(slot.emissionRemainder + 1e-9));
						if (count > 0)
						{
							slot.emissionRemainder -= static_cast<double>(count);
							if (slot.emissionRemainder < 0.0)
							{
								slot.emissionRemainder = 0.0;
							}
						}
					}
					for (std::uint32_t n = 0; n < count; ++n)
					{
						emitSpark(slot, tick, frame.sample, frame.emitScale, frame.radianceScale);
					}
				}
			}

			// 1) Remove particles whose lifetime boundary has been reached.
			for (Spark& spark : slot.sparks)
			{
				if (!spark.live)
				{
					continue;
				}
				const Tick age = tick - spark.birthTick;
				if (age >= static_cast<Tick>(spark.lifeTicks))
				{
					spark.live = false;
					slot.liveParticles -= 1;
				}
			}

			// 2) Advance existing particles: position first (old velocity), then
			//    damping is applied to the velocity. Newly emitted particles are
			//    born at the source position with their initial velocity and are
			//    not integrated on the tick they are born.
			if (recipe.sparks.has_value())
			{
				const double damping = static_cast<double>(recipe.sparks->damping);
				for (Spark& spark : slot.sparks)
				{
					if (!spark.live || spark.birthTick == tick)
					{
						continue;
					}
					spark.position += spark.velocity * kTickSeconds;
					spark.velocity *= damping;
				}
			}

			// 3) Drain retirement: once nothing can be drawn any more the slot is
			//    released and the handle becomes stale.
			if (slot.draining)
			{
				bool trailAlive = false;
				if (recipe.ribbon.has_value())
				{
					const Tick life = static_cast<Tick>(recipe.ribbon->lifeTicks);
					for (const Sample& sample : slot.history.samples())
					{
						if (tick - sample.tick < life)
						{
							trailAlive = true;
							break;
						}
					}
				}
				if (slot.liveParticles == 0 && !trailAlive)
				{
					retireSlot(slot, tick, slot.stopReason == StopReason::None ? StopReason::Completed : slot.stopReason);
				}
			}
		}

		mLastTick = tick;
		mNextTick = tick == INT64_MAX ? INT64_MAX : tick + 1;
		mHasStepped = true;
		return Result<void>::success();
	}

	Result<void> EffectWorld::stop(EffectId id, StopMode mode, StopReason reason)
	{
		if (!id.valid() || id.sessionGeneration != mGeneration)
		{
			return Result<void>::failure(makeError(ErrorCode::StaleHandle, "stop", "id", "handle belongs to another session generation"));
		}
		Slot& slot = mSlots[id.slot];
		if (!slot.live || slot.id != id)
		{
			return Result<void>::failure(makeError(ErrorCode::StaleHandle, "stop", "id", "handle is stale or already retired"));
		}
		const Tick stopTick = mLastTick < 0 ? 0 : mLastTick;
		if (mode == StopMode::Drain)
		{
			if (slot.draining)
			{
				return Result<void>::success(); // repeated Drain is a no-op
			}
			slot.draining = true;
			slot.coreActive = false;
			slot.stopTick = stopTick;
			slot.stopReason = reason;
			slot.sample = slot.sample; // frozen emission position (last sample stays)
			if (!slot.emissionStoppedEventSent)
			{
				slot.emissionStoppedEventSent = true;
				appendEvent(EffectEventKind::EmissionStopped, id, stopTick, reason);
			}
			// Nothing left to fade: retire right away (e.g. core-only effect or
			// an effect with no sparks/ribbon).
			bool trailAlive = false;
			if (slot.desc.recipe->ribbon.has_value())
			{
				const Tick life = static_cast<Tick>(slot.desc.recipe->ribbon->lifeTicks);
				for (const Sample& sample : slot.history.samples())
				{
					if (stopTick - sample.tick < life)
					{
						trailAlive = true;
						break;
					}
				}
			}
			if (slot.liveParticles == 0 && !trailAlive)
			{
				retireSlot(slot, stopTick, reason);
			}
			return Result<void>::success();
		}

		// Immediate: clear now, regardless of residual trail/particles.
		if (!slot.emissionStoppedEventSent)
		{
			slot.emissionStoppedEventSent = true;
			appendEvent(EffectEventKind::EmissionStopped, id, stopTick, reason);
		}
		retireSlot(slot, stopTick, reason);
		return Result<void>::success();
	}

	WorldSnapshot EffectWorld::snapshot() const
	{
		WorldSnapshot out{};
		out.sessionGeneration = mGeneration;
		out.tick = mLastTick;
		out.nextTick = mNextTick;
		out.initialized = mHasStepped;

		std::uint32_t active = 0;
		std::uint32_t emitting = 0;
		std::uint32_t draining = 0;
		std::uint64_t liveParticles = 0;
		std::uint64_t emitted = 0;
		std::uint64_t dropped = 0;

		for (std::uint32_t index = 0; index < mSlots.size(); ++index)
		{
			const Slot& slot = mSlots[index];
			if (!slot.live)
			{
				continue;
			}
			const EffectRecipe& recipe = *slot.desc.recipe;
			EffectSnapshot effect{};
			effect.id = slot.id;
			effect.effectOrdinal = index;
			effect.recipe = slot.desc.recipe;
			effect.emitterKey = slot.desc.emitterKey;
			effect.startTick = slot.desc.startTick;
			effect.stopTick = slot.stopTick;
			effect.seed = slot.desc.seed;
			effect.timeDomain = slot.desc.timeDomain;
			effect.intensity = slot.desc.intensity;
			effect.spatialScale = slot.desc.spatialScale;
			effect.started = slot.started;
			effect.draining = slot.draining;
			effect.emittedParticles = slot.emittedParticles;
			effect.droppedParticles = slot.droppedParticles;

			// Core: active only while emitting; the age is used by the view to
			// fade a core if it chooses to keep one; Drain removes the core.
			effect.coreActive = slot.coreActive && recipe.core.has_value() && slot.started && !slot.draining;
			if (effect.coreActive)
			{
				effect.corePosition = slot.sample.worldPosition;
				effect.coreRadius = 0.5f * recipe.core->diameter * slot.desc.spatialScale;
				effect.coreEmitScale = slot.lastEmitScale;
				effect.coreRadianceScale = slot.lastRadianceScale;
				effect.coreAgeNormalized = 0.0f;
				includePoint(out.bounds, effect.corePosition);
			}
			else if (slot.draining && recipe.core.has_value())
			{
				effect.corePosition = slot.sample.worldPosition;
				effect.coreRadius = 0.5f * recipe.core->diameter * slot.desc.spatialScale;
				effect.coreEmitScale = slot.lastEmitScale;
				effect.coreRadianceScale = slot.lastRadianceScale;
				const Tick life = recipe.ribbon.has_value() ? static_cast<Tick>(recipe.ribbon->lifeTicks) : 60;
				const double age = life > 0 ? static_cast<double>(mLastTick - slot.stopTick) / static_cast<double>(life) : 1.0;
				effect.coreAgeNormalized = static_cast<float>(std::clamp(age, 0.0, 1.0));
			}

			effect.hasSample = slot.sampleSeen;
			if (slot.sampleSeen)
			{
				effect.sampleTick = slot.sampleTick;
				effect.samplePosition = slot.sample.worldPosition;
				effect.sampleVelocity = slot.sample.velocity;
			}

			if (recipe.ribbon.has_value() && !slot.history.empty())
			{
				effect.centerline.reserve(slot.history.size());
				for (const Sample& sample : slot.history.samples())
				{
					CenterlinePoint point{};
					point.tick = sample.tick;
					point.position = sample.worldPosition;
					point.velocity = sample.velocity;
					point.arcLength = sample.arcLength;
					point.segmentId = sample.segmentId;
					const auto scaleIt = slot.historyScales.find(sample.tick);
					if (scaleIt != slot.historyScales.end())
					{
						point.emitScale = scaleIt->second.first;
						point.radianceScale = scaleIt->second.second;
					}
					else
					{
						point.emitScale = slot.lastEmitScale;
						point.radianceScale = slot.lastRadianceScale;
					}
					effect.centerline.push_back(point);
					includePoint(out.bounds, point.position);
				}
			}

			effect.particles.reserve(static_cast<std::size_t>(slot.liveParticles));
			for (const Spark& spark : slot.sparks)
			{
				if (!spark.live)
				{
					continue;
				}
				ParticleSnapshot particle{};
				particle.particleIndex = spark.particleIndex;
				particle.birthTick = spark.birthTick;
				particle.lifeTicks = spark.lifeTicks;
				particle.position = spark.position;
				particle.velocity = spark.velocity;
				particle.radius = spark.radius;
				particle.emitScale = spark.emitScale;
				particle.radianceScale = spark.radianceScale;
				const Tick age = mLastTick - spark.birthTick;
				particle.ageNormalized = spark.lifeTicks > 0
					? static_cast<float>(std::clamp(static_cast<double>(age) / static_cast<double>(spark.lifeTicks), 0.0, 1.0))
					: 1.0f;
				effect.particles.push_back(particle);
				includePoint(out.bounds, particle.position);
			}

			liveParticles += slot.liveParticles;
			emitted += slot.emittedParticles;
			dropped += slot.droppedParticles;
			++active;
			if (slot.started && !slot.draining)
			{
				++emitting;
			}
			if (slot.draining)
			{
				++draining;
			}
			out.effects.push_back(std::move(effect));
		}

		out.events = mEvents;
		out.stats.slotCapacity = kEffectSlotCapacity;
		out.stats.liveEffects = mLiveCount;
		out.stats.activeEffects = active;
		out.stats.emittingEffects = emitting;
		out.stats.drainingEffects = draining;
		out.stats.liveParticles = liveParticles;
		out.stats.emittedParticles = emitted;
		out.stats.droppedParticles = dropped;
		out.stats.retiredEffects = mRetiredCount;
		out.stats.eventCount = mEvents.size();
		return out;
	}

	void EffectWorld::drainEvents(EventSink& sink)
	{
		for (const EffectEvent& event : mEvents)
		{
			sink.onEvent(event);
		}
		mEvents.clear();
	}
}
