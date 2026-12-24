#pragma once

#include <string>

// Multithreaded render phase 3 - M6 / T24 "write-fail" subcase: capture writer
// failure and capture-schedule policy verification (evidence key
// capture/T24).
//
// Dispatched by RuntimeApplicationEntry for
// --verify-frame-pipeline=ui --frame-ui-case=T24 before the engine starts: it
// needs no window and no GL context (pure CPU). The full T24 integration case
// (existing suites + manual experience) is not implemented by this module;
// only its write-fail subcase is executed early at M6 (see docs/03 M6 and
// docs/06 T24/write-fail). M8 re-runs the write-fail and capture-then-swap
// checks on the real ticket chain.
//
// Covered:
//   * write-fail-unwritable-target: invalid arguments, a parent path blocked
//     by a regular file and a target path that is an existing directory all
//     return a structured error token; the capture slot stays unwritten and
//     later frames never retake it.
//   * write-fail-interrupted-write: the target's byte range is locked by this
//     process while writePpm runs, so the write/flush fails with a structured
//     error token; the incomplete file is not a capture and no slot is set.
//   * write-fail-cancelled-target: a first-frame / last-frame target that is
//     selected but cancelled leaves its slot unwritten and is not retaken by
//     later frames; a cancelled capture does not extend the run.
//   * write-fail-capture-only-no-delivery: a frame that captures successfully
//     without a swap writes only the capture slot; delivery is not advanced by
//     capture success (M6 policy stand-in for the receipt's lastDelivered,
//     which arrives with the frame tickets in M7/M8).
//
// Evidence lines (stdout only):
//   FrameCaptureSubcheck id=T24 sub=<name> passed=yes|no observed=<token>
//   FrameCaptureStats case=T24 subchecks=.. passed=.. failed=..
//   FrameCheck id=T24 case=capture/T24 execution=single passed=yes|no
//
// Probe files are written under out/t24-write-fail/ relative to the current
// working directory (the driver's case directory). writePpm's own
// "Runtime verification capture (failed|written): ..." diagnostics are part
// of the expected stdout of this case and are accepted by tools/ui_evidence.psm1.

namespace GL_RUNTIME
{
	// subcase: "write-fail" is the only supported subcase at M6; runId is
	// passed through for diagnostics. Returns true only when all four
	// sub-assertions pass and the final FrameCheck line reports passed=yes.
	bool runFrameCaptureVerification(const std::string& subcase, const std::string& runId);
}
