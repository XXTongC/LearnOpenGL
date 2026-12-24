#pragma once

#include <string>

// M4 / task-55 T10-T11: view preparation and instance preparation upload
// verification.
//
// The driver (RuntimeApplicationEntry) calls this before any GL context or
// window exists. The verification is pure CPU: it applies fixed proxy scenes
// to RenderScene and drives the real prepareView / prepareFrameInOrder /
// prepareInstances / planInstanceUpload pipeline on fixed FramePackets,
// printing machine-readable evidence:
//
//   FrameViewSubcheck id=<T10|T11> sub=<name> passed=yes|no observed=<...>
//   FrameViewStats case=<prepare|instances> proxies=.. views=..
//       instanceBatches=.. visibleInstances=.. baselineVisibleInstances=..
//       uploadAttempts=0 legacySyncViolations=0
//   FrameViewLegacyCounters uploadAttempts=0,legacySyncViolations=0,glContextCreated=0
//   FrameCheck id=<T10|T11> case=<view/prepare|view/instances> execution=single
//       passed=yes|no
//
// T10 (case=view/prepare): one fixed packet with two opposite cameras (A, B)
// prepared in both orders; per-view opaque/transparent/shadow/extra lists,
// instance batches (compacted, full stream, empty), transparent equal-depth
// tie stability, order independence, repeat stability, input immutability and
// the negative view-not-found / invalid-camera / instance-source-missing /
// instance-source-malformed cases.
//
// T11 (case=view/instances): prepareInstances / planInstanceUpload unit
// checks (stable index order, matrix parity, sphere culling subset, full
// stream without camera, empty batch explicit zero, malformed rejection,
// upload tail-clear plans, ordinary cube batch) plus end-to-end prepareView
// over the 1200-instance belt scene (baseline, projection off, zero visible,
// restore, shadow projection off) and the M0 baseline reference count 948
// recorded as baselineVisibleInstances (from the T04-T06 belt timing work;
// not recomputed here).
//
// No GL context, window, InstancedMesh or Geometry is constructed or touched.
// Upload attempts are observed through the global probe in
// renderer/scene/InstanceUploadProbe.h. The old synchronous path
// (prepareSolarBelt / RenderQueue::build with inline GL uploads) is recorded
// as legacySyncViolations: upload attempts during preparation plus one per GL
// context creation plus one per invocation of the old sync entry points
// (none of which this verification calls), so a zero value means the old
// synchronous path was never entered.
//
// Stats fields:
//   proxies                  proxies in the prepared scene (17 for T10, 5 for T11)
//   views                    views prepared and checked (2 for T10 frame, 5 T11 timeline views)
//   instanceBatches          T10: sum over the two frame views (10);
//                            T11: instance batches of the baseline view (4)
//   visibleInstances         T10: sum over the two frame views (20);
//                            T11: baseline view visible instances (3000)
//   baselineVisibleInstances T10: 0; T11: 948 (M0 belt reference)
//   uploadAttempts           probe delta observed during the run (must be 0)
//   legacySyncViolations     old sync path violations observed (must be 0)
//
// Returns true only when every expected sub-assertion passed, no upload was
// attempted and the final FrameCheck passed=yes line was emitted.
namespace GL_RUNTIME
{
	bool runFrameViewVerification(const std::string& viewCase, const std::string& runId);
}
