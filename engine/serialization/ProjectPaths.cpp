#define _CRT_SECURE_NO_WARNINGS
#include "engine/serialization/ProjectPaths.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <system_error>
#include <vector>

#ifdef _WIN32
#include <io.h>
#define NOMINMAX
#include <windows.h>
#endif

namespace GLengine
{
	namespace Serialization
	{
		namespace
		{
			namespace fs = std::filesystem;

			fs::path toPath(std::string_view value)
			{
				return fs::path(std::u8string(value.begin(), value.end()));
			}

			std::string fromPath(const fs::path& value)
			{
				const std::u8string text = value.u8string();
				return std::string(text.begin(), text.end());
			}

			std::string toLowerAscii(std::string value)
			{
				for (char& character : value)
				{
					if (character >= 'A' && character <= 'Z')
					{
						character = static_cast<char>(character - 'A' + 'a');
					}
				}
				return value;
			}

			bool equalsIgnoreCaseAscii(std::string_view left, std::string_view right)
			{
				if (left.size() != right.size())
				{
					return false;
				}
				for (size_t index = 0; index < left.size(); ++index)
				{
					char a = left[index];
					char b = right[index];
					if (a >= 'A' && a <= 'Z')
					{
						a = static_cast<char>(a - 'A' + 'a');
					}
					if (b >= 'A' && b <= 'Z')
					{
						b = static_cast<char>(b - 'A' + 'a');
					}
					if (a != b)
					{
						return false;
					}
				}
				return true;
			}

			bool startsWithGamePrefix(std::string_view path, size_t* prefixLength)
			{
				if (path.size() < 6)
				{
					return false;
				}
				if (!equalsIgnoreCaseAscii(path.substr(0, 5), "game:"))
				{
					return false;
				}
				const char separator = path[5];
				if (separator != '/' && separator != '\\')
				{
					return false;
				}
				if (prefixLength != nullptr)
				{
					*prefixLength = 6;
				}
				return true;
			}

			bool hasCaseVariant(const fs::path& parent, const std::string& name, std::string* variant)
			{
				std::error_code errorCode;
				fs::directory_iterator iterator(parent, errorCode);
				if (errorCode)
				{
					return false;
				}
				for (const fs::directory_entry& entry : iterator)
				{
					const std::string candidate = fromPath(entry.path().filename());
					if (candidate == name)
					{
						return false;
					}
					if (equalsIgnoreCaseAscii(candidate, name))
					{
						if (variant != nullptr)
						{
							*variant = candidate;
						}
						return true;
					}
				}
				return false;
			}

			bool ensureDirectoryPath(const fs::path& directory, std::string* error)
			{
				std::error_code errorCode;
				if (fs::exists(directory, errorCode))
				{
					if (fs::is_directory(directory, errorCode))
					{
						return true;
					}
					if (error != nullptr)
					{
						*error = "path exists but is not a directory: " + fromPath(directory);
					}
					return false;
				}
				fs::create_directories(directory, errorCode);
				if (errorCode)
				{
					if (error != nullptr)
					{
						*error = "cannot create directory " + fromPath(directory) + ": " + errorCode.message();
					}
					return false;
				}
				return true;
			}

			std::vector<std::string> splitSegments(std::string_view path)
			{
				std::vector<std::string> segments;
				std::string current;
				for (char character : path)
				{
					if (character == '/' || character == '\\')
					{
						if (!current.empty())
						{
							segments.push_back(current);
							current.clear();
						}
						continue;
					}
					current.push_back(character);
				}
				if (!current.empty())
				{
					segments.push_back(current);
				}
				return segments;
			}

			bool writeFileSync(const fs::path& path, const void* data, size_t size, std::string* error)
			{
				std::FILE* file = std::fopen(fromPath(path).c_str(), "wb");
				if (file == nullptr)
				{
					if (error != nullptr)
					{
						*error = "cannot open " + fromPath(path) + " for writing";
					}
					return false;
				}
				bool ok = true;
				if (size > 0 && std::fwrite(data, 1, size, file) != size)
				{
					ok = false;
					if (error != nullptr)
					{
						*error = "short write to " + fromPath(path);
					}
				}
				if (std::fflush(file) != 0)
				{
					ok = false;
					if (error) *error = "flush failed for " + fromPath(path);
				}
#ifdef _WIN32
				if (ok && _commit(_fileno(file)) != 0)
				{
					ok = false;
					if (error != nullptr)
					{
						*error = "fsync failed for " + fromPath(path);
					}
				}
#endif
				if (std::fclose(file) != 0)
				{
					ok = false;
					if (error) *error = "close failed for " + fromPath(path);
				}
				return ok;
			}

			bool replaceFile(const fs::path& from, const fs::path& to, std::string* error)
			{
#ifdef _WIN32
				if (MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0)
				{
					return true;
				}
				if (error != nullptr)
				{
					*error = "cannot replace " + fromPath(to);
				}
				return false;
#else
				std::error_code errorCode;
				fs::rename(from, to, errorCode);
				if (errorCode)
				{
					if (error != nullptr)
					{
						*error = "cannot replace " + fromPath(to) + ": " + errorCode.message();
					}
					return false;
				}
				return true;
#endif
			}
		}

		ProjectPaths& ProjectPaths::instance()
		{
			static ProjectPaths paths;
			return paths;
		}

		void ProjectPaths::reset()
		{
			mInitialized = false;
			mRoot.clear();
			mSource = ProjectRootSource::None;
		}

		std::string ProjectPaths::executableDirectory()
		{
#ifdef _WIN32
			wchar_t buffer[MAX_PATH * 4];
			const DWORD length = GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
			if (length == 0 || length >= std::size(buffer))
			{
				return std::string();
			}
			const fs::path executablePath(buffer, buffer + length);
			return fromPath(executablePath.parent_path());
#else
			return std::string();
#endif
		}

		bool ProjectPaths::directoryExists(const std::string& absolutePath)
		{
			std::error_code errorCode;
			return fs::is_directory(toPath(absolutePath), errorCode);
		}

		bool ProjectPaths::initialize(std::string* error)
		{
			return initializeFromDirectory(executableDirectory(), error);
		}

		bool ProjectPaths::initializeFromDirectory(const std::string& startDirectory, std::string* error)
		{
			if (startDirectory.empty())
			{
				if (error != nullptr)
				{
					*error = "empty start directory";
				}
				return false;
			}

			std::error_code errorCode;
			fs::path current = fs::absolute(toPath(startDirectory), errorCode);
			if (errorCode || !fs::is_directory(current, errorCode))
			{
				if (error != nullptr)
				{
					*error = "start directory does not exist: " + startDirectory;
				}
				return false;
			}

			// Walk up looking for the marker file.
			fs::path candidate = current;
			for (int depth = 0; depth < 16; ++depth)
			{
				const fs::path marker = candidate / kMarkerFileName;
				if (fs::is_regular_file(marker, errorCode))
				{
					return adoptRoot(fromPath(candidate), ProjectRootSource::MarkerFile, error);
				}
				const fs::path parent = candidate.parent_path();
				if (parent.empty() || parent == candidate)
				{
					break;
				}
				candidate = parent;
			}

			// Fallback: the executable directory itself.
			return adoptRoot(fromPath(current), ProjectRootSource::ExecutableDirectory, error);
		}

		bool ProjectPaths::initializeForRoot(const std::string& rootPath, ProjectRootSource source, std::string* error)
		{
			return adoptRoot(rootPath, source, error);
		}

		bool ProjectPaths::adoptRoot(const std::string& rootPath, ProjectRootSource source, std::string* error)
		{
			std::error_code errorCode;
			const fs::path root = fs::absolute(toPath(rootPath), errorCode);
			if (errorCode || !fs::is_directory(root, errorCode))
			{
				if (error != nullptr)
				{
					*error = "project root does not exist: " + rootPath;
				}
				return false;
			}

			mRoot = fromPath(root);
			mSource = source;
			mInitialized = true;

			// Directory conventions are created lazily so a fresh checkout still works.
			if (!ensureDirectoryPath(root / kSavedDirectoryName, error)
				|| !ensureDirectoryPath(root / kContentDirectoryName, error)
				|| !ensureDirectoryPath(root / kConfigDirectoryName, error))
			{
				mInitialized = false;
				return false;
			}

			removeStaleTemporaryFiles(savedDirectory());
			return true;
		}

		std::string ProjectPaths::contentDirectory() const
		{
			return mRoot.empty() ? std::string() : (mRoot + "/" + kContentDirectoryName);
		}

		std::string ProjectPaths::savedDirectory() const
		{
			return mRoot.empty() ? std::string() : (mRoot + "/" + kSavedDirectoryName);
		}

		std::string ProjectPaths::configDirectory() const
		{
			return mRoot.empty() ? std::string() : (mRoot + "/" + kConfigDirectoryName);
		}

		bool ProjectPaths::ensureDirectory(const std::string& absolutePath, std::string* error) const
		{
			return ensureDirectoryPath(toPath(absolutePath), error);
		}

		bool ProjectPaths::isVirtualPath(std::string_view path)
		{
			size_t prefix = 0;
			return startsWithGamePrefix(path, &prefix) && prefix == 6;
		}

		VirtualPathResult ProjectPaths::normalize(std::string_view path)
		{
			VirtualPathResult result;
			size_t prefixLength = 0;
			if (!startsWithGamePrefix(path, &prefixLength))
			{
				result.error = "path must start with 'game:/'";
				return result;
			}

			const std::string_view remainder = path.substr(prefixLength);
			const std::vector<std::string> segments = splitSegments(remainder);
			for (const std::string& segment : segments)
			{
				if (segment == ".")
				{
					result.error = "path contains a '.' segment";
					return result;
				}
				if (segment == "..")
				{
					result.error = "path escapes the project root with '..'";
					return result;
				}
				if (segment.find(':') != std::string::npos)
				{
					result.error = "path segment contains ':' (absolute path?)";
					return result;
				}
			}

			std::string normalized = "game:/";
			for (size_t index = 0; index < segments.size(); ++index)
			{
				if (index > 0)
				{
					normalized += '/';
				}
				normalized += segments[index];
			}
			result.ok = true;
			result.normalized = normalized;
			return result;
		}

		std::string ProjectPaths::makeVirtualPath(std::string_view relativePath)
		{
			const VirtualPathResult normalized = normalize(std::string("game:/") + std::string(relativePath));
			return normalized.ok ? normalized.normalized : std::string();
		}

		std::string ProjectPaths::virtualDirectoryOf(std::string_view virtualPath)
		{
			const size_t separator = virtualPath.find_last_of('/');
			if (separator == std::string_view::npos)
			{
				return "game:/";
			}
			return std::string(virtualPath.substr(0, separator + 1));
		}

		std::string ProjectPaths::fileNameOf(std::string_view path)
		{
			const size_t separator = path.find_last_of("/\\");
			if (separator == std::string_view::npos)
			{
				return std::string(path);
			}
			return std::string(path.substr(separator + 1));
		}

		std::string ProjectPaths::resolve(const std::string& virtualPath, std::string* error) const
		{
			if (!mInitialized)
			{
				if (error != nullptr)
				{
					*error = "project paths are not initialized";
				}
				return std::string();
			}

			const VirtualPathResult normalized = normalize(virtualPath);
			if (!normalized.ok)
			{
				if (error != nullptr)
				{
					*error = normalized.error;
				}
				return std::string();
			}

			const std::vector<std::string> segments = splitSegments(std::string_view(normalized.normalized).substr(6));
			fs::path current = toPath(mRoot);
			for (size_t index = 0; index < segments.size(); ++index)
			{
				const std::string& segment = segments[index];
				const fs::path candidate = current / segment;

				// Compare the on-disk spelling with the requested one so that a
				// case-mismatched path cannot silently resolve on case-insensitive
				// file systems (ADR-012).
				std::string actualName;
				bool found = false;
				std::error_code directoryError;
				fs::directory_iterator iterator(current, directoryError);
				if (!directoryError)
				{
					for (const fs::directory_entry& entry : iterator)
					{
						const std::string name = fromPath(entry.path().filename());
						if (name == segment)
						{
							found = true;
							actualName = name;
							break;
						}
						if (equalsIgnoreCaseAscii(name, segment))
						{
							actualName = name;
						}
					}
				}

				if (!found)
				{
					if (!actualName.empty())
					{
						if (error != nullptr)
						{
							*error = "case mismatch: requested '" + segment + "' but found '" + actualName + "'";
						}
						return std::string();
					}
					const bool last = (index + 1 == segments.size());
					if (!last)
					{
						if (error != nullptr)
						{
							*error = "directory does not exist: " + segment;
						}
						return std::string();
					}
					// The final component may not exist yet (creation path).
				}
				current = candidate;
			}
			return fromPath(current);
		}

		bool ProjectPaths::writeTextAtomically(
			const std::string& absolutePath,
			const std::string& text,
			bool keepBackups,
			std::string* error)
		{
			return writeBinaryAtomically(absolutePath, text.data(), text.size(), keepBackups, error);
		}

		FileStamp ProjectPaths::fileStamp(const std::string& absolutePath)
		{
			FileStamp stamp{};
			if (absolutePath.empty())
			{
				return stamp;
			}
			const fs::path target = toPath(absolutePath);
			std::error_code errorCode;
			const fs::file_status status = fs::status(target, errorCode);
			if (errorCode || !fs::exists(status) || !fs::is_regular_file(status))
			{
				return stamp;
			}
			stamp.exists = true;
			stamp.size = fs::file_size(target, errorCode);
			if (errorCode)
			{
				stamp.size = 0;
			}
			const fs::file_time_type writeTime = fs::last_write_time(target, errorCode);
			if (!errorCode)
			{
				stamp.writeTimeTicks = static_cast<std::int64_t>(writeTime.time_since_epoch().count());
			}
			return stamp;
		}

		bool ProjectPaths::writeTextAtomicallyIfUnchanged(
			const std::string& absolutePath,
			const std::string& text,
			bool keepBackups,
			const FileStamp& expectedStamp,
			std::string* error)
		{
			if (absolutePath.empty())
			{
				if (error != nullptr)
				{
					*error = "empty target path";
				}
				return false;
			}

			const auto staleError = [&](std::string* out)
			{
				if (out != nullptr)
				{
					*out = "stale-target: '" + absolutePath + "' changed after the export candidate was produced";
				}
			};
			if (fileStamp(absolutePath) != expectedStamp)
			{
				staleError(error);
				return false;
			}

			const fs::path target = toPath(absolutePath);
			if (!target.parent_path().empty() && !ensureDirectoryPath(target.parent_path(), error))
			{
				return false;
			}

			if (keepBackups)
			{
				std::error_code errorCode;
				if (fs::exists(target, errorCode))
				{
					if (!rotateBackup(absolutePath, 5, error))
					{
						return false;
					}
				}
			}

			const fs::path temporary = target.string() + ".tmp";
			if (!writeFileSync(temporary, text.data(), text.size(), error))
			{
				return false;
			}
			// Re-check right before publishing: another writer may have touched
			// the target while the temporary file was being flushed.
			if (fileStamp(absolutePath) != expectedStamp)
			{
				std::error_code errorCode;
				fs::remove(temporary, errorCode);
				staleError(error);
				return false;
			}
			if (!replaceFile(temporary, target, error))
			{
				std::error_code errorCode;
				fs::remove(temporary, errorCode);
				return false;
			}
			return true;
		}

		bool ProjectPaths::writeBinaryAtomically(
			const std::string& absolutePath,
			const void* data,
			size_t size,
			bool keepBackups,
			std::string* error)
		{
			if (absolutePath.empty())
			{
				if (error != nullptr)
				{
					*error = "empty target path";
				}
				return false;
			}

			const fs::path target = toPath(absolutePath);
			if (!target.parent_path().empty() && !ensureDirectoryPath(target.parent_path(), error))
			{
				return false;
			}

			if (keepBackups)
			{
				std::error_code errorCode;
				if (fs::exists(target, errorCode))
				{
					if (!rotateBackup(absolutePath, 5, error))
					{
						return false;
					}
				}
			}

			const fs::path temporary = target.string() + ".tmp";
			if (!writeFileSync(temporary, data, size, error))
			{
				return false;
			}
			if (!replaceFile(temporary, target, error))
			{
				std::error_code errorCode;
				fs::remove(temporary, errorCode);
				return false;
			}
			return true;
		}

		bool ProjectPaths::rotateBackup(const std::string& absolutePath, int keepCount, std::string* error)
		{
			if (keepCount <= 0)
			{
				return true;
			}
			const fs::path target = toPath(absolutePath);
			const std::string fileName = fromPath(target.filename());
			const fs::path backupDirectory = target.parent_path() / kBackupDirectoryName;
			if (!ensureDirectoryPath(backupDirectory, error))
			{
				return false;
			}

			int highestIndex = 0;
			std::vector<std::pair<int, fs::path>> existing;
			std::error_code errorCode;
			fs::directory_iterator iterator(backupDirectory, errorCode);
			if (!errorCode)
			{
				const std::string prefix = fileName + ".";
				for (const fs::directory_entry& entry : iterator)
				{
					const std::string name = fromPath(entry.path().filename());
					if (name.size() <= prefix.size() || name.compare(0, prefix.size(), prefix) != 0)
					{
						continue;
					}
					const std::string suffix = name.substr(prefix.size());
					if (suffix.empty()
						|| !std::all_of(suffix.begin(), suffix.end(), [](unsigned char character) { return std::isdigit(character) != 0; }))
					{
						continue;
					}
					const int index = std::atoi(suffix.c_str());
					existing.emplace_back(index, entry.path());
					highestIndex = (std::max)(highestIndex, index);
				}
			}

			const fs::path destination = backupDirectory / (fileName + "." + std::to_string(highestIndex + 1));
			fs::copy_file(target, destination, fs::copy_options::none, errorCode);
			if (errorCode)
			{
				if (error != nullptr)
				{
					*error = "cannot rotate backup: " + errorCode.message();
				}
				return false;
			}

			existing.emplace_back(highestIndex + 1, destination);
			std::sort(existing.begin(), existing.end(), [](const auto& left, const auto& right) { return left.first < right.first; });
			while (static_cast<int>(existing.size()) > keepCount)
			{
				std::error_code removeError;
				fs::remove(existing.front().second, removeError);
				existing.erase(existing.begin());
			}
			return true;
		}

		void ProjectPaths::removeStaleTemporaryFiles(const std::string& directory, int* removedCount)
		{
			if (removedCount != nullptr)
			{
				*removedCount = 0;
			}
			if (directory.empty())
			{
				return;
			}
			std::error_code errorCode;
			if (!fs::is_directory(toPath(directory), errorCode))
			{
				return;
			}
			for (fs::recursive_directory_iterator iterator(toPath(directory), fs::directory_options::skip_permission_denied, errorCode), end;
				iterator != end;
				iterator.increment(errorCode))
			{
				if (errorCode)
				{
					errorCode.clear();
					continue;
				}
				const fs::path& entry = iterator->path();
				if (!iterator->is_regular_file(errorCode))
				{
					continue;
				}
				if (entry.extension() != ".tmp")
				{
					continue;
				}
				std::error_code removeError;
				if (fs::remove(entry, removeError) && removedCount != nullptr)
				{
					++(*removedCount);
				}
			}
		}

		bool ProjectPaths::readTextFile(const std::string& absolutePath, std::string* text, std::string* error)
		{
			if (text == nullptr)
			{
				return false;
			}
			std::FILE* file = std::fopen(absolutePath.c_str(), "rb");
			if (file == nullptr)
			{
				if (error != nullptr)
				{
					*error = "cannot open " + absolutePath + " for reading";
				}
				return false;
			}
			text->clear();
			char buffer[8192];
			size_t read = 0;
			while ((read = std::fread(buffer, 1, sizeof(buffer), file)) > 0)
			{
				text->append(buffer, read);
			}
			std::fclose(file);
			return true;
		}
	}
}
