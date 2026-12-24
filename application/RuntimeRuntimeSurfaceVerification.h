#pragma once

#include <string>

// Multithreaded render phase 4 - M8 runtime surface / resize verification (T21).
//
// The driver calls this before the engine starts. The module creates and
// destroys its own hidden GLFW window with an OpenGL 4.6 core context and
// drives the real RuntimeFrameExecution: GT/RT device handshake, offscreen
// FBO target allocation, resize controls, state deltas, suspended-surface
// receipts, PPM capture and swap, in both execution modes. The frames and
// resize requests go through the real FrameExchange; nothing is mocked.
//
// Evidence printed on stdout (consumed by tools/runtime_evidence.psm1):
//
//   FrameRuntimeSubcheck id=T21 sub=<name> passed=yes|no observed=<token>
//     fixed order: resize-rounds, allocation-failure, lost-surface,
//                  capture-chain
//   FrameRuntimeStats case=T21 subchecks=4 passed=<n> failed=<n> ...
//   FrameCheck id=T21 case=runtime/resize execution=single|threaded
//       passed=yes|no
//
// No other stdout or stderr output is produced. |execution| selects the
// execution mode ("single" or "threaded"); an unknown token fails every
// sub-assertion. |runId| is framed by the driver's FrameRun line. Returns
// true only when every sub-assertion passed and the FrameCheck passed=yes
// line was emitted.
namespace GL_RUNTIME
{
	bool runFrameRuntimeSurfaceVerification(const std::string& runId, const std::string& execution);
}
