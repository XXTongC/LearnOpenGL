#pragma once

#include <string>

#include "RuntimePBRVerificationConfig.h"

namespace GL_RUNTIME
{
	struct RuntimeEngineWorldVerificationConfig
	{
		bool enableSceneProbe{ false };
		bool enableMinimalScene{ false };
		bool enableEditorCreate{ false };
		bool enableScenePackageRoundTrip{ false };
	};

	struct RuntimeRendererVerificationConfig
	{
		bool enableGpuTimingProbe{ false };
	};

	struct RuntimeSceneVerificationConfig
	{
		// P0-4: rebuild every procedural geometry kind from its GeometrySource
		// record and compare indices/bounds with the direct factory output.
		bool enableGeometrySource{ false };
		// P1-1: SceneAsset text round trip (header + world graph + settings +
		// unknown section preservation).
		bool enableAssetRoundTrip{ false };
		// P1-5: SceneAsset -> engine World build (actor count, parent chain,
		// transforms, light and camera fields).
		bool enableAssetBuild{ false };
		// P0.5: project root discovery, "game:/" virtual paths, atomic writes and
		// content hashed asset references.
		bool enablePathLayer{ false };
		// P1-8: project root wiring for "game:/" scene paths (--project=<dir>
		// / TEXT2_PROJECT_ROOT) and the diagnostic when no root is initialized.
		bool enableProjectRoot{ false };
		// P3-0: SceneDocument owns one SceneAsset plus its dirty flag and path;
		// it must stay decoupled from the engine World (no actor building).
		bool enableSceneDocument{ false };
		// P3-1: EditorDocument wraps SceneDocument with the recent path list,
		// autosave marker and undo-log driven dirty tracking.
		bool enableEditorDocument{ false };
		// P3-2: File menu actions (new/open/save/save as/recent) and the three
		// unsaved-changes decisions; the GUI is only smoke-tested manually.
		bool enableEditorFileMenu{ false };
		// P3-3: autosave (edit/time trigger) and crash recovery via the session
		// marker, verified without a GUI.
		bool enableEditorAutosave{ false };
		// P3-4: save -> reopen -> rebuild World/render Scene -> camera restore
		// (AC-3); also covers the default overview pose for camera-less documents.
		bool enableSceneDocumentReload{ false };
		// F2-3: failure injection for the two-zone reload (AC-E5): six rejected
		// document classes must leave the live World/Scene/registry untouched, and
		// a strict preparation must not commit a degraded (resource-missing) doc.
		bool enableSceneReloadFailure{ false };
		// P2-4: build a SceneAsset into a World and map that World to a render
		// Scene through WorldSceneBuilder; the mesh/light/camera counts must match
		// the document declaration.
		bool enableWorldSceneBuilder{ false };
		// P4-1: legacy scene migration chain (scenePackage.v1 / scene.v1 -> v2,
		// plus multi-hop chain and non-destructive guarantees, AC-4).
		bool enableAssetMigration{ false };
		// P4-2: strict negative cases (bad schema, bad version, duplicate ids,
		// dangling parent, parent cycle, missing assets, AC-5).
		bool enableAssetNegative{ false };
		// P4-3: binary SceneAsset archive round-trip, corruption rejection and
		// 1,000-object large scene performance benchmark.
		bool enableAssetBinary{ false };
		// P1-4: [scene.generator.solar] + [scene.camera] rig round-trip and
		// document-driven solar rebuild (AC-3).
		bool enableGeneratorSolar{ false };
		// F2-6: ownership graph of the render mirror (weak parent link, strong
		// children, Scene-owned roots) and the non-owning component hierarchy.
		bool enableSceneOwnership{ false };
		// F2-4: document generation protocol and selection handle invalidation
		// (AC-E2, old-generation handles must fail) for --verify-editor-selection.
		bool enableEditorSelection{ false };
		// F5-3: input arbitration (pending click / camera drag threshold) and
		// the displayed-frame pick snapshot for --verify-editor-input.
		bool enableEditorInput{ false };
	bool enableEditorPicking{ false };
	// F5-5: selection outline overlay (screen-space AABB edges) for --verify-editor-overlay.
	bool enableEditorOverlay{ false };
	// FIX-3 (edit/selection-design.md §6): headless CPU pick latency benchmark
	// (p50/p95/p99 over 1000 recorded queries, gate p95 <= 2 ms in Debug|x64).
	bool enableEditorPickPerf{ false };
	// F5-V: instanced mesh contract (VBO lifetime/upload, capacity and range
	// rejection, CPU read views, revision/epoch, visible-slot -> stable-index
	// mapping, S11) for --verify-instanced-mesh.
	bool enableInstancedMesh{ false };
	// F5-G: translate/rotate/scale gizmo controller (headless synthetic drags
	// plus camera-blocking, rollback and generation-invalidation rules) for
	// --verify-editor-gizmo.
	bool enableEditorGizmo{ false };
	// F4-1/F4-2/F4-7: relative transform commands + inspector field wiring
	// (apply/undo/redo, gesture merge, hierarchy/shear, save-time writeback,
	// read-only gate, write-failure rollback, stale generation) for
	// --verify-editor-transform-edit.
	bool enableEditorTransformEdit{ false };
	// F6-2/F6-3: structure commands (create / duplicate / rename / delete /
	// reparent) on a real GLengine::World plus render-mirror hierarchy
	// consistency for --verify-editor-structure.
	bool enableEditorStructure{ false };
	// F4-4/F4-5/F4-6/F4-7: Light/Camera full-field Inspector closure
	// (schema -> pending staging -> field commands -> save writeback -> reopen,
	// read-only gate, write-failure rollback, one-way runtime camera sync) for
	// --verify-editor-properties.
	bool enableEditorProperties{ false };
	// F5-6 (S14/S15): multi-selection batch property editing (one batch command
	// + one transaction Batch record + one undo step, mixed-type field groups,
	// read-only gate, invalid input, stale callbacks, selection gate, Esc,
	// failure rollback, save/reopen) for --verify-editor-batch-edit.
	bool enableAssetExport{ false };
	bool enableAssetLoadPolicy{ false };
	bool enableEditorBoxSelection{ false };
	bool enableEditorCommands{ false };
	bool enableEditorBatchEdit{ false };
	// World-authority plan acceptance (docs world-authority/docs/06-verification.md
	// V01–V15): one combined mode; each track owns one WA*.inl and prints its own
	// stats line (see application/WorldAuthorityVerification.inl).
	bool enableWorldAuthority{ false };
	// WA V15 (ISS-W14): idle-frame rebuild/export counters, bounded per-frame
	// traversal and one parent-edit update count (--verify-world-authority-perf).
	bool enableWorldAuthorityPerf{ false };
	// F2-7 (ADR-E020): component world matrix cache and the render mirror
		// receiving absolute matrices (empty parent, chain, rotation, scale,
		// shear, mirror equality) for --verify-scene-world-matrix.
  bool enableSceneWorldMatrix{ false };
  // F2-5: [scene.ids] high-water marks, builder persistentId write-back and the
  // nextAvailable monotonicity rules (FR-E9, ADR-E015) for --verify-scene-ids.
  bool enableSceneIds{ false };
  // VFX system phase 1 (docs/vfx-system): --verify-vfx-core / -render / -solar /
  // -editor / -perf. Each mode prints `VFX check id=... case=... passed=yes/no`
  // lines and marks failure through RuntimeVerificationOutcome::markFailed().
  bool enableVfxCore{ false };
  bool enableVfxRender{ false };
  bool enableVfxSolar{ false };
  bool enableVfxEditor{ false };
  bool enableVfxPerf{ false };
};

	struct RuntimeSolarSystemVerificationConfig
	{
		bool enabled{ false };
		bool earthFocus{ false };
		bool jupiterFocus{ false };
		bool saturnFocus{ false };
		// Stage 2: start a cinematic focus transition to Earth once the scene
		// is prepared. Used by the deterministic focus/orbit verification
		// modes; the interactive path triggers it from the UI instead.
		bool focusEarthTransition{ false };
		// Extra yaw applied to the destination orbit pose of that transition.
		float orbitYawOffsetDegrees{ 0.0f };
		// ISS-009: use the real-scale layout (R = 40 * aAU^0.75, r = 1.2 *
		// sqrt(rEarth)) instead of the compressed demo layout.
		bool realScale{ false };
		// Asteroid belt stress case: thousands of rocks outside the outermost
		// orbit, used to measure the per-object draw limit.
		bool beltEnabled{ false };
		float beltDensity{ 1.0f };
		bool beltCastShadows{ false };
	};

	struct RuntimeVerificationConfig
	{
		bool enabled{ false };
		bool framePipelineBaseline{ false };
		// C01: --frame-trace=off|cpu|gpu. framePipelineTrace is true only for
		// --verify-frame-pipeline=trace; frameTraceMode keeps the raw selection.
		bool framePipelineTrace{ false };
		std::string frameTraceMode{ "off" };
		// M2: --verify-frame-pipeline=time (T04/T05/T06) and the time-case
		// selection, outcome and C01 render sampling mode.
		bool framePipelineTime{ false };
		std::string frameTimeCase;
		std::string frameTimeOutcome{ "impact" };
		std::string renderSampling{ "exact" };
		int maxFrames{ 3 };
		int captureFrame{ 2 };
		std::string capturePath{ "out/pbr_verification.ppm" };
		// M6: capture the first produced frame as well (T01/T02 first-back);
		// the first capture is written before the first swap of that frame.
		bool captureFirstFrame{ false };
		std::string captureFirstPath{ "out/frame_baseline_first_verification.ppm" };
		RuntimePBRVerificationConfig pbr{};
		RuntimeEngineWorldVerificationConfig engineWorld{};
		RuntimeRendererVerificationConfig renderer{};
		RuntimeSolarSystemVerificationConfig solarSystem{};
		RuntimeSceneVerificationConfig scene{};
	};
}
