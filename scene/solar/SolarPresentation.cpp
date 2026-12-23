// Multithreaded render phase 1 — M2 solar presentation anchors.
//
// The integer-tick path must stay byte-for-byte identical to SolarFlight; the
// continuous path only interpolates inside one tick of the same analytic
// trajectory (10-time-and-solar §10.2). Nothing here touches GL or history.

#include "scene/solar/SolarPresentation.h"

#include <algorithm>
#include <cmath>

namespace GL_SOLAR
{
	namespace
	{
		constexpr double kPi = 3.14159265358979323846;
		constexpr double kTwoPi = 2.0 * kPi;
		constexpr double kTicksPerSecond = 60.0;
		constexpr int kImpactFadeTicks = 18;
		constexpr int kEscapeFadeTicks = 90;

		double clamp01(double value)
		{
			if (!(value > 0.0))
			{
				return 0.0;
			}
			return value < 1.0 ? value : 1.0;
		}

		double smoothStep(double t)
		{
			t = clamp01(t);
			return t * t * (3.0 - 2.0 * t);
		}

		GL_VFX::Vec3 endpointPosition(const FlightPlan& plan)
		{
			const double theta = plan.theta0 + kTwoPi * plan.orbitCount;
			return plan.sunCenter + GL_VFX::Vec3(plan.rEnd * std::cos(theta), 0.0, plan.rEnd * std::sin(theta));
		}

		// Same fade constants and smoothStep as SolarFlight::emitScaleAt, with a
		// continuous age instead of an integer tick.
		float emitScaleAtAge(const FlightPlan& plan, double age)
		{
			if (age < 0.0)
			{
				return 1.0f;
			}
			if (age >= static_cast<double>(plan.durationTicks))
			{
				return 0.0f;
			}
			if (plan.outcome == EjectionOutcome::Escape && kEscapeFadeTicks > 0)
			{
				const double fadeStart = static_cast<double>(plan.durationTicks - kEscapeFadeTicks);
				if (age >= fadeStart)
				{
					const double t = (age - fadeStart) / static_cast<double>(kEscapeFadeTicks);
					return static_cast<float>(1.0 - smoothStep(t));
				}
			}
			return 1.0f;
		}

		// Same fade constants and smoothStep as SolarFlight::radianceScaleAt.
		float radianceScaleAtAge(const FlightPlan& plan, double age)
		{
			if (age < 0.0)
			{
				return 1.0f;
			}
			const double end = static_cast<double>(plan.durationTicks);
			if (plan.outcome == EjectionOutcome::Impact)
			{
				const double fadeStart = end - static_cast<double>(kImpactFadeTicks);
				if (age <= fadeStart)
				{
					return 1.0f;
				}
				const double t = (age - fadeStart) / static_cast<double>(kImpactFadeTicks);
				return static_cast<float>(1.0 + smoothStep(t));
			}
			const double fadeStart = end - static_cast<double>(kEscapeFadeTicks);
			if (age <= fadeStart)
			{
				return 1.0f;
			}
			const double t = (age - fadeStart) / static_cast<double>(kEscapeFadeTicks);
			return static_cast<float>(1.0 - smoothStep(t));
		}
	}

	double continuousTick(double worldTime, double originSeconds, std::int64_t originTick)
	{
		const double delta = worldTime - originSeconds;
		if (!std::isfinite(delta))
		{
			return 0.0;
		}
		const double u = static_cast<double>(originTick) + delta * kTicksPerSecond;
		if (!(u > 0.0))
		{
			return 0.0;
		}
		return u;
	}

	FlightAnchor anchorAtTick(const FlightPlan& plan, double u)
	{
		FlightAnchor anchor{};
		anchor.u = u;
		anchor.segmentId = 1u;

		const double duration = static_cast<double>(std::max(1, plan.durationTicks));
		double age = u - static_cast<double>(plan.emitTick);
		if (!(age > 0.0))
		{
			age = 0.0;
		}
		if (age > duration)
		{
			age = duration;
		}

		const SolarFlight flight(plan);
		auto positionAt = [&plan, &flight, duration](double a) -> GL_VFX::Vec3
		{
			if (a <= 0.0)
			{
				return plan.startPosition;
			}
			if (a >= duration)
			{
				const double theta = plan.theta0 + kTwoPi * plan.orbitCount;
				return plan.sunCenter + GL_VFX::Vec3(plan.rEnd * std::cos(theta), 0.0, plan.rEnd * std::sin(theta));
			}
			return plan.sunCenter + flight.relativePosition(a);
		};

		anchor.position = positionAt(age);
		anchor.valid = anchor.position.finite();

		// Continuous arc length: chord sum of the sampled polyline. At integer
		// age this is exactly SolarFlight::sampleAt(tick).arcLength; a
		// fractional age adds the chord from floor(age) to age.
		const int whole = static_cast<int>(std::floor(age));
		double arcLength = 0.0;
		GL_VFX::Vec3 cursor = plan.startPosition;
		for (int a = 1; a <= whole; ++a)
		{
			const GL_VFX::Vec3 next = positionAt(static_cast<double>(a));
			arcLength += (next - cursor).length();
			cursor = next;
		}
		if (age > static_cast<double>(whole))
		{
			const GL_VFX::Vec3 next = positionAt(age);
			arcLength += (next - cursor).length();
		}
		anchor.arcLength = arcLength;

		anchor.emitScale = emitScaleAtAge(plan, age);
		anchor.radianceScale = radianceScaleAtAge(plan, age);
		return anchor;
	}

	std::uint64_t flightPlanKey(const FlightPlan& plan)
	{
		std::uint64_t hash = 14695981039346656037ULL;
		auto feedByte = [&hash](std::uint8_t byte)
		{
			hash ^= static_cast<std::uint64_t>(byte);
			hash *= 1099511628211ULL;
		};
		auto feedU64 = [&feedByte](std::uint64_t value)
		{
			for (int i = 0; i < 8; ++i)
			{
				feedByte(static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFu));
			}
		};
		auto feedU32 = [&feedByte](std::uint32_t value)
		{
			for (int i = 0; i < 4; ++i)
			{
				feedByte(static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFu));
			}
		};
		feedU64(static_cast<std::uint64_t>(plan.emitTick));
		feedU64(plan.periodIndex);
		feedU32(plan.seed);
		feedU32(static_cast<std::uint32_t>(plan.durationTicks));
		feedU32(static_cast<std::uint32_t>(plan.outcome));
		return hash;
	}

	GL_FRAME::FlightInput makeFlightInput(const FlightPlan& plan, const GL_FRAME::FrameTime& time,
		double originSeconds, std::int64_t originTick, bool smooth)
	{
		GL_FRAME::FlightInput input{};
		input.hasPlan = true;
		input.planKey = flightPlanKey(plan);
		input.emitTick = plan.emitTick;
		input.durationTicks = plan.durationTicks;
		input.residueTicks = plan.residueTicks;
		const double u = smooth
			? continuousTick(time.worldTime, originSeconds, originTick)
			: static_cast<double>(time.tick);
		const FlightAnchor anchor = anchorAtTick(plan, u);
		input.anchorValid = anchor.valid;
		input.position[0] = anchor.position.x;
		input.position[1] = anchor.position.y;
		input.position[2] = anchor.position.z;
		input.arcLength = anchor.arcLength;
		input.emitScale = anchor.emitScale;
		input.radianceScale = anchor.radianceScale;
		input.segmentId = anchor.segmentId;
		input.bodyPresentAtTick = SolarFlight(plan).bodyPresent(time.tick);
		return input;
	}
}
