#pragma once

#include <string>

// M5b-2 / T14: real OpenGL device-owner verification (case rhi/owner).
//
// The driver (RuntimeApplicationEntry, --frame-rhi-case=T14) calls this after
// the pure-CPU T12/T13 checks. Unlike T12/T13 this module owns a real hidden
// GLFW window + OpenGL 4.6 core context and drives the real
// GL_RHI::GlExecutor (renderer/rhi/gl/GlExecutor.h) from an owner thread plus
// two persistent worker threads (GT / RT). It prints machine-readable
// evidence consumed by tools/rhi_evidence.psm1:
//
//   FrameRhiSubcheck id=T14 sub=<name> passed=yes|no observed=<...>
//   FrameCheck id=T14 case=rhi/owner execution=single passed=yes|no
//
// The 18 sub-assertions (fixed names, fixed order) cover:
//   context-owner, query-device, create-resources, upload-verify,
//   clear-verify, readback-region, execute-replay, replay-capture, font-atlas,
//   wrong-thread-gt-rejected, wrong-thread-rt-rejected,
//   rollback-nonowner-rejected, rollback-path, release-order,
//   static-cache-exit, destructor-wrong-thread, create-failure-no-context,
//   create-failure-invalid-config.
//
// T14 is the real-device counterpart of T12/T13: owner-thread serial command
// replay, wrong-thread rejection before any GL call, failed-submission
// isolation and rollback, reverse release order, static-cache exit and
// construction failure paths. It creates and destroys its own window; it does
// not touch the engine Application or any production render state.
//
// Returns true only when every expected sub-assertion passed and the final
// FrameCheck passed=yes line was emitted.
namespace GL_RUNTIME
{
	bool runFrameRhiOwnerVerification(const std::string& runId);
}
