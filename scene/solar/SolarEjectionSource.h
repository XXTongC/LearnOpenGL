#pragma once

// VFX effect system — solar ejection plan, finite trajectory and independent
// body (task book 10, 07 C4). Pure CPU: no GL, no scene document.
//
// Clock and randomness (10 §2, protocol v1):
//   tick  = floor(simTime * 60 + 0.5)             (VFX tickFromSeconds)
//   local = tick - ejectEpochTick
//   k     = local / ejectIntervalTicks             (integer division)
//   start = ejectEpochTick + k * ejectIntervalTicks + jitter
//   age   = tick - start
// The period seed is std::mt19937 seeded with
//   ejectSeed ^ (low32(k) * 0x9E3779B9u) ^ (high32(k) * 0x85EBCA6Bu)
// and consumes exactly six outputs per period, in order:
//   jitter, rock index, impact/escape choice, duration D, orbit count n, h.
// Only the current period is ever rebuilt: age < 0 or age >= D + residue
// yields an empty state, so jumping to a late period never replays history.

#include <cstdint>
#include <vector>

#include "engine/trajectory/Trajectory.h"
#include "engine/vfx/VfxTypes.h"
#include "engine/vfx/VfxVec3.h"

namespace GL_SOLAR
{
	// Stable belt sample. The host fills this from the generator's full
	// positions/sizes arrays (never from the camera-compacted visible matrices):
	// one entry per generation index i with group = i % 3 and index = i / 3.
	struct BeltRock
	{
		std::uint32_t group{ 0 };
		std::uint32_t index{ 0 };
		GL_VFX::Vec3 position{}; // full world position
		double size{ 0.0 };      // full uniform scale
	};

	struct BeltSnapshot
	{
		std::vector<BeltRock> rocks; // in generation order i = 0..N-1
		GL_VFX::Vec3 sunCenter{};
		double innerRadius{ 0.0 };
		double outerRadius{ 0.0 };
		double sunRadius{ 0.0 };

		bool valid() const
		{
			return !rocks.empty() && sunRadius > 0.0 && outerRadius > 0.0 && innerRadius >= 0.0 && sunCenter.finite();
		}
	};

	// Tunables of one ejection plan (decoded from the ten 09 §B settings).
	struct EjectionParameters
	{
		int version{ 1 };
		std::uint32_t seed{ 2468u };
		int intervalTicks{ 1080 };
		float fallProbability{ 0.5f };
		float sizeRatio{ 0.15f };
		float intensity{ 1.0f };
		std::int64_t epochTick{ 0 };
		// Residue lifetime of the terminal trail (recipe ribbon lifeTicks; 60 in
		// the shipped recipe). The flight is a candidate while age < D + residue.
		int residueTicks{ 60 };
	};

	enum class EjectionOutcome
	{
		Impact = 0,
		Escape = 1,
	};

	inline const char* ejectionOutcomeName(EjectionOutcome outcome)
	{
		return outcome == EjectionOutcome::Escape ? "escape" : "impact";
	}

	// Everything derived from the six random outputs and the belt sample for
	// one period: the coverage contract of C4's FlightPlan.
	struct FlightPlan
	{
		int algorithmVersion{ 1 };
		std::uint32_t seed{ 0 };
		std::uint32_t periodSeed{ 0 };
		std::uint32_t particleSeed{ 0 };
		std::uint64_t periodIndex{ 0 };
		std::uint64_t slot{ 0 };

		GL_VFX::Tick epochTick{ 0 };
		int intervalTicks{ 1080 };
		GL_VFX::Tick periodBaseTick{ 0 };
		GL_VFX::Tick emitTick{ 0 };
		std::uint32_t jitter{ 0 };
		int durationTicks{ 0 };
		int residueTicks{ 60 };

		EjectionOutcome outcome{ EjectionOutcome::Impact };

		// Reference rock: generation ordinal i, group = i % 3, index = i / 3.
		std::uint32_t rockOrdinal{ 0 };
		std::uint32_t referenceGroup{ 0 };
		std::uint32_t referenceIndex{ 0 };
		GL_VFX::Vec3 referencePosition{};

		// Independent body size: min belt size * ejectSizeRatio; b = 1.8 * scale.
		double beltMinSize{ 0.0 };
		double sizeRatio{ 0.0 };
		double bodyScale{ 0.0 };
		double bodyRadius{ 0.0 };

		// Geometry / trajectory coefficients (10 §3).
		GL_VFX::Vec3 sunCenter{};
		GL_VFX::Vec3 startPosition{};
		double sunRadius{ 0.0 };
		double beltOuterRadius{ 0.0 };
		double escapeRadius{ 0.0 };
		double r0{ 0.0 };
		double theta0{ 0.0 };
		double y0{ 0.0 };
		double orbitCount{ 1.0 };
		double offPlaneAmplitude{ 0.0 };
		double rEnd{ 0.0 };

		std::uint32_t totalRocks{ 0 };

		GL_VFX::Tick endTick() const { return emitTick + static_cast<GL_VFX::Tick>(durationTicks); }
		GL_VFX::Tick lastBodyTick() const { return endTick() - 1; }
		GL_VFX::Tick retireTick() const { return endTick() + static_cast<GL_VFX::Tick>(residueTicks); }
	};

	// Random protocol v1 helpers (pure, exposed for verification).
	std::uint32_t ejectionPeriodSeed(std::uint32_t ejectSeed, std::uint64_t periodIndex);
	std::uint32_t ejectionParticleSeed(std::uint32_t ejectSeed, std::uint64_t periodIndex);

	// Builds the ejection parameters from decoded settings.
	EjectionParameters ejectionParametersFromSettings(const EjectionParameters& settings);

	// Finite flight with analytic position/velocity sampling.
	class SolarFlight
	{
	public:
		SolarFlight() = default;
		explicit SolarFlight(FlightPlan plan) : mPlan(plan) {}

		const FlightPlan& plan() const { return mPlan; }

		// Analytic position relative to the sun center at |age| ticks, double.
		GL_VFX::Vec3 relativePosition(double age) const;

		// World-space sample at an absolute tick. Valid for emitTick .. endTick
		// (inclusive); the start is exactly p0 and the end is forced to y = 0.
		GL_VFX::Result<GL_VFX::Sample> sampleAt(GL_VFX::Tick tick) const;

		// Body visibility: ticks 0..D-1 of the flight, i.e. emitTick..endTick-1.
		bool bodyPresent(GL_VFX::Tick tick) const;
		// Nominal body radius (visual bounding sphere, already 1.8 * scale).
		double bodyRadius() const { return mPlan.bodyRadius; }
		// World position of the body at |tick| (valid while bodyPresent).
		GL_VFX::Result<GL_VFX::Vec3> bodyPosition(GL_VFX::Tick tick) const;

		// Terminal presentation multipliers written into the source sample.
		//   impact: last 18 ticks radiance 1 -> 2 (emit stays 1);
		//   escape: last 90 ticks emission and radiance 1 -> 0.
		float emitScaleAt(GL_VFX::Tick tick) const;
		float radianceScaleAt(GL_VFX::Tick tick) const;

	private:
		FlightPlan mPlan{};
	};

	// One ejection source for a plan period. Constructed at the tick of
	// interest: plan() chooses the period containing that tick and derives the
	// period's single event from the six random outputs.
	class SolarEjectionSource
	{
	public:
		SolarEjectionSource(EjectionParameters parameters, GL_VFX::Tick currentTick);

		const EjectionParameters& parameters() const { return mParameters; }
		GL_VFX::Tick currentTick() const { return mCurrentTick; }

		// Period index for the source's current tick; valid only when
		// hasCurrentPeriod() is true.
		bool hasCurrentPeriod() const;
		std::uint64_t currentPeriodIndex() const;

		// Derives the current period's single flight plan (07 C4). Consumes
		// the six random outputs in order and then validates the belt geometry
		// (0 < R + b < r0 < E, non-zero horizontal radius). Invalid geometry
		// returns InvalidField without a plan.
		GL_VFX::Result<FlightPlan> plan(std::uint64_t slot, const BeltSnapshot& belt) const;

		// Convenience: true when |age| is in [0, D + residue) for this plan.
		static bool flightActiveAt(const FlightPlan& plan, GL_VFX::Tick tick);

	private:
		EjectionParameters mParameters{};
		GL_VFX::Tick mCurrentTick{ 0 };
	};
}
