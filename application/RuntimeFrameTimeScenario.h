#pragma once

// Multithreaded render phase 1 — M2 T06 meteor presentation scenario.
//
// The T06 run drives the solar scene with a fixed ejection plan (forced impact
// or escape) under exact or smooth sampling. RuntimeSolarSystemVerification
// records one row per rendered frame; this module owns the evidence CSV
// (out/time-meteor.csv), the T06 subchecks and the FrameCheck line. It never
// advances the simulation and never touches GL.

#include <cstdint>
#include <string>
#include <vector>

#include "RuntimeFramePipelineVerification.h"

namespace GL_RUNTIME
{
	struct FrameTimeScenarioFrame
	{
		unsigned int frameId{ 0 };
		std::string phase; // focus | follow | end | f5 | preview | idle
		int view{ 0 };
		int focusIndex{ -1 };
		std::int64_t tick{ 0 };
		double u{ 0.0 };
		double worldTime{ 0.0 };
		std::uint64_t planKey{ 0 };
		bool anchorValid{ false };
		double anchor[3]{ 0.0, 0.0, 0.0 };
		double body[3]{ 0.0, 0.0, 0.0 };
		double target[3]{ 0.0, 0.0, 0.0 };
		bool projected{ false };
		double anchorPx[2]{ 0.0, 0.0 };
		double bodyPx[2]{ 0.0, 0.0 };
		double targetPx[2]{ 0.0, 0.0 };
		bool coreActive{ false };
		int centerlinePoints{ 0 };
		int eventCount{ 0 };
		std::uint64_t eventHash{ 0 };
		int listExitCount{ 0 };
		bool reset{ false };

		// Extra in-memory fields used by the subchecks (not in the CSV).
		bool bodyPresent{ false };
		bool effectLive{ false };
		std::int64_t emitTick{ 0 };
		std::int64_t durationTicks{ 0 };
		std::int64_t endTick{ 0 };
		std::int64_t retireTick{ 0 };
		std::int64_t currentTick{ 0 };
		int outcome{ 0 }; // 0 = impact, 1 = escape
		bool meteorActive{ false };
		bool snapshotValid{ false };
		int ribbonVertices{ 0 };
		int sprites{ 0 };
		std::int64_t centerlineMaxTick{ 0 };
		float emitScale{ 1.0f };
		float radianceScale{ 1.0f };
		bool paused{ false };
		bool clamped{ false };
		std::int64_t rawElapsedNs{ 0 };
		double gameDt{ 0.0 };
		bool previewActive{ false };
	};

	class RuntimeFrameTimeScenario
	{
	public:
		static void begin(const FrameVerificationRequest& request);
		static bool active();
		static void recordFrame(const FrameTimeScenarioFrame& frame);
		// Prints the T06 FrameSubcheck / FrameCheck lines, writes the CSV and
		// reports the result to RuntimeFramePipelineVerification. Idempotent.
		static bool finish();
	};
}
