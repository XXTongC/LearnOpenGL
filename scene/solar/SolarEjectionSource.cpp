// VFX effect system — solar ejection plan, finite trajectory and independent
// body (task book 10, 07 C4).

#include "scene/solar/SolarEjectionSource.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <random>

namespace GL_SOLAR
{
	namespace
	{
		constexpr double kPi = 3.14159265358979323846;
		constexpr double kTwoPi = 2.0 * kPi;

		// 10 §2 random protocol v1 constants.
		constexpr std::uint32_t kJitterPeriod = 120u;
		constexpr int kMinDurationTicks = 720;
		constexpr int kDurationSpanTicks = 121; // D in 720..840
		constexpr double kOffPlaneFraction = 0.025;
		constexpr double kBodyRadiusFactor = 1.8;
		constexpr double kEscapeOuterFactor = 1.5;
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

		double nextUnit(std::mt19937& engine)
		{
			return static_cast<double>(engine()) / 4294967296.0;
		}
	}

	std::uint32_t ejectionPeriodSeed(std::uint32_t ejectSeed, std::uint64_t periodIndex)
	{
		const std::uint32_t low = static_cast<std::uint32_t>(periodIndex & 0xFFFFFFFFu);
		const std::uint32_t high = static_cast<std::uint32_t>((periodIndex >> 32) & 0xFFFFFFFFu);
		// All integer arithmetic wraps modulo 2^32.
		return ejectSeed
			^ static_cast<std::uint32_t>(low * 0x9E3779B9u)
			^ static_cast<std::uint32_t>(high * 0x85EBCA6Bu);
	}

	std::uint32_t ejectionParticleSeed(std::uint32_t ejectSeed, std::uint64_t periodIndex)
	{
		return ejectionPeriodSeed(ejectSeed, periodIndex) ^ 0xC2B2AE35u;
	}

	EjectionParameters ejectionParametersFromSettings(const EjectionParameters& settings)
	{
		EjectionParameters parameters = settings;
		if (parameters.version != 1)
		{
			parameters.version = 1;
		}
		if (parameters.intervalTicks < 1080)
		{
			parameters.intervalTicks = 1080;
		}
		if (parameters.residueTicks < 0)
		{
			parameters.residueTicks = 0;
		}
		return parameters;
	}

	// ---------------------------------------------------------------------
	// SolarFlight
	// ---------------------------------------------------------------------

	GL_VFX::Vec3 SolarFlight::relativePosition(double age) const
	{
		const FlightPlan& plan = mPlan;
		const double duration = static_cast<double>(std::max(1, plan.durationTicks));
		const double u = clamp01(age / duration);
		const double r = plan.r0 + (plan.rEnd - plan.r0) * (0.25 * u + 0.75 * u * u);
		const double theta = plan.theta0 + kTwoPi * plan.orbitCount * u;
		// The end point is forced to y = 0; at u = 1 the sine term is already
		// zero in exact arithmetic, the explicit branch avoids sin(pi) residue.
		double y = (u >= 1.0) ? 0.0 : (plan.y0 * (1.0 - u) + plan.offPlaneAmplitude * std::sin(kPi * u));
		// Keep the out-of-plane height compatible with the current radius and
		// the endpoint y = 0.
		if (std::fabs(y) > r)
		{
			y = (y < 0.0 ? -r : r);
		}
		const double radialSquared = r * r - y * y;
		const double rho = radialSquared > 0.0 ? std::sqrt(radialSquared) : 0.0;
		return GL_VFX::Vec3(rho * std::cos(theta), y, rho * std::sin(theta));
	}

	GL_VFX::Result<GL_VFX::Sample> SolarFlight::sampleAt(GL_VFX::Tick tick) const
	{
		const FlightPlan& plan = mPlan;
		const GL_VFX::Tick end = plan.endTick();
		if (tick < plan.emitTick || tick > end)
		{
			return GL_VFX::Result<GL_VFX::Sample>::failure(GL_VFX::makeError(GL_VFX::ErrorCode::OutOfRange,
				"flight", "tick", "tick is outside the flight interval [" + std::to_string(plan.emitTick)
				+ ", " + std::to_string(end) + "]"));
		}
		const GL_VFX::Tick age = tick - plan.emitTick;
		const GL_VFX::Tick age64 = age;
		auto positionAt = [this, &plan](GL_VFX::Tick a) -> GL_VFX::Vec3
		{
			if (a <= 0)
			{
				return plan.startPosition;
			}
			if (a >= plan.durationTicks)
			{
				// Forced endpoint: y = 0 at the target radius.
				const double theta = plan.theta0 + kTwoPi * plan.orbitCount;
				return plan.sunCenter + GL_VFX::Vec3(plan.rEnd * std::cos(theta), 0.0, plan.rEnd * std::sin(theta));
			}
			return plan.sunCenter + relativePosition(static_cast<double>(a));
		};

		GL_VFX::Vec3 position = positionAt(age64);
		GL_VFX::Vec3 velocity{};
		if (age64 <= 0)
		{
			// Start: one-sided forward difference (world units per second).
			const GL_VFX::Vec3 next = positionAt(1);
			velocity = (next - position) * 60.0;
		}
		else if (age64 >= plan.durationTicks)
		{
			const GL_VFX::Vec3 previous = positionAt(plan.durationTicks - 1);
			velocity = (position - previous) * 60.0;
		}
		else
		{
			const GL_VFX::Vec3 previous = positionAt(age64 - 1);
			const GL_VFX::Vec3 next = positionAt(age64 + 1);
			velocity = (next - previous) * 30.0; // 2 ticks = 2/60 s
		}
		if (age64 <= 0)
		{
			position = plan.startPosition;
		}

		// Cumulative arc length from emitTick to tick (chord lengths of the
		// sampled polyline, identical to what TrailHistory would accumulate).
		double arcLength = 0.0;
		GL_VFX::Vec3 cursor = plan.startPosition;
		for (GL_VFX::Tick a = 1; a <= age64; ++a)
		{
			const GL_VFX::Vec3 next = positionAt(a);
			const GL_VFX::Vec3 delta = next - cursor;
			arcLength += delta.length();
			cursor = next;
		}

		GL_VFX::Sample sample{};
		sample.tick = tick;
		sample.worldPosition = position;
		sample.velocity = velocity;
		sample.arcLength = arcLength;
		sample.segmentId = 1u;
		if (!sample.finite())
		{
			return GL_VFX::Result<GL_VFX::Sample>::failure(GL_VFX::makeError(GL_VFX::ErrorCode::InvalidField,
				"flight", "sample", "non-finite trajectory sample"));
		}
		return GL_VFX::Result<GL_VFX::Sample>::success(sample);
	}

	bool SolarFlight::bodyPresent(GL_VFX::Tick tick) const
	{
		const GL_VFX::Tick age = tick - mPlan.emitTick;
		return age >= 0 && age < static_cast<GL_VFX::Tick>(mPlan.durationTicks);
	}

	GL_VFX::Result<GL_VFX::Vec3> SolarFlight::bodyPosition(GL_VFX::Tick tick) const
	{
		const GL_VFX::Tick age = tick - mPlan.emitTick;
		if (age < 0 || age > static_cast<GL_VFX::Tick>(mPlan.durationTicks))
		{
			return GL_VFX::Result<GL_VFX::Vec3>::failure(GL_VFX::makeError(GL_VFX::ErrorCode::OutOfRange,
				"flight", "tick", "body position requested outside the flight interval"));
		}
		if (age <= 0)
		{
			return GL_VFX::Result<GL_VFX::Vec3>::success(mPlan.startPosition);
		}
		if (age >= mPlan.durationTicks)
		{
			const double theta = mPlan.theta0 + kTwoPi * mPlan.orbitCount;
			return GL_VFX::Result<GL_VFX::Vec3>::success(
				mPlan.sunCenter + GL_VFX::Vec3(mPlan.rEnd * std::cos(theta), 0.0, mPlan.rEnd * std::sin(theta)));
		}
		return GL_VFX::Result<GL_VFX::Vec3>::success(mPlan.sunCenter + relativePosition(static_cast<double>(age)));
	}

	float SolarFlight::emitScaleAt(GL_VFX::Tick tick) const
	{
		const FlightPlan& plan = mPlan;
		const GL_VFX::Tick age = tick - plan.emitTick;
		if (age < 0)
		{
			return 1.0f;
		}
		if (age >= plan.durationTicks)
		{
			return 0.0f;
		}
		if (plan.outcome == EjectionOutcome::Escape)
		{
			const GL_VFX::Tick fadeStart = static_cast<GL_VFX::Tick>(plan.durationTicks - kEscapeFadeTicks);
			if (age >= fadeStart && kEscapeFadeTicks > 0)
			{
				const double t = static_cast<double>(age - fadeStart) / static_cast<double>(kEscapeFadeTicks);
				return static_cast<float>(1.0 - smoothStep(t));
			}
		}
		return 1.0f;
	}

	float SolarFlight::radianceScaleAt(GL_VFX::Tick tick) const
	{
		const FlightPlan& plan = mPlan;
		const GL_VFX::Tick age = tick - plan.emitTick;
		if (age < 0)
		{
			return 1.0f;
		}
		const GL_VFX::Tick end = plan.durationTicks;
		if (plan.outcome == EjectionOutcome::Impact)
		{
			const GL_VFX::Tick fadeStart = end - kImpactFadeTicks;
			if (age <= fadeStart)
			{
				return 1.0f;
			}
			const double t = static_cast<double>(age - fadeStart) / static_cast<double>(kImpactFadeTicks);
			return static_cast<float>(1.0 + smoothStep(t));
		}
		const GL_VFX::Tick fadeStart = end - kEscapeFadeTicks;
		if (age <= fadeStart)
		{
			return 1.0f;
		}
		const double t = static_cast<double>(age - fadeStart) / static_cast<double>(kEscapeFadeTicks);
		return static_cast<float>(1.0 - smoothStep(t));
	}

	// ---------------------------------------------------------------------
	// SolarEjectionSource
	// ---------------------------------------------------------------------

	SolarEjectionSource::SolarEjectionSource(EjectionParameters parameters, GL_VFX::Tick currentTick)
		: mParameters(ejectionParametersFromSettings(parameters))
		, mCurrentTick(currentTick)
	{
	}

	bool SolarEjectionSource::hasCurrentPeriod() const
	{
		if (mCurrentTick < 0 || mParameters.intervalTicks <= 0)
		{
			return false;
		}
		if (mCurrentTick < mParameters.epochTick)
		{
			return false;
		}
		// Check for int64 overflow of epoch + interval * k: the caller's tick
		// must be representable.
		return true;
	}

	std::uint64_t SolarEjectionSource::currentPeriodIndex() const
	{
		if (!hasCurrentPeriod())
		{
			return 0;
		}
		const std::int64_t local = mCurrentTick - mParameters.epochTick;
		return static_cast<std::uint64_t>(local / static_cast<std::int64_t>(mParameters.intervalTicks));
	}

	bool SolarEjectionSource::flightActiveAt(const FlightPlan& plan, GL_VFX::Tick tick)
	{
		const GL_VFX::Tick age = tick - plan.emitTick;
		return age >= 0 && age < static_cast<GL_VFX::Tick>(plan.durationTicks) + static_cast<GL_VFX::Tick>(plan.residueTicks);
	}

	GL_VFX::Result<FlightPlan> SolarEjectionSource::plan(std::uint64_t slot, const BeltSnapshot& belt) const
	{
		if (!belt.valid())
		{
			return GL_VFX::Result<FlightPlan>::failure(GL_VFX::makeError(GL_VFX::ErrorCode::InvalidField,
				"ejection", "belt", "belt snapshot is empty or has invalid radii"));
		}
		if (mParameters.version != 1)
		{
			return GL_VFX::Result<FlightPlan>::failure(GL_VFX::makeError(GL_VFX::ErrorCode::UnsupportedVersion,
				"ejection", "version", "ejection algorithm version " + std::to_string(mParameters.version) + " is not supported"));
		}
		if (mParameters.intervalTicks < 1080)
		{
			return GL_VFX::Result<FlightPlan>::failure(GL_VFX::makeError(GL_VFX::ErrorCode::InvalidField,
				"ejection", "intervalTicks", "ejection interval must be at least 1080 ticks"));
		}
		if (!(mParameters.fallProbability >= 0.0f && mParameters.fallProbability <= 1.0f))
		{
			return GL_VFX::Result<FlightPlan>::failure(GL_VFX::makeError(GL_VFX::ErrorCode::InvalidField,
				"ejection", "fallProbability", "fall probability must be within [0, 1]"));
		}
		if (!(mParameters.sizeRatio >= 0.05f && mParameters.sizeRatio <= 0.25f))
		{
			return GL_VFX::Result<FlightPlan>::failure(GL_VFX::makeError(GL_VFX::ErrorCode::InvalidField,
				"ejection", "sizeRatio", "eject size ratio must be within [0.05, 0.25]"));
		}
		if (!hasCurrentPeriod())
		{
			return GL_VFX::Result<FlightPlan>::failure(GL_VFX::makeError(GL_VFX::ErrorCode::OutOfRange,
				"ejection", "tick", "current tick precedes the ejection epoch; no period is planned"));
		}

		const std::uint64_t periodIndex = currentPeriodIndex();
		const std::uint32_t periodSeed = ejectionPeriodSeed(mParameters.seed, periodIndex);

		// Exactly six outputs in protocol order, reset per period.
		std::mt19937 engine(periodSeed);
		const double uJitter = nextUnit(engine);
		const double uRock = nextUnit(engine);
		const double uOutcome = nextUnit(engine);
		const double uDuration = nextUnit(engine);
		const double uOrbit = nextUnit(engine);
		const double uHeight = nextUnit(engine);

		const std::size_t rockCount = belt.rocks.size();
		const std::uint32_t totalRocks = static_cast<std::uint32_t>(std::min<std::size_t>(rockCount, 0xFFFFFFFFu));
		std::uint32_t rockOrdinal = static_cast<std::uint32_t>(std::floor(static_cast<double>(totalRocks) * uRock));
		if (rockOrdinal >= totalRocks)
		{
			rockOrdinal = totalRocks - 1u;
		}
		const BeltRock& rock = belt.rocks[static_cast<std::size_t>(rockOrdinal)];

		FlightPlan plan{};
		plan.algorithmVersion = 1;
		plan.seed = mParameters.seed;
		plan.periodSeed = periodSeed;
		plan.particleSeed = ejectionParticleSeed(mParameters.seed, periodIndex);
		plan.periodIndex = periodIndex;
		plan.slot = slot;
		plan.epochTick = mParameters.epochTick;
		plan.intervalTicks = mParameters.intervalTicks;
		plan.periodBaseTick = mParameters.epochTick
			+ static_cast<GL_VFX::Tick>(periodIndex) * static_cast<GL_VFX::Tick>(mParameters.intervalTicks);
		plan.jitter = static_cast<std::uint32_t>(std::floor(static_cast<double>(kJitterPeriod) * uJitter));
		if (plan.jitter >= kJitterPeriod)
		{
			plan.jitter = kJitterPeriod - 1u;
		}
		plan.durationTicks = kMinDurationTicks + static_cast<int>(std::floor(static_cast<double>(kDurationSpanTicks) * uDuration));
		if (plan.durationTicks > 840)
		{
			plan.durationTicks = 840;
		}
		plan.residueTicks = mParameters.residueTicks;
		const auto requiredTicks = static_cast<GL_VFX::Tick>(plan.jitter) + plan.durationTicks + plan.residueTicks;
		if (requiredTicks > INT64_MAX - plan.periodBaseTick)
			return GL_VFX::Result<FlightPlan>::failure(GL_VFX::makeError(GL_VFX::ErrorCode::OutOfRange,
				"ejection", "tick", "flight and residue exceed the representable int64 timeline"));
		plan.emitTick = plan.periodBaseTick + static_cast<GL_VFX::Tick>(plan.jitter);
		plan.outcome = (static_cast<float>(uOutcome) < mParameters.fallProbability)
			? EjectionOutcome::Impact
			: EjectionOutcome::Escape;

		plan.totalRocks = totalRocks;
		plan.rockOrdinal = rockOrdinal;
		plan.referenceGroup = rockOrdinal % 3u;
		plan.referenceIndex = rockOrdinal / 3u;
		plan.referencePosition = rock.position;

		// Metadata from the stable sample must agree with generation order
		// (group = i % 3, index = i / 3); otherwise the snapshot is not the
		// full belt order the protocol expects.
		if (rock.group != plan.referenceGroup || rock.index != plan.referenceIndex)
		{
			return GL_VFX::Result<FlightPlan>::failure(GL_VFX::makeError(GL_VFX::ErrorCode::InvalidField,
				"ejection", "belt", "belt rock ordinal " + std::to_string(rockOrdinal)
				+ " does not match generation order group=" + std::to_string(plan.referenceGroup)
				+ " index=" + std::to_string(plan.referenceIndex)));
		}

		// Size: min uniform scale * ejectSizeRatio; visual bounding sphere 1.8x.
		double beltMinSize = std::numeric_limits<double>::max();
		for (const BeltRock& entry : belt.rocks)
		{
			if (entry.size < beltMinSize)
			{
				beltMinSize = entry.size;
			}
		}
		plan.beltMinSize = beltMinSize;
		plan.sizeRatio = static_cast<double>(mParameters.sizeRatio);
		plan.bodyScale = beltMinSize * plan.sizeRatio;
		plan.bodyRadius = plan.bodyScale * kBodyRadiusFactor;

		// Geometry (10 §3): sun center origin, +Y up.
		plan.sunCenter = belt.sunCenter;
		plan.startPosition = rock.position;
		plan.sunRadius = belt.sunRadius;
		plan.beltOuterRadius = belt.outerRadius;
		plan.escapeRadius = belt.outerRadius * kEscapeOuterFactor;
		const GL_VFX::Vec3 relative = rock.position - belt.sunCenter;
		plan.r0 = relative.length();
		plan.theta0 = std::atan2(relative.z, relative.x);
		plan.y0 = relative.y;
		const double horizontal = std::sqrt(relative.x * relative.x + relative.z * relative.z);

		plan.rEnd = plan.outcome == EjectionOutcome::Impact
			? (plan.sunRadius + plan.bodyRadius)
			: plan.escapeRadius;
		plan.orbitCount = 1.0 + 0.5 * uOrbit;
		plan.offPlaneAmplitude = (2.0 * uHeight - 1.0) * kOffPlaneFraction * plan.r0;

		const double minimumRadius = plan.sunRadius + plan.bodyRadius;
		if (!(minimumRadius > 0.0) || !(plan.r0 > minimumRadius) || !(plan.r0 < plan.escapeRadius) || !(horizontal > 0.0))
		{
			return GL_VFX::Result<FlightPlan>::failure(GL_VFX::makeError(GL_VFX::ErrorCode::InvalidField,
				"ejection", "geometry", "invalid ejection geometry: require 0 < R+b < r0 < E and non-zero horizontal radius (R="
				+ std::to_string(plan.sunRadius) + " b=" + std::to_string(plan.bodyRadius)
				+ " r0=" + std::to_string(plan.r0) + " E=" + std::to_string(plan.escapeRadius)
				+ " horizontal=" + std::to_string(horizontal) + ")"));
		}
		// The out-of-plane start height must be compatible with r0.
		if (!(std::fabs(plan.y0) < plan.r0))
		{
			return GL_VFX::Result<FlightPlan>::failure(GL_VFX::makeError(GL_VFX::ErrorCode::InvalidField,
				"ejection", "geometry", "invalid ejection geometry: |y0| must be smaller than r0"));
		}
		return GL_VFX::Result<FlightPlan>::success(plan);
	}
}
