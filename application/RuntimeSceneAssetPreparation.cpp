#include "RuntimeSceneAssetPreparation.h"

#include <memory>
#include <string>

#include "../engine/Level.h"
#include "../engine/World.h"
#include "../engine/serialization/SceneAssetWorldBuilder.h"
#include "../engine/serialization/SceneAsset.h"
#include "../framework/scene.h"
#include "../scene/solar/SolarSystemScene.h"
#include "../tools/Logger/LogManager.h"
#include "../tools/sceneSetup/WorldSceneBuilder.h"
#include "AppRuntimeContext.h"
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
	void prepareSceneAsset(
		GLframework::AppRuntimeContext& context,
		const RuntimeScenePrepareConfig& config)
	{
		if (config.sceneAssetPath.empty())
		{
			return;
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
			return;
		}

		// P1-4: a document with a [scene.generator.solar] section describes a
		// procedural scene; it is rebuilt through the solar runtime instead of
		// the declarative World path (the latter cannot express the 1,200 belt
		// instances). The World stays empty for this path.
		{
			GLengine::Serialization::SceneAsset generatorDocument{};
			std::string generatorError;
			if (GLengine::Serialization::SceneAsset::read(
					resolvedScenePath,
					generatorDocument,
					&generatorError)
				&& generatorDocument.hasSolarGenerator)
			{
				GL_SOLAR::SolarSystemBuildResult solarBuild{};
				if (!GL_RUNTIME::RuntimeSolarSystemVerification::loadSolarSceneDocument(
						context,
						resolvedScenePath,
						&solarBuild,
						&generatorError))
				{
					LogError(
						"Solar scene prepare failed, path=" + resolvedScenePath
						+ ", error=" + (generatorError.empty() ? std::string("unknown") : generatorError));
					return;
				}
				LogInfo(
					"Solar scene prepared: path=" + resolvedScenePath
					+ ", " + GL_SOLAR::formatSolarSystemStats(solarBuild));
				return;
			}
		}

		GLengine::World* world = context.engineAttachments.engineWorld;
		if (world == nullptr)
		{
			LogError("Scene asset prepare skipped: engine world unavailable, path=" + config.sceneAssetPath);
			return;
		}

		GLengine::Serialization::SceneAssetBuildContext buildContext{};
		buildContext.renderer = context.renderResources.renderer().get();

		const GLengine::Serialization::SceneAssetPrepareResult result =
			GLengine::Serialization::prepareSceneFromAsset(resolvedScenePath, *world, buildContext);
		if (!result.ok())
		{
			LogError(
				"Scene asset prepare failed, path=" + result.path
				+ ", error=" + (result.error.empty() ? std::string("unknown") : result.error));
			return;
		}

		LogInfo(
			"Scene asset prepared: path=" + result.path
			+ ", objects=" + std::to_string(result.objectCount)
			+ ", lights=" + std::to_string(result.lightCount)
			+ ", cameras=" + std::to_string(result.cameraCount)
			+ ", " + formatBuildStats(result.stats));

		// P2-4: the opt-in switchable path. Instead of keeping the scene the
		// setup pipeline assembled by hand, map the freshly built engine world to
		// a render Scene. Only the off-screen world scene is replaced; the camera
		// and light rigs stay renderer parameters.
		if (!config.useWorldSceneBuilder)
		{
			return;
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
		GLengine::Serialization::SceneAsset document{};
		std::string documentError;
		if (GLengine::Serialization::SceneAsset::read(resolvedScenePath, document, &documentError))
		{
			GL_RUNTIME::applyDocumentCamera(document, context);
		}
		else
		{
			LogError(
				"Scene asset camera sync failed, path=" + resolvedScenePath
				+ ", error=" + (documentError.empty() ? std::string("unknown") : documentError));
		}
	}
}
