#pragma once

#include <functional>
#include <string>
#include <vector>

#include "engine/serialization/SceneAsset.h"

namespace GLengine
{
	namespace Serialization
	{
		// Record of a single migration step applied when upgrading legacy scene
		// text into the current SceneAsset v2 representation.
		struct SceneAssetMigrationStepRecord
		{
			int fromVersion{ 0 };
			int toVersion{ 0 };
			std::string description;
		};

		// Diagnostic outcome of migrating raw scene text to SceneAsset::kVersion.
		// Non-destructive: migration operates in memory and never writes to disk.
		struct SceneAssetMigrationResult
		{
			bool ok{ false };
			bool migrated{ false };
			std::string sourceFormat; // "scene.v2" | "scene.v1" | "scenePackage.v1" | "unknown"
			int sourceVersion{ 0 };
			int targetVersion{ SceneAsset::kVersion };
			std::vector<SceneAssetMigrationStepRecord> steps;
			std::vector<std::string> warnings;
			std::string migratedText;
			std::string error;
		};

		// One registered version-to-version migration step in the chain.
		// Each step upgrades text from `fromVersion` to `toVersion` (typically N -> N+1).
		struct SceneAssetMigrationStep
		{
			int fromVersion{ 0 };
			int toVersion{ 0 };
			std::string description;
			std::function<bool(const std::string& input, std::string& output, std::vector<std::string>& warnings, std::string* error)> transform;
		};

		// P4-1 (FR-9 / AC-4): SceneAsset version detection and step-by-step
		// migration chain.
		//
		// Built-in paths:
		//   - engine.world.scenePackage.v1 -> engine.scene v1 -> engine.scene v2
		//   - engine.scene v1              -> engine.scene v2
		//   - engine.scene v2              -> pass-through (no migration)
		//
		// Custom chains (e.g. a future 2 -> 3 step) can be registered or tested
		// via `migrateTextWithChain`.
		class SceneAssetMigration
		{
		public:
			// Inspect the raw text header and determine its format and version.
			// Returns false when neither a recognized v1/v2 scene header nor a
			// ScenePackage v1 header can be identified.
			static bool detectFormatAndVersion(
				const std::string& text,
				std::string& formatOut,
				int& versionOut,
				std::string* error = nullptr
			);

			// Built-in single steps exposed so callers and verification tests can
			// compose or test them directly.
			static bool migrateScenePackageV1ToSceneV1(
				const std::string& input,
				std::string& output,
				std::vector<std::string>& warnings,
				std::string* error = nullptr
			);

			static bool migrate_1_2(
				const std::string& input,
				std::string& output,
				std::vector<std::string>& warnings,
				std::string* error = nullptr
			);

			// Returns the default ordered step list (currently 1 -> 2).
			static std::vector<SceneAssetMigrationStep> defaultSteps();

			// Upgrade raw scene text to `targetVersion` (default SceneAsset::kVersion)
			// using the default chain. Failure sets `result.ok = false` and never
			// touches the filesystem.
			static SceneAssetMigrationResult migrateText(
				const std::string& text,
				int targetVersion = SceneAsset::kVersion
			);

			// Same as `migrateText`, with caller-supplied steps (used to verify
			// multi-hop chains such as 1 -> 2 -> 3).
			static SceneAssetMigrationResult migrateTextWithChain(
				const std::string& text,
				int targetVersion,
				const std::vector<SceneAssetMigrationStep>& steps
			);

			// Convenience: migrate raw text and parse the resulting v2 SceneAsset.
			static bool loadAndMigrateText(
				const std::string& text,
				SceneAsset& out,
				SceneAssetMigrationResult* report = nullptr,
				std::string* error = nullptr
			);

			// Convenience: read a file from disk, migrate in memory if needed, and
			// parse into `out`. Never modifies the file on disk.
			static bool loadAndMigrateFile(
				const std::string& path,
				SceneAsset& out,
				SceneAssetMigrationResult* report = nullptr,
				std::string* error = nullptr
			);
		};
	}
}
