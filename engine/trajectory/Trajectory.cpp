#include "engine/trajectory/Trajectory.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace GL_VFX
{
	namespace
	{
		Error invalidField(const char* stage, const char* field, std::string message)
		{
			return makeError(ErrorCode::InvalidField, stage, field, std::move(message));
		}

		Error nonMonotonic(const char* field, std::string message)
		{
			return makeError(ErrorCode::NonMonotonic, "history", field, std::move(message));
		}

		Error outOfRange(const char* field, std::string message)
		{
			return makeError(ErrorCode::OutOfRange, "history", field, std::move(message));
		}

		double distanceBetween(const Vec3& a, const Vec3& b)
		{
			return (b - a).length();
		}

		// Interpolates inside [a,b] (same segment, a.tick <= tick <= b.tick).
		Sample interpolateTime(const Sample& a, const Sample& b, Tick tick)
		{
			const double alpha = static_cast<double>(tick - a.tick) / static_cast<double>(b.tick - a.tick);
			Sample out{};
			out.tick = tick;
			out.worldPosition = lerp(a.worldPosition, b.worldPosition, alpha);
			out.velocity = lerp(a.velocity, b.velocity, alpha);
			out.arcLength = a.arcLength + (b.arcLength - a.arcLength) * alpha;
			out.segmentId = a.segmentId;
			return out;
		}

		// Interpolates inside [a,b] at an arc length strictly between a and b.
		Sample interpolateArc(const Sample& a, const Sample& b, double arcLength)
		{
			const double alpha = (arcLength - a.arcLength) / (b.arcLength - a.arcLength);
			Sample out{};
			out.tick = a.tick + static_cast<Tick>(std::llround(alpha * static_cast<double>(b.tick - a.tick)));
			out.worldPosition = lerp(a.worldPosition, b.worldPosition, alpha);
			out.velocity = lerp(a.velocity, b.velocity, alpha);
			out.arcLength = arcLength;
			out.segmentId = a.segmentId;
			return out;
		}
	}

	Result<void> TrailHistory::append(const Sample& sample, bool breakBefore)
	{
		if (!sample.finite())
		{
			return Result<void>::failure(invalidField("history", "sample", "sample contains a non-finite value (NaN or Inf)"));
		}
		if (sample.tick < 0)
		{
			return Result<void>::failure(invalidField("history", "tick", "tick must be non-negative"));
		}

		if (mSamples.empty())
		{
			Sample adopted = sample;
			adopted.segmentId = mNextSegmentId++;
			adopted.arcLength = 0.0;
			mSamples.push_back(adopted);
			return Result<void>::success();
		}

		const Sample& last = mSamples.back();
		if (sample.tick == last.tick)
		{
			// Same tick: an identical repeat is idempotent, anything else conflicts.
			if (sample.worldPosition == last.worldPosition && sample.velocity == last.velocity)
			{
				return Result<void>::success();
			}
			return Result<void>::failure(nonMonotonic("tick",
				"tick " + std::to_string(sample.tick) + " was already recorded with a different position or velocity"));
		}
		if (sample.tick < last.tick)
		{
			return Result<void>::failure(nonMonotonic("tick",
				"tick " + std::to_string(sample.tick) + " is earlier than the last recorded tick " + std::to_string(last.tick)));
		}

		Sample adopted = sample;
		if (breakBefore)
		{
			adopted.segmentId = mNextSegmentId++;
			adopted.arcLength = 0.0;
		}
		else
		{
			adopted.segmentId = last.segmentId;
			adopted.arcLength = last.arcLength + distanceBetween(last.worldPosition, adopted.worldPosition);
		}
		mSamples.push_back(adopted);

		// Fixed-capacity window: drop the oldest samples beyond capacity.
		if (mSamples.size() > kTrailCapacity)
		{
			mSamples.erase(mSamples.begin(), mSamples.begin() + static_cast<std::ptrdiff_t>(mSamples.size() - kTrailCapacity));
		}
		return Result<void>::success();
	}

	Result<Sample> TrailHistory::atTime(Tick tick) const
	{
		if (mSamples.empty())
		{
			return Result<Sample>::failure(outOfRange("tick", "trail history is empty"));
		}
		if (tick < mSamples.front().tick || tick > mSamples.back().tick)
		{
			return Result<Sample>::failure(outOfRange("tick",
				"tick " + std::to_string(tick) + " is outside the retained range ["
				+ std::to_string(mSamples.front().tick) + ", " + std::to_string(mSamples.back().tick) + "]"));
		}

		// Ticks in the retained window are strictly increasing.
		const auto it = std::lower_bound(mSamples.begin(), mSamples.end(), tick,
			[](const Sample& s, Tick t) { return s.tick < t; });
		if (it != mSamples.end() && it->tick == tick)
		{
			return Result<Sample>::success(*it);
		}
		if (it == mSamples.begin() || it == mSamples.end())
		{
			return Result<Sample>::failure(outOfRange("tick", "tick " + std::to_string(tick) + " has no bracketing samples"));
		}
		const Sample& b = *it;
		const Sample& a = *(it - 1);
		if (a.segmentId != b.segmentId)
		{
			// A break gap is never bridged by interpolation.
			return Result<Sample>::failure(outOfRange("tick",
				"tick " + std::to_string(tick) + " falls in a break between segments "
				+ std::to_string(a.segmentId) + " and " + std::to_string(b.segmentId)));
		}
		return Result<Sample>::success(interpolateTime(a, b, tick));
	}

	Result<Sample> TrailHistory::atDistance(std::uint32_t segmentId, double arcLength) const
	{
		if (!std::isfinite(arcLength))
		{
			return Result<Sample>::failure(invalidField("history", "arcLength", "arc length must be finite"));
		}

		// Locate the contiguous run of samples that belongs to segmentId.
		std::size_t begin = mSamples.size();
		std::size_t end = 0;
		for (std::size_t i = 0; i < mSamples.size(); ++i)
		{
			if (mSamples[i].segmentId == segmentId)
			{
				if (begin == mSamples.size()) { begin = i; }
				end = i;
			}
			else if (begin != mSamples.size())
			{
				break;
			}
		}
		if (begin == mSamples.size())
		{
			return Result<Sample>::failure(outOfRange("segmentId", "segment " + std::to_string(segmentId) + " is not in the retained window"));
		}
		if (arcLength < 0.0 || arcLength > mSamples[end].arcLength)
		{
			return Result<Sample>::failure(outOfRange("arcLength",
				"arc length " + std::to_string(arcLength) + " is outside [0, " + std::to_string(mSamples[end].arcLength) + "]"));
		}

		// Latest sample whose arc length is <= the query (ties -> latest point,
		// which also covers stationary plateaus sharing an arc length).
		std::size_t j = begin;
		for (std::size_t i = begin; i <= end; ++i)
		{
			if (mSamples[i].arcLength <= arcLength)
			{
				j = i;
			}
			else
			{
				break;
			}
		}
		const Sample& a = mSamples[j];
		if (j == end || a.arcLength == arcLength)
		{
			return Result<Sample>::success(a);
		}
		const Sample& b = mSamples[j + 1];
		if (!(b.arcLength > a.arcLength))
		{
			// Shared arc length followed by nothing longer (defensive): latest point.
			return Result<Sample>::success(a);
		}
		return Result<Sample>::success(interpolateArc(a, b, arcLength));
	}

	void TrailHistory::expireBefore(Tick firstTick)
	{
		// Keep the latest single predecessor older than firstTick.
		while (mSamples.size() > 1 && mSamples[1].tick < firstTick)
		{
			mSamples.erase(mSamples.begin());
		}
	}

	void TrailHistory::clear()
	{
		mSamples.clear();
		mNextSegmentId = 1;
	}

	std::size_t TrailHistory::intervalCount() const
	{
		std::size_t count = 0;
		for (std::size_t i = 0; i + 1 < mSamples.size(); ++i)
		{
			if (mSamples[i].segmentId == mSamples[i + 1].segmentId)
			{
				++count;
			}
		}
		return count;
	}

	const Sample* TrailHistory::predecessor(Tick queryTick) const
	{
		const Sample* result = nullptr;
		for (const Sample& s : mSamples)
		{
			if (s.tick <= queryTick)
			{
				result = &s;
			}
			else
			{
				break;
			}
		}
		return result;
	}
}
