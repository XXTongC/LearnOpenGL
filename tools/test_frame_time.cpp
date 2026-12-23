// M2 (07 C02 / 10-time-and-solar) — FrameTime + SolarPresentation unit test.
//
// Standalone CPU test: tools/test_frame_time.ps1 compiles this file with
// engine/frame/FrameTime.cpp, scene/solar/SolarPresentation.cpp and
// scene/solar/SolarEjectionSource.cpp (cl /std:c++20). No GL, no scene.
//
// Vectors come from docs/multithread-render/examples/vectors.json and the
// hand calculations in docs/multithread-render/docs/10-time-and-solar.md §10.3.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <vector>

#include "engine/frame/FrameTime.h"
#include "scene/solar/SolarEjectionSource.h"
#include "scene/solar/SolarPresentation.h"

namespace
{
	int gChecks = 0;
	int gFailures = 0;

	bool checkImpl(bool condition, const char* file, int line, const char* expression)
	{
		++gChecks;
		if (!condition)
		{
			++gFailures;
			std::printf("FAIL %s(%d): %s\n", file, line, expression);
		}
		return condition;
	}

#define CHECK(expr) checkImpl((expr), __FILE__, __LINE__, #expr)

	bool near(double a, double b, double eps = 1e-9)
	{
		if (!std::isfinite(a) || !std::isfinite(b))
		{
			return false;
		}
		const double scale = std::max(1.0, std::max(std::fabs(a), std::fabs(b)));
		return std::fabs(a - b) <= eps * scale;
	}

	bool nearVec(const GL_VFX::Vec3& a, const GL_VFX::Vec3& b, double eps = 1e-9)
	{
		return near(a.x, b.x, eps) && near(a.y, b.y, eps) && near(a.z, b.z, eps);
	}

	constexpr double kOneSixty = 1.0 / 60.0;

	GL_FRAME::ClockState previousState(GL_FRAME::Ns previousSampleNs, double worldTime, bool paused = false)
	{
		GL_FRAME::ClockState state{};
		state.hasPrevious = true;
		state.previousSampleNs = previousSampleNs;
		state.worldTime = worldTime;
		state.paused = paused;
		return state;
	}

	GL_FRAME::ClockInput interactiveInput(GL_FRAME::Ns nowNs, double timeScale = 1.0, bool paused = false)
	{
		GL_FRAME::ClockInput input{};
		input.hasSample = true;
		input.nowNs = nowNs;
		input.paused = paused;
		input.timeScale = timeScale;
		return input;
	}

	// Exact-tick helper: verification mode with frame 1 and step == worldTime
	// yields worldTime == step * 1 * 1 without any accumulation rounding.
	std::int64_t tickAt(double worldTime, double originSeconds = 0.0, std::int64_t originTick = 0)
	{
		GL_FRAME::ClockInput input{};
		input.hasSample = true;
		input.nowNs = 1000;
		input.hasVerificationFrame = true;
		input.verificationFrame = 1;
		input.verificationStepSeconds = worldTime;
		input.timeScale = 1.0;
		input.originSeconds = originSeconds;
		input.originTick = originTick;
		GL_FRAME::ClockState previous{};
		return GL_FRAME::deriveTime(input, previous).tick;
	}

	// ------------------------------------------------------------------
	// Clock derivation
	// ------------------------------------------------------------------

	void testClockVectors()
	{
		// vectors.json clock: raw ms, scale, paused -> gameDt / worldAdvance.
		struct Vector
		{
			double rawMs;
			double scale;
			bool paused;
			double gameDt;
			double worldAdvance;
			bool clamped;
		};
		const Vector vectors[] = {
			{ 90.0, 1.0, false, 0.09, 0.09, false },
			{ 400.0, 1.0, false, 0.25, 0.25, true },
			{ 400.0, 1.0, true, 0.0, 0.0, false },
			{ 16.0, 0.0, false, 0.016, 0.0, false },
			{ 25.0, 2.0, false, 0.025, 0.05, false },
		};
		for (const Vector& v : vectors)
		{
			const GL_FRAME::ClockState previous = previousState(1000000000LL, 5.0);
			const GL_FRAME::ClockState previousCopy = previous;
			const GL_FRAME::ClockInput input = interactiveInput(
				1000000000LL + static_cast<GL_FRAME::Ns>(v.rawMs * 1.0e6), v.scale, v.paused);
			const GL_FRAME::FrameTime time = GL_FRAME::deriveTime(input, previous);
			CHECK(near(time.gameDt, v.gameDt));
			CHECK(near(time.worldTime - previous.worldTime, v.worldAdvance));
			CHECK(time.clamped == v.clamped);
			CHECK(!time.anomaly);
			CHECK(!time.reset);
			CHECK(time.paused == v.paused);
			CHECK(time.sampledAt == input.nowNs);
			CHECK(time.rawElapsed == static_cast<GL_FRAME::Ns>(v.rawMs * 1.0e6));
			// deriveTime is pure: the committed state is untouched.
			CHECK(previous.hasPrevious == previousCopy.hasPrevious);
			CHECK(previous.previousSampleNs == previousCopy.previousSampleNs);
			CHECK(previous.worldTime == previousCopy.worldTime);
			CHECK(previous.paused == previousCopy.paused);
		}
	}

	void testClockBoundaries()
	{
		// rawElapsed == 0 is a legal zero delta: no fallback, no anomaly.
		{
			const GL_FRAME::ClockState previous = previousState(5000, 2.0);
			const GL_FRAME::FrameTime time = GL_FRAME::deriveTime(interactiveInput(5000), previous);
			CHECK(time.rawElapsed == 0);
			CHECK(time.gameDt == 0.0);
			CHECK(near(time.worldTime, 2.0));
			CHECK(!time.anomaly && !time.clamped && !time.reset);
		}
		// 0.25 s is the clamp boundary itself: 250 ms passes through unclamped.
		{
			const GL_FRAME::ClockState previous = previousState(0, 1.0);
			const GL_FRAME::FrameTime atLimit = GL_FRAME::deriveTime(interactiveInput(250000000LL), previous);
			CHECK(near(atLimit.gameDt, 0.25));
			CHECK(!atLimit.clamped);
			const GL_FRAME::FrameTime overLimit = GL_FRAME::deriveTime(interactiveInput(250000001LL), previous);
			CHECK(near(overLimit.gameDt, 0.25));
			CHECK(overLimit.clamped);
			CHECK(near(overLimit.worldTime, 1.25));
		}
		// Negative raw delta: anomaly + fallback, worldTime still advances by fallback*scale.
		{
			const GL_FRAME::ClockState previous = previousState(1000000000LL, 3.0);
			const GL_FRAME::FrameTime time = GL_FRAME::deriveTime(interactiveInput(995000000LL), previous);
			CHECK(time.rawElapsed == -5000000LL);
			CHECK(time.anomaly);
			CHECK(!time.clamped);
			CHECK(!time.reset);
			CHECK(near(time.gameDt, kOneSixty));
			CHECK(near(time.worldTime, 3.0 + kOneSixty));
		}
		// Non-finite raw delta: rawElapsed is int64, so NaN cannot be stored; the
		// non-finite guard is exercised with a difference that overflows int64
		// (no representable raw delta) and must behave the same way.
		{
			const GL_FRAME::ClockState previous = previousState(std::numeric_limits<GL_FRAME::Ns>::min() + 1000, 3.0);
			const GL_FRAME::FrameTime time = GL_FRAME::deriveTime(
				interactiveInput(std::numeric_limits<GL_FRAME::Ns>::max() - 1000), previous);
			CHECK(time.anomaly);
			CHECK(!time.clamped);
			CHECK(near(time.gameDt, kOneSixty));
			CHECK(near(time.worldTime, 3.0 + kOneSixty));
		}
		// NaN timeScale is treated as 0: no anomaly, gameDt still derived.
		{
			const GL_FRAME::ClockState previous = previousState(0, 3.0);
			const GL_FRAME::FrameTime time = GL_FRAME::deriveTime(
				interactiveInput(90000000LL, std::numeric_limits<double>::quiet_NaN()), previous);
			CHECK(near(time.gameDt, 0.09));
			CHECK(near(time.worldTime, 3.0));
			CHECK(!time.anomaly && !time.clamped);
			CHECK(std::isfinite(time.worldTime));
		}
		// Infinite timeScale is also non-finite -> 0.
		{
			const GL_FRAME::ClockState previous = previousState(0, 3.0);
			const GL_FRAME::FrameTime time = GL_FRAME::deriveTime(
				interactiveInput(90000000LL, std::numeric_limits<double>::infinity()), previous);
			CHECK(near(time.gameDt, 0.09));
			CHECK(near(time.worldTime, 3.0));
			CHECK(!time.anomaly);
		}
		// timeScale == 0: worldTime frozen, gameDt still measured (no fallback).
		{
			const GL_FRAME::ClockState previous = previousState(0, 7.0);
			const GL_FRAME::FrameTime time = GL_FRAME::deriveTime(interactiveInput(16000000LL, 0.0), previous);
			CHECK(near(time.gameDt, 0.016));
			CHECK(near(time.worldTime, 7.0));
			CHECK(!time.anomaly && !time.clamped);
		}
		// Custom fallback is used for anomalies.
		{
			const GL_FRAME::ClockState previous = previousState(1000, 1.0);
			GL_FRAME::ClockInput input = interactiveInput(500);
			input.fallbackDeltaSeconds = 0.5;
			const GL_FRAME::FrameTime time = GL_FRAME::deriveTime(input, previous);
			CHECK(time.anomaly);
			CHECK(near(time.gameDt, 0.5));
			CHECK(near(time.worldTime, 1.5));
		}
		// First frame: reset, fallback step, no raw delta.
		{
			GL_FRAME::ClockState previous{};
			const GL_FRAME::FrameTime time = GL_FRAME::deriveTime(interactiveInput(9000000000LL), previous);
			CHECK(time.reset);
			CHECK(time.rawElapsed == 0);
			CHECK(near(time.gameDt, kOneSixty));
			CHECK(near(time.worldTime, kOneSixty));
			CHECK(!time.anomaly && !time.clamped);
			CHECK(time.tick == 1);
		}
		// No accepted sample (hasSample=false): no delta can be derived, so the
		// frame is a reset with one fallback step and no backlog.
		{
			const GL_FRAME::ClockState previous = previousState(1000000000LL, 5.0);
			GL_FRAME::ClockInput input = interactiveInput(1500000000LL);
			input.hasSample = false;
			const GL_FRAME::FrameTime time = GL_FRAME::deriveTime(input, previous);
			CHECK(time.reset);
			CHECK(time.rawElapsed == 0);
			CHECK(near(time.gameDt, kOneSixty));
			CHECK(near(time.worldTime, 5.0 + kOneSixty));
			CHECK(!time.anomaly && !time.clamped);
		}
		// resetOrigin: same semantics as a first frame, from the committed worldTime.
		{
			const GL_FRAME::ClockState previous = previousState(1000000000LL, 5.0);
			GL_FRAME::ClockInput input = interactiveInput(1500000000LL);
			input.resetOrigin = true;
			const GL_FRAME::FrameTime time = GL_FRAME::deriveTime(input, previous);
			CHECK(time.reset);
			CHECK(time.rawElapsed == 0);
			CHECK(near(time.gameDt, kOneSixty));
			CHECK(near(time.worldTime, 5.0 + kOneSixty));
			CHECK(!time.anomaly && !time.clamped);
		}
		// resetOrigin with timeScale 2: fallback step is scaled once.
		{
			const GL_FRAME::ClockState previous = previousState(1000000000LL, 5.0);
			GL_FRAME::ClockInput input = interactiveInput(1500000000LL, 2.0);
			input.resetOrigin = true;
			const GL_FRAME::FrameTime time = GL_FRAME::deriveTime(input, previous);
			CHECK(time.reset);
			CHECK(near(time.gameDt, kOneSixty));
			CHECK(near(time.worldTime, 5.0 + 2.0 * kOneSixty));
		}
		// Negative timeScale (finite) is allowed: worldTime moves backwards.
		{
			const GL_FRAME::ClockState previous = previousState(0, 1.0);
			const GL_FRAME::FrameTime time = GL_FRAME::deriveTime(interactiveInput(100000000LL, -1.0), previous);
			CHECK(near(time.gameDt, 0.1));
			CHECK(near(time.worldTime, 0.9));
			CHECK(!time.anomaly && !time.clamped);
			CHECK(time.tick == 54);
		}
		// worldTime never goes below zero on the normal path.
		{
			const GL_FRAME::ClockState previous = previousState(0, 0.01);
			const GL_FRAME::FrameTime time = GL_FRAME::deriveTime(interactiveInput(100000000LL, -1.0), previous);
			CHECK(near(time.worldTime, 0.0));
			CHECK(time.tick == 0);
		}
	}

	void testClockPauseResume()
	{
		// Paused: gameDt 0, worldTime frozen, rawElapsed preserved for diagnostics.
		const GL_FRAME::ClockState running = previousState(0, 2.0);
		const GL_FRAME::ClockInput pauseInput = interactiveInput(400000000LL, 1.0, true);
		const GL_FRAME::FrameTime paused = GL_FRAME::deriveTime(pauseInput, running);
		CHECK(paused.paused);
		CHECK(paused.gameDt == 0.0);
		CHECK(near(paused.worldTime, 2.0));
		CHECK(paused.rawElapsed == 400000000LL);
		CHECK(!paused.reset && !paused.anomaly && !paused.clamped);
		CHECK(paused.tick == 120);
		// Commit the paused frame once.
		const GL_FRAME::ClockState pausedState = GL_FRAME::commitClockState(pauseInput, running, paused);
		CHECK(pausedState.hasPrevious);
		CHECK(pausedState.previousSampleNs == 400000000LL);
		CHECK(near(pausedState.worldTime, 2.0));
		CHECK(pausedState.paused);
		// Resume 400 ms later: new sample origin, no backlog, only one fallback step.
		const GL_FRAME::ClockInput resumeInput = interactiveInput(816000000LL, 1.0, false);
		const GL_FRAME::FrameTime resumed = GL_FRAME::deriveTime(resumeInput, pausedState);
		CHECK(resumed.reset);
		CHECK(!resumed.paused);
		CHECK(resumed.rawElapsed == 0);
		CHECK(near(resumed.gameDt, kOneSixty));
		CHECK(near(resumed.worldTime, 2.0 + kOneSixty));
		CHECK(!resumed.anomaly && !resumed.clamped);
		// Resume with timeScale 2: still only one fallback step, scaled once.
		const GL_FRAME::FrameTime resumedScaled = GL_FRAME::deriveTime(interactiveInput(816000000LL, 2.0, false), pausedState);
		CHECK(resumedScaled.reset);
		CHECK(near(resumedScaled.gameDt, kOneSixty));
		CHECK(near(resumedScaled.worldTime, 2.0 + 2.0 * kOneSixty));
		// A second paused frame keeps rawElapsed as the adjacent sample delta.
		const GL_FRAME::FrameTime pausedAgain = GL_FRAME::deriveTime(interactiveInput(450000000LL, 1.0, true), pausedState);
		CHECK(pausedAgain.paused);
		CHECK(pausedAgain.gameDt == 0.0);
		CHECK(near(pausedAgain.worldTime, 2.0));
		CHECK(pausedAgain.rawElapsed == 50000000LL);
		CHECK(!pausedAgain.reset);
		// Paused on the very first sample: no previous sample -> rawElapsed 0.
		{
			GL_FRAME::ClockState none{};
			const GL_FRAME::FrameTime first = GL_FRAME::deriveTime(interactiveInput(100000000LL, 1.0, true), none);
			CHECK(first.paused);
			CHECK(first.gameDt == 0.0);
			CHECK(first.rawElapsed == 0);
			CHECK(near(first.worldTime, 0.0));
			CHECK(!first.reset);
		}
	}

	void testCommitClockState()
	{
		const GL_FRAME::ClockState previous = previousState(1000, 1.0);
		GL_FRAME::ClockInput input = interactiveInput(2000, 1.0, false);
		GL_FRAME::FrameTime time{};
		time.worldTime = 1.5;
		time.reset = true;
		const GL_FRAME::ClockState committed = GL_FRAME::commitClockState(input, previous, time);
		CHECK(committed.hasPrevious);
		CHECK(committed.previousSampleNs == 2000);
		CHECK(near(committed.worldTime, 1.5));
		CHECK(!committed.paused);
		// hasSample=false clears hasPrevious (the next accepted frame is a first frame).
		input.hasSample = false;
		const GL_FRAME::ClockState cleared = GL_FRAME::commitClockState(input, previous, time);
		CHECK(!cleared.hasPrevious);
		CHECK(cleared.previousSampleNs == 2000);
		// paused is copied from the input, not from the previous state.
		input.hasSample = true;
		input.paused = true;
		const GL_FRAME::ClockState paused = GL_FRAME::commitClockState(input, previous, time);
		CHECK(paused.paused);
		// commit does not mutate its inputs.
		CHECK(previous.hasPrevious && previous.previousSampleNs == 1000 && near(previous.worldTime, 1.0) && !previous.paused);
	}

	void testClockVerification()
	{
		GL_FRAME::ClockState previous{};
		GL_FRAME::Ns nowNs = 5000000000LL;
		for (std::int64_t frame = 1; frame <= 5; ++frame)
		{
			GL_FRAME::ClockInput input{};
			input.hasSample = true;
			input.nowNs = nowNs;
			input.hasVerificationFrame = true;
			input.verificationFrame = frame;
			const GL_FRAME::FrameTime time = GL_FRAME::deriveTime(input, previous);
			CHECK(near(time.gameDt, kOneSixty));
			CHECK(near(time.worldTime, static_cast<double>(frame) * kOneSixty));
			CHECK(time.tick == frame);
			CHECK(time.reset == (frame == 1));
			CHECK(!time.anomaly && !time.clamped && !time.paused);
			CHECK(time.rawElapsed == (frame == 1 ? 0 : 16666666LL));
			previous = GL_FRAME::commitClockState(input, previous, time);
			nowNs += 16666666LL;
		}
		// Verification keeps frame-indexed time even when raw sampling is wild.
		{
			const GL_FRAME::ClockState prev = previousState(0, 0.0);
			GL_FRAME::ClockInput input{};
			input.hasSample = true;
			input.nowNs = 900000000LL; // 0.9 s raw gap, ignored for gameDt
			input.hasVerificationFrame = true;
			input.verificationFrame = 3;
			input.verificationStepSeconds = 0.05;
			input.timeScale = 2.0;
			const GL_FRAME::FrameTime time = GL_FRAME::deriveTime(input, prev);
			CHECK(near(time.gameDt, 0.05));
			CHECK(near(time.worldTime, 3.0 * 0.05 * 2.0));
			CHECK(time.tick == 18);
			CHECK(time.rawElapsed == 900000000LL);
			CHECK(!time.reset && !time.anomaly && !time.clamped);
		}
		// Verification frame 1 with a previous sample still resets.
		{
			const GL_FRAME::ClockState prev = previousState(100, 9.0);
			GL_FRAME::ClockInput input{};
			input.hasSample = true;
			input.nowNs = 200;
			input.hasVerificationFrame = true;
			input.verificationFrame = 1;
			const GL_FRAME::FrameTime time = GL_FRAME::deriveTime(input, prev);
			CHECK(time.reset);
			CHECK(near(time.worldTime, kOneSixty));
			CHECK(time.rawElapsed == 100);
		}
	}

	void testTick()
	{
		// tick240: i/240 s for i = 0..8 -> 0,0,1,1,1,1,2,2,2 (10 §10.3).
		const std::int64_t tick240[] = { 0, 0, 1, 1, 1, 1, 2, 2, 2 };
		for (int i = 0; i < 9; ++i)
		{
			CHECK(tickAt(static_cast<double>(i) / 240.0) == tick240[i]);
		}
		// Half-tick boundary: 0.5/60 rounds up, the neighbouring doubles do not.
		{
			const double half = 0.5 / 60.0;
			CHECK(tickAt(half) == 1);
			CHECK(tickAt(std::nextafter(half, 0.0)) == 0);
			CHECK(tickAt(std::nextafter(half, 1.0)) == 1);
			CHECK(tickAt(0.25 / 60.0) == 0);
			CHECK(tickAt(0.75 / 60.0) == 1);
			CHECK(tickAt(1.0 / 60.0) == 1);
			CHECK(tickAt(1.5 / 60.0) == 2);
		}
		// Rates over 1 s: samples at i/hz for i = 1..hz; count tick changes
		// against the previous sample (tick at i = 0 is 0).
		struct Rate
		{
			int hz;
			int newTicks;
			int sameTick;
		};
		const Rate rates[] = {
			{ 60, 60, 0 }, { 120, 60, 60 }, { 144, 60, 84 }, { 200, 60, 140 }, { 240, 60, 180 },
		};
		for (const Rate& rate : rates)
		{
			// Drive deriveTime with integer-nanosecond samples at i/hz.
			GL_FRAME::ClockState previous = previousState(0, 0.0);
			std::int64_t previousTick = 0;
			int newTicks = 0;
			int sameTick = 0;
			for (int i = 1; i <= rate.hz; ++i)
			{
				const GL_FRAME::Ns nowNs = static_cast<GL_FRAME::Ns>(
					(static_cast<double>(i) * 1.0e9) / static_cast<double>(rate.hz));
				const GL_FRAME::ClockInput input = interactiveInput(nowNs, 1.0, false);
				const GL_FRAME::FrameTime time = GL_FRAME::deriveTime(input, previous);
				if (time.tick != previousTick)
				{
					++newTicks;
				}
				else
				{
					++sameTick;
				}
				previousTick = time.tick;
				previous = GL_FRAME::commitClockState(input, previous, time);
			}
			CHECK(newTicks == rate.newTicks);
			CHECK(sameTick == rate.sameTick);
		}
		// Reverse: negative timeScale walks worldTime back; tick is derived from
		// the origin, never incremented per frame.
		{
			const GL_FRAME::ClockState previous = previousState(0, 1.0);
			const GL_FRAME::FrameTime time = GL_FRAME::deriveTime(interactiveInput(100000000LL, -1.0), previous);
			CHECK(near(time.worldTime, 0.9));
			CHECK(time.tick == 54);
		}
		// Origin: tick = originTick + round((worldTime - originSeconds) * 60).
		CHECK(tickAt(10.5, 10.0, 600) == 630);
		CHECK(tickAt(10.0, 10.0, 600) == 600);
		CHECK(tickAt(9.5, 10.0, 600) == 570);
		CHECK(tickAt(8.0, 10.0, 600) == 480);
		CHECK(tickAt(8.0, 10.0, 100) == 0); // would go below zero -> clamp
		CHECK(tickAt(8.0, 10.0, 120) == 0); // originTick == magnitude -> 0
		CHECK(tickAt(8.0, 10.0, 121) == 1);
		CHECK(tickAt(-1.0, 0.0, 0) == 0);
		CHECK(tickAt(-1.0, 0.0, 60) == 0);
		CHECK(tickAt(-0.5, 0.0, 60) == 30);
		CHECK(tickAt(0.0, 0.0, 0) == 0);
		// A worldTime of 0 with a non-zero origin is still relative to the origin.
		CHECK(tickAt(0.0, 10.0, 600) == 0);
		// Same worldTime twice -> same tick (not +1 per frame).
		CHECK(tickAt(0.5) == tickAt(0.5));
		// continuousTick is the unrounded counterpart; deriveTime.tick is its
		// nearest-integer rounding, clamped at zero.
		const double samples[] = { -2.0, -0.5, 0.0, 0.004, 0.5 / 60.0, 1.0 / 60.0, 0.5, 1.0, 2.5, 10.0 };
		for (double worldTime : samples)
		{
			for (std::int64_t originTick : { 0LL, 600LL })
			{
				const double u = GL_SOLAR::continuousTick(worldTime, 0.0, originTick);
				CHECK(u >= 0.0);
				const std::int64_t expected = static_cast<std::int64_t>(std::floor(u + 0.5));
				CHECK(tickAt(worldTime, 0.0, originTick) == expected);
			}
		}
		for (double worldTime : { 8.0, 8.5, 9.0, 9.5, 10.0, 10.5, 11.0 })
		{
			const double u = GL_SOLAR::continuousTick(worldTime, 10.0, 600);
			CHECK(tickAt(worldTime, 10.0, 600) == static_cast<std::int64_t>(std::floor(u + 0.5)));
		}
		CHECK(GL_SOLAR::continuousTick(1.0, 0.0, 0) == 60.0);
		CHECK(near(GL_SOLAR::continuousTick(0.5, 0.2, 12), 12.0 + 0.3 * 60.0));
		CHECK(GL_SOLAR::continuousTick(0.0, 1.0, 0) == 0.0);
		CHECK(GL_SOLAR::continuousTick(std::numeric_limits<double>::quiet_NaN(), 0.0, 5) == 0.0);
		CHECK(GL_SOLAR::continuousTick(std::numeric_limits<double>::infinity(), 0.0, 5) == 0.0);
	}

	// ------------------------------------------------------------------
	// Fixed-step interpolation fixture
	// ------------------------------------------------------------------

	void testFixedStep()
	{
		GL_FRAME::FixedStepConfig config{};
		config.fixedStepSeconds = 0.02;
		config.maxSteps = 8;

		// vectors.json interpolation: h=20 ms, elapsed=47 ms.
		{
			GL_FRAME::FixedStepState state{};
			const GL_FRAME::FixedStepResult result = GL_FRAME::advanceFixedStep(config, state, 0.047);
			CHECK(!result.needsResync);
			CHECK(result.steps == 2);
			CHECK(state.started);
			CHECK(state.completedSteps == 2);
			CHECK(near(result.remainder, 0.007));
			CHECK(near(result.alpha, 0.35));
			CHECK(near(result.previousTime, 0.02));
			CHECK(near(result.currentTime, 0.04));
			CHECK(near(result.sampleTime, 0.027));
			CHECK(near(state.accumulator, 0.007));
		}
		// The same 47 ms split over two queries gives the same state.
		{
			GL_FRAME::FixedStepState state{};
			const GL_FRAME::FixedStepResult first = GL_FRAME::advanceFixedStep(config, state, 0.02);
			CHECK(first.steps == 1);
			CHECK(near(first.remainder, 0.0));
			CHECK(near(first.alpha, 0.0));
			CHECK(near(first.sampleTime, 0.0)); // alpha 0 -> previousTime
			const GL_FRAME::FixedStepResult second = GL_FRAME::advanceFixedStep(config, state, 0.027);
			CHECK(second.steps == 1);
			CHECK(state.completedSteps == 2);
			CHECK(near(second.remainder, 0.007));
			CHECK(near(second.alpha, 0.35));
			CHECK(near(second.previousTime, 0.02));
			CHECK(near(second.currentTime, 0.04));
			CHECK(near(second.sampleTime, 0.027));
		}
		// Startup: completedSteps == 0 -> previous == current == 0, sampleTime 0.
		{
			GL_FRAME::FixedStepState state{};
			const GL_FRAME::FixedStepResult result = GL_FRAME::advanceFixedStep(config, state, 0.005);
			CHECK(result.steps == 0);
			CHECK(state.completedSteps == 0);
			CHECK(near(result.remainder, 0.005));
			CHECK(near(result.alpha, 0.25));
			CHECK(result.previousTime == 0.0);
			CHECK(result.currentTime == 0.0);
			CHECK(result.sampleTime == 0.0);
			CHECK(!result.needsResync);
		}
		// 160 ms = exactly 8 steps: allowed at maxSteps == 8.
		{
			GL_FRAME::FixedStepState state{};
			const GL_FRAME::FixedStepResult result = GL_FRAME::advanceFixedStep(config, state, 0.160);
			CHECK(!result.needsResync);
			CHECK(result.steps == 8);
			CHECK(state.completedSteps == 8);
			CHECK(near(result.remainder, 0.0));
			CHECK(near(result.alpha, 0.0));
			CHECK(near(result.previousTime, 0.14));
			CHECK(near(result.currentTime, 0.16));
			CHECK(near(result.sampleTime, 0.14)); // alpha 0 -> previousTime
		}
		// 180 ms = 9 steps > maxSteps: NeedsResync and the state is unchanged.
		{
			GL_FRAME::FixedStepState state{};
			state.started = true;
			state.completedSteps = 3;
			state.accumulator = 0.005;
			const GL_FRAME::FixedStepState before = state;
			const GL_FRAME::FixedStepResult result = GL_FRAME::advanceFixedStep(config, state, 0.180);
			CHECK(result.needsResync);
			CHECK(result.steps == 0);
			CHECK(state.started == before.started);
			CHECK(state.completedSteps == before.completedSteps);
			CHECK(state.accumulator == before.accumulator);
			CHECK(near(result.remainder, before.accumulator));
			// The unchanged state still advances normally afterwards.
			const GL_FRAME::FixedStepResult after = GL_FRAME::advanceFixedStep(config, state, 0.160);
			CHECK(!after.needsResync);
			CHECK(after.steps == 8);
			CHECK(state.completedSteps == 11);
		}
		// maxSteps == 0: any step is too many; a sub-step query is fine.
		{
			GL_FRAME::FixedStepConfig zero{};
			zero.fixedStepSeconds = 0.02;
			zero.maxSteps = 0;
			GL_FRAME::FixedStepState state{};
			const GL_FRAME::FixedStepResult small = GL_FRAME::advanceFixedStep(zero, state, 0.005);
			CHECK(!small.needsResync && small.steps == 0);
			const GL_FRAME::FixedStepResult big = GL_FRAME::advanceFixedStep(zero, state, 0.02);
			CHECK(big.needsResync);
			CHECK(state.completedSteps == 0);
			CHECK(near(state.accumulator, 0.005));
		}
		// 60 Hz queries over one second: 50 fixed steps of 20 ms, remainder ~0.
		{
			GL_FRAME::FixedStepState state{};
			std::int64_t totalSteps = 0;
			for (int i = 0; i < 60; ++i)
			{
				const GL_FRAME::FixedStepResult result = GL_FRAME::advanceFixedStep(config, state, 1.0 / 60.0);
				CHECK(!result.needsResync);
				CHECK(result.alpha >= 0.0 && result.alpha < 1.0);
				CHECK(result.remainder >= 0.0 && result.remainder < config.fixedStepSeconds);
				totalSteps += result.steps;
			}
			CHECK(totalSteps == 50);
			CHECK(state.completedSteps == 50);
			CHECK(near(state.completedSteps * config.fixedStepSeconds + state.accumulator, 1.0, 1e-9));
		}
		// Invalid config / elapsed: NeedsResync without touching the state.
		{
			GL_FRAME::FixedStepConfig bad{};
			bad.fixedStepSeconds = 0.0;
			GL_FRAME::FixedStepState state{};
			state.accumulator = 0.01;
			const GL_FRAME::FixedStepResult result = GL_FRAME::advanceFixedStep(bad, state, 0.02);
			CHECK(result.needsResync);
			CHECK(state.accumulator == 0.01);
			CHECK(state.completedSteps == 0);
			GL_FRAME::FixedStepState state2{};
			const GL_FRAME::FixedStepResult negative = GL_FRAME::advanceFixedStep(config, state2, -0.02);
			CHECK(negative.needsResync);
			CHECK(state2.accumulator == 0.0);
		}
	}

	// ------------------------------------------------------------------
	// SolarPresentation: continuous anchors inside a FlightPlan
	// ------------------------------------------------------------------

	GL_SOLAR::BeltSnapshot makeBelt(int count = 12)
	{
		GL_SOLAR::BeltSnapshot belt{};
		belt.sunCenter = GL_VFX::Vec3(0.0, 0.0, 0.0);
		belt.sunRadius = 8.0;
		belt.innerRadius = 110.0;
		belt.outerRadius = 122.0;
		for (int ordinal = 0; ordinal < count; ++ordinal)
		{
			const double angle = 0.37 * static_cast<double>(ordinal) + 0.11;
			const double radius = 112.0 + 0.7 * static_cast<double>(ordinal % 5);
			const double height = ((ordinal % 3) - 1) * 0.6;
			GL_SOLAR::BeltRock rock{};
			rock.group = static_cast<std::uint32_t>(ordinal % 3);
			rock.index = static_cast<std::uint32_t>(ordinal / 3);
			rock.position = GL_VFX::Vec3(radius * std::cos(angle), height, radius * std::sin(angle));
			rock.size = 0.5 + 0.13 * static_cast<double>(ordinal);
			belt.rocks.push_back(rock);
		}
		return belt;
	}

	GL_SOLAR::FlightPlan makePlan(GL_SOLAR::EjectionOutcome outcome)
	{
		GL_SOLAR::EjectionParameters parameters{};
		parameters.seed = 2468u;
		parameters.fallProbability = outcome == GL_SOLAR::EjectionOutcome::Impact ? 1.0f : 0.0f;
		parameters.epochTick = 0;
		parameters.intervalTicks = 1080;
		parameters.residueTicks = 60;
		const GL_SOLAR::BeltSnapshot belt = makeBelt(12);
		const GL_SOLAR::SolarEjectionSource source(parameters, 100);
		const GL_VFX::Result<GL_SOLAR::FlightPlan> result = source.plan(0, belt);
		if (!result.ok)
		{
			CHECK(result.ok);
			return GL_SOLAR::FlightPlan{};
		}
		return result.value;
	}

	void testSolarAnchors()
	{
		const GL_SOLAR::FlightPlan impact = makePlan(GL_SOLAR::EjectionOutcome::Impact);
		const GL_SOLAR::FlightPlan escape = makePlan(GL_SOLAR::EjectionOutcome::Escape);
		CHECK(impact.outcome == GL_SOLAR::EjectionOutcome::Impact);
		CHECK(escape.outcome == GL_SOLAR::EjectionOutcome::Escape);
		CHECK(impact.durationTicks >= 720 && impact.durationTicks <= 840);
		CHECK(escape.durationTicks >= 720 && escape.durationTicks <= 840);
		// Impact ends at the sun (rEnd = sunRadius + bodyRadius < r0); escape
		// ends beyond the belt (rEnd = escapeRadius > r0).
		CHECK(impact.bodyRadius > 0.0 && impact.rEnd < impact.r0);
		CHECK(escape.rEnd > escape.r0);

		const GL_SOLAR::FlightPlan plans[] = { impact, escape };
		for (const GL_SOLAR::FlightPlan& plan : plans)
		{
			const GL_SOLAR::SolarFlight flight(plan);
			const std::int64_t emit = plan.emitTick;
			const std::int64_t end = plan.endTick();

			// Integer u matches the discrete trajectory at every tick in
			// [emitTick, endTick]: position, arc length and both scales.
			for (std::int64_t tick = emit; tick <= end; ++tick)
			{
				const GL_SOLAR::FlightAnchor anchor = GL_SOLAR::anchorAtTick(plan, static_cast<double>(tick));
				const GL_VFX::Result<GL_VFX::Vec3> discrete = flight.bodyPosition(tick);
				CHECK(discrete.ok);
				CHECK(nearVec(anchor.position, discrete.value, 1e-9));
				const GL_VFX::Result<GL_VFX::Sample> sample = flight.sampleAt(tick);
				CHECK(sample.ok);
				CHECK(nearVec(anchor.position, sample.value.worldPosition, 1e-9));
				CHECK(near(anchor.arcLength, sample.value.arcLength, 1e-9));
				CHECK(near(static_cast<double>(anchor.emitScale), static_cast<double>(flight.emitScaleAt(tick)), 1e-6));
				CHECK(near(static_cast<double>(anchor.radianceScale), static_cast<double>(flight.radianceScaleAt(tick)), 1e-6));
				CHECK(anchor.segmentId == 1u);
				CHECK(anchor.valid);
				CHECK(anchor.u == static_cast<double>(tick));
			}

			// Before emit: clamped to the start position, no borrowing from the previous plan.
			{
				const GL_SOLAR::FlightAnchor before = GL_SOLAR::anchorAtTick(plan, static_cast<double>(emit) - 5.0);
				CHECK(nearVec(before.position, plan.startPosition, 1e-12));
				CHECK(before.arcLength == 0.0);
				CHECK(near(static_cast<double>(before.emitScale), 1.0));
				CHECK(near(static_cast<double>(before.radianceScale), 1.0));
				CHECK(before.valid);
				CHECK(before.u == static_cast<double>(emit) - 5.0);
			}
			// After end: clamped to the end state, never sampled from the next plan.
			{
				const GL_SOLAR::FlightAnchor atEnd = GL_SOLAR::anchorAtTick(plan, static_cast<double>(end));
				const GL_SOLAR::FlightAnchor after = GL_SOLAR::anchorAtTick(plan, static_cast<double>(end) + 0.5);
				const GL_SOLAR::FlightAnchor farAfter = GL_SOLAR::anchorAtTick(plan, static_cast<double>(end) + 5000.0);
				CHECK(nearVec(after.position, atEnd.position, 0.0));
				CHECK(after.arcLength == atEnd.arcLength);
				CHECK(after.emitScale == atEnd.emitScale);
				CHECK(after.radianceScale == atEnd.radianceScale);
				CHECK(nearVec(farAfter.position, atEnd.position, 0.0));
				CHECK(after.u == static_cast<double>(end) + 0.5);
				// End state: emit is off; impact radiance peaks at 2, escape fades to 0.
				CHECK(atEnd.emitScale == 0.0f);
				if (plan.outcome == GL_SOLAR::EjectionOutcome::Impact)
				{
					CHECK(near(static_cast<double>(atEnd.radianceScale), 2.0, 1e-6));
				}
				else
				{
					CHECK(near(static_cast<double>(atEnd.radianceScale), 0.0, 1e-6));
				}
			}
			// Same integer tick, different continuous u: the anchor moves inside the tick.
			{
				const std::int64_t tick = emit + plan.durationTicks / 2;
				const GL_SOLAR::FlightAnchor base = GL_SOLAR::anchorAtTick(plan, static_cast<double>(tick));
				const GL_SOLAR::FlightAnchor q1 = GL_SOLAR::anchorAtTick(plan, static_cast<double>(tick) + 0.25);
				const GL_SOLAR::FlightAnchor q2 = GL_SOLAR::anchorAtTick(plan, static_cast<double>(tick) + 0.5);
				const GL_SOLAR::FlightAnchor q3 = GL_SOLAR::anchorAtTick(plan, static_cast<double>(tick) + 0.75);
				CHECK(!nearVec(q1.position, base.position, 1e-9));
				CHECK(!nearVec(q2.position, base.position, 1e-9));
				CHECK(!nearVec(q3.position, base.position, 1e-9));
				CHECK(!nearVec(q1.position, q2.position, 1e-9));
				CHECK(!nearVec(q2.position, q3.position, 1e-9));
				CHECK(base.arcLength < q1.arcLength && q1.arcLength < q2.arcLength && q2.arcLength < q3.arcLength);
				const GL_VFX::Vec3 expected = plan.sunCenter
					+ flight.relativePosition(static_cast<double>(tick - emit) + 0.5);
				CHECK(nearVec(q2.position, expected, 1e-12));
			}
			// Arc length is continuous and non-decreasing across the whole flight.
			{
				double previousArc = -1.0;
				for (int step = 0; step <= 200; ++step)
				{
					const double u = static_cast<double>(emit)
						+ static_cast<double>(plan.durationTicks) * static_cast<double>(step) / 200.0;
					const GL_SOLAR::FlightAnchor anchor = GL_SOLAR::anchorAtTick(plan, u);
					CHECK(anchor.arcLength >= previousArc - 1e-12);
					previousArc = anchor.arcLength;
				}
			}
			// Scales are continuous inside the fade window; the discrete fade
			// constants (18 ticks impact radiance, 90 ticks escape emit+radiance)
			// are the same as SolarFlight::emitScaleAt / radianceScaleAt.
			if (plan.outcome == GL_SOLAR::EjectionOutcome::Impact)
			{
				const double fadeStart = static_cast<double>(plan.durationTicks) - 18.0;
				for (double age = fadeStart - 1.0; age <= static_cast<double>(plan.durationTicks) - 0.001; age += 0.25)
				{
					const double u = static_cast<double>(emit) + age;
					const GL_SOLAR::FlightAnchor a = GL_SOLAR::anchorAtTick(plan, u);
					const GL_SOLAR::FlightAnchor b = GL_SOLAR::anchorAtTick(plan, u + 0.01);
					CHECK(std::fabs(static_cast<double>(a.radianceScale) - static_cast<double>(b.radianceScale)) < 0.002);
					CHECK(a.emitScale == 1.0f);
				}
				CHECK(GL_SOLAR::anchorAtTick(plan, static_cast<double>(emit) + fadeStart - 0.5).radianceScale == 1.0f);
				CHECK(GL_SOLAR::anchorAtTick(plan, static_cast<double>(emit) + fadeStart + 0.5).radianceScale > 1.0f);
				CHECK(GL_SOLAR::anchorAtTick(plan, static_cast<double>(emit) + static_cast<double>(plan.durationTicks) - 0.5).radianceScale < 2.0f);
			}
			else
			{
				const double fadeStart = static_cast<double>(plan.durationTicks) - 90.0;
				for (double age = fadeStart - 1.0; age <= static_cast<double>(plan.durationTicks) - 0.001; age += 0.25)
				{
					const double u = static_cast<double>(emit) + age;
					const GL_SOLAR::FlightAnchor a = GL_SOLAR::anchorAtTick(plan, u);
					const GL_SOLAR::FlightAnchor b = GL_SOLAR::anchorAtTick(plan, u + 0.01);
					CHECK(std::fabs(static_cast<double>(a.radianceScale) - static_cast<double>(b.radianceScale)) < 0.002);
					CHECK(std::fabs(static_cast<double>(a.emitScale) - static_cast<double>(b.emitScale)) < 0.002);
				}
				CHECK(GL_SOLAR::anchorAtTick(plan, static_cast<double>(emit) + fadeStart - 0.5).emitScale == 1.0f);
				CHECK(GL_SOLAR::anchorAtTick(plan, static_cast<double>(emit) + fadeStart + 0.5).emitScale < 1.0f);
				CHECK(GL_SOLAR::anchorAtTick(plan, static_cast<double>(emit) + static_cast<double>(plan.durationTicks) - 0.5).emitScale > 0.0f);
			}
		}
		// Non-finite position -> anchor invalid.
		{
			GL_SOLAR::FlightPlan broken = impact;
			broken.sunCenter.x = std::numeric_limits<double>::quiet_NaN();
			const GL_SOLAR::FlightAnchor anchor = GL_SOLAR::anchorAtTick(broken, static_cast<double>(broken.emitTick) + 10.0);
			CHECK(!anchor.valid);
			CHECK(!std::isfinite(anchor.position.x) || !std::isfinite(anchor.position.y) || !std::isfinite(anchor.position.z));
		}
	}

	void testSolarPlanKey()
	{
		const GL_SOLAR::FlightPlan impact = makePlan(GL_SOLAR::EjectionOutcome::Impact);
		const GL_SOLAR::FlightPlan escape = makePlan(GL_SOLAR::EjectionOutcome::Escape);
		const std::uint64_t key = GL_SOLAR::flightPlanKey(impact);
		CHECK(key == GL_SOLAR::flightPlanKey(impact));
		CHECK(key != GL_SOLAR::flightPlanKey(escape));
		{
			GL_SOLAR::FlightPlan changed = impact;
			changed.emitTick += 1;
			CHECK(GL_SOLAR::flightPlanKey(changed) != key);
		}
		{
			GL_SOLAR::FlightPlan changed = impact;
			changed.periodIndex += 1;
			CHECK(GL_SOLAR::flightPlanKey(changed) != key);
		}
		{
			GL_SOLAR::FlightPlan changed = impact;
			changed.seed ^= 1u;
			CHECK(GL_SOLAR::flightPlanKey(changed) != key);
		}
		{
			GL_SOLAR::FlightPlan changed = impact;
			changed.durationTicks += 1;
			CHECK(GL_SOLAR::flightPlanKey(changed) != key);
		}
		{
			GL_SOLAR::FlightPlan changed = impact;
			changed.outcome = GL_SOLAR::EjectionOutcome::Escape;
			CHECK(GL_SOLAR::flightPlanKey(changed) != key);
		}
		// Fields outside the key contract do not change it.
		{
			GL_SOLAR::FlightPlan changed = impact;
			changed.residueTicks += 5;
			changed.theta0 += 0.25;
			changed.rEnd += 1.0;
			CHECK(GL_SOLAR::flightPlanKey(changed) == key);
		}
		// Hard-coded FNV-1a 64 regression value for a fixed plan (field order:
		// emitTick, periodIndex, seed, durationTicks, outcome; little-endian bytes).
		{
			GL_SOLAR::FlightPlan fixed{};
			fixed.emitTick = 100;
			fixed.periodIndex = 7;
			fixed.seed = 2468u;
			fixed.durationTicks = 780;
			fixed.outcome = GL_SOLAR::EjectionOutcome::Escape;
			CHECK(GL_SOLAR::flightPlanKey(fixed) == 0xA68C03614D6DA6C9ULL);
		}
	}

	void testSolarFlightInput()
	{
		const GL_SOLAR::FlightPlan impact = makePlan(GL_SOLAR::EjectionOutcome::Impact);
		const std::int64_t emit = impact.emitTick;
		const std::int64_t end = impact.endTick();
		const std::uint64_t key = GL_SOLAR::flightPlanKey(impact);

		// Exact path: u = time.tick, worldTime ignored.
		{
			GL_FRAME::FrameTime time{};
			time.tick = emit + 10;
			time.worldTime = 123.456;
			time.reset = true;
			const GL_FRAME::FlightInput input = GL_SOLAR::makeFlightInput(impact, time, 0.0, 0, false);
			CHECK(input.hasPlan);
			CHECK(input.planKey == key);
			CHECK(input.emitTick == emit);
			CHECK(input.durationTicks == impact.durationTicks);
			CHECK(input.residueTicks == impact.residueTicks);
			CHECK(input.bodyPresentAtTick);
			CHECK(input.anchorValid);
			const GL_SOLAR::FlightAnchor anchor = GL_SOLAR::anchorAtTick(impact, static_cast<double>(emit + 10));
			CHECK(near(input.position[0], anchor.position.x, 1e-12));
			CHECK(near(input.position[1], anchor.position.y, 1e-12));
			CHECK(near(input.position[2], anchor.position.z, 1e-12));
			CHECK(near(input.arcLength, anchor.arcLength, 1e-12));
			CHECK(input.emitScale == anchor.emitScale);
			CHECK(input.radianceScale == anchor.radianceScale);
			CHECK(input.segmentId == 1u);
			const GL_FRAME::Sample sample = GL_FRAME::sampleFlight(input, time);
			CHECK(sample.valid);
			CHECK(sample.reset);
			CHECK(sample.planKey == key);
			CHECK(near(sample.position[0], anchor.position.x, 1e-12));
			CHECK(near(sample.position[1], anchor.position.y, 1e-12));
			CHECK(near(sample.position[2], anchor.position.z, 1e-12));
			CHECK(near(sample.arcLength, anchor.arcLength, 1e-12));
			CHECK(sample.emitScale == anchor.emitScale);
			CHECK(sample.radianceScale == anchor.radianceScale);
			CHECK(sample.segmentId == 1u);
		}
		// Smooth path: u = originTick + (worldTime - originSeconds) * 60, so the
		// same tick samples a different u and a different position.
		{
			const std::int64_t tick = emit + 100;
			GL_FRAME::FrameTime time{};
			time.tick = tick;
			time.worldTime = 10.0 + (static_cast<double>(tick) + 0.25 - 600.0) / 60.0;
			time.reset = false;
			const GL_FRAME::FlightInput exact = GL_SOLAR::makeFlightInput(impact, time, 10.0, 600, false);
			const GL_FRAME::FlightInput smooth = GL_SOLAR::makeFlightInput(impact, time, 10.0, 600, true);
			CHECK(smooth.hasPlan && smooth.anchorValid && smooth.bodyPresentAtTick);
			const GL_SOLAR::FlightAnchor anchor = GL_SOLAR::anchorAtTick(impact, static_cast<double>(tick) + 0.25);
			CHECK(near(smooth.position[0], anchor.position.x, 1e-9));
			CHECK(near(smooth.position[1], anchor.position.y, 1e-9));
			CHECK(near(smooth.position[2], anchor.position.z, 1e-9));
			CHECK(near(smooth.arcLength, anchor.arcLength, 1e-9));
			CHECK(smooth.emitScale == anchor.emitScale);
			CHECK(smooth.radianceScale == anchor.radianceScale);
			CHECK(!near(smooth.position[0], exact.position[0], 1e-9)
				|| !near(smooth.position[1], exact.position[1], 1e-9)
				|| !near(smooth.position[2], exact.position[2], 1e-9));
			CHECK(smooth.arcLength > exact.arcLength);
			const GL_FRAME::Sample sample = GL_FRAME::sampleFlight(smooth, time);
			CHECK(sample.valid);
			CHECK(!sample.reset);
			CHECK(sample.planKey == key);
			CHECK(near(sample.position[0], anchor.position.x, 1e-9));
		}
		// Same Tick, different u: 0.25 / 0.5 / 0.75 all give different positions.
		{
			const std::int64_t tick = emit + 100;
			GL_VFX::Vec3 previous{};
			for (double fraction : { 0.25, 0.5, 0.75 })
			{
				GL_FRAME::FrameTime time{};
				time.tick = tick;
				time.worldTime = (static_cast<double>(tick) + fraction) / 60.0;
				const GL_FRAME::FlightInput input = GL_SOLAR::makeFlightInput(impact, time, 0.0, 0, true);
				CHECK(input.anchorValid);
				CHECK(input.bodyPresentAtTick);
				const GL_VFX::Vec3 position(input.position[0], input.position[1], input.position[2]);
				if (fraction > 0.25)
				{
					CHECK(!nearVec(position, previous, 1e-9));
				}
				previous = position;
			}
		}
		// Body presence is authoritative from time.tick: at endTick the body is
		// gone even though the anchor is valid (endpoint sample exists).
		{
			GL_FRAME::FrameTime time{};
			time.tick = end;
			time.worldTime = static_cast<double>(end) / 60.0;
			const GL_FRAME::FlightInput input = GL_SOLAR::makeFlightInput(impact, time, 0.0, 0, false);
			CHECK(input.anchorValid);
			CHECK(!input.bodyPresentAtTick);
			const GL_FRAME::Sample sample = GL_FRAME::sampleFlight(input, time);
			CHECK(!sample.valid);
			CHECK(sample.planKey == key);
			CHECK(sample.segmentId == 1u);
			// The endpoint anchor is still the flight's own end (no next-plan point).
			const GL_SOLAR::FlightAnchor anchor = GL_SOLAR::anchorAtTick(impact, static_cast<double>(end));
			CHECK(near(input.position[0], anchor.position.x, 1e-12));
			CHECK(near(input.position[1], anchor.position.y, 1e-12));
			CHECK(near(input.position[2], anchor.position.z, 1e-12));
		}
		// Last body tick is valid.
		{
			GL_FRAME::FrameTime time{};
			time.tick = end - 1;
			time.worldTime = static_cast<double>(end - 1) / 60.0;
			const GL_FRAME::FlightInput input = GL_SOLAR::makeFlightInput(impact, time, 0.0, 0, false);
			CHECK(input.bodyPresentAtTick);
			CHECK(GL_FRAME::sampleFlight(input, time).valid);
		}
		// Before emit and after end: invalid.
		for (std::int64_t tick : { emit - 1, end + 1 })
		{
			GL_FRAME::FrameTime time{};
			time.tick = tick;
			time.worldTime = static_cast<double>(tick) / 60.0;
			const GL_FRAME::FlightInput input = GL_SOLAR::makeFlightInput(impact, time, 0.0, 0, false);
			CHECK(!input.bodyPresentAtTick);
			CHECK(!GL_FRAME::sampleFlight(input, time).valid);
		}
		// sampleFlight validity matrix.
		{
			GL_FRAME::FrameTime time{};
			time.tick = emit + 5;
			time.worldTime = static_cast<double>(emit + 5) / 60.0;
			const GL_FRAME::FlightInput base = GL_SOLAR::makeFlightInput(impact, time, 0.0, 0, false);
			CHECK(GL_FRAME::sampleFlight(base, time).valid);
			{
				GL_FRAME::FlightInput in = base;
				in.hasPlan = false;
				CHECK(!GL_FRAME::sampleFlight(in, time).valid);
			}
			{
				GL_FRAME::FlightInput in = base;
				in.anchorValid = false;
				CHECK(!GL_FRAME::sampleFlight(in, time).valid);
			}
			{
				GL_FRAME::FlightInput in = base;
				in.bodyPresentAtTick = false;
				CHECK(!GL_FRAME::sampleFlight(in, time).valid);
			}
			{
				GL_FRAME::FlightInput in = base;
				in.position[1] = std::numeric_limits<double>::quiet_NaN();
				CHECK(!GL_FRAME::sampleFlight(in, time).valid);
			}
			{
				GL_FRAME::FlightInput in = base;
				in.position[2] = std::numeric_limits<double>::infinity();
				CHECK(!GL_FRAME::sampleFlight(in, time).valid);
			}
			{
				GL_FRAME::FrameTime early = time;
				early.tick = emit - 1;
				CHECK(!GL_FRAME::sampleFlight(base, early).valid);
			}
			{
				GL_FRAME::FrameTime late = time;
				late.tick = end + 1;
				CHECK(!GL_FRAME::sampleFlight(base, late).valid);
			}
			{
				// At the end tick the body is no longer present (bodyPresent is
				// false at age == durationTicks); the input carries that flag.
				GL_FRAME::FrameTime atEnd = time;
				atEnd.tick = end;
				GL_FRAME::FlightInput endInput = base;
				endInput.bodyPresentAtTick = false;
				CHECK(!GL_FRAME::sampleFlight(endInput, atEnd).valid);
			}
			{
				GL_FRAME::FrameTime resetTime = time;
				resetTime.reset = true;
				const GL_FRAME::Sample s = GL_FRAME::sampleFlight(base, resetTime);
				CHECK(s.valid && s.reset);
			}
			// Invalid samples still carry the plan key and anchor payload.
			{
				GL_FRAME::FlightInput in = base;
				in.hasPlan = false;
				const GL_FRAME::Sample s = GL_FRAME::sampleFlight(in, time);
				CHECK(s.planKey == base.planKey);
				CHECK(s.position[0] == base.position[0]);
				CHECK(s.segmentId == base.segmentId);
			}
		}
		// Smooth with a negative worldTime: u clamps to 0 -> start position.
		{
			GL_FRAME::FrameTime time{};
			time.tick = emit;
			time.worldTime = -1.0;
			const GL_FRAME::FlightInput input = GL_SOLAR::makeFlightInput(impact, time, 0.0, 0, true);
			CHECK(near(input.position[0], impact.startPosition.x, 1e-12));
			CHECK(near(input.position[1], impact.startPosition.y, 1e-12));
			CHECK(near(input.position[2], impact.startPosition.z, 1e-12));
			CHECK(input.arcLength == 0.0);
			CHECK(input.anchorValid);
			CHECK(input.bodyPresentAtTick);
		}
		// Escape plan: smooth anchor at the last body tick still carries the
		// fading emission and radiance from the continuous formula.
		{
			const GL_SOLAR::FlightPlan escape = makePlan(GL_SOLAR::EjectionOutcome::Escape);
			GL_FRAME::FrameTime time{};
			time.tick = escape.endTick() - 1;
			time.worldTime = (static_cast<double>(escape.endTick()) - 1.0 + 0.5) / 60.0;
			const GL_FRAME::FlightInput input = GL_SOLAR::makeFlightInput(escape, time, 0.0, 0, true);
			CHECK(input.anchorValid && input.bodyPresentAtTick);
			CHECK(input.emitScale > 0.0f && input.emitScale < 1.0f);
			CHECK(input.radianceScale > 0.0f && input.radianceScale < 1.0f);
			CHECK(GL_FRAME::sampleFlight(input, time).valid);
		}
	}
}

int main()
{
	testClockVectors();
	testClockBoundaries();
	testClockPauseResume();
	testCommitClockState();
	testClockVerification();
	testTick();
	testFixedStep();
	testSolarAnchors();
	testSolarPlanKey();
	testSolarFlightInput();
	if (gFailures != 0)
	{
		std::printf("FrameTime tests FAILED (%d of %d checks failed)\n", gFailures, gChecks);
		return 1;
	}
	std::printf("FrameTime tests passed (%d checks)\n", gChecks);
	return 0;
}
