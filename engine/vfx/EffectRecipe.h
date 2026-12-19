#pragma once

// VFX effect system — effect recipe data, curves and validation (task book 07 C2, 09 §A).
//
// A recipe is the read-only description of one effect: an id, a local
// intensity multiplier, three curves (linear RGB colour, radiance, optional
// ribbon width) and up to three drawing modules (core / ribbon / sparks).
// It contains no GL, no ImGui and no scene types; the CPU simulation, the
// renderer and the editor all share this one definition.
//
// Ownership: RecipeStore owns immutable EffectRecipe instances behind
// std::shared_ptr<const EffectRecipe>; consumers (EffectDesc etc.) keep a
// shared_ptr so a recipe survives a reload of its file. Content changes
// produce a new EffectKey and a new instance; the old key and instance stay
// valid for whoever already holds them (task book 07 C0, C2).

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "engine/vfx/VfxTypes.h"
#include "engine/vfx/VfxVec3.h"

namespace GL_VFX
{
	inline constexpr int kEffectRecipeVersion = 1;
	inline constexpr std::size_t kMaxRecipeBytes = 64u * 1024u;
	inline constexpr std::size_t kMinCurveKeys = 2u;
	inline constexpr std::size_t kMaxCurveKeys = 16u;

	// One scalar keyframe: time in [0,1], value in the curve's allowed range.
	struct ScalarKey
	{
		float t{ 0.0f };
		float value{ 0.0f };
	};

	// One colour keyframe: time in [0,1], linear RGB in [0,1]^3.
	struct ColorKey
	{
		float t{ 0.0f };
		Vec3 color{ 0.0, 0.0, 0.0 };
	};

	// Piecewise-linear scalar curve. evaluate() clamps normalizedAge to [0,1]
	// and returns 0 for an empty/ill-formed curve (validateRecipe reports the
	// actual error); non-finite input returns 0 ("禁止非有限输入").
	struct ScalarCurve
	{
		std::vector<ScalarKey> keys;

		float evaluate(float normalizedAge) const;
		bool empty() const { return keys.empty(); }
		float firstValue() const { return keys.empty() ? 0.0f : keys.front().value; }
		float lastValue() const { return keys.empty() ? 0.0f : keys.back().value; }
	};

	// Piecewise-linear colour curve in linear RGB. evaluate() clamps
	// normalizedAge to [0,1]; an empty curve returns black.
	struct ColorCurve
	{
		std::vector<ColorKey> keys;

		Vec3 evaluate(float normalizedAge) const;
		bool empty() const { return keys.empty(); }
		Vec3 firstColor() const { return keys.empty() ? Vec3(0.0, 0.0, 0.0) : keys.front().color; }
	};

	// [core]: bright kernel billboard. Absent => no core is simulated.
	struct CoreConfig
	{
		float diameter{ 1.0f };   // host spatial scale b, (0, 32]
		float minPixels{ 0.0f };  // [0, 64], ordered with a nonzero maxPixels
		float maxPixels{ 0.0f };  // [0, 64], zero disables the upper pixel clamp
	};

	// [ribbon]: trail strip. Absent => no ribbon.
	struct RibbonConfig
	{
		int lifeTicks{ 1 };        // [1, 60]
		int maxPoints{ 2 };        // [2, 64]
		float width{ 1.0f };       // multiplier of b, (0, 32]
		float minPixels{ 0.0f };   // [0, 8]
		float outerWidth{ 0.0f };  // 0 or [1, 4]; 0 = single layer
		float outerGain{ 0.0f };   // [0, 1]
		float noise{ 0.0f };       // relative half-width perturbation, [0, 0.5]
	};

	// [sparks]: emitted particles. Absent => no sparks.
	struct SparksConfig
	{
		float rate{ 0.0f };            // particles per second, [0, 240]
		int capacity{ 1 };             // [1, 256]
		int lifeMin{ 1 };              // integer ticks [1, 60], ordered with lifeMax
		int lifeMax{ 1 };              // integer ticks [1, 60]
		float diameter{ 0.1f };        // multiplier of b, (0, 8]
		float inheritVelocity{ 0.0f };// [0, 1]
		float damping{ 0.0f };         // [0, 1]
		float speedMin{ 0.0f };        // >= 0, ordered with speedMax
		float speedMax{ 0.0f };        // >= 0
	};

	struct EffectRecipe
	{
		int version{ 0 };            // must equal kEffectRecipeVersion
		std::string id;              // [A-Za-z0-9_-]{1,64}
		float intensity{ 1.0f };     // [0, 16] linear multiplier

		ColorCurve color;            // required, linear RGB base colour
		ScalarCurve radiance;        // required, [0, 4], last value 0
		ScalarCurve width;           // required when ribbon exists, [0, 4], last value 0
		bool hasWidth{ false };      // true when a width key was parsed

		std::optional<CoreConfig> core;
		std::optional<RibbonConfig> ribbon;
		std::optional<SparksConfig> sparks;

		bool hasAnyDrawModule() const { return core.has_value() || ribbon.has_value() || sparks.has_value(); }
	};

	// Identity of a loaded recipe resource: normalized virtual path, resource
	// version ("v1"), and a fingerprint of the raw bytes. Equal bytes at the
	// same path yield the same key and reuse the same read-only recipe.
	struct EffectKey
	{
		std::string path;         // normalized "game:/Content/VFX/<name>.vfx"
		std::string version;      // "v1"
		std::string fingerprint;  // lowercase hex FNV-1a 64 of the raw file bytes

		bool operator==(const EffectKey& o) const
		{
			return path == o.path && version == o.version && fingerprint == o.fingerprint;
		}
		bool operator!=(const EffectKey& o) const { return !(*this == o); }
	};

	// Raw-byte content fingerprint (FNV-1a 64-bit, lowercase 16 hex chars).
	std::string fingerprintBytes(std::string_view bytes);

	// Decode + validate UTF-8 recipe text. Errors carry ErrorCode, stage
	// ("parse"/"validate"), field, message and 1-based source line when known.
	Result<EffectRecipe> parseRecipe(std::string_view utf8);

	// Structural/range validation of an already-built recipe (used by
	// parseRecipe, RecipeStore and defensively by EffectWorld::spawn).
	Result<void> validateRecipe(const EffectRecipe& recipe);
}
