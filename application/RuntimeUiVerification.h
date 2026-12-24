#pragma once

#include <string>

// Multithreaded render phase 3 - M6 / T22: real OpenGL UI pipeline verification
// (case ui/T22).
//
// The driver (RuntimeApplicationEntry, --verify-frame-pipeline=ui
// --frame-ui-case=T22) calls this after RuntimeFramePipelineVerification::begin
// printed the FrameRun / FrameConfig lines. T22 owns a hidden GLFW window with
// an OpenGL 4.6 core context and drives the real platform/owner split:
//
//   * RuntimeGuiHost::initialize / freezeFrame (ImGui -> RuntimeUiPacket),
//   * RuntimeUiPacket's pure CPU freeze / validate rules,
//   * GL_RHI::GlUiDraw on the GL owner thread (draws into the hidden window's
//     framebuffer, read back with glReadPixels).
//
// It prints machine-readable evidence consumed by tools/ui_evidence.psm1:
//
//   FrameUiSubcheck id=T22 sub=<name> passed=yes|no observed=<single token>
//   FrameUiStats case=T22 subchecks=30 passed=.. failed=.. draws=.. ...
//   FrameCheck id=T22 case=ui/T22 execution=single passed=yes|no
//
// The 30 sub-assertions (fixed names) cover: not-initialized rejection, freeze
// of a real ImGui frame and its deep-copy / overwrite isolation, font atlas
// inclusion and known-digest omission, unsupported callback / viewport /
// unknown texture rejection, malformed freeze and validate input, opaque and
// alpha blending pixels, clip culling, empty and malformed draws, font atlas
// upload / cache / LRU behaviour, GL state restoration of the drawer and the
// host, wrong-thread freeze / draw / shutdown safety, synchronous renderFrame,
// next-frame depth/blend pollution freedom, empty-panels frames and
// post-shutdown rejection.
//
// T22 creates and destroys its own window; it does not touch the engine
// Application or any production render state. PPM captures are written to
// relative paths in the current working directory (e.g. ui-t22-*.ppm).

namespace GL_RUNTIME
{
	// uiCase: "T22" is the only known case. runId: pipeline run identifier
	// passed through for diagnostics. Returns true only when all 30
	// sub-assertions passed and the final FrameCheck line reports passed=yes.
	bool runFrameUiVerification(const std::string& uiCase, const std::string& runId);
}
