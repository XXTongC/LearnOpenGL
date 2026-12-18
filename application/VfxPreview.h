#pragma once

// VFX effect system — editor preview controller (task book 07 C7, 09 §C, V10).
//
// A preview is an independent copy of the officially committed ejection plan:
// it never writes the document, never dirties the editor and never advances
// the official simulation. While a preview is active the official solar VFX
// host is frozen and its display is replaced by the preview host's frozen
// frame. Closing the preview (commit, cancel, Esc, F5, scene switch or save)
// restores the official context.
//
// Two families of preview operations share one token protocol:
//   * EjectionPlan previews (mode Outcome / Edit) — `VfxPreview::begin` builds
//     an independent host copy from a draft EjectionSettings and replays the
//     first flight (or the current period's flight) of the draft. It is used
//     for the panel's "preview impact / preview escape" buttons and for
//     parameter drag previews.
//   * Parameter drags — `VfxPreview::beginDrag` freezes a drag baseline of the
//     committed ejection settings; `updateDrag` replaces the temporary preview
//     with a replayed draft without recording any transaction; `endDrag`
//     validates and merges the draft into ONE commit (one transaction record /
//     one undo step), or `cancelDrag`/Esc restores the original values. A
//     drag never writes one command per frame.
//
// The token carries the scene generation, the official host generation and a
// preview generation. close()/commit()/cancel() with a stale token fail with
// StaleHandle and leave the current preview untouched.

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "engine/serialization/PropertyBag.h"
#include "engine/vfx/VfxTypes.h"
#include "scene/solar/SolarEjectionSettings.h"
#include "scene/solar/SolarEjectionSource.h"

namespace GL_SOLAR
{
	struct SolarSystemBuildResult;
}

namespace GL_RUNTIME
{
	class VfxSolarHost;

	enum class PreviewMode
	{
		// First ejection of the draft's current/next period, replayed from its
		// emit tick, shown until it retires.
		Impact = 0,
		Escape = 1,
		// Parameter-drag preview: shows the current period at the draft's clock
		// with the draft tunables (the official simulation stays frozen).
		Edit = 2,
	};

	inline const char* previewModeName(PreviewMode mode)
	{
		switch (mode)
		{
		case PreviewMode::Impact: return "impact";
		case PreviewMode::Escape: return "escape";
		case PreviewMode::Edit: return "edit";
		default: return "unknown";
		}
	}

	struct PreviewToken
	{
		std::uint64_t sceneGeneration{ 0 };
		std::uint64_t previewGeneration{ 0 };
		std::uint64_t hostGeneration{ 0 };
		PreviewMode mode{ PreviewMode::Edit };
		bool valid{ false };

		bool operator==(const PreviewToken& other) const
		{
			return sceneGeneration == other.sceneGeneration
				&& previewGeneration == other.previewGeneration
				&& hostGeneration == other.hostGeneration
				&& mode == other.mode
				&& valid == other.valid;
		}
		bool operator!=(const PreviewToken& other) const { return !(*this == other); }
	};

	// A snapshot of the preview's frozen frame for the renderer / verification.
	struct PreviewFrame
	{
		bool active{ false };
		bool hasSnapshot{ false };
		std::uint64_t sceneGeneration{ 0 };
		std::uint64_t previewGeneration{ 0 };
		PreviewMode mode{ PreviewMode::Edit };
		std::string outcome;
		std::int64_t tick{ 0 };
		std::int64_t emitTick{ 0 };
		int durationTicks{ 0 };
		int liveEffects{ 0 };
		int liveParticles{ 0 };
		int centerlineSamples{ 0 };
		bool bodyPresent{ false };
		GL_VFX::Vec3 bodyPosition{};
		double bodyRadius{ 0.0 };
		bool hasOfficialSnapshot{ false };
		std::int64_t officialTick{ 0 };
	};

	class VfxPreview
	{
	public:
		static VfxPreview& instance();

		// Begins an independent preview from |draft| at |belt| / |simulationSeconds|.
		// mode Impact/Escape force the draft's fall probability to 1 / 0 so the
		// storyboard shows the requested ending; the official settings, host,
		// session generation and editor document are never touched.
		GL_VFX::Result<PreviewToken> begin(
			const GL_SOLAR::EjectionSettings& draft,
			PreviewMode mode,
			const GL_SOLAR::SolarSystemBuildResult& belt,
			double simulationSeconds,
			std::uint64_t sceneGeneration);
		// Same, with an explicit belt snapshot (verification / headless).
		GL_VFX::Result<PreviewToken> begin(
			const GL_SOLAR::EjectionSettings& draft,
			PreviewMode mode,
			const GL_SOLAR::BeltSnapshot& belt,
			double simulationSeconds,
			std::uint64_t sceneGeneration);

		// Ends the preview identified by |token| and restores the official
		// context. A stale token returns StaleHandle and changes nothing.
		GL_VFX::Result<void> close(const PreviewToken& token);

		// ---- Parameter drag lifecycle -----------------------------------
		// Starts a drag baseline (no preview is shown until the first update;
		// the baseline is the committed settings plus the clock of the current
		// official session).
		GL_VFX::Result<PreviewToken> beginDrag(
			const GL_SOLAR::EjectionSettings& committed,
			const GL_SOLAR::BeltSnapshot& belt,
			double simulationSeconds,
			std::uint64_t sceneGeneration);
		// Applies a temporary draft (the slider's current value). Does not
		// record any edit command / transaction. The preview host replays in a
		// new preview generation; the previous preview generation's handles are
		// stale. Returns the new token for the same drag.
		GL_VFX::Result<PreviewToken> updateDrag(
			const PreviewToken& token,
			const GL_SOLAR::EjectionSettings& draft,
			double simulationSeconds);
		// Ends the drag with the final |draft|: validates it and merges the
		// change into ONE record via |commit|. |commit| is called with the
		// validated draft and must return true on success; the preview then
		// closes and the official context is restored. A validation failure or
		// a failing commit restores the original values and records nothing.
		GL_VFX::Result<void> endDrag(
			const PreviewToken& token,
			const GL_SOLAR::EjectionSettings& draft,
			const std::function<bool(const GL_SOLAR::EjectionSettings&, std::string*)>& commit,
			std::string* error = nullptr);
		// Cancels the drag (Esc or validation failure): restores the original
		// values and writes nothing.
		void cancelDrag(const PreviewToken& token);

		// True while any preview is active (including a drag preview).
		bool active() const;
		bool dragging() const;
		PreviewToken token() const;
		PreviewMode mode() const;
		// True when a real preview host is displaying instead of the official
		// host; the document's preview guard can report this.
		bool previewing() const;

		// Advances the preview clock by |deltaSeconds| (only the preview host;
		// the official host is frozen). No-op without a preview.
		void advance(double deltaSeconds);
		// Advances the preview to an absolute tick (verification).
		void seekTo(std::int64_t tick);

		// The preview's frozen frame for the renderer: replaces the official
		// frame while previewing. Returns nullptr when not previewing.
		const struct FrameExtras* frameExtras(std::uint64_t frameId);
		PreviewFrame frame() const;

		// The official host is frozen while a preview is active; these helpers
		// are called by the official host / verification.
		bool officialFrozen() const;
		void setOfficialFrozen(bool frozen);

		// Drops every preview and restores the official context (scene switch,
		// F5, engine shutdown). Idempotent.
		void shutdown();

		// The independent preview host (for verification: same-module access).
		VfxSolarHost* previewHost();

	private:
		VfxPreview();
		~VfxPreview();
		VfxPreview(const VfxPreview&) = delete;
		VfxPreview& operator=(const VfxPreview&) = delete;
		struct Impl;
		std::unique_ptr<Impl> mImpl;
	};
}
