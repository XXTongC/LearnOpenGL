#include "engine/vfx/RecipeStore.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <system_error>

#include "engine/serialization/ProjectPaths.h"

namespace GL_VFX
{
	namespace
	{
		using GLengine::Serialization::ProjectPaths;

		bool hasVfxExtension(const std::string& normalized)
		{
			const std::size_t slash = normalized.find_last_of('/');
			const std::string name = (slash == std::string::npos) ? normalized : normalized.substr(slash + 1);
			const std::size_t dot = name.find_last_of('.');
			if (dot == std::string::npos)
			{
				return false;
			}
			std::string extension = name.substr(dot);
			std::transform(extension.begin(), extension.end(), extension.begin(),
				[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return extension == ".vfx";
		}
	}

	Result<void> RecipeStore::validatePath(std::string_view gamePath)
	{
		if (gamePath.empty())
		{
			return Result<void>::failure(makeError(ErrorCode::InvalidPath, "path", "gamePath", "recipe path is empty"));
		}
		if (!ProjectPaths::isVirtualPath(gamePath))
		{
			return Result<void>::failure(makeError(ErrorCode::InvalidPath, "path", "gamePath",
				"recipe path '" + std::string(gamePath) + "' must be a project virtual path starting with 'game:/'"));
		}
		const auto normalized = ProjectPaths::normalize(gamePath);
		if (!normalized.ok)
		{
			return Result<void>::failure(makeError(ErrorCode::InvalidPath, "path", "gamePath",
				"invalid recipe path '" + std::string(gamePath) + "': " + normalized.error));
		}
		if (!hasVfxExtension(normalized.normalized))
		{
			return Result<void>::failure(makeError(ErrorCode::InvalidPath, "path", "gamePath",
				"recipe path '" + normalized.normalized + "' must use the .vfx extension"));
		}
		return Result<void>::success();
	}

	Result<EffectKey> RecipeStore::loadFromBytes(std::string_view gamePath, std::string_view utf8)
	{
		const Result<void> validPath = validatePath(gamePath);
		if (!validPath)
		{
			return Result<EffectKey>::failure(validPath.error);
		}
		const std::string normalized = ProjectPaths::normalize(gamePath).normalized;

		if (utf8.size() > kMaxRecipeBytes)
		{
			return Result<EffectKey>::failure(makeError(ErrorCode::InvalidField, "parse", "file",
				"recipe '" + normalized + "' is " + std::to_string(utf8.size()) + " bytes; the limit is "
				+ std::to_string(kMaxRecipeBytes) + " bytes"));
		}

		EffectKey key;
		key.path = normalized;
		key.version = "v1";
		key.fingerprint = fingerprintBytes(utf8);

		// Same bytes at the same path: reuse the immutable recipe. (The version is
		// always "v1" for this build; included in the key per 07 C0.)
		const auto existing = mEntries.find(key.fingerprint);
		if (existing != mEntries.end() && existing->second.key == key)
		{
			mPathKeys[normalized] = key.fingerprint;
			return Result<EffectKey>::success(key);
		}

		// Decode + validate into a candidate first; only a valid candidate is
		// inserted, so a failed load never replaces an existing resource.
		Result<EffectRecipe> parsed = parseRecipe(utf8);
		if (!parsed)
		{
			return Result<EffectKey>::failure(parsed.error);
		}

		// The requested path must match the decoded recipe identity only in the
		// sense that the same file may be referenced from more than one path;
		// the id is the recipe's own stable id and stays as written.

		Entry entry;
		entry.key = key;
		entry.recipe = std::make_shared<const EffectRecipe>(std::move(parsed.value));
		mEntries[key.fingerprint] = std::move(entry);
		mPathKeys[normalized] = key.fingerprint;
		return Result<EffectKey>::success(key);
	}

	Result<EffectKey> RecipeStore::load(std::string_view gamePath)
	{
		const Result<void> validPath = validatePath(gamePath);
		if (!validPath)
		{
			return Result<EffectKey>::failure(validPath.error);
		}
		const std::string normalized = ProjectPaths::normalize(gamePath).normalized;

		ProjectPaths& paths = ProjectPaths::instance();
		std::string pathError;
		// Verification hosts may not have gone through the full project-root
		// bootstrap; discover the root from the executable when needed.
		if (!paths.isInitialized())
		{
			if (!paths.initialize(&pathError))
			{
				return Result<EffectKey>::failure(makeError(ErrorCode::InvalidPath, "path", "projectRoot",
					"project paths are not initialized and the root could not be discovered: " + pathError));
			}
		}
		std::string resolveError;
		const std::string absolute = paths.resolve(normalized, &resolveError);
		if (absolute.empty())
		{
			return Result<EffectKey>::failure(makeError(ErrorCode::InvalidPath, "path", "gamePath",
				"recipe path '" + normalized + "' could not be resolved: " + resolveError));
		}

		std::error_code fileError;
		const bool exists = std::filesystem::is_regular_file(std::filesystem::path(absolute), fileError);
		if (!exists)
		{
			return Result<EffectKey>::failure(makeError(ErrorCode::MissingRecipe, "load", "gamePath",
				"recipe file '" + normalized + "' does not exist at '" + absolute + "'"));
		}
		std::string text;
		std::string readError;
		if (!ProjectPaths::readTextFile(absolute, &text, &readError))
		{
			return Result<EffectKey>::failure(makeError(ErrorCode::IoError, "load", "gamePath",
				"recipe file '" + normalized + "' could not be read: " + readError));
		}
		if (text.size() > kMaxRecipeBytes)
		{
			return Result<EffectKey>::failure(makeError(ErrorCode::InvalidField, "parse", "file",
				"recipe '" + normalized + "' is " + std::to_string(text.size()) + " bytes; the limit is "
				+ std::to_string(kMaxRecipeBytes) + " bytes", 0));
		}
		return loadFromBytes(normalized, text);
	}

	std::shared_ptr<const EffectRecipe> RecipeStore::find(const EffectKey& key) const
	{
		const auto it = mEntries.find(key.fingerprint);
		if (it == mEntries.end() || !(it->second.key == key))
		{
			return nullptr;
		}
		return it->second.recipe;
	}

	const EffectRecipe* RecipeStore::recipePtr(const EffectKey& key) const
	{
		const auto it = mEntries.find(key.fingerprint);
		if (it == mEntries.end() || !(it->second.key == key))
		{
			return nullptr;
		}
		return it->second.recipe.get();
	}

	bool RecipeStore::contains(const EffectKey& key) const
	{
		const auto it = mEntries.find(key.fingerprint);
		return it != mEntries.end() && it->second.key == key;
	}

	std::optional<EffectKey> RecipeStore::keyForPath(std::string_view gamePath) const
	{
		if (!ProjectPaths::isVirtualPath(gamePath))
		{
			return std::nullopt;
		}
		const auto normalized = ProjectPaths::normalize(gamePath);
		if (!normalized.ok)
		{
			return std::nullopt;
		}
		const auto pathIt = mPathKeys.find(normalized.normalized);
		if (pathIt == mPathKeys.end())
		{
			return std::nullopt;
		}
		const auto entryIt = mEntries.find(pathIt->second);
		if (entryIt == mEntries.end())
		{
			return std::nullopt;
		}
		return entryIt->second.key;
	}
}
