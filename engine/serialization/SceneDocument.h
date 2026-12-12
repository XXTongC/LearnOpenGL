#pragma once

#include <string>

#include "engine/serialization/SceneAsset.h"

namespace GLengine
{
	namespace Serialization
	{
		// P3-0: editor document wrapper over one SceneAsset. It owns the document
		// state a future editor UI needs (current path + dirty flag) but stays
		// decoupled from the engine World and from any UI: loading a document does
		// not build actors and saving it does not read them back.
		class SceneDocument
		{
		public:
			SceneDocument() = default;

			// Starts a fresh document named name, drops the current path and clears
			// the dirty flag. The asset falls back to the SceneAsset defaults
			// (schema engine.scene, version 2).
			bool newDocument(const std::string& name, std::string* error = nullptr);

			// Reads a document from path. On success the document becomes the
			// current one, path is remembered and the dirty flag is cleared.
			bool open(const std::string& path, std::string* error = nullptr);

			// Writes the document to path (Save As). On success path becomes the
			// current path and the dirty flag is cleared.
			bool save(const std::string& path, std::string* error = nullptr);

			// Writes the document back to its current path. Fails with a diagnostic
			// when the document has no path yet (a freshly created document).
			bool save(std::string* error = nullptr);

			SceneAsset& asset() { return mAsset; }
			const SceneAsset& asset() const { return mAsset; }

			const std::string& path() const { return mPath; }
			bool hasPath() const { return !mPath.empty(); }

			void markDirty() { mDirty = true; }
			void clearDirty() { mDirty = false; }
			bool isDirty() const { return mDirty; }

			const std::string& lastError() const { return mLastError; }

		private:
			bool fail(const std::string& message, std::string* error);

			SceneAsset mAsset{};
			std::string mPath{};
			bool mDirty{ false };
			std::string mLastError{};
		};
	}
}
