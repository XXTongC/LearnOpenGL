#pragma once

#include <string>

// M8 / T17: runtime/lifecycle verification for RuntimeFrameExecution.
//
// The driver (RuntimeApplicationEntry) calls this before any GL or engine
// startup, passing the run's execution mode ("single" or "threaded"). The
// module owns hidden GLFW windows and drives the real RuntimeFrameExecution
// (consumer inline on the GT in Single, dedicated RT in Threaded) through seven
// lifecycle sub-assertions, printing machine-readable evidence consumed by
// tools/runtime_evidence.psm1:
//
//   FrameRuntimeSubcheck id=T17 sub=<name> passed=yes|no observed=<token>
//   FrameRuntimeStats case=T17 subchecks=7 passed=7 failed=0 iterations=20
//       execution=<single|threaded>
//   FrameCheck id=T17 case=runtime/lifecycle execution=<single|threaded>
//       passed=yes|no
//
// Sub-assertions (fixed names, fixed order; the first six iterate 20 times):
//   unbound                  window == nullptr is refused ("window-not-bound"),
//                            no GL call, no owner/gate change, no RT thread
//   device-start-failure     failDeviceStart: RT/GT init fails before GL and
//                            the release chain is recorded in the facts
//   content-prepare-failure  failPrepareContent: context/owner/GLAD init ran,
//                            reverse-order release chain in the facts
//   empty-queue-close        start -> ready -> immediate shutdown: ordering
//                            serials, gate/context/owner facts, no receipts
//   full-queue-close         full control channel + both frame slots full at
//                            shutdown: every accepted ticket gets a terminal
//                            receipt (Swapped/Cancelled/Failed)
//   execution-failure        consumer throws at frame 2: Failed receipt,
//                            queued frame cancelled (Threaded), fatal detail
//   shutdown-handshake       early stop, shutdown before start, same-window
//                            restart, retained packet blocks released before
//                            join, closed exchange rejects new work
//
// Returns true only when every sub-assertion passed and the final FrameCheck
// passed=yes line was emitted.
namespace GL_RUNTIME
{
	bool runFrameRuntimeLifecycleVerification(const std::string& runId, const std::string& execution = "single");
}
