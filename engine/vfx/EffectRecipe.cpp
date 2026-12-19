#include "engine/vfx/EffectRecipe.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <map>
#include <set>

namespace GL_VFX
{
	namespace
	{
		// All field names used in validateRecipe are section-qualified so the
		// editor can jump to the exact recipe key, and parseRecipe can map a
		// validation error back to the source line it came from.
		constexpr const char* kFieldVersion = "effect.version";
		constexpr const char* kFieldId = "effect.id";
		constexpr const char* kFieldIntensity = "effect.intensity";
		constexpr const char* kFieldColor = "curves.color";
		constexpr const char* kFieldRadiance = "curves.radiance";
		constexpr const char* kFieldWidth = "curves.width";

		constexpr double kMinScalarCurveValue = 0.0;
		constexpr double kMaxRadianceValue = 4.0;
		constexpr double kMaxWidthCurveValue = 4.0;

		std::string trimView(std::string_view text)
		{
			std::size_t begin = 0;
			std::size_t end = text.size();
			while (begin < end && (text[begin] == ' ' || text[begin] == '\t' || text[begin] == '\r'))
			{
				++begin;
			}
			while (end > begin && (text[end - 1] == ' ' || text[end - 1] == '\t' || text[end - 1] == '\r'))
			{
				--end;
			}
			return std::string(text.substr(begin, end - begin));
		}

		std::vector<std::string> split(std::string_view text, char separator)
		{
			std::vector<std::string> parts;
			std::size_t start = 0;
			for (std::size_t i = 0; i <= text.size(); ++i)
			{
				if (i == text.size() || text[i] == separator)
				{
					parts.push_back(std::string(text.substr(start, i - start)));
					start = i + 1;
				}
			}
			return parts;
		}

		bool parseDoubleToken(std::string_view token, double& out)
		{
			const std::string text = trimView(token);
			if (text.empty())
			{
				return false;
			}
			double value = 0.0;
			const char* first = text.data();
			const char* last = text.data() + text.size();
			const auto result = std::from_chars(first, last, value, std::chars_format::general);
			if (result.ec != std::errc() || result.ptr != last)
			{
				return false;
			}
			if (!std::isfinite(value))
			{
				return false;
			}
			out = value;
			return true;
		}

		bool parseIntToken(std::string_view token, long long& out)
		{
			const std::string text = trimView(token);
			if (text.empty())
			{
				return false;
			}
			long long value = 0;
			const char* first = text.data();
			const char* last = text.data() + text.size();
			const auto result = std::from_chars(first, last, value, 10);
			if (result.ec != std::errc() || result.ptr != last)
			{
				return false;
			}
			out = value;
			return true;
		}

		bool isFinite(float value)
		{
			return std::isfinite(value);
		}

		Error fieldError(ErrorCode code, const char* stage, const char* field, std::string message, int line)
		{
			return makeError(code, stage, field, std::move(message), line);
		}

		Error parseFormatError(const char* stage, const char* field, std::string message, int line)
		{
			return fieldError(ErrorCode::InvalidField, stage, field, std::move(message), line);
		}

		Error validationError(const char* field, std::string message)
		{
			return fieldError(ErrorCode::InvalidField, "validate", field, std::move(message), 0);
		}

		// --- typed field parsers -------------------------------------------

		Result<float> parseFloat(const std::string& raw, const char* field, int line)
		{
			double value = 0.0;
			if (!parseDoubleToken(raw, value))
			{
				return Result<float>::failure(parseFormatError("parse", field,
					"expected a finite decimal number, got '" + raw + "' (use '.' as decimal point)", line));
			}
			return Result<float>::success(static_cast<float>(value));
		}

		Result<int> parseInt(const std::string& raw, const char* field, int line)
		{
			long long value = 0;
			if (!parseIntToken(raw, value))
			{
				return Result<int>::failure(parseFormatError("parse", field,
					"expected an integer, got '" + raw + "'", line));
			}
			if (value < -2147483647LL || value > 2147483647LL)
			{
				return Result<int>::failure(parseFormatError("parse", field,
					"integer '" + raw + "' is out of 32-bit range", line));
			}
			return Result<int>::success(static_cast<int>(value));
		}

		Result<ScalarCurve> parseScalarCurve(const std::string& raw, const char* field, int line)
		{
			ScalarCurve curve;
			const std::vector<std::string> tokens = split(raw, '|');
			if (tokens.size() < kMinCurveKeys || tokens.size() > kMaxCurveKeys)
			{
				return Result<ScalarCurve>::failure(parseFormatError("parse", field,
					"expected 2 to 16 '|' separated keyframes, got " + std::to_string(tokens.size()), line));
			}
			for (std::size_t i = 0; i < tokens.size(); ++i)
			{
				const std::vector<std::string> parts = split(tokens[i], ',');
				if (parts.size() != 2)
				{
					return Result<ScalarCurve>::failure(parseFormatError("parse", field,
						"keyframe " + std::to_string(i + 1) + " must be 't,value', got '" + trimView(tokens[i]) + "'", line));
				}
				double t = 0.0;
				double value = 0.0;
				if (!parseDoubleToken(parts[0], t) || !parseDoubleToken(parts[1], value))
				{
					return Result<ScalarCurve>::failure(parseFormatError("parse", field,
						"keyframe " + std::to_string(i + 1) + " has a non-numeric or non-finite component '" + trimView(tokens[i]) + "'", line));
				}
				curve.keys.push_back(ScalarKey{ static_cast<float>(t), static_cast<float>(value) });
			}
			return Result<ScalarCurve>::success(std::move(curve));
		}

		Result<ColorCurve> parseColorCurve(const std::string& raw, const char* field, int line)
		{
			ColorCurve curve;
			const std::vector<std::string> tokens = split(raw, '|');
			if (tokens.size() < kMinCurveKeys || tokens.size() > kMaxCurveKeys)
			{
				return Result<ColorCurve>::failure(parseFormatError("parse", field,
					"expected 2 to 16 '|' separated keyframes, got " + std::to_string(tokens.size()), line));
			}
			for (std::size_t i = 0; i < tokens.size(); ++i)
			{
				const std::vector<std::string> parts = split(tokens[i], ',');
				if (parts.size() != 4)
				{
					return Result<ColorCurve>::failure(parseFormatError("parse", field,
						"keyframe " + std::to_string(i + 1) + " must be 't,r,g,b', got '" + trimView(tokens[i]) + "'", line));
				}
				double t = 0.0;
				double r = 0.0;
				double g = 0.0;
				double b = 0.0;
				if (!parseDoubleToken(parts[0], t) || !parseDoubleToken(parts[1], r)
					|| !parseDoubleToken(parts[2], g) || !parseDoubleToken(parts[3], b))
				{
					return Result<ColorCurve>::failure(parseFormatError("parse", field,
						"keyframe " + std::to_string(i + 1) + " has a non-numeric or non-finite component '" + trimView(tokens[i]) + "'", line));
				}
				curve.keys.push_back(ColorKey{ static_cast<float>(t), Vec3(r, g, b) });
			}
			return Result<ColorCurve>::success(std::move(curve));
		}

		// Shared curve shape/range validation (07 C2, 09 §A). Returns an error
		// message (empty when valid) with the offending key index included.
		std::string checkKeyTimes(const std::vector<float>& times, const char* field)
		{
			if (times.size() < kMinCurveKeys || times.size() > kMaxCurveKeys)
			{
				return std::string(field) + " must have 2 to 16 keyframes, got " + std::to_string(times.size());
			}
			if (times.front() != 0.0f)
			{
				return std::string(field) + " first keyframe time must be 0, got " + std::to_string(times.front());
			}
			if (times.back() != 1.0f)
			{
				return std::string(field) + " last keyframe time must be 1, got " + std::to_string(times.back());
			}
			for (std::size_t i = 0; i < times.size(); ++i)
			{
				if (!isFinite(times[i]))
				{
					return std::string(field) + " keyframe " + std::to_string(i + 1) + " time is not finite";
				}
				if (times[i] < 0.0f || times[i] > 1.0f)
				{
					return std::string(field) + " keyframe " + std::to_string(i + 1) + " time " + std::to_string(times[i]) + " is outside [0, 1]";
				}
				if (i > 0 && !(times[i] > times[i - 1]))
				{
					return std::string(field) + " keyframe " + std::to_string(i + 1) + " time " + std::to_string(times[i])
						+ " is not strictly greater than the previous time " + std::to_string(times[i - 1]);
				}
			}
			return std::string();
		}

		std::string checkScalarCurve(const ScalarCurve& curve, const char* field, float maxValue)
		{
			std::vector<float> times;
			times.reserve(curve.keys.size());
			for (const ScalarKey& k : curve.keys) { times.push_back(k.t); }
			std::string error = checkKeyTimes(times, field);
			if (!error.empty()) { return error; }
			for (std::size_t i = 0; i < curve.keys.size(); ++i)
			{
				const float v = curve.keys[i].value;
				if (!isFinite(v) || v < static_cast<float>(kMinScalarCurveValue) || v > maxValue)
				{
					return std::string(field) + " keyframe " + std::to_string(i + 1) + " value " + std::to_string(v)
						+ " is outside [0, " + std::to_string(maxValue) + "]";
				}
			}
			if (curve.keys.back().value != 0.0f)
			{
				return std::string(field) + " last value must be 0, got " + std::to_string(curve.keys.back().value);
			}
			return std::string();
		}

		std::string checkColorCurve(const ColorCurve& curve, const char* field)
		{
			std::vector<float> times;
			times.reserve(curve.keys.size());
			for (const ColorKey& k : curve.keys) { times.push_back(k.t); }
			std::string error = checkKeyTimes(times, field);
			if (!error.empty()) { return error; }
			for (std::size_t i = 0; i < curve.keys.size(); ++i)
			{
				const Vec3& c = curve.keys[i].color;
				if (!c.finite())
				{
					return std::string(field) + " keyframe " + std::to_string(i + 1) + " colour is not finite";
				}
				if (c.x < 0.0 || c.x > 1.0 || c.y < 0.0 || c.y > 1.0 || c.z < 0.0 || c.z > 1.0)
				{
					return std::string(field) + " keyframe " + std::to_string(i + 1) + " colour component is outside [0, 1]";
				}
			}
			return std::string();
		}

		bool isValidId(const std::string& id)
		{
			if (id.empty() || id.size() > 64)
			{
				return false;
			}
			for (const char c : id)
			{
				const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
				if (!ok)
				{
					return false;
				}
			}
			return true;
		}

		std::string formatNumber(double v)
		{
			char buffer[64];
			std::snprintf(buffer, sizeof(buffer), "%g", v);
			return buffer;
		}
	}

	std::string fingerprintBytes(std::string_view bytes)
	{
		// FNV-1a 64-bit: stable across builds/platforms, independent of std::hash.
		std::uint64_t hash = 1469598103934665603ull;
		for (const char c : bytes)
		{
			hash ^= static_cast<unsigned char>(c);
			hash *= 1099511628211ull;
		}
		char buffer[17];
		std::snprintf(buffer, sizeof(buffer), "%016llx", static_cast<unsigned long long>(hash));
		return buffer;
	}

	float ScalarCurve::evaluate(float normalizedAge) const
	{
		if (!isFinite(normalizedAge) || keys.empty())
		{
			return 0.0f;
		}
		const float age = std::clamp(normalizedAge, 0.0f, 1.0f);
		if (age <= keys.front().t)
		{
			return keys.front().value;
		}
		if (age >= keys.back().t)
		{
			return keys.back().value;
		}
		std::size_t i = 0;
		while (i + 1 < keys.size() && keys[i + 1].t < age)
		{
			++i;
		}
		if (i + 1 >= keys.size())
		{
			return keys.back().value;
		}
		const ScalarKey& a = keys[i];
		const ScalarKey& b = keys[i + 1];
		if (!(b.t > a.t))
		{
			return b.value;
		}
		const float alpha = (age - a.t) / (b.t - a.t);
		return a.value + (b.value - a.value) * alpha;
	}

	Vec3 ColorCurve::evaluate(float normalizedAge) const
	{
		if (!isFinite(normalizedAge) || keys.empty())
		{
			return Vec3(0.0, 0.0, 0.0);
		}
		const float age = std::clamp(normalizedAge, 0.0f, 1.0f);
		if (age <= keys.front().t)
		{
			return keys.front().color;
		}
		if (age >= keys.back().t)
		{
			return keys.back().color;
		}
		std::size_t i = 0;
		while (i + 1 < keys.size() && keys[i + 1].t < age)
		{
			++i;
		}
		if (i + 1 >= keys.size())
		{
			return keys.back().color;
		}
		const ColorKey& a = keys[i];
		const ColorKey& b = keys[i + 1];
		if (!(b.t > a.t))
		{
			return b.color;
		}
		const double alpha = (static_cast<double>(age) - a.t) / (static_cast<double>(b.t) - a.t);
		return lerp(a.color, b.color, alpha);
	}

	Result<void> validateRecipe(const EffectRecipe& recipe)
	{
		if (recipe.version != kEffectRecipeVersion)
		{
			return Result<void>::failure(fieldError(ErrorCode::UnsupportedVersion, "validate", kFieldVersion,
				"recipe version " + std::to_string(recipe.version) + " is not supported; this build implements version 1", 0));
		}
		if (!isValidId(recipe.id))
		{
			return Result<void>::failure(validationError(kFieldId,
				"id must be 1 to 64 ASCII letters, digits, '_' or '-', got '" + recipe.id + "'"));
		}
		if (!isFinite(recipe.intensity) || recipe.intensity < 0.0f || recipe.intensity > 16.0f)
		{
			return Result<void>::failure(validationError(kFieldIntensity,
				"intensity " + formatNumber(recipe.intensity) + " is outside [0, 16]"));
		}

		// --- curves ---------------------------------------------------------
		if (recipe.color.empty())
		{
			return Result<void>::failure(validationError(kFieldColor, "missing required color curve"));
		}
		std::string error = checkColorCurve(recipe.color, kFieldColor);
		if (!error.empty()) { return Result<void>::failure(validationError(kFieldColor, error)); }

		if (recipe.radiance.empty())
		{
			return Result<void>::failure(validationError(kFieldRadiance, "missing required radiance curve"));
		}
		error = checkScalarCurve(recipe.radiance, kFieldRadiance, static_cast<float>(kMaxRadianceValue));
		if (!error.empty()) { return Result<void>::failure(validationError(kFieldRadiance, error)); }

		if (recipe.ribbon.has_value())
		{
			if (!recipe.hasWidth || recipe.width.empty())
			{
				return Result<void>::failure(validationError(kFieldWidth, "missing required width curve for [ribbon]"));
			}
		}
		if (recipe.hasWidth || !recipe.width.empty())
		{
			if (recipe.width.empty())
			{
				return Result<void>::failure(validationError(kFieldWidth, "width key is present but the curve is empty"));
			}
			error = checkScalarCurve(recipe.width, kFieldWidth, static_cast<float>(kMaxWidthCurveValue));
			if (!error.empty()) { return Result<void>::failure(validationError(kFieldWidth, error)); }
		}

		if (!recipe.hasAnyDrawModule())
		{
			return Result<void>::failure(validationError("effect",
				"recipe must define at least one drawing module ([core], [ribbon] or [sparks])"));
		}

		// --- [core] ---------------------------------------------------------
		if (recipe.core.has_value())
		{
			const CoreConfig& c = recipe.core.value();
			if (!isFinite(c.diameter) || !(c.diameter > 0.0f) || c.diameter > 32.0f)
			{
				return Result<void>::failure(validationError("core.diameter",
					"diameter " + formatNumber(c.diameter) + " must be in (0, 32]"));
			}
			if (!isFinite(c.minPixels) || c.minPixels < 0.0f || c.minPixels > 64.0f)
			{
				return Result<void>::failure(validationError("core.minPixels",
					"minPixels " + formatNumber(c.minPixels) + " is outside [0, 64]"));
			}
			if (!isFinite(c.maxPixels) || c.maxPixels < 0.0f || c.maxPixels > 64.0f)
			{
				return Result<void>::failure(validationError("core.maxPixels",
					"maxPixels " + formatNumber(c.maxPixels) + " is outside [0, 64]"));
			}
			if (c.maxPixels > 0.0f && c.minPixels > c.maxPixels)
			{
				return Result<void>::failure(validationError("core.minPixels",
					"minPixels " + formatNumber(c.minPixels) + " must not exceed maxPixels " + formatNumber(c.maxPixels)));
			}
		}

		// --- [ribbon] -------------------------------------------------------
		if (recipe.ribbon.has_value())
		{
			const RibbonConfig& r = recipe.ribbon.value();
			if (r.lifeTicks < 1 || r.lifeTicks > 60)
			{
				return Result<void>::failure(validationError("ribbon.lifeTicks",
					"lifeTicks " + std::to_string(r.lifeTicks) + " is outside [1, 60]"));
			}
			if (r.maxPoints < 2 || r.maxPoints > 64)
			{
				return Result<void>::failure(validationError("ribbon.maxPoints",
					"maxPoints " + std::to_string(r.maxPoints) + " is outside [2, 64]"));
			}
			if (!isFinite(r.width) || !(r.width > 0.0f) || r.width > 32.0f)
			{
				return Result<void>::failure(validationError("ribbon.width",
					"width " + formatNumber(r.width) + " must be in (0, 32]"));
			}
			if (!isFinite(r.minPixels) || r.minPixels < 0.0f || r.minPixels > 8.0f)
			{
				return Result<void>::failure(validationError("ribbon.minPixels",
					"minPixels " + formatNumber(r.minPixels) + " is outside [0, 8]"));
			}
			if (!isFinite(r.outerWidth) || !(r.outerWidth == 0.0f || (r.outerWidth >= 1.0f && r.outerWidth <= 4.0f)))
			{
				return Result<void>::failure(validationError("ribbon.outerWidth",
					"outerWidth " + formatNumber(r.outerWidth) + " must be 0 or in [1, 4]"));
			}
			if (!isFinite(r.outerGain) || r.outerGain < 0.0f || r.outerGain > 1.0f)
			{
				return Result<void>::failure(validationError("ribbon.outerGain",
					"outerGain " + formatNumber(r.outerGain) + " is outside [0, 1]"));
			}
			if (!isFinite(r.noise) || r.noise < 0.0f || r.noise > 0.5f)
			{
				return Result<void>::failure(validationError("ribbon.noise",
					"noise " + formatNumber(r.noise) + " is outside [0, 0.5]"));
			}
		}

		// --- [sparks] -------------------------------------------------------
		if (recipe.sparks.has_value())
		{
			const SparksConfig& s = recipe.sparks.value();
			if (!isFinite(s.rate) || s.rate < 0.0f || s.rate > 240.0f)
			{
				return Result<void>::failure(validationError("sparks.rate",
					"rate " + formatNumber(s.rate) + " is outside [0, 240]"));
			}
			if (s.capacity < 1 || s.capacity > 256)
			{
				return Result<void>::failure(validationError("sparks.capacity",
					"capacity " + std::to_string(s.capacity) + " is outside [1, 256]"));
			}
			if (s.lifeMin < 1 || s.lifeMin > 60)
			{
				return Result<void>::failure(validationError("sparks.lifeMin",
					"lifeMin " + std::to_string(s.lifeMin) + " is outside [1, 60]"));
			}
			if (s.lifeMax < 1 || s.lifeMax > 60)
			{
				return Result<void>::failure(validationError("sparks.lifeMax",
					"lifeMax " + std::to_string(s.lifeMax) + " is outside [1, 60]"));
			}
			if (s.lifeMin > s.lifeMax)
			{
				return Result<void>::failure(validationError("sparks.lifeMin",
					"lifeMin " + std::to_string(s.lifeMin) + " must not exceed lifeMax " + std::to_string(s.lifeMax)));
			}
			if (!isFinite(s.diameter) || !(s.diameter > 0.0f) || s.diameter > 8.0f)
			{
				return Result<void>::failure(validationError("sparks.diameter",
					"diameter " + formatNumber(s.diameter) + " must be in (0, 8]"));
			}
			if (!isFinite(s.inheritVelocity) || s.inheritVelocity < 0.0f || s.inheritVelocity > 1.0f)
			{
				return Result<void>::failure(validationError("sparks.inheritVelocity",
					"inheritVelocity " + formatNumber(s.inheritVelocity) + " is outside [0, 1]"));
			}
			if (!isFinite(s.damping) || s.damping < 0.0f || s.damping > 1.0f)
			{
				return Result<void>::failure(validationError("sparks.damping",
					"damping " + formatNumber(s.damping) + " is outside [0, 1]"));
			}
			if (!isFinite(s.speedMin) || s.speedMin < 0.0f)
			{
				return Result<void>::failure(validationError("sparks.speedMin",
					"speedMin " + formatNumber(s.speedMin) + " must be non-negative"));
			}
			if (!isFinite(s.speedMax) || s.speedMax < 0.0f)
			{
				return Result<void>::failure(validationError("sparks.speedMax",
					"speedMax " + formatNumber(s.speedMax) + " must be non-negative"));
			}
			if (s.speedMin > s.speedMax)
			{
				return Result<void>::failure(validationError("sparks.speedMin",
					"speedMin " + formatNumber(s.speedMin) + " must not exceed speedMax " + formatNumber(s.speedMax)));
			}
			// 09: speedMin/speedMax are non-negative and at most 64 b per
			// simulation second. The recipe holds the per-b multiplier; the
			// host spatial scale b is applied by the simulation.
			if (s.speedMax > 64.0f)
			{
				return Result<void>::failure(validationError("sparks.speedMax",
					"speedMax " + formatNumber(s.speedMax) + " exceeds 64 per simulation second"));
			}
		}

		return Result<void>::success();
	}

	Result<EffectRecipe> parseRecipe(std::string_view utf8)
	{
		if (utf8.size() > kMaxRecipeBytes)
		{
			return Result<EffectRecipe>::failure(parseFormatError("parse", "file",
				"recipe is " + std::to_string(utf8.size()) + " bytes; the limit is " + std::to_string(kMaxRecipeBytes) + " bytes", 0));
		}

		// Strip a UTF-8 BOM when present. The recipe text itself is ASCII in
		// practice (UTF-8 is accepted for comments).
		std::string_view text = utf8;
		if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF
			&& static_cast<unsigned char>(text[1]) == 0xBB && static_cast<unsigned char>(text[2]) == 0xBF)
		{
			text.remove_prefix(3);
		}

		struct RawField
		{
			std::string value;
			int line{ 0 };
		};
		std::map<std::string, RawField> fields;
		std::map<std::string, int> sectionLines;
		std::set<std::string> seenSections;
		std::string currentSection;

		static const std::map<std::string, std::set<std::string>> kKnownKeys = {
			{ "effect", { "version", "id", "intensity" } },
			{ "curves", { "color", "radiance", "width" } },
			{ "core", { "diameter", "minPixels", "maxPixels" } },
			{ "ribbon", { "lifeTicks", "maxPoints", "width", "minPixels", "outerWidth", "outerGain", "noise" } },
			{ "sparks", { "rate", "capacity", "lifeMin", "lifeMax", "diameter", "inheritVelocity", "damping", "speedMin", "speedMax" } },
		};

		int lineNumber = 0;
		std::size_t cursor = 0;
		while (cursor <= text.size())
		{
			const std::size_t newline = text.find('\n', cursor);
			const std::size_t end = (newline == std::string_view::npos) ? text.size() : newline;
			std::string rawLine(text.substr(cursor, end - cursor));
			if (!rawLine.empty() && rawLine.back() == '\r')
			{
				rawLine.pop_back();
			}
			++lineNumber;
			const std::string line = trimView(rawLine);
			if (line.empty() || line[0] == '#')
			{
				if (newline == std::string_view::npos) { break; }
				cursor = newline + 1;
				continue;
			}

			if (line[0] == '[')
			{
				const std::size_t close = line.find(']');
				if (close == std::string::npos || close != line.size() - 1)
				{
					return Result<EffectRecipe>::failure(parseFormatError("parse", "section",
						"malformed section header '" + line + "' (expected [name])", lineNumber));
				}
				const std::string name = line.substr(1, close - 1);
				if (kKnownKeys.find(name) == kKnownKeys.end())
				{
					return Result<EffectRecipe>::failure(parseFormatError("parse", name.c_str(),
						"unknown section [" + name + "]", lineNumber));
				}
				if (!seenSections.insert(name).second)
				{
					return Result<EffectRecipe>::failure(parseFormatError("parse", name.c_str(),
						"duplicate section [" + name + "]", lineNumber));
				}
				sectionLines[name] = lineNumber;
				currentSection = name;
				if (newline == std::string_view::npos) { break; }
				cursor = newline + 1;
				continue;
			}

			const std::size_t equals = line.find('=');
			if (equals == std::string::npos)
			{
				return Result<EffectRecipe>::failure(parseFormatError("parse", "line",
					"expected 'key=value', got '" + line + "'", lineNumber));
			}
			const std::string key = trimView(line.substr(0, equals));
			const std::string value = trimView(line.substr(equals + 1));
			if (currentSection.empty())
			{
				return Result<EffectRecipe>::failure(parseFormatError("parse", key.c_str(),
					"key '" + key + "' appears before any section", lineNumber));
			}
			if (kKnownKeys.at(currentSection).find(key) == kKnownKeys.at(currentSection).end())
			{
				return Result<EffectRecipe>::failure(parseFormatError("parse", (currentSection + "." + key).c_str(),
					"unknown key '" + key + "' in [" + currentSection + "]", lineNumber));
			}
			const std::string field = currentSection + "." + key;
			if (fields.find(field) != fields.end())
			{
				return Result<EffectRecipe>::failure(parseFormatError("parse", field.c_str(),
					"duplicate key '" + key + "' in [" + currentSection + "] (first at line " + std::to_string(fields[field].line) + ")", lineNumber));
			}
			fields[field] = RawField{ value, lineNumber };

			if (newline == std::string_view::npos) { break; }
			cursor = newline + 1;
		}

		// Helper: look up a field, requiring it. Section lines give a useful
		// line number for a missing key inside a present section.
		auto requireField = [&](const char* name, std::string& outValue, int& outLine) -> Error
		{
			const auto it = fields.find(name);
			if (it != fields.end())
			{
				outValue = it->second.value;
				outLine = it->second.line;
				return Error{};
			}
			const std::string field(name);
			const std::size_t dot = field.find('.');
			const std::string section = (dot == std::string::npos) ? field : field.substr(0, dot);
			int line = 0;
			const auto sectionIt = sectionLines.find(section);
			if (sectionIt != sectionLines.end()) { line = sectionIt->second; }
			const std::string bare = (dot == std::string::npos) ? field : field.substr(dot + 1);
			return fieldError(ErrorCode::InvalidField, "validate", field.c_str(),
				"missing required key '" + bare + "' in [" + section + "]", line);
		};

		if (seenSections.find("effect") == seenSections.end())
		{
			return Result<EffectRecipe>::failure(fieldError(ErrorCode::InvalidField, "validate", "effect",
				"missing required [effect] section", 0));
		}
		if (seenSections.find("curves") == seenSections.end())
		{
			return Result<EffectRecipe>::failure(fieldError(ErrorCode::InvalidField, "validate", "curves",
				"missing required [curves] section", 0));
		}

		struct StringField { std::string value; int line{ 0 }; };
		EffectRecipe recipe;
		std::map<std::string, int> fieldLines;

		{
			StringField raw;
			Error error = requireField(kFieldVersion, raw.value, raw.line);
			if (error.isError()) { return Result<EffectRecipe>::failure(error); }
			fieldLines[kFieldVersion] = raw.line;
			long long version = 0;
			if (!parseIntToken(raw.value, version))
			{
				return Result<EffectRecipe>::failure(parseFormatError("parse", kFieldVersion,
					"version must be an integer, got '" + raw.value + "'", raw.line));
			}
			if (version != kEffectRecipeVersion)
			{
				return Result<EffectRecipe>::failure(fieldError(ErrorCode::UnsupportedVersion, "validate", kFieldVersion,
					"recipe version " + std::to_string(version) + " is not supported; this build implements version 1", raw.line));
			}
			recipe.version = static_cast<int>(version);
		}
		{
			StringField raw;
			Error error = requireField(kFieldId, raw.value, raw.line);
			if (error.isError()) { return Result<EffectRecipe>::failure(error); }
			recipe.id = raw.value;
			fieldLines[kFieldId] = raw.line;
		}
		{
			StringField raw;
			Error error = requireField(kFieldIntensity, raw.value, raw.line);
			if (error.isError()) { return Result<EffectRecipe>::failure(error); }
			fieldLines[kFieldIntensity] = raw.line;
			const Result<float> parsed = parseFloat(raw.value, kFieldIntensity, raw.line);
			if (!parsed) { return Result<EffectRecipe>::failure(parsed.error); }
			recipe.intensity = parsed.value;
		}
		{
			StringField raw;
			Error error = requireField(kFieldColor, raw.value, raw.line);
			if (error.isError()) { return Result<EffectRecipe>::failure(error); }
			fieldLines[kFieldColor] = raw.line;
			const Result<ColorCurve> parsed = parseColorCurve(raw.value, kFieldColor, raw.line);
			if (!parsed) { return Result<EffectRecipe>::failure(parsed.error); }
			recipe.color = parsed.value;
		}
		{
			StringField raw;
			Error error = requireField(kFieldRadiance, raw.value, raw.line);
			if (error.isError()) { return Result<EffectRecipe>::failure(error); }
			fieldLines[kFieldRadiance] = raw.line;
			const Result<ScalarCurve> parsed = parseScalarCurve(raw.value, kFieldRadiance, raw.line);
			if (!parsed) { return Result<EffectRecipe>::failure(parsed.error); }
			recipe.radiance = parsed.value;
		}
		if (fields.find(kFieldWidth) != fields.end())
		{
			const RawField& raw = fields[kFieldWidth];
			fieldLines[kFieldWidth] = raw.line;
			const Result<ScalarCurve> parsed = parseScalarCurve(raw.value, kFieldWidth, raw.line);
			if (!parsed) { return Result<EffectRecipe>::failure(parsed.error); }
			recipe.width = parsed.value;
			recipe.hasWidth = true;
		}

		if (seenSections.find("core") != seenSections.end())
		{
			CoreConfig c;
			StringField raw;
			Error error = requireField("core.diameter", raw.value, raw.line);
			if (error.isError()) { return Result<EffectRecipe>::failure(error); }
			fieldLines["core.diameter"] = raw.line;
			auto parsed = parseFloat(raw.value, "core.diameter", raw.line);
			if (!parsed) { return Result<EffectRecipe>::failure(parsed.error); }
			c.diameter = parsed.value;

			error = requireField("core.minPixels", raw.value, raw.line);
			if (error.isError()) { return Result<EffectRecipe>::failure(error); }
			fieldLines["core.minPixels"] = raw.line;
			parsed = parseFloat(raw.value, "core.minPixels", raw.line);
			if (!parsed) { return Result<EffectRecipe>::failure(parsed.error); }
			c.minPixels = parsed.value;

			error = requireField("core.maxPixels", raw.value, raw.line);
			if (error.isError()) { return Result<EffectRecipe>::failure(error); }
			fieldLines["core.maxPixels"] = raw.line;
			parsed = parseFloat(raw.value, "core.maxPixels", raw.line);
			if (!parsed) { return Result<EffectRecipe>::failure(parsed.error); }
			c.maxPixels = parsed.value;
			recipe.core = c;
		}

		if (seenSections.find("ribbon") != seenSections.end())
		{
			RibbonConfig r;
			StringField raw;
			Error error = requireField("ribbon.lifeTicks", raw.value, raw.line);
			if (error.isError()) { return Result<EffectRecipe>::failure(error); }
			fieldLines["ribbon.lifeTicks"] = raw.line;
			auto parsedInt = parseInt(raw.value, "ribbon.lifeTicks", raw.line);
			if (!parsedInt) { return Result<EffectRecipe>::failure(parsedInt.error); }
			r.lifeTicks = parsedInt.value;

			error = requireField("ribbon.maxPoints", raw.value, raw.line);
			if (error.isError()) { return Result<EffectRecipe>::failure(error); }
			fieldLines["ribbon.maxPoints"] = raw.line;
			parsedInt = parseInt(raw.value, "ribbon.maxPoints", raw.line);
			if (!parsedInt) { return Result<EffectRecipe>::failure(parsedInt.error); }
			r.maxPoints = parsedInt.value;

			error = requireField("ribbon.width", raw.value, raw.line);
			if (error.isError()) { return Result<EffectRecipe>::failure(error); }
			fieldLines["ribbon.width"] = raw.line;
			auto parsedFloat = parseFloat(raw.value, "ribbon.width", raw.line);
			if (!parsedFloat) { return Result<EffectRecipe>::failure(parsedFloat.error); }
			r.width = parsedFloat.value;

			error = requireField("ribbon.minPixels", raw.value, raw.line);
			if (error.isError()) { return Result<EffectRecipe>::failure(error); }
			fieldLines["ribbon.minPixels"] = raw.line;
			parsedFloat = parseFloat(raw.value, "ribbon.minPixels", raw.line);
			if (!parsedFloat) { return Result<EffectRecipe>::failure(parsedFloat.error); }
			r.minPixels = parsedFloat.value;

			error = requireField("ribbon.outerWidth", raw.value, raw.line);
			if (error.isError()) { return Result<EffectRecipe>::failure(error); }
			fieldLines["ribbon.outerWidth"] = raw.line;
			parsedFloat = parseFloat(raw.value, "ribbon.outerWidth", raw.line);
			if (!parsedFloat) { return Result<EffectRecipe>::failure(parsedFloat.error); }
			r.outerWidth = parsedFloat.value;

			error = requireField("ribbon.outerGain", raw.value, raw.line);
			if (error.isError()) { return Result<EffectRecipe>::failure(error); }
			fieldLines["ribbon.outerGain"] = raw.line;
			parsedFloat = parseFloat(raw.value, "ribbon.outerGain", raw.line);
			if (!parsedFloat) { return Result<EffectRecipe>::failure(parsedFloat.error); }
			r.outerGain = parsedFloat.value;

			error = requireField("ribbon.noise", raw.value, raw.line);
			if (error.isError()) { return Result<EffectRecipe>::failure(error); }
			fieldLines["ribbon.noise"] = raw.line;
			parsedFloat = parseFloat(raw.value, "ribbon.noise", raw.line);
			if (!parsedFloat) { return Result<EffectRecipe>::failure(parsedFloat.error); }
			r.noise = parsedFloat.value;
			recipe.ribbon = r;
		}

		if (seenSections.find("sparks") != seenSections.end())
		{
			SparksConfig s;
			StringField raw;
			Error error = requireField("sparks.rate", raw.value, raw.line);
			if (error.isError()) { return Result<EffectRecipe>::failure(error); }
			fieldLines["sparks.rate"] = raw.line;
			auto parsedFloat = parseFloat(raw.value, "sparks.rate", raw.line);
			if (!parsedFloat) { return Result<EffectRecipe>::failure(parsedFloat.error); }
			s.rate = parsedFloat.value;

			error = requireField("sparks.capacity", raw.value, raw.line);
			if (error.isError()) { return Result<EffectRecipe>::failure(error); }
			fieldLines["sparks.capacity"] = raw.line;
			auto parsedInt = parseInt(raw.value, "sparks.capacity", raw.line);
			if (!parsedInt) { return Result<EffectRecipe>::failure(parsedInt.error); }
			s.capacity = parsedInt.value;

			error = requireField("sparks.lifeMin", raw.value, raw.line);
			if (error.isError()) { return Result<EffectRecipe>::failure(error); }
			fieldLines["sparks.lifeMin"] = raw.line;
			parsedInt = parseInt(raw.value, "sparks.lifeMin", raw.line);
			if (!parsedInt) { return Result<EffectRecipe>::failure(parsedInt.error); }
			s.lifeMin = parsedInt.value;

			error = requireField("sparks.lifeMax", raw.value, raw.line);
			if (error.isError()) { return Result<EffectRecipe>::failure(error); }
			fieldLines["sparks.lifeMax"] = raw.line;
			parsedInt = parseInt(raw.value, "sparks.lifeMax", raw.line);
			if (!parsedInt) { return Result<EffectRecipe>::failure(parsedInt.error); }
			s.lifeMax = parsedInt.value;

			error = requireField("sparks.diameter", raw.value, raw.line);
			if (error.isError()) { return Result<EffectRecipe>::failure(error); }
			fieldLines["sparks.diameter"] = raw.line;
			parsedFloat = parseFloat(raw.value, "sparks.diameter", raw.line);
			if (!parsedFloat) { return Result<EffectRecipe>::failure(parsedFloat.error); }
			s.diameter = parsedFloat.value;

			error = requireField("sparks.inheritVelocity", raw.value, raw.line);
			if (error.isError()) { return Result<EffectRecipe>::failure(error); }
			fieldLines["sparks.inheritVelocity"] = raw.line;
			parsedFloat = parseFloat(raw.value, "sparks.inheritVelocity", raw.line);
			if (!parsedFloat) { return Result<EffectRecipe>::failure(parsedFloat.error); }
			s.inheritVelocity = parsedFloat.value;

			error = requireField("sparks.damping", raw.value, raw.line);
			if (error.isError()) { return Result<EffectRecipe>::failure(error); }
			fieldLines["sparks.damping"] = raw.line;
			parsedFloat = parseFloat(raw.value, "sparks.damping", raw.line);
			if (!parsedFloat) { return Result<EffectRecipe>::failure(parsedFloat.error); }
			s.damping = parsedFloat.value;

			error = requireField("sparks.speedMin", raw.value, raw.line);
			if (error.isError()) { return Result<EffectRecipe>::failure(error); }
			fieldLines["sparks.speedMin"] = raw.line;
			parsedFloat = parseFloat(raw.value, "sparks.speedMin", raw.line);
			if (!parsedFloat) { return Result<EffectRecipe>::failure(parsedFloat.error); }
			s.speedMin = parsedFloat.value;

			error = requireField("sparks.speedMax", raw.value, raw.line);
			if (error.isError()) { return Result<EffectRecipe>::failure(error); }
			fieldLines["sparks.speedMax"] = raw.line;
			parsedFloat = parseFloat(raw.value, "sparks.speedMax", raw.line);
			if (!parsedFloat) { return Result<EffectRecipe>::failure(parsedFloat.error); }
			s.speedMax = parsedFloat.value;
			recipe.sparks = s;
		}

		// Semantic validation; when a field name matches a parsed key, report
		// the line it was written on.
		const Result<void> validated = validateRecipe(recipe);
		if (!validated)
		{
			Error error = validated.error;
			const auto lineIt = fieldLines.find(error.field);
			if (lineIt != fieldLines.end())
			{
				error.line = lineIt->second;
			}
			return Result<EffectRecipe>::failure(error);
		}
		return Result<EffectRecipe>::success(std::move(recipe));
	}
}
