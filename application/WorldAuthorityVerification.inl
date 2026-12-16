// World-authority plan acceptance (--verify-world-authority).
//
// Plan: C:\Users\asus\Desktop\works\Render\world-authority\docs\06-verification.md (V01-V15).
// One mode carries every track; each track owns one file next to this one and
// prints its own stats line:
//   WAEditorVerification.inl      -> reportWAEditor       "World authority editor stats: ..."
//   WARenderVerification.inl      -> reportWARender       "World authority render stats: ..."
//   WADocumentVerification.inl    -> reportWADocument     "World authority document stats: ..."
//   WAIntegrationVerification.inl -> reportWAIntegration  "World authority integration stats: ..."
// This conductor only combines them: the aggregate line turns passed=yes only
// when every track reports passed=yes, and a failing track marks the run failed.
#include "WAEditorVerification.inl"
#include "WARenderVerification.inl"
#include "WADocumentVerification.inl"
#include "WAIntegrationVerification.inl"

namespace
{
	void reportWorldAuthority(GLframework::AppRuntimeContext& context)
	{
		const bool editorOk = reportWAEditor(context);
		const bool renderOk = reportWARender(context);
		const bool documentOk = reportWADocument(context);
		const bool integrationOk = reportWAIntegration(context);
		const bool passed = editorOk && renderOk && documentOk && integrationOk;
		reportLine("World authority stats: editor=" + yesNo(editorOk) + ", render=" + yesNo(renderOk)
			+ ", document=" + yesNo(documentOk) + ", integration=" + yesNo(integrationOk)
			+ ", passed=" + yesNo(passed));
		if (!passed) GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
	}
}
