#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

#include "EditorDocument.h"

namespace GL_EDITOR
{
	class EditorAutosave;

	// P3-2: how a File menu action resolves an unsaved document. The GUI asks
	// the user through a modal popup; headless verification calls the same
	// action functions directly with each decision.
	enum class UnsavedDecision
	{
		SaveAndContinue,
		Discard,
		Cancel,
	};

	struct EditorFileActionResult
	{
		bool ok{ false };
		bool cancelled{ false };
		bool discardedChanges{ false };
		bool savedBeforeAction{ false };
		// A05: the save wrote the target file but could not verify it; the
		// error explains this and the target is blocked until verified.
		bool published{ false };
		bool writtenNotVerified{ false };
		std::string error{};
		// Recent-list persistence is best effort: the document action itself
		// succeeded even when the list cannot be written (read-only config
		// directory, locked file). The failure is reported here instead of
		// failing or rolling back the save.
		bool recentPersisted{ true };
		std::string recentError{};
	};

	// Persistent recent-scene list stored next to the other local editor
	// profiles (config/*.local.ini, "# ..." header, key=value lines). Entry
	// order and the 8-entry cap live in memory; load()/persist() move the list
	// to and from the configured disk path (atomic tmp+replace write).
	class EditorRecentFiles
	{
	public:
		static constexpr std::size_t kMaxEntries = 8;

		static std::string defaultPath();

		const std::string& path() const { return mPath; }
		void setPath(const std::string& path) { mPath = path; }

		void add(const std::string& path);
		void clear() { mEntries.clear(); }

		// Disk round trip against the configured path.
		bool load(std::string* error = nullptr);
		bool persist(std::string* error = nullptr) const;

		bool loadFromFile(const std::string& path, std::string* error = nullptr);
		bool saveToFile(const std::string& path, std::string* error = nullptr) const;

		const std::vector<std::string>& entries() const { return mEntries; }

	private:
		std::vector<std::string> mEntries{};
		std::string mPath{ defaultPath() };
	};

	// The action functions the File menu invokes. They keep the unsaved-changes
	// decision out of the UI so the same code path is verified headlessly.
	EditorFileActionResult performNewDocument(
		EditorDocument& document,
		const std::string& name,
		UnsavedDecision decision,
		EditorRecentFiles* recents = nullptr
	);
	EditorFileActionResult performOpenDocument(
		EditorDocument& document,
		const std::string& path,
		UnsavedDecision decision,
		EditorRecentFiles* recents = nullptr
	);
	EditorFileActionResult performSave(
		EditorDocument& document,
		EditorRecentFiles* recents = nullptr
	);
	EditorFileActionResult performSaveAs(
		EditorDocument& document,
		const std::string& path,
		EditorRecentFiles* recents = nullptr
	);

	// "Name*" while dirty; the File menu draws this next to its own title.
	std::string displayName(const EditorDocument& document);

	// Draws the main menu bar File menu; must be called inside an ImGui frame.
	// The optional autosave keeps crash protection alive while the menu is
	// active: it ticks each frame and offers recovery of a leftover autosave.
	// beforeSave runs right before a document is written (P3-4: sync the runtime
	// camera into the document so the saved camera section matches the running
	// view); afterOpen runs after New/Open/recovery replaced the document (P3-4:
	// rebuild the render scene and apply the document camera).
	void drawEditorFileMenu(
		EditorDocument& document,
		EditorRecentFiles& recents,
		EditorAutosave* autosave = nullptr,
		const std::function<void(EditorDocument&)>& beforeSave = {},
		const std::function<void(EditorDocument&)>& afterOpen = {},
		const std::function<bool()>& consumeCloseRequest = {},
		const std::function<void()>& requestWindowClose = {},
		// F1: extra menus/status drawn inside the same main menu bar right after
		// File (the bar window is reused; separate BeginMainMenuBar calls would
		// restart the cursor and overlap).
		const std::function<void()>& drawAdditionalMenus = {}
	);
}
