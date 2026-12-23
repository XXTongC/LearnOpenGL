// Multithreaded render phase 1 — M2 time derivation (07 C02, 10-time-and-solar).
//
// Pure CPU: no GL, no scene, no solar types. deriveTime has no side effects;
// the runtime commits the returned FrameTime once via commitClockState.

#include "engine/frame/FrameTime.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace GL_FRAME
{
	namespace
	{
		constexpr double kTicksPerSecond = 60.0;
		// 2^63: the first double that does not fit into int64.
		constexpr double kInt64MaxAsDouble = 9223372036854775808.0;

		// VFX tick convention (10 §10.1): nearest 60 Hz tick relative to the VFX
		// origin. Forward: originTick + floor(|delta| * 60 + 0.5); reverse:
		// subtract from the origin and clamp at zero. Never +1 per frame.
		std::int64_t tickFromWorldTime(double worldTime, double originSeconds, std::int64_t originTick)
		{
			const double delta = worldTime - originSeconds;
			double magnitude = std::floor(std::fabs(delta) * kTicksPerSecond + 0.5);
			if (!(magnitude >= 0.0))
			{
				magnitude = 0.0; // NaN delta: keep the origin tick.
			}
			if (delta >= 0.0)
			{
				if (magnitude >= kInt64MaxAsDouble)
				{
					return std::numeric_limits<std::int64_t>::max();
				}
				const std::int64_t steps = static_cast<std::int64_t>(magnitude);
				if (originTick > std::numeric_limits<std::int64_t>::max() - steps)
				{
					return std::numeric_limits<std::int64_t>::max();
				}
				const std::int64_t tick = originTick + steps;
				return tick > 0 ? tick : 0;
			}
			if (magnitude >= kInt64MaxAsDouble)
			{
				return 0;
			}
			const std::int64_t steps = static_cast<std::int64_t>(magnitude);
			return originTick > steps ? originTick - steps : 0;
		}
	}

	FrameTime deriveTime(const ClockInput& input, const ClockState& previous)
	{
		FrameTime time{};
		time.sampledAt = input.nowNs;
		time.paused = input.paused;
		const double timeScale = std::isfinite(input.timeScale) ? input.timeScale : 0.0;
		const double fallback = std::isfinite(input.fallbackDeltaSeconds) ? input.fallbackDeltaSeconds : (1.0 / 60.0);

		if (input.paused)
		{
			// Paused: no simulation advance; rawElapsed stays diagnostic. This
			// takes precedence over fixed verification timing so a preview keeps
			// the official world frozen even in a verification run.
			time.gameDt = 0.0;
			time.worldTime = previous.worldTime;
			time.rawElapsed = previous.hasPrevious ? input.nowNs - previous.previousSampleNs : 0;
			time.reset = false;
			time.anomaly = false;
			time.clamped = false;
		}
		else if (input.hasVerificationFrame)
		{
			// Fixed verification timing stays frame-indexed: frame 1 is 1/60 s.
			const double step = input.verificationStepSeconds;
			time.gameDt = step;
			time.worldTime = static_cast<double>(input.verificationFrame) * step * timeScale;
			time.rawElapsed = previous.hasPrevious ? input.nowNs - previous.previousSampleNs : 0;
			time.reset = input.verificationFrame == 1;
			time.anomaly = false;
			time.clamped = false;
		}
		else if (previous.paused || !previous.hasPrevious || !input.hasSample || input.resetOrigin)
		{
			// First frame, explicit reset, missing sample, or resume from pause:
			// a new sample origin, one fallback step, no backlog from the gap.
			time.gameDt = fallback;
			time.worldTime = previous.worldTime + time.gameDt * timeScale;
			time.rawElapsed = 0;
			time.reset = true;
			time.anomaly = false;
			time.clamped = false;
		}
		else
		{
			// Normal interactive frame: raw delta between adjacent accepted samples.
			const bool overflow = (previous.previousSampleNs > 0
					&& input.nowNs > std::numeric_limits<std::int64_t>::max() - previous.previousSampleNs)
				|| (previous.previousSampleNs < 0
					&& input.nowNs < std::numeric_limits<std::int64_t>::min() - previous.previousSampleNs);
			if (overflow)
			{
				// No representable raw delta: same treatment as a non-finite one.
				time.rawElapsed = 0;
				time.anomaly = true;
				time.gameDt = fallback;
			}
			else
			{
				time.rawElapsed = input.nowNs - previous.previousSampleNs;
				const double rawSeconds = static_cast<double>(time.rawElapsed) / 1.0e9;
				if (time.rawElapsed < 0 || !std::isfinite(rawSeconds))
				{
					time.anomaly = true;
					time.gameDt = fallback;
				}
				else if (rawSeconds > input.maxDeltaSeconds)
				{
					time.clamped = true;
					time.gameDt = input.maxDeltaSeconds;
				}
				else
				{
					time.gameDt = rawSeconds;
				}
			}
			time.worldTime = std::max(0.0, previous.worldTime + time.gameDt * timeScale);
			time.reset = false;
		}

		time.tick = tickFromWorldTime(time.worldTime, input.originSeconds, input.originTick);
		time.sampleTime = input.smoothSampling ? time.worldTime : static_cast<double>(time.tick) / kTicksPerSecond;
		return time;
	}

	ClockState commitClockState(const ClockInput& input, const ClockState& previous, const FrameTime& time)
	{
		(void)previous;
		ClockState committed{};
		committed.hasPrevious = input.hasSample;
		committed.previousSampleNs = input.nowNs;
		committed.worldTime = time.worldTime;
		committed.paused = input.paused;
		return committed;
	}

	FixedStepResult advanceFixedStep(const FixedStepConfig& config, FixedStepState& state, double elapsedSeconds)
	{
		FixedStepResult result{};
		const double h = config.fixedStepSeconds;
		if (!(h > 0.0) || !std::isfinite(h) || !std::isfinite(elapsedSeconds) || elapsedSeconds < 0.0)
		{
			// Invalid fixture input: ask for a resync and leave the state untouched.
			result.needsResync = true;
			result.remainder = state.accumulator;
			return result;
		}
		const double accumulated = state.accumulator + elapsedSeconds;
		if (!std::isfinite(accumulated))
		{
			result.needsResync = true;
			result.remainder = state.accumulator;
			return result;
		}
		// The epsilon only absorbs binary rounding of accumulated real time
		// (60 additions of 1/60 s must still reach 50 steps of 20 ms); it never
		// advances a step earlier than 1e-9 * h.
		const double stepsExact = std::floor(accumulated / h + 1e-9);
		if (!(stepsExact >= 0.0))
		{
			result.needsResync = true;
			result.remainder = state.accumulator;
			return result;
		}
		if (stepsExact > static_cast<double>(config.maxSteps))
		{
			// Too far behind: report NeedsResync and keep the previous state so
			// the caller can rebuild instead of spiralling.
			result.needsResync = true;
			result.steps = 0;
			result.remainder = state.accumulator;
			result.previousTime = (state.completedSteps > 0 ? state.completedSteps - 1 : 0) * h;
			result.currentTime = state.completedSteps * h;
			result.alpha = 0.0;
			result.sampleTime = result.currentTime;
			return result;
		}
		const std::int64_t steps = static_cast<std::int64_t>(stepsExact);
		double accumulator = accumulated - static_cast<double>(steps) * h;
		if (accumulator < 0.0)
		{
			accumulator = 0.0; // rounding residue admitted by the epsilon tolerance
		}
		state.accumulator = accumulator;
		state.completedSteps += steps;
		state.started = true;

		result.steps = steps;
		result.remainder = accumulator;
		result.alpha = accumulator / h;
		result.previousTime = (state.completedSteps > 0 ? state.completedSteps - 1 : 0) * h;
		result.currentTime = state.completedSteps * h;
		result.sampleTime = result.previousTime + result.alpha * (result.currentTime - result.previousTime);
		return result;
	}

	Sample sampleFlight(const FlightInput& input, const FrameTime& time)
	{
		Sample sample{};
		sample.planKey = input.planKey;
		sample.position[0] = input.position[0];
		sample.position[1] = input.position[1];
		sample.position[2] = input.position[2];
		sample.arcLength = input.arcLength;
		sample.emitScale = input.emitScale;
		sample.radianceScale = input.radianceScale;
		sample.segmentId = input.segmentId;
		sample.reset = time.reset;

		const bool positionFinite = std::isfinite(input.position[0])
			&& std::isfinite(input.position[1])
			&& std::isfinite(input.position[2]);
		const std::int64_t endTick = input.durationTicks > 0
				&& input.emitTick > std::numeric_limits<std::int64_t>::max() - input.durationTicks
			? std::numeric_limits<std::int64_t>::max()
			: input.emitTick + input.durationTicks;
		const bool tickInRange = time.tick >= input.emitTick && time.tick <= endTick;
		sample.valid = input.hasPlan
			&& input.anchorValid
			&& input.bodyPresentAtTick
			&& tickInRange
			&& positionFinite;
		return sample;
	}
}
