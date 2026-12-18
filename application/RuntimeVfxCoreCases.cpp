// VFX effect system — core-layer verification cases (06-verification V02 core
// and V06 core parts).
//
// Every case drives the real EffectWorld / VfxSession headlessly and prints
// exactly one line:
//     VFX check id=V02 case=hz passed=yes
// A failing case prints passed=no and appends a detailed reason to |detail|.
// Nothing here touches GL, the scene tree or the renderer.

#include "application/RuntimeVfxCoreCases.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "application/VfxSession.h"
#include "engine/serialization/ProjectPaths.h"
#include "engine/vfx/EffectRecipe.h"
#include "engine/vfx/EffectWorld.h"
#include "engine/vfx/RecipeStore.h"
#include "engine/vfx/VfxTypes.h"

namespace GL_RUNTIME
{
	namespace
	{
		using namespace GL_VFX;
		using GLengine::Serialization::ProjectPaths;
		using GLengine::Serialization::ProjectRootSource;

		// Collects the first failure reason of one case; empty == passed.
		class Checker
		{
		public:
			void require(bool condition, const std::string& message)
			{
				if (!condition && mFailure.empty())
				{
					mFailure = message;
				}
			}
			bool passed() const { return mFailure.empty(); }
			const std::string& failure() const { return mFailure; }

		private:
			std::string mFailure;
		};

		// ------------------------------------------------------------------
		// Deterministic source samples and recipes used by the cases.
		// ------------------------------------------------------------------

		// Smooth, finite world path: the sample only depends on the tick, so a
		// replayed tick produces the same source data.
		Sample sampleAt(Tick tick)
		{
			const double t = static_cast<double>(tick) / 60.0;
			Sample sample{};
			sample.tick = tick;
			sample.worldPosition = Vec3(3.0 * std::cos(0.5 * t), 1.5 * std::sin(0.7 * t), 0.25 * t);
			sample.velocity = Vec3(-1.5 * std::sin(0.5 * t), 1.05 * std::cos(0.7 * t), 0.25);
			sample.arcLength = 0.3 * t;
			sample.segmentId = 1;
			return sample;
		}

		SourceFrame frameFor(const EffectId& id, Tick tick)
		{
			SourceFrame frame{};
			frame.id = id;
			frame.sample = sampleAt(tick);
			frame.emitterKey = "verify:emitter";
			return frame;
		}

		// core + ribbon + sparks: exercises particle identity, age, trail history
		// and the core state in the same snapshot.
		std::shared_ptr<const EffectRecipe> makeFullRecipe()
		{
			EffectRecipe recipe{};
			recipe.version = kEffectRecipeVersion;
			recipe.id = "verify-full";
			recipe.intensity = 2.0f;
			recipe.color.keys = { { 0.0f, Vec3{ 1.0, 0.8, 0.4 } }, { 1.0f, Vec3{ 1.0, 0.1, 0.01 } } };
			recipe.radiance.keys = { { 0.0f, 1.0f }, { 1.0f, 0.0f } };
			recipe.width.keys = { { 0.0f, 1.0f }, { 1.0f, 0.0f } };
			recipe.hasWidth = true;
			CoreConfig core{};
			core.diameter = 1.2f;
			core.minPixels = 1.0f;
			core.maxPixels = 48.0f;
			recipe.core = core;
			RibbonConfig ribbon{};
			ribbon.lifeTicks = 45;
			ribbon.maxPoints = 48;
			ribbon.width = 1.5f;
			ribbon.minPixels = 1.0f;
			ribbon.outerWidth = 0.0f;
			ribbon.outerGain = 0.0f;
			ribbon.noise = 0.0f;
			recipe.ribbon = ribbon;
			SparksConfig sparks{};
			sparks.rate = 30.0f;
			sparks.capacity = 64;
			sparks.lifeMin = 20;
			sparks.lifeMax = 30;
			sparks.diameter = 0.15f;
			sparks.inheritVelocity = 0.2f;
			sparks.damping = 0.9f;
			sparks.speedMin = 1.0f;
			sparks.speedMax = 2.5f;
			recipe.sparks = sparks;
			return std::make_shared<const EffectRecipe>(recipe);
		}

		// Core only: Drain retires immediately (no residual particles / trail).
		std::shared_ptr<const EffectRecipe> makeCoreOnlyRecipe()
		{
			EffectRecipe recipe{};
			recipe.version = kEffectRecipeVersion;
			recipe.id = "verify-core";
			recipe.intensity = 1.0f;
			recipe.color.keys = { { 0.0f, Vec3{ 1.0, 1.0, 1.0 } }, { 1.0f, Vec3{ 1.0, 0.5, 0.25 } } };
			recipe.radiance.keys = { { 0.0f, 1.0f }, { 1.0f, 0.0f } };
			CoreConfig core{};
			core.diameter = 1.0f;
			recipe.core = core;
			return std::make_shared<const EffectRecipe>(recipe);
		}

		// Sparks only (no ribbon, no core), one particle per tick at rate 60.
		std::shared_ptr<const EffectRecipe> makeSparksRecipe(int capacity, float rate, int lifeMin, int lifeMax)
		{
			EffectRecipe recipe{};
			recipe.version = kEffectRecipeVersion;
			recipe.id = "verify-sparks";
			recipe.intensity = 1.0f;
			recipe.color.keys = { { 0.0f, Vec3{ 1.0, 0.8, 0.4 } }, { 1.0f, Vec3{ 1.0, 0.1, 0.01 } } };
			recipe.radiance.keys = { { 0.0f, 1.0f }, { 1.0f, 0.0f } };
			SparksConfig sparks{};
			sparks.rate = rate;
			sparks.capacity = capacity;
			sparks.lifeMin = lifeMin;
			sparks.lifeMax = lifeMax;
			sparks.diameter = 0.1f;
			sparks.inheritVelocity = 0.0f;
			sparks.damping = 0.9f;
			sparks.speedMin = 0.5f;
			sparks.speedMax = 1.0f;
			recipe.sparks = sparks;
			return std::make_shared<const EffectRecipe>(recipe);
		}

		// Inline copy of the fixed point-sparks sample (same values as
		// Content/VFX/point-sparks.vfx). Only used when the real recipe file
		// cannot be resolved, and reported on the VFX info line.
		std::shared_ptr<const EffectRecipe> makePointSparksInline()
		{
			EffectRecipe recipe{};
			recipe.version = kEffectRecipeVersion;
			recipe.id = "point-sparks";
			recipe.intensity = 2.5f;
			recipe.color.keys = { { 0.0f, Vec3{ 1.0, 0.7, 0.3 } }, { 1.0f, Vec3{ 1.0, 0.12, 0.01 } } };
			recipe.radiance.keys = { { 0.0f, 1.0f }, { 1.0f, 0.0f } };
			SparksConfig sparks{};
			sparks.rate = 60.0f;
			sparks.capacity = 64;
			sparks.lifeMin = 30;
			sparks.lifeMax = 30;
			sparks.diameter = 0.2f;
			sparks.inheritVelocity = 0.0f;
			sparks.damping = 0.97f;
			sparks.speedMin = 1.0f;
			sparks.speedMax = 2.0f;
			recipe.sparks = sparks;
			return std::make_shared<const EffectRecipe>(recipe);
		}

		// Loads the fixed sample through the real RecipeStore. When no project
		// root is initialized (or the initialized root has no Content/VFX), walk
		// up from the current directory looking for Content/VFX/point-sparks.vfx
		// and initialize the root there; when nothing is found, return the inline
		// copy and report the reason through |note|.
		std::shared_ptr<const EffectRecipe> loadPointSparks(std::string& source, std::string& note)
		{
			namespace fs = std::filesystem;
			const std::string virtualPath = "game:/Content/VFX/point-sparks.vfx";
			const fs::path relativeRecipe = fs::path("Content") / "VFX" / "point-sparks.vfx";

			auto rootHasRecipe = [&relativeRecipe]() -> bool
			{
				ProjectPaths& paths = ProjectPaths::instance();
				if (!paths.isInitialized() || paths.root().empty())
				{
					return false;
				}
				std::error_code ec;
				return fs::is_regular_file(fs::path(paths.root()) / relativeRecipe, ec);
			};

			if (!rootHasRecipe())
			{
				std::error_code ec;
				fs::path directory = fs::current_path(ec);
				if (!ec)
				{
					for (int depth = 0; depth < 8; ++depth)
					{
						std::error_code probeError;
						if (fs::is_regular_file(directory / relativeRecipe, probeError))
						{
							std::string initError;
							if (ProjectPaths::instance().initializeForRoot(directory.string(), ProjectRootSource::MarkerFile, &initError))
							{
								break;
							}
							note = "initializeForRoot('" + directory.string() + "') failed: " + initError;
							break;
						}
						const fs::path parent = directory.parent_path();
						if (parent.empty() || parent == directory)
						{
							break;
						}
						directory = parent;
					}
				}
			}

			RecipeStore store;
			const Result<EffectKey> loaded = store.load(virtualPath);
			if (loaded)
			{
				std::shared_ptr<const EffectRecipe> recipe = store.find(loaded.value);
				if (recipe)
				{
					source = virtualPath;
					return recipe;
				}
				note = "RecipeStore::find returned null after loading " + virtualPath;
			}
			else
			{
				note = "RecipeStore::load(" + virtualPath + ") failed: " + loaded.error.toString();
			}
			for (char& ch : note)
			{
				if (ch == '\n' || ch == '\r')
				{
					ch = ' ';
				}
			}
			source = "inline-fallback";
			return makePointSparksInline();
		}

		// ------------------------------------------------------------------
		// Snapshot / event signatures: exact comparison of every simulation
		// output (floats printed in hexfloat so equal bits compare equal).
		// ------------------------------------------------------------------

		std::string vecSignature(const Vec3& v)
		{
			std::ostringstream out;
			out << std::hexfloat << v.x << ',' << v.y << ',' << v.z;
			return out.str();
		}

		// Session generation is deliberately left out: a seek rebuilds the same
		// state in a new generation and must compare equal to the straight run.
		std::string snapshotSignature(const WorldSnapshot& snapshot)
		{
			std::ostringstream out;
			out << std::hexfloat;
			out << "tick=" << snapshot.tick << " next=" << snapshot.nextTick << " init=" << snapshot.initialized << '\n';
			for (const EffectSnapshot& effect : snapshot.effects)
			{
				out << "E slot=" << effect.id.slot << " slotGen=" << effect.id.slotGeneration
					<< " ord=" << effect.effectOrdinal << " key=" << effect.emitterKey
					<< " start=" << effect.startTick << " stop=" << effect.stopTick << " seed=" << effect.seed
					<< " td=" << static_cast<int>(effect.timeDomain) << " int=" << effect.intensity
					<< " scale=" << effect.spatialScale << " started=" << effect.started
					<< " draining=" << effect.draining << " core=" << effect.coreActive
					<< " corePos=" << vecSignature(effect.corePosition) << " coreR=" << effect.coreRadius
					<< " coreAge=" << effect.coreAgeNormalized << " coreEmit=" << effect.coreEmitScale
					<< " coreRad=" << effect.coreRadianceScale << " hasSample=" << effect.hasSample
					<< " sampleTick=" << effect.sampleTick << " samplePos=" << vecSignature(effect.samplePosition)
					<< " sampleVel=" << vecSignature(effect.sampleVelocity)
					<< " emitted=" << effect.emittedParticles << " dropped=" << effect.droppedParticles << '\n';
				for (const CenterlinePoint& point : effect.centerline)
				{
					out << "  C tick=" << point.tick << " pos=" << vecSignature(point.position)
						<< " vel=" << vecSignature(point.velocity) << " arc=" << point.arcLength
						<< " seg=" << point.segmentId << " emit=" << point.emitScale
						<< " rad=" << point.radianceScale << '\n';
				}
				for (const ParticleSnapshot& particle : effect.particles)
				{
					out << "  P idx=" << particle.particleIndex << " birth=" << particle.birthTick
						<< " life=" << particle.lifeTicks << " pos=" << vecSignature(particle.position)
						<< " vel=" << vecSignature(particle.velocity) << " r=" << particle.radius
						<< " emit=" << particle.emitScale << " rad=" << particle.radianceScale
						<< " age=" << particle.ageNormalized << '\n';
				}
			}
			out << "stats live=" << snapshot.stats.liveEffects << " active=" << snapshot.stats.activeEffects
				<< " emitting=" << snapshot.stats.emittingEffects << " draining=" << snapshot.stats.drainingEffects
				<< " liveP=" << snapshot.stats.liveParticles << " emittedP=" << snapshot.stats.emittedParticles
				<< " droppedP=" << snapshot.stats.droppedParticles << " retired=" << snapshot.stats.retiredEffects
				<< " events=" << snapshot.stats.eventCount << '\n';
			return out.str();
		}

		// Kind, tick, slot identity and reason of every event, in order.
		std::string eventSignature(const std::vector<EffectEvent>& events)
		{
			std::ostringstream out;
			for (const EffectEvent& event : events)
			{
				out << effectEventKindName(event.kind) << '@' << event.tick << '/'
					<< event.id.slot << '.' << event.id.slotGeneration << '/'
					<< stopReasonName(event.reason) << ';';
			}
			return out.str();
		}

		// ------------------------------------------------------------------
		// Scripted SourceProvider for VfxSession cases.
		//   * spawns one effect at |spawnTick| with |seed|;
		//   * feeds sampleAt(tick) every tick while the effect is live;
		//   * requests a stop at |stopTick| (after that tick's step) when >= 0;
		//   * supports seek only when |seekStart| >= 0 (full replay from there).
		// ------------------------------------------------------------------
		class ScriptedProvider : public SourceProvider
		{
		public:
			ScriptedProvider(std::shared_ptr<const EffectRecipe> recipe, std::uint32_t seed, Tick spawnTick,
				Tick stopTick = -1, StopMode stopMode = StopMode::Drain, StopReason stopReason = StopReason::Completed,
				Tick seekStart = -1)
				: mRecipe(std::move(recipe))
				, mSeed(seed)
				, mSpawnTick(spawnTick)
				, mStopTick(stopTick)
				, mStopMode(stopMode)
				, mStopReason(stopReason)
				, mSeekStart(seekStart)
			{
			}

			std::vector<EffectDesc> spawnsAt(Tick tick) override
			{
				std::vector<EffectDesc> spawns;
				if (!mSpawned && mRecipe && tick == mSpawnTick)
				{
					EffectDesc desc{};
					desc.recipe = mRecipe;
					desc.key.path = "game:/Content/VFX/point-sparks.vfx";
					desc.key.version = "v1";
					desc.key.fingerprint = "verify";
					desc.seed = mSeed;
					desc.startTick = tick;
					desc.emitterKey = "verify:emitter";
					spawns.push_back(std::move(desc));
				}
				return spawns;
			}

			Result<std::vector<SourceFrame>> sourcesAt(Tick tick) override
			{
				std::vector<SourceFrame> frames;
				if (mHasId && tick >= mSpawnTick && !mStopRequested)
				{
					SourceFrame frame{};
					frame.id = mId;
					frame.sample = sampleAt(tick);
					frame.emitterKey = "verify:emitter";
					frames.push_back(frame);
				}
				return Result<std::vector<SourceFrame>>::success(std::move(frames));
			}

			void onEffectSpawned(const EffectId& id, const EffectDesc& /*desc*/) override
			{
				mId = id;
				mHasId = true;
				mSpawned = true;
				mSpawnCount += 1;
			}

			void onAfterStep(Tick tick, std::vector<StopRequest>& stops) override
			{
				if (mHasId && !mStopRequested && mStopTick >= 0 && tick >= mStopTick)
				{
					StopRequest request{};
					request.id = mId;
					request.mode = mStopMode;
					request.reason = mStopReason;
					stops.push_back(request);
					mStopRequested = true;
				}
			}

			void onEvents(const std::vector<EffectEvent>& events) override
			{
				mEvents.insert(mEvents.end(), events.begin(), events.end());
			}

			bool supportsSeek() const override { return mSeekStart >= 0; }

			Result<Tick> seekStartTick(Tick /*target*/) const override
			{
				if (mSeekStart < 0)
				{
					return Result<Tick>::failure(makeError(ErrorCode::SeekUnsupported, "provider", "seek", "no history to rebuild from"));
				}
				return Result<Tick>::success(mSeekStart);
			}

			void onSeekStart() override
			{
				mSpawned = false;
				mHasId = false;
				mStopRequested = false;
				mId = EffectId{};
			}

			void onAdopted(std::uint64_t generation, Tick currentTick) override
			{
				mAdoptedGeneration = generation;
				mAdoptedTick = currentTick;
				mAdoptCount += 1;
			}

			const EffectId& id() const { return mId; }
			bool hasId() const { return mHasId; }
			const std::vector<EffectEvent>& events() const { return mEvents; }
			std::uint64_t adoptCount() const { return mAdoptCount; }
			std::uint64_t adoptedGeneration() const { return mAdoptedGeneration; }
			Tick adoptedTick() const { return mAdoptedTick; }
			int spawnCount() const { return mSpawnCount; }

		private:
			std::shared_ptr<const EffectRecipe> mRecipe;
			std::uint32_t mSeed{ 0 };
			Tick mSpawnTick{ 0 };
			Tick mStopTick{ -1 };
			StopMode mStopMode{ StopMode::Drain };
			StopReason mStopReason{ StopReason::Completed };
			Tick mSeekStart{ -1 };
			EffectId mId{};
			bool mHasId{ false };
			bool mSpawned{ false };
			bool mStopRequested{ false };
			int mSpawnCount{ 0 };
			std::uint64_t mAdoptCount{ 0 };
			std::uint64_t mAdoptedGeneration{ 0 };
			Tick mAdoptedTick{ -1 };
			std::vector<EffectEvent> mEvents;
		};

		// ------------------------------------------------------------------
		// Case driver: prints the check line and collects failure details.
		// ------------------------------------------------------------------
		template <typename Fn>
		void runCase(const std::string& id, const std::string& name, Fn&& body, std::string& detail, int& failures)
		{
			Checker checker;
			body(checker);
			const bool passed = checker.passed();
			std::cout << "VFX check id=" << id << " case=" << name << " passed=" << (passed ? "yes" : "no") << '\n';
			if (!passed)
			{
				++failures;
				detail += "[" + id + "/" + name + "] " + checker.failure() + "\n";
			}
		}

		// ------------------------------------------------------------------
		// V02 core: 30/60/144 Hz, pause, repeated tick, Drain, Immediate,
		// slot reuse, pool full, events once, session adapter and seek.
		// ------------------------------------------------------------------

		void caseHz(Checker& check)
		{
			const std::shared_ptr<const EffectRecipe> recipe = makeFullRecipe();
			const char* rateNames[3] = { "30Hz", "60Hz", "144Hz" };
			std::string signatures[3];

			for (int run = 0; run < 3; ++run)
			{
				VfxSession session;
				PreparedVfx prepared{};
				session.adopt(std::move(prepared), 1);
				ScriptedProvider provider(recipe, 777u, 0);

				if (run == 0)
				{
					// 30 Hz: two simulation ticks per frame.
					for (int frame = 0; frame < 30; ++frame)
					{
						const Tick target = static_cast<Tick>((frame + 1) * 2);
						const Result<void> advanced = session.advanceTo(target, provider);
						if (!advanced)
						{
							check.require(false, std::string(rateNames[run]) + " advanceTo(" + std::to_string(target) + ") failed: " + advanced.error.toString());
							return;
						}
					}
				}
				else if (run == 1)
				{
					// 60 Hz: one simulation tick per frame.
					for (int frame = 0; frame < 60; ++frame)
					{
						const Tick target = static_cast<Tick>(frame + 1);
						const Result<void> advanced = session.advanceTo(target, provider);
						if (!advanced)
						{
							check.require(false, std::string(rateNames[run]) + " advanceTo(" + std::to_string(target) + ") failed: " + advanced.error.toString());
							return;
						}
					}
				}
				else
				{
					// 144 Hz: fixed accumulator; a frame advances 0 or 1 tick.
					for (int frame = 0; frame < 144; ++frame)
					{
						const Tick target = static_cast<Tick>((frame + 1) * 60 / 144);
						if (target <= session.currentTick())
						{
							continue;
						}
						const Result<void> advanced = session.advanceTo(target, provider);
						if (!advanced)
						{
							check.require(false, std::string(rateNames[run]) + " advanceTo(" + std::to_string(target) + ") failed: " + advanced.error.toString());
							return;
						}
					}
				}

				check.require(session.currentTick() == 60, std::string(rateNames[run]) + " must end at tick 60, got " + std::to_string(session.currentTick()));
				const WorldSnapshot snapshot = session.snapshot();
				check.require(snapshot.tick == 60, std::string(rateNames[run]) + " snapshot tick must be 60, got " + std::to_string(snapshot.tick));
				signatures[run] = snapshotSignature(snapshot);

				if (run == 1)
				{
					// Explicit invariants on the 60 Hz run: rate 30 -> one spark
					// every other tick (odd ticks 1..59) -> 30 emitted in total.
					check.require(snapshot.effects.size() == 1, "tick 60 must contain exactly one live effect");
					if (snapshot.effects.size() == 1)
					{
						const EffectSnapshot& effect = snapshot.effects[0];
						check.require(effect.coreActive, "the emitting effect must have an active core at tick 60");
						check.require(!effect.centerline.empty(), "the ribbon trail must be non-empty at tick 60");
						check.require(snapshot.stats.emittedParticles == 30, "rate 30 over 60 ticks must emit 30 particles, got " + std::to_string(snapshot.stats.emittedParticles));
						check.require(snapshot.stats.droppedParticles == 0, "capacity 64 must not drop particles, got " + std::to_string(snapshot.stats.droppedParticles));
						check.require(snapshot.stats.liveParticles > 0 && snapshot.stats.liveParticles < 30, "tick 60 must have some live and some expired particles, got " + std::to_string(snapshot.stats.liveParticles));
						check.require(effect.particles.size() == snapshot.stats.liveParticles, "particle records and liveParticles must agree");
						bool identityOk = true;
						bool ageOk = true;
						std::uint32_t previousIndex = 0;
						bool first = true;
						for (const ParticleSnapshot& particle : effect.particles)
						{
							if (particle.birthTick < 1 || particle.birthTick > 59 || (particle.birthTick % 2) == 0 || particle.lifeTicks < 20 || particle.lifeTicks > 30)
							{
								identityOk = false;
							}
							if (!first && particle.particleIndex <= previousIndex)
							{
								identityOk = false;
							}
							first = false;
							previousIndex = particle.particleIndex;
							const Tick age = 60 - particle.birthTick;
							const float expectedAge = std::min(1.0f, static_cast<float>(age) / static_cast<float>(particle.lifeTicks));
							if (std::fabs(particle.ageNormalized - expectedAge) > 1e-6f)
							{
								ageOk = false;
							}
						}
						check.require(identityOk, "tick 60 particles must be born on odd ticks 1..59 with life 20..30 and increasing particleIndex");
						check.require(ageOk, "tick 60 particle ages must equal clamp((60-birthTick)/lifeTicks, 0, 1)");
					}
				}
			}

			check.require(signatures[0] == signatures[1], "30 Hz and 60 Hz snapshots at tick 60 differ");
			check.require(signatures[1] == signatures[2], "60 Hz and 144 Hz snapshots at tick 60 differ");
		}

		void casePause(Checker& check)
		{
			const std::shared_ptr<const EffectRecipe> recipe = makeFullRecipe();

			// Continuous 60 Hz run: ticks 0..60.
			VfxSession continuous;
			continuous.adopt(PreparedVfx{}, 1);
			ScriptedProvider continuousProvider(recipe, 777u, 0);
			for (Tick tick = 0; tick <= 60; ++tick)
			{
				const Result<void> advanced = continuous.advanceTo(tick, continuousProvider);
				if (!advanced)
				{
					check.require(false, "continuous advanceTo(" + std::to_string(tick) + ") failed: " + advanced.error.toString());
					return;
				}
			}

			// Paused run: advance to tick 30, freeze frames for 100 frames without
			// advancing time, then continue to tick 60.
			VfxSession paused;
			paused.adopt(PreparedVfx{}, 1);
			ScriptedProvider pausedProvider(recipe, 777u, 0);
			for (Tick tick = 0; tick <= 30; ++tick)
			{
				const Result<void> advanced = paused.advanceTo(tick, pausedProvider);
				if (!advanced)
				{
					check.require(false, "paused advanceTo(" + std::to_string(tick) + ") failed: " + advanced.error.toString());
					return;
				}
			}

			const Tick tickBeforePause = paused.currentTick();
			const std::string stateBeforePause = snapshotSignature(paused.snapshot());
			const std::size_t eventsBeforePause = pausedProvider.events().size();
			for (std::uint64_t frame = 0; frame < 100; ++frame)
			{
				const FrameExtras extras = paused.freeze(1000 + frame);
				if (extras.snapshot == nullptr)
				{
					check.require(false, "freeze returned no snapshot while paused");
					return;
				}
				if (extras.snapshot->tick != tickBeforePause)
				{
					check.require(false, "freeze advanced the simulation while paused: tick " + std::to_string(extras.snapshot->tick));
					return;
				}
				if (extras.snapshot->stats.liveParticles == 0)
				{
					check.require(false, "frozen snapshot lost its particles while paused");
					return;
				}
			}
			check.require(paused.currentTick() == tickBeforePause, "pause changed currentTick from " + std::to_string(tickBeforePause) + " to " + std::to_string(paused.currentTick()));
			check.require(snapshotSignature(paused.snapshot()) == stateBeforePause, "pause drifted the world state");
			check.require(pausedProvider.events().size() == eventsBeforePause, "pause produced events");

			// Same frameId twice returns the very same frozen snapshot.
			const FrameExtras firstFreeze = paused.freeze(5000);
			const FrameExtras secondFreeze = paused.freeze(5000);
			check.require(firstFreeze.snapshot != nullptr && firstFreeze.snapshot == secondFreeze.snapshot && firstFreeze.snapshotOwner == secondFreeze.snapshotOwner,
				"freeze(same frameId) must return the same snapshot");
			check.require(paused.currentTick() == tickBeforePause, "freeze changed currentTick");

			for (Tick tick = 31; tick <= 60; ++tick)
			{
				const Result<void> advanced = paused.advanceTo(tick, pausedProvider);
				if (!advanced)
				{
					check.require(false, "paused advanceTo(" + std::to_string(tick) + ") failed: " + advanced.error.toString());
					return;
				}
			}
			check.require(paused.currentTick() == 60, "paused run must end at tick 60");
			check.require(snapshotSignature(paused.snapshot()) == snapshotSignature(continuous.snapshot()), "paused run and continuous run differ at tick 60");
			check.require(eventSignature(pausedProvider.events()) == eventSignature(continuousProvider.events()), "paused run and continuous run emitted different events");
		}

		void caseRepeatTick(Checker& check)
		{
			const std::shared_ptr<const EffectRecipe> recipe = makeFullRecipe();

			// Session: advanceTo(currentTick) is a no-op.
			VfxSession session;
			session.adopt(PreparedVfx{}, 1);
			ScriptedProvider provider(recipe, 5u, 0);
			for (Tick tick = 0; tick <= 20; ++tick)
			{
				const Result<void> advanced = session.advanceTo(tick, provider);
				if (!advanced)
				{
					check.require(false, "advanceTo(" + std::to_string(tick) + ") failed: " + advanced.error.toString());
					return;
				}
			}
			const std::string stateBefore = snapshotSignature(session.snapshot());
			const std::size_t eventsBefore = provider.events().size();
			for (int repeat = 0; repeat < 5; ++repeat)
			{
				const Result<void> again = session.advanceTo(20, provider);
				check.require(static_cast<bool>(again), "repeated advanceTo(currentTick) must succeed");
			}
			check.require(session.currentTick() == 20, "repeated advanceTo changed currentTick");
			check.require(snapshotSignature(session.snapshot()) == stateBefore, "repeated advanceTo changed the world state");
			check.require(provider.events().size() == eventsBefore, "repeated advanceTo produced events");

			// World: repeated and backwards ticks are rejected with NonMonotonic
			// and leave the previous state untouched; a missing source frame is
			// rejected with InvalidField.
			EffectWorld world;
			world.reset(1, 0);
			EffectDesc desc{};
			desc.recipe = recipe;
			desc.seed = 5u;
			desc.startTick = 0;
			desc.emitterKey = "verify:repeat";
			const Result<EffectId> spawned = world.spawn(desc);
			if (!spawned)
			{
				check.require(false, "spawn failed: " + spawned.error.toString());
				return;
			}
			const EffectId id = spawned.value;
			for (Tick tick = 0; tick <= 10; ++tick)
			{
				const Result<void> stepped = world.step(tick, { frameFor(id, tick) });
				if (!stepped)
				{
					check.require(false, "world.step(" + std::to_string(tick) + ") failed: " + stepped.error.toString());
					return;
				}
			}
			const std::string worldBefore = snapshotSignature(world.snapshot());
			const std::vector<SourceFrame> frameAt10 = { frameFor(id, 10) };

			const Result<void> repeated = world.step(10, frameAt10);
			check.require(!repeated && repeated.error.code == ErrorCode::NonMonotonic, "repeated world.step(tick) must fail with NonMonotonic");
			const Result<void> backwards = world.step(9, frameAt10);
			check.require(!backwards && backwards.error.code == ErrorCode::NonMonotonic, "backwards world.step(tick) must fail with NonMonotonic");
			const Result<void> missingSource = world.step(11, {});
			check.require(!missingSource && missingSource.error.code == ErrorCode::InvalidField, "missing source frame for an active effect must fail with InvalidField");
			check.require(snapshotSignature(world.snapshot()) == worldBefore, "a rejected step mutated the world state");
			check.require(world.nextTick() == 11, "a rejected step advanced nextTick");
		}

		void caseDrain(Checker& check)
		{
			// --- sparks only: residual particles fade out, retire at last birth + life
			{
				EffectWorld world;
				world.reset(1, 0);
				EffectDesc desc{};
				desc.recipe = makeSparksRecipe(64, 60.0f, 30, 30);
				desc.seed = 42u;
				desc.startTick = 0;
				desc.emitterKey = "verify:drain";
				const Result<EffectId> spawned = world.spawn(desc);
				if (!spawned)
				{
					check.require(false, "spawn failed: " + spawned.error.toString());
					return;
				}
				const EffectId id = spawned.value;
				for (Tick tick = 0; tick <= 10; ++tick)
				{
					const Result<void> stepped = world.step(tick, { frameFor(id, tick) });
					if (!stepped)
					{
						check.require(false, "step(" + std::to_string(tick) + ") failed: " + stepped.error.toString());
						return;
					}
				}

				const Result<void> stopped = world.stop(id, StopMode::Drain, StopReason::Completed);
				check.require(static_cast<bool>(stopped), "stop(Drain) failed: " + stopped.error.toString());
				const WorldSnapshot atStop = world.snapshot();
				check.require(atStop.effects.size() == 1, "Drain must keep the slot alive while particles remain");
				if (atStop.effects.size() == 1)
				{
					check.require(atStop.effects[0].draining, "Drain must mark the effect draining");
					check.require(!atStop.effects[0].coreActive, "Drain must switch the core off");
					check.require(atStop.effects[0].stopTick == 10, "Drain must record stopTick = last stepped tick (10), got " + std::to_string(atStop.effects[0].stopTick));
				}
				check.require(atStop.stats.liveParticles == 11, "Drain must keep the 11 residual particles, got " + std::to_string(atStop.stats.liveParticles));
				check.require(atStop.stats.emittedParticles == 11, "emitted count at tick 10 must be 11, got " + std::to_string(atStop.stats.emittedParticles));

				// Repeated Drain while draining: success, no duplicate events.
				const Result<void> repeatedDrain = world.stop(id, StopMode::Drain, StopReason::Completed);
				check.require(static_cast<bool>(repeatedDrain), "repeated Drain must succeed");
				const WorldSnapshot afterRepeatedDrain = world.snapshot();
				check.require(afterRepeatedDrain.stats.eventCount == atStop.stats.eventCount, "repeated Drain must not queue another event");

				// A draining slot must not receive a source sample.
				const Result<void> sourceWhileDraining = world.step(11, { frameFor(id, 11) });
				check.require(!sourceWhileDraining && sourceWhileDraining.error.code == ErrorCode::InvalidField, "a source frame for a draining effect must fail with InvalidField");
				check.require(world.nextTick() == 11, "a rejected source for a draining effect must not advance the tick");

				// Step to retirement: no new emission, particles age out, retire at 10 + 30 = 40.
				Tick retireTick = -1;
				for (Tick tick = 11; tick <= 60; ++tick)
				{
					const Result<void> stepped = world.step(tick, {});
					if (!stepped)
					{
						check.require(false, "step(" + std::to_string(tick) + ") after Drain failed: " + stepped.error.toString());
						return;
					}
					const WorldSnapshot snapshot = world.snapshot();
					if (snapshot.effects.empty())
					{
						retireTick = tick;
						break;
					}
					check.require(snapshot.effects[0].draining, "the slot must stay draining until retirement");
					check.require(snapshot.stats.emittedParticles == 11, "Drain must not emit new particles (tick " + std::to_string(tick) + ")");
					const std::uint64_t expectedLive = std::min<std::uint64_t>(11u, static_cast<std::uint64_t>(40 - tick));
					check.require(snapshot.stats.liveParticles == expectedLive, "live particles at tick " + std::to_string(tick) + " must be " + std::to_string(expectedLive) + ", got " + std::to_string(snapshot.stats.liveParticles));
				}
				check.require(retireTick == 40, "Drain must retire at tick 40 (last birth 10 + life 30), got " + std::to_string(retireTick));
				check.require(world.liveCount() == 0, "no live slot may remain after retirement");

				// Old handle is stale after retirement.
				const Result<void> staleStop = world.stop(id, StopMode::Drain, StopReason::Completed);
				check.require(!staleStop && staleStop.error.code == ErrorCode::StaleHandle, "stop on a retired handle must fail with StaleHandle");
				const Result<void> staleSource = world.step(41, { frameFor(id, 41) });
				check.require(!staleSource && staleSource.error.code == ErrorCode::StaleHandle, "a source frame with a retired handle must fail with StaleHandle");

				// Events: Spawned@0, EmissionStopped@10 (Completed), Retired@40 (Completed) — each once.
				const WorldSnapshot beforeDrain = world.snapshot();
				check.require(beforeDrain.events.size() == 3, "pending events must be exactly 3 (snapshot must not clear them), got " + std::to_string(beforeDrain.events.size()));
				VectorEventSink sink;
				world.drainEvents(sink);
				check.require(sink.events.size() == 3, "expected 3 drained events, got " + std::to_string(sink.events.size()));
				if (sink.events.size() == 3)
				{
					check.require(sink.events[0].kind == EffectEventKind::Spawned && sink.events[0].tick == 0, "event 1 must be Spawned at tick 0");
					check.require(sink.events[1].kind == EffectEventKind::EmissionStopped && sink.events[1].tick == 10 && sink.events[1].reason == StopReason::Completed, "event 2 must be EmissionStopped at tick 10 (Completed)");
					check.require(sink.events[2].kind == EffectEventKind::Retired && sink.events[2].tick == 40 && sink.events[2].reason == StopReason::Completed, "event 3 must be Retired at tick 40 (Completed)");
				}
				check.require(world.snapshot().events.empty(), "drainEvents must clear the pending queue");
				VectorEventSink secondSink;
				world.drainEvents(secondSink);
				check.require(secondSink.events.empty(), "a second drainEvents must yield nothing");
			}

			// --- core + ribbon + sparks: Drain keeps the residual trail, core off,
			//     retirement waits for the ribbon window (last sample 5 + life 45 = 50).
			{
				EffectWorld world;
				world.reset(1, 0);
				EffectDesc desc{};
				desc.recipe = makeFullRecipe();
				desc.seed = 7u;
				desc.startTick = 0;
				desc.emitterKey = "verify:drain-full";
				const Result<EffectId> spawned = world.spawn(desc);
				if (!spawned)
				{
					check.require(false, "full-recipe spawn failed: " + spawned.error.toString());
					return;
				}
				const EffectId id = spawned.value;
				for (Tick tick = 0; tick <= 5; ++tick)
				{
					const Result<void> stepped = world.step(tick, { frameFor(id, tick) });
					if (!stepped)
					{
						check.require(false, "full-recipe step(" + std::to_string(tick) + ") failed: " + stepped.error.toString());
						return;
					}
				}
				const Result<void> stopped = world.stop(id, StopMode::Drain, StopReason::Completed);
				check.require(static_cast<bool>(stopped), "full-recipe stop(Drain) failed");
				const WorldSnapshot atStop = world.snapshot();
				check.require(atStop.effects.size() == 1 && atStop.effects[0].draining && !atStop.effects[0].coreActive, "Drain must keep the effect draining with the core off");
				check.require(atStop.effects.size() == 1 && !atStop.effects[0].centerline.empty(), "Drain must keep the residual ribbon centerline");
				check.require(atStop.stats.liveParticles > 0, "Drain must keep the residual particles");

				Tick retireTick = -1;
				std::uint64_t lastTrailTick = 0;
				for (Tick tick = 6; tick <= 60; ++tick)
				{
					const Result<void> stepped = world.step(tick, {});
					if (!stepped)
					{
						check.require(false, "full-recipe step(" + std::to_string(tick) + ") after Drain failed: " + stepped.error.toString());
						return;
					}
					const WorldSnapshot snapshot = world.snapshot();
					if (snapshot.effects.empty())
					{
						retireTick = tick;
						break;
					}
					check.require(snapshot.effects[0].draining && !snapshot.effects[0].coreActive, "draining effect must stay draining with the core off");
					check.require(!snapshot.effects[0].centerline.empty(), "residual trail must remain visible until its life window ends");
					lastTrailTick = tick;
				}
				check.require(retireTick == 50, "full-recipe Drain must retire at tick 50 (last sample 5 + ribbon life 45), got " + std::to_string(retireTick));
				check.require(lastTrailTick == 49, "residual trail must be visible through tick 49, last visible tick was " + std::to_string(lastTrailTick));
				check.require(world.liveCount() == 0, "full-recipe Drain must leave no live slot after retirement");
			}
		}

		void caseImmediate(Checker& check)
		{
			const std::shared_ptr<const EffectRecipe> recipe = makeFullRecipe();

			// --- Immediate clears particles, trail and core at once.
			{
				EffectWorld world;
				world.reset(1, 0);
				EffectDesc desc{};
				desc.recipe = recipe;
				desc.seed = 99u;
				desc.startTick = 0;
				desc.emitterKey = "verify:immediate";
				const Result<EffectId> spawned = world.spawn(desc);
				if (!spawned)
				{
					check.require(false, "spawn failed: " + spawned.error.toString());
					return;
				}
				const EffectId id = spawned.value;
				for (Tick tick = 0; tick <= 5; ++tick)
				{
					const Result<void> stepped = world.step(tick, { frameFor(id, tick) });
					if (!stepped)
					{
						check.require(false, "step(" + std::to_string(tick) + ") failed: " + stepped.error.toString());
						return;
					}
				}
				const WorldSnapshot before = world.snapshot();
				check.require(before.effects.size() == 1 && before.stats.liveParticles > 0 && !before.effects[0].centerline.empty() && before.effects[0].coreActive,
					"precondition: live particles, trail and core before Immediate");

				const Result<void> stopped = world.stop(id, StopMode::Immediate, StopReason::Cancelled);
				check.require(static_cast<bool>(stopped), "stop(Immediate) failed: " + stopped.error.toString());
				const WorldSnapshot after = world.snapshot();
				check.require(after.effects.empty() && after.stats.liveEffects == 0 && after.stats.liveParticles == 0, "Immediate must clear the effect, particles and trail at once");
				check.require(after.stats.retiredEffects == 1, "Immediate must retire exactly once, got " + std::to_string(after.stats.retiredEffects));

				// Old handle is stale for stop and for source frames.
				const Result<void> staleStop = world.stop(id, StopMode::Drain, StopReason::Completed);
				check.require(!staleStop && staleStop.error.code == ErrorCode::StaleHandle, "stop after Immediate must fail with StaleHandle");
				const Result<void> staleSource = world.step(6, { frameFor(id, 6) });
				check.require(!staleSource && staleSource.error.code == ErrorCode::StaleHandle, "a source frame after Immediate must fail with StaleHandle");

				// Events: Spawned@0, EmissionStopped@5 (Cancelled), Retired@5 (Cancelled).
				const std::size_t pendingBefore = world.snapshot().events.size();
				check.require(pendingBefore == 3, "Immediate must queue exactly 3 events, got " + std::to_string(pendingBefore));
				VectorEventSink sink;
				world.drainEvents(sink);
				check.require(sink.events.size() == 3, "expected 3 drained events, got " + std::to_string(sink.events.size()));
				if (sink.events.size() == 3)
				{
					check.require(sink.events[0].kind == EffectEventKind::Spawned && sink.events[0].tick == 0, "event 1 must be Spawned at tick 0");
					check.require(sink.events[1].kind == EffectEventKind::EmissionStopped && sink.events[1].tick == 5 && sink.events[1].reason == StopReason::Cancelled, "event 2 must be EmissionStopped at tick 5 (Cancelled)");
					check.require(sink.events[2].kind == EffectEventKind::Retired && sink.events[2].tick == 5 && sink.events[2].reason == StopReason::Cancelled, "event 3 must be Retired at tick 5 (Cancelled)");
				}
				VectorEventSink secondSink;
				world.drainEvents(secondSink);
				check.require(secondSink.events.empty(), "a second drainEvents must yield nothing");
			}

			// --- Drain can be upgraded to Immediate: no duplicate EmissionStopped,
			//     Retired carries the new reason and the current tick.
			{
				EffectWorld world;
				world.reset(1, 0);
				EffectDesc desc{};
				desc.recipe = recipe;
				desc.seed = 100u;
				desc.startTick = 0;
				desc.emitterKey = "verify:upgrade";
				const Result<EffectId> spawned = world.spawn(desc);
				if (!spawned)
				{
					check.require(false, "upgrade spawn failed: " + spawned.error.toString());
					return;
				}
				const EffectId id = spawned.value;
				for (Tick tick = 0; tick <= 5; ++tick)
				{
					const Result<void> stepped = world.step(tick, { frameFor(id, tick) });
					if (!stepped)
					{
						check.require(false, "upgrade step(" + std::to_string(tick) + ") failed: " + stepped.error.toString());
						return;
					}
				}
				const Result<void> drained = world.stop(id, StopMode::Drain, StopReason::Cancelled);
				check.require(static_cast<bool>(drained), "Drain before upgrade failed");
				const Result<void> stepped = world.step(6, {});
				check.require(static_cast<bool>(stepped), "step(6) while draining failed: " + stepped.error.toString());
				const Result<void> upgraded = world.stop(id, StopMode::Immediate, StopReason::OwnerRemoved);
				check.require(static_cast<bool>(upgraded), "Drain -> Immediate upgrade failed: " + upgraded.error.toString());
				const WorldSnapshot after = world.snapshot();
				check.require(after.effects.empty() && after.stats.liveEffects == 0 && after.stats.retiredEffects == 1, "upgraded Immediate must retire the effect at once");
				VectorEventSink sink;
				world.drainEvents(sink);
				check.require(sink.events.size() == 3, "upgrade must still emit exactly 3 events, got " + std::to_string(sink.events.size()));
				if (sink.events.size() == 3)
				{
					check.require(sink.events[0].kind == EffectEventKind::Spawned && sink.events[0].tick == 0, "upgrade event 1 must be Spawned at tick 0");
					check.require(sink.events[1].kind == EffectEventKind::EmissionStopped && sink.events[1].tick == 5 && sink.events[1].reason == StopReason::Cancelled, "upgrade event 2 must be EmissionStopped at tick 5 (Cancelled)");
					check.require(sink.events[2].kind == EffectEventKind::Retired && sink.events[2].tick == 6 && sink.events[2].reason == StopReason::OwnerRemoved, "upgrade event 3 must be Retired at tick 6 (OwnerRemoved)");
				}
			}
		}

		void caseSlotReuse(Checker& check)
		{
			const std::shared_ptr<const EffectRecipe> recipe = makeCoreOnlyRecipe();
			EffectWorld world;
			world.reset(1, 0);

			EffectDesc desc{};
			desc.recipe = recipe;
			desc.seed = 1u;
			desc.startTick = 0;
			desc.emitterKey = "verify:slot-1";
			const Result<EffectId> first = world.spawn(desc);
			if (!first)
			{
				check.require(false, "first spawn failed: " + first.error.toString());
				return;
			}
			check.require(first.value.sessionGeneration == 1 && first.value.slot == 0 && first.value.slotGeneration == 1, "first spawn must use generation 1 slot 0 slotGeneration 1");
			const Result<void> firstStep = world.step(0, { frameFor(first.value, 0) });
			check.require(static_cast<bool>(firstStep), "step(0) for the first handle failed");
			const Result<void> stopped = world.stop(first.value, StopMode::Immediate, StopReason::Cancelled);
			check.require(static_cast<bool>(stopped), "Immediate stop of the first handle failed");
			check.require(world.liveCount() == 0, "Immediate stop must free the slot");

			// The retired handle is stale for stop and for source frames.
			const Result<void> staleStop = world.stop(first.value, StopMode::Immediate, StopReason::Cancelled);
			check.require(!staleStop && staleStop.error.code == ErrorCode::StaleHandle, "old handle stop must fail with StaleHandle");
			const Result<void> staleSource = world.step(1, { frameFor(first.value, 1) });
			check.require(!staleSource && staleSource.error.code == ErrorCode::StaleHandle, "old handle source frame must fail with StaleHandle");
			check.require(world.nextTick() == 1, "a rejected stale source must not advance the tick");

			// Re-spawning reuses the lowest free slot and bumps its slotGeneration.
			desc.seed = 2u;
			desc.emitterKey = "verify:slot-2";
			desc.startTick = 1;
			const Result<EffectId> second = world.spawn(desc);
			if (!second)
			{
				check.require(false, "second spawn failed: " + second.error.toString());
				return;
			}
			check.require(second.value.sessionGeneration == 1 && second.value.slot == 0 && second.value.slotGeneration == 2, "reused slot must be slot 0 with slotGeneration 2");
			check.require(second.value != first.value, "a reused slot must produce a different handle");
			check.require(world.findLiveByEmitterKey("verify:slot-1") == std::nullopt, "the old emitterKey must no longer be live");
			check.require(world.findLiveByEmitterKey("verify:slot-2") == second.value, "the new emitterKey must resolve to the new handle");
			const Result<void> secondStep = world.step(1, { frameFor(second.value, 1) });
			check.require(static_cast<bool>(secondStep), "the new handle must be accepted for stepping");
			const Result<void> oldStopAgain = world.stop(first.value, StopMode::Immediate, StopReason::Cancelled);
			check.require(!oldStopAgain && oldStopAgain.error.code == ErrorCode::StaleHandle, "the old handle must stay stale after the slot was reused");

			// A new session generation invalidates every handle and restarts the
			// slot generations.
			world.reset(2, 0);
			check.require(world.liveCount() == 0 && world.nextTick() == 0, "reset must clear every slot and restart the tick");
			const Result<void> staleGeneration = world.stop(second.value, StopMode::Immediate, StopReason::Cancelled);
			check.require(!staleGeneration && staleGeneration.error.code == ErrorCode::StaleHandle, "a handle from the previous session generation must fail with StaleHandle");
			desc.seed = 3u;
			desc.emitterKey = "verify:slot-3";
			desc.startTick = 0;
			const Result<EffectId> third = world.spawn(desc);
			if (!third)
			{
				check.require(false, "third spawn failed: " + third.error.toString());
				return;
			}
			check.require(third.value.sessionGeneration == 2 && third.value.slot == 0 && third.value.slotGeneration == 1, "a fresh generation must restart at slot 0 slotGeneration 1");
			const Result<void> thirdStep = world.step(0, { frameFor(third.value, 0) });
			check.require(static_cast<bool>(thirdStep), "the new-generation handle must be accepted for stepping");
		}

		void casePoolFull(Checker& check)
		{
			const std::shared_ptr<const EffectRecipe> recipe = makeCoreOnlyRecipe();
			EffectWorld world;
			world.reset(1, 0);

			std::vector<EffectId> ids;
			ids.reserve(kEffectSlotCapacity);
			for (std::uint32_t index = 0; index < kEffectSlotCapacity; ++index)
			{
				EffectDesc desc{};
				desc.recipe = recipe;
				desc.seed = 100u + index;
				desc.startTick = 0;
				desc.emitterKey = "verify:pool:" + std::to_string(index);
				const Result<EffectId> spawned = world.spawn(desc);
				if (!spawned)
				{
					check.require(false, "spawn #" + std::to_string(index) + " failed before the pool was full: " + spawned.error.toString());
					return;
				}
				ids.push_back(spawned.value);
			}
			check.require(world.liveCount() == kEffectSlotCapacity, "all 32 slots must be live");
			check.require(world.snapshot().stats.slotCapacity == kEffectSlotCapacity, "slot capacity must be 32");

			// The 33rd spawn is rejected with CapacityExceeded and commits nothing.
			const std::size_t eventsBeforeReject = world.snapshot().events.size();
			EffectDesc overflow{};
			overflow.recipe = recipe;
			overflow.seed = 999u;
			overflow.startTick = 0;
			overflow.emitterKey = "verify:pool:overflow";
			const Result<EffectId> rejected = world.spawn(overflow);
			check.require(!rejected && rejected.error.code == ErrorCode::CapacityExceeded, "spawning into a full pool must fail with CapacityExceeded");
			check.require(world.liveCount() == kEffectSlotCapacity, "a rejected spawn must not change liveCount");
			check.require(world.snapshot().events.size() == eventsBeforeReject, "a rejected spawn must not queue an event");
			check.require(world.findLiveByEmitterKey("verify:pool:overflow") == std::nullopt, "a rejected spawn must not register its emitterKey");

			// All 32 effects step; the rejected one never appears.
			std::vector<SourceFrame> frames;
			for (const EffectId& id : ids)
			{
				frames.push_back(frameFor(id, 0));
			}
			const Result<void> stepped = world.step(0, frames);
			check.require(static_cast<bool>(stepped), "step(0) with 32 sources failed: " + stepped.error.toString());
			const WorldSnapshot full = world.snapshot();
			check.require(full.effects.size() == kEffectSlotCapacity && full.stats.liveEffects == kEffectSlotCapacity, "all 32 effects must be live after step(0)");
			check.require(full.events.size() == kEffectSlotCapacity, "the 32 accepted spawns must queue 32 Spawned events (rejected one adds none), got " + std::to_string(full.events.size()));

			// Free one slot, spawn again: the new handle reuses that slot with a
			// bumped slotGeneration and the pool is full again.
			const EffectId freedId = ids[5];
			const Result<void> freed = world.stop(freedId, StopMode::Immediate, StopReason::OwnerRemoved);
			check.require(static_cast<bool>(freed), "freeing slot 5 failed");
			check.require(world.liveCount() == kEffectSlotCapacity - 1, "freeing one slot must leave 31 live effects");
			EffectDesc refill{};
			refill.recipe = recipe;
			refill.seed = 555u;
			refill.startTick = 1;
			refill.emitterKey = "verify:pool:refill";
			const Result<EffectId> refilled = world.spawn(refill);
			if (!refilled)
			{
				check.require(false, "refill spawn failed: " + refilled.error.toString());
				return;
			}
			check.require(refilled.value.slot == 5 && refilled.value.slotGeneration == 2, "the refill must reuse slot 5 with slotGeneration 2");
			check.require(refilled.value != freedId, "the refill handle must differ from the freed handle");
			check.require(world.liveCount() == kEffectSlotCapacity, "the pool must be full again after the refill");
			overflow.startTick = 1;
			const Result<EffectId> rejectedAgain = world.spawn(overflow);
			check.require(!rejectedAgain && rejectedAgain.error.code == ErrorCode::CapacityExceeded, "a second overflow spawn must fail with CapacityExceeded");
			check.require(world.liveCount() == kEffectSlotCapacity, "the second rejected spawn must not change liveCount");

			// Step tick 1: the retired slot 5 is not a source any more; the refill
			// takes its place. Sources built from the live snapshot keep working.
			const WorldSnapshot beforeTick1 = world.snapshot();
			std::vector<SourceFrame> framesTick1;
			for (const EffectSnapshot& effect : beforeTick1.effects)
			{
				framesTick1.push_back(frameFor(effect.id, 1));
			}
			check.require(framesTick1.size() == kEffectSlotCapacity, "tick 1 must have 32 live sources");
			const Result<void> stepped1 = world.step(1, framesTick1);
			check.require(static_cast<bool>(stepped1), "step(1) with 32 sources failed: " + stepped1.error.toString());
			check.require(world.snapshot().stats.liveEffects == kEffectSlotCapacity, "all 32 effects must stay live after step(1)");
			const Result<void> staleFreed = world.stop(freedId, StopMode::Drain, StopReason::Completed);
			check.require(!staleFreed && staleFreed.error.code == ErrorCode::StaleHandle, "the freed handle must stay stale after the slot was reused");
		}

		void caseEventsOnce(Checker& check)
		{
			const std::shared_ptr<const EffectRecipe> recipe = makeSparksRecipe(64, 60.0f, 5, 5);
			EffectWorld world;
			world.reset(1, 0);
			EffectDesc desc{};
			desc.recipe = recipe;
			desc.seed = 13u;
			desc.startTick = 0;
			desc.emitterKey = "verify:events";
			const Result<EffectId> spawned = world.spawn(desc);
			if (!spawned)
			{
				check.require(false, "spawn failed: " + spawned.error.toString());
				return;
			}
			const EffectId id = spawned.value;

			for (Tick tick = 0; tick <= 3; ++tick)
			{
				const Result<void> stepped = world.step(tick, { frameFor(id, tick) });
				if (!stepped)
				{
					check.require(false, "step(" + std::to_string(tick) + ") failed: " + stepped.error.toString());
					return;
				}
			}

			// snapshot() must not clear or duplicate pending events.
			const WorldSnapshot beforeStop = world.snapshot();
			check.require(beforeStop.events.size() == 1 && beforeStop.events[0].kind == EffectEventKind::Spawned && beforeStop.events[0].tick == 0, "only Spawned@0 may be pending before the stop");
			const WorldSnapshot again = world.snapshot();
			check.require(again.events.size() == 1, "snapshot() must not clear pending events");

			// Drain at the end of tick 3; repeated Drain must not duplicate events.
			const Result<void> drained = world.stop(id, StopMode::Drain, StopReason::Completed);
			check.require(static_cast<bool>(drained), "stop(Drain) failed");
			const Result<void> drainedAgain = world.stop(id, StopMode::Drain, StopReason::Completed);
			check.require(static_cast<bool>(drainedAgain), "repeated Drain while draining must succeed");
			const Result<void> drainedThird = world.stop(id, StopMode::Drain, StopReason::Completed);
			check.require(static_cast<bool>(drainedThird), "third Drain while draining must succeed");
			const WorldSnapshot atStop = world.snapshot();
			check.require(atStop.effects.size() == 1 && atStop.effects[0].draining, "the effect must be draining after Drain");
			check.require(atStop.events.size() == 2, "Spawned@0 and EmissionStopped@3 must be pending, got " + std::to_string(atStop.events.size()));

			// Particles born at ticks 0..3 with life 5: the last one retires at
			// tick 8, which is when the slot retires and Retired@8 is queued.
			Tick retireTick = -1;
			for (Tick tick = 4; tick <= 12; ++tick)
			{
				const Result<void> stepped = world.step(tick, {});
				if (!stepped)
				{
					check.require(false, "step(" + std::to_string(tick) + ") failed: " + stepped.error.toString());
					return;
				}
				const WorldSnapshot snapshot = world.snapshot();
				if (snapshot.effects.empty())
				{
					retireTick = tick;
					break;
				}
			}
			check.require(retireTick == 8, "the effect must retire at tick 8 (last birth 3 + life 5), got " + std::to_string(retireTick));

			// Post-retirement stop is stale and adds no event.
			const Result<void> afterRetire = world.stop(id, StopMode::Drain, StopReason::Completed);
			check.require(!afterRetire && afterRetire.error.code == ErrorCode::StaleHandle, "stop after retirement must fail with StaleHandle");
			const WorldSnapshot pending = world.snapshot();
			check.require(pending.events.size() == 3, "pending events must be exactly 3 (snapshot keeps them), got " + std::to_string(pending.events.size()));

			VectorEventSink sink;
			world.drainEvents(sink);
			check.require(sink.events.size() == 3, "expected exactly 3 events, got " + std::to_string(sink.events.size()));
			if (sink.events.size() == 3)
			{
				check.require(sink.events[0].kind == EffectEventKind::Spawned && sink.events[0].tick == 0, "event 1 must be Spawned@0");
				check.require(sink.events[1].kind == EffectEventKind::EmissionStopped && sink.events[1].tick == 3 && sink.events[1].reason == StopReason::Completed, "event 2 must be EmissionStopped@3 (Completed)");
				check.require(sink.events[2].kind == EffectEventKind::Retired && sink.events[2].tick == 8 && sink.events[2].reason == StopReason::Completed, "event 3 must be Retired@8 (Completed)");
			}
			check.require(world.snapshot().events.empty(), "drainEvents must clear the pending queue");
			VectorEventSink empty;
			world.drainEvents(empty);
			check.require(empty.events.empty(), "a second drainEvents must yield nothing");
		}

		void caseSession(Checker& check)
		{
			const std::shared_ptr<const EffectRecipe> recipe = makeFullRecipe();
			VfxSession session;
			ScriptedProvider provider(recipe, 31u, 0, 12, StopMode::Drain, StopReason::Completed);

			check.require(!session.active(), "a fresh VfxSession must be inactive");
			const Result<void> beforeAdopt = session.advanceTo(0, provider);
			check.require(!beforeAdopt && beforeAdopt.error.code == ErrorCode::Internal, "advanceTo before adopt must fail with Internal");

			session.adopt(PreparedVfx{}, 1);
			check.require(session.active() && session.generation() == 1 && session.currentTick() == -1, "adopt(1) must activate the session at tick -1");
			session.adopt(PreparedVfx{}, 1);
			check.require(session.generation() == 1, "adopt with the same generation must be ignored");
			session.adopt(PreparedVfx{}, 0);
			check.require(session.generation() == 1, "adopt with generation 0 must be ignored");

			for (Tick tick = 0; tick <= 20; ++tick)
			{
				const Result<void> advanced = session.advanceTo(tick, provider);
				if (!advanced)
				{
					check.require(false, "advanceTo(" + std::to_string(tick) + ") failed: " + advanced.error.toString());
					return;
				}
			}
			check.require(session.currentTick() == 20, "the session must be at tick 20, got " + std::to_string(session.currentTick()));
			check.require(provider.spawnCount() == 1, "the provider must see exactly one spawn, got " + std::to_string(provider.spawnCount()));
			check.require(provider.hasId() && provider.id().sessionGeneration == 1 && provider.id().slot == 0, "the provider handle must be generation 1 slot 0");
			const EffectId oldId = provider.id();
			const WorldSnapshot snapshot = session.snapshot();
			check.require(snapshot.tick == 20 && snapshot.effects.size() == 1, "tick 20 must have one live effect");
			if (snapshot.effects.size() == 1)
			{
				check.require(snapshot.effects[0].draining, "the effect stopped at tick 12 must be draining at tick 20");
				check.require(snapshot.effects[0].stopTick == 12, "stopTick must be 12, got " + std::to_string(snapshot.effects[0].stopTick));
				check.require(!snapshot.effects[0].coreActive, "a draining effect must have its core off");
				check.require(!snapshot.effects[0].centerline.empty(), "a draining effect must keep its residual trail");
			}

			// freeze: same frameId -> identical snapshot; new frameId -> new snapshot;
			// no time advance and no event consumption.
			const FrameExtras firstFreeze = session.freeze(100);
			const FrameExtras secondFreeze = session.freeze(100);
			check.require(firstFreeze.snapshot != nullptr && firstFreeze.snapshot == secondFreeze.snapshot && firstFreeze.snapshotOwner == secondFreeze.snapshotOwner,
				"freeze(same frameId) must return the same snapshot");
			check.require(firstFreeze.frameId == 100 && firstFreeze.sceneGeneration == session.generation(), "freeze must stamp frameId and scene generation");
			const FrameExtras thirdFreeze = session.freeze(101);
			check.require(thirdFreeze.snapshot != nullptr && thirdFreeze.snapshot != firstFreeze.snapshot, "freeze(new frameId) must take a new snapshot");
			check.require(thirdFreeze.snapshot != nullptr && thirdFreeze.snapshot->tick == 20 && thirdFreeze.snapshot->effects.size() == 1, "the frozen snapshot must hold the tick 20 state");
			check.require(session.currentTick() == 20, "freeze must not advance time");

			// Same tick is a no-op; backwards and wide jumps without seek support
			// fail with SeekUnsupported and leave the session untouched.
			const std::size_t eventsBefore = provider.events().size();
			const std::string stateBefore = snapshotSignature(session.snapshot());
			const Result<void> sameTick = session.advanceTo(20, provider);
			check.require(static_cast<bool>(sameTick) && provider.events().size() == eventsBefore && session.currentTick() == 20, "advanceTo(currentTick) must be a no-op");
			const Result<void> backwards = session.advanceTo(0, provider);
			check.require(!backwards && backwards.error.code == ErrorCode::SeekUnsupported, "backwards advanceTo without seek support must fail with SeekUnsupported");
			const Result<void> wideJump = session.advanceTo(40, provider);
			check.require(!wideJump && wideJump.error.code == ErrorCode::SeekUnsupported, "a jump wider than 8 ticks without seek support must fail with SeekUnsupported");
			const Result<void> negative = session.advanceTo(-1, provider);
			check.require(!negative && negative.error.code == ErrorCode::OutOfRange, "a negative target must fail with OutOfRange");
			check.require(session.currentTick() == 20 && session.generation() == 1, "failed advanceTo calls must leave the session untouched");
			check.require(snapshotSignature(session.snapshot()) == stateBefore, "failed advanceTo calls must leave the world state untouched");

			// shutdown: inactive, old handles stale, re-adopt with a new generation.
			session.shutdown();
			check.require(!session.active(), "shutdown must deactivate the session");
			const Result<void> staleAfterShutdown = session.stop(oldId, StopMode::Drain, StopReason::Completed);
			check.require(!staleAfterShutdown && staleAfterShutdown.error.code == ErrorCode::StaleHandle, "a handle from before shutdown must fail with StaleHandle");
			session.shutdown();
			check.require(!session.active(), "shutdown must be repeatable");
			session.adopt(PreparedVfx{}, 2);
			check.require(session.active() && session.generation() == 2 && session.currentTick() == -1, "re-adopt with generation 2 must restart at tick -1");
			const Result<void> oldHandleAfterAdopt = session.stop(oldId, StopMode::Drain, StopReason::Completed);
			check.require(!oldHandleAfterAdopt && oldHandleAfterAdopt.error.code == ErrorCode::StaleHandle, "a handle from the previous generation must stay stale after re-adopt");
		}

		void caseSeek(Checker& check)
		{
			const std::shared_ptr<const EffectRecipe> recipe = makeFullRecipe();

			// Straight run to tick 40, with a Drain at tick 15.
			VfxSession session;
			session.adopt(PreparedVfx{}, 1);
			ScriptedProvider straight(recipe, 77u, 0, 15, StopMode::Drain, StopReason::Completed);
			for (Tick tick = 0; tick <= 40; ++tick)
			{
				const Result<void> advanced = session.advanceTo(tick, straight);
				if (!advanced)
				{
					check.require(false, "straight advanceTo(" + std::to_string(tick) + ") failed: " + advanced.error.toString());
					return;
				}
			}
			const std::uint64_t generationBefore = session.generation();
			const std::string expected = snapshotSignature(session.snapshot());
			const std::string expectedEvents = eventSignature(straight.events());
			const EffectId oldId = straight.id();
			const std::size_t straightEventCount = straight.events().size();

			// Seek back to tick 40 through a full replay in a new generation.
			ScriptedProvider seeker(recipe, 77u, 0, 15, StopMode::Drain, StopReason::Completed, 0);
			const Result<void> seeked = session.seek(40, seeker);
			if (!seeked)
			{
				check.require(false, "seek(40) failed: " + seeked.error.toString());
				return;
			}
			check.require(session.generation() == generationBefore + 1, "seek must bump the session generation");
			check.require(session.currentTick() == 40, "seek must land on the target tick");
			check.require(seeker.adoptCount() == 1 && seeker.adoptedGeneration() == session.generation() && seeker.adoptedTick() == 40,
				"seek must call onAdopted once with the new generation and the target tick");
			check.require(seeker.spawnCount() == 1, "the seek replay must spawn the effect exactly once, got " + std::to_string(seeker.spawnCount()));
			check.require(seeker.hasId() && seeker.id().sessionGeneration == session.generation() && seeker.id().slotGeneration == oldId.slotGeneration,
				"the rebuilt handle must belong to the new generation and reuse the same slot generation sequence");
			check.require(seeker.id() != oldId, "the rebuilt handle must differ from the old-generation handle");
			check.require(snapshotSignature(session.snapshot()) == expected, "the seek-rebuilt snapshot must equal the straight-run snapshot at tick 40");
			check.require(eventSignature(seeker.events()) == expectedEvents, "the seek replay must produce the same event sequence as the straight run");
			check.require(seeker.events().size() == straightEventCount, "the seek replay event count must match the straight run");

			// Old-generation handles are stale for stop and for source frames.
			const Result<void> staleStop = session.stop(oldId, StopMode::Drain, StopReason::Completed);
			check.require(!staleStop && staleStop.error.code == ErrorCode::StaleHandle, "a handle from before the seek must fail with StaleHandle");
			const Result<void> staleSource = session.step(41, { frameFor(oldId, 41) });
			check.require(!staleSource && staleSource.error.code == ErrorCode::StaleHandle, "a source frame from before the seek must fail with StaleHandle");
			check.require(session.currentTick() == 40, "rejected old-generation calls must not advance the tick");

			// The rebuilt session keeps stepping with the new handle.
			const Result<void> next = session.advanceTo(41, seeker);
			check.require(static_cast<bool>(next), "advanceTo(41) after seek failed: " + next.error.toString());
			check.require(session.currentTick() == 41 && session.generation() == generationBefore + 1, "advanceTo(41) after seek must keep the new generation");
			const WorldSnapshot at41 = session.snapshot();
			check.require(at41.tick == 41 && at41.effects.size() == 1 && at41.effects[0].draining && at41.effects[0].id.sessionGeneration == session.generation(),
				"the rebuilt draining effect must keep aging at tick 41 in the new generation");
		}

		// ------------------------------------------------------------------
		// V06 core: fixed point-sparks sample and the capacity-2 fixture.
		// ------------------------------------------------------------------

		void caseV06Core(Checker& check)
		{
			std::string source;
			std::string note;
			const std::shared_ptr<const EffectRecipe> recipe = loadPointSparks(source, note);
			std::cout << "VFX info id=V06 recipe=" << source;
			if (!note.empty())
			{
				std::cout << " note=\"" << note << "\"";
			}
			std::cout << '\n';

			check.require(recipe != nullptr, "cannot load the fixed point-sparks sample: " + note);
			if (!recipe)
			{
				return;
			}
			check.require(recipe->sparks.has_value(), "point-sparks must define a [sparks] module");
			check.require(!recipe->ribbon.has_value(), "point-sparks must not define a [ribbon] module");
			check.require(!recipe->core.has_value(), "point-sparks must not define a [core] module");
			if (recipe->sparks)
			{
				const SparksConfig& sparks = *recipe->sparks;
				check.require(sparks.rate == 60.0f && sparks.lifeMin == 30 && sparks.lifeMax == 30 && sparks.capacity == 64 && sparks.diameter == 0.2f,
					"point-sparks sample must be rate=60 life=30..30 capacity=64 diameter=0.2 (got rate=" + std::to_string(sparks.rate)
						+ " life=" + std::to_string(sparks.lifeMin) + ".." + std::to_string(sparks.lifeMax)
						+ " capacity=" + std::to_string(sparks.capacity) + " diameter=" + std::to_string(sparks.diameter) + ")");
			}

			EffectWorld world;
			world.reset(1, 0);
			EffectDesc desc{};
			desc.recipe = recipe;
			desc.seed = 1234u;
			desc.startTick = 0;
			desc.emitterKey = "verify:point-sparks";
			const Result<EffectId> spawned = world.spawn(desc);
			if (!spawned)
			{
				check.require(false, "spawn(point-sparks) failed: " + spawned.error.toString());
				return;
			}
			const EffectId id = spawned.value;

			// Ticks 0..59: one particle per tick.
			for (Tick tick = 0; tick <= 59; ++tick)
			{
				const Result<void> stepped = world.step(tick, { frameFor(id, tick) });
				if (!stepped)
				{
					check.require(false, "step(" + std::to_string(tick) + ") failed: " + stepped.error.toString());
					return;
				}
			}
			const WorldSnapshot at59 = world.snapshot();
			check.require(at59.stats.liveParticles == 30, "tick 59 must have exactly 30 live particles, got " + std::to_string(at59.stats.liveParticles));
			check.require(at59.effects.size() == 1 && at59.effects[0].particles.size() == 30, "tick 59 snapshot must contain 30 particle records");
			check.require(at59.stats.emittedParticles == 60, "ticks 0..59 at rate 60 must have emitted 60 particles, got " + std::to_string(at59.stats.emittedParticles));
			check.require(at59.stats.droppedParticles == 0, "capacity 64 must not drop any particle in ticks 0..59, got " + std::to_string(at59.stats.droppedParticles));
			if (at59.effects.size() == 1)
			{
				const EffectSnapshot& effect = at59.effects[0];
				check.require(effect.centerline.empty(), "point-sparks must not produce a ribbon centerline");
				check.require(!effect.coreActive, "point-sparks must not have an active core");
				bool identityOk = true;
				bool ageOk = true;
				bool radiusOk = true;
				for (const ParticleSnapshot& particle : effect.particles)
				{
					// Alive at tick 59 => born in ticks 30..59 with life 30.
					if (particle.birthTick < 30 || particle.birthTick > 59 || particle.lifeTicks != 30)
					{
						identityOk = false;
					}
					const float expectedAge = static_cast<float>(59 - particle.birthTick) / 30.0f;
					if (std::fabs(particle.ageNormalized - expectedAge) > 1e-6f)
					{
						ageOk = false;
					}
					if (particle.radius != 0.5f * 0.2f * 1.0f)
					{
						radiusOk = false;
					}
				}
				check.require(identityOk, "tick 59 particles must be born in ticks 30..59 with life 30");
				check.require(ageOk, "tick 59 particle ages must equal (59 - birthTick) / 30");
				check.require(radiusOk, "tick 59 particle radius must be 0.5 * diameter(0.2) * spatialScale(1) = 0.1");
			}

			// Emission stops after tick 59 (Drain): residual particles keep aging.
			const Result<void> stopped = world.stop(id, StopMode::Drain, StopReason::Completed);
			if (!stopped)
			{
				check.require(false, "stop(Drain) after tick 59 failed: " + stopped.error.toString());
				return;
			}
			const WorldSnapshot atStop = world.snapshot();
			check.require(atStop.effects.size() == 1 && atStop.effects[0].draining && atStop.effects[0].stopTick == 59, "Drain at tick 59 must keep the residual particles draining with stopTick 59");
			check.require(atStop.stats.liveParticles == 30, "Drain at tick 59 must keep all 30 residual particles, got " + std::to_string(atStop.stats.liveParticles));

			for (Tick tick = 60; tick <= 89; ++tick)
			{
				const Result<void> stepped = world.step(tick, {});
				if (!stepped)
				{
					check.require(false, "step(" + std::to_string(tick) + ") after Drain failed: " + stepped.error.toString());
					return;
				}
				const WorldSnapshot snapshot = world.snapshot();
				if (tick < 89)
				{
					check.require(snapshot.effects.size() == 1, "the effect retired too early at tick " + std::to_string(tick));
					check.require(snapshot.stats.liveParticles == static_cast<std::uint64_t>(89 - tick), "live particles at tick " + std::to_string(tick) + " must be " + std::to_string(89 - tick) + ", got " + std::to_string(snapshot.stats.liveParticles));
				}
				else
				{
					check.require(snapshot.effects.empty() && snapshot.stats.liveEffects == 0 && snapshot.stats.liveParticles == 0, "tick 89 must be fully drained: 0 live effects and 0 particles");
					check.require(snapshot.stats.retiredEffects == 1, "tick 89 must have retired the effect exactly once, got " + std::to_string(snapshot.stats.retiredEffects));
				}
			}

			// Events: Spawned@0, EmissionStopped@59 (Completed), Retired@89 (Completed).
			VectorEventSink sink;
			world.drainEvents(sink);
			check.require(sink.events.size() == 3, "expected exactly 3 events (Spawned, EmissionStopped, Retired), got " + std::to_string(sink.events.size()));
			if (sink.events.size() == 3)
			{
				check.require(sink.events[0].kind == EffectEventKind::Spawned && sink.events[0].tick == 0, "event 1 must be Spawned at tick 0");
				check.require(sink.events[1].kind == EffectEventKind::EmissionStopped && sink.events[1].tick == 59 && sink.events[1].reason == StopReason::Completed, "event 2 must be EmissionStopped at tick 59 (Completed)");
				check.require(sink.events[2].kind == EffectEventKind::Retired && sink.events[2].tick == 89 && sink.events[2].reason == StopReason::Completed, "event 3 must be Retired at tick 89 (Completed)");
			}
			check.require(world.snapshot().events.empty(), "drainEvents must clear the pending queue");
		}

		void caseV06Capacity(Checker& check)
		{
			std::string source;
			std::string note;
			const std::shared_ptr<const EffectRecipe> base = loadPointSparks(source, note);
			check.require(base != nullptr, "cannot load the fixed point-sparks sample: " + note);
			if (!base || !base->sparks)
			{
				return;
			}
			EffectRecipe scaled = *base;
			scaled.sparks->capacity = 2;
			const std::shared_ptr<const EffectRecipe> recipe = std::make_shared<const EffectRecipe>(scaled);

			EffectWorld world;
			world.reset(1, 0);
			EffectDesc desc{};
			desc.recipe = recipe;
			desc.seed = 55u;
			desc.startTick = 0;
			desc.emitterKey = "verify:sparks-cap2";
			const Result<EffectId> spawned = world.spawn(desc);
			if (!spawned)
			{
				check.require(false, "spawn(capacity=2) failed: " + spawned.error.toString());
				return;
			}
			const EffectId id = spawned.value;

			// First three steps (ticks 0, 1, 2): tick 0 emits #1, tick 1 emits #2,
			// tick 2 emits a third particle that does not fit -> dropped = 1.
			for (Tick tick = 0; tick <= 2; ++tick)
			{
				const Result<void> stepped = world.step(tick, { frameFor(id, tick) });
				if (!stepped)
				{
					check.require(false, "step(" + std::to_string(tick) + ") failed: " + stepped.error.toString());
					return;
				}
				const WorldSnapshot snapshot = world.snapshot();
				const std::uint64_t expectedEmitted = std::min<std::uint64_t>(static_cast<std::uint64_t>(tick + 1), 2u);
				const std::uint64_t expectedDropped = static_cast<std::uint64_t>(tick + 1) - expectedEmitted;
				check.require(snapshot.stats.emittedParticles == expectedEmitted, "tick " + std::to_string(tick) + ": emitted must be " + std::to_string(expectedEmitted) + ", got " + std::to_string(snapshot.stats.emittedParticles));
				check.require(snapshot.stats.droppedParticles == expectedDropped, "tick " + std::to_string(tick) + ": dropped must be " + std::to_string(expectedDropped) + ", got " + std::to_string(snapshot.stats.droppedParticles));
				check.require(snapshot.stats.liveParticles == std::min<std::uint64_t>(expectedEmitted, 2u), "tick " + std::to_string(tick) + ": live particles must be " + std::to_string(std::min<std::uint64_t>(expectedEmitted, 2u)) + ", got " + std::to_string(snapshot.stats.liveParticles));
			}

			const WorldSnapshot at2 = world.snapshot();
			check.require(at2.stats.droppedParticles == 1, "the third step must drop exactly 1 particle, got " + std::to_string(at2.stats.droppedParticles));
			check.require(at2.stats.emittedParticles == 2, "only the two accepted particles count as emitted, got " + std::to_string(at2.stats.emittedParticles));
			check.require(at2.effects.size() == 1 && at2.effects[0].particles.size() == 2, "capacity 2 must hold exactly 2 live particles after the third step");
			if (at2.effects.size() == 1 && at2.effects[0].particles.size() == 2)
			{
				const EffectSnapshot& effect = at2.effects[0];
				check.require(effect.particles[0].particleIndex == 0 && effect.particles[0].birthTick == 0 && effect.particles[0].lifeTicks == 30, "the first live particle must be index 0, born at tick 0, life 30");
				check.require(effect.particles[1].particleIndex == 1 && effect.particles[1].birthTick == 1 && effect.particles[1].lifeTicks == 30, "the second live particle must be index 1, born at tick 1, life 30");
				check.require(effect.centerline.empty() && !effect.coreActive, "the spark-only sample must have no ribbon centerline and no core");
			}

			// Capacity is a hard bound: stepping further never exceeds 2 live
			// particles and every later emission is counted as dropped.
			for (Tick tick = 3; tick <= 9; ++tick)
			{
				const Result<void> stepped = world.step(tick, { frameFor(id, tick) });
				if (!stepped)
				{
					check.require(false, "step(" + std::to_string(tick) + ") failed: " + stepped.error.toString());
					return;
				}
				const WorldSnapshot snapshot = world.snapshot();
				check.require(snapshot.stats.liveParticles <= 2, "live particles must never exceed capacity 2 (tick " + std::to_string(tick) + ": " + std::to_string(snapshot.stats.liveParticles) + ")");
				check.require(snapshot.stats.emittedParticles + snapshot.stats.droppedParticles == static_cast<std::uint64_t>(tick + 1), "emitted + dropped must equal the number of emission attempts at tick " + std::to_string(tick));
				check.require(snapshot.stats.emittedParticles <= 2, "at most 2 particles may ever be accepted with capacity 2 (tick " + std::to_string(tick) + ": " + std::to_string(snapshot.stats.emittedParticles) + ")");
			}
		}
	}

	bool runEffectWorldCases(std::string& detail)
	{
		detail.clear();
		int failures = 0;

		// V02 core: simulation determinism and lifecycle.
		runCase("V02", "hz", caseHz, detail, failures);
		runCase("V02", "pause", casePause, detail, failures);
		runCase("V02", "repeat_tick", caseRepeatTick, detail, failures);
		runCase("V02", "drain", caseDrain, detail, failures);
		runCase("V02", "immediate", caseImmediate, detail, failures);
		runCase("V02", "slot_reuse", caseSlotReuse, detail, failures);
		runCase("V02", "pool_full", casePoolFull, detail, failures);
		runCase("V02", "events_once", caseEventsOnce, detail, failures);
		runCase("V02", "session", caseSession, detail, failures);
		runCase("V02", "seek", caseSeek, detail, failures);

		// V06 core: fixed point-sparks sample and the capacity-2 fixture.
		runCase("V06", "core", caseV06Core, detail, failures);
		runCase("V06", "capacity", caseV06Capacity, detail, failures);

		return failures == 0;
	}
}
