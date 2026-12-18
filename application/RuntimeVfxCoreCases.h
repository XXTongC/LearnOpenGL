#pragma once

// VFX effect system — core-layer verification cases (task book 06-verification
// V02 core and V06 core parts).
//
// runEffectWorldCases() drives EffectWorld and VfxSession headlessly, prints
// one line per case:
//     VFX check id=V02 case=hz passed=yes
//     VFX check id=V06 case=core passed=yes
// and returns true only when every case passed. Failure details are appended
// to |detail| (empty when everything passed). The caller (RuntimeVfxVerification)
// owns the overall report; this function owns the per-case lines.

#include <string>

namespace GL_RUNTIME
{
	bool runEffectWorldCases(std::string& detail);
}
