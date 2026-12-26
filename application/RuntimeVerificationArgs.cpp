#include "RuntimeVerificationArgs.h"

#include <algorithm>
#include <cstdlib>
#include <limits>
#include <string>
#include <string_view>

#include "RuntimeApplicationConfig.h"
#include "RuntimeRendererBackendKeys.h"
#include "RuntimeFramePipelineVerification.h"

namespace
{
	enum RuntimeVerificationModeOption : unsigned int
	{
		OptionNone = 0u,
		OptionIblDebugPass = 1u << 0,
		OptionPbrGBufferPass = 1u << 1,
		OptionPbrDeferredLightingPass = 1u << 2,
		OptionPbrDeferredTiledLightDebugPass = 1u << 3,
		OptionPbrDeferredClusteredLightDebugPass = 1u << 4,
		OptionPbrGBufferDebugPass = 1u << 5,
		OptionDisablePbrShadowAtlasPass = 1u << 6,
		OptionPbrTransparentFallbackPass = 1u << 7,
		OptionPbrEmissiveProbe = 1u << 8,
		OptionPbrMaterialIblProbe = 1u << 9,
		OptionPbrAlphaMaskProbe = 1u << 10,
		OptionPbrImportedAssetProbe = 1u << 11,
		OptionPbrTextureSetProbe = 1u << 12,
		OptionPbrTiledLightProbe = 1u << 13,
		OptionPbrClusteredLayoutProbe = 1u << 14,
		OptionPbrClusteredGridProbe = 1u << 15,
		OptionDisablePbrDeferredTiledLights = 1u << 16,
		OptionPbrClusteredStatsReadback = 1u << 17,
		OptionPbrLightPressureProbe = 1u << 18,
		OptionRendererGpuTimingProbe = 1u << 19,
		OptionPbrShowcaseSpheres = 1u << 20,
		OptionEngineWorldSceneProbe = 1u << 21,
		OptionEngineWorldMinimalScene = 1u << 22,
		OptionEngineWorldEditorCreate = 1u << 23,
		OptionEngineWorldScenePackageRoundTrip = 1u << 24,
		OptionRendererBackendNoOp = 1u << 25,
		OptionSolarSystemScene = 1u << 26,
		OptionSolarSystemEarthFocus = 1u << 27,
		OptionSolarSystemJupiterFocus = 1u << 28,
		OptionSolarSystemFocusTransition = 1u << 29,
		OptionSolarSystemOrbitOffset = 1u << 30,
		OptionSolarSystemSaturnFocus = 1u << 31
	};

	struct RuntimeVerificationModeDescriptor
	{
		const char* argument{ nullptr };
		const char* capturePath{ nullptr };
		unsigned int options{ OptionNone };
		int tileSizeOverride{ 0 };
		float tiledLightCutoffOverride{ 0.0f };
		bool solarTimingProbe{ false };
		bool solarRealScale{ false };
		bool solarBelt{ false };
		bool sceneGeometrySource{ false };
		bool scenePathLayer{ false };
		bool sceneAssetRoundTrip{ false };
		bool sceneAssetBuild{ false };
		bool sceneWorldSceneBuilder{ false };
		bool sceneProjectRoot{ false };
		bool sceneDocument{ false };
		bool sceneEditorDocument{ false };
		bool sceneEditorFileMenu{ false };
		bool sceneEditorAutosave{ false };
		bool sceneDocumentReload{ false };
		bool sceneReloadFailure{ false };
		bool sceneAssetMigration{ false };
		bool sceneAssetNegative{ false };
		bool sceneAssetBinary{ false };
		bool sceneGeneratorSolar{ false };
		bool sceneOwnership{ false };
		bool sceneEditorSelection{ false };
		bool sceneEditorInput{ false };
	bool sceneEditorPicking{ false };
	bool sceneInstancedMesh{ false };
	bool sceneEditorOverlay{ false };
bool sceneEditorPickPerf{ false };
bool sceneEditorGizmo{ false };
bool sceneEditorTransformEdit{ false };
bool sceneWorldMatrix{ false };
		bool sceneIds{ false };
		bool sceneEditorStructure{ false };
		bool sceneEditorProperties{ false };
		bool sceneAssetExport{ false };
		bool sceneAssetLoadPolicy{ false };
		bool sceneEditorBoxSelection{ false };
		bool sceneEditorCommands{ false };
		bool sceneEditorBatchEdit{ false };
		bool sceneWorldAuthority{ false };
		bool sceneWorldAuthorityPerf{ false };
		bool vfxCore{ false };
		bool vfxRender{ false };
		bool vfxSolar{ false };
		bool vfxEditor{ false };
		bool vfxPerf{ false };
	};

	constexpr unsigned int kDeferredPbrOptions =
		OptionPbrGBufferPass
		| OptionPbrDeferredLightingPass;

	constexpr RuntimeVerificationModeDescriptor kRuntimeVerificationModes[] = {
		{ "--verify-pbr", nullptr, OptionNone },
		{ "--verify-pbr-no-atlas", nullptr, OptionDisablePbrShadowAtlasPass },
		{ "--verify-pbr-ibl-debug", "out/pbr_ibl_debug_verification.ppm", OptionIblDebugPass },
		{ "--verify-pbr-gbuffer", "out/pbr_gbuffer_verification.ppm", OptionPbrGBufferPass },
		{ "--verify-pbr-gbuffer-debug", "out/pbr_gbuffer_debug_verification.ppm", OptionPbrGBufferPass | OptionPbrGBufferDebugPass },
		{ "--verify-pbr-deferred", "out/pbr_deferred_verification.ppm", kDeferredPbrOptions },
		{ "--verify-pbr-deferred-no-atlas", "out/pbr_deferred_no_atlas_verification.ppm", kDeferredPbrOptions | OptionDisablePbrShadowAtlasPass },
		{ "--verify-pbr-deferred-transparent", "out/pbr_deferred_transparent_verification.ppm", kDeferredPbrOptions | OptionPbrTransparentFallbackPass },
		{ "--verify-pbr-deferred-emissive", "out/pbr_deferred_emissive_verification.ppm", kDeferredPbrOptions | OptionPbrEmissiveProbe },
		{ "--verify-pbr-deferred-material-ibl", "out/pbr_deferred_material_ibl_verification.ppm", kDeferredPbrOptions | OptionPbrMaterialIblProbe },
		{ "--verify-pbr-deferred-alpha-mask", "out/pbr_deferred_alpha_mask_verification.ppm", kDeferredPbrOptions | OptionPbrAlphaMaskProbe },
		{ "--verify-pbr-deferred-untiled-lights", "out/pbr_deferred_untiled_lights_verification.ppm", kDeferredPbrOptions | OptionPbrTiledLightProbe | OptionDisablePbrDeferredTiledLights },
		{ "--verify-pbr-deferred-tiled-lights", "out/pbr_deferred_tiled_lights_verification.ppm", kDeferredPbrOptions | OptionPbrTiledLightProbe },
		{ "--verify-pbr-deferred-tiled-lights-pressure", "out/pbr_deferred_tiled_lights_pressure_verification.ppm", kDeferredPbrOptions | OptionPbrTiledLightProbe | OptionPbrLightPressureProbe },
		{ "--verify-pbr-deferred-tiled-lights-pressure-timing", "out/pbr_deferred_tiled_lights_pressure_timing_verification.ppm", kDeferredPbrOptions | OptionPbrTiledLightProbe | OptionPbrLightPressureProbe | OptionRendererGpuTimingProbe },
		{ "--verify-pbr-deferred-tiled-lights-32", "out/pbr_deferred_tiled_lights_32_verification.ppm", kDeferredPbrOptions | OptionPbrTiledLightProbe, 32 },
		{ "--verify-pbr-deferred-tiled-lights-cutoff-005", "out/pbr_deferred_tiled_lights_cutoff_005_verification.ppm", kDeferredPbrOptions | OptionPbrTiledLightProbe, 0, 0.05f },
		{ "--verify-pbr-deferred-tiled-heatmap", "out/pbr_deferred_tiled_heatmap_verification.ppm", OptionPbrGBufferPass | OptionPbrDeferredTiledLightDebugPass | OptionPbrTiledLightProbe },
		{ "--verify-pbr-deferred-clustered-heatmap", "out/pbr_deferred_clustered_heatmap_verification.ppm", OptionPbrGBufferPass | OptionPbrDeferredClusteredLightDebugPass | OptionPbrClusteredGridProbe | OptionDisablePbrDeferredTiledLights },
		{ "--verify-pbr-deferred-clustered-layout", "out/pbr_deferred_clustered_layout_verification.ppm", kDeferredPbrOptions | OptionPbrClusteredLayoutProbe | OptionDisablePbrDeferredTiledLights },
		{ "--verify-pbr-deferred-clustered-grid", "out/pbr_deferred_clustered_grid_verification.ppm", kDeferredPbrOptions | OptionPbrClusteredGridProbe | OptionDisablePbrDeferredTiledLights | OptionPbrClusteredStatsReadback },
		{ "--verify-pbr-deferred-clustered-grid-timing", "out/pbr_deferred_clustered_grid_timing_verification.ppm", kDeferredPbrOptions | OptionPbrClusteredGridProbe | OptionDisablePbrDeferredTiledLights | OptionPbrClusteredStatsReadback | OptionRendererGpuTimingProbe },
		{ "--verify-pbr-deferred-clustered-grid-pressure", "out/pbr_deferred_clustered_grid_pressure_verification.ppm", kDeferredPbrOptions | OptionPbrClusteredGridProbe | OptionDisablePbrDeferredTiledLights | OptionPbrClusteredStatsReadback | OptionPbrLightPressureProbe },
		{ "--verify-pbr-deferred-clustered-grid-pressure-timing", "out/pbr_deferred_clustered_grid_pressure_timing_verification.ppm", kDeferredPbrOptions | OptionPbrClusteredGridProbe | OptionDisablePbrDeferredTiledLights | OptionPbrClusteredStatsReadback | OptionPbrLightPressureProbe | OptionRendererGpuTimingProbe },
		{ "--verify-pbr-deferred-clustered-grid-no-readback", "out/pbr_deferred_clustered_grid_no_readback_verification.ppm", kDeferredPbrOptions | OptionPbrClusteredGridProbe | OptionDisablePbrDeferredTiledLights },
		{ "--verify-pbr-import", "out/pbr_import_verification.ppm", OptionPbrImportedAssetProbe },
		{ "--verify-pbr-texture-set", "out/pbr_texture_set_verification.ppm", OptionPbrTextureSetProbe },
		{ "--verify-pbr-deferred-texture-set", "out/pbr_deferred_texture_set_verification.ppm", kDeferredPbrOptions | OptionPbrTextureSetProbe },
		{ "--verify-pbr-showcase-spheres", "out/pbr_showcase_spheres_verification.ppm", kDeferredPbrOptions | OptionPbrShowcaseSpheres | OptionPbrTiledLightProbe | OptionPbrLightPressureProbe },
		{ "--verify-engine-world-scene-probe", "out/engine_world_scene_probe_verification.ppm", kDeferredPbrOptions | OptionEngineWorldSceneProbe },
		{ "--verify-engine-world-minimal-scene", "out/engine_world_minimal_scene_verification.ppm", kDeferredPbrOptions | OptionEngineWorldMinimalScene },
		{ "--verify-engine-world-editor-create", "out/engine_world_editor_create_verification.ppm", kDeferredPbrOptions | OptionEngineWorldMinimalScene | OptionEngineWorldEditorCreate },
		{ "--verify-engine-world-scene-package", "out/engine_world_scene_package_verification.ppm", kDeferredPbrOptions | OptionEngineWorldMinimalScene | OptionEngineWorldScenePackageRoundTrip },
		{ "--verify-renderer-backend-registry-noop", "out/renderer_backend_registry_noop_verification.ppm", OptionRendererBackendNoOp },
		{ .argument = "--verify-scene-geometry-source", .capturePath = "out/scene_geometry_source_verification.ppm", .sceneGeometrySource = true },
		{ .argument = "--verify-scene-path-layer", .capturePath = "out/scene_path_layer_verification.ppm", .scenePathLayer = true },
		{ .argument = "--verify-scene-asset-roundtrip", .capturePath = "out/scene_asset_roundtrip.ppm", .sceneAssetRoundTrip = true },
		{ .argument = "--verify-scene-asset-build", .capturePath = "out/scene_asset_build.ppm", .sceneAssetBuild = true },
		{ .argument = "--verify-world-scene-builder", .capturePath = "out/world_scene_builder.ppm", .sceneWorldSceneBuilder = true },
		{ .argument = "--verify-scene-project-root", .capturePath = "out/scene_project_root_verification.ppm", .sceneProjectRoot = true },
		{ .argument = "--verify-scene-document", .capturePath = "out/scene_document_verification.ppm", .sceneDocument = true },
		{ .argument = "--verify-editor-document", .capturePath = "out/editor_document_verification.ppm", .sceneEditorDocument = true },
		{ .argument = "--verify-editor-file-menu", .capturePath = "out/editor_file_menu_verification.ppm", .sceneEditorFileMenu = true },
		{ .argument = "--verify-editor-autosave", .capturePath = "out/editor_autosave_verification.ppm", .sceneEditorAutosave = true },
		{ .argument = "--verify-scene-document-reload", .capturePath = "out/scene_document_reload_verification.ppm", .sceneDocumentReload = true },
		{ .argument = "--verify-scene-asset-migration", .capturePath = "out/scene_asset_migration_verification.ppm", .sceneAssetMigration = true },
		{ .argument = "--verify-scene-asset-negative", .capturePath = "out/scene_asset_negative_verification.ppm", .sceneAssetNegative = true },
		{ .argument = "--verify-scene-asset-binary", .capturePath = "out/scene_asset_binary_verification.ppm", .sceneAssetBinary = true },
		{ .argument = "--verify-scene-generator-solar", .capturePath = "out/scene_generator_solar_verification.ppm", .sceneGeneratorSolar = true },
		{ .argument = "--verify-scene-ownership", .capturePath = "out/scene_ownership_verification.ppm", .sceneOwnership = true },
		{ .argument = "--verify-editor-selection", .capturePath = "out/editor_selection_verification.ppm", .sceneEditorSelection = true },
		{ .argument = "--verify-editor-input", .capturePath = "out/editor_input_verification.ppm", .sceneEditorInput = true },
		{ .argument = "--verify-editor-picking", .capturePath = "out/editor_picking_verification.ppm", .sceneEditorPicking = true },
		{ .argument = "--verify-instanced-mesh", .capturePath = "out/instanced_mesh_verification.ppm", .sceneInstancedMesh = true },
		{ .argument = "--verify-editor-overlay", .capturePath = "out/editor_overlay_verification.ppm", .sceneEditorOverlay = true },
		{ .argument = "--verify-editor-pick-perf", .capturePath = "out/editor_pick_perf_verification.ppm", .sceneEditorPickPerf = true },
{ .argument = "--verify-editor-gizmo", .capturePath = "out/editor_gizmo_verification.ppm", .sceneEditorGizmo = true },
{ .argument = "--verify-editor-transform-edit", .capturePath = "out/editor_transform_edit_verification.ppm", .sceneEditorTransformEdit = true },
{ .argument = "--verify-scene-world-matrix", .capturePath = "out/scene_world_matrix_verification.ppm", .sceneWorldMatrix = true },
		{ .argument = "--verify-scene-ids", .capturePath = "out/scene_ids_verification.ppm", .sceneIds = true },
		{ .argument = "--verify-editor-structure", .capturePath = "out/editor_structure_verification.ppm", .sceneEditorStructure = true },
		{ .argument = "--verify-editor-properties", .capturePath = "out/editor_properties_verification.ppm", .sceneEditorProperties = true },
		{ .argument = "--verify-scene-asset-export", .capturePath = "out/scene-asset-export_verification.ppm", .sceneAssetExport = true },
		{ .argument = "--verify-scene-asset-load-policy", .capturePath = "out/scene-asset-load-policy_verification.ppm", .sceneAssetLoadPolicy = true },
		{ .argument = "--verify-editor-box-selection", .capturePath = "out/editor-box-selection_verification.ppm", .sceneEditorBoxSelection = true },
		{ .argument = "--verify-editor-commands", .capturePath = "out/editor-commands_verification.ppm", .sceneEditorCommands = true },
		{ .argument = "--verify-editor-batch-edit", .capturePath = "out/editor_batch_edit_verification.ppm", .sceneEditorBatchEdit = true },
		{ .argument = "--verify-scene-reload-failure", .capturePath = "out/scene_reload_failure_verification.ppm", .sceneReloadFailure = true },
		{ .argument = "--verify-world-authority", .capturePath = "out/world_authority_verification.ppm", .sceneWorldAuthority = true },
		{ .argument = "--verify-world-authority-perf", .capturePath = "out/world_authority_perf_verification.ppm", .sceneWorldAuthorityPerf = true },
		{ "--verify-solar-system", "out/solar_system_verification.ppm", OptionSolarSystemScene },
		{ "--verify-solar-system-earth", "out/solar_system_earth_verification.ppm", OptionSolarSystemScene | OptionSolarSystemEarthFocus },
		{ "--verify-solar-system-jupiter", "out/solar_system_jupiter_verification.ppm", OptionSolarSystemScene | OptionSolarSystemJupiterFocus },
		{ "--verify-solar-system-saturn", "out/solar_system_saturn_verification.ppm", OptionSolarSystemScene | OptionSolarSystemSaturnFocus },
		{ "--verify-solar-system-focus", "out/solar_system_focus_verification.ppm", OptionSolarSystemScene | OptionSolarSystemFocusTransition },
		{ "--verify-solar-system-orbit", "out/solar_system_orbit_verification.ppm", OptionSolarSystemScene | OptionSolarSystemFocusTransition | OptionSolarSystemOrbitOffset },
		{ "--verify-solar-system-timing", "out/solar_system_timing_verification.ppm", OptionSolarSystemScene, 0, 0.0f, true },
		{ "--verify-solar-system-real-scale", "out/solar_system_real_scale_verification.ppm", OptionSolarSystemScene, 0, 0.0f, false, true },
		{ "--verify-solar-system-belt", "out/solar_system_belt_verification.ppm", OptionSolarSystemScene, 0, 0.0f, false, false, true },
		{ "--verify-solar-system-belt-timing", "out/solar_system_belt_timing_verification.ppm", OptionSolarSystemScene, 0, 0.0f, true, false, true },
		{ .argument = "--verify-vfx-core", .capturePath = "out/vfx_core_verification.ppm", .vfxCore = true },
		{ .argument = "--verify-vfx-render", .capturePath = "out/vfx_render_verification.ppm", .vfxRender = true },
		{ .argument = "--verify-vfx-solar", .capturePath = "out/vfx_solar_verification.ppm", .vfxSolar = true },
		{ .argument = "--verify-vfx-editor", .capturePath = "out/vfx_editor_verification.ppm", .vfxEditor = true },
		{ .argument = "--verify-vfx-perf", .capturePath = "out/vfx_perf_verification.ppm", .vfxPerf = true }
	};

	bool hasArgument(int argc, char** argv, const std::string& expected)
	{
		for (int index = 1; index < argc; ++index)
		{
			if (expected == argv[index])
			{
				return true;
			}
		}

		return false;
	}

	bool hasOption(unsigned int options, RuntimeVerificationModeOption option)
	{
		return (options & option) != 0u;
	}

	void applyRuntimeVerificationDefaults(GL_RUNTIME::RuntimeApplicationShellConfig& config)
	{
		config.window = { 1280, 720 };
		// VFX phase 1 performance sign-off: optional window size override so the
		// Release A/B run can be taken at the reference 1920x1080 operating point
		// without changing any other verification mode. Ignored unless both
		// dimensions are sane; the default verification viewport stays 1280x720.
		{
			char* widthText = nullptr;
			char* heightText = nullptr;
			size_t widthLength = 0;
			size_t heightLength = 0;
			const bool hasWidth = _dupenv_s(&widthText, &widthLength, "DSH_VFX_VERIFY_WIDTH") == 0 && widthText != nullptr;
			const bool hasHeight = _dupenv_s(&heightText, &heightLength, "DSH_VFX_VERIFY_HEIGHT") == 0 && heightText != nullptr;
			if (hasWidth && hasHeight)
			{
				const int width = std::atoi(widthText);
				const int height = std::atoi(heightText);
				if (width >= 640 && width <= 3840 && height >= 360 && height <= 2160)
				{
					config.window = { width, height };
				}
			}
			std::free(widthText);
			std::free(heightText);
		}
		config.enableGui = false;
		config.verification.enabled = true;
		config.verification.maxFrames = 3;
		config.verification.captureFrame = 2;
		config.verification.capturePath = "out/pbr_verification.ppm";
	}

	void applyRuntimeVerificationMode(
		GL_RUNTIME::RuntimeApplicationShellConfig& config,
		const RuntimeVerificationModeDescriptor& mode
	)
	{
		auto& verification = config.verification;
		auto& pbr = verification.pbr;
		auto& pbrPasses = pbr.passes;
		auto& pbrProbes = pbr.probes;
		auto& pbrDeferred = pbr.deferred;
		auto& engineWorld = verification.engineWorld;
		auto& renderer = verification.renderer;
		auto& solarSystem = verification.solarSystem;
		auto& scene = verification.scene;
		if (mode.capturePath != nullptr)
		{
			verification.capturePath = mode.capturePath;
		}

		pbrPasses.enableIblDebugPass |= hasOption(mode.options, OptionIblDebugPass);
		pbrPasses.enablePbrGBufferPass |= hasOption(mode.options, OptionPbrGBufferPass);
		pbrPasses.enablePbrDeferredLightingPass |= hasOption(mode.options, OptionPbrDeferredLightingPass);
		pbrPasses.enablePbrDeferredTiledLightDebugPass |= hasOption(mode.options, OptionPbrDeferredTiledLightDebugPass);
		pbrPasses.enablePbrDeferredClusteredLightDebugPass |= hasOption(mode.options, OptionPbrDeferredClusteredLightDebugPass);
		pbrPasses.enablePbrGBufferDebugPass |= hasOption(mode.options, OptionPbrGBufferDebugPass);
		pbrPasses.disablePbrShadowAtlasPass |= hasOption(mode.options, OptionDisablePbrShadowAtlasPass);
		pbrProbes.enablePbrTransparentFallbackPass |= hasOption(mode.options, OptionPbrTransparentFallbackPass);
		pbrProbes.enablePbrEmissiveProbe |= hasOption(mode.options, OptionPbrEmissiveProbe);
		pbrProbes.enablePbrMaterialIblProbe |= hasOption(mode.options, OptionPbrMaterialIblProbe);
		pbrProbes.enablePbrAlphaMaskProbe |= hasOption(mode.options, OptionPbrAlphaMaskProbe);
		pbrProbes.enablePbrImportedAssetProbe |= hasOption(mode.options, OptionPbrImportedAssetProbe);
		pbrProbes.enablePbrTextureSetProbe |= hasOption(mode.options, OptionPbrTextureSetProbe);
		pbrProbes.enablePbrShowcaseSpheres |= hasOption(mode.options, OptionPbrShowcaseSpheres);
		engineWorld.enableSceneProbe |= hasOption(mode.options, OptionEngineWorldSceneProbe);
		engineWorld.enableMinimalScene |= hasOption(mode.options, OptionEngineWorldMinimalScene);
		engineWorld.enableEditorCreate |= hasOption(mode.options, OptionEngineWorldEditorCreate);
		engineWorld.enableScenePackageRoundTrip |= hasOption(mode.options, OptionEngineWorldScenePackageRoundTrip);
		pbrProbes.enablePbrTiledLightProbe |= hasOption(mode.options, OptionPbrTiledLightProbe);
		pbrProbes.enablePbrClusteredLayoutProbe |= hasOption(mode.options, OptionPbrClusteredLayoutProbe);
		pbrProbes.enablePbrClusteredGridProbe |= hasOption(mode.options, OptionPbrClusteredGridProbe);
		pbrProbes.enablePbrClusteredStatsReadback |= hasOption(mode.options, OptionPbrClusteredStatsReadback);
		pbrProbes.enablePbrLightPressureProbe |= hasOption(mode.options, OptionPbrLightPressureProbe);
		renderer.enableGpuTimingProbe |= hasOption(mode.options, OptionRendererGpuTimingProbe);
		solarSystem.enabled |= hasOption(mode.options, OptionSolarSystemScene);
		solarSystem.earthFocus |= hasOption(mode.options, OptionSolarSystemEarthFocus);
		solarSystem.jupiterFocus |= hasOption(mode.options, OptionSolarSystemJupiterFocus);
		solarSystem.saturnFocus |= hasOption(mode.options, OptionSolarSystemSaturnFocus);
		solarSystem.focusEarthTransition |= hasOption(mode.options, OptionSolarSystemFocusTransition);
		solarSystem.realScale |= mode.solarRealScale;
		solarSystem.beltEnabled |= mode.solarBelt;
		if (mode.solarTimingProbe)
		{
			renderer.enableGpuTimingProbe = true;
		}
		if (hasOption(mode.options, OptionSolarSystemOrbitOffset))
		{
			solarSystem.orbitYawOffsetDegrees = 40.0f;
		}
		pbrDeferred.disablePbrDeferredTiledLights |= hasOption(mode.options, OptionDisablePbrDeferredTiledLights);
		if (hasOption(mode.options, OptionRendererGpuTimingProbe))
		{
			verification.maxFrames = 5;
			verification.captureFrame = 5;
		}

		if (mode.solarTimingProbe)
		{
			// 120 frames at the fixed 1/60 s step: long enough to average the
			// warm-up away, short enough to keep the run under ~10 s.
			verification.maxFrames = 120;
			verification.captureFrame = 120;
		}

		if (hasOption(mode.options, OptionSolarSystemFocusTransition))
		{
			// Focus flights now scale with the travelled distance (up to 3 s),
			// so capture at 240 frames (4 s) to be safely past the settle for
			// every hop and to show the destination pose, not a blend.
			verification.maxFrames = 240;
			verification.captureFrame = 240;
		}

		if (mode.tileSizeOverride > 0)
		{
			pbrDeferred.pbrDeferredTileSizeOverride = mode.tileSizeOverride;
		}
		if (mode.tiledLightCutoffOverride > 0.0f)
		{
			pbrDeferred.pbrDeferredTiledLightCutoffOverride = mode.tiledLightCutoffOverride;
		}
		if (hasOption(mode.options, OptionRendererBackendNoOp))
		{
			config.rendererBackendKey = GL_RUNTIME::RuntimeRendererBackendKeys::testNoOpBackendKey();
		}
		scene.enableGeometrySource |= mode.sceneGeometrySource;
		scene.enableAssetRoundTrip |= mode.sceneAssetRoundTrip;
		scene.enableAssetBuild |= mode.sceneAssetBuild;
		scene.enablePathLayer |= mode.scenePathLayer;
		scene.enableWorldSceneBuilder |= mode.sceneWorldSceneBuilder;
		scene.enableProjectRoot |= mode.sceneProjectRoot;
		scene.enableSceneDocument |= mode.sceneDocument;
		scene.enableEditorDocument |= mode.sceneEditorDocument;
scene.enableEditorFileMenu |= mode.sceneEditorFileMenu;
scene.enableEditorAutosave |= mode.sceneEditorAutosave;
		scene.enableSceneDocumentReload |= mode.sceneDocumentReload;
		scene.enableSceneReloadFailure |= mode.sceneReloadFailure;
		scene.enableAssetMigration |= mode.sceneAssetMigration;
		scene.enableAssetNegative |= mode.sceneAssetNegative;
		scene.enableAssetBinary |= mode.sceneAssetBinary;
		scene.enableGeneratorSolar |= mode.sceneGeneratorSolar;
		scene.enableSceneOwnership |= mode.sceneOwnership;
		scene.enableEditorSelection |= mode.sceneEditorSelection;
		scene.enableEditorInput |= mode.sceneEditorInput;
		scene.enableEditorPicking |= mode.sceneEditorPicking;
		scene.enableInstancedMesh |= mode.sceneInstancedMesh;
		scene.enableEditorOverlay |= mode.sceneEditorOverlay;
scene.enableEditorPickPerf |= mode.sceneEditorPickPerf;
scene.enableEditorGizmo |= mode.sceneEditorGizmo;
scene.enableEditorTransformEdit |= mode.sceneEditorTransformEdit;
scene.enableSceneWorldMatrix |= mode.sceneWorldMatrix;
		scene.enableSceneIds |= mode.sceneIds;
		scene.enableEditorStructure |= mode.sceneEditorStructure;
		scene.enableEditorProperties |= mode.sceneEditorProperties;
		scene.enableAssetExport |= mode.sceneAssetExport;
		scene.enableAssetLoadPolicy |= mode.sceneAssetLoadPolicy;
		scene.enableEditorBoxSelection |= mode.sceneEditorBoxSelection;
		scene.enableEditorCommands |= mode.sceneEditorCommands;
		scene.enableEditorBatchEdit |= mode.sceneEditorBatchEdit;
		scene.enableWorldAuthority |= mode.sceneWorldAuthority;
		scene.enableWorldAuthorityPerf |= mode.sceneWorldAuthorityPerf;
		scene.enableVfxCore |= mode.vfxCore;
		scene.enableVfxRender |= mode.vfxRender;
		scene.enableVfxSolar |= mode.vfxSolar;
		scene.enableVfxEditor |= mode.vfxEditor;
		scene.enableVfxPerf |= mode.vfxPerf;
	}

	bool applyRequestedRuntimeVerificationModes(
		GL_RUNTIME::RuntimeApplicationShellConfig& config,
		int argc,
		char** argv
	)
	{
		bool foundRuntimeVerificationMode = false;
		for (const auto& mode : kRuntimeVerificationModes)
		{
			if (!hasArgument(argc, argv, mode.argument))
			{
				continue;
			}

			if (!foundRuntimeVerificationMode)
			{
				applyRuntimeVerificationDefaults(config);
				foundRuntimeVerificationMode = true;
			}

			applyRuntimeVerificationMode(config, mode);
		}

		return foundRuntimeVerificationMode;
	}

	void applyEditorUiModuleArguments(GL_RUNTIME::RuntimeApplicationShellConfig& config, int argc, char** argv)
	{
		for (int index = 1; index < argc; ++index)
		{
			const std::string argument = argv[index];
			if (argument == "--enable-core-editor-ui-module")
			{
				config.enableCoreEditorUiModule = true;
				config.coreEditorUiModuleCommandLineOverride = true;
			}
			else if (argument == "--disable-core-editor-ui-module")
			{
				config.enableCoreEditorUiModule = false;
				config.coreEditorUiModuleCommandLineOverride = true;
			}
			else if (argument == "--enable-sample-editor-ui-module")
			{
				config.enableSampleEditorUiModule = true;
				config.sampleEditorUiModuleCommandLineOverride = true;
			}
			else if (argument == "--disable-sample-editor-ui-module")
			{
				config.enableSampleEditorUiModule = false;
				config.sampleEditorUiModuleCommandLineOverride = true;
			}
		}
	}

	int applyVerificationFrameLimit(GL_RUNTIME::RuntimeApplicationShellConfig& config, int argc, char** argv)
	{
		int requested = 0;
		const std::string prefix = "--verify-frame-limit=";
		for (int index = 1; index < argc; ++index)
		{
			const std::string argument = argv[index];
			if (argument.rfind(prefix, 0) != 0)
			{
				continue;
			}

			const long limit = std::strtol(argument.c_str() + prefix.size(), nullptr, 10);
			if (limit > 0 && limit <= std::numeric_limits<int>::max())
			{
				requested = static_cast<int>(limit);
				config.verification.maxFrames = requested;
				// Capture on the last frame so that profiling runs report GPU
				// timings after the deferred readback has settled instead of the
				// first, still cold, frames.
				config.verification.captureFrame = static_cast<int>(limit);
			}
		}
		return requested;
	}

	void applySolarSystemBeltArguments(GL_RUNTIME::RuntimeApplicationShellConfig& config, int argc, char** argv)
	{
		auto& solarSystem = config.verification.solarSystem;
		const std::string densityPrefix = "--belt-density=";
		for (int index = 1; index < argc; ++index)
		{
			const std::string argument = argv[index];
			if (argument == "--belt")
			{
				solarSystem.beltEnabled = true;
			}
			else if (argument == "--belt-shadows")
			{
				solarSystem.beltEnabled = true;
				solarSystem.beltCastShadows = true;
			}
			else if (argument.rfind(densityPrefix, 0) == 0)
			{
				const float density = std::strtof(argument.c_str() + densityPrefix.size(), nullptr);
				if (density > 0.0f)
				{
					solarSystem.beltEnabled = true;
					solarSystem.beltDensity = std::clamp(density, 0.05f, 5.0f);
				}
			}
		}
	}

	void applySceneAssetArguments(GL_RUNTIME::RuntimeApplicationShellConfig& config, int argc, char** argv)
	{
		const std::string prefix = "--scene=";
		const std::string projectPrefix = "--project=";
		for (int index = 1; index < argc; ++index)
		{
			const std::string argument = argv[index];
			if (argument == "--strict-scene-load")
			{
				config.strictSceneLoad = true;
				continue;
			}
			if (argument == "--use-world-scene-builder")
			{
				config.useWorldSceneBuilder = true;
				continue;
			}
			if (argument.rfind(projectPrefix, 0) == 0)
			{
				// P1-8: explicit project root; "game:/" scene paths resolve
				// against it. Empty values are ignored.
				const std::string root = argument.substr(projectPrefix.size());
				if (!root.empty())
				{
					config.projectRoot = root;
				}
				continue;
			}
			if (argument.rfind(prefix, 0) != 0)
			{
				continue;
			}

			const std::string path = argument.substr(prefix.size());
			if (!path.empty())
			{
				// --use-world-scene-builder is independent: a plain --scene load
				// keeps the legacy render scene unless the flag is also passed.
				config.sceneAssetPath = path;
			}
		}
	}

	void applyInteractivePbrShowcaseMode(GL_RUNTIME::RuntimeApplicationShellConfig& config)
	{
		applyRuntimeVerificationDefaults(config);
		config.enableGui = false;
		config.verification.maxFrames = std::numeric_limits<int>::max();
		config.verification.captureFrame = std::numeric_limits<int>::max();

		RuntimeVerificationModeDescriptor showcaseMode{
			"--pbr-showcase-spheres",
			nullptr,
			kDeferredPbrOptions | OptionPbrShowcaseSpheres | OptionPbrTiledLightProbe | OptionPbrLightPressureProbe
		};
		applyRuntimeVerificationMode(config, showcaseMode);
	}

	void applyInteractiveSolarSystemMode(GL_RUNTIME::RuntimeApplicationShellConfig& config)
	{
		applyRuntimeVerificationDefaults(config);
		// Direct launches use the same File menu and can switch back to a World.
		config.enableGui = true;
		config.verification.maxFrames = std::numeric_limits<int>::max();
		config.verification.captureFrame = std::numeric_limits<int>::max();

		RuntimeVerificationModeDescriptor solarMode{
			"--solar-system",
			nullptr,
			OptionSolarSystemScene
		};
		applyRuntimeVerificationMode(config, solarMode);
	}
}

GL_RUNTIME::RuntimeApplicationShellConfig GL_RUNTIME::makeShellConfigFromArguments(int argc, char** argv)
{
	RuntimeApplicationShellConfig config{};
	const auto frameRequest = RuntimeFramePipelineVerification::parse(argc, argv);
	if (frameRequest.active && frameRequest.valid)
	{
		applyRuntimeVerificationDefaults(config);
		if (const auto* legacy = RuntimeFramePipelineVerification::legacyMode(frameRequest))
		{
			for (const auto& mode : kRuntimeVerificationModes)
			{
				if (std::string_view(mode.argument) == legacy)
				{
					applyRuntimeVerificationMode(config, mode);
					break;
				}
			}
		}
		else if (frameRequest.mode == "time")
		{
			// M2 time verification: the solar scene (belt + ejection) is applied
			// by applySolarSystemScene; no baseline replay scene is generated.
			config.enableGui = true;
			config.verification.capturePath = "out/frame_time_verification.ppm";
			config.verification.maxFrames = 720;
			config.verification.captureFrame = 720;
		}
		else
		{
			config.enableGui = true;
			config.strictSceneLoad = true;
			config.useWorldSceneBuilder = true;
			config.sceneAssetPath = "out/frame-baseline.scene";
			config.verification.capturePath = "out/frame_baseline_verification.ppm";
			config.verification.maxFrames = 720;
			config.verification.captureFrame = 720;
		}
		// M6: T01 (baseline, including the legacy solar fixture path above) and
		// T02 (cpu trace) capture the first produced frame as well, to prove
		// capture-before-swap on the first and the last frame.
		config.verification.captureFirstFrame = frameRequest.mode == "baseline"
			|| (frameRequest.mode == "trace" && frameRequest.traceMode == "cpu");
		config.verification.framePipelineBaseline = true;
		config.verification.framePipelineTrace =
			frameRequest.traceMode == "cpu" || frameRequest.traceMode == "gpu";
		config.verification.frameTraceMode = frameRequest.traceMode;
		config.verification.framePipelineTime = frameRequest.mode == "time";
		config.verification.frameTimeCase = frameRequest.timeCase;
		config.verification.frameTimeOutcome = frameRequest.frameTimeOutcome;
		config.verification.renderSampling = frameRequest.sampling;
		if (frameRequest.mode == "time")
		{
			// M2 time verification: T06 drives the solar scenario with the belt
			// and ejection enabled; T04/T05 are pure CPU checks that still run
			// through the normal frame loop so the run has a manifest.
			config.verification.solarSystem.enabled = true;
			config.verification.solarSystem.beltEnabled = true;
			config.verification.solarSystem.realScale = false;
		}
		if (frameRequest.fixture == "solar-follow")
		{
			config.enableGui = true;
			config.verification.renderer.enableGpuTimingProbe = false;
			config.verification.maxFrames = 720;
			config.verification.captureFrame = 720;
		}
	}
	else if (!applyRequestedRuntimeVerificationModes(config, argc, argv))
	{
		if (hasArgument(argc, argv, "--pbr-showcase-spheres"))
		{
			applyInteractivePbrShowcaseMode(config);
		}
		else if (hasArgument(argc, argv, "--solar-system"))
		{
			applyInteractiveSolarSystemMode(config);
		}
	}
	if (hasArgument(argc, argv, "--solar-system-real-scale"))
	{
		config.verification.solarSystem.realScale = true;
	}
	applySolarSystemBeltArguments(config, argc, argv);
	applySceneAssetArguments(config, argc, argv);
	applyEditorUiModuleArguments(config, argc, argv);
	const int limit = applyVerificationFrameLimit(config, argc, argv);
	if (frameRequest.active && frameRequest.mode == "production")
	{
		config.production = true;
		config.enableGui = true;
		config.threaded = frameRequest.execution == "threaded";
		config.productionFrameLimit = limit > 0 ? limit : 720;
	}
	if (!frameRequest.active && (!config.verification.enabled || (config.enableGui && hasArgument(argc, argv, "--solar-system"))))
	{
		config.production = true;
		config.threaded = frameRequest.execution == "threaded";
		config.verification.renderSampling = frameRequest.sampling;
		config.productionFrameLimit = limit;
	}
	return config;
}
