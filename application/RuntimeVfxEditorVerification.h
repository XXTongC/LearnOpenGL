#pragma once

// VFX effect system — `--verify-vfx-editor` report entry (task book 06 V09,
// V10, V11 editor/persistence cases).
//
// Covers: settings decode/encode round trip, old-file compatibility, epoch
// precision, text + binary reopen against normal advance and seek, the
// dependency-collection hook, preview isolation (two outcomes, cancel, commit,
// drag coalescing, undo/redo, save-as, F5 cancel, close), write-denied and
// prepare-failure invariance, and save failure keeping the in-memory change
// retryable. Prints `VFX check id=V09|V10|V11 case=... passed=yes|no` and
// `VFX editor stats:`; any failure calls RuntimeVerificationOutcome::markFailed().

namespace GLframework
{
	struct AppRuntimeContext;
}

namespace GL_RUNTIME
{
	struct RuntimeVerificationConfig;

	class RuntimeVfxEditorVerification
	{
	public:
		static void report(GLframework::AppRuntimeContext& context, const RuntimeVerificationConfig& config);
	};
}
