// VFX effect system — `--verify-vfx-core` report (task book 06 V01/V11
// recipe-resource cases; delegates V02/V06-core to runEffectWorldCases()).

#include "RuntimeVfxVerification.h"

#include <cmath>
#include <filesystem>
#include <iostream>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

#include "engine/serialization/ProjectPaths.h"
#include "engine/trajectory/Trajectory.h"
#include "engine/vfx/EffectRecipe.h"
#include "engine/vfx/RecipeStore.h"
#include "RuntimeVfxCoreCases.h"
#include "RuntimeVerificationConfig.h"
#include "RuntimeVerificationOutcome.h"

namespace GL_RUNTIME
{
	namespace
	{
		using GLengine::Serialization::ProjectPaths;
		using GLengine::Serialization::ProjectRootSource;

		struct CheckCounter
		{
			int passed{ 0 };
			int failed{ 0 };
		};

		void emit(CheckCounter& counter, const char* id, const char* name, bool ok, const std::string& note = std::string())
		{
			std::cout << "VFX check id=" << id << " case=" << name << " passed=" << (ok ? "yes" : "no") << '\n';
			if (ok)
			{
				++counter.passed;
			}
			else
			{
				++counter.failed;
				std::cout << "VFX info id=" << id << " case=" << name << " detail="
					<< (note.empty() ? std::string("(no detail)") : note) << '\n';
			}
		}

		bool closeTo(double a, double b, double tolerance = 1e-9)
		{
			return std::fabs(a - b) <= tolerance;
		}

		// Project root resolution: the verification runner passes --project=../..;
		// when ProjectPaths is not initialized yet, walk up from the working
		// directory looking for Content/VFX/point-sparks.vfx (same approach as
		// RuntimeVfxCoreCases so core checks work from audit/run).
		void ensureProjectRoot()
		{
			namespace fs = std::filesystem;
			ProjectPaths& paths = ProjectPaths::instance();
			const fs::path marker = fs::path("Content") / "VFX" / "point-sparks.vfx";
			if (paths.isInitialized() && !paths.root().empty())
			{
				std::error_code ec;
				if (fs::is_regular_file(fs::path(paths.root()) / marker, ec))
				{
					return;
				}
			}
			std::error_code ec;
			fs::path directory = fs::current_path(ec);
			if (ec)
			{
				return;
			}
			for (int depth = 0; depth < 8; ++depth)
			{
				std::error_code probeError;
				if (fs::is_regular_file(directory / marker, probeError))
				{
					std::string initError;
					paths.initializeForRoot(directory.string(), ProjectRootSource::MarkerFile, &initError);
					return;
				}
				const fs::path parent = directory.parent_path();
				if (parent.empty() || parent == directory)
				{
					break;
				}
				directory = parent;
			}
		}

		// ------------------------------------------------------------------
		// V01 — TrailHistory arc length, interpolation, rejection rules.
		// Fixture (06-verification): t=0 (0,0,0), t=1 (3,0,0), t=2 (3,4,0);
		// arc length 5 lands at (3,2,0); total arc length is 7.
		// ------------------------------------------------------------------
		void runTrajectoryCases(CheckCounter& counter)
		{
			GL_VFX::TrailHistory history;
			GL_VFX::Sample s0{};
			s0.tick = 0;
			s0.worldPosition = GL_VFX::Vec3(0.0, 0.0, 0.0);
			GL_VFX::Sample s1{};
			s1.tick = 1;
			s1.worldPosition = GL_VFX::Vec3(3.0, 0.0, 0.0);
			GL_VFX::Sample s2{};
			s2.tick = 2;
			s2.worldPosition = GL_VFX::Vec3(3.0, 4.0, 0.0);

			const GL_VFX::Result<void> a0 = history.append(s0, false);
			const GL_VFX::Result<void> a1 = history.append(s1, false);
			const GL_VFX::Result<void> a2 = history.append(s2, false);
			bool arcOk = a0.ok && a1.ok && a2.ok && history.size() == 3;
			std::string note;
			if (arcOk)
			{
				const auto& samples = history.samples();
				arcOk = samples.size() == 3
					&& closeTo(samples[0].arcLength, 0.0)
					&& closeTo(samples[1].arcLength, 3.0)
					&& closeTo(samples[2].arcLength, 7.0)
					&& samples[0].segmentId == 1 && samples[1].segmentId == 1 && samples[2].segmentId == 1
					&& history.intervalCount() == 2;
				if (!arcOk)
				{
					note = "arc lengths / segment ids / interval count mismatch";
				}
				else
				{
					const GL_VFX::Result<GL_VFX::Sample> mid = history.atDistance(1, 5.0);
					arcOk = mid.ok
						&& closeTo(mid.value.worldPosition.x, 3.0, 1e-6)
						&& closeTo(mid.value.worldPosition.y, 2.0, 1e-6)
						&& closeTo(mid.value.worldPosition.z, 0.0, 1e-6);
					if (!arcOk)
					{
						note = "atDistance(5) did not return (3,2,0)";
					}
				}
			}
			else
			{
				note = "append of the three fixture samples failed";
			}
			emit(counter, "V01", "arc_length", arcOk, note);

			// Out-of-range queries never extrapolate.
			const GL_VFX::Result<GL_VFX::Sample> beyond = history.atDistance(1, 7.5);
			const GL_VFX::Result<GL_VFX::Sample> late = history.atTime(99);
			const GL_VFX::Result<GL_VFX::Sample> wrongSegment = history.atDistance(9, 1.0);
			const bool rangeOk = !beyond.ok && beyond.error.code == GL_VFX::ErrorCode::OutOfRange
				&& !late.ok && late.error.code == GL_VFX::ErrorCode::OutOfRange
				&& !wrongSegment.ok && wrongSegment.error.code == GL_VFX::ErrorCode::OutOfRange;
			emit(counter, "V01", "out_of_range", rangeOk, "atDistance/atTime beyond retained data must be OutOfRange");

			// Identical repeat of the current tick is idempotent.
			const GL_VFX::Result<void> repeat = history.append(s2, false);
			const bool repeatOk = repeat.ok && history.size() == 3 && history.intervalCount() == 2;
			emit(counter, "V01", "duplicate_point", repeatOk, "identical repeat must not add a sample or change arc length");

			// Conflicting repeat of the same tick is rejected and changes nothing.
			GL_VFX::Sample conflict{};
			conflict.tick = 2;
			conflict.worldPosition = GL_VFX::Vec3(9.0, 9.0, 0.0);
			const GL_VFX::Result<void> conflictResult = history.append(conflict, false);
			const bool conflictOk = !conflictResult.ok
				&& conflictResult.error.code == GL_VFX::ErrorCode::NonMonotonic
				&& history.size() == 3
				&& closeTo(history.samples().back().worldPosition.y, 4.0);
			emit(counter, "V01", "conflict_tick", conflictOk, "conflicting tick must return NonMonotonic and keep state");

			// Backwards tick is rejected as well.
			GL_VFX::Sample backwards{};
			backwards.tick = 1;
			backwards.worldPosition = GL_VFX::Vec3(1.0, 1.0, 0.0);
			const GL_VFX::Result<void> backwardsResult = history.append(backwards, false);
			const bool backwardsOk = !backwardsResult.ok
				&& backwardsResult.error.code == GL_VFX::ErrorCode::NonMonotonic
				&& history.size() == 3;
			emit(counter, "V01", "backwards_tick", backwardsOk, "tick older than the last sample must be NonMonotonic");

			// Teleport with breakBefore opens a new segment and never forms a
			// triangle across the segment boundary.
			GL_VFX::Sample jump{};
			jump.tick = 3;
			jump.worldPosition = GL_VFX::Vec3(30.0, 0.0, 0.0);
			const GL_VFX::Result<void> jumpResult = history.append(jump, true);
			const bool jumpOk = jumpResult.ok && history.size() == 4
				&& history.samples().back().segmentId == 2
				&& closeTo(history.samples().back().arcLength, 0.0)
				&& history.intervalCount() == 2;
			emit(counter, "V01", "teleport", jumpOk, "breakBefore teleport must open segment 2 with no cross-segment interval");

			// Non-finite input is rejected and leaves the history untouched.
			GL_VFX::Sample bad{};
			bad.tick = 4;
			bad.worldPosition = GL_VFX::Vec3(std::numeric_limits<double>::quiet_NaN(), 0.0, 0.0);
			const GL_VFX::Result<void> badResult = history.append(bad, false);
			const bool badOk = !badResult.ok
				&& badResult.error.code == GL_VFX::ErrorCode::InvalidField
				&& history.size() == 4;
			emit(counter, "V01", "invalid_number", badOk, "NaN position must return InvalidField and keep state");
		}

		// ------------------------------------------------------------------
		// V11 — recipe resource failures report precise code/field/reason and
		// leave existing resources and their keys valid.
		// ------------------------------------------------------------------
		std::string replaceOnce(std::string text, const std::string& from, const std::string& to)
		{
			const std::size_t pos = text.find(from);
			if (pos != std::string::npos)
			{
				text.replace(pos, from.size(), to);
			}
			return text;
		}

		void runRecipeCases(CheckCounter& counter)
		{
			ensureProjectRoot();
			namespace fs = std::filesystem;
			const std::string basePath = "game:/Content/VFX/point-sparks.vfx";

			GL_VFX::RecipeStore store;
			const GL_VFX::Result<GL_VFX::EffectKey> goodKey = store.load(basePath);
			bool baseOk = goodKey.ok && store.find(goodKey.value) != nullptr;
			emit(counter, "V11", "recipe_valid", baseOk, "the fixed point-sparks sample must load through RecipeStore");

			// Missing recipe: error code is MissingRecipe and the previously
			// loaded key/resource stays valid and unchanged.
			const GL_VFX::Result<GL_VFX::EffectKey> missing = store.load("game:/Content/VFX/does-not-exist.vfx");
			const bool missingOk = !missing.ok
				&& missing.error.code == GL_VFX::ErrorCode::MissingRecipe
				&& store.size() == 1
				&& store.find(goodKey.value) != nullptr
				&& store.keyForPath(basePath).has_value();
			emit(counter, "V11", "missing_recipe", missingOk,
				"missing file must be MissingRecipe and keep the old key/resource: " + (missing.ok ? std::string("loaded") : missing.error.toString()));

			// Syntactically invalid recipe paths: absolute, escaping and wrong
			// extension are rejected by validatePath itself as InvalidPath.
			const char* badPaths[] = {
				"C:/Content/VFX/point-sparks.vfx",
				"game:/Content/VFX/../point-sparks.vfx",
				"game:/Content/VFX/point-sparks.txt",
				"../point-sparks.vfx",
			};
			bool pathsOk = true;
			std::string pathNote;
			for (const char* badPath : badPaths)
			{
				const GL_VFX::Result<void> valid = GL_VFX::RecipeStore::validatePath(badPath);
				const GL_VFX::Result<GL_VFX::EffectKey> load = store.load(badPath);
				if (valid.ok || valid.error.code != GL_VFX::ErrorCode::InvalidPath
					|| load.ok || load.error.code != GL_VFX::ErrorCode::InvalidPath)
				{
					pathsOk = false;
					pathNote = std::string("bad path accepted or wrong code: ") + badPath;
					break;
				}
			}
			// A case-mismatched virtual path passes the syntax check but must be
			// rejected when resolved against the real (case-sensitive spelling)
			// project tree on Windows: RecipeStore::load returns InvalidPath.
			if (pathsOk)
			{
				const char* caseMismatchPath = "game:/Content/VFX/Point-Sparks.vfx";
				const GL_VFX::Result<GL_VFX::EffectKey> load = store.load(caseMismatchPath);
				if (load.ok || load.error.code != GL_VFX::ErrorCode::InvalidPath)
				{
					pathsOk = false;
					pathNote = std::string("case-mismatched path must be InvalidPath: ")
						+ (load.ok ? std::string("loaded") : load.error.toString());
				}
			}
			emit(counter, "V11", "invalid_path", pathsOk && store.size() == 1, pathNote);

			// Build the recipe bytes from the real sample on disk (bytes only,
			// never modifying the file) so the negative fixtures stay in sync.
			std::string baseText;
			{
				std::error_code ec;
				const fs::path root = GLengine::Serialization::ProjectPaths::instance().root();
				if (!root.empty())
				{
					const fs::path file = root / "Content" / "VFX" / "point-sparks.vfx";
					if (fs::is_regular_file(file, ec))
					{
						std::FILE* handle = nullptr;
						if (fopen_s(&handle, file.string().c_str(), "rb") == 0 && handle != nullptr)
						{
							std::fseek(handle, 0, SEEK_END);
							const long size = std::ftell(handle);
							std::fseek(handle, 0, SEEK_SET);
							if (size > 0)
							{
								baseText.resize(static_cast<std::size_t>(size));
								if (std::fread(&baseText[0], 1, baseText.size(), handle) != baseText.size())
								{
									baseText.clear();
								}
							}
							std::fclose(handle);
						}
					}
				}
			}
			if (baseText.empty())
			{
				emit(counter, "V11", "negative_fixtures", false, "cannot read Content/VFX/point-sparks.vfx under the project root");
				return;
			}

			// Unsupported version.
			{
				const std::string text = replaceOnce(baseText, "version=1", "version=2");
				const GL_VFX::Result<GL_VFX::EffectRecipe> parsed = GL_VFX::parseRecipe(text);
				const bool ok = !parsed.ok
					&& parsed.error.code == GL_VFX::ErrorCode::UnsupportedVersion
					&& parsed.error.field == "effect.version"
					&& parsed.error.line > 0;
				emit(counter, "V11", "unsupported_version", ok,
					"version=2 must be UnsupportedVersion field=effect.version: " + (parsed.ok ? std::string("accepted") : parsed.error.toString()));
			}

			// Duplicate keyframe time.
			{
				const std::string dupFrom = "color=0,1,0.7,0.3|1,1,0.12,0.01";
				const std::string dupTo = "color=0,1,0.7,0.3|0,1,0.12,0.01";
				const std::string text = replaceOnce(baseText, dupFrom, dupTo);
				const GL_VFX::Result<GL_VFX::EffectRecipe> parsed = GL_VFX::parseRecipe(text);
				const bool ok = text != baseText && !parsed.ok
					&& parsed.error.code == GL_VFX::ErrorCode::InvalidField
					&& parsed.error.field.find("color") != std::string::npos
					&& parsed.error.line > 0;
				emit(counter, "V11", "duplicate_key", ok,
					"duplicate colour key time must be InvalidField field=color: " + (parsed.ok ? std::string("accepted") : parsed.error.toString()));
			}

			// Non-finite numeric value.
			{
				const std::string text = replaceOnce(baseText, "intensity=2.5", "intensity=nan");
				const GL_VFX::Result<GL_VFX::EffectRecipe> parsed = GL_VFX::parseRecipe(text);
				const bool ok = text != baseText && !parsed.ok
					&& parsed.error.code == GL_VFX::ErrorCode::InvalidField
					&& parsed.error.field == "effect.intensity"
					&& parsed.error.line > 0;
				emit(counter, "V11", "nan_value", ok,
					"intensity=nan must be InvalidField field=effect.intensity: " + (parsed.ok ? std::string("accepted") : parsed.error.toString()));
			}

			// A failed loadFromBytes must not mutate the existing store entry.
			{
				const std::string text = replaceOnce(baseText, "version=1", "version=7");
				const GL_VFX::Result<GL_VFX::EffectKey> failed = store.loadFromBytes("game:/Content/VFX/point-sparks.vfx", text);
				const bool ok = !failed.ok
					&& failed.error.code == GL_VFX::ErrorCode::UnsupportedVersion
					&& store.size() == 1
					&& store.keyForPath(basePath).has_value()
					&& *store.keyForPath(basePath) == goodKey.value
					&& store.find(goodKey.value) != nullptr;
				emit(counter, "V11", "failed_load_keeps_old", ok,
					"failed reload must keep the previous key and resource: " + (failed.ok ? std::string("loaded") : failed.error.toString()));
			}
		}
	}

	void RuntimeVfxVerification::report(GLframework::AppRuntimeContext& /*context*/, const RuntimeVerificationConfig& config)
	{
		std::cout << "VFX verify mode=core config="
			<< (config.scene.enableVfxCore ? "enableVfxCore" : "disabled") << '\n';
		CheckCounter counter{};
		runTrajectoryCases(counter);
		runRecipeCases(counter);

		std::string detail;
		// The shared core cases print their own `VFX check id=V02|V06 ...` lines;
		// capture them so this report's totals include them and re-emit them
		// unchanged on stdout in the original order.
		std::ostringstream captured;
		std::cout.flush();
		std::streambuf* originalBuffer = std::cout.rdbuf(captured.rdbuf());
		const bool effectWorldOk = runEffectWorldCases(detail);
		std::cout.rdbuf(originalBuffer);
		const std::string sharedOutput = captured.str();
		std::cout << sharedOutput;
		{
			std::size_t position = 0;
			while ((position = sharedOutput.find("VFX check id=", position)) != std::string::npos)
			{
				const std::size_t lineEnd = sharedOutput.find('\n', position);
				const std::string line = sharedOutput.substr(position,
					lineEnd == std::string::npos ? std::string::npos : lineEnd - position);
				if (line.find("passed=yes") != std::string::npos)
				{
					++counter.passed;
				}
				else
				{
					++counter.failed;
				}
				position = lineEnd == std::string::npos ? sharedOutput.size() : lineEnd + 1;
			}
		}
		if (!effectWorldOk)
		{
			std::cout << "VFX info id=V02/V06 detail=" << (detail.empty() ? std::string("(no detail)") : detail) << '\n';
			if (counter.failed == 0)
			{
				++counter.failed;
			}
		}

		const bool passed = counter.failed == 0 && effectWorldOk;
		std::cout << "VFX core stats: checks=" << (counter.passed + counter.failed)
			<< " passed=" << counter.passed << " failed=" << counter.failed
			<< " effectWorld=" << (effectWorldOk ? "yes" : "no")
			<< " passed=" << (passed ? "yes" : "no") << '\n';
		if (!passed)
		{
			RuntimeVerificationOutcome::markFailed();
		}
	}
}
