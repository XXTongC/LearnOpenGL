#include "RuntimeScenePathLayerVerification.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include "../engine/serialization/ContentHash.h"
#include "../engine/serialization/ProjectPaths.h"
#include "../tools/Logger/LogManager.h"
#include "AppRuntimeContext.h"
#include "RuntimeApplicationConfig.h"
#include "RuntimeProjectPathsSetup.h"
#include "RuntimeVerificationArgs.h"
#include "RuntimeVerificationOutcome.h"

namespace GL_RUNTIME
{
	namespace
	{
		namespace fs = std::filesystem;
		using GLengine::Serialization::ContentHash;
		using GLengine::Serialization::ProjectPaths;

		void reportLine(const std::string& text)
		{
			LogInfo(text);
			std::cout << text << std::endl;
		}

		bool writeText(const fs::path& path, const std::string& text)
		{
			std::error_code errorCode;
			fs::create_directories(path.parent_path(), errorCode);
			std::ofstream stream(path, std::ios::binary | std::ios::trunc);
			if (!stream)
			{
				return false;
			}
			stream.write(text.data(), static_cast<std::streamsize>(text.size()));
			return stream.good();
		}

		bool readText(const fs::path& path, std::string* text)
		{
			std::ifstream stream(path, std::ios::binary);
			if (!stream || text == nullptr)
			{
				return false;
			}
			text->assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
			return true;
		}

		bool fileExists(const fs::path& path)
		{
			std::error_code errorCode;
			return fs::is_regular_file(path, errorCode);
		}

		int countBackups(const fs::path& backupDirectory, const std::string& fileName)
		{
			std::error_code errorCode;
			if (!fs::is_directory(backupDirectory, errorCode))
			{
				return 0;
			}
			int count = 0;
			const std::string prefix = fileName + ".";
			for (const fs::directory_entry& entry : fs::directory_iterator(backupDirectory, errorCode))
			{
				const std::string name = entry.path().filename().string();
				if (name.size() > prefix.size() && name.compare(0, prefix.size(), prefix) == 0)
				{
					++count;
				}
			}
			return count;
		}

		bool rejectVirtualPath(const std::string& virtualPath)
		{
			std::string error;
			const ProjectPaths& paths = ProjectPaths::instance();
			const std::string resolved = paths.resolve(virtualPath, &error);
			return resolved.empty() && !error.empty();
		}
	}

	void RuntimeScenePathLayerVerification::reportPreparedScene(
		GLframework::AppRuntimeContext& context,
		const RuntimeVerificationConfig& config
	)
	{
		if (!config.scene.enablePathLayer)
		{
			return;
		}

		const fs::path probeRoot = fs::absolute(fs::path("out/scene_path_layer_probe"));
		std::error_code errorCode;
		fs::remove_all(probeRoot, errorCode);

		fs::create_directories(probeRoot / "Content", errorCode);
		fs::create_directories(probeRoot / "Content/Scenes", errorCode);
		fs::create_directories(probeRoot / "Saved", errorCode);
		fs::create_directories(probeRoot / "Config", errorCode);

		const bool markerWritten = writeText(probeRoot / ProjectPaths::kMarkerFileName, "[project]\nname = path-layer-probe\n");
		const bool staleWritten = writeText(probeRoot / "Saved/leftover.tmp", "stale");

		ProjectPaths& paths = ProjectPaths::instance();
		paths.reset();

		std::string error;
		const bool initialized = paths.initializeFromDirectory(probeRoot.string(), &error);
		const std::string expectedRoot = fs::absolute(probeRoot).string();
		const bool rootMatched = initialized && paths.root() == expectedRoot;
		const bool sourceMatched = initialized && paths.source() == GLengine::Serialization::ProjectRootSource::MarkerFile;
		const bool contentDirectoryPresent = ProjectPaths::directoryExists(paths.contentDirectory());
		const bool savedDirectoryPresent = ProjectPaths::directoryExists(paths.savedDirectory());
		const bool configDirectoryPresent = ProjectPaths::directoryExists(paths.configDirectory());
		const bool staleRemoved = !fileExists(probeRoot / "Saved/leftover.tmp");

		// --- virtual path normalization --------------------------------------
		int pathAccepted = 0;
		int pathRejected = 0;

		const auto normalize = [](const std::string& value) { return ProjectPaths::normalize(value); };
		const auto accept = [&](const std::string& value, const std::string& expected) {
			const auto result = normalize(value);
			if (result.ok && result.normalized == expected)
			{
				++pathAccepted;
				return true;
			}
			++pathRejected;
			return false;
		};

		accept("game:\\Content\\Scenes\\a.scene", "game:/Content/Scenes/a.scene");
		accept("game:/Saved//captures/b.ppm", "game:/Saved/captures/b.ppm");

		const auto reject = [&](const std::string& value) {
			const auto result = normalize(value);
			if (!result.ok)
			{
				++pathRejected;
				return true;
			}
			return false;
		};

		reject("game:/../etc/passwd");
		reject("game:/Content/../../escape.scene");
		reject("C:\\Windows\\system32\\x.scene");
		reject("/absolute/path.scene");

		const bool escapeRejected = rejectVirtualPath("game:/Content/../../escape.scene");
		const bool absoluteRejected = rejectVirtualPath("C:\\Windows\\system32\\x.scene");
		const bool caseRejected = rejectVirtualPath("game:/content/scenes/a.scene");

		const std::string resolvedContent = paths.resolve("game:/Content/Scenes/a.scene", &error);
		const bool resolvedBelowRoot = !resolvedContent.empty()
			&& resolvedContent.compare(0, expectedRoot.size(), expectedRoot) == 0;

		// --- atomic write + backup rotation ----------------------------------
		const fs::path scenePath = probeRoot / "Saved/probe.scene";
		bool atomicWriteOk = true;
		for (int iteration = 1; iteration <= 7; ++iteration)
		{
			atomicWriteOk = atomicWriteOk
				&& ProjectPaths::writeTextAtomically(scenePath.string(), "version=" + std::to_string(iteration) + "\n", true, &error);
		}
		std::string latestText;
		const bool latestReadable = readText(scenePath, &latestText) && latestText == "version=7\n";
		const int backupCount = countBackups(probeRoot / "Saved/Backup", "probe.scene");
		const bool noTemporaryLeft = !fileExists(scenePath.string() + ".tmp");

		// --- content hashed asset references ---------------------------------
		const fs::path assetPath = probeRoot / "Content/tex.bin";
		const bool assetWritten = writeText(assetPath, "solar-texture-v1");
		std::string hash;
		const bool hashed = ContentHash::hashFile(assetPath.string(), &hash, &error);
		const std::string reference = ContentHash::makeAssetReference("game:/Content/tex.bin", hash);
		std::string parsedPath;
		std::string parsedHash;
		const bool parsed = ContentHash::parseAssetReference(reference, &parsedPath, &parsedHash)
			&& parsedPath == "game:/Content/tex.bin"
			&& parsedHash == hash;

		bool mismatchBefore = false;
		const bool verifiedBefore = ContentHash::verifyAssetReference(assetPath.string(), reference, &mismatchBefore, &error);

		writeText(assetPath, "solar-texture-v2");
		bool mismatchAfter = false;
		const bool verifiedAfter = ContentHash::verifyAssetReference(assetPath.string(), reference, &mismatchAfter, &error);

		const bool passed = initialized && rootMatched && sourceMatched
			&& contentDirectoryPresent && savedDirectoryPresent && configDirectoryPresent
			&& staleRemoved && markerWritten && staleWritten
			&& pathAccepted == 2 && pathRejected >= 4
			&& escapeRejected && absoluteRejected && caseRejected
			&& resolvedBelowRoot
			&& atomicWriteOk && latestReadable && backupCount == 5 && noTemporaryLeft
			&& assetWritten && hashed && hash.size() == ContentHash::kHashHexLength && parsed
			&& verifiedBefore && !mismatchBefore && verifiedAfter && mismatchAfter;

		std::string report = "Scene path layer stats:";
		report += " root=" + std::string(rootMatched ? "matched" : "mismatch");
		report += ", source=" + std::string(sourceMatched ? "marker" : "fallback");
		report += ", contentDir=" + std::string(contentDirectoryPresent ? "yes" : "no");
		report += ", savedDir=" + std::string(savedDirectoryPresent ? "yes" : "no");
		report += ", configDir=" + std::string(configDirectoryPresent ? "yes" : "no");
		report += ", staleTmpRemoved=" + std::string(staleRemoved ? "yes" : "no");
		report += ", pathAccepted=" + std::to_string(pathAccepted);
		report += ", pathRejected=" + std::to_string(pathRejected);
		report += ", escapeRejected=" + std::string(escapeRejected ? "yes" : "no");
		report += ", absoluteRejected=" + std::string(absoluteRejected ? "yes" : "no");
		report += ", caseRejected=" + std::string(caseRejected ? "yes" : "no");
		report += ", resolvedBelowRoot=" + std::string(resolvedBelowRoot ? "yes" : "no");
		report += ", atomicWrite=" + std::string(atomicWriteOk && latestReadable ? "yes" : "no");
		report += ", backupCount=" + std::to_string(backupCount);
		report += ", staleTempFile=" + std::string(noTemporaryLeft ? "no" : "yes");
		report += ", assetHash=" + std::string(hash.size() == ContentHash::kHashHexLength ? hash : "invalid");
		report += ", hashVerified=" + std::string(verifiedBefore && !mismatchBefore ? "yes" : "no");
		report += ", hashMismatchDetected=" + std::string(verifiedAfter && mismatchAfter ? "yes" : "no");
		report += ", passed=" + std::string(passed ? "yes" : "no");
		reportLine(report);

		(void)context;
	}

	void RuntimeScenePathLayerVerification::reportProjectRoot(
		GLframework::AppRuntimeContext& context,
		const RuntimeVerificationConfig& config
	)
	{
		if (!config.scene.enableProjectRoot)
		{
			return;
		}

		const fs::path probeRoot = fs::absolute(fs::path("out/scene_project_root_probe"));
		std::error_code errorCode;
		fs::remove_all(probeRoot, errorCode);
		fs::create_directories(probeRoot / "Content/Scenes", errorCode);

		const bool markerWritten = writeText(
			probeRoot / ProjectPaths::kMarkerFileName,
			"[project]\nname = project-root-probe\n");
		const bool sceneWritten = writeText(
			probeRoot / "Content/Scenes/p1_8_probe.scene",
			"version=2\n");

		// --- argument parsing ------------------------------------------------
		const std::string projectArgument = "--project=" + probeRoot.string();
		const std::string sceneArgument = "--scene=game:/Content/Scenes/p1_8_probe.scene";
		char* probeArguments[] = {
			const_cast<char*>("text2"),
			const_cast<char*>(projectArgument.c_str()),
			const_cast<char*>(sceneArgument.c_str()),
			const_cast<char*>("--verify-scene-project-root")
		};
		const RuntimeApplicationShellConfig parsed =
			makeShellConfigFromArguments(4, probeArguments);
		const bool argumentParsed = parsed.projectRoot == probeRoot.string()
			&& parsed.sceneAssetPath == "game:/Content/Scenes/p1_8_probe.scene";

		// --- project root initialization + virtual resolution ----------------
		ProjectPaths& paths = ProjectPaths::instance();
		paths.reset();
		std::string error;
		const bool rootInitialized = initializeProjectPathsFromShellConfig(parsed, &error);
		const std::string expectedRoot = fs::absolute(probeRoot).string();
		const bool rootMatched = rootInitialized && ProjectPaths::instance().root() == expectedRoot;

		std::string resolved;
		std::string resolveError;
		const bool virtualResolved = resolveSceneAssetConfiguredPath(
			parsed.sceneAssetPath, &resolved, &resolveError)
			&& fileExists(resolved)
			&& resolved.compare(0, expectedRoot.size(), expectedRoot) == 0;

		// --- diagnostic when no project root is initialized ------------------
		paths.reset();
		std::string missingRootResolved;
		std::string missingRootError;
		const bool missingRootRejected = !resolveSceneAssetConfiguredPath(
			"game:/Content/Scenes/p1_8_probe.scene", &missingRootResolved, &missingRootError)
			&& missingRootError.find("project root") != std::string::npos;

		// --- diagnostic for an invalid --project root ------------------------
		RuntimeApplicationShellConfig invalidConfig{};
		invalidConfig.projectRoot = (probeRoot / "missing_root").string();
		std::string invalidError;
		const bool invalidRootRejected = !initializeProjectPathsFromShellConfig(
			invalidConfig, &invalidError)
			&& invalidError.find("project root does not exist") != std::string::npos;

		// --- plain file paths stay untouched without a project root ----------
		paths.reset();
		std::string diskResolved;
		std::string diskError;
		const std::string diskPath = (probeRoot / "Content/Scenes/p1_8_probe.scene").string();
		const bool diskPathUnaffected = resolveSceneAssetConfiguredPath(
			diskPath, &diskResolved, &diskError)
			&& diskResolved == diskPath;

		paths.reset();

		const bool passed = markerWritten && sceneWritten && argumentParsed
			&& rootInitialized && rootMatched && virtualResolved
			&& missingRootRejected && invalidRootRejected && diskPathUnaffected;

		std::string report = "Scene project root stats:";
		report += " argumentParsed=" + std::string(argumentParsed ? "yes" : "no");
		report += ", rootInitialized=" + std::string(rootMatched ? "yes" : "no");
		report += ", virtualResolved=" + std::string(virtualResolved ? "yes" : "no");
		report += ", missingRootDiagnostic=" + std::string(missingRootRejected ? "yes" : "no");
		report += ", invalidRootDiagnostic=" + std::string(invalidRootRejected ? "yes" : "no");
		report += ", diskPathUnaffected=" + std::string(diskPathUnaffected ? "yes" : "no");
		report += ", passed=" + std::string(passed ? "yes" : "no");
		reportLine(report);

		if (!passed)
		{
			GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
		}

		(void)context;
	}
}
