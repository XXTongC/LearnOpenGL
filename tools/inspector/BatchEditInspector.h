#pragma once

namespace GL_EDITOR
{
	struct EditorPanelContext;
	struct SelectionContext;

	// F5-6: multi-selection Inspector batch section (S14 / S15).
	//
	// Drawn after the primary-target provider. It only appears when at least two
	// objects or same-type components are selected; it shows the selection
	// count, the primary path, the writable scope and the common fields of every
	// target group. A read-only target disables the whole batch with an explicit
	// reason list. Mixed values are placeholders only: focusing a field never
	// writes, the first real edit stages one frozen batch value and the
	// coordinator commits it as one command when the field settles.
	void drawBatchEditSection(const EditorPanelContext& context, SelectionContext& selection);
}
