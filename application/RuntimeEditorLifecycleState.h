#pragma once

#include <memory>
#include <string>

namespace GL_EDITOR
{
	class EditCommandStack;
	class EditGesture;
	class EditTransactionLog;
	class EditorAutosave;
	class EditorDocument;
	class EditorGizmoController;
	class EditorInputRouter;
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

		// F1: the camera edit path records into the command stack (single undo
		// history, per-command dirty identity, retention limits). The transition-
		// period EditTransactionLog stays attached to EditorDocument for the
		// probes and the paths that still record there.
		GL_EDITOR::EditCommandStack& editCommands();
		const GL_EDITOR::EditCommandStack& editCommands() const;

		GL_EDITOR::EditGesture& cameraGesture();
		int lastCameraInputFrame{ -1 };

		// F5-G: the gizmo drag controller (one per editor session; its single
		// EditGesture pushes into the shared command stack like the camera path).
		GL_EDITOR::EditorGizmoController& editorGizmo();
		const GL_EDITOR::EditorGizmoController& editorGizmo() const;

		// F1 dirty bridge: the command stack owns undo for the camera path, while
		// EditorDocument still derives its clean/dirty identity from the
		// transition-period transaction log. These helpers keep the two in step
		// without writing camera undo records into the log.
		void markCommandEditDirty();
		void reconcileDirtyAfterCommandStackChange();

		// Status line text for the Edit menu/status strip (undo/redo results and
		// rejection reasons); empty when nothing has happened yet.
		void setEditStatus(std::string status);
		const std::string& editStatus() const;

		GL_EDITOR::EditorDocument& editorDocument();
		const GL_EDITOR::EditorDocument& editorDocument() const;

		// F5-3: input arbitration shared with the window callbacks (one router
		// per editor; the window layer only forwards platform events).
		GL_EDITOR::EditorInputRouter& editorInputRouter();
		const GL_EDITOR::EditorInputRouter& editorInputRouter() const;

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
