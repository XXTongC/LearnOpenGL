#pragma once

#include <string>

namespace GL_RUNTIME
{
	// M7 T15-T16 verification: bounded frame exchange / queue scenarios driven
	// through the real FrameExchange (engine/frame/FrameExchange.h). Pure CPU:
	// no window, no GL context, no GLFW, no ImGui, no renderer. Synthetic
	// barriers (condition-variable gates / atomics) control the consumer
	// thread's pace; deadline timeouts are only failure protection.
	//
	// stdout lines (nothing else is printed):
	//   FrameQueueSubcheck id=T15 sub=<name> passed=yes|no observed=<token>
	//   FrameQueueStats case=T15 subchecks=N passed=N failed=N ... (extra fields)
	//   FrameCheck id=T15 case=queue/capacity execution=single passed=yes|no
	//
	// T15 (queue/capacity): capacity, building-throw, stop-ready, moved-from,
	//     control-full, consumer-throw. T16 (queue/ordering): ordering,
	//     receipt-gap.
	//
	// queueCase accepts "T15"/"T16" (the --frame-queue-case= values), the
	// scenario names "queue/capacity"/"queue/ordering", or "T15/<sub>"/"T16/<sub>"
	// focused-run spellings. Any other value prints the unknown-case FrameCheck
	// line and returns false.
	//
	// Returns true only when every subcheck passed and the FrameCheck line says
	// passed=yes.
	bool runFrameQueueVerification(const std::string& queueCase, const std::string& runId);
}
