#pragma once

#include <memory>

namespace GL_EDITOR
{
	class EditTransactionLog;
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
