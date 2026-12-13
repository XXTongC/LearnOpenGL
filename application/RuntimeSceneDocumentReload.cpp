#include "RuntimeSceneDocumentReload.h"

#include <memory>

#include "../camera/camera.h"
#include "../camera/perspectivecamera.h"
#include "../engine/AssetSubsystem.h"
#include "../engine/World.h"
#include "../engine/serialization/SceneAssetWorldBuilder.h"
#include "../framework/scene.h"
#include "../tools/sceneSetup/WorldSceneBuilder.h"
#include "AppRuntimeContext.h"

namespace
{
	constexpr float kDefaultCameraFov{ 60.0f };
	constexpr float kDefaultCameraAspect{ 16.0f / 9.0f };
	constexpr float kDefaultCameraNear{ 0.1f };
	constexpr float kDefaultCameraFar{ 1000.0f };

	GLengine::Serialization::SceneAssetCamera describeCamera(const Camera& camera)
	{
		GLengine::Serialization::SceneAssetCamera target{};
		target.className = "PerspectiveCamera";
		target.position = { camera.mPosition.x, camera.mPosition.y, camera.mPosition.z };
		target.up = { camera.mUp.x, camera.mUp.y, camera.mUp.z };
		target.right = { camera.mRight.x, camera.mRight.y, camera.mRight.z };
		if (const auto* perspective = dynamic_cast<const PerspectiveCamera*>(&camera))
		{
			target.fov = perspective->getFovy();
			target.aspect = perspective->getAspect();
			target.nearClip = perspective->mNear;
			target.farClip = perspective->mFar;
		}
		return target;
	}

	void resetCameraToOverview(GLframework::AppRuntimeContext& context)
	{
		Camera* camera = context.cameraLights.camera;
		if (camera == nullptr)
		{
			return;
		}
		camera->mPosition = glm::vec3(0.0f, 0.0f, 5.0f);
		camera->mUp = glm::vec3(0.0f, 1.0f, 0.0f);
		camera->mRight = glm::vec3(1.0f, 0.0f, 0.0f);
		if (auto* perspective = dynamic_cast<PerspectiveCamera*>(camera))
		{
			perspective->setFovy(kDefaultCameraFov);
			if (perspective->getAspect() <= 0.0f)
			{
				perspective->mAspect = kDefaultCameraAspect;
			}
			perspective->mNear = kDefaultCameraNear;
			perspective->mFar = kDefaultCameraFar;
		}
	}
}

bool GL_RUNTIME::captureCameraIntoDocument(
	GLframework::AppRuntimeContext& context,
	GLengine::Serialization::SceneAsset& asset
)
{
	const Camera* camera = context.cameraLights.camera;
	if (camera == nullptr)
	{
		return false;
	}

	const bool hadCamera = !asset.cameras.empty();
	const int preservedId = (hadCamera && asset.cameras.front().id > 0)
		? asset.cameras.front().id
		: 1;
	const int preservedParent = hadCamera ? asset.cameras.front().parent : 0;
	const std::string preservedName = (hadCamera && !asset.cameras.front().name.empty())
		? asset.cameras.front().name
		: "Main Camera";

	GLengine::Serialization::SceneAssetCamera target = describeCamera(*camera);
	target.id = preservedId;
	target.parent = preservedParent;
	target.name = preservedName;
	if (target.fov <= 0.0f)
	{
		target.fov = kDefaultCameraFov;
	}
	if (target.aspect <= 0.0f)
	{
		target.aspect = kDefaultCameraAspect;
	}
	if (target.nearClip <= 0.0f)
	{
		target.nearClip = kDefaultCameraNear;
	}
	if (target.farClip <= 0.0f)
	{
		target.farClip = kDefaultCameraFar;
	}

	if (hadCamera)
	{
		asset.cameras.front() = target;
	}
	else
	{
		asset.cameras.push_back(target);
	}
	return true;
}

bool GL_RUNTIME::describeRuntimeCamera(
	const GLframework::AppRuntimeContext& context,
	GLengine::Serialization::SceneAssetCamera& out
)
{
	const Camera* camera = context.cameraLights.camera;
	if (camera == nullptr)
	{
		return false;
	}
	out = describeCamera(*camera);
	return true;
}

bool GL_RUNTIME::applyDocumentCamera(
	const GLengine::Serialization::SceneAsset& asset,
	GLframework::AppRuntimeContext& context
)
{
	Camera* camera = context.cameraLights.camera;
	if (camera == nullptr)
	{
		return false;
	}

	if (asset.cameras.empty())
	{
		resetCameraToOverview(context);
		return false;
	}

	const GLengine::Serialization::SceneAssetCamera& source = asset.cameras.front();
	camera->mPosition = glm::vec3(source.position.x, source.position.y, source.position.z);
	camera->mUp = glm::vec3(source.up.x, source.up.y, source.up.z);
	camera->mRight = glm::vec3(source.right.x, source.right.y, source.right.z);
	if (auto* perspective = dynamic_cast<PerspectiveCamera*>(camera))
	{
		perspective->setFovy(source.fov > 0.0f ? source.fov : kDefaultCameraFov);
		perspective->mAspect = source.aspect > 0.0f ? source.aspect : kDefaultCameraAspect;
		perspective->mNear = source.nearClip > 0.0f ? source.nearClip : kDefaultCameraNear;
		perspective->mFar = source.farClip > 0.0f ? source.farClip : kDefaultCameraFar;
	}
	return true;
}

GL_RUNTIME::SceneDocumentReloadStats GL_RUNTIME::reloadSceneFromDocument(
	GLframework::AppRuntimeContext& context,
	const GLengine::Serialization::SceneAsset& asset,
	bool replaceRenderScene
)
{
	SceneDocumentReloadStats stats{};
	stats.documentObjects = static_cast<int>(asset.objects.size());
	stats.documentLights = static_cast<int>(asset.lights.size());
	stats.documentCameras = static_cast<int>(asset.cameras.size());
	for (const GLengine::Serialization::SceneAssetObject& object : asset.objects)
	{
		if (object.className == "Mesh")
		{
			++stats.documentMeshes;
		}
	}

	GLengine::World* world = context.engineAttachments.engineWorld;
	if (world == nullptr)
	{
		stats.error = "engine world is not available";
		return stats;
	}

	GLframework::Renderer* renderer = context.renderResources.renderer().get();
	if (renderer == nullptr)
	{
		stats.error = "renderer is not available";
		return stats;
	}

	GLengine::Serialization::SceneAssetBuildContext buildContext{};
	buildContext.renderer = renderer;
	if (context.engineAttachments.assetSubsystem != nullptr)
	{
		buildContext.assets = &context.engineAttachments.assetSubsystem->getRegistry();
	}

	GLengine::Serialization::SceneAssetBuildStats buildStats{};
	std::string error;
	if (!GLengine::Serialization::SceneAssetWorldBuilder::build(
		asset,
		*world,
		buildContext,
		&buildStats,
		&error))
	{
		stats.error = error.empty() ? std::string("scene document build failed") : error;
		return stats;
	}

	stats.actors = buildStats.actorsCreated;
	stats.worldMeshes = buildStats.meshesCreated;
	stats.worldLights = buildStats.lightsCreated;
	stats.worldCameras = buildStats.camerasCreated;

	if (replaceRenderScene)
	{
		std::shared_ptr<GLframework::Scene> scene = std::make_shared<GLframework::Scene>();
		scene->setName("World Scene (SceneDocumentReload)");
		const GL_SCENE::WorldSceneBuildStats sceneStats =
			GL_SCENE::WorldSceneBuilder::build(*world, scene);
		context.renderResources.sceneOffScreen() = scene;
		stats.sceneObjects = sceneStats.sceneObjects;
		stats.sceneRoots = sceneStats.rootObjects;
		stats.renderSceneRebuilt = true;
	}

	stats.cameraApplied = applyDocumentCamera(asset, context);
	stats.ok = true;
	return stats;
}
