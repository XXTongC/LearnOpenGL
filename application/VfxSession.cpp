// VFX effect system — scene session adapter implementation (07 C4, C7).

#include "application/VfxSession.h"

#include <algorithm>
#include <utility>

namespace GL_RUNTIME
{
	namespace
	{
		// Real-time generic sources advance at most 8 fixed steps per frame; the
		// remainder stays for later frames. A wider jump is a seek (07 C3/C4).
		constexpr GL_VFX::Tick kMaxCatchUpTicks = 8;
	}

	GL_VFX::Result<PreparedVfx> prepareVfx(const GLengine::Serialization::SceneAsset& candidate,
		const GLengine::Serialization::ProjectPaths& /*paths*/)
	{
		PreparedVfx prepared{};
		prepared.fromScene = true;
		// Phase one: the scene document has no VFX section yet (task-30 adds the
		// serialized settings); nothing to prepare, an empty candidate is valid.
		(void)candidate;
		return GL_VFX::Result<PreparedVfx>::success(std::move(prepared));
	}

	VfxSession::VfxSession() = default;

	void VfxSession::adopt(PreparedVfx&& prepared, std::uint64_t generation) noexcept
	{
		if (generation == 0 || generation == mGeneration)
		{
			return;
		}
		mPrepared = std::move(prepared);
		mWorld.reset(generation, 0);
		mGeneration = generation;
		mCurrentTick = -1;
		mActive = true;
		mFrozenSnapshot.reset();
		mHasFrozenFrame = false;
		mFrozenFrameId = 0;
	}

	void VfxSession::setPrepared(PreparedVfx&& prepared)
	{
		mPrepared = std::move(prepared);
	}

	void VfxSession::shutdown()
	{
		mPrepared = PreparedVfx{};
		mFrozenSnapshot.reset();
		mHasFrozenFrame = false;
		mFrozenFrameId = 0;
		mActive = false;
		mCurrentTick = -1;
		// Keep mGeneration as the last committed generation so old handles stay
		// stale (a new adopt() must pass a greater / different generation).
		// The next step after a re-adopt starts from the new generation's tick 0.
		mWorld.reset(mGeneration + 1, 0);
	}

	GL_VFX::Result<void> VfxSession::stepOnce(GL_VFX::Tick tick, SourceProvider& source, std::vector<GL_VFX::EffectEvent>& eventsOut)
	{
		eventsOut.clear();

		std::vector<GL_VFX::EffectDesc> spawns = source.spawnsAt(tick);
		for (const GL_VFX::EffectDesc& desc : spawns)
		{
			if (desc.startTick != tick)
			{
				return GL_VFX::Result<void>::failure(GL_VFX::makeError(GL_VFX::ErrorCode::InvalidField, "session", "startTick",
					"spawnsAt() returned an effect whose startTick does not equal the stepped tick"));
			}
			const GL_VFX::Result<GL_VFX::EffectId> spawned = mWorld.spawn(desc);
			if (!spawned)
			{
				return GL_VFX::Result<void>::failure(spawned.error);
			}
			source.onEffectSpawned(spawned.value, desc);
		}

		const GL_VFX::Result<std::vector<GL_VFX::SourceFrame>> sourcesResult = source.sourcesAt(tick);
		if (!sourcesResult)
		{
			return GL_VFX::Result<void>::failure(sourcesResult.error);
		}
		std::vector<GL_VFX::SourceFrame> frames = sourcesResult.value;
		if (!frames.empty())
		{
			std::sort(frames.begin(), frames.end(), [](const GL_VFX::SourceFrame& a, const GL_VFX::SourceFrame& b)
			{
				if (a.id.slot != b.id.slot)
				{
					return a.id.slot < b.id.slot;
				}
				return a.id.slotGeneration < b.id.slotGeneration;
			});
		}
		const GL_VFX::Result<void> stepped = mWorld.step(tick, frames);
		if (!stepped)
		{
			return GL_VFX::Result<void>::failure(stepped.error);
		}

		std::vector<StopRequest> stops;
		source.onAfterStep(tick, stops);
		for (const StopRequest& request : stops)
		{
			const GL_VFX::Result<void> stopped = mWorld.stop(request.id, request.mode, request.reason);
			if (!stopped)
			{
				return GL_VFX::Result<void>::failure(stopped.error);
			}
		}

		GL_VFX::VectorEventSink sink;
		mWorld.drainEvents(sink);
		eventsOut = std::move(sink.events);
		source.onEvents(eventsOut);
		return GL_VFX::Result<void>::success();
	}

	GL_VFX::Result<void> VfxSession::advanceTo(GL_VFX::Tick target, SourceProvider& source)
	{
		if (!mActive)
		{
			return GL_VFX::Result<void>::failure(GL_VFX::makeError(GL_VFX::ErrorCode::Internal, "session", "active", "no VFX session has been adopted"));
		}
		if (target < 0)
		{
			return GL_VFX::Result<void>::failure(GL_VFX::makeError(GL_VFX::ErrorCode::OutOfRange, "session", "target", "target tick must be non-negative"));
		}
		if (mCurrentTick >= 0 && target == mCurrentTick)
		{
			return GL_VFX::Result<void>::success(); // same tick: no-op
		}
		if (mCurrentTick >= 0 && (target < mCurrentTick || target - mCurrentTick > kMaxCatchUpTicks))
		{
			return seek(target, source);
		}

		const GL_VFX::Tick first = mCurrentTick < 0 ? 0 : mCurrentTick + 1;
		// Note: an adopted generation's first step expects tick 0; hosts with an
		// absolute simulation tick offset should seek() or start at tick 0.
		std::vector<GL_VFX::EffectEvent> events;
		for (GL_VFX::Tick tick = first; tick <= target; ++tick)
		{
			const GL_VFX::Result<void> prepared = source.prepareTick(tick);
			if (!prepared)
			{
				return GL_VFX::Result<void>::failure(prepared.error);
			}
			const GL_VFX::Result<void> result = stepOnce(tick, source, events);
			if (!result)
			{
				return GL_VFX::Result<void>::failure(result.error);
			}
			mCurrentTick = tick;
		}
		return GL_VFX::Result<void>::success();
	}

	GL_VFX::Result<void> VfxSession::seek(GL_VFX::Tick target, SourceProvider& source)
	{
		if (!mActive)
		{
			return GL_VFX::Result<void>::failure(GL_VFX::makeError(GL_VFX::ErrorCode::Internal, "session", "active", "no VFX session has been adopted"));
		}
		if (target < 0)
		{
			return GL_VFX::Result<void>::failure(GL_VFX::makeError(GL_VFX::ErrorCode::OutOfRange, "session", "target", "target tick must be non-negative"));
		}
		if (!source.supportsSeek())
		{
			return GL_VFX::Result<void>::failure(GL_VFX::makeError(GL_VFX::ErrorCode::SeekUnsupported, "session", "seek",
				"this source has no history to rebuild from"));
		}
		const GL_VFX::Result<GL_VFX::Tick> startResult = source.seekStartTick(target);
		if (!startResult)
		{
			return GL_VFX::Result<void>::failure(startResult.error);
		}
		GL_VFX::Tick start = startResult.value;
		if (start < 0 || start > target)
		{
			return GL_VFX::Result<void>::failure(GL_VFX::makeError(GL_VFX::ErrorCode::OutOfRange, "session", "seekStart", "seek start tick must be in [0, target]"));
		}

		// Build the target generation in a temporary world; only commit once the
		// entire replay has succeeded, so a failed seek keeps the old session.
		const std::uint64_t newGeneration = mGeneration + 1;
		VfxSession temp;
		temp.mPrepared = mPrepared;
		temp.mWorld.reset(newGeneration, 0);
		temp.mGeneration = newGeneration;
		temp.mCurrentTick = -1;
		temp.mActive = true;

		// The provider must forget old-generation handles and emission state
		// before the replay; onAdopted() comes after the commit.
		source.onSeekStart();
		std::vector<GL_VFX::EffectEvent> events;
		for (GL_VFX::Tick tick = 0; tick <= target; ++tick)
		{
			if (tick < start)
			{
				// Ticks before the rebuild start are skipped: the provider yields
				// no spawns there and its sources are empty (no historical events
				// are fabricated for skipped intervals).
			}
			const GL_VFX::Result<void> prepared = source.prepareTick(tick);
			if (!prepared)
			{
				return GL_VFX::Result<void>::failure(prepared.error);
			}
			const GL_VFX::Result<void> result = temp.stepOnce(tick, source, events);
			if (!result)
			{
				return GL_VFX::Result<void>::failure(result.error);
			}
			temp.mCurrentTick = tick;
		}

		// Commit: exchange ready state. Old events/history are gone.
		mWorld = std::move(temp.mWorld);
		mPrepared = std::move(temp.mPrepared);
		mGeneration = newGeneration;
		mCurrentTick = target;
		mActive = true;
		mFrozenSnapshot.reset();
		mHasFrozenFrame = false;
		mFrozenFrameId = 0;
		source.onAdopted(mGeneration, mCurrentTick);
		return GL_VFX::Result<void>::success();
	}

	FrameExtras VfxSession::freeze(std::uint64_t frameId) const
	{
		FrameExtras extras{};
		extras.frameId = frameId;
		extras.sceneGeneration = mGeneration;
		if (!mActive)
		{
			return extras;
		}
		if (!mHasFrozenFrame || mFrozenFrameId != frameId || !mFrozenSnapshot)
		{
			mFrozenSnapshot = std::make_shared<const GL_VFX::WorldSnapshot>(mWorld.snapshot());
			mFrozenFrameId = frameId;
			mHasFrozenFrame = true;
		}
		extras.snapshotOwner = mFrozenSnapshot;
		extras.snapshot = mFrozenSnapshot.get();
		return extras;
	}
}
