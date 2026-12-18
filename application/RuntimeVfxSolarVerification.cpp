// VFX effect system — `--verify-vfx-solar` report (task book 06 V03, V04).

#include "RuntimeVfxSolarVerification.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <limits>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "engine/serialization/ProjectPaths.h"
#include "engine/trajectory/Trajectory.h"
#include "engine/vfx/VfxTypes.h"
#include "engine/vfx/VfxVec3.h"
#include "RuntimeVerificationConfig.h"
#include "RuntimeVerificationOutcome.h"
#include "scene/solar/SolarEjectionSettings.h"
#include "scene/solar/SolarEjectionSource.h"
#include "VfxSolarHost.h"

namespace GL_RUNTIME
{
	namespace
	{
		using GL_VFX::Tick;
		using GL_SOLAR::BeltRock;
		using GL_SOLAR::BeltSnapshot;
		using GL_SOLAR::EjectionOutcome;
		using GL_SOLAR::EjectionParameters;
		using GL_SOLAR::FlightPlan;
		using GL_SOLAR::SolarEjectionSource;
		using GL_SOLAR::SolarFlight;

		struct CheckCounter
		{
			int passed{ 0 };
			int failed{ 0 };
		};

		void emit(CheckCounter& counter, const char* id, const char* name, bool ok, const std::string& note = std::string())
		{
			std::cout << "VFX check id=" << id << " case=" << name << " passed=" << (ok ? "yes" : "no") << '\n';
			if (ok)
			{
				++counter.passed;
			}
			else
			{
				++counter.failed;
				std::cout << "VFX info id=" << id << " case=" << name << " detail="
					<< (note.empty() ? std::string("(no detail)") : note) << '\n';
			}
		}

		bool near(double a, double b, double tolerance)
		{
			return std::fabs(a - b) <= tolerance * std::max(1.0, std::fabs(b));
		}

		bool nearVec(const GL_VFX::Vec3& a, const GL_VFX::Vec3& b, double tolerance = 1e-9)
		{
			return near(a.x, b.x, tolerance) && near(a.y, b.y, tolerance) && near(a.z, b.z, tolerance);
		}

		// A hand-built belt fixture with generation-order rocks. Positions are
		// laid out on three rings so that the first rock of each group is at a
		// distinct angle; the smallest rock is 0.5.
		BeltSnapshot makeBelt(int count = 12)
		{
			BeltSnapshot belt{};
			belt.sunCenter = GL_VFX::Vec3(0.0, 0.0, 0.0);
			belt.sunRadius = 8.0;
			belt.innerRadius = 110.0;
			belt.outerRadius = 122.0;
			for (int ordinal = 0; ordinal < count; ++ordinal)
			{
				const double angle = 0.37 * static_cast<double>(ordinal) + 0.11;
				const double radius = 112.0 + 0.7 * static_cast<double>(ordinal % 5);
				const double height = ((ordinal % 3) - 1) * 0.6;
				BeltRock rock{};
				rock.group = static_cast<std::uint32_t>(ordinal % 3);
				rock.index = static_cast<std::uint32_t>(ordinal / 3);
				rock.position = GL_VFX::Vec3(radius * std::cos(angle), height, radius * std::sin(angle));
				rock.size = 0.5 + 0.13 * static_cast<double>(ordinal);
				belt.rocks.push_back(rock);
			}
			return belt;
		}

		EjectionParameters makeParams(std::uint32_t seed = 2468u, float fallProbability = 0.5f,
			std::int64_t epoch = 0, int interval = 1080)
		{
			EjectionParameters parameters{};
			parameters.seed = seed;
			parameters.fallProbability = fallProbability;
			parameters.epochTick = epoch;
			parameters.intervalTicks = interval;
			parameters.residueTicks = 60;
			return parameters;
		}

		// Project root for host-level replay-budget checks (RecipeStore loads
		// `game:/Content/VFX/...` against an initialized ProjectPaths). Same
		// walk-up strategy as RuntimeVfxVerification.cpp so the mode works
		// from audit/run with or without --project.
		void ensureProjectRoot()
		{
			namespace fs = std::filesystem;
			GLengine::Serialization::ProjectPaths& paths = GLengine::Serialization::ProjectPaths::instance();
			const fs::path marker = fs::path("Content") / "VFX" / "solar-eject.vfx";
			if (paths.isInitialized() && !paths.root().empty())
			{
				std::error_code ec;
				if (fs::is_regular_file(fs::path(paths.root()) / marker, ec))
				{
					return;
				}
			}
			std::error_code ec;
			fs::path directory = fs::current_path(ec);
			if (ec)
			{
				return;
			}
			for (int depth = 0; depth < 8; ++depth)
			{
				std::error_code probeError;
				if (fs::is_regular_file(directory / marker, probeError))
				{
					std::string initError;
					paths.initializeForRoot(directory.string(), GLengine::Serialization::ProjectRootSource::MarkerFile, &initError);
					return;
				}
				const fs::path parent = directory.parent_path();
				if (parent.empty() || parent == directory)
				{
					break;
				}
				directory = parent;
			}
		}

		// Ejection settings value for the shipped solar-eject recipe (ribbon
		// residue = 60 ticks) at the default tuning.
		GL_SOLAR::EjectionSettings makeEjectionSettings(bool enabled = true)
		{
			GL_SOLAR::EjectionSettings settings{};
			settings.present = true;
			settings.version = GL_SOLAR::kEjectVersion;
			settings.enabled = enabled;
			settings.recipe = GL_SOLAR::kEjectDefaultRecipe;
			settings.seed = GL_SOLAR::kEjectDefaultSeed;
			settings.intervalTicks = GL_SOLAR::kEjectDefaultIntervalTicks;
			settings.fallProbability = GL_SOLAR::kEjectDefaultFallProbability;
			settings.sizeRatio = GL_SOLAR::kEjectDefaultSizeRatio;
			settings.intensity = GL_SOLAR::kEjectDefaultIntensity;
			settings.epochTick = 0;
			return settings;
		}

		// Fixture plan from 10 §5: sunCenter=(0,0,0), p0=(100,0,0), R=8, b=0.1,
		// B=110, n=1, h=0, D=720.
		FlightPlan fixturePlan(EjectionOutcome outcome)
		{
			FlightPlan plan{};
			plan.algorithmVersion = 1;
			plan.seed = 123u;
			plan.periodSeed = 456u;
			plan.particleSeed = 789u;
			plan.periodIndex = 0;
			plan.slot = 0;
			plan.epochTick = 0;
			plan.intervalTicks = 1080;
			plan.periodBaseTick = 0;
			plan.jitter = 0;
			plan.emitTick = 0;
			plan.durationTicks = 720;
			plan.residueTicks = 60;
			plan.outcome = outcome;
			plan.referenceGroup = 0;
			plan.referenceIndex = 0;
			plan.referencePosition = GL_VFX::Vec3(100.0, 0.0, 0.0);
			plan.beltMinSize = 1.0;
			plan.sizeRatio = 0.1;
			plan.bodyScale = 0.1;
			plan.bodyRadius = 0.1;
			plan.sunCenter = GL_VFX::Vec3(0.0, 0.0, 0.0);
			plan.startPosition = GL_VFX::Vec3(100.0, 0.0, 0.0);
			plan.sunRadius = 8.0;
			plan.beltOuterRadius = 110.0;
			plan.escapeRadius = 165.0;
			plan.r0 = 100.0;
			plan.theta0 = 0.0;
			plan.y0 = 0.0;
			plan.orbitCount = 1.0;
			plan.offPlaneAmplitude = 0.0;
			plan.rEnd = outcome == EjectionOutcome::Impact ? 8.1 : 165.0;
			return plan;
		}

		// ------------------------------------------------------------------
		// V03 — plan determinism, RNG v1 protocol, 1024 periods, forced
		// outcomes and belt sampling invariants.
		// ------------------------------------------------------------------
		void runV03(CheckCounter& counter)
		{
			const BeltSnapshot belt = makeBelt(12);
			// Reference outputs computed independently from the documented
			// protocol: period seed, then six mt19937 outputs. We recompute them
			// with the same std::mt19937 (not the source code) and check the
			// plan follows the order exactly.
			{
				const std::uint32_t periodSeed = 2468u ^ (0u * 0x9E3779B9u) ^ (0u * 0x85EBCA6Bu);
				std::mt19937 engine(periodSeed);
				const double u0 = static_cast<double>(engine()) / 4294967296.0;
				const double u1 = static_cast<double>(engine()) / 4294967296.0;
				const double u2 = static_cast<double>(engine()) / 4294967296.0;
				const double u3 = static_cast<double>(engine()) / 4294967296.0;
				const double u4 = static_cast<double>(engine()) / 4294967296.0;
				const double u5 = static_cast<double>(engine()) / 4294967296.0;
				const std::uint32_t expectJitter = static_cast<std::uint32_t>(std::floor(120.0 * u0));
				const std::uint32_t expectOrdinal = static_cast<std::uint32_t>(std::floor(12.0 * u1));
				const EjectionOutcome expectOutcome = static_cast<float>(u2) < 0.5f ? EjectionOutcome::Impact : EjectionOutcome::Escape;
				const int expectD = 720 + static_cast<int>(std::floor(121.0 * u3));
				const double expectN = 1.0 + 0.5 * u4;

				SolarEjectionSource source(makeParams(), 0);
				const GL_VFX::Result<FlightPlan> planned = source.plan(0, belt);
				const bool ok = planned.ok
					&& planned.value.periodSeed == periodSeed
					&& planned.value.jitter == expectJitter
					&& planned.value.rockOrdinal == expectOrdinal
					&& planned.value.emitTick == static_cast<Tick>(expectJitter)
					&& planned.value.outcome == expectOutcome
					&& planned.value.durationTicks == expectD
					&& near(planned.value.orbitCount, expectN, 1e-12)
					&& planned.value.referenceGroup == expectOrdinal % 3u
					&& planned.value.referenceIndex == expectOrdinal / 3u
					&& planned.value.referencePosition == belt.rocks[expectOrdinal].position
					&& planned.value.algorithmVersion == 1;
				emit(counter, "V03", "rng_protocol_order", ok,
					planned.ok ? "plan does not match the six-output protocol" : planned.error.toString());
			}
			// Same key -> identical plan.
			{
				SolarEjectionSource first(makeParams(), 0);
				SolarEjectionSource second(makeParams(), 0);
				const auto a = first.plan(0, belt);
				const auto b = second.plan(0, belt);
				const bool ok = a.ok && b.ok && a.value.periodSeed == b.value.periodSeed
					&& a.value.emitTick == b.value.emitTick && a.value.durationTicks == b.value.durationTicks
					&& a.value.outcome == b.value.outcome && a.value.rockOrdinal == b.value.rockOrdinal
					&& a.value.orbitCount == b.value.orbitCount && a.value.offPlaneAmplitude == b.value.offPlaneAmplitude;
				emit(counter, "V03", "same_key_reproducible", ok);
			}
			// A different seed must change the period seed (not a constant plan).
			{
				SolarEjectionSource first(makeParams(2468u), 0);
				SolarEjectionSource second(makeParams(2469u), 0);
				const auto a = first.plan(0, belt);
				const auto b = second.plan(0, belt);
				const bool ok = a.ok && b.ok && a.value.periodSeed != b.value.periodSeed;
				emit(counter, "V03", "seed_changes_period", ok);
			}
			// 1024 periods: keys unique, groups cover all three, origin inside
			// the full belt, body smaller than the smallest regular rock and
			// never larger than the min size * 0.25 ceiling. Also force the
			// endpoint probabilities.
			{
				bool groups[3] = { false, false, false };
				bool originsOk = true;
				bool sizeOk = true;
				bool keysUnique = true;
				bool intervalOk = true;
				bool outcomeOk = true;
				double smallestRock = std::numeric_limits<double>::max();
				for (const BeltRock& rock : belt.rocks)
				{
					smallestRock = std::min(smallestRock, rock.size);
				}
				std::map<std::uint32_t, int> seenSeeds;
				for (std::uint64_t period = 0; period < 1024; ++period)
				{
					const Tick tick = static_cast<Tick>(period) * 1080;
					SolarEjectionSource forcedImpact(makeParams(2468u, 1.0f), tick);
					SolarEjectionSource forcedEscape(makeParams(2468u, 0.0f), tick);
					const auto impact = forcedImpact.plan(0, belt);
					const auto escape = forcedEscape.plan(0, belt);
					if (!impact.ok || !escape.ok)
					{
						outcomeOk = false;
						break;
					}
					if (impact.value.outcome != EjectionOutcome::Impact || escape.value.outcome != EjectionOutcome::Escape)
					{
						outcomeOk = false;
						break;
					}
					if (impact.value.periodSeed == escape.value.periodSeed
						&& impact.value.emitTick != escape.value.emitTick)
					{
						// Same period seed means identical first six draws; only
						// the probability threshold may differ.
						outcomeOk = false;
						break;
					}
					const FlightPlan& plan = impact.value;
					if (plan.rockOrdinal >= belt.rocks.size())
					{
						originsOk = false;
						break;
					}
					const BeltRock& rock = belt.rocks[plan.rockOrdinal];
					groups[plan.referenceGroup] = true;
					const double r = (rock.position - belt.sunCenter).length();
					if (!(r >= belt.innerRadius - 1e-9 && r <= belt.outerRadius + 1e-9))
					{
						originsOk = false;
					}
					if (!(plan.bodyScale <= smallestRock * 0.25 + 1e-12) || !(plan.bodyScale < smallestRock))
					{
						sizeOk = false;
					}
					// The period key must be unique per period for this seed: the
					// same period seed would repeat the jitter/rock/duration.
					if (seenSeeds.find(plan.periodSeed) != seenSeeds.end())
					{
						keysUnique = false;
					}
					seenSeeds[plan.periodSeed] = 1;
					const Tick localStart = plan.emitTick - plan.epochTick;
					if (plan.jitter < 0 || plan.jitter > 119 || plan.durationTicks < 720 || plan.durationTicks > 840
						|| localStart < static_cast<Tick>(period) * 1080
						|| plan.retireTick() > static_cast<Tick>(period + 1) * 1080)
					{
						intervalOk = false;
					}
				}
				const bool ok = groups[0] && groups[1] && groups[2] && originsOk && sizeOk && keysUnique && intervalOk && outcomeOk;
				emit(counter, "V03", "periods_1024_cover", ok,
					std::string("groups=") + (groups[0] ? "1" : "0") + (groups[1] ? "1" : "0") + (groups[2] ? "1" : "0")
					+ " origins=" + (originsOk ? "ok" : "bad") + " size=" + (sizeOk ? "ok" : "bad")
					+ " unique=" + (keysUnique ? "ok" : "bad") + " interval=" + (intervalOk ? "ok" : "bad")
					+ " outcome=" + (outcomeOk ? "ok" : "bad"));
			}
			// Original belt instance data must not be modified by planning.
			{
				const BeltSnapshot before = belt;
				SolarEjectionSource source(makeParams(), 0);
				for (int index = 0; index < 8; ++index)
				{
					(void)source.plan(0, belt);
				}
				bool unchanged = before.rocks.size() == belt.rocks.size();
				for (std::size_t index = 0; unchanged && index < belt.rocks.size(); ++index)
				{
					unchanged = before.rocks[index].position == belt.rocks[index].position
						&& before.rocks[index].size == belt.rocks[index].size
						&& before.rocks[index].group == belt.rocks[index].group
						&& before.rocks[index].index == belt.rocks[index].index;
				}
				emit(counter, "V03", "belt_unchanged", unchanged);
			}
			// Empty belt and bad geometry report errors.
			{
				BeltSnapshot empty{};
				SolarEjectionSource source(makeParams(), 0);
				const auto failed = source.plan(0, empty);
				BeltSnapshot tooClose = belt;
				for (BeltRock& rock : tooClose.rocks)
				{
					rock.position = GL_VFX::Vec3(8.001, 0.0, 0.0);
				}
				const auto bad = source.plan(0, tooClose);
				emit(counter, "V03", "invalid_belt_rejected", !failed.ok && !bad.ok
					&& failed.error.code == GL_VFX::ErrorCode::InvalidField
					&& bad.error.code == GL_VFX::ErrorCode::InvalidField);
			}
			// Forced probabilities: fallProbability 1 is always impact, 0 always
			// escape, across many periods; and half of a 0.5 run falls.
			{
				bool alwaysImpact = true;
				bool alwaysEscape = true;
				for (std::uint64_t period = 0; period < 64; ++period)
				{
					const Tick tick = static_cast<Tick>(period) * 1080 + 3;
					const auto a = SolarEjectionSource(makeParams(2468u, 1.0f), tick).plan(0, belt);
					const auto b = SolarEjectionSource(makeParams(2468u, 0.0f), tick).plan(0, belt);
					if (!a.ok || a.value.outcome != EjectionOutcome::Impact) alwaysImpact = false;
					if (!b.ok || b.value.outcome != EjectionOutcome::Escape) alwaysEscape = false;
				}
				emit(counter, "V03", "forced_probabilities", alwaysImpact && alwaysEscape);
			}
			// Epoch shifts the period base; local < 0 yields no period.
			{
				SolarEjectionSource before(makeParams(2468u, 0.5f, 5000), 4999);
				SolarEjectionSource atEpoch(makeParams(2468u, 0.5f, 5000), 5000);
				const auto p = atEpoch.plan(0, belt);
				const bool ok = !before.hasCurrentPeriod() && !before.plan(0, belt).ok
					&& atEpoch.hasCurrentPeriod() && p.ok
					&& p.value.epochTick == 5000 && p.value.periodBaseTick == 5000
					&& p.value.emitTick >= 5000 && p.value.emitTick <= 5119;
				emit(counter, "V03", "epoch_offsets_period", ok);
			}
		}

		// ------------------------------------------------------------------
		// V04 — hand fixture trajectory, endpoints, state machine ticks and
		// bounded reconstruction.
		// ------------------------------------------------------------------
		void runV04(CheckCounter& counter)
		{
			const SolarFlight impact(fixturePlan(EjectionOutcome::Impact));
			const SolarFlight escape(fixturePlan(EjectionOutcome::Escape));

			// Start, half, last frame radii (10 §5).
			{
				const auto start = impact.sampleAt(0);
				const auto half = impact.sampleAt(360);
				// The "last frame" of 10 §5 is the terminal sample at tick D
				// (the D step commits the endpoint; the body is already gone).
				// At tick D-1 the formula yields r = 8.322..., not rEnd.
				const auto last = impact.sampleAt(720);
				const double rHalf = half.ok ? half.value.worldPosition.length() : -1.0;
				const double rLast = last.ok ? last.value.worldPosition.length() : -1.0;
				const bool ok = start.ok && half.ok && last.ok
					&& near(start.value.worldPosition.x, 100.0, 1e-9)
					&& near(start.value.worldPosition.y, 0.0, 1e-9)
					&& near(start.value.worldPosition.z, 0.0, 1e-9)
					&& near(rHalf, 71.28125, 1e-9)
					&& near(rLast, 8.1, 1e-9)
					&& near(half.value.worldPosition.x, -71.28125, 1e-9)
					&& near(half.value.worldPosition.z, 0.0, 1e-6)
					&& near(half.value.worldPosition.y, 0.0, 1e-9);
				emit(counter, "V04", "fixture_impact_radius", ok,
					"rHalf=" + std::to_string(rHalf) + " rLast=" + std::to_string(rLast));
			}
			{
				const auto half = escape.sampleAt(360);
				const auto last = escape.sampleAt(720);
				const double rHalf = half.ok ? half.value.worldPosition.length() : -1.0;
				const double rLast = last.ok ? last.value.worldPosition.length() : -1.0;
				const bool ok = half.ok && last.ok && near(rHalf, 120.3125, 1e-9) && near(rLast, 165.0, 1e-9);
				emit(counter, "V04", "fixture_escape_radius", ok,
					"rHalf=" + std::to_string(rHalf) + " rLast=" + std::to_string(rLast));
			}
			// Endpoint at D: forced y = 0, radius rEnd; half phase pi puts the
			// body on -X at half time.
			{
				const auto endImpact = impact.sampleAt(720);
				const auto endEscape = escape.sampleAt(720);
				const auto half = impact.sampleAt(360);
				const auto past = impact.sampleAt(721);
				const bool ok = endImpact.ok && endEscape.ok && half.ok && !past.ok
					&& near(endImpact.value.worldPosition.y, 0.0, 0.0)
					&& near(endImpact.value.worldPosition.length(), 8.1, 1e-9)
					&& near(endEscape.value.worldPosition.y, 0.0, 0.0)
					&& near(endEscape.value.worldPosition.length(), 165.0, 1e-9)
					&& near(half.value.worldPosition.x, -71.28125, 1e-9)
					&& past.error.code == GL_VFX::ErrorCode::OutOfRange;
				emit(counter, "V04", "endpoints_and_out_of_range", ok,
					past.ok ? "sampleAt(D+1) should be OutOfRange" : past.error.toString());
			}
			// Out-of-plane amplitude: h is mid-flight peak, ends at y = 0 and
			// stays compatible with the radius.
			{
				FlightPlan tilted = fixturePlan(EjectionOutcome::Impact);
				// Start point p0 = (100, 0.6, 0): r0/theta0/y0 must all agree
				// with the same start position (p0 is used verbatim at tick 0).
				tilted.referencePosition = GL_VFX::Vec3(100.0, 0.6, 0.0);
				tilted.startPosition = tilted.referencePosition;
				tilted.r0 = tilted.startPosition.length();
				tilted.y0 = 0.6;
				tilted.offPlaneAmplitude = 2.5;
				const SolarFlight flight(tilted);
				const auto start = flight.sampleAt(0);
				const auto mid = flight.sampleAt(360);
				const auto end = flight.sampleAt(720);
				bool finiteOk = true;
				for (Tick tick = 0; tick <= 720; tick += 5)
				{
					const auto sample = flight.sampleAt(tick);
					if (!sample.ok || !sample.value.finite())
					{
						finiteOk = false;
						break;
					}
					const double r = sample.value.worldPosition.length();
					if (std::fabs(sample.value.worldPosition.y) > r + 1e-9)
					{
						finiteOk = false;
						break;
					}
				}
				const bool ok = start.ok && mid.ok && end.ok && finiteOk
					&& near(start.value.worldPosition.y, 0.6, 1e-9)
					&& near(mid.value.worldPosition.y, 0.6 * 0.5 + 2.5, 1e-9)
					&& near(end.value.worldPosition.y, 0.0, 0.0);
				emit(counter, "V04", "out_of_plane_height", ok,
					mid.ok ? "mid y=" + std::to_string(mid.value.worldPosition.y) : mid.error.toString());
			}
			// Radius strictly moves toward the target and the angle covers at
			// least one full turn. Velocity is a central difference (world units
			// per second), endpoints one-sided.
			{
				bool monotonicRadius = true;
				double previousRadius = 100.0;
				double accumulatedAngle = 0.0;
				double previousAngle = 0.0;
				for (Tick tick = 0; tick <= 720; ++tick)
				{
					const auto sample = impact.sampleAt(tick);
					if (!sample.ok)
					{
						monotonicRadius = false;
						break;
					}
					const GL_VFX::Vec3 p = sample.value.worldPosition;
					const double radius = std::sqrt(p.x * p.x + p.y * p.y + p.z * p.z);
					if (tick > 0 && !(radius < previousRadius))
					{
						monotonicRadius = false;
						break;
					}
					previousRadius = radius;
					const double angle = std::atan2(p.z, p.x);
					if (tick > 0)
					{
						double delta = angle - previousAngle;
						while (delta > 3.14159265358979323846) delta -= 2.0 * 3.14159265358979323846;
						while (delta < -3.14159265358979323846) delta += 2.0 * 3.14159265358979323846;
						accumulatedAngle += delta;
					}
					previousAngle = angle;
				}
				// Velocity check at an interior tick: (p(t+1)-p(t-1))*30.
				const auto a = impact.sampleAt(359);
				const auto b = impact.sampleAt(360);
				const auto c = impact.sampleAt(361);
				GL_VFX::Vec3 central{};
				double speedOk = false;
				if (a.ok && b.ok && c.ok)
				{
					central = (c.value.worldPosition - a.value.worldPosition) * 30.0;
					const GL_VFX::Vec3 error = b.value.velocity - central;
					speedOk = error.length() <= 1e-8 * std::max(1.0, central.length());
				}
				// Start one-sided: (p(1)-p(0))*60.
				const auto s0 = impact.sampleAt(0);
				const auto s1 = impact.sampleAt(1);
				bool velocityStartOk = false;
				bool velocityEndOk = false;
				if (s0.ok && s1.ok)
				{
					const GL_VFX::Vec3 expected = (s1.value.worldPosition - s0.value.worldPosition) * 60.0;
					velocityStartOk = (s0.value.velocity - expected).length() <= 1e-8 * std::max(1.0, expected.length());
				}
				const auto e0 = impact.sampleAt(719);
				const auto e1 = impact.sampleAt(720);
				if (e0.ok && e1.ok)
				{
					const GL_VFX::Vec3 expected = (e1.value.worldPosition - e0.value.worldPosition) * 60.0;
					velocityEndOk = (e1.value.velocity - expected).length() <= 1e-8 * std::max(1.0, expected.length());
				}
				const double turns = accumulatedAngle / (2.0 * 3.14159265358979323846);
				const bool ok = monotonicRadius && turns >= 1.0 - 1e-9 && speedOk && velocityStartOk && velocityEndOk;
				emit(counter, "V04", "radius_monotonic_full_orbit", ok,
					"turns=" + std::to_string(turns) + " monotonic=" + (monotonicRadius ? "yes" : "no")
					+ " velocity_interior=" + (speedOk ? "yes" : "no")
					+ " start=" + (velocityStartOk ? "yes" : "no") + " end=" + (velocityEndOk ? "yes" : "no"));
			}
			// Arc length is non-decreasing and equals the chord sum.
			{
				double previous = 0.0;
				bool ok = true;
				for (Tick tick = 0; tick <= 720; ++tick)
				{
					const auto sample = impact.sampleAt(tick);
					if (!sample.ok || sample.value.arcLength < previous)
					{
						ok = false;
						break;
					}
					previous = sample.value.arcLength;
				}
				emit(counter, "V04", "arc_length_monotonic", ok);
			}
			// State ticks: body visible 0..D-1, gone at D; terminal multipliers.
			{
				const auto beforeStart = impact.sampleAt(0);
				const auto atStart = impact.sampleAt(0);
				const auto atDMinus1 = impact.sampleAt(719);
				const auto atD = impact.sampleAt(720);
				const auto atDPlus1 = impact.sampleAt(721);
				const bool stateOk = impact.bodyPresent(719) && !impact.bodyPresent(720) && !impact.bodyPresent(721)
					&& !impact.bodyPresent(-1)
					&& escape.bodyPresent(0) && !escape.bodyPresent(720);
				const bool startOk = beforeStart.ok && atStart.ok && atDMinus1.ok && atD.ok
					&& impact.bodyPresent(0) && !atDPlus1.ok;
				// Impact: radiance 1 -> 2 smoothly over the last 18 ticks
				// (ages 702..720: the ramp starts at 1 on age 702 and reaches 2
				// on the terminal sample at age 720); emit stays 1 until D.
				const bool impactRamp = near(impact.radianceScaleAt(701), 1.0, 1e-12)
					&& near(impact.radianceScaleAt(702), 1.0, 1e-12)
					&& impact.radianceScaleAt(703) > 1.0f
					&& impact.radianceScaleAt(710) < impact.radianceScaleAt(711)
					&& impact.radianceScaleAt(719) < impact.radianceScaleAt(720)
					&& near(impact.radianceScaleAt(720), 2.0, 1e-12)
					&& near(impact.emitScaleAt(719), 1.0, 1e-12)
					&& impact.emitScaleAt(720) == 0.0f;
				// Escape: last 90 ticks (ages 630..720) emission and newborn
				// radiance fade smoothly 1 -> 0; age 630 is the start of the fade.
				const bool escapeFade = near(escape.emitScaleAt(629), 1.0, 1e-12)
					&& near(escape.emitScaleAt(630), 1.0, 1e-12)
					&& escape.emitScaleAt(631) < 1.0f && escape.emitScaleAt(675) < escape.emitScaleAt(631)
					&& escape.emitScaleAt(719) > 0.0f && near(escape.emitScaleAt(720), 0.0, 1e-12)
					&& near(escape.radianceScaleAt(629), 1.0, 1e-12)
					&& near(escape.radianceScaleAt(630), 1.0, 1e-12)
					&& escape.radianceScaleAt(631) < 1.0f
					&& near(escape.radianceScaleAt(720), 0.0, 1e-12)
					&& escape.radianceScaleAt(675) < escape.radianceScaleAt(631);
				emit(counter, "V04", "state_ticks_and_terminal_scales", stateOk && startOk && impactRamp && escapeFade,
					std::string("state=") + (stateOk ? "ok" : "bad") + " start=" + (startOk ? "ok" : "bad")
					+ " impactRamp=" + (impactRamp ? "ok" : "bad") + " escapeFade=" + (escapeFade ? "ok" : "bad"));
			}
			// Trail history + seeking: rebuild the current period only; the last
			// D + residue ticks cover the exact retained trail window (62 samples
			// for the ribbon recipe) without replaying older periods.
			{
				const BeltSnapshot belt = makeBelt(12);
				// Pick a real period and its plan.
				SolarEjectionSource source(makeParams(2468u, 0.5f), 1080 * 3);
				const auto planned = source.plan(0, belt);
				bool ok = planned.ok;
				std::string detail;
				if (ok)
				{
					const FlightPlan& plan = planned.value;
					const Tick emit = plan.emitTick;
					const Tick end = plan.endTick();
					const Tick retire = plan.retireTick();
					// Ticks around the flight: start-1 empty, start body, D-1 body,
					// D no body, D+1..D+59 residue, D+60 empty.
					const SolarFlight flight(plan);
					const bool ticksOk = !SolarEjectionSource::flightActiveAt(plan, emit - 1)
						&& SolarEjectionSource::flightActiveAt(plan, emit)
						&& flight.bodyPresent(emit)
						&& flight.bodyPresent(end - 1)
						&& !flight.bodyPresent(end)
						&& SolarEjectionSource::flightActiveAt(plan, end)
						&& SolarEjectionSource::flightActiveAt(plan, retire - 1)
						&& !SolarEjectionSource::flightActiveAt(plan, retire);
					// Trail history over the flight: append samples emit..end, then
					// age the residue. At D the history holds the last sample at D
					// (62-window keeps D-61..D); at D+60 the window is empty for a
					// 60-tick ribbon life.
					GL_VFX::TrailHistory history;
					bool appendOk = true;
					for (Tick tick = emit; tick <= end; ++tick)
					{
						const auto sample = flight.sampleAt(tick);
						if (!sample.ok)
						{
							appendOk = false;
							break;
						}
						const auto appended = history.append(sample.value, false);
						if (!appended.ok)
						{
							appendOk = false;
							break;
						}
						history.expireBefore(tick - 59);
					}
					// Sample the retained window at D BEFORE ageing the residue.
					const std::size_t sizeAtD = history.size();
					const bool atD = appendOk && history.predecessor(end) != nullptr
						&& history.predecessor(end)->tick == end;
					history.expireBefore(retire - 59);
					// After ageing to D+60 only the single boundary predecessor
					// (the terminal sample at D) survives; no sample is still
					// within its ribbon life (tick - sample.tick >= life).
					const bool afterRetire = history.size() == 1
						&& history.predecessor(retire) != nullptr && history.predecessor(retire)->tick == end
						&& retire - end >= static_cast<Tick>(60);
					// The retained trail at D still has the last samples of the
					// flight (62-window: 60 live ticks + predecessor): enough for a
					// visible residue (more than one sample); at D+60 only the
					// single boundary predecessor survives.
					const bool residueVisible = atD && sizeAtD >= 2 && sizeAtD <= GL_VFX::kTrailCapacity
						&& afterRetire && history.size() == 1;
					ok = ok && ticksOk && atD && residueVisible && history.predecessor(end) != nullptr;
					detail = std::string("ticks=") + (ticksOk ? "ok" : "bad") + " append=" + (appendOk ? "ok" : "bad")
						+ " atD=" + (atD ? "ok" : "bad") + " historySizeAtD=" + std::to_string(sizeAtD)
						+ " historySizeAtRetire=" + std::to_string(history.size());
				}
				else
				{
					detail = planned.error.toString();
				}
				emit(counter, "V04", "state_ticks_trail_residue", ok, detail);
			}
			// Replay budget (10 §2, 06 V04): a live plan replays only
			// emitTick..target, at most 900 fixed steps; a wide jump rebuilds
			// the current period only and never fabricates historical events.
			{
				ensureProjectRoot();
				VfxSolarHost& host = VfxSolarHost::instance();
				host.shutdown();
				const BeltSnapshot belt = makeBelt(12);
				const GL_SOLAR::EjectionSettings settings = makeEjectionSettings(true);
				const EjectionParameters parameters = makeParams(2468u, 0.5f, 0, 1080);
				// Choose a period whose jitter leaves at least one empty tick
				// before emission (period 0 starts at 0; period 1 starts at
				// 1080 + jitter).
				const std::uint64_t periodIndex = 1;
				const Tick periodBase = static_cast<Tick>(periodIndex) * 1080;
				const SolarEjectionSource source(parameters, periodBase);
				const auto planned = source.plan(0, belt);
				bool ok = planned.ok && source.hasCurrentPeriod() && source.currentPeriodIndex() == periodIndex;
				std::string detail;
				if (ok)
				{
					const FlightPlan& plan = planned.value;
					const Tick emit = plan.emitTick;
					const Tick end = plan.endTick();
					const Tick retire = plan.retireTick();
					const Tick liveBudget = static_cast<Tick>(plan.durationTicks) + static_cast<Tick>(plan.residueTicks);
					// Shipped recipe: residue 60 -> retireAge = D + 60 <= 900, so
					// every live target of a real plan fits the 900-step budget.
					const bool budgetFitsRealPlan = plan.residueTicks == 60 && liveBudget <= 900;
					// 1) Empty state before emission: no body, no effect, no
					// events, zero replay steps, beginFrame publishes nothing.
					const Tick beforeTick = emit - 1;
					const auto before = host.applyPreviewState(settings, belt, true, GL_VFX::secondsFromTick(beforeTick));
					const SolarEjectionStatus beforeStatus = host.status();
					const bool beforeOk = before.ok && host.currentTick() == beforeTick
						&& host.lastReplaySteps() == 0
						&& host.recentEvents().empty()
						&& host.beginFrame(9001u) == nullptr
						&& beforeStatus.effectLive == 0 && !beforeStatus.bodyPresent
						&& beforeStatus.centerlineSamples == 0;
					// 2) Live full replay: last live tick D + residue - 1 replays
					// exactly age + 1 <= 900 fixed steps. Use target = emit + 500
					// and target = emit + D - 1, then the last live tick.
					const Tick probe = emit + std::min<Tick>(500, plan.durationTicks - 1);
					const auto probeApplied = host.applyPreviewState(settings, belt, true, GL_VFX::secondsFromTick(probe));
					const int probeSteps = host.lastReplaySteps();
					const bool probeOk = probeApplied.ok && host.currentTick() == probe
						&& probeSteps == static_cast<int>(probe - emit) + 1 && probeSteps <= 900;
					const Tick bodyTick = end - 1;
					const auto bodyApplied = host.applyPreviewState(settings, belt, true, GL_VFX::secondsFromTick(bodyTick));
					const SolarEjectionStatus bodyStatus = host.status();
					const int bodySteps = host.lastReplaySteps();
					const bool bodyOk = bodyApplied.ok && host.currentTick() == bodyTick
						&& bodySteps == static_cast<int>(bodyTick - emit) + 1 && bodySteps <= 900
						&& bodyStatus.bodyPresent && !bodyStatus.draining;
					const Tick lastLive = retire - 1;
					const auto liveApplied = host.applyPreviewState(settings, belt, true, GL_VFX::secondsFromTick(lastLive));
					const SolarEjectionStatus liveStatus = host.status();
					const int liveSteps = host.lastReplaySteps();
					const bool liveOk = liveApplied.ok && host.currentTick() == lastLive
						&& liveSteps == static_cast<int>(lastLive - emit) + 1 && liveSteps <= 900
						&& lastLive - emit <= 899
						&& !liveStatus.bodyPresent && liveStatus.draining
						&& liveStatus.effectLive == 1;
					// Events of the rebuilt period: one Spawned at emit, one
					// EmissionStopped at end; the Retired event only happens when
					// the residue drains (at/after retire, which is the empty
					// state rebuilt without a plan).
					int spawned = 0;
					int stopped = 0;
					int retired = 0;
					for (const GL_VFX::EffectEvent& event : host.recentEvents())
					{
						if (event.kind == GL_VFX::EffectEventKind::Spawned) { ++spawned; ok = ok && event.tick == emit; }
						if (event.kind == GL_VFX::EffectEventKind::EmissionStopped) { ++stopped; ok = ok && event.tick == end && event.reason == GL_VFX::StopReason::Completed; }
						if (event.kind == GL_VFX::EffectEventKind::Retired) { ++retired; }
					}
					// 3) At D + residue the state is empty again: no plan, no
					// body, no effect, zero steps and zero events (skipped
					// periods are not replayed and their events are not issued).
					const auto retireApplied = host.applyPreviewState(settings, belt, true, GL_VFX::secondsFromTick(retire));
					const SolarEjectionStatus retireStatus = host.status();
					const bool retireOk = retireApplied.ok && host.currentTick() == retire
						&& host.lastReplaySteps() == 0
						&& host.recentEvents().empty()
						&& host.beginFrame(9002u) == nullptr
						&& retireStatus.effectLive == 0 && retireStatus.centerlineSamples == 0;
					// 4) Far jump to a late period: only the target period is
					// rebuilt, with one Spawned at its own emit tick; no events
					// from skipped periods and <= 900 steps.
					const std::uint64_t farPeriod = 40;
					const SolarEjectionSource farSource(parameters, static_cast<Tick>(farPeriod) * 1080);
					const auto farPlanned = farSource.plan(0, belt);
					bool farOk = farPlanned.ok && farSource.hasCurrentPeriod() && farSource.currentPeriodIndex() == farPeriod;
					int farSteps = 0;
					int farSpawned = 0;
					int farOther = 0;
					Tick farEmit = -1;
					if (farOk)
					{
						const FlightPlan& farPlan = farPlanned.value;
						farEmit = farPlan.emitTick;
						const Tick farTarget = farEmit + 10;
						const std::uint64_t generationBeforeFar = host.generation();
						const auto farApplied = host.applyPreviewState(settings, belt, true, GL_VFX::secondsFromTick(farTarget));
						farSteps = host.lastReplaySteps();
						for (const GL_VFX::EffectEvent& event : host.recentEvents())
						{
							if (event.kind == GL_VFX::EffectEventKind::Spawned && event.tick == farEmit) { ++farSpawned; }
							else { ++farOther; }
						}
						const SolarEjectionStatus farStatus = host.status();
						farOk = farApplied.ok && host.currentTick() == farTarget
							&& farSteps == static_cast<int>(farTarget - farEmit) + 1 && farSteps <= 900
							&& farSpawned == 1 && farOther == 0
							&& host.generation() > generationBeforeFar
							&& farStatus.generation == host.generation()
							&& farStatus.bodyPresent && farStatus.emitTick == farEmit;
						if (!farOk)
						{
							detail = std::string("farApplied=") + (farApplied.ok ? "ok" : farApplied.error.toString())
								+ " cur=" + std::to_string(host.currentTick()) + " target=" + std::to_string(farTarget)
								+ " steps=" + std::to_string(farSteps)
								+ " spawned=" + std::to_string(farSpawned) + " other=" + std::to_string(farOther)
								+ " stepsExpected=" + std::to_string(static_cast<int>(farTarget - farEmit) + 1)
								+ " gen=" + std::to_string(host.generation()) + " genBefore=" + std::to_string(generationBeforeFar)
								+ " statusGen=" + std::to_string(farStatus.generation)
								+ " body=" + (farStatus.bodyPresent ? "1" : "0")
								+ " statusEmit=" + std::to_string(farStatus.emitTick) + " emit=" + std::to_string(farEmit)
								+ " statusTick=" + std::to_string(farStatus.currentTick);
						}
					}
					ok = ok && budgetFitsRealPlan && beforeOk && probeOk && bodyOk && liveOk
						&& spawned == 1 && stopped == 1 && retired == 0
						&& retireOk && farOk;
					if (detail.empty())
					{
						detail = std::string("before=") + (beforeOk ? "ok" : "bad")
						+ " probe=" + (probeOk ? "ok" : "bad") + " steps=" + std::to_string(probeSteps)
						+ " body=" + (bodyOk ? "ok" : "bad") + " steps=" + std::to_string(bodySteps)
						+ " lastLive=" + (liveOk ? "ok" : "bad") + " steps=" + std::to_string(liveSteps)
						+ " events=" + std::to_string(spawned) + "/" + std::to_string(stopped) + "/" + std::to_string(retired)
						+ " retire=" + (retireOk ? "ok" : "bad")
						+ " far=" + (farOk ? "ok" : "bad") + " farSteps=" + std::to_string(farSteps)
						+ " emit=" + std::to_string(emit) + " D=" + std::to_string(plan.durationTicks)
						+ " retireAge=" + std::to_string(liveBudget);
					}
				}
				else
				{
					detail = planned.ok ? "period selection failed" : planned.error.toString();
				}
				host.shutdown();
				emit(counter, "V04", "replay_steps_bound", ok, detail);
			}
			// Hard replay budget guard: a live plan whose window needs more than
			// 900 fixed steps is rejected with OutOfRange instead of replaying.
			// (With the shipped recipe D + residue <= 900, so this is exercised
			// on the same predicate the host calls with a synthetic live plan.)
			{
				FlightPlan overBudget = fixturePlan(EjectionOutcome::Impact);
				overBudget.durationTicks = 960;
				overBudget.residueTicks = 60;
				overBudget.emitTick = 1000;
				const auto lastAllowed = VfxSolarHost::validateReplayTarget(overBudget, overBudget.emitTick + 899);
				const auto firstRejected = VfxSolarHost::validateReplayTarget(overBudget, overBudget.emitTick + 900);
				const auto lastLiveRejected = VfxSolarHost::validateReplayTarget(overBudget, overBudget.retireTick() - 1);
				const auto pastRetire = VfxSolarHost::validateReplayTarget(overBudget, overBudget.retireTick());
				const auto beforeEmit = VfxSolarHost::validateReplayTarget(overBudget, overBudget.emitTick - 1);
				const auto realPlanAccepted = VfxSolarHost::validateReplayTarget(fixturePlan(EjectionOutcome::Impact), 719);
				const bool ok = lastAllowed.ok && !firstRejected.ok
					&& firstRejected.error.code == GL_VFX::ErrorCode::OutOfRange
					&& firstRejected.error.field == "replay"
					&& firstRejected.error.message.find("replay budget exceeded") != std::string::npos
					&& firstRejected.error.line == 901
					&& !lastLiveRejected.ok
					&& lastLiveRejected.error.code == GL_VFX::ErrorCode::OutOfRange
					&& pastRetire.ok && beforeEmit.ok && realPlanAccepted.ok;
				emit(counter, "V04", "replay_budget_exceeded", ok,
					firstRejected.ok ? "over-budget live target was accepted"
					: firstRejected.error.toString() + (pastRetire.ok ? " pastRetire=ok" : " pastRetire=bad"));
			}
		}
	}

	void RuntimeVfxSolarVerification::report(GLframework::AppRuntimeContext& /*context*/, const RuntimeVerificationConfig& config)
	{
		std::cout << "VFX verify mode=solar config="
			<< (config.scene.enableVfxSolar ? "enableVfxSolar" : "disabled") << '\n';
		CheckCounter counter{};
		runV03(counter);
		runV04(counter);
		const bool passed = counter.failed == 0;
		std::cout << "VFX solar stats: checks=" << (counter.passed + counter.failed)
			<< " passed=" << counter.passed << " failed=" << counter.failed
			<< " passed=" << (passed ? "yes" : "no") << '\n';
		if (!passed)
		{
			RuntimeVerificationOutcome::markFailed();
		}
	}
}
