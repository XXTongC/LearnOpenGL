// VFX effect system — editor preview controller (task book 07 C7, 09 §C, V10).
//
// The preview is an independent VfxSolarHost instance. begin()/beginDrag()/
// updateDrag() never touch the official host singleton, the editor document or
// the transaction log; they only freeze the official host while a preview is
// displayed and expose the preview's frozen frame for the renderer.
//
// A preview starts at the first ejection flight at or after the caller's
// simulation tick: a flight already in progress is shown at the current tick,
// a future flight is shown from its emit tick (so the storyboard is visible
// immediately and keeps advancing with VfxPreview::advance()).

#include "application/VfxPreview.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <utility>

#include "application/VfxSolarHost.h"
#include "engine/vfx/RecipeStore.h"
#include "engine/vfx/VfxTypes.h"
#include "scene/solar/SolarEjectionSource.h"
#include "scene/solar/SolarEjectionSettings.h"

namespace GL_RUNTIME
{
	namespace
	{
		using GL_VFX::Tick;

		bool sameTunables(const GL_SOLAR::EjectionSettings& a, const GL_SOLAR::EjectionSettings& b)
		{
			return a.present == b.present
				&& a.version == b.version
				&& a.enabled == b.enabled
				&& a.recipe == b.recipe
				&& a.seed == b.seed
				&& a.intervalTicks == b.intervalTicks
				&& a.fallProbability == b.fallProbability
				&& a.sizeRatio == b.sizeRatio
				&& a.intensity == b.intensity
				&& a.epochTick == b.epochTick;
		}

		// Effective preview draft: previews are always "enabled" drafts at
		// version 1 even when the document has no ejection group yet (the
		// panel's preview buttons on an untouched document start from the
		// defaults). Outcome previews force the storyboard ending.
		GL_SOLAR::EjectionSettings effectiveDraft(const GL_SOLAR::EjectionSettings& draft, PreviewMode mode)
		{
			GL_SOLAR::EjectionSettings effective = draft;
			effective.present = true;
			effective.enabled = true;
			if (mode == PreviewMode::Impact)
			{
				effective.fallProbability = 1.0f;
			}
			else if (mode == PreviewMode::Escape)
			{
				effective.fallProbability = 0.0f;
			}
			return effective;
		}

		int recipeResidueTicks(const GL_SOLAR::EjectionSettings& effective, GL_VFX::EffectKey* keyOut = nullptr)
		{
			GL_VFX::RecipeStore store;
			const GL_VFX::Result<GL_VFX::EffectKey> key = store.load(effective.recipe);
			if (!key)
			{
				return -1;
			}
			const std::shared_ptr<const GL_VFX::EffectRecipe> recipe = store.find(key.value);
			if (!recipe)
			{
				return -1;
			}
			if (keyOut != nullptr)
			{
				*keyOut = key.value;
			}
			return recipe->ribbon.has_value() ? recipe->ribbon->lifeTicks : 0;
		}

		// First flight at or after |simulationSeconds|: in-progress flight is
		// shown at the current tick, a future flight from its emit tick.
		GL_SOLAR::EjectionParameters previewParameters(const GL_SOLAR::EjectionSettings& effective)
		{
			GL_SOLAR::EjectionParameters params{};
			params.version = effective.version;
			params.seed = static_cast<std::uint32_t>(effective.seed);
			params.intervalTicks = effective.intervalTicks;
			params.fallProbability = effective.fallProbability;
			params.sizeRatio = effective.sizeRatio;
			params.intensity = effective.intensity;
			params.epochTick = effective.epochTick;
			const int residue = recipeResidueTicks(effective);
			params.residueTicks = residue < 0 ? 60 : residue;
			return GL_SOLAR::ejectionParametersFromSettings(params);
		}

		GL_VFX::Result<Tick> previewStartTick(
			const GL_SOLAR::EjectionSettings& effective,
			const GL_SOLAR::BeltSnapshot& belt,
			Tick simTick, PreviewMode mode)
		{
			const GL_SOLAR::EjectionParameters params = previewParameters(effective);

			GL_SOLAR::SolarEjectionSource source(params, simTick);
			if (!source.hasCurrentPeriod())
			{
				// Before the epoch: show the first period from its emit tick.
				if (params.epochTick < 0)
				{
					return GL_VFX::Result<Tick>::failure(GL_VFX::makeError(GL_VFX::ErrorCode::InvalidField,
						"preview", "tick", "ejection epoch must be non-negative"));
				}
				const GL_SOLAR::SolarEjectionSource first(params, params.epochTick);
				if (!first.hasCurrentPeriod())
				{
					return GL_VFX::Result<Tick>::failure(GL_VFX::makeError(GL_VFX::ErrorCode::OutOfRange,
						"preview", "tick", "no ejection period exists at or after the epoch"));
				}
				const GL_VFX::Result<GL_SOLAR::FlightPlan> planned = first.plan(0, belt);
				if (!planned)
				{
					return GL_VFX::Result<Tick>::failure(planned.error);
				}
				return GL_VFX::Result<Tick>::success(planned.value.emitTick);
			}

			const GL_VFX::Result<GL_SOLAR::FlightPlan> planned = source.plan(0, belt);
			if (!planned)
			{
				return GL_VFX::Result<Tick>::failure(planned.error);
			}
			const GL_SOLAR::FlightPlan& plan = planned.value;
			if (simTick < plan.emitTick)
			{
				return GL_VFX::Result<Tick>::success(plan.emitTick);
			}
			// A drag can inspect residual particles. Outcome previews need a
			// live body to follow, so skip a tail-only interval.
			if (simTick < (mode == PreviewMode::Edit ? plan.retireTick() : plan.endTick()))
			{
				return GL_VFX::Result<Tick>::success(simTick);
			}
			// Preview the next period's flight
			// from its emit tick.
			const std::uint64_t nextIndex = plan.periodIndex + 1;
			// Overflow-safe next period base (MSVC has no __int128).
			const std::uint64_t maxTick = 9223372036854775807ULL;
			const std::uint64_t epoch = params.epochTick > 0
				? static_cast<std::uint64_t>(params.epochTick)
				: 0ULL;
			const std::uint64_t step = static_cast<std::uint64_t>(params.intervalTicks);
			if (params.epochTick < 0 || step == 0 || nextIndex > (maxTick - epoch) / step)
			{
				return GL_VFX::Result<Tick>::success(simTick);
			}
			const Tick nextBase = static_cast<Tick>(epoch + step * nextIndex);
			const GL_SOLAR::SolarEjectionSource next(params, nextBase);
			if (!next.hasCurrentPeriod())
			{
				return GL_VFX::Result<Tick>::success(simTick);
			}
			const GL_VFX::Result<GL_SOLAR::FlightPlan> nextPlanned = next.plan(0, belt);
			if (!nextPlanned)
			{
				return GL_VFX::Result<Tick>::failure(nextPlanned.error);
			}
			return GL_VFX::Result<Tick>::success(nextPlanned.value.emitTick);
		}
	}

	struct VfxPreview::Impl
	{
		std::unique_ptr<VfxSolarHost> host{};
		bool active{ false };
		bool previewing{ false };
		bool dragging{ false };
		bool officialFrozen{ false };
		PreviewToken token{};
		PreviewMode mode{ PreviewMode::Edit };
		std::uint64_t sceneGeneration{ 0 };
		std::uint64_t previewGeneration{ 0 };
		GL_SOLAR::BeltSnapshot belt{};
		GL_SOLAR::EjectionSettings baseline{};
		GL_SOLAR::EjectionSettings draft{};
		Tick anchorTick{ 0 };
		Tick previewTick{ 0 };
		Tick previewOriginTick{ 0 };
		double previewSeconds{ 0.0 };
	};

	VfxPreview::VfxPreview() : mImpl(std::make_unique<Impl>()) {}
	VfxPreview::~VfxPreview() = default;

	VfxPreview& VfxPreview::instance()
	{
		static VfxPreview preview;
		return preview;
	}

	GL_VFX::Result<PreviewToken> VfxPreview::begin(
		const GL_SOLAR::EjectionSettings& draft,
		PreviewMode mode,
		const GL_SOLAR::SolarSystemBuildResult& belt,
		double simulationSeconds,
		std::uint64_t sceneGeneration)
	{
		const GL_SOLAR::BeltSnapshot snapshot = snapshotBeltFromBuild(belt);
		return begin(draft, mode, snapshot, simulationSeconds, sceneGeneration);
	}

	GL_VFX::Result<PreviewToken> VfxPreview::begin(
		const GL_SOLAR::EjectionSettings& draft,
		PreviewMode mode,
		const GL_SOLAR::BeltSnapshot& belt,
		double simulationSeconds,
		std::uint64_t sceneGeneration)
	{
		Impl& impl = *mImpl;
		if (!belt.valid())
		{
			return GL_VFX::Result<PreviewToken>::failure(GL_VFX::makeError(GL_VFX::ErrorCode::InvalidField,
				"preview", "belt", "belt snapshot is empty or has invalid radii"));
		}
		const GL_SOLAR::EjectionSettings effective = effectiveDraft(draft, mode);
		const GL_VFX::Result<void> valid = GL_SOLAR::validateEjection(effective);
		if (!valid)
		{
			return GL_VFX::Result<PreviewToken>::failure(valid.error);
		}
		const GL_VFX::Result<Tick> anchor = previewStartTick(effective, belt, VfxSolarHost::instance().tickAt(simulationSeconds), mode);
		if (!anchor)
		{
			return GL_VFX::Result<PreviewToken>::failure(anchor.error);
		}

		// Build the candidate preview host in a fresh instance; only swap it in
		// once the state was applied and the current period replayed.
		std::unique_ptr<VfxSolarHost> candidate = std::make_unique<VfxSolarHost>();
		const GL_VFX::Result<void> applied = candidate->applyPreviewStateAtTick(
			effective, belt, true, anchor.value);
		if (!applied)
		{
			return GL_VFX::Result<PreviewToken>::failure(applied.error);
		}

		// An outcome or edit preview restarts the preview generation.
		candidate->copyBodyMeshesFrom(VfxSolarHost::instance());
		impl.host = std::move(candidate);
		++impl.previewGeneration;
		impl.active = true;
		impl.previewing = true;
		impl.dragging = false;
		impl.mode = mode;
		impl.sceneGeneration = sceneGeneration;
		impl.belt = belt;
		impl.draft = effective;
		impl.baseline = GL_SOLAR::EjectionSettings{};
		impl.anchorTick = anchor.value;
		impl.previewTick = anchor.value;
		impl.previewOriginTick = anchor.value;
		impl.previewSeconds = 0.0;
		impl.token = PreviewToken{};
		impl.token.sceneGeneration = sceneGeneration;
		impl.token.previewGeneration = impl.previewGeneration;
		impl.token.hostGeneration = VfxSolarHost::instance().generation();
		impl.token.mode = mode;
		impl.token.valid = true;
		if (!impl.officialFrozen)
		{
			impl.officialFrozen = true;
			VfxSolarHost::instance().setFrozenByPreview(true);
		}
		return GL_VFX::Result<PreviewToken>::success(impl.token);
	}

	GL_VFX::Result<void> VfxPreview::close(const PreviewToken& token)
	{
		Impl& impl = *mImpl;
		if (!impl.active || !impl.token.valid || !(impl.token == token))
		{
			return GL_VFX::Result<void>::failure(GL_VFX::makeError(GL_VFX::ErrorCode::StaleHandle,
				"preview", "token", "preview token is stale; the preview was already closed or replaced"));
		}
		shutdown();
		return GL_VFX::Result<void>::success();
	}

	GL_VFX::Result<PreviewToken> VfxPreview::beginDrag(
		const GL_SOLAR::EjectionSettings& committed,
		const GL_SOLAR::BeltSnapshot& belt,
		double simulationSeconds,
		std::uint64_t sceneGeneration)
	{
		Impl& impl = *mImpl;
		if (!belt.valid())
		{
			return GL_VFX::Result<PreviewToken>::failure(GL_VFX::makeError(GL_VFX::ErrorCode::InvalidField,
				"preview", "belt", "belt snapshot is empty or has invalid radii"));
		}
		const GL_SOLAR::EjectionSettings effective = effectiveDraft(committed, PreviewMode::Edit);
		const GL_VFX::Result<void> valid = GL_SOLAR::validateEjection(effective);
		if (!valid)
		{
			return GL_VFX::Result<PreviewToken>::failure(valid.error);
		}
		const GL_VFX::Result<Tick> anchor = previewStartTick(effective, belt, VfxSolarHost::instance().tickAt(simulationSeconds), PreviewMode::Edit);
		if (!anchor)
		{
			return GL_VFX::Result<PreviewToken>::failure(anchor.error);
		}
		// A drag replaces any previous preview; baseline = committed values.
		impl.host.reset();
		++impl.previewGeneration;
		impl.active = true;
		impl.previewing = false;
		impl.dragging = true;
		impl.mode = PreviewMode::Edit;
		impl.sceneGeneration = sceneGeneration;
		impl.belt = belt;
		impl.baseline = committed;
		impl.draft = effective;
		impl.anchorTick = anchor.value;
		impl.previewTick = anchor.value;
		impl.previewOriginTick = anchor.value;
		impl.previewSeconds = 0.0;
		impl.token = PreviewToken{};
		impl.token.sceneGeneration = sceneGeneration;
		impl.token.previewGeneration = impl.previewGeneration;
		impl.token.hostGeneration = VfxSolarHost::instance().generation();
		impl.token.mode = PreviewMode::Edit;
		impl.token.valid = true;
		if (!impl.officialFrozen)
		{
			impl.officialFrozen = true;
			VfxSolarHost::instance().setFrozenByPreview(true);
		}
		return GL_VFX::Result<PreviewToken>::success(impl.token);
	}

	GL_VFX::Result<PreviewToken> VfxPreview::updateDrag(
		const PreviewToken& token,
		const GL_SOLAR::EjectionSettings& draft,
		double /*simulationSeconds*/)
	{
		Impl& impl = *mImpl;
		if (!impl.active || !impl.dragging || !(impl.token == token))
		{
			return GL_VFX::Result<PreviewToken>::failure(GL_VFX::makeError(GL_VFX::ErrorCode::StaleHandle,
				"preview", "token", "drag token is stale; the drag was already finished or replaced"));
		}
		const GL_SOLAR::EjectionSettings effective = effectiveDraft(draft, PreviewMode::Edit);
		const GL_VFX::Result<void> valid = GL_SOLAR::validateEjection(effective);
		if (!valid)
		{
			// Invalid draft: keep the previous preview frame and the drag open
			// so the slider can return to a valid value (the caller reports the
			// error; Esc/cancelDrag restores the original values).
			return GL_VFX::Result<PreviewToken>::failure(valid.error);
		}
		// Replay the temporary draft at the drag's anchored tick in a fresh
		// preview generation without recording anything.
		std::unique_ptr<VfxSolarHost> candidate = std::make_unique<VfxSolarHost>();
		const GL_VFX::Result<void> applied = candidate->applyPreviewStateAtTick(
			effective, impl.belt, true, impl.anchorTick);
		if (!applied)
		{
			return GL_VFX::Result<PreviewToken>::failure(applied.error);
		}
		candidate->copyBodyMeshesFrom(VfxSolarHost::instance());
		impl.host = std::move(candidate);
		++impl.previewGeneration;
		impl.draft = effective;
		impl.previewTick = impl.anchorTick;
		impl.previewOriginTick = impl.anchorTick;
		impl.previewSeconds = 0.0;
		impl.previewing = true;
		impl.token.previewGeneration = impl.previewGeneration;
		impl.token.hostGeneration = VfxSolarHost::instance().generation();
		impl.token.valid = true;
		return GL_VFX::Result<PreviewToken>::success(impl.token);
	}

	GL_VFX::Result<void> VfxPreview::endDrag(
		const PreviewToken& token,
		const GL_SOLAR::EjectionSettings& draft,
		const std::function<bool(const GL_SOLAR::EjectionSettings&, std::string*)>& commit,
		std::string* error)
	{
		Impl& impl = *mImpl;
		if (!impl.active || !impl.dragging || !(impl.token == token))
		{
			if (error != nullptr) *error = "drag token is stale; the drag was already finished or replaced";
			return GL_VFX::Result<void>::failure(GL_VFX::makeError(GL_VFX::ErrorCode::StaleHandle,
				"preview", "token", "drag token is stale; the drag was already finished or replaced"));
		}
		const GL_SOLAR::EjectionSettings effective = effectiveDraft(draft, PreviewMode::Edit);
		const GL_VFX::Result<void> valid = GL_SOLAR::validateEjection(effective);
		if (!valid)
		{
			if (error != nullptr) *error = valid.error.toString();
			shutdown();
			return GL_VFX::Result<void>::failure(valid.error);
		}
		// Merge the whole drag into ONE commit (one transaction record / one
		// undo step). No change -> no commit and no record.
		if (!sameTunables(effective, impl.baseline) || GL_SOLAR::EjectionSettings{}.present != impl.baseline.present)
		{
			const bool committed = commit ? commit(effective, error) : true;
			if (!committed)
			{
				// Commit refused: restore the original values and record nothing.
				shutdown();
				if (error != nullptr && error->empty()) *error = "the commit callback rejected the ejected settings";
				return GL_VFX::Result<void>::failure(GL_VFX::makeError(GL_VFX::ErrorCode::InvalidField,
					"preview", "commit", error->empty() ? std::string("the commit callback rejected the ejected settings") : *error));
			}
		}
		shutdown();
		return GL_VFX::Result<void>::success();
	}

	void VfxPreview::cancelDrag(const PreviewToken& token)
	{
		Impl& impl = *mImpl;
		if (!impl.active || !impl.dragging || !(impl.token == token))
		{
			return;
		}
		shutdown();
	}

	bool VfxPreview::active() const
	{
		return mImpl->active;
	}

	bool VfxPreview::dragging() const
	{
		return mImpl->dragging;
	}

	PreviewToken VfxPreview::token() const
	{
		return mImpl->token;
	}

	PreviewMode VfxPreview::mode() const
	{
		return mImpl->mode;
	}

	bool VfxPreview::previewing() const
	{
		return mImpl->active && mImpl->previewing && mImpl->host != nullptr;
	}

	void VfxPreview::advance(double deltaSeconds)
	{
		Impl& impl = *mImpl;
		if (!impl.active || !impl.previewing || impl.host == nullptr)
		{
			return;
		}
		if (!(deltaSeconds > 0.0))
		{
			return;
		}
		impl.previewSeconds += deltaSeconds;
		const Tick elapsed = GL_VFX::tickFromSeconds(impl.previewSeconds);
		const Tick next = elapsed > INT64_MAX - impl.previewOriginTick ? INT64_MAX : impl.previewOriginTick + elapsed;
		if (next <= impl.previewTick)
		{
			return;
		}
		if (impl.host->advancePreviewTo(next))
		{
			impl.previewTick = next;
		}
	}

	void VfxPreview::seekTo(std::int64_t tick)
	{
		Impl& impl = *mImpl;
		if (!impl.active || !impl.previewing || impl.host == nullptr || tick < 0)
		{
			return;
		}
		if (tick >= impl.previewTick)
		{
			if (impl.host->advancePreviewTo(tick))
			{
				impl.previewTick = tick;
				impl.previewOriginTick = tick;
				impl.previewSeconds = 0.0;
			}
			return;
		}
		// Rewind: rebuild the current period at the requested tick.
		std::unique_ptr<VfxSolarHost> candidate = std::make_unique<VfxSolarHost>();
		if (candidate->applyPreviewStateAtTick(impl.draft, impl.belt, true, tick))
		{
			candidate->copyBodyMeshesFrom(VfxSolarHost::instance());
			impl.host = std::move(candidate);
			++impl.previewGeneration;
			impl.token.previewGeneration = impl.previewGeneration;
			impl.previewTick = tick;
			impl.previewOriginTick = tick;
			impl.previewSeconds = 0.0;
		}
	}

	const FrameExtras* VfxPreview::frameExtras(std::uint64_t frameId)
	{
		Impl& impl = *mImpl;
		if (!impl.active || !impl.previewing || impl.host == nullptr)
		{
			return nullptr;
		}
		return impl.host->beginFrame(frameId);
	}

	PreviewFrame VfxPreview::frame() const
	{
		const Impl& impl = *mImpl;
		PreviewFrame out{};
		out.active = impl.active;
		out.previewGeneration = impl.previewGeneration;
		out.sceneGeneration = impl.sceneGeneration;
		out.mode = impl.mode;
		if (impl.host != nullptr)
		{
			const SolarEjectionStatus status = impl.host->status();
			out.hasSnapshot = impl.host->lastFrameExtras().hasVfx();
			out.tick = status.currentTick;
			out.emitTick = status.emitTick;
			out.durationTicks = status.durationTicks;
			out.outcome = status.outcome;
			out.liveEffects = status.effectLive;
			out.liveParticles = status.liveParticles;
			out.centerlineSamples = status.centerlineSamples;
			out.bodyPresent = status.bodyPresent;
			out.bodyPosition = status.bodyPosition;
			out.bodyRadius = status.bodyRadius;
		}
		const FrameExtras& official = VfxSolarHost::instance().lastFrameExtras();
		out.hasOfficialSnapshot = official.hasVfx();
		out.officialTick = VfxSolarHost::instance().currentTick();
		return out;
	}

	bool VfxPreview::officialFrozen() const
	{
		return mImpl->officialFrozen;
	}

	void VfxPreview::setOfficialFrozen(bool frozen)
	{
		mImpl->officialFrozen = frozen;
		VfxSolarHost::instance().setFrozenByPreview(frozen);
	}

	void VfxPreview::shutdown()
	{
		Impl& impl = *mImpl;
		impl.host.reset();
		impl.active = false;
		impl.previewing = false;
		impl.dragging = false;
		impl.token = PreviewToken{};
		impl.mode = PreviewMode::Edit;
		impl.belt = GL_SOLAR::BeltSnapshot{};
		impl.baseline = GL_SOLAR::EjectionSettings{};
		impl.draft = GL_SOLAR::EjectionSettings{};
		impl.anchorTick = 0;
		impl.previewTick = 0;
		impl.previewOriginTick = 0;
		impl.previewSeconds = 0.0;
		if (impl.officialFrozen)
		{
			impl.officialFrozen = false;
			VfxSolarHost::instance().setFrozenByPreview(false);
		}
	}

	VfxSolarHost* VfxPreview::previewHost()
	{
		return mImpl->host.get();
	}
}
