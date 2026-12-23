// VFX effect system — solar ejection runtime host (07 C4/C7, 10, 09 §C).
//
// Design notes:
//   * Only the current ejection period is ever reconstructed. The source
//     provider replays from the period's emitTick..target, so a rebuild costs
//     at most D + 59 <= 899 fixed steps and never fabricates events for
//     skipped periods (10 §2).
//   * The provider's seekStartTick is the earliest tick required to
//     reconstruct live state. The session starts there; an empty period
//     needs only the target tick and cannot replay historical emissions.
//   * Geometry / settings changes rebuild rather than bridge the flight.

#include "application/VfxSolarHost.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>
#include <vector>

#include "engine/serialization/ProjectPaths.h"
#include "scene/solar/SolarPresentation.h"
#include "scene/solar/SolarSystemScene.h"
#include "mesh/instancedMesh.h"
#include "materials/pbrMaterial/PBRMaterial.h"

namespace GL_RUNTIME
{
	namespace
	{
		using GL_VFX::Tick;

		// Stable belt sample in generation order: the generator pushes
		// group = i % 3, index = i / 3 while walking i = 0..N-1, so walking the
		// three groups round-robin reconstructs generation order. Only the full
		// positions/sizes arrays are read (never visibleMatrices).
		GL_SOLAR::BeltSnapshot snapshotBelt(const GL_SOLAR::SolarSystemBuildResult& build)
		{
			GL_SOLAR::BeltSnapshot belt{};
			belt.sunCenter = GL_VFX::Vec3(0.0, 0.0, 0.0);
			belt.sunRadius = static_cast<double>(build.sunRadius);
			belt.innerRadius = static_cast<double>(build.beltInnerRadius);
			belt.outerRadius = static_cast<double>(build.beltOuterRadius);
			const std::size_t groupCount = build.asteroidGroups.size();
			if (groupCount == 0)
			{
				return belt;
			}
			std::size_t maxCount = 0;
			for (const auto& group : build.asteroidGroups)
			{
				maxCount = std::max(maxCount, group.positions.size());
			}
			for (std::size_t index = 0; index < maxCount; ++index)
			{
				for (std::size_t variant = 0; variant < groupCount; ++variant)
				{
					const auto& group = build.asteroidGroups[variant];
					if (index >= group.positions.size() || index >= group.sizes.size())
					{
						continue;
					}
					const glm::vec3& position = group.positions[index];
					GL_SOLAR::BeltRock rock{};
					rock.group = static_cast<std::uint32_t>(variant);
					rock.index = static_cast<std::uint32_t>(index);
					rock.position = GL_VFX::Vec3(static_cast<double>(position.x), static_cast<double>(position.y), static_cast<double>(position.z));
					rock.size = static_cast<double>(group.sizes[index]);
					belt.rocks.push_back(rock);
				}
			}
			return belt;
		}

		// Cheap geometry fingerprint so a rebuilt belt (density/seed/scale)
		// cancels and rebuilds the flight instead of bridging old/new geometry.
		std::uint64_t beltDigest(const GL_SOLAR::BeltSnapshot& belt)
		{
			std::uint64_t digest = 1469598103934665603ull;
			auto mix = [&digest](std::uint64_t value)
			{
				digest ^= value;
				digest *= 1099511628211ull;
			};
			for (const GL_SOLAR::BeltRock& rock : belt.rocks)
			{
				const double bits[4] = { rock.position.x, rock.position.y, rock.position.z, rock.size };
				for (double value : bits)
				{
					std::uint64_t raw = 0;
					static_assert(sizeof(raw) == sizeof(value), "double is 64-bit");
					std::memcpy(&raw, &value, sizeof(raw));
					mix(raw);
				}
				mix((static_cast<std::uint64_t>(rock.group) << 32) | rock.index);
			}
			return digest;
		}

		// Next planned emission tick at or after |target| for these parameters
		// and belt, derived without touching any session state. Returns -1 when
		// |target| is inside a live flight window or no plan can be derived.
		// Used to keep the between-flight gap cheap: the host only rebuilds when
		// a flight starts instead of rebuilding an empty session every frame.
		Tick nextEmitTickAfter(
			const GL_SOLAR::EjectionParameters& parameters,
			const GL_SOLAR::BeltSnapshot& belt,
			Tick target)
		{
			if (!belt.valid() || parameters.intervalTicks <= 0)
			{
				return -1;
			}
			if (target < parameters.epochTick)
			{
				const GL_SOLAR::SolarEjectionSource first(parameters, parameters.epochTick);
				if (!first.hasCurrentPeriod())
				{
					return -1;
				}
				const GL_VFX::Result<GL_SOLAR::FlightPlan> planned = first.plan(0, belt);
				return planned ? planned.value.emitTick : -1;
			}
			const GL_SOLAR::SolarEjectionSource current(parameters, target);
			const GL_VFX::Result<GL_SOLAR::FlightPlan> planned = current.plan(0, belt);
			if (!planned)
			{
				return -1;
			}
			if (target < planned.value.emitTick)
			{
				return planned.value.emitTick;
			}
			if (target < planned.value.retireTick())
			{
				return -1; // inside the live flight window
			}
			if (planned.value.intervalTicks > INT64_MAX - planned.value.periodBaseTick) return -1;
			const Tick nextBase = planned.value.periodBaseTick + static_cast<Tick>(planned.value.intervalTicks);
			const GL_SOLAR::SolarEjectionSource following(parameters, nextBase);
			if (!following.hasCurrentPeriod())
			{
				return -1;
			}
			const GL_VFX::Result<GL_SOLAR::FlightPlan> nextPlanned = following.plan(0, belt);
			return nextPlanned ? nextPlanned.value.emitTick : -1;
		}

		// The host's SourceProvider: advances the session through the current
		// period only. Ticks before the plan's emit tick and after its retire
		// tick yield nothing, so a rebuild replays at most D + 59 <= 899 fixed
		// steps and never fabricates historical events for skipped periods.
		// kReplayBudget is the hard reconstruction budget (10 §2): a live plan
		// only accepts target - emitTick <= 899 (900 steps); a seek beyond that
		// window is rejected with OutOfRange "replay budget exceeded".
		constexpr Tick kReplayBudget = 900;
		class SolarSourceProvider : public SourceProvider
		{
		public:
			SolarSourceProvider(
				GL_SOLAR::EjectionParameters parameters,
				const GL_VFX::EffectKey& key,
				std::shared_ptr<const GL_VFX::EffectRecipe> recipe,
				const GL_SOLAR::BeltSnapshot& belt)
				: mParameters(parameters)
				, mKey(key)
				, mRecipeShared(std::move(recipe))
				, mBelt(belt)
			{
				mDigest = beltDigest(belt);
			}

			// Re-derives the current period plan for the target tick into a
			// fresh generation (initial adopt or seek).
			GL_VFX::Result<void> rebuildFor(Tick targetTick)
			{
				mTargetTick = targetTick;
				mPlan = GL_SOLAR::FlightPlan{};
				mFlight = GL_SOLAR::SolarFlight{};
				mHasPlan = false;
				mSpawned = false;
				mStopped = false;
				mEffectId = GL_VFX::EffectId{};
				mEvents.clear();
				mReplaySteps = 0;
				if (targetTick < mParameters.epochTick)
				{
					return GL_VFX::Result<void>::success();
				}
				const GL_SOLAR::SolarEjectionSource source(mParameters, targetTick);
				if (!source.hasCurrentPeriod())
				{
					return GL_VFX::Result<void>::success();
				}
				const GL_VFX::Result<GL_SOLAR::FlightPlan> planned = source.plan(0, mBelt);
				if (!planned)
				{
					return GL_VFX::Result<void>::failure(planned.error);
				}
				mPlan = planned.value;
				mFlight = GL_SOLAR::SolarFlight(mPlan);
				mHasPlan = true;
				// Past the residue window the current period is empty and past
				// the fixed-step budget a live plan is rejected; both rules live
				// in validateReplayTarget() so verification checks the same
				// predicate the host uses.
				const GL_VFX::Result<void> replayAllowed = VfxSolarHost::validateReplayTarget(mPlan, mTargetTick);
				if (!replayAllowed)
				{
					mPlan = GL_SOLAR::FlightPlan{};
					mFlight = GL_SOLAR::SolarFlight{};
					mHasPlan = false;
					return replayAllowed;
				}
				// A target in [0, D + residue) is a live flight; anything past
				// the residue window (or before emission) is an empty state.
				const Tick age = mTargetTick - mPlan.emitTick;
				if (age < 0 || age >= static_cast<Tick>(mPlan.durationTicks) + static_cast<Tick>(mPlan.residueTicks))
				{
					mPlan = GL_SOLAR::FlightPlan{};
					mFlight = GL_SOLAR::SolarFlight{};
					mHasPlan = false;
				}
				return GL_VFX::Result<void>::success();
			}

			bool hasPlan() const { return mHasPlan; }
			const GL_SOLAR::FlightPlan& plan() const { return mPlan; }
			Tick targetTick() const { return mTargetTick; }
			std::uint64_t digest() const { return mDigest; }
			int replaySteps() const { return mReplaySteps; }

			GL_VFX::Result<void> prepareTick(Tick tick) override
			{
				// Count the fixed steps actually replayed inside the live window
				// (emitTick..target); ticks before emitTick do nothing.
				if (mHasPlan && tick >= mPlan.emitTick && tick <= mTargetTick)
				{
					noteReplayStep(tick);
				}
				return GL_VFX::Result<void>::success();
			}

			std::vector<GL_VFX::EffectDesc> spawnsAt(Tick tick) override
			{
				std::vector<GL_VFX::EffectDesc> spawns;
				if (!mHasPlan || tick != mPlan.emitTick || mSpawned)
				{
					return spawns;
				}
				GL_VFX::EffectDesc desc{};
				desc.recipe = mRecipeShared;
				desc.key = mKey;
				desc.seed = mPlan.particleSeed;
				desc.startTick = mPlan.emitTick;
				desc.timeDomain = GL_VFX::TimeDomain::Simulation;
				desc.intensity = mParameters.intensity;
				desc.spatialScale = static_cast<float>(mPlan.bodyRadius);
				desc.emitterKey = "solar-eject";
				spawns.push_back(std::move(desc));
				return spawns;
			}

			GL_VFX::Result<std::vector<GL_VFX::SourceFrame>> sourcesAt(Tick tick) override
			{
				std::vector<GL_VFX::SourceFrame> frames;
				if (!mHasPlan || !mSpawned || mStopped)
				{
					return GL_VFX::Result<std::vector<GL_VFX::SourceFrame>>::success(std::move(frames));
				}
				if (tick < mPlan.emitTick || tick > mPlan.endTick())
				{
					return GL_VFX::Result<std::vector<GL_VFX::SourceFrame>>::success(std::move(frames));
				}
				const GL_VFX::Result<GL_VFX::Sample> sampled = mFlight.sampleAt(tick);
				if (!sampled)
				{
					return GL_VFX::Result<std::vector<GL_VFX::SourceFrame>>::failure(sampled.error);
				}
				GL_VFX::SourceFrame frame{};
				frame.id = mEffectId;
				frame.sample = sampled.value;
				frame.emitScale = mFlight.emitScaleAt(tick);
				frame.radianceScale = mFlight.radianceScaleAt(tick);
				frame.breakBefore = false;
				frame.emitterKey = "solar-eject";
				frames.push_back(frame);
				return GL_VFX::Result<std::vector<GL_VFX::SourceFrame>>::success(std::move(frames));
			}

			void onEffectSpawned(const GL_VFX::EffectId& id, const GL_VFX::EffectDesc& /*desc*/) override
			{
				mEffectId = id;
				mSpawned = true;
			}

			void onAfterStep(Tick tick, std::vector<StopRequest>& stops) override
			{
				if (!mHasPlan || !mSpawned || mStopped)
				{
					return;
				}
				if (tick == mPlan.endTick())
				{
					// One terminal event (Completed); the world emits it and the
					// session then drains the residue until the ribbon expires.
					StopRequest request{};
					request.id = mEffectId;
					request.mode = GL_VFX::StopMode::Drain;
					request.reason = GL_VFX::StopReason::Completed;
					stops.push_back(request);
					mStopped = true;
				}
			}

			void onEvents(const std::vector<GL_VFX::EffectEvent>& events) override
			{
				for (const GL_VFX::EffectEvent& event : events)
				{
					mEvents.push_back(event);
				}
			}

			bool supportsSeek() const override { return true; }
			GL_VFX::Result<Tick> seekStartTick(Tick target) const override
			{
				if (!mHasPlan)
				{
					return GL_VFX::Result<Tick>::success(target);
				}
				// Replay only the tail window that can still contain live state:
				// emitTick..target is at most 899 ticks.
				return GL_VFX::Result<Tick>::success(std::min<Tick>(target, mPlan.emitTick));
			}
			void onSeekStart() override
			{
				// Drop the old generation's handle and emission state; the
				// replay re-derives them from emitTick..target.
				mSpawned = false;
				mStopped = false;
				mEffectId = GL_VFX::EffectId{};
				mReplaySteps = 0;
				mEvents.clear();
			}
			void onAdopted(std::uint64_t /*generation*/, Tick /*currentTick*/) override {}
			void onShutdown() override
			{
				mSpawned = false;
				mStopped = false;
				mEffectId = GL_VFX::EffectId{};
			}

			void noteReplayStep(Tick tick)
			{
				if (mHasPlan && tick >= mPlan.emitTick)
				{
					++mReplaySteps;
				}
			}

			std::vector<GL_VFX::EffectEvent> takeEvents()
			{
				std::vector<GL_VFX::EffectEvent> out = std::move(mEvents);
				mEvents.clear();
				return out;
			}

		private:
			GL_SOLAR::EjectionParameters mParameters{};
			GL_VFX::EffectKey mKey{};
			std::shared_ptr<const GL_VFX::EffectRecipe> mRecipeShared{};
			GL_SOLAR::BeltSnapshot mBelt{};
			std::uint64_t mDigest{ 0 };
			Tick mTargetTick{ 0 };
			GL_SOLAR::FlightPlan mPlan{};
			GL_SOLAR::SolarFlight mFlight{};
			bool mHasPlan{ false };
			bool mSpawned{ false };
			bool mStopped{ false };
			GL_VFX::EffectId mEffectId{};
			int mReplaySteps{ 0 };
			std::vector<GL_VFX::EffectEvent> mEvents{};
		};

		// The solar ejection effect is the one spawned by SolarSourceProvider
		// with emitterKey "solar-eject". A single-effect snapshot falls back to
		// its only effect so the anchor still resolves.
		GL_VFX::EffectId solarEjectionEffectId(const GL_VFX::WorldSnapshot& snapshot)
		{
			for (const GL_VFX::EffectSnapshot& effect : snapshot.effects)
			{
				if (effect.emitterKey == "solar-eject")
				{
					return effect.id;
				}
			}
			if (snapshot.effects.size() == 1u)
			{
				return snapshot.effects.front().id;
			}
			return GL_VFX::EffectId{};
		}
	}

	struct VfxSolarHost::Impl
	{
		GL_SOLAR::EjectionSettings settings{};
		bool haveSettings{ false };
		GL_VFX::RecipeStore store{};
		std::shared_ptr<const GL_VFX::EffectRecipe> recipe{};
		GL_VFX::EffectKey key{};
		GL_SOLAR::EjectionParameters parameters{};
		GL_SOLAR::BeltSnapshot belt{};
		bool beltEnabled{ false };
		double simulationSeconds{ 0.0 };
		double clockOriginSeconds{ 0.0 };
		Tick clockOriginTick{ 0 };

		Tick tickAt(double seconds) const
		{
			const double delta = seconds - clockOriginSeconds;
			const Tick magnitude = GL_VFX::tickFromSeconds(std::abs(delta));
			if (delta < 0.0)
			{
				return magnitude > clockOriginTick ? 0 : clockOriginTick - magnitude;
			}
			return magnitude > INT64_MAX - clockOriginTick ? INT64_MAX : clockOriginTick + magnitude;
		}
		std::uint64_t beltSeed{ 0 };
		std::uint64_t beltDigestValue{ 0 };

		VfxSession session{};
		std::unique_ptr<SolarSourceProvider> provider{};
		Tick currentTarget{ -1 };
		Tick builtPeriodBase{ -1 };
		Tick builtEmitTick{ -1 };
		Tick builtEmitWindowStart{ -1 };
		int builtInterval{ 1080 };
		int lastReplayStepsValue{ 0 };

		std::vector<std::shared_ptr<GLframework::Mesh>> bodyMeshes;
		FrameExtras frameExtras{};
		GL_VFX::WorldSnapshot frozen{};
		std::uint64_t frozenFrame{ 0 };
		bool hasFrozen{ false };
		std::uint64_t generation{ 0 };
		std::vector<GL_VFX::EffectEvent> events{};
		// Official host is frozen while a preview is active (09 §C): advance()
		// keeps the clock but does not step the official session.
		bool frozenByPreview{ false };
		// Smooth presentation (design 10 §2). The anchor is recomputed from the
		// current plan and clock on every beginFrame(); nothing is cached
		// across frames.
		bool smoothSampling{ false };
		GL_FRAME::Sample currentAnchor{};
		double currentAnchorU{ 0.0 };
		std::uint64_t currentPlanKey{ 0 };

		void applySettings(const GL_SOLAR::EjectionSettings& value)
		{
			settings = value;
			haveSettings = true;
			parameters = GL_SOLAR::EjectionParameters{};
			parameters.version = value.version;
			parameters.seed = static_cast<std::uint32_t>(value.seed);
			parameters.intervalTicks = value.intervalTicks;
			parameters.fallProbability = value.fallProbability;
			parameters.sizeRatio = value.sizeRatio;
			parameters.intensity = value.intensity;
			parameters.epochTick = value.epochTick;
			parameters.residueTicks = (recipe && recipe->ribbon.has_value()) ? recipe->ribbon->lifeTicks : 0;
		}

		// Loads the recipe into a candidate key/recipe without touching the
		// live session. Returns false with the error when loading fails.
		bool loadRecipeCandidate(const std::string& path, GL_VFX::EffectKey* outKey,
			std::shared_ptr<const GL_VFX::EffectRecipe>* outRecipe, GL_VFX::Error* outError)
		{
			const GL_VFX::Result<GL_VFX::EffectKey> loaded = store.load(path);
			if (!loaded)
			{
				if (outError != nullptr) *outError = loaded.error;
				return false;
			}
			std::shared_ptr<const GL_VFX::EffectRecipe> found = store.find(loaded.value);
			if (!found)
			{
				if (outError != nullptr)
				{
					*outError = GL_VFX::makeError(GL_VFX::ErrorCode::MissingRecipe, "host", "recipe",
						"recipe store lost the key right after a successful load");
				}
				return false;
			}
			*outKey = loaded.value;
			*outRecipe = std::move(found);
			return true;
		}

		// Rebuilds and adopts a fresh generation at |target|. The old session
		// stays live until the new one has been fully replayed in its own temp
		// world (VfxSession::seek commits atomically).
		GL_VFX::Result<void> rebuild(Tick target, const GL_SOLAR::BeltSnapshot& beltCandidate,
			const GL_SOLAR::EjectionParameters& parametersCandidate,
			const GL_VFX::EffectKey& keyCandidate,
			std::shared_ptr<const GL_VFX::EffectRecipe> recipeCandidate)
		{
			std::unique_ptr<SolarSourceProvider> candidate = std::make_unique<SolarSourceProvider>(
				parametersCandidate, keyCandidate, recipeCandidate, beltCandidate);
			const GL_VFX::Result<void> planned = candidate->rebuildFor(target);
			if (!planned)
			{
				return planned;
			}
			PreparedVfx prepared{};
			prepared.recipes.push_back(recipeCandidate);
			prepared.keys.push_back(keyCandidate);
			const std::uint64_t nextGeneration = session.generation() + 1;
			VfxSession candidateSession;
			candidateSession.adopt(std::move(prepared), nextGeneration);
			const GL_VFX::Result<void> sought = candidateSession.seek(target, *candidate);
			if (!sought)
			{
				return sought; // old session untouched
			}
			session = std::move(candidateSession);
			provider = std::move(candidate);
			key = keyCandidate;
			recipe = std::move(recipeCandidate);
			parameters = parametersCandidate;
			parameters.residueTicks = recipe->ribbon.has_value() ? recipe->ribbon->lifeTicks : 0;
			belt = beltCandidate;
			beltDigestValue = beltDigest(beltCandidate);
			builtPeriodBase = provider->hasPlan() ? provider->plan().periodBaseTick : -1;
			builtEmitTick = provider->hasPlan() ? provider->plan().emitTick : -1;
			builtInterval = parameters.intervalTicks;
			lastReplayStepsValue = provider->replaySteps();
			currentTarget = target;
			generation = session.generation();
			hasFrozen = false;
			frameExtras = FrameExtras{};
			events = provider->takeEvents();
			return GL_VFX::Result<void>::success();
		}

		void clearSession()
		{
			session.shutdown();
			provider.reset();
			currentTarget = -1;
			builtPeriodBase = -1;
			builtEmitTick = -1;
			lastReplayStepsValue = 0;
			events.clear();
			hasFrozen = false;
			frozen = GL_VFX::WorldSnapshot{};
			frameExtras = FrameExtras{};
			generation = session.generation();
		}
	};

	GL_SOLAR::BeltSnapshot snapshotBeltFromBuild(const GL_SOLAR::SolarSystemBuildResult& build)
	{
		return snapshotBelt(build);
	}

	std::shared_ptr<GLframework::Mesh> makeSolarEjectionRockMesh(
		const GL_SOLAR::SolarSystemBuildResult& build, std::uint32_t group)
	{
		if (group >= build.asteroidGroups.size() || !build.asteroidGroups[group].mesh)
			return nullptr;
		const auto& source = build.asteroidGroups[group].mesh;
		const auto material = std::dynamic_pointer_cast<GLframework::PBRMaterial>(source->getMaterial());
		if (!material) return nullptr;
		const auto surface = material->surfaceState();
		auto opaque = std::make_shared<GLframework::PBRMaterial>();
		opaque->setSurface({ surface.albedo, surface.emissiveColor, surface.metallic,
			surface.roughness, surface.ao, surface.emissiveIntensity });
		opaque->setUseIbl(false);
		auto mesh = std::make_shared<GLframework::Mesh>(source->getGeometry(), opaque);
		mesh->setName("Ejected asteroid");
		mesh->setCastShadow(false);
		return mesh;
	}

	void VfxSolarHost::copyBodyMeshesFrom(const VfxSolarHost& source)
	{
		mImpl->bodyMeshes.clear();
		for (const auto& original : source.mImpl->bodyMeshes)
		{
			auto mesh = original ? std::make_shared<GLframework::Mesh>(
				original->getGeometry(), original->getMaterial()) : nullptr;
			if (mesh) mesh->setCastShadow(false);
			mImpl->bodyMeshes.push_back(std::move(mesh));
		}
	}

	VfxSolarHost::VfxSolarHost() : mImpl(std::make_unique<Impl>()) {}
	VfxSolarHost::~VfxSolarHost() = default;

	VfxSolarHost& VfxSolarHost::instance()
	{
		static VfxSolarHost host;
		return host;
	}

	void VfxSolarHost::setCommittedSettings(const GL_SOLAR::EjectionSettings& settings)
	{
		mImpl->applySettings(settings);
	}

	GL_VFX::Result<void> VfxSolarHost::applySceneState(
		const GL_SOLAR::EjectionSettings& settings,
		const GL_SOLAR::SolarSystemBuildResult& build,
		bool beltEnabled, double simulationSeconds, std::uint64_t beltSeed,
		bool preserveClock)
	{
		VfxSolarHost prepared;
		const auto result = prepareSceneState(settings, build, beltEnabled,
			simulationSeconds, beltSeed, prepared, preserveClock);
		if (result) adoptPreparedScene(prepared);
		return result;
	}

	GL_VFX::Result<void> VfxSolarHost::prepareSceneState(
		const GL_SOLAR::EjectionSettings& settings,
		const GL_SOLAR::SolarSystemBuildResult& build,
		bool beltEnabled, double simulationSeconds, std::uint64_t beltSeed,
		VfxSolarHost& prepared, bool preserveClock) const
	{
		const auto valid = GL_SOLAR::validateEjection(settings);
		if (!valid) return valid;

		auto candidate = std::make_unique<Impl>();
		Impl& impl = *candidate;
		impl.session.adopt(PreparedVfx{}, mImpl->session.generation());
		impl.simulationSeconds = simulationSeconds;
		const bool keepClock = preserveClock && mImpl->haveSettings;
		impl.clockOriginSeconds = keepClock ? mImpl->clockOriginSeconds : simulationSeconds;
		impl.clockOriginTick = keepClock ? mImpl->clockOriginTick
			: GL_SOLAR::effectiveSavedTick(settings, simulationSeconds);
		impl.beltSeed = beltSeed;
		impl.beltEnabled = beltEnabled;
		impl.applySettings(settings);
		impl.settings.savedTickExplicit = false;
		const Tick target = impl.tickAt(simulationSeconds);
		const auto beltCandidate = snapshotBelt(build);
		if (settings.present && settings.enabled)
		{
			GL_VFX::Error loadError{};
			if (!impl.loadRecipeCandidate(settings.recipe, &impl.key, &impl.recipe, &loadError))
				return GL_VFX::Result<void>::failure(loadError);
			impl.parameters.residueTicks = impl.recipe->ribbon ? impl.recipe->ribbon->lifeTicks : 0;
		}
		if (beltEnabled && beltCandidate.valid())
		{
			for (std::uint32_t group = 0; group < build.asteroidGroups.size(); ++group)
				impl.bodyMeshes.push_back(makeSolarEjectionRockMesh(build, group));
		}
		if (settings.present && settings.enabled && beltEnabled && beltCandidate.valid())
		{
			const auto rebuilt = impl.rebuild(target, beltCandidate, impl.parameters, impl.key, impl.recipe);
			if (!rebuilt) return rebuilt;
		}
		else
		{
			impl.belt = beltCandidate;
			impl.beltDigestValue = beltDigest(beltCandidate);
			impl.clearSession();
			impl.currentTarget = target;
		}
		prepared.mImpl = std::move(candidate);
		return GL_VFX::Result<void>::success();
	}

	void VfxSolarHost::adoptPreparedScene(VfxSolarHost& prepared) noexcept
	{
		mImpl.swap(prepared.mImpl);
	}

	GL_VFX::Tick VfxSolarHost::tickAt(double simulationSeconds) const
	{
		return mImpl->tickAt(simulationSeconds);
	}

	void VfxSolarHost::advance(
		const GL_SOLAR::SolarSystemBuildResult& build,
		bool beltEnabled,
		GLframework::AppRuntimeContext* /*context*/)
	{
		Impl& impl = *mImpl;
		impl.simulationSeconds = static_cast<double>(build.simulationTimeSeconds);
		impl.beltEnabled = beltEnabled;
		if (impl.frozenByPreview)
		{
			return; // official simulation frozen while a preview is active
		}
		if (!impl.haveSettings || !impl.settings.present || !impl.settings.enabled || !beltEnabled)
		{
			return;
		}
		const GL_SOLAR::BeltSnapshot beltCandidate = snapshotBelt(build);
		const std::uint64_t digest = beltDigest(beltCandidate);
		const Tick target = impl.tickAt(impl.simulationSeconds);

		// Belt geometry change (density/seed/scale rebuild) or no recipe yet:
		// rebuild rather than bridge the flight across the new geometry.
		bool geometryChanged = digest != impl.beltDigestValue || beltCandidate.rocks.size() != impl.belt.rocks.size();
		impl.belt = beltCandidate;
		impl.beltDigestValue = digest;
		if (!beltCandidate.valid())
		{
			return;
		}
		if (impl.recipe == nullptr)
		{
			GL_VFX::EffectKey keyCandidate{};
			std::shared_ptr<const GL_VFX::EffectRecipe> recipeCandidate{};
			GL_VFX::Error loadError{};
			if (!impl.loadRecipeCandidate(impl.settings.recipe, &keyCandidate, &recipeCandidate, &loadError))
			{
				return;
			}
			impl.key = keyCandidate;
			impl.recipe = recipeCandidate;
			impl.parameters.residueTicks = impl.recipe->ribbon.has_value() ? impl.recipe->ribbon->lifeTicks : 0;
			geometryChanged = true;
		}

		bool needsRebuild = geometryChanged || !impl.session.active() || impl.provider == nullptr || !impl.provider->hasPlan();
		if (!needsRebuild)
		{
			const GL_SOLAR::FlightPlan& plan = impl.provider->plan();
			const GL_SOLAR::SolarEjectionSource source(impl.parameters, target);
			const Tick age = target - plan.emitTick;
			const Tick retireAge = static_cast<Tick>(plan.durationTicks) + static_cast<Tick>(plan.residueTicks);
			if (!source.hasCurrentPeriod() || source.currentPeriodIndex() != plan.periodIndex
				|| target < impl.builtEmitTick
				|| (age >= retireAge)
				|| impl.builtInterval != impl.parameters.intervalTicks)
			{
				needsRebuild = true;
			}
			else if (target - impl.currentTarget > 8)
			{
				// Wide jump inside the same period: advanceTo() falls back to
				// seek() in a new generation (only the current period replays).
				needsRebuild = false;
			}
		}

		if (needsRebuild)
		{
			// Between flights the current period is empty. Rebuilding a
			// plan-less session every frame churned a full seek over the target
			// tick range and dropped the interactive frame rate for the whole
			// gap; keep the empty state cheap and only rebuild once the target
			// reaches the next planned emission tick.
			if (impl.provider != nullptr && !impl.provider->hasPlan()
				&& impl.session.active() && !geometryChanged
				&& impl.builtInterval == impl.parameters.intervalTicks)
			{
				const Tick nextEmit = nextEmitTickAfter(impl.parameters, beltCandidate, target);
				if (nextEmit > target)
				{
					impl.currentTarget = target;
					return;
				}
			}
			(void)impl.rebuild(target, beltCandidate, impl.parameters, impl.key, impl.recipe);
			return;
		}

		const GL_VFX::Result<void> advanced = impl.session.advanceTo(target, *impl.provider);
		if (advanced)
		{
			impl.currentTarget = impl.session.currentTick();
		}
		std::vector<GL_VFX::EffectEvent> newEvents = impl.provider->takeEvents();
		impl.events.insert(impl.events.end(), newEvents.begin(), newEvents.end());
		impl.generation = impl.session.generation();
		impl.currentTarget = impl.session.currentTick();
	}

	const GL_SOLAR::FlightPlan* VfxSolarHost::liveBodyPlan() const
	{
		const auto& impl = *mImpl;
		if (!impl.session.active() || !impl.provider || !impl.provider->hasPlan()) return nullptr;
		const auto& plan = impl.provider->plan();
		const Tick tick = impl.session.currentTick();
		return tick >= plan.emitTick && tick < plan.endTick() ? &plan : nullptr;
	}

	const FrameExtras* VfxSolarHost::beginFrame(std::uint64_t frameId)
	{
		Impl& impl = *mImpl;
		impl.currentAnchor = GL_FRAME::Sample{};
		impl.currentAnchorU = 0.0;
		impl.currentPlanKey = 0;
		if (!impl.session.active() || impl.provider == nullptr || !impl.provider->hasPlan())
		{
			impl.frameExtras = FrameExtras{};
			return nullptr;
		}
		const Tick tick = impl.session.currentTick();
		const GL_SOLAR::FlightPlan& plan = impl.provider->plan();
		const Tick age = tick - plan.emitTick;
		const bool outside = age < 0
			|| age >= static_cast<Tick>(plan.durationTicks) + static_cast<Tick>(plan.residueTicks);
		if (outside)
		{
			impl.frameExtras = FrameExtras{};
			return nullptr;
		}
		impl.currentPlanKey = GL_SOLAR::flightPlanKey(plan);

		// Smooth presentation (design 10 §2): derive the continuous anchor from
		// the current plan and the current clock on every call. The integer
		// simulation stays at |tick|; only the presentation sample moves.
		const bool liveBody = liveBodyPlan() != nullptr;
		bool smoothValid = false;
		GL_SOLAR::FlightAnchor anchor{};
		if (impl.smoothSampling && liveBody)
		{
			const double u = GL_SOLAR::continuousTick(impl.simulationSeconds,
				impl.clockOriginSeconds, impl.clockOriginTick);
			impl.currentAnchorU = u;
			anchor = GL_SOLAR::anchorAtTick(plan, u);
			const bool bodyPresent = GL_SOLAR::SolarFlight(plan).bodyPresent(tick);
			smoothValid = anchor.valid && bodyPresent && tick >= plan.emitTick && tick <= plan.endTick();
			if (smoothValid)
			{
				impl.currentAnchor.valid = true;
				impl.currentAnchor.planKey = impl.currentPlanKey;
				impl.currentAnchor.position[0] = anchor.position.x;
				impl.currentAnchor.position[1] = anchor.position.y;
				impl.currentAnchor.position[2] = anchor.position.z;
				impl.currentAnchor.arcLength = anchor.arcLength;
				impl.currentAnchor.emitScale = anchor.emitScale;
				impl.currentAnchor.radianceScale = anchor.radianceScale;
				impl.currentAnchor.segmentId = anchor.segmentId;
				impl.currentAnchor.reset = false;
			}
		}
		if (!impl.hasFrozen || impl.frozenFrame != frameId)
		{
			impl.frameExtras = impl.session.freeze(frameId);
			if (liveBody && plan.referenceGroup < impl.bodyMeshes.size())
			{
				const auto& mesh = impl.bodyMeshes[plan.referenceGroup];
				if (mesh && smoothValid)
				{
					// The body, the camera follow target and the trail head
					// share the same continuous anchor.
					mesh->setPosition(glm::vec3(static_cast<float>(anchor.position.x),
						static_cast<float>(anchor.position.y), static_cast<float>(anchor.position.z)));
					mesh->setScale(glm::vec3(static_cast<float>(plan.bodyScale)));
					impl.frameExtras.extraMeshes.push_back(mesh);
				}
				else
				{
					const auto position = GL_SOLAR::SolarFlight(plan).bodyPosition(tick);
					if (mesh && position)
					{
						mesh->setPosition(glm::vec3(position.value.x, position.value.y, position.value.z));
						mesh->setScale(glm::vec3(static_cast<float>(plan.bodyScale)));
						impl.frameExtras.extraMeshes.push_back(mesh);
					}
				}
			}
			impl.frozenFrame = frameId;
			impl.hasFrozen = true;
			if (impl.frameExtras.snapshot != nullptr)
			{
				impl.frozen = *impl.frameExtras.snapshot;
			}
		}
		// Publish the smooth anchor on the frame extras. The frozen snapshot is
		// still the authoritative integer-tick state; the anchor only adjusts
		// the presentation of the solar ejection effect.
		impl.frameExtras.smoothAnchor = GL_VFX::SmoothAnchor{};
		if (smoothValid && impl.frameExtras.snapshot != nullptr)
		{
			const GL_VFX::EffectId effectId = solarEjectionEffectId(*impl.frameExtras.snapshot);
			if (effectId.valid())
			{
				GL_VFX::SmoothAnchor& out = impl.frameExtras.smoothAnchor;
				out.active = true;
				out.effectId = effectId;
				out.u = impl.currentAnchorU;
				out.position = anchor.position;
				out.arcLength = anchor.arcLength;
				out.emitScale = anchor.emitScale;
				out.radianceScale = anchor.radianceScale;
				out.segmentId = anchor.segmentId;
			}
		}
		return &impl.frameExtras;
	}

	void VfxSolarHost::shutdown()
	{
		Impl& impl = *mImpl;
		impl.bodyMeshes.clear();
		impl.provider.reset();
		impl.session.shutdown();
		impl.store.clear();
		impl.recipe.reset();
		impl.key = GL_VFX::EffectKey{};
		impl.belt = GL_SOLAR::BeltSnapshot{};
		impl.beltDigestValue = 0;
		impl.haveSettings = false;
		impl.beltEnabled = false;
		impl.settings = GL_SOLAR::EjectionSettings{};
		impl.parameters = GL_SOLAR::EjectionParameters{};
		impl.currentTarget = -1;
		impl.clockOriginSeconds = 0.0;
		impl.clockOriginTick = 0;
		impl.builtPeriodBase = -1;
		impl.builtEmitTick = -1;
		impl.lastReplayStepsValue = 0;
		impl.events.clear();
		impl.hasFrozen = false;
		impl.frozen = GL_VFX::WorldSnapshot{};
		impl.frameExtras = FrameExtras{};
		impl.frozenFrame = 0;
		impl.generation = impl.session.generation();
		impl.frozenByPreview = false;
	}

	GL_VFX::Result<void> VfxSolarHost::applyPreviewState(
		const GL_SOLAR::EjectionSettings& settings,
		const GL_SOLAR::BeltSnapshot& belt,
		bool beltEnabled,
		double simulationSeconds)
	{
		const auto applied = applyPreviewStateAtTick(settings, belt, beltEnabled,
			GL_VFX::tickFromSeconds(simulationSeconds));
		if (applied) mImpl->clockOriginSeconds = simulationSeconds;
		return applied;
	}

	GL_VFX::Result<void> VfxSolarHost::applyPreviewStateAtTick(
		const GL_SOLAR::EjectionSettings& settings,
		const GL_SOLAR::BeltSnapshot& belt, bool beltEnabled, Tick target)
	{
		// Independent preview host: never reads or writes the official
		// singleton's state. Validation, recipe loading and the replayed
		// candidate all happen here before anything is adopted (a failure
		// leaves the previous preview generation untouched).
		Impl& impl = *mImpl;
		impl.simulationSeconds = GL_VFX::secondsFromTick(target);
		impl.beltEnabled = beltEnabled;
		const GL_VFX::Result<void> valid = GL_SOLAR::validateEjection(settings);
		if (!valid)
		{
			return valid;
		}
		impl.clockOriginSeconds = impl.simulationSeconds;
		impl.clockOriginTick = target;
		if (!settings.present || !settings.enabled || !beltEnabled || !belt.valid())
		{
			impl.applySettings(settings);
			impl.belt = belt;
			impl.beltDigestValue = beltDigest(belt);
			impl.clearSession();
			return GL_VFX::Result<void>::success();
		}
		GL_VFX::EffectKey keyCandidate{};
		std::shared_ptr<const GL_VFX::EffectRecipe> recipeCandidate{};
		GL_VFX::Error loadError{};
		if (!impl.loadRecipeCandidate(settings.recipe, &keyCandidate, &recipeCandidate, &loadError))
		{
			return GL_VFX::Result<void>::failure(loadError);
		}
		impl.applySettings(settings);
		// The plan's residue window comes from the recipe's ribbon lifetime;
		// applySceneState() sets it before rebuilding, applyPreviewState() must
		// use the same effective parameters so a preview host and the official
		// host agree on retireTick (and on drain timing) for identical input.
		GL_SOLAR::EjectionParameters previewParameters = impl.parameters;
		previewParameters.residueTicks = recipeCandidate->ribbon.has_value() ? recipeCandidate->ribbon->lifeTicks : 0;
		return impl.rebuild(target, belt, previewParameters, keyCandidate, recipeCandidate);
	}

	void VfxSolarHost::setFrozenByPreview(bool frozen)
	{
		mImpl->frozenByPreview = frozen;
	}

	bool VfxSolarHost::frozenByPreview() const
	{
		return mImpl->frozenByPreview;
	}

	GL_VFX::Result<void> VfxSolarHost::advancePreviewTo(GL_VFX::Tick target)
	{
		// Preview clock stepper: the preview host has already applied its draft
		// state at |simulationSeconds|; this moves the session to the integer
		// tick. A same tick is a no-op; a backwards or wide jump rebuilds only
		// the current period in a new generation.
		Impl& impl = *mImpl;
		if (target < impl.currentTarget)
		{
			return GL_VFX::Result<void>::failure(GL_VFX::makeError(GL_VFX::ErrorCode::OutOfRange,
				"preview", "tick", "preview tick must not move backwards"));
		}
		if (!impl.session.active() || impl.provider == nullptr)
		{
			return GL_VFX::Result<void>::success();
		}
		if (!impl.provider->hasPlan())
		{
			impl.currentTarget = target;
			return GL_VFX::Result<void>::success();
		}
		const Tick current = impl.session.currentTick();
		if (target == current)
		{
			return GL_VFX::Result<void>::success();
		}
		const GL_SOLAR::FlightPlan& plan = impl.provider->plan();
		const Tick retireAge = static_cast<Tick>(plan.durationTicks) + static_cast<Tick>(plan.residueTicks);
		const Tick age = target - plan.emitTick;
		const bool mustRebuild = target > current + 8 || age >= retireAge;
		if (mustRebuild)
		{
			return impl.rebuild(target, impl.belt, impl.parameters, impl.key, impl.recipe);
		}
		const GL_VFX::Result<void> advanced = impl.session.advanceTo(target, *impl.provider);
		if (advanced)
		{
			impl.currentTarget = impl.session.currentTick();
		}
		std::vector<GL_VFX::EffectEvent> newEvents = impl.provider->takeEvents();
		impl.events.insert(impl.events.end(), newEvents.begin(), newEvents.end());
		impl.generation = impl.session.generation();
		return advanced;
	}

	bool VfxSolarHost::active() const
	{
		return mImpl->session.active();
	}

	std::uint64_t VfxSolarHost::generation() const
	{
		return mImpl->generation;
	}

	GL_VFX::Tick VfxSolarHost::currentTick() const
	{
		return mImpl->currentTarget;
	}

	int VfxSolarHost::lastReplaySteps() const
	{
		return mImpl->lastReplayStepsValue;
	}

	const std::vector<GL_VFX::EffectEvent>& VfxSolarHost::recentEvents() const
	{
		return mImpl->events;
	}

	GL_VFX::Result<void> VfxSolarHost::validateReplayTarget(const GL_SOLAR::FlightPlan& plan, GL_VFX::Tick targetTick)
	{
		// 10 §2: a skipped old period / pre-emission tick is the empty state;
		// a flight past its residue window (age >= D + residue) is the empty
		// state too. Only a still-live plan can need a replay, and that replay
		// is limited to 900 fixed steps (age <= 899).
		const Tick age = targetTick - plan.emitTick;
		const Tick retireAge = static_cast<Tick>(plan.durationTicks) + static_cast<Tick>(plan.residueTicks);
		if (age < 0 || age >= retireAge)
		{
			return GL_VFX::Result<void>::success();
		}
		const Tick steps = age + 1;
		if (steps > kReplayBudget)
		{
			return GL_VFX::Result<void>::failure(GL_VFX::makeError(GL_VFX::ErrorCode::OutOfRange,
				"host", "replay",
				"replay budget exceeded: a live plan would replay " + std::to_string(steps) + " fixed steps (limit 900)",
				static_cast<int>(steps)));
		}
		return GL_VFX::Result<void>::success();
	}

	const GL_SOLAR::EjectionSettings& VfxSolarHost::committedSettings() const
	{
		return mImpl->settings;
	}

	const GL_VFX::RecipeStore& VfxSolarHost::recipes() const
	{
		return mImpl->store;
	}

	const FrameExtras& VfxSolarHost::lastFrameExtras() const
	{
		return mImpl->frameExtras;
	}

	void VfxSolarHost::setSmoothSampling(bool enabled)
	{
		mImpl->smoothSampling = enabled;
	}

	bool VfxSolarHost::smoothSampling() const
	{
		return mImpl->smoothSampling;
	}

	GL_FRAME::Sample VfxSolarHost::currentAnchor() const
	{
		return mImpl->currentAnchor;
	}

	double VfxSolarHost::currentAnchorU() const
	{
		return mImpl->currentAnchorU;
	}

	std::uint64_t VfxSolarHost::currentPlanKey() const
	{
		return mImpl->currentPlanKey;
	}

	double VfxSolarHost::clockOriginSeconds() const
	{
		return mImpl->clockOriginSeconds;
	}

	std::int64_t VfxSolarHost::clockOriginTick() const
	{
		return mImpl->clockOriginTick;
	}

	GL_VFX::Result<void> VfxSolarHost::capture(GLengine::Serialization::PropertyBag& candidate, double simulationSeconds) const
	{
		const Impl& impl = *mImpl;
		if (!impl.haveSettings || !impl.settings.present)
		{
			return GL_VFX::Result<void>::success();
		}
		GL_SOLAR::EjectionSettings settings = impl.settings;
		// Preserve the exact loaded tick and advance by relative simulation time.
		settings.savedTick = impl.tickAt(simulationSeconds);
		settings.savedTickExplicit = false;
		return GL_SOLAR::encodeEjection(settings, candidate);
	}

	SolarEjectionStatus VfxSolarHost::status() const
	{
		const Impl& impl = *mImpl;
		SolarEjectionStatus status{};
		status.active = impl.session.active();
		status.enabled = impl.haveSettings && impl.settings.present && impl.settings.enabled;
		status.beltReady = impl.belt.valid() && impl.beltEnabled;
		status.waiting = status.enabled && !status.beltReady;
		status.currentTick = impl.currentTarget;
		status.generation = impl.session.generation();
		if (impl.provider != nullptr && impl.provider->hasPlan())
		{
			const GL_SOLAR::FlightPlan& plan = impl.provider->plan();
			const Tick tick = impl.session.currentTick();
			status.periodIndex = static_cast<std::int64_t>(plan.periodIndex);
			status.emitTick = plan.emitTick;
			status.durationTicks = plan.durationTicks;
			status.retireTick = plan.retireTick();
			status.outcome = GL_SOLAR::ejectionOutcomeName(plan.outcome);
			status.bodyPresent = liveBodyPlan() != nullptr;
			status.draining = tick >= plan.endTick();
			const GL_SOLAR::SolarFlight flight(plan);
			if (flight.bodyPresent(tick))
			{
				const GL_VFX::Result<GL_VFX::Vec3> position = flight.bodyPosition(tick);
				if (position)
				{
					status.bodyPosition = position.value;
				}
			}
			status.bodyRadius = plan.bodyRadius;
			status.referenceGroup = plan.referenceGroup;
			status.referenceIndex = plan.referenceIndex;
			status.bodyScale = plan.bodyScale;
		}
		const GL_VFX::WorldSnapshot snapshot = impl.session.active() ? impl.session.snapshot() : GL_VFX::WorldSnapshot{};
		status.effectLive = snapshot.stats.liveEffects;
		status.liveParticles = snapshot.stats.liveParticles;
		if (!snapshot.effects.empty())
		{
			status.centerlineSamples = static_cast<int>(snapshot.effects.front().centerline.size());
		}
		// Between flights the current period is empty; derive the next planned
		// emission from the same protocol the host uses, without changing the
		// session or fabricating history.
		if (status.enabled && status.beltReady && impl.belt.valid()
			&& !(impl.provider != nullptr && impl.provider->hasPlan()))
		{
			const Tick nextEmit = nextEmitTickAfter(impl.parameters, impl.belt, impl.currentTarget);
			if (nextEmit >= 0)
			{
				status.hasNextEmit = true;
				status.nextEmitTick = nextEmit;
			}
		}
		return status;
	}
}
