#pragma once

#include <string>

// M3 / F5-6 T07-T09: scene freeze / incremental delta / idle verification.
//
// The driver (RuntimeApplicationEntry) calls this before any GL or engine
// startup. The verification is pure CPU: it drives the real GT projection ->
// RuntimeFrameExtraction::freeze -> PublicationStub -> RenderScene::apply
// pipeline on synthetic scenes and prints machine-readable evidence:
//
//   FrameSubcheck id=<T07|T08|T09> sub=<name> passed=yes|no observed=<...>
//   FrameSceneStats case=<freeze|delta|idle> nodes=.. frames=.. fullApplies=..
//       deltaApplies=.. emptyDeltas=.. creates=.. updates=.. removes=..
//   FrameSceneLegacyCounters worldStage=0,worldPublish=0,worldVersion=0,docFullExport=0
//   FrameCheck id=<T07|T08|T09> case=<freeze|delta|idle> execution=single
//       passed=yes|no
//
// Returns true only when every expected sub-assertion passed and the final
// FrameCheck passed=yes line was emitted.
namespace GL_RUNTIME
{
	bool runFrameSceneVerification(const std::string& sceneCase, const std::string& runId);
}
