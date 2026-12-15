#include "RuntimeEditorLifecycleState.h"
#include "../tools/editor/EditorInputRouter.h"

#include <algorithm>
#include <string>
#include <utility>

#include "../tools/editor/EditCommand.h"
#include "../tools/editor/EditGesture.h"
#include "../tools/editor/EditorSelectionState.h"
#include "../tools/editor/EditorAutosave.h"
#include "../tools/editor/EditorDocument.h"
#include "../tools/editor/EditorFileMenu.h"
#include "../tools/editor/EditorGizmo.h"
#include "../tools/editor/EditorUiModuleComposition.h"
#include "../tools/editor/EditorUiModulePolicyDiagnostics.h"
#include "../tools/editor/EditorUiModuleProfile.h"
#include "../tools/editor/EditorUiModuleRegistry.h"

namespace GL_RUNTIME
{
	namespace
	{
		bool isSameEditorUiModulePolicy(
			const GL_EDITOR::EditorUiModuleCompositionPolicy& lhs,
			const GL_EDITOR::EditorUiModuleCompositionPolicy& rhs
		)
		{
			return lhs.includeCoreEditorUi == rhs.includeCoreEditorUi
				&& lhs.includeSampleEditorUi == rhs.includeSampleEditorUi;
		}

		GL_EDITOR::EditorUiModuleRegistries buildEditorUiModuleRegistries(
			const GL_EDITOR::EditorUiModuleCompositionPolicy& policy
		)
		{
			return GL_EDITOR::buildEditorUiModuleRegistries(GL_EDITOR::buildEditorUiModuleList(policy));
		}

		GL_EDITOR::EditorUiModulePolicySnapshot makeEditorUiModulePolicySnapshot(
			const GL_EDITOR::EditorUiModuleCompositionPolicy& policy
		)
		{
			GL_EDITOR::EditorUiModulePolicySnapshot snapshot{};
			snapshot.includeCoreEditorUi = policy.includeCoreEditorUi;
			snapshot.includeSampleEditorUi = policy.includeSampleEditorUi;
			return snapshot;
		}

		GL_EDITOR::EditorUiModulePolicyDiagnostics makeEditorUiModulePolicyDiagnostics(
			const GL_EDITOR::EditorUiModuleCompositionPolicy& activePolicy
		)
		{
			GL_EDITOR::EditorUiModulePolicyDiagnostics diagnostics{};
			diagnostics.activePolicy = makeEditorUiModulePolicySnapshot(activePolicy);
			diagnostics.pendingPolicy = diagnostics.activePolicy;
			diagnostics.lastAppliedPolicy = diagnostics.activePolicy;
			diagnostics.hasLastAppliedPolicy = true;
			diagnostics.registryBuildCount = 1;
			return diagnostics;
		}

		GL_EDITOR::EditorUiModuleCompositionPolicy makeEditorUiModulePolicy(
			const GL_EDITOR::EditorUiModuleProfile& profile
		)
		{
			GL_EDITOR::EditorUiModuleCompositionPolicy policy{};
			policy.includeCoreEditorUi = profile.enableCoreEditorUiModule;
			policy.includeSampleEditorUi = profile.enableSampleEditorUiModule;
			return policy;
		}
	}

	struct RuntimeEditorLifecycleState::Impl
	{
		GL_EDITOR::SelectionContext selection{};
		GL_EDITOR::EditTransactionLog editTransactions{};
		GL_EDITOR::EditCommandStack editCommands{};
		GL_EDITOR::EditorGizmoController editorGizmo{ editCommands };
		GL_EDITOR::EditGesture cameraGesture{ editCommands };
		GL_EDITOR::EditorDocument editorDocument{ &editTransactions, &editCommands };
		GL_EDITOR::EditorInputRouter editorInputRouter{};
		GL_EDITOR::EditorRecentFiles editorRecentFiles{};
		GL_EDITOR::EditorAutosave editorAutosave{};
		std::string editStatus{};
		bool editorSessionActive{ false };
		void* closeWindow{ nullptr };
		bool closeRequested{ false };
		GL_EDITOR::EditorUiModuleCompositionPolicy editorUiModulePolicy{ GL_EDITOR::defaultEditorUiModuleCompositionPolicy() };
		GL_EDITOR::EditorUiModuleRegistries editorUiModules{ buildEditorUiModuleRegistries(editorUiModulePolicy) };
		bool hasPendingEditorUiModulePolicy{ false };
		GL_EDITOR::EditorUiModuleCompositionPolicy pendingEditorUiModulePolicy{};
		GL_EDITOR::EditorUiModulePolicyDiagnostics editorUiModuleDiagnostics{
			makeEditorUiModulePolicyDiagnostics(editorUiModulePolicy)
		};
	};

	RuntimeEditorLifecycleState::RuntimeEditorLifecycleState()
		: mImpl(std::make_unique<Impl>())
	{
		// Construct the recent list with its real on-disk profile path at
		// startup; successful save/open actions persist it atomically.
		mImpl->editorRecentFiles.setPath(GL_EDITOR::EditorRecentFiles::defaultPath());
		mImpl->editorRecentFiles.load();
	}

	RuntimeEditorLifecycleState::~RuntimeEditorLifecycleState()
	{
		if (mImpl != nullptr && mImpl->editorSessionActive)
		{
			mImpl->editorAutosave.markCleanShutdown();
			mImpl->editorSessionActive = false;
		}
	}

	GL_EDITOR::SelectionContext& RuntimeEditorLifecycleState::selection()
	{
		return mImpl->selection;
	}

	const GL_EDITOR::SelectionContext& RuntimeEditorLifecycleState::selection() const
	{
		return mImpl->selection;
	}

	GL_EDITOR::EditTransactionLog& RuntimeEditorLifecycleState::editTransactions()
	{
		return mImpl->editTransactions;
	}

	const GL_EDITOR::EditTransactionLog& RuntimeEditorLifecycleState::editTransactions() const
	{
		return mImpl->editTransactions;
	}

	GL_EDITOR::EditCommandStack& RuntimeEditorLifecycleState::editCommands()
	{
		return mImpl->editCommands;
	}

	const GL_EDITOR::EditCommandStack& RuntimeEditorLifecycleState::editCommands() const
	{
		return mImpl->editCommands;
	}

	GL_EDITOR::EditGesture& RuntimeEditorLifecycleState::cameraGesture()
	{
		return mImpl->cameraGesture;
	}

	GL_EDITOR::EditorGizmoController& RuntimeEditorLifecycleState::editorGizmo()
	{
		return mImpl->editorGizmo;
	}

	const GL_EDITOR::EditorGizmoController& RuntimeEditorLifecycleState::editorGizmo() const
	{
		return mImpl->editorGizmo;
	}

	GL_EDITOR::EditorInputRouter& RuntimeEditorLifecycleState::editorInputRouter()
	{
		return mImpl->editorInputRouter;
	}

	const GL_EDITOR::EditorInputRouter& RuntimeEditorLifecycleState::editorInputRouter() const
	{
		return mImpl->editorInputRouter;
	}

	void RuntimeEditorLifecycleState::markCommandEditDirty()
	{
		// Only the document identity is minted here; the camera path itself does
		// not append a transaction record any more.
		mImpl->editorDocument.markDirty();
	}

	void RuntimeEditorLifecycleState::reconcileDirtyAfterCommandStackChange()
	{
		GL_EDITOR::EditorDocument& document = mImpl->editorDocument;
		GL_EDITOR::EditTransactionLog& transactions = mImpl->editTransactions;
		// Batch records describe commands already replayed by the command stack.
		// Only independent edits in the legacy log can keep a saved command state dirty.
		const bool commandsClean = !mImpl->editCommands.isDirty();
		const auto& records = transactions.getRecords();
		const bool noPendingRecords = records.size() >= document.savedDepth()
			&& std::all_of(records.begin() + document.savedDepth(), records.end(), [](const auto& record)
			{
				return record.kind == GL_EDITOR::EditTransactionRecordKind::Batch;
			});
		if (commandsClean && noPendingRecords)
		{
			if (transactions.isDirty())
			{
				transactions.markSaved();
			}
		}
		else if (!transactions.isDirty())
		{
			transactions.markDirty();
		}
	}

	void RuntimeEditorLifecycleState::setEditStatus(std::string status)
	{
		mImpl->editStatus = std::move(status);
	}

	const std::string& RuntimeEditorLifecycleState::editStatus() const
	{
		return mImpl->editStatus;
	}

	GL_EDITOR::EditorDocument& RuntimeEditorLifecycleState::editorDocument()
	{
		return mImpl->editorDocument;
	}

	const GL_EDITOR::EditorDocument& RuntimeEditorLifecycleState::editorDocument() const
	{
		return mImpl->editorDocument;
	}

	GL_EDITOR::EditorRecentFiles& RuntimeEditorLifecycleState::editorRecentFiles()
	{
		return mImpl->editorRecentFiles;
	}

	const GL_EDITOR::EditorRecentFiles& RuntimeEditorLifecycleState::editorRecentFiles() const
	{
		return mImpl->editorRecentFiles;
	}

	GL_EDITOR::EditorAutosave& RuntimeEditorLifecycleState::editorAutosave()
	{
		return mImpl->editorAutosave;
	}

	const GL_EDITOR::EditorAutosave& RuntimeEditorLifecycleState::editorAutosave() const
	{
		return mImpl->editorAutosave;
	}

	void RuntimeEditorLifecycleState::markEditorSessionActive()
	{
		mImpl->editorSessionActive = true;
		mImpl->editorAutosave.beginSession();
	}

	void RuntimeEditorLifecycleState::attachCloseWindow(void* window)
	{
		mImpl->closeWindow = window;
	}

	void* RuntimeEditorLifecycleState::closeWindow() const
	{
		return mImpl->closeWindow;
	}

	void RuntimeEditorLifecycleState::setCloseRequested(bool requested)
	{
		mImpl->closeRequested = requested;
	}

	bool RuntimeEditorLifecycleState::consumeCloseRequest()
	{
		const bool requested = mImpl->closeRequested;
		mImpl->closeRequested = false;
		return requested;
	}

	bool RuntimeEditorLifecycleState::configureEditorUiModules(
		const GL_EDITOR::EditorUiModuleCompositionPolicy& policy
	)
	{
		if (isSameEditorUiModulePolicy(mImpl->editorUiModulePolicy, policy))
		{
			return false;
		}

		mImpl->editorUiModulePolicy = policy;
		mImpl->editorUiModules = buildEditorUiModuleRegistries(policy);
		mImpl->editorUiModuleDiagnostics.activePolicy = makeEditorUiModulePolicySnapshot(policy);
		mImpl->editorUiModuleDiagnostics.lastAppliedPolicy = mImpl->editorUiModuleDiagnostics.activePolicy;
		mImpl->editorUiModuleDiagnostics.hasLastAppliedPolicy = true;
		++mImpl->editorUiModuleDiagnostics.registryBuildCount;
		return true;
	}

	bool RuntimeEditorLifecycleState::requestEditorUiModuleReconfiguration(
		const GL_EDITOR::EditorUiModuleProfile& profile
	)
	{
		const auto policy = makeEditorUiModulePolicy(profile);
		mImpl->pendingEditorUiModulePolicy = policy;
		mImpl->hasPendingEditorUiModulePolicy = true;
		mImpl->editorUiModuleDiagnostics.pendingPolicy = makeEditorUiModulePolicySnapshot(policy);
		mImpl->editorUiModuleDiagnostics.hasPendingPolicy = true;
		++mImpl->editorUiModuleDiagnostics.reapplyRequestCount;
		return !isSameEditorUiModulePolicy(mImpl->editorUiModulePolicy, policy);
	}

	bool RuntimeEditorLifecycleState::applyPendingEditorUiModuleReconfiguration()
	{
		if (!mImpl->hasPendingEditorUiModulePolicy)
		{
			return false;
		}

		const auto policy = mImpl->pendingEditorUiModulePolicy;
		mImpl->hasPendingEditorUiModulePolicy = false;
		mImpl->editorUiModuleDiagnostics.hasPendingPolicy = false;
		++mImpl->editorUiModuleDiagnostics.reapplyApplyCount;
		const bool rebuilt = configureEditorUiModules(policy);
		mImpl->editorUiModuleDiagnostics.lastAppliedPolicy = makeEditorUiModulePolicySnapshot(policy);
		mImpl->editorUiModuleDiagnostics.hasLastAppliedPolicy = true;
		mImpl->editorUiModuleDiagnostics.lastApplyRebuiltRegistries = rebuilt;
		return rebuilt;
	}

	const GL_EDITOR::EditorUiModuleRegistries& RuntimeEditorLifecycleState::editorUiModules() const
	{
		return mImpl->editorUiModules;
	}

	const GL_EDITOR::EditorUiModulePolicyDiagnostics& RuntimeEditorLifecycleState::editorUiModulePolicyDiagnostics() const
	{
		return mImpl->editorUiModuleDiagnostics;
	}
}
