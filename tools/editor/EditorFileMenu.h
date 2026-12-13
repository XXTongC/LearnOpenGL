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
		std::string error{};
	};

	// Persistent recent-scene list stored next to the other local editor
	// profiles (config/*.local.ini, "# ..." header, key=value lines).
	class EditorRecentFiles
	{
	public:
		static constexpr std::size_t kMaxEntries = 8;

		static std::string defaultPath();

		void add(const std::string& path);
		void clear() { mEntries.clear(); }

		bool loadFromFile(const std::string& path, std::string* error = nullptr);
		bool saveToFile(const std::string& path, std::string* error = nullptr) const;

		const std::vector<std::string>& entries() const { return mEntries; }

	private:
		std::vector<std::string> mEntries{};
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
		const std::function<void()>& requestWindowClose = {}
	);
}
