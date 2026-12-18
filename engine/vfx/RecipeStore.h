#pragma once

// VFX effect system — read-only recipe resource store (task book 07 C0/C2, 09 §A).
//
// RecipeStore loads `game:/Content/VFX/*.vfx` through ProjectPaths, decodes
// and validates the text into an immutable EffectRecipe, and caches it under
// its EffectKey (normalized path + resource version + content fingerprint).
// The same bytes at the same path reuse the same shared_ptr; changed bytes
// produce a different key and a different instance. Loading never mutates an
// existing entry: a failed load keeps the old key and old recipe valid
// ("加载先解码、校验、准备候选，失败保留旧资源及效果").
//
// The store is CPU-only (no GL, no scene types) so the CPU simulation, the
// editor and headless verification share it.

#include <cstddef>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "engine/vfx/EffectRecipe.h"
#include "engine/vfx/VfxTypes.h"

namespace GL_VFX
{
	class RecipeStore
	{
	public:
		// One immutable resource, keyed by path + version + fingerprint.
		struct Entry
		{
			EffectKey key;
			std::shared_ptr<const EffectRecipe> recipe;
		};

		// Loads (or reuses) a recipe from a project virtual path such as
		// "game:/Content/VFX/solar-eject.vfx".
		//   * non-virtual / escaping / non-.vfx / case-mismatched paths ->
		//     InvalidPath;
		//   * unreadable or oversized file -> MissingRecipe / IoError;
		//   * decode/validate errors keep the offending field and line.
		// On success returns the EffectKey to look the recipe up with find().
		Result<EffectKey> load(std::string_view gamePath);

		// Loads a recipe from already-read bytes at a virtual path (verification
		// and future embedded archives); the same path rules apply.
		Result<EffectKey> loadFromBytes(std::string_view gamePath, std::string_view utf8);

		// Read-only lookup. Returns nullptr when the key is unknown (e.g. it
		// belonged to an older reload that this store never saw).
		std::shared_ptr<const EffectRecipe> find(const EffectKey& key) const;
		const EffectRecipe* recipePtr(const EffectKey& key) const;
		bool contains(const EffectKey& key) const;

		// Latest successfully loaded key for a path, if any.
		std::optional<EffectKey> keyForPath(std::string_view gamePath) const;
		std::size_t size() const { return mEntries.size(); }
		void clear() { mEntries.clear(); mPathKeys.clear(); }

		// Validates and normalizes a virtual recipe path without touching disk.
		static Result<void> validatePath(std::string_view gamePath);

	private:
		// Keyed by fingerprint (unique per bytes); path/version are part of the
		// key so the same bytes under a different path are a distinct resource.
		std::map<std::string, Entry> mEntries;
		std::map<std::string, std::string> mPathKeys; // normalized path -> fingerprint
	};
}
