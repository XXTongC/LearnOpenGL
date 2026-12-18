// VFX effect system — solar ejection settings adapter (09 §B, 07 C7).

#include "scene/solar/SolarEjectionSettings.h"

#include <cctype>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <string>
#include <vector>

#include "engine/serialization/ProjectPaths.h"

namespace GL_SOLAR
{
	namespace
	{
		using GLengine::Serialization::PropertyBag;
		using GLengine::Serialization::PropertyKind;
		using GLengine::Serialization::PropertyValue;

		const char* const kAllEjectionKeys[] = {
			kEjectVersionKey,
			kEjectEnabledKey,
			kEjectRecipeKey,
			kEjectSeedKey,
			kEjectIntervalTicksKey,
			kEjectFallProbabilityKey,
			kEjectSizeRatioKey,
			kEjectIntensityKey,
			kEjectEpochTickKey,
			kEjectSavedTickKey,
		};

		GL_VFX::Error fieldError(GL_VFX::ErrorCode code, const char* field, const std::string& message)
		{
			return GL_VFX::makeError(code, "validate", field, message);
		}

		bool isIntegerKind(PropertyKind kind)
		{
			return kind == PropertyKind::Int || kind == PropertyKind::Bool;
		}

		bool isFloatKind(PropertyKind kind)
		{
			return kind == PropertyKind::Float || kind == PropertyKind::Int || kind == PropertyKind::Bool;
		}

		double numericValue(const PropertyValue& value)
		{
			switch (value.kind)
			{
			case PropertyKind::Float: return static_cast<double>(value.f);
			case PropertyKind::Int: return static_cast<double>(value.i);
			case PropertyKind::Bool: return value.b ? 1.0 : 0.0;
			default: return 0.0;
			}
		}

		// Reads an integer field that accepts Int or a bare 0/1 Bool. Returns
		// false with an error for other kinds or out-of-range values.
		GL_VFX::Result<int> readInt(const PropertyBag& bag, const char* key,
			int minimum, int maximum, int defaultValue, bool* found)
		{
			const PropertyValue* value = bag.find(key);
			if (value == nullptr)
			{
				*found = false;
				return GL_VFX::Result<int>::success(defaultValue);
			}
			*found = true;
			if (!isIntegerKind(value->kind))
			{
				return GL_VFX::Result<int>::failure(fieldError(GL_VFX::ErrorCode::InvalidField, key,
					std::string("'") + key + "' must be an integer, got " + PropertyBag::kindName(value->kind)));
			}
			const long long raw = value->kind == PropertyKind::Int ? static_cast<long long>(value->i) : (value->b ? 1LL : 0LL);
			if (raw < minimum || raw > maximum)
			{
				return GL_VFX::Result<int>::failure(fieldError(GL_VFX::ErrorCode::InvalidField, key,
					std::string("'") + key + "' value " + std::to_string(raw) + " is outside [" + std::to_string(minimum) + ", " + std::to_string(maximum) + "]"));
			}
			return GL_VFX::Result<int>::success(static_cast<int>(raw));
		}

		GL_VFX::Result<float> readFloat(const PropertyBag& bag, const char* key,
			double minimum, double maximum, float defaultValue, bool* found)
		{
			const PropertyValue* value = bag.find(key);
			if (value == nullptr)
			{
				*found = false;
				return GL_VFX::Result<float>::success(defaultValue);
			}
			*found = true;
			if (!isFloatKind(value->kind))
			{
				return GL_VFX::Result<float>::failure(fieldError(GL_VFX::ErrorCode::InvalidField, key,
					std::string("'") + key + "' must be a number, got " + PropertyBag::kindName(value->kind)));
			}
			const double raw = numericValue(*value);
			if (!std::isfinite(raw) || raw < minimum || raw > maximum)
			{
				return GL_VFX::Result<float>::failure(fieldError(GL_VFX::ErrorCode::InvalidField, key,
					std::string("'") + key + "' value is outside [" + std::to_string(minimum) + ", " + std::to_string(maximum) + "]"));
			}
			return GL_VFX::Result<float>::success(static_cast<float>(raw));
		}

		// Strict non-negative decimal int64 parser: no sign other than a
		// leading '+', no whitespace, no fraction, no overflow.
		bool parseNonNegativeInt64(const std::string& text, std::int64_t* out)
		{
			if (text.empty())
			{
				return false;
			}
			std::size_t index = 0;
			if (text[0] == '+')
			{
				index = 1;
			}
			if (index >= text.size())
			{
				return false;
			}
			std::uint64_t value = 0;
			const std::uint64_t limit = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
			for (; index < text.size(); ++index)
			{
				const char character = text[index];
				if (character < '0' || character > '9')
				{
					return false;
				}
				const std::uint64_t digit = static_cast<std::uint64_t>(character - '0');
				if (value > (limit - digit) / 10)
				{
					return false;
				}
				value = value * 10 + digit;
			}
			*out = static_cast<std::int64_t>(value);
			return true;
		}

		bool hasVfxExtension(const std::string& path)
		{
			const std::size_t dot = path.find_last_of('.');
			if (dot == std::string::npos)
			{
				return false;
			}
			std::string extension = path.substr(dot);
			for (char& character : extension)
			{
				character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
			}
			return extension == ".vfx";
		}
	}

	bool hasEjectionSettings(const PropertyBag& bag)
	{
		for (const char* key : kAllEjectionKeys)
		{
			if (bag.contains(key))
			{
				return true;
			}
		}
		return false;
	}

	GL_VFX::Result<void> validateEjectionRecipePath(const std::string& recipe, std::string* normalizedOut)
	{
		if (recipe.empty())
		{
			return GL_VFX::Result<void>::failure(fieldError(GL_VFX::ErrorCode::InvalidPath, kEjectRecipeKey,
				"recipe path is empty"));
		}
		// Reject absolute paths and drive letters explicitly before the project
		// path rules report their own, more general message.
		if (recipe[0] == '/' || recipe[0] == '\\' || (recipe.size() > 1 && recipe[1] == ':'))
		{
			return GL_VFX::Result<void>::failure(fieldError(GL_VFX::ErrorCode::InvalidPath, kEjectRecipeKey,
				"recipe path '" + recipe + "' must be a project virtual path, not an absolute path"));
		}
		const GLengine::Serialization::ProjectPaths& paths = GLengine::Serialization::ProjectPaths::instance();
		if (!paths.isInitialized())
		{
			std::string initError;
			const_cast<GLengine::Serialization::ProjectPaths&>(paths).initialize(&initError);
		}
		if (!paths.isInitialized())
		{
			return GL_VFX::Result<void>::failure(fieldError(GL_VFX::ErrorCode::InvalidPath, kEjectRecipeKey,
				"project paths are not initialized; cannot validate recipe path '" + recipe + "'"));
		}
		const bool virtualPath = GLengine::Serialization::ProjectPaths::isVirtualPath(recipe);
		if (!virtualPath)
		{
			return GL_VFX::Result<void>::failure(fieldError(GL_VFX::ErrorCode::InvalidPath, kEjectRecipeKey,
				"recipe path '" + recipe + "' must be a project virtual path starting with 'game:/'"));
		}
		const GLengine::Serialization::VirtualPathResult normalized =
			GLengine::Serialization::ProjectPaths::normalize(recipe);
		if (!normalized.ok)
		{
			return GL_VFX::Result<void>::failure(fieldError(GL_VFX::ErrorCode::InvalidPath, kEjectRecipeKey,
				"invalid recipe path '" + recipe + "': " + normalized.error));
		}
		if (!hasVfxExtension(normalized.normalized))
		{
			return GL_VFX::Result<void>::failure(fieldError(GL_VFX::ErrorCode::InvalidPath, kEjectRecipeKey,
				"recipe path '" + normalized.normalized + "' must use the .vfx extension"));
		}
		std::string resolveError;
		const std::string resolved = paths.resolve(normalized.normalized, &resolveError);
		if (!resolveError.empty() || resolved.empty())
		{
			return GL_VFX::Result<void>::failure(fieldError(GL_VFX::ErrorCode::InvalidPath, kEjectRecipeKey,
				"recipe path '" + normalized.normalized + "' does not resolve inside the project: "
				+ (resolveError.empty() ? std::string("empty resolution") : resolveError)));
		}
		// The resolved target must stay under the project root and exist as a
		// regular file (an export or a load that names a stale path should
		// report a missing resource, not silently drop it).
		std::error_code fileError;
		if (!std::filesystem::is_regular_file(std::filesystem::path(resolved), fileError))
		{
			return GL_VFX::Result<void>::failure(fieldError(GL_VFX::ErrorCode::InvalidPath, kEjectRecipeKey,
				"recipe path '" + normalized.normalized + "' points at '" + resolved + "', which is not a readable file"));
		}
		if (normalizedOut != nullptr)
		{
			*normalizedOut = normalized.normalized;
		}
		return GL_VFX::Result<void>::success();
	}

	GL_VFX::Result<void> validateEjection(const EjectionSettings& value)
	{
		if (!value.present)
		{
			return GL_VFX::Result<void>::success();
		}
		if (value.version != kEjectVersion)
		{
			return GL_VFX::Result<void>::failure(fieldError(GL_VFX::ErrorCode::UnsupportedVersion, kEjectVersionKey,
				"ejectVersion " + std::to_string(value.version) + " is not supported; only version 1 is implemented"));
		}
		if (value.seed < 0 || value.seed > 2147483647)
		{
			return GL_VFX::Result<void>::failure(fieldError(GL_VFX::ErrorCode::InvalidField, kEjectSeedKey,
				"'ejectSeed' value " + std::to_string(value.seed) + " is outside [0, 2147483647]"));
		}
		if (value.intervalTicks < 1080 || value.intervalTicks > 36000)
		{
			return GL_VFX::Result<void>::failure(fieldError(GL_VFX::ErrorCode::InvalidField, kEjectIntervalTicksKey,
				"'ejectIntervalTicks' value " + std::to_string(value.intervalTicks) + " is outside [1080, 36000]"));
		}
		if (!std::isfinite(value.fallProbability) || value.fallProbability < 0.0f || value.fallProbability > 1.0f)
		{
			return GL_VFX::Result<void>::failure(fieldError(GL_VFX::ErrorCode::InvalidField, kEjectFallProbabilityKey,
				"'ejectFallProbability' value is outside [0, 1]"));
		}
		if (!std::isfinite(value.sizeRatio) || value.sizeRatio < 0.05f || value.sizeRatio > 0.25f)
		{
			return GL_VFX::Result<void>::failure(fieldError(GL_VFX::ErrorCode::InvalidField, kEjectSizeRatioKey,
				"'ejectSizeRatio' value is outside [0.05, 0.25]"));
		}
		if (!std::isfinite(value.intensity) || value.intensity < 0.0f || value.intensity > 4.0f)
		{
			return GL_VFX::Result<void>::failure(fieldError(GL_VFX::ErrorCode::InvalidField, kEjectIntensityKey,
				"'ejectIntensity' value is outside [0, 4]"));
		}
		if (value.epochTick < 0)
		{
			return GL_VFX::Result<void>::failure(fieldError(GL_VFX::ErrorCode::InvalidField, kEjectEpochTickKey,
				"'ejectEpochTick' must be non-negative"));
		}
		if (value.savedTick < 0)
		{
			return GL_VFX::Result<void>::failure(fieldError(GL_VFX::ErrorCode::InvalidField, kEjectSavedTickKey,
				"'ejectSavedTick' must be non-negative"));
		}
		return validateEjectionRecipePath(value.recipe);
	}

	GL_VFX::Result<EjectionSettings> decodeEjection(const PropertyBag& bag)
	{
		EjectionSettings settings{};
		if (!hasEjectionSettings(bag))
		{
			settings.present = false;
			return GL_VFX::Result<EjectionSettings>::success(settings);
		}
		settings.present = true;

		// Version: required once any ejection key exists; only 1 is supported.
		const PropertyValue* versionValue = bag.find(kEjectVersionKey);
		if (versionValue == nullptr)
		{
			return GL_VFX::Result<EjectionSettings>::failure(fieldError(GL_VFX::ErrorCode::InvalidField, kEjectVersionKey,
				"'ejectVersion' is required when any ejection setting is present"));
		}
		if (!isIntegerKind(versionValue->kind))
		{
			return GL_VFX::Result<EjectionSettings>::failure(fieldError(GL_VFX::ErrorCode::InvalidField, kEjectVersionKey,
				std::string("'ejectVersion' must be an integer, got ") + PropertyBag::kindName(versionValue->kind)));
		}
		const long long version = versionValue->kind == PropertyKind::Int ? static_cast<long long>(versionValue->i) : (versionValue->b ? 1LL : 0LL);
		if (version != kEjectVersion)
		{
			return GL_VFX::Result<EjectionSettings>::failure(fieldError(GL_VFX::ErrorCode::UnsupportedVersion, kEjectVersionKey,
				"ejectVersion " + std::to_string(version) + " is not supported; only version 1 is implemented"));
		}
		settings.version = static_cast<int>(version);

		// Enabled: Bool, or the Int 0/1 that a hand-edited bag may carry.
		if (const PropertyValue* enabledValue = bag.find(kEjectEnabledKey))
		{
			if (enabledValue->kind == PropertyKind::Bool)
			{
				settings.enabled = enabledValue->b;
			}
			else if (enabledValue->kind == PropertyKind::Int && (enabledValue->i == 0 || enabledValue->i == 1))
			{
				settings.enabled = enabledValue->i != 0;
			}
			else
			{
				return GL_VFX::Result<EjectionSettings>::failure(fieldError(GL_VFX::ErrorCode::InvalidField, kEjectEnabledKey,
					"'ejectEnabled' must be a boolean (0 or 1)"));
			}
		}

		if (const PropertyValue* recipeValue = bag.find(kEjectRecipeKey))
		{
			if (recipeValue->kind != PropertyKind::String)
			{
				return GL_VFX::Result<EjectionSettings>::failure(fieldError(GL_VFX::ErrorCode::InvalidField, kEjectRecipeKey,
					std::string("'ejectRecipe' must be a string, got ") + PropertyBag::kindName(recipeValue->kind)));
			}
			settings.recipe = recipeValue->s;
		}

		bool found = false;
		GL_VFX::Result<int> seed = readInt(bag, kEjectSeedKey, 0, 2147483647, kEjectDefaultSeed, &found);
		if (!seed) return GL_VFX::Result<EjectionSettings>::failure(seed.error);
		settings.seed = seed.value;

		GL_VFX::Result<int> interval = readInt(bag, kEjectIntervalTicksKey, 1080, 36000, kEjectDefaultIntervalTicks, &found);
		if (!interval) return GL_VFX::Result<EjectionSettings>::failure(interval.error);
		settings.intervalTicks = interval.value;

		GL_VFX::Result<float> fall = readFloat(bag, kEjectFallProbabilityKey, 0.0, 1.0, kEjectDefaultFallProbability, &found);
		if (!fall) return GL_VFX::Result<EjectionSettings>::failure(fall.error);
		settings.fallProbability = fall.value;

		GL_VFX::Result<float> ratio = readFloat(bag, kEjectSizeRatioKey, 0.05, 0.25, kEjectDefaultSizeRatio, &found);
		if (!ratio) return GL_VFX::Result<EjectionSettings>::failure(ratio.error);
		settings.sizeRatio = ratio.value;

		GL_VFX::Result<float> intensity = readFloat(bag, kEjectIntensityKey, 0.0, 4.0, kEjectDefaultIntensity, &found);
		if (!intensity) return GL_VFX::Result<EjectionSettings>::failure(intensity.error);
		settings.intensity = intensity.value;

		if (const PropertyValue* epochValue = bag.find(kEjectEpochTickKey))
		{
			if (epochValue->kind != PropertyKind::String)
			{
				return GL_VFX::Result<EjectionSettings>::failure(fieldError(GL_VFX::ErrorCode::InvalidField, kEjectEpochTickKey,
					"'ejectEpochTick' must be a decimal string, got " + std::string(PropertyBag::kindName(epochValue->kind))));
			}
			if (!parseNonNegativeInt64(epochValue->s, &settings.epochTick))
			{
				return GL_VFX::Result<EjectionSettings>::failure(fieldError(GL_VFX::ErrorCode::InvalidField, kEjectEpochTickKey,
					"'ejectEpochTick' value '" + epochValue->s + "' is not a non-negative int64 decimal string"));
			}
		}

		if (const PropertyValue* savedValue = bag.find(kEjectSavedTickKey))
		{
			if (savedValue->kind != PropertyKind::String)
			{
				return GL_VFX::Result<EjectionSettings>::failure(fieldError(GL_VFX::ErrorCode::InvalidField, kEjectSavedTickKey,
					"'ejectSavedTick' must be a decimal string, got " + std::string(PropertyBag::kindName(savedValue->kind))));
			}
			if (!parseNonNegativeInt64(savedValue->s, &settings.savedTick))
			{
				return GL_VFX::Result<EjectionSettings>::failure(fieldError(GL_VFX::ErrorCode::InvalidField, kEjectSavedTickKey,
					"'ejectSavedTick' value '" + savedValue->s + "' is not a non-negative int64 decimal string"));
			}
			settings.savedTickExplicit = true;
		}

		return GL_VFX::Result<EjectionSettings>::success(settings);
	}

	GL_VFX::Result<void> encodeEjection(const EjectionSettings& value, PropertyBag& candidate)
	{
		if (!value.present)
		{
			// Old document: keep it untouched so saving never adds a default
			// ejection group.
			return GL_VFX::Result<void>::success();
		}
		const GL_VFX::Result<void> valid = validateEjection(value);
		if (!valid)
		{
			return valid;
		}
		candidate.setInt(kEjectVersionKey, value.version);
		candidate.setBool(kEjectEnabledKey, value.enabled);
		candidate.setString(kEjectRecipeKey, value.recipe);
		candidate.setInt(kEjectSeedKey, value.seed);
		candidate.setInt(kEjectIntervalTicksKey, value.intervalTicks);
		candidate.setFloat(kEjectFallProbabilityKey, value.fallProbability);
		candidate.setFloat(kEjectSizeRatioKey, value.sizeRatio);
		candidate.setFloat(kEjectIntensityKey, value.intensity);
		candidate.setString(kEjectEpochTickKey, std::to_string(value.epochTick));
		candidate.setString(kEjectSavedTickKey, std::to_string(value.savedTick));
		return GL_VFX::Result<void>::success();
	}

	std::int64_t effectiveSavedTick(const EjectionSettings& value, double simulationSeconds)
	{
		if (value.savedTickExplicit)
		{
			return value.savedTick;
		}
		return GL_VFX::tickFromSeconds(simulationSeconds);
	}

	std::vector<std::string> collectEjectionDependencies(const PropertyBag& bag)
	{
		std::vector<std::string> dependencies;
		const PropertyValue* recipeValue = bag.find(kEjectRecipeKey);
		if (recipeValue == nullptr || recipeValue->kind != PropertyKind::String || recipeValue->s.empty())
		{
			return dependencies;
		}
		const GLengine::Serialization::VirtualPathResult normalized =
			GLengine::Serialization::ProjectPaths::normalize(recipeValue->s);
		if (!normalized.ok || !hasVfxExtension(normalized.normalized))
		{
			return dependencies;
		}
		dependencies.push_back(normalized.normalized);
		return dependencies;
	}
}
