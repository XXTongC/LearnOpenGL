#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace GLengine
{
	namespace Serialization
	{
		// Where the project root was discovered from.
		enum class ProjectRootSource
		{
			None,
			MarkerFile,
			ExecutableDirectory
		};

		struct VirtualPathResult
		{
			bool ok{ false };
			// Normalized virtual path (forward slashes, no "." / ".." segments),
			// e.g. "game:/Content/Scenes/solar.scene".
			std::string normalized;
			std::string error;
		};

		// ISS-W07 / W5: identity of a target file on disk at the moment an export
		// candidate was produced. A save compares it again right before the
		// temporary file replaces the target so a stale candidate can never
		// overwrite a file another writer changed in between.
		struct FileStamp
		{
			bool exists{ false };
			std::uintmax_t size{ 0 };
			std::int64_t writeTimeTicks{ 0 };

			bool operator==(const FileStamp& other) const
			{
				return exists == other.exists && size == other.size && writeTimeTicks == other.writeTimeTicks;
			}
			bool operator!=(const FileStamp& other) const { return !(*this == other); }
		};

		// Project root discovery and virtual path handling for the save system.
		//
		// Conventions (ADR-011):
		//   <root>/Content  - committed scene assets and textures
		//   <root>/Saved    - runtime output: scenes, backups, logs, captures
		//   <root>/Config   - user settings
		//
		// Virtual paths are always written with the "game:/" prefix and forward
		// slashes; the resolver maps them below the project root only.
		class ProjectPaths
		{
		public:
			static constexpr const char* kMarkerFileName = "project.ini";
			static constexpr const char* kContentDirectoryName = "Content";
			static constexpr const char* kSavedDirectoryName = "Saved";
			static constexpr const char* kConfigDirectoryName = "Config";
			static constexpr const char* kBackupDirectoryName = "Backup";

			static ProjectPaths& instance();

			// Resets the singleton (tests, relocation checks).
			void reset();

			// Discovers the root from the running executable: walks up from the
			// executable directory looking for the marker file, then falls back to
			// the executable directory itself.
			bool initialize(std::string* error = nullptr);

			// Starts discovery at an explicit directory (used by verification and by
			// callers that already know their working tree).
			bool initializeFromDirectory(const std::string& startDirectory, std::string* error = nullptr);

			bool initializeForRoot(const std::string& rootPath, ProjectRootSource source, std::string* error = nullptr);

			bool isInitialized() const { return mInitialized; }
			const std::string& root() const { return mRoot; }
			ProjectRootSource source() const { return mSource; }

			std::string contentDirectory() const;
			std::string savedDirectory() const;
			std::string configDirectory() const;

			// Resolves "game:/..." to an absolute path below the root. Rejects
			// escaping segments, absolute paths and case-mismatched components.
			std::string resolve(const std::string& virtualPath, std::string* error = nullptr) const;

			// --- virtual path helpers -------------------------------------------

			static bool isVirtualPath(std::string_view path);
			static VirtualPathResult normalize(std::string_view path);
			static std::string makeVirtualPath(std::string_view relativePath);
			// Returns the "game:/dir/" prefix of a virtual path (or "game:/").
			static std::string virtualDirectoryOf(std::string_view virtualPath);
			// Returns the last segment of a virtual or absolute path.
			static std::string fileNameOf(std::string_view path);

			// --- file helpers ----------------------------------------------------

			// Writes through "<target>.tmp", flushes to disk, then replaces the target
			// atomically. Rotates the previous file into <dir>/Backup when keepBackups.
			static bool writeTextAtomically(
				const std::string& absolutePath,
				const std::string& text,
				bool keepBackups,
				std::string* error = nullptr);

			static bool writeBinaryAtomically(
				const std::string& absolutePath,
				const void* data,
				size_t size,
				bool keepBackups,
				std::string* error = nullptr);

			// W5: reads the on-disk stamp of absolutePath (missing file =
			// exists:false). Never throws.
			static FileStamp fileStamp(const std::string& absolutePath);

			// W5: same tmp+replace write as writeTextAtomically, but refuses to
			// publish when the target no longer matches expectedStamp: the check
			// runs before the temporary file is written and again immediately
			// before the replace. On a mismatch the target file is untouched,
			// the temporary file is removed and *error becomes "stale-target: ...".
			static bool writeTextAtomicallyIfUnchanged(
				const std::string& absolutePath,
				const std::string& text,
				bool keepBackups,
				const FileStamp& expectedStamp,
				std::string* error = nullptr);

			static bool readTextFile(const std::string& absolutePath, std::string* text, std::string* error = nullptr);

			// Rotates <absolutePath> into <dir>/Backup/<name>.<n>, keeping the newest
			// `keepCount` copies. Returns false (with error) when rotation fails.
			static bool rotateBackup(const std::string& absolutePath, int keepCount, std::string* error = nullptr);

			// Removes leftover "*.tmp" files below `directory` (startup cleanup).
			static void removeStaleTemporaryFiles(const std::string& directory, int* removedCount = nullptr);

			static std::string executableDirectory();
			static bool directoryExists(const std::string& absolutePath);

		private:
			bool adoptRoot(const std::string& rootPath, ProjectRootSource source, std::string* error);
			bool ensureDirectory(const std::string& absolutePath, std::string* error) const;

			bool mInitialized{ false };
			std::string mRoot;
			ProjectRootSource mSource{ ProjectRootSource::None };
		};
	}
}
