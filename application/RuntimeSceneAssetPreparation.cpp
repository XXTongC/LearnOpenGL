#include "RuntimeSceneAssetPreparation.h"

#include <string>

#include "../engine/Level.h"
#include "../engine/World.h"
#include "../engine/serialization/SceneAssetWorldBuilder.h"
#include "../tools/Logger/LogManager.h"
#include "AppRuntimeContext.h"
#include "RuntimeScenePrepareConfig.h"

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

		GLengine::World* world = context.engineAttachments.engineWorld;
		if (world == nullptr)
		{
			LogError("Scene asset prepare skipped: engine world unavailable, path=" + config.sceneAssetPath);
			return;
		}

		GLengine::Serialization::SceneAssetBuildContext buildContext{};
		buildContext.renderer = context.renderResources.renderer().get();

		const GLengine::Serialization::SceneAssetPrepareResult result =
			GLengine::Serialization::prepareSceneFromAsset(config.sceneAssetPath, *world, buildContext);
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
	}
}
