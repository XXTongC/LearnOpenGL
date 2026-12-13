#pragma once

#include <cstddef>
#include <string>

#include "EditorDocument.h"

namespace GL_EDITOR
{
	// P3-3: crash protection for the editor document. Every N recorded edits or
	// T seconds the current document is written to config/autosave/<docId>.scene
	// (with a sidecar .meta marking it as an autosave); a normal save clears it.
	// A session marker distinguishes a clean shutdown from a crash so the next
	// start can offer recovery of an autosave that is newer than the marker.
	struct EditorAutosaveConfig
	{
		std::size_t editsBeforeAutosave{ 5 };
		double secondsBetweenAutosaves{ 30.0 };
		std::string autosaveDirectory{ "config/autosave" };
		std::string sessionMarkerPath{ "config/editor_session.local.ini" };
	};

	class EditorAutosave
	{
	public:
		EditorAutosave() = default;
		explicit EditorAutosave(EditorAutosaveConfig config);

		const EditorAutosaveConfig& config() const { return mConfig; }
		void setConfig(const EditorAutosaveConfig& config) { mConfig = config; }

		static double currentTimeSeconds();

		// Session marker: dirty at editor start, clean at a normal exit.
		bool markSessionDirty(double nowSeconds = currentTimeSeconds(), std::string* error = nullptr);
		bool markCleanShutdown(double nowSeconds = currentTimeSeconds(), std::string* error = nullptr);
		bool previousSessionWasUnclean() const;
		void beginSession(double nowSeconds = currentTimeSeconds(), std::string* error = nullptr);

		// Autosave files.
		std::string autosavePathFor(const EditorDocument& document) const;
		bool writeAutosave(
			EditorDocument& document,
			double nowSeconds = currentTimeSeconds(),
			std::string* error = nullptr
		);
		bool hasAutosave(const EditorDocument& document) const;
		bool clearAutosave(const EditorDocument& document);

		// Crash recovery: an autosave newer than the session marker is offered.
		bool offersRecovery() const;
		bool recover(EditorDocument& document, std::string* error = nullptr);
		bool discardRecovery();

		// Called every editor frame: accumulates edit depth changes and triggers
		// an autosave after N edits or T seconds; a clean document drops its
		// autosave (the normal save path).
		void tick(
			EditorDocument& document,
			const EditTransactionLog& transactions,
			double nowSeconds = currentTimeSeconds(),
			std::string* error = nullptr
		);

		std::size_t editsSinceAutosave() const { return mEditsSinceAutosave; }
		bool autosaveWrittenThisSession() const { return mAutosaveWritten; }

	private:
		struct AutosaveInfo
		{
			bool valid{ false };
			double time{ 0.0 };
			std::string sourcePath{};
			std::string name{};
		};

		std::string documentId(const EditorDocument& document) const;
		std::string metaPathFor(const EditorDocument& document) const;
		bool writeMeta(const std::string& metaPath, const AutosaveInfo& info, std::string* error) const;
		bool readMeta(const std::string& metaPath, AutosaveInfo& info) const;
		bool readNewestAutosave(AutosaveInfo& info) const;
		double readSessionMarkerTime(bool* clean) const;
		void clearTrackedAutosave();

		EditorAutosaveConfig mConfig{};
		std::size_t mEditsSinceAutosave{ 0 };
		std::size_t mLastDepth{ 0 };
		bool mHasLastDepth{ false };
		bool mHasLastAutosaveTime{ false };
		double mLastAutosaveTime{ 0.0 };
		bool mAutosaveWritten{ false };
		// Recovery is decided once, when the session starts: beginSession() marks
		// the session dirty (clean=0) itself, so querying the marker again later
		// would always claim "unclean" and pop the recovery prompt mid-session
		// after the first autosave of the current session (ISS-E29).
		bool mSessionStarted{ false };
		bool mRecoveryAvailableAtStart{ false };
		std::string mTrackedScenePath{};
		std::string mTrackedMetaPath{};
	};
}
