#include "RuntimeSceneAssetPreparation.h"

#include <memory>
#include <string>

#include "../engine/Level.h"
#include "../engine/World.h"
#include "../engine/serialization/SceneAssetWorldBuilder.h"
#include "../engine/serialization/SceneDocument.h"
#include "../framework/scene.h"
#include "../scene/solar/SolarSystemScene.h"
#include "../tools/Logger/LogManager.h"
#include "../tools/sceneSetup/WorldSceneBuilder.h"
#include "AppRuntimeContext.h"
#include "RuntimeReloadTransaction.h"
#include "RuntimeScenePrepareConfig.h"
#include "RuntimeProjectPathsSetup.h"
#include "RuntimeSolarSystemVerification.h"
#include "RuntimeSceneDocumentReload.h"

namespace
{
	std::string formatBuildStats(const GLengine::Serialization::SceneAssetBuildStats& stats)
	{
		return "actors=" + std::to_string(stats.actorsCreated)
			+ ", components=" + std::to_string(stats.componentsCreated)
			+ ", roots=" + std::to_string(stats.roots)
			+ ", parentLinks=" + std::to_string(stats.parentLinks)
			+ ", meshes=" + std::to_string(stats.meshesCreated)
			+ ", skippedMeshes=" + std::to_string(stats.skippedMeshes)
			+ ", lights=" + std::to_string(stats.lightsCreated)
			+ ", cameras=" + std::to_string(stats.camerasCreated)
			+ ", unsupported=" + std::to_string(
				stats.unsupportedObjects + stats.unsupportedLights + stats.unsupportedCameras);
	}
}

namespace GL_RUNTIME
{
	bool prepareSceneAsset(
		GLframework::AppRuntimeContext& context,
		const RuntimeScenePrepareConfig& config)
	{
		if (config.sceneAssetPath.empty())
		{
			return true;
		}

		// P1-8: virtual "game:/" paths need the project root; without one the
		// failure is reported with a diagnostic instead of a silent miss.
		std::string resolvedScenePath;
		std::string resolveError;
		if (!resolveSceneAssetConfiguredPath(config.sceneAssetPath, &resolvedScenePath, &resolveError))
		{
			LogError(
				"Scene asset prepare failed, path=" + config.sceneAssetPath
				+ ", error=" + resolveError);
			return false;
		}

		// P1-4: a document with a [scene.generator.solar] section describes a
		// procedural scene; it is rebuilt through the solar runtime instead of
		// the declarative World path (the latter cannot express the 1,200 belt
		// instances). The World stays empty for this path.
		GLengine::Serialization::SceneDocument opened;
		std::string error;
		if (!opened.open(resolvedScenePath, &error))
		{
			LogError("Scene asset prepare failed, path=" + resolvedScenePath + ", error=" + error);
			return false;
		}
		const auto& document = opened.asset();
		if (document.hasSolarGenerator)
		{
			// A hybrid document can also declare assets and objects. Validate
			// those rows before the generator replaces the render scene.
			if (config.loadPolicy == LoadPolicy::EditorStrict)
			{
				ReloadTransaction validation(context, config.loadPolicy);
				if (!validation.prepare(document, false))
				{
					LogError("Solar scene prepare failed, path=" + resolvedScenePath
						+ ", error=" + validation.stats().error);
					return false;
				}
			}
			GL_SOLAR::SolarSystemBuildResult solarBuild{};
			if (!RuntimeSolarSystemVerification::loadSolarSceneDocument(
				context, resolvedScenePath, &solarBuild, &error))
			{
				LogError("Solar scene prepare failed, path=" + resolvedScenePath + ", error=" + error);
				return false;
			}
			LogInfo("Solar scene prepared: path=" + resolvedScenePath
				+ ", " + GL_SOLAR::formatSolarSystemStats(solarBuild));
			return true;
		}

		GLengine::World* world = context.engineAttachments.engineWorld;
		if (world == nullptr)
		{
			LogError("Scene asset prepare skipped: engine world unavailable, path=" + config.sceneAssetPath);
			return false;
		}

		// The builder replaces its target level before all errors are known.
		// Strict startup therefore uses the same staging boundary as editor Open.
		if (config.loadPolicy == LoadPolicy::EditorStrict)
		{
			ReloadTransaction transaction(context, config.loadPolicy);
			if (!transaction.prepare(document, config.useWorldSceneBuilder) || !transaction.commit())
			{
				LogError("Scene asset prepare failed, path=" + resolvedScenePath
					+ ", error=" + transaction.stats().error);
				return false;
			}
			if (config.useWorldSceneBuilder)
			{
				// W6: the camera/light projection is planned in prepare() and
				// applied once by ReloadTransaction::commit() after the swap.
				// Re-applying it here would run the projection twice on strict
				// startup (and bypass the commit receipt's warning/quarantine).
				if (config.openedDocument) *config.openedDocument = std::move(opened);
			}
			LogInfo("Scene asset prepared: path=" + resolvedScenePath
				+ ", policy=EditorStrict, actors=" + std::to_string(transaction.stats().actors)
				+ ", meshes=" + std::to_string(transaction.stats().meshes));
			return true;
		}

		GLengine::Serialization::SceneAssetBuildContext buildContext{};
		buildContext.renderer = context.renderResources.renderer().get();
		buildContext.loadPolicy = config.loadPolicy;

		GLengine::Serialization::SceneAssetBuildStats stats{};
		if (!GLengine::Serialization::SceneAssetWorldBuilder::build(document, *world, buildContext, &stats, &error))
		{
			LogError("Scene asset prepare failed, path=" + resolvedScenePath + ", error=" + error);
			return false;
		}

		const std::string degradation = stats.degradationSummary();
		LogInfo(
			"Scene asset prepared: path=" + resolvedScenePath
			+ ", objects=" + std::to_string(document.objects.size())
			+ ", lights=" + std::to_string(document.lights.size())
			+ ", cameras=" + std::to_string(document.cameras.size())
			+ ", " + formatBuildStats(stats)
			+ (config.loadPolicy == LoadPolicy::VerificationCompat ? ", policy=VerificationCompat" : ", policy=RuntimeCompat")
			+ (degradation.empty() ? "" : ", degraded: " + degradation));

		// P2-4: the opt-in switchable path. Instead of keeping the scene the
		// setup pipeline assembled by hand, map the freshly built engine world to
		// a render Scene. Only the off-screen world scene is replaced; the camera
		// and light rigs stay renderer parameters.
		if (!config.useWorldSceneBuilder)
		{
			return true;
		}

		const std::shared_ptr<GLframework::Scene> worldScene =
			std::make_shared<GLframework::Scene>();
		worldScene->setName("World Scene (WorldSceneBuilder)");
		const GL_SCENE::WorldSceneBuildStats sceneStats =
			GL_SCENE::WorldSceneBuilder::build(*world, worldScene);
		context.renderResources.sceneOffScreen() = worldScene;

		// F5-G / F4: a scene loaded from a document through the world scene
		// builder is the editable scene. The legacy mirror world is created
		// read-only by the setup pipeline; once the document has been prepared
		// into it and the world scene is live, flip the attached World to
		// editable so the Inspector transform provider and the gizmo accept
		// commands (both still require a legacy object mapping per actor).
		context.engineAttachments.engineWorldEditable = true;
		LogInfo(
			"World scene built: meshes=" + std::to_string(sceneStats.meshObjects)
			+ ", lights=" + std::to_string(sceneStats.lightObjects)
			+ ", cameras=" + std::to_string(sceneStats.cameraObjects)
			+ ", objects=" + std::to_string(sceneStats.sceneObjects)
			+ ", roots=" + std::to_string(sceneStats.rootObjects)
			+ ", attached=" + std::to_string(sceneStats.attachedObjects));

		// P3-4: the rebuilt scene is placed with the document's recorded camera
		// pose, or the default overview pose when the document has no camera
		// section. Only this opt-in path touches the camera rig, so the default
		// setup pipeline and the 34 verification modes keep their camera.
		applyDocumentCamera(document, context);
		applyDocumentLights(document, context);
		if (config.openedDocument && degradation.empty()) *config.openedDocument = std::move(opened);
		return true;
	}
}
