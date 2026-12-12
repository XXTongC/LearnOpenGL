#include "engine/serialization/SceneDocument.h"

namespace GLengine
{
	namespace Serialization
	{
		namespace
		{
			std::string describeReadError(const std::string& error)
			{
				return error.empty() ? std::string("scene document could not be read") : error;
			}

			std::string describeWriteError(const std::string& error)
			{
				return error.empty() ? std::string("scene document could not be written") : error;
			}
		}

		bool SceneDocument::newDocument(const std::string& name, std::string* error)
		{
			mAsset = SceneAsset{};
			mAsset.schema = "engine.scene";
			mAsset.version = SceneAsset::kVersion;
			// The v2 writer stores an empty id as "0" and the reader keeps the
			// literal token, so a fresh document uses the canonical "0" to make
			// save/open reproducible.
			mAsset.id = "0";
			mAsset.name = name;
			mPath.clear();
			mDirty = false;
			mLastError.clear();
			if (error != nullptr)
			{
				error->clear();
			}
			return true;
		}

		bool SceneDocument::open(const std::string& path, std::string* error)
		{
			SceneAsset loaded{};
			std::string readError;
			if (!SceneAsset::read(path, loaded, &readError))
			{
				return fail("cannot open '" + path + "': " + describeReadError(readError), error);
			}

			mAsset = loaded;
			mPath = path;
			mDirty = false;
			mLastError.clear();
			if (error != nullptr)
			{
				error->clear();
			}
			return true;
		}

		bool SceneDocument::save(const std::string& path, std::string* error)
		{
			std::string writeError;
			if (!mAsset.write(path, &writeError))
			{
				return fail("cannot save '" + path + "': " + describeWriteError(writeError), error);
			}

			mPath = path;
			mDirty = false;
			mLastError.clear();
			if (error != nullptr)
			{
				error->clear();
			}
			return true;
		}

		bool SceneDocument::save(std::string* error)
		{
			if (!hasPath())
			{
				return fail("document has no path; use save(path) or open a document first", error);
			}
			return save(mPath, error);
		}

		bool SceneDocument::fail(const std::string& message, std::string* error)
		{
			mLastError = message;
			if (error != nullptr)
			{
				*error = message;
			}
			return false;
		}
	}
}
