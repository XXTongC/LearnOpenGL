#pragma once

#include <string>

// M9-C (T19/T20): editor transaction and preview verification.
//
// Pure-CPU verification harness for 09-editor-and-lifetime D (prepare / swap /
// abort, version gate, preview token protocol) and 12-second-review P0-03
// (preview clock freeze, authoritative save/reopen, F5 reload under preview).
// The harness drives the real SceneHandoff core against a real FrameExchange
// (single and threaded execution) and emits the T19 / T20 subcheck, stats and
// check lines consumed by tools/editor_evidence.psm1.
//
// T19 (`editor/reload`): prepare-failure, edit-during-prepare, duplicate-submit,
//   late-old-receipt, post-commit-failure, post-swap, first-swap-gate.
// T20 (`editor/preview`): clock-freeze, param-change, apply, save-reopen,
//   undo-redo, f5-cancel, f5-confirm, switch-100.
namespace GL_RUNTIME
{
	// Returns true only when every subcheck of the case passed. Never throws;
	// all failures (including unexpected exceptions) are reported as a failed
	// subcheck plus a failed FrameCheck line. |execution| is "single" or
	// "threaded"; anything else runs single.
	bool runFrameEditorTransactionVerification(const std::string& caseId, const std::string& runId, const std::string& execution);
}
