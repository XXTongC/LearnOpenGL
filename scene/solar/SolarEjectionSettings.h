#pragma once

// VFX effect system — solar ejection settings adapter (task book 09 §B, 07 C7).
//
// The ten ejection fields live in the solar scene's `[scene.settings]`
// PropertyBag under the `eject*` keys. This adapter is the single place that
// decodes those keys with strict type/range validation and encodes the
// canonical types back into a candidate copy of the bag. It is pure CPU code:
// no GL and no runtime state.
//
// Compatibility rules (09 §B):
//   * all new keys absent -> present == false; saving must not add a default
//     group, so encodeEjection() leaves the bag untouched in that case;
//   * any new key present -> ejectVersion is required (only 1 is supported);
//   * missing tunables fall back to their defaults;
//   * integer fields accept Int or the Bool that `SceneAsset.cpp::readSetting`
//     produces for a bare 0/1 token; float fields accept Float, Int or Bool;
//   * epoch/savedTick are decimal strings so they never truncate to int32;
//   * unknown and unrelated keys are preserved (encode only upserts its keys).

#include <cstdint>
#include <string>
#include <vector>

#include "engine/serialization/PropertyBag.h"
#include "engine/vfx/VfxTypes.h"

namespace GL_SOLAR
{
	// Key names of the ten ejection fields in [scene.settings].
	inline constexpr const char* kEjectVersionKey = "ejectVersion";
	inline constexpr const char* kEjectEnabledKey = "ejectEnabled";
	inline constexpr const char* kEjectRecipeKey = "ejectRecipe";
	inline constexpr const char* kEjectSeedKey = "ejectSeed";
	inline constexpr const char* kEjectIntervalTicksKey = "ejectIntervalTicks";
	inline constexpr const char* kEjectFallProbabilityKey = "ejectFallProbability";
	inline constexpr const char* kEjectSizeRatioKey = "ejectSizeRatio";
	inline constexpr const char* kEjectIntensityKey = "ejectIntensity";
	inline constexpr const char* kEjectEpochTickKey = "ejectEpochTick";
	inline constexpr const char* kEjectSavedTickKey = "ejectSavedTick";

	inline constexpr int kEjectVersion = 1;
	inline constexpr const char* kEjectDefaultRecipe = "game:/Content/VFX/solar-eject.vfx";
	inline constexpr int kEjectDefaultSeed = 2468;
	inline constexpr int kEjectDefaultIntervalTicks = 1080;
	inline constexpr float kEjectDefaultFallProbability = 0.5f;
	inline constexpr float kEjectDefaultSizeRatio = 0.15f;
	inline constexpr float kEjectDefaultIntensity = 1.0f;

	struct EjectionSettings
	{
		// False when none of the ten keys exists in the bag (old documents stay
		// disabled and saving does not grow a default group).
		bool present{ false };
		int version{ kEjectVersion };
		bool enabled{ false };
		std::string recipe{ kEjectDefaultRecipe };
		int seed{ kEjectDefaultSeed };
		int intervalTicks{ kEjectDefaultIntervalTicks };
		float fallProbability{ kEjectDefaultFallProbability };
		float sizeRatio{ kEjectDefaultSizeRatio };
		float intensity{ kEjectDefaultIntensity };
		// Simulated tick at which this plan was enabled / last rebuilt.
		std::int64_t epochTick{ 0 };
		// Tick captured together with the commit frame; when the document has
		// no explicit ejectSavedTick key the caller derives it from simTime via
		// tickFromSeconds() (see effectiveSavedTick()).
		std::int64_t savedTick{ 0 };
		bool savedTickExplicit{ false };
	};

	// True when the bag contains at least one of the ten ejection keys.
	bool hasEjectionSettings(const GLengine::Serialization::PropertyBag& bag);

	// Decodes the ejection group. Returns present == false (with defaults) when
	// no ejection key exists. Errors carry the offending field name:
	//   * wrong type / range / malformed decimal -> InvalidField;
	//   * ejectVersion other than 1 -> UnsupportedVersion;
	//   * recipe path not a normalized, case-correct, in-project .vfx path ->
	//     InvalidPath.
	GL_VFX::Result<EjectionSettings> decodeEjection(
		const GLengine::Serialization::PropertyBag& bag);

	// Validates a settings value on its own (no bag): version, ranges, recipe
	// path. Used before a commit and by preview/transaction paths.
	GL_VFX::Result<void> validateEjection(const EjectionSettings& value);

	// Writes the ten keys with their canonical types into a candidate copy of
	// the bag. Does nothing when value.present is false, so an untouched
	// document never gains a default group. Unrelated keys are preserved.
	GL_VFX::Result<void> encodeEjection(
		const EjectionSettings& value,
		GLengine::Serialization::PropertyBag& candidate);

	// Saved tick rule (09 §B.3): an explicit ejectSavedTick wins; otherwise the
	// integer tick of the current simulation time is used.
	std::int64_t effectiveSavedTick(const EjectionSettings& value, double simulationSeconds);

	// Recipe references for archive dependency collection: returns the
	// normalized recipe path when the bag carries a valid ejection group with a
	// string ejectRecipe. Text and binary archives both call this on the
	// settings bag so export can carry the recipe or report it missing.
	std::vector<std::string> collectEjectionDependencies(
		const GLengine::Serialization::PropertyBag& bag);

	// Parses/validates a recipe reference against ProjectPaths:
	// normalize + resolve (rejects absolute, escaping, non-project targets,
	// case mismatch) and requires the .vfx extension. Returns the normalized
	// path in |normalizedOut| when non-null.
	GL_VFX::Result<void> validateEjectionRecipePath(
		const std::string& recipe,
		std::string* normalizedOut = nullptr);
}
