#pragma once

// Multithreaded render phase 1 — M2 solar presentation anchors (07 C02,
// 10-time-and-solar §10.2 "smooth path").
//
// Pure CPU: no GL, no scene document, no EffectWorld history. A FlightPlan is
// sampled at a continuous relative tick u = originTick + (worldTime -
// originSeconds) * 60. Integer u reproduces SolarFlight exactly; fractional u
// evaluates the same analytic trajectory inside one tick and never borrows a
// point from the next plan.

#include <cstdint>

#include "engine/frame/FrameTime.h"
#include "scene/solar/SolarEjectionSource.h"

namespace GL_SOLAR
{
	struct FlightAnchor
	{
		bool valid{ false };
		double u{ 0.0 };
		GL_VFX::Vec3 position{};
		double arcLength{ 0.0 };
		float emitScale{ 1.0f };
		float radianceScale{ 1.0f };
		std::uint32_t segmentId{ 1 };
	};

	// Continuous relative tick (10 §10.2): originTick + (worldTime -
	// originSeconds) * 60, clamped at zero. This is the unrounded value that
	// FrameTime's integer tick rounds to nearest; negative or non-finite time
	// clamps to 0.
	double continuousTick(double worldTime, double originSeconds, std::int64_t originTick);

	// Continuous anchor at |u| (absolute relative tick, not age). The age is
	// clamped to [0, durationTicks] so the start and end states are the plan's
	// own; u outside the plan never samples a neighbouring plan.
	FlightAnchor anchorAtTick(const FlightPlan& plan, double u);

	// Stable FNV-1a 64 key over emitTick, periodIndex, seed, durationTicks and
	// outcome (little-endian bytes). Used to detect a changed flight plan.
	std::uint64_t flightPlanKey(const FlightPlan& plan);

	// Fills the generic FrameTime flight input: u from the continuous tick
	// (smooth) or the integer tick (exact), body presence from time.tick.
	GL_FRAME::FlightInput makeFlightInput(const FlightPlan& plan, const GL_FRAME::FrameTime& time,
		double originSeconds, std::int64_t originTick, bool smooth);
}
