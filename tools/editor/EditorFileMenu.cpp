#include "EditorFileMenu.h"

#include "EditorAutosave.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <utility>

#include "../../third_party/imgui/imgui.h"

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

	bool resolveUnsaved(
		GL_EDITOR::EditorDocument& document,
		GL_EDITOR::UnsavedDecision decision,
		GL_EDITOR::EditorFileActionResult& result
	)
	{
		if (!document.isDirty())
		{
			return true;
		}

		switch (decision)
		{
		case GL_EDITOR::UnsavedDecision::Cancel:
			result.cancelled = true;
			return false;
		case GL_EDITOR::UnsavedDecision::Discard:
			result.discardedChanges = true;
			return true;
		case GL_EDITOR::UnsavedDecision::SaveAndContinue:
			if (!document.hasPath())
			{
				result.error = "unsaved document has no path; use Save As first";
				return false;
			}
			if (!document.save(&result.error))
			{
				return false;
			}
			result.savedBeforeAction = true;
			return true;
		}

		return false;
	}
}

std::string GL_EDITOR::EditorRecentFiles::defaultPath()
{
	return "config/editor_recent.local.ini";
}

void GL_EDITOR::EditorRecentFiles::add(const std::string& path)
{
	if (path.empty())
	{
		return;
	}

	mEntries.erase(
		std::remove(mEntries.begin(), mEntries.end(), path),
		mEntries.end()
	);
	mEntries.insert(mEntries.begin(), path);
	if (mEntries.size() > kMaxEntries)
	{
		mEntries.resize(kMaxEntries);
	}
}

bool GL_EDITOR::EditorRecentFiles::loadFromFile(const std::string& path, std::string* error)
{
	std::ifstream input(path);
	if (!input.is_open())
	{
		if (error != nullptr)
		{
			*error = "cannot open recent file list: " + path;
		}
		return false;
	}

	std::vector<std::pair<int, std::string>> indexed{};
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
		if (key.rfind("recent.", 0) != 0 || value.empty())
		{
			continue;
		}

		try
		{
			indexed.emplace_back(std::stoi(key.substr(7)), value);
		}
		catch (...)
		{
			continue;
		}
	}

	std::sort(indexed.begin(), indexed.end(), [](const auto& lhs, const auto& rhs)
	{
		return lhs.first < rhs.first;
	});

	mEntries.clear();
	for (const auto& entry : indexed)
	{
		if (mEntries.size() >= kMaxEntries)
		{
			break;
		}
		mEntries.push_back(entry.second);
	}
	return true;
}

bool GL_EDITOR::EditorRecentFiles::saveToFile(const std::string& path, std::string* error) const
{
	std::ofstream output(path, std::ios::binary | std::ios::trunc);
	if (!output.is_open())
	{
		if (error != nullptr)
		{
			*error = "cannot write recent file list: " + path;
		}
		return false;
	}

	output << "# Local editor recent scene paths\n";
	output << "recent.count=" << mEntries.size() << "\n";
	for (std::size_t index = 0; index < mEntries.size(); ++index)
	{
		output << "recent." << index << '=' << mEntries[index] << "\n";
	}
	if (!output.good())
	{
		if (error != nullptr)
		{
			*error = "cannot write recent file list: " + path;
		}
		return false;
	}
	return true;
}

GL_EDITOR::EditorFileActionResult GL_EDITOR::performNewDocument(
	EditorDocument& document,
	const std::string& name,
	UnsavedDecision decision,
	EditorRecentFiles* recents
)
{
	EditorFileActionResult result{};
	if (!resolveUnsaved(document, decision, result))
	{
		return result;
	}

	if (!document.newDocument(name, &result.error))
	{
		if (result.error.empty())
		{
			result.error = "new document failed";
		}
		return result;
	}

	(void)recents;
	result.ok = true;
	return result;
}

GL_EDITOR::EditorFileActionResult GL_EDITOR::performOpenDocument(
	EditorDocument& document,
	const std::string& path,
	UnsavedDecision decision,
	EditorRecentFiles* recents
)
{
	EditorFileActionResult result{};
	if (!resolveUnsaved(document, decision, result))
	{
		return result;
	}

	if (!document.open(path, &result.error))
	{
		if (result.error.empty())
		{
			result.error = "open document failed: " + path;
		}
		return result;
	}

	if (recents != nullptr)
	{
		recents->add(document.path());
	}

	result.ok = true;
	return result;
}

GL_EDITOR::EditorFileActionResult GL_EDITOR::performSave(
	EditorDocument& document,
	EditorRecentFiles* recents
)
{
	EditorFileActionResult result{};
	if (!document.hasPath())
	{
		result.error = "document has no path; use Save As";
		return result;
	}

	if (!document.save(&result.error))
	{
		if (result.error.empty())
		{
			result.error = "save failed";
		}
		return result;
	}

	if (recents != nullptr)
	{
		recents->add(document.path());
	}
	result.ok = true;
	return result;
}

GL_EDITOR::EditorFileActionResult GL_EDITOR::performSaveAs(
	EditorDocument& document,
	const std::string& path,
	EditorRecentFiles* recents
)
{
	EditorFileActionResult result{};
	if (path.empty())
	{
		result.error = "save path is empty";
		return result;
	}

	if (!document.save(path, &result.error))
	{
		if (result.error.empty())
		{
			result.error = "save as failed: " + path;
		}
		return result;
	}

	if (recents != nullptr)
	{
		recents->add(document.path());
	}
	result.ok = true;
	return result;
}

std::string GL_EDITOR::displayName(const EditorDocument& document)
{
	const std::string& name = document.sceneAsset().name;
	std::string result = name.empty() ? std::string("Untitled") : name;
	if (document.isDirty())
	{
		result += '*';
	}
	return result;
}

namespace
{
	struct FileMenuUiState
	{
		int pendingKind{ 0 }; // 1 = new, 2 = open
		int pendingPopup{ 0 }; // 1 = open scene, 2 = save as, 3 = unsaved changes
		std::string pendingName{};
		std::string pendingPath{};
		char newName[256]{ "Untitled" };
		char openPath[512]{ "" };
		char saveAsPath[512]{ "" };
		std::string status{};
		bool recoveryHandled{ false };
	};

	FileMenuUiState& fileMenuUiState()
	{
		static FileMenuUiState state{};
		return state;
	}

	void applyPendingAction(
		GL_EDITOR::EditorDocument& document,
		GL_EDITOR::EditorRecentFiles& recents,
		FileMenuUiState& state,
		GL_EDITOR::UnsavedDecision decision,
		const std::function<void(GL_EDITOR::EditorDocument&)>& beforeSave,
		const std::function<void(GL_EDITOR::EditorDocument&)>& afterOpen
	)
	{
		GL_EDITOR::EditorFileActionResult result{};
		if (decision == GL_EDITOR::UnsavedDecision::SaveAndContinue && beforeSave)
		{
			beforeSave(document);
		}
		if (state.pendingKind == 1)
		{
			result = GL_EDITOR::performNewDocument(
				document,
				state.pendingName,
				decision,
				&recents
			);
		}
		else
		{
			result = GL_EDITOR::performOpenDocument(
				document,
				state.pendingPath,
				decision,
				&recents
			);
		}

		if (result.cancelled)
		{
			state.status = "Cancelled";
		}
		else
		{
			state.status = result.ok ? "Done" : result.error;
			if (result.ok && afterOpen)
			{
				afterOpen(document);
			}
		}
	}

	void requestNewDocument(
		GL_EDITOR::EditorDocument& document,
		GL_EDITOR::EditorRecentFiles& recents,
		FileMenuUiState& state,
		const std::string& name,
		const std::function<void(GL_EDITOR::EditorDocument&)>& beforeSave,
		const std::function<void(GL_EDITOR::EditorDocument&)>& afterOpen
	)
	{
		state.pendingKind = 1;
		state.pendingName = name;
		state.pendingPath.clear();
		if (document.isDirty())
		{
			state.pendingPopup = 3;
			return;
		}
		applyPendingAction(
			document,
			recents,
			state,
			GL_EDITOR::UnsavedDecision::Discard,
			beforeSave,
			afterOpen
		);
	}

	void requestOpenDocument(
		GL_EDITOR::EditorDocument& document,
		GL_EDITOR::EditorRecentFiles& recents,
		FileMenuUiState& state,
		const std::string& path,
		const std::function<void(GL_EDITOR::EditorDocument&)>& beforeSave,
		const std::function<void(GL_EDITOR::EditorDocument&)>& afterOpen
	)
	{
		state.pendingKind = 2;
		state.pendingPath = path;
		state.pendingName.clear();
		if (document.isDirty())
		{
			state.pendingPopup = 3;
			return;
		}
		applyPendingAction(
			document,
			recents,
			state,
			GL_EDITOR::UnsavedDecision::Discard,
			beforeSave,
			afterOpen
		);
	}
}

void GL_EDITOR::drawEditorFileMenu(
	EditorDocument& document,
	EditorRecentFiles& recents,
	EditorAutosave* autosave,
	const std::function<void(EditorDocument&)>& beforeSave,
	const std::function<void(EditorDocument&)>& afterOpen,
	const std::function<bool()>& consumeCloseRequest,
	const std::function<void()>& requestWindowClose
)
{
	FileMenuUiState& state = fileMenuUiState();

	if (autosave != nullptr)
	{
		autosave->tick(document, *document.transactions(), ImGui::GetTime());
	}

	// P3 close flow: the window close callback only latches a request; the
	// decision is made here where the document state is available.
	if (consumeCloseRequest && consumeCloseRequest())
	{
		if (document.isDirty())
		{
			state.pendingKind = 3; // close
			state.pendingPopup = 3;
		}
		else if (requestWindowClose)
		{
			requestWindowClose();
		}
	}

	if (ImGui::BeginMainMenuBar())
	{
		if (ImGui::BeginMenu("File"))
		{
			if (ImGui::MenuItem("New"))
			{
				requestNewDocument(document, recents, state, "Untitled", beforeSave, afterOpen);
			}
			if (ImGui::MenuItem("Open..."))
			{
				std::snprintf(
					state.openPath,
					sizeof(state.openPath),
					"%s",
					document.hasPath() ? document.path().c_str() : "out/scene_asset_build.scene"
				);
				state.pendingPopup = 1;
			}
			if (ImGui::MenuItem("Save", nullptr, false, document.hasPath()))
			{
				if (beforeSave)
				{
					beforeSave(document);
				}
				const GL_EDITOR::EditorFileActionResult result = performSave(document, &recents);
				state.status = result.ok ? "Saved" : result.error;
			}
			if (ImGui::MenuItem("Save As..."))
			{
				std::snprintf(
					state.saveAsPath,
					sizeof(state.saveAsPath),
					"%s",
					document.hasPath() ? document.path().c_str() : "out/untitled.scene"
				);
				state.pendingPopup = 2;
			}
			if (ImGui::BeginMenu("Recent"))
			{
				if (recents.entries().empty())
				{
					ImGui::TextUnformatted("(empty)");
				}
				for (const std::string& entry : recents.entries())
				{
					if (ImGui::MenuItem(entry.c_str()))
					{
						requestOpenDocument(document, recents, state, entry, beforeSave, afterOpen);
					}
				}
				ImGui::EndMenu();
			}
			ImGui::EndMenu();
		}

		ImGui::Text("  %s", displayName(document).c_str());
		if (!state.status.empty())
		{
			ImGui::SameLine();
			ImGui::TextDisabled("  %s", state.status.c_str());
		}
		ImGui::EndMainMenuBar();
	}

	// OpenPopup records the ID against the current window. Calling it from inside
	// the File menu would bind the popup to the menu window and make the modal
	// below unreachable, so menu actions only latch a request and the popup is
	// opened here, outside the menu, at the same level as BeginPopupModal.
	if (state.pendingPopup == 1)
	{
		state.pendingPopup = 0;
		ImGui::OpenPopup("Open Scene##editor_file_menu");
	}
	else if (state.pendingPopup == 2)
	{
		state.pendingPopup = 0;
		ImGui::OpenPopup("Save Scene As##editor_file_menu");
	}
	else if (state.pendingPopup == 3)
	{
		state.pendingPopup = 0;
		ImGui::OpenPopup("Unsaved Changes##editor_file_menu");
	}

	if (ImGui::BeginPopupModal(
		"Open Scene##editor_file_menu",
		nullptr,
		ImGuiWindowFlags_AlwaysAutoResize
	))
	{
		ImGui::InputText("Path", state.openPath, sizeof(state.openPath));
		if (ImGui::Button("Open"))
		{
			const std::string path = state.openPath;
			ImGui::CloseCurrentPopup();
			requestOpenDocument(document, recents, state, path, beforeSave, afterOpen);
		}
		ImGui::SameLine();
		if (ImGui::Button("Cancel"))
		{
			ImGui::CloseCurrentPopup();
		}
		ImGui::EndPopup();
	}

	if (ImGui::BeginPopupModal(
		"Save Scene As##editor_file_menu",
		nullptr,
		ImGuiWindowFlags_AlwaysAutoResize
	))
	{
		ImGui::InputText("Path", state.saveAsPath, sizeof(state.saveAsPath));
		if (ImGui::Button("Save"))
		{
			if (beforeSave)
			{
				beforeSave(document);
			}
			const GL_EDITOR::EditorFileActionResult result = performSaveAs(
				document,
				state.saveAsPath,
				&recents
			);
			state.status = result.ok ? "Saved" : result.error;
			ImGui::CloseCurrentPopup();
		}
		ImGui::SameLine();
		if (ImGui::Button("Cancel"))
		{
			ImGui::CloseCurrentPopup();
		}
		ImGui::EndPopup();
	}

	const auto resolveUnsavedAction = [&](UnsavedDecision decision)
	{
		if (state.pendingKind != 3)
		{
			applyPendingAction(document, recents, state, decision, beforeSave, afterOpen);
			return;
		}

		// Close-window request: only a successful save (or an explicit discard)
		// lets the window close; Cancel keeps the editor open and the document
		// untouched.
		if (decision == UnsavedDecision::Cancel)
		{
			state.status = "Cancelled";
			return;
		}
		if (decision == UnsavedDecision::SaveAndContinue)
		{
			if (beforeSave)
			{
				beforeSave(document);
			}
			const GL_EDITOR::EditorFileActionResult result = performSave(document, &recents);
			state.status = result.ok ? "Saved" : result.error;
			if (!result.ok)
			{
				return;
			}
		}
		if (requestWindowClose)
		{
			requestWindowClose();
		}
	};

	if (ImGui::BeginPopupModal(
		"Unsaved Changes##editor_file_menu",
		nullptr,
		ImGuiWindowFlags_AlwaysAutoResize
	))
	{
		ImGui::TextUnformatted("The current scene has unsaved changes.");
		if (ImGui::Button("Save and Continue"))
		{
			resolveUnsavedAction(UnsavedDecision::SaveAndContinue);
			ImGui::CloseCurrentPopup();
		}
		ImGui::SameLine();
		if (ImGui::Button("Discard"))
		{
			resolveUnsavedAction(UnsavedDecision::Discard);
			ImGui::CloseCurrentPopup();
		}
		ImGui::SameLine();
		if (ImGui::Button("Cancel"))
		{
			resolveUnsavedAction(UnsavedDecision::Cancel);
			ImGui::CloseCurrentPopup();
		}
		ImGui::EndPopup();
	}

	if (autosave != nullptr && !state.recoveryHandled && autosave->offersRecovery())
	{
		state.recoveryHandled = true;
		ImGui::OpenPopup("Recover Autosave##editor_autosave");
	}
	if (ImGui::BeginPopupModal(
		"Recover Autosave##editor_autosave",
		nullptr,
		ImGuiWindowFlags_AlwaysAutoResize
	))
	{
		ImGui::TextUnformatted("A newer autosave from an unfinished session was found.");
		ImGui::TextUnformatted("Recover its unsaved content?");
		if (ImGui::Button("Yes"))
		{
			if (autosave != nullptr)
			{
				autosave->recover(document);
			}
			if (afterOpen)
			{
				afterOpen(document);
			}
			state.status = "Autosave recovered";
			ImGui::CloseCurrentPopup();
			state.recoveryHandled = true;
		}
		ImGui::SameLine();
		if (ImGui::Button("No"))
		{
			if (autosave != nullptr)
			{
				autosave->discardRecovery();
			}
			ImGui::CloseCurrentPopup();
			state.recoveryHandled = true;
		}
		ImGui::EndPopup();
	}
}
