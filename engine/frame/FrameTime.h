#pragma once

// Multithreaded render phase 1 — M2 time derivation (07 C02).
//
// Pure CPU: no GL, no scene, no solar types. The runtime clock consumes
// ClockInput and commits the returned FrameTime exactly once; deriveTime has
// no side effects. See docs/multithread-render/docs/10-time-and-solar.md.

#include <cstdint>

namespace GL_FRAME
{
	using Id = std::uint64_t;
	using Ns = std::int64_t;

	// One accepted frame's clock inputs. |nowNs| is a monotonic sample taken
	// when the frame is accepted (including queue wait). |originSeconds| and
	// |originTick| are the VFX clock origin (VfxSolarHost::tickAt) so the
	// derived tick matches the existing integer-tick convention.
	struct ClockInput
	{
		bool hasSample{ false };
		Ns nowNs{ 0 };
		bool paused{ false };
		double timeScale{ 1.0 };
		bool smoothSampling{ false };
		bool hasVerificationFrame{ false };
		std::int64_t verificationFrame{ 0 };
		double verificationStepSeconds{ 1.0 / 60.0 };
		double maxDeltaSeconds{ 0.25 };
		double fallbackDeltaSeconds{ 1.0 / 60.0 };
		double originSeconds{ 0.0 };
		std::int64_t originTick{ 0 };
		bool resetOrigin{ false };
	};

	// Committed clock state from the previous accepted frame. GT commits the
	// new state once after accepting the derived time.
	struct ClockState
	{
		bool hasPrevious{ false };
		Ns previousSampleNs{ 0 };
		double worldTime{ 0.0 };
		bool paused{ false };
	};

	struct FrameTime
	{
		Ns sampledAt{ 0 };
		Ns rawElapsed{ 0 };
		double gameDt{ 0.0 };
		double worldTime{ 0.0 };
		double sampleTime{ 0.0 };
		std::int64_t tick{ 0 };
		bool paused{ false };
		bool clamped{ false };
		bool reset{ false };
		bool anomaly{ false };
	};

	FrameTime deriveTime(const ClockInput& input, const ClockState& previous);
	ClockState commitClockState(const ClockInput& input, const ClockState& previous, const FrameTime& time);

	// Fixed-step interpolation fixture (T05). Accumulates real elapsed time,
	// advances at most |maxSteps| fixed steps per query, and reports the
	// interpolation alpha between the previous and current fixed states.
	struct FixedStepConfig
	{
		double fixedStepSeconds{ 0.02 };
		int maxSteps{ 8 };
	};

	struct FixedStepState
	{
		bool started{ false };
		std::int64_t completedSteps{ 0 };
		double accumulator{ 0.0 };
	};

	struct FixedStepResult
	{
		bool needsResync{ false };
		std::int64_t steps{ 0 };
		double remainder{ 0.0 };
		double alpha{ 0.0 };
		double previousTime{ 0.0 };
		double currentTime{ 0.0 };
		double sampleTime{ 0.0 };
	};

	FixedStepResult advanceFixedStep(const FixedStepConfig& config, FixedStepState& state, double elapsedSeconds);

	// C02 sampleFlight: generic presentation sample. The solar layer fills the
	// continuous anchor (SolarPresentation); this layer only applies the
	// authoritative tick validity and reset semantics.
	struct FlightInput
	{
		bool hasPlan{ false };
		std::uint64_t planKey{ 0 };
		std::int64_t emitTick{ 0 };
		std::int64_t durationTicks{ 0 };
		std::int64_t residueTicks{ 0 };
		bool bodyPresentAtTick{ false };
		bool anchorValid{ false };
		double position[3]{ 0.0, 0.0, 0.0 };
		double arcLength{ 0.0 };
		float emitScale{ 1.0f };
		float radianceScale{ 1.0f };
		std::uint32_t segmentId{ 1 };
	};

	struct Sample
	{
		bool valid{ false };
		std::uint64_t planKey{ 0 };
		double position[3]{ 0.0, 0.0, 0.0 };
		double arcLength{ 0.0 };
		float emitScale{ 1.0f };
		float radianceScale{ 1.0f };
		std::uint32_t segmentId{ 1 };
		bool reset{ false };
	};

	Sample sampleFlight(const FlightInput& input, const FrameTime& time);
}
