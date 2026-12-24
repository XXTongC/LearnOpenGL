#pragma once

#include <string>

// M9-C (T18): editor frozen picking verification.
//
// Pure-CPU verification harness for 09-editor-and-lifetime C (press-time pick
// snapshot, frozen candidates, whole-batch version recheck, same-id reuse,
// first-frame gate and Invalid/Stale never clearing the selection). The
// harness drives the real EditorInputRouter, EditorPicking frozen queries,
// RuntimeDisplayHistory record/pin/validate core and SelectionSetModel against
// a real FrameExchange (single and threaded execution), and emits the T18
// subcheck, stats and check lines consumed by tools/editor_evidence.psm1.
//
// T18 (`editor/pick`): press-pins-ticket, moving-hit, box-hit,
//   stale-projection, same-id-reuse, no-first-frame, miss-clears.
namespace GL_RUNTIME
{
	// Returns true only when every subcheck of the case passed. Never throws;
	// all failures (including unexpected exceptions) are reported as a failed
	// subcheck plus a failed FrameCheck line. |execution| is "single" or
	// "threaded"; anything else runs single.
	bool runFrameEditorPickVerification(const std::string& runId, const std::string& execution);
}
