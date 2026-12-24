#pragma once

#include <string>

// M5 / T12-T13: pure-CPU RHI command validation and resource retirement
// verification.
//
// The driver (RuntimeApplicationEntry) calls this before any GL or engine
// startup. The verification is pure CPU: it drives the real GL_RHI::validate /
// GL_RHI::beginSubmission / GL_RHI::ResourceRegistry contract on synthetic
// command tables and prints machine-readable evidence:
//
//   FrameRhiSubcheck id=<T12|T13> sub=<name> passed=yes|no observed=<...>
//   FrameCheck id=<T12|T13> case=<rhi/invalid|rhi/retire> execution=single
//       passed=yes|no
//
// T12 (case=rhi/invalid) covers invalid command tables (uninitialized read,
// attachment conflict, stale handle, out-of-bounds upload, index overflow,
// unclosed pass, missing-depth skip, UI/capture/present ordering) and the
// valid table with exact counts and zero-side-effect failure.
// T13 (case=rhi/retire) covers the resource registry's injected completion
// clock: three busy upload pages, page reuse only after completion, the exact
// 16 MiB page limit and +1 rejection without partial writes, retirement
// delayed until the last lease and the last-use marker, single reclaim,
// generation growth and the retire-full scenario.
//
// Returns true only when every expected sub-assertion passed and the final
// FrameCheck passed=yes line was emitted.
namespace GL_RUNTIME
{
	bool runFrameRhiVerification(const std::string& rhiCase, const std::string& runId);
}
