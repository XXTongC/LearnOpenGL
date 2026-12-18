#pragma once

// VFX effect system — world-space trajectory samples and bounded trail history
// (task book 07 C1, 01 R01, verification V01).
//
// "The scene provides motion, the effect consumes history." A trajectory
// source is either an analytic function of the simulation tick or a recorded
// TrailHistory. The generic layer only sees world-space samples with a tick,
// position, velocity (world units per second), cumulative arc length and
// segment id; it knows nothing about planets or angles.
//
// History rules (07 C1):
//   * the first sample opens segment 1 at arc length 0; a breakBefore sample
//     opens the next segment at arc length 0;
//   * arc length is accumulated independently from Euclidean distance between
//     adopted samples (incoming Sample::arcLength is ignored on append);
//   * same tick + fully identical sample is idempotent; a conflicting repeat
//     or a backwards tick returns NonMonotonic and leaves history untouched;
//   * non-finite input returns InvalidField and leaves history untouched;
//   * the retained window holds at most kTrailCapacity (62) samples;
//     expireBefore(firstTick) removes older samples but keeps the single
//     latest predecessor older than firstTick for boundary interpolation;
//   * queries never extrapolate: ticks / arc lengths outside the retained
//     data return OutOfRange; a gap created by a break is not interpolated;
//   * adjacent stationary samples share an arc length; atDistance() then
//     returns the latest sample with that arc length.

#include <cstddef>
#include <cstdint>
#include <vector>

#include "engine/vfx/VfxTypes.h"
#include "engine/vfx/VfxVec3.h"

namespace GL_VFX
{
	inline constexpr std::size_t kTrailCapacity = 62;

	struct Sample
	{
		Tick tick{ 0 };
		Vec3 worldPosition{};
		Vec3 velocity{};        // world units per second
		double arcLength{ 0.0 }; // cumulative, non-decreasing within a segment
		std::uint32_t segmentId{ 0 };

		bool finite() const
		{
			return std::isfinite(arcLength) && worldPosition.finite() && velocity.finite();
		}
		bool sameAs(const Sample& o) const
		{
			return tick == o.tick && worldPosition == o.worldPosition && velocity == o.velocity
				&& arcLength == o.arcLength && segmentId == o.segmentId;
		}
	};

	// Analytic or recorded trajectory provider: evaluates the source at an
	// absolute simulation tick. A source without cumulative arc length may
	// report 0; TrailHistory accumulates its own arc length on append.
	struct TrajectorySource
	{
		virtual Result<Sample> sampleAt(Tick tick) const = 0;
		virtual ~TrajectorySource() = default;
	};

	class TrailHistory
	{
	public:
		TrailHistory() = default;

		// Adopts one sample. The segment id and arc length are assigned by the
		// history: the first sample and any breakBefore sample open a new
		// segment with arcLength 0; later samples in the same segment add the
		// Euclidean distance to the previous adopted sample.
		Result<void> append(const Sample& sample, bool breakBefore);

		// Samples the trail at an absolute tick. Returns the exact sample when
		// one exists; otherwise interpolates inside the interval between two
		// adjacent samples of the same segment. Outside the retained range, or
		// inside a gap left by a break, returns OutOfRange.
		Result<Sample> atTime(Tick tick) const;

		// Samples the trail at an arc length within one segment. Interpolates
		// over the arc-length parameter; at shared arc lengths of stationary
		// neighbours returns the latest sample.
		Result<Sample> atDistance(std::uint32_t segmentId, double arcLength) const;

		// Drops samples older than firstTick but keeps the latest single
		// predecessor (tick < firstTick) for boundary interpolation.
		void expireBefore(Tick firstTick);
		void clear();

		// Read-only view for snapshot builders; never mutates the history.
		const std::vector<Sample>& samples() const { return mSamples; }
		std::size_t size() const { return mSamples.size(); }
		std::size_t capacity() const { return kTrailCapacity; }
		bool empty() const { return mSamples.empty(); }

		// Number of intervals connectable inside segments (0 when a segment
		// holds a single valid position): the ribbon builds no triangle then.
		std::size_t intervalCount() const;

		// Latest retained sample with tick <= queryTick (nullptr if none). Used
		// for boundary / emission-position lookups without interpolation.
		const Sample* predecessor(Tick queryTick) const;

	private:
		std::vector<Sample> mSamples;
		std::uint32_t mNextSegmentId{ 1 };
	};
}
