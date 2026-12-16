#include "EditorAutosave.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <utility>

namespace
{
	std::string trim(const std::string& value)
	{
		const std::size_t first = value.find_first_not_of(" \t\r\n");
		if (first == std::string::npos)
		{
			return {};
		}
		const std::size_t last = value.find_last_not_of(" \t\r\n");
		return value.substr(first, last - first + 1);
	}

	std::string sanitizeSegment(const std::string& value)
	{
		std::string result{};
		for (const char character : value)
		{
			const unsigned char code = static_cast<unsigned char>(character);
			if (std::isalnum(code) != 0 || character == '-' || character == '_' || character == '.')
			{
				result += character;
			}
			else
			{
				result += '_';
			}
		}
		if (result.empty())
		{
			result = "untitled";
		}
		return result;
	}

	std::string fileNameOf(const std::string& path)
	{
		const std::size_t separator = path.find_last_of("/\\");
		return separator == std::string::npos ? path : path.substr(separator + 1);
	}

	std::string stemOf(const std::string& fileName)
	{
		const std::size_t dot = fileName.find_last_of('.');
		return dot == std::string::npos ? fileName : fileName.substr(0, dot);
	}

	bool writeTextFile(const std::string& path, const std::string& text, std::string* error)
	{
		std::ofstream output(path, std::ios::binary | std::ios::trunc);
		if (!output.is_open())
		{
			if (error != nullptr)
			{
				*error = "cannot write " + path;
			}
			return false;
		}
		output << text;
		if (!output.good())
		{
			if (error != nullptr)
			{
				*error = "cannot write " + path;
			}
			return false;
		}
		return true;
	}
}

GL_EDITOR::EditorAutosave::EditorAutosave(EditorAutosaveConfig config)
	: mConfig(std::move(config))
{
}

double GL_EDITOR::EditorAutosave::currentTimeSeconds()
{
	const auto now = std::chrono::system_clock::now().time_since_epoch();
	return std::chrono::duration<double>(now).count();
}

std::string GL_EDITOR::EditorAutosave::documentId(const EditorDocument& document) const
{
	if (document.hasPath())
	{
		return sanitizeSegment(stemOf(fileNameOf(document.path())));
	}
	return sanitizeSegment(document.sceneAsset().name);
}

std::string GL_EDITOR::EditorAutosave::autosavePathFor(const EditorDocument& document) const
{
	return mConfig.autosaveDirectory + "/" + documentId(document) + ".scene";
}

std::string GL_EDITOR::EditorAutosave::metaPathFor(const EditorDocument& document) const
{
	return mConfig.autosaveDirectory + "/" + documentId(document) + ".meta";
}

bool GL_EDITOR::EditorAutosave::markSessionDirty(double nowSeconds, std::string* error)
{
	std::filesystem::create_directories(
		std::filesystem::path(mConfig.sessionMarkerPath).parent_path()
	);
	std::ostringstream text{};
	text << "# Local editor session marker\n";
	text << "clean=0\n";
	text << "time=" << nowSeconds << "\n";
	return writeTextFile(mConfig.sessionMarkerPath, text.str(), error);
}

bool GL_EDITOR::EditorAutosave::markCleanShutdown(double nowSeconds, std::string* error)
{
	std::filesystem::create_directories(
		std::filesystem::path(mConfig.sessionMarkerPath).parent_path()
	);
	std::ostringstream text{};
	text << "# Local editor session marker\n";
	text << "clean=1\n";
	text << "time=" << nowSeconds << "\n";
	return writeTextFile(mConfig.sessionMarkerPath, text.str(), error);
}

double GL_EDITOR::EditorAutosave::readSessionMarkerTime(bool* clean) const
{
	if (clean != nullptr)
	{
		*clean = false;
	}

	std::ifstream input(mConfig.sessionMarkerPath);
	if (!input.is_open())
	{
		return -1.0;
	}

	double time = -1.0;
	std::string line{};
	while (std::getline(input, line))
	{
		line = trim(line);
		if (line.empty() || line.front() == '#')
		{
			continue;
		}
		const std::size_t separator = line.find('=');
		if (separator == std::string::npos)
		{
			continue;
		}
		const std::string key = trim(line.substr(0, separator));
		const std::string value = trim(line.substr(separator + 1));
		if (key == "time")
		{
			try
			{
				time = std::stod(value);
			}
			catch (...)
			{
				time = -1.0;
			}
		}
		else if (key == "clean" && clean != nullptr)
		{
			*clean = (value == "1");
		}
	}
	return time;
}

bool GL_EDITOR::EditorAutosave::previousSessionWasUnclean() const
{
	bool clean = false;
	readSessionMarkerTime(&clean);
	return !clean;
}

void GL_EDITOR::EditorAutosave::beginSession(double nowSeconds, std::string* error)
{
	// Decide recovery BEFORE marking this session dirty: after that the marker
	// always reads "unclean" and every autosave would look recoverable.
	mRecoveryAvailableAtStart = offersRecovery();
	mSessionStarted = true;
	markSessionDirty(nowSeconds, error);
	mEditsSinceAutosave = 0;
	mLastDepth = 0;
	mHasLastDepth = true;
	mHasLastAutosaveTime = false;
	mAutosaveWritten = false;
}

bool GL_EDITOR::EditorAutosave::writeMeta(
	const std::string& metaPath,
	const AutosaveInfo& info,
	std::string* error
) const
{
	std::ostringstream text{};
	text << "# Editor autosave marker\n";
	text << "autosave=1\n";
	text << "time=" << info.time << "\n";
	text << "path=" << info.sourcePath << "\n";
	text << "name=" << info.name << "\n";
	return writeTextFile(metaPath, text.str(), error);
}

bool GL_EDITOR::EditorAutosave::readMeta(const std::string& metaPath, AutosaveInfo& info) const
{
	info = AutosaveInfo{};
	std::ifstream input(metaPath);
	if (!input.is_open())
	{
		return false;
	}

	bool autosave = false;
	std::string line{};
	while (std::getline(input, line))
	{
		line = trim(line);
		if (line.empty() || line.front() == '#')
		{
			continue;
		}
		const std::size_t separator = line.find('=');
		if (separator == std::string::npos)
		{
			continue;
		}
		const std::string key = trim(line.substr(0, separator));
		const std::string value = trim(line.substr(separator + 1));
		if (key == "autosave")
		{
			autosave = (value == "1");
		}
		else if (key == "time")
		{
			try
			{
				info.time = std::stod(value);
			}
			catch (...)
			{
				info.time = 0.0;
			}
		}
		else if (key == "path")
		{
			info.sourcePath = value;
		}
		else if (key == "name")
		{
			info.name = value;
		}
	}
	info.valid = autosave;
	return info.valid;
}

bool GL_EDITOR::EditorAutosave::writeAutosave(
	EditorDocument& document,
	double nowSeconds,
	std::string* error
)
{
	std::error_code code{};
	std::filesystem::create_directories(mConfig.autosaveDirectory, code);
	if (code)
	{
		if (error != nullptr)
		{
			*error = "cannot create autosave directory: " + mConfig.autosaveDirectory;
		}
		return false;
	}

	const std::string scenePath = autosavePathFor(document);
	// ISS-W05: the autosave copy comes from the same export -> commit pipeline
	// as a manual save (projection of the committed World only, validated and
	// published atomically). A preview, a transaction or a write failure leaves
	// the previous copy and every document stamp untouched.
	if (document.previewActive())
	{
		if (error != nullptr)
		{
			*error = "PreviewActive: finish or cancel the active edit before autosaving";
		}
		return false;
	}
	GL_EDITOR::EditorExportCandidate candidate{};
	if (!document.exportCommitted(scenePath, &candidate, error))
	{
		return false;
	}
	const GL_EDITOR::EditorSaveReceipt receipt = document.commitCandidate(candidate, scenePath, GL_EDITOR::EditorSaveMode::Autosave, error);
	if (!receipt.ok)
	{
		return false;
	}

	AutosaveInfo info{};
	info.valid = true;
	info.time = nowSeconds;
	info.sourcePath = document.path();
	info.name = document.sceneAsset().name;
	if (!writeMeta(metaPathFor(document), info, error))
	{
		return false;
	}

	mLastAutosaveTime = nowSeconds;
	mHasLastAutosaveTime = true;
	mEditsSinceAutosave = 0;
	mAutosaveWritten = true;
	mTrackedScenePath = scenePath;
	mTrackedMetaPath = metaPathFor(document);
	document.markAutosavePending();
	return true;
}

bool GL_EDITOR::EditorAutosave::hasAutosave(const EditorDocument& document) const
{
	return std::filesystem::is_regular_file(autosavePathFor(document));
}

bool GL_EDITOR::EditorAutosave::clearAutosave(const EditorDocument& document)
{
	std::error_code code{};
	std::filesystem::remove(autosavePathFor(document), code);
	std::filesystem::remove(metaPathFor(document), code);
	clearTrackedAutosave();
	mAutosaveWritten = false;
	return true;
}

void GL_EDITOR::EditorAutosave::clearTrackedAutosave()
{
	std::error_code code{};
	if (!mTrackedScenePath.empty())
	{
		std::filesystem::remove(mTrackedScenePath, code);
	}
	if (!mTrackedMetaPath.empty())
	{
		std::filesystem::remove(mTrackedMetaPath, code);
	}
	mTrackedScenePath.clear();
	mTrackedMetaPath.clear();
}

bool GL_EDITOR::EditorAutosave::readNewestAutosave(AutosaveInfo& info) const
{
	info = AutosaveInfo{};
	std::error_code code{};
	if (!std::filesystem::is_directory(mConfig.autosaveDirectory, code))
	{
		return false;
	}

	bool found = false;
	for (const std::filesystem::directory_entry& entry :
		std::filesystem::directory_iterator(mConfig.autosaveDirectory, code))
	{
		if (code || !entry.is_regular_file())
		{
			continue;
		}
		if (entry.path().extension() != ".meta")
		{
			continue;
		}

		AutosaveInfo candidate{};
		if (!readMeta(entry.path().string(), candidate))
		{
			continue;
		}
		if (!found || candidate.time >= info.time)
		{
			info = candidate;
			found = true;
		}
	}
	return found;
}

bool GL_EDITOR::EditorAutosave::offersRecovery() const
{
	if (mSessionStarted)
	{
		// Snapshot taken by beginSession(), before this session marked itself
		// dirty. Without the snapshot the current session's own autosave would
		// re-open the recovery prompt mid-session (ISS-E29).
		return mRecoveryAvailableAtStart;
	}
	AutosaveInfo info{};
	if (!readNewestAutosave(info))
	{
		return false;
	}
	return previousSessionWasUnclean();
}

bool GL_EDITOR::EditorAutosave::recover(EditorDocument& document, std::string* error)
{
	AutosaveInfo info{};
	if (!readNewestAutosave(info))
	{
		if (error != nullptr)
		{
			*error = "no autosave to recover";
		}
		return false;
	}

	GLengine::Serialization::SceneAsset asset{};
	std::string autosaveScene{};
	for (const std::filesystem::directory_entry& entry :
		std::filesystem::directory_iterator(mConfig.autosaveDirectory))
	{
		if (entry.is_regular_file() && entry.path().extension() == ".meta")
		{
			AutosaveInfo candidate{};
			if (readMeta(entry.path().string(), candidate) && candidate.time == info.time && candidate.valid)
			{
				std::filesystem::path sceneCandidate = entry.path();
				sceneCandidate.replace_extension(".scene");
				autosaveScene = sceneCandidate.string();
			}
		}
	}
	if (autosaveScene.empty() || !GLengine::Serialization::SceneAsset::read(autosaveScene, asset, error))
	{
		if (error != nullptr && error->empty())
		{
			*error = "cannot read autosave scene";
		}
		return false;
	}

	GLengine::Serialization::SceneDocument candidate;
	// A corrupt source must not prevent recovery of a valid autosave.
	// Require Save As in that case so the original is available for inspection.
	if (info.sourcePath.empty() || !candidate.open(info.sourcePath))
	{
		if (!candidate.newDocument(info.name.empty() ? "Recovered" : info.name, error)) return false;
	}
	candidate.asset() = std::move(asset);
	if (!document.replace(std::move(candidate), error)) return false;
	// Recovered content is an unsaved edit on top of the source file: record a
	// synthetic history entry so the depth-based dirty check reports dirty.
	if (EditTransactionLog* transactions = document.transactions())
	{
		transactions->recordVec3(
			"Autosave Recovery", "Document", 0u, 0u, nullptr, "content",
			glm::vec3{ 0.0f }, glm::vec3{ 0.0f });
	}
	document.markDirty();
	return true;
}

bool GL_EDITOR::EditorAutosave::discardRecovery()
{
	std::error_code code{};
	if (!std::filesystem::is_directory(mConfig.autosaveDirectory, code))
	{
		return true;
	}

	for (const std::filesystem::directory_entry& entry :
		std::filesystem::directory_iterator(mConfig.autosaveDirectory, code))
	{
		if (code || !entry.is_regular_file())
		{
			continue;
		}
		const std::string extension = entry.path().extension().string();
		if (extension == ".scene" || extension == ".meta")
		{
			std::filesystem::remove(entry.path(), code);
		}
	}
	mAutosaveWritten = false;
	return true;
}

void GL_EDITOR::EditorAutosave::tick(
	EditorDocument& document,
	const EditTransactionLog& transactions,
	double nowSeconds,
	std::string* error
)
{
	if (document.previewActive()) return;
	const std::size_t depth = transactions.getDepth();
	if (!mHasLastDepth)
	{
		mLastDepth = depth;
		mHasLastDepth = true;
	}
	else if (depth > mLastDepth)
	{
		mEditsSinceAutosave += depth - mLastDepth;
		mLastDepth = depth;
	}
	else if (depth < mLastDepth)
	{
		mLastDepth = depth;
	}

	if (!mHasLastAutosaveTime)
	{
		mLastAutosaveTime = nowSeconds;
		mHasLastAutosaveTime = true;
	}

	if (!document.isDirty())
	{
		if (mAutosaveWritten)
		{
			clearTrackedAutosave();
			std::error_code code{};
			std::filesystem::remove(autosavePathFor(document), code);
			std::filesystem::remove(metaPathFor(document), code);
			mAutosaveWritten = false;
		}
		return;
	}

	const bool editTriggered = mEditsSinceAutosave >= mConfig.editsBeforeAutosave;
	const bool timeTriggered =
		(nowSeconds - mLastAutosaveTime) >= mConfig.secondsBetweenAutosaves;
	if (editTriggered || timeTriggered)
	{
		writeAutosave(document, nowSeconds, error);
	}
}
