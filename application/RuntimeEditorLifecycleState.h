#pragma once

#include <memory>

namespace GL_EDITOR
{
	class EditTransactionLog;
	class EditorAutosave;
	class EditorDocument;
	class EditorRecentFiles;
	struct EditorUiModuleCompositionPolicy;
	struct EditorUiModulePolicyDiagnostics;
	struct EditorUiModuleProfile;
	struct EditorUiModuleRegistries;
	struct SelectionContext;
}

namespace GL_RUNTIME
{
	class RuntimeEditorLifecycleState
	{
	public:
		RuntimeEditorLifecycleState();
		~RuntimeEditorLifecycleState();

		RuntimeEditorLifecycleState(const RuntimeEditorLifecycleState&) = delete;
		RuntimeEditorLifecycleState& operator=(const RuntimeEditorLifecycleState&) = delete;

		GL_EDITOR::SelectionContext& selection();
		const GL_EDITOR::SelectionContext& selection() const;

		GL_EDITOR::EditTransactionLog& editTransactions();
		const GL_EDITOR::EditTransactionLog& editTransactions() const;

		GL_EDITOR::EditorDocument& editorDocument();
		const GL_EDITOR::EditorDocument& editorDocument() const;

		GL_EDITOR::EditorRecentFiles& editorRecentFiles();
		const GL_EDITOR::EditorRecentFiles& editorRecentFiles() const;

		GL_EDITOR::EditorAutosave& editorAutosave();
		const GL_EDITOR::EditorAutosave& editorAutosave() const;

		// P3-3: marks the editor session dirty at GUI start; the destructor
		// marks a clean shutdown so the next start can distinguish a crash.
		void markEditorSessionActive();

		// P3 close flow: a GLFW close request is latched here, then consumed by
		// the File menu UI which asks about unsaved changes before closing.
		void attachCloseWindow(void* window);
		void* closeWindow() const;
		void setCloseRequested(bool requested);
		bool consumeCloseRequest();

		bool configureEditorUiModules(const GL_EDITOR::EditorUiModuleCompositionPolicy& policy);
		bool requestEditorUiModuleReconfiguration(const GL_EDITOR::EditorUiModuleProfile& profile);
		bool applyPendingEditorUiModuleReconfiguration();
		const GL_EDITOR::EditorUiModuleRegistries& editorUiModules() const;
		const GL_EDITOR::EditorUiModulePolicyDiagnostics& editorUiModulePolicyDiagnostics() const;

	private:
		struct Impl;
		std::unique_ptr<Impl> mImpl{};
	};
}
