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
#include "RuntimeReloadTransaction.h"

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
	// ISS-E41: explicit persistent ids on the camera row survive a runtime
	// camera capture; describeCamera only knows the live camera fields.
	const std::string preservedActorPersistentId = hadCamera ? asset.cameras.front().actorPersistentId : std::string{};
	const std::string preservedRootPersistentId = hadCamera ? asset.cameras.front().rootPersistentId : std::string{};

	GLengine::Serialization::SceneAssetCamera target = describeCamera(*camera);
	target.id = preservedId;
	target.parent = preservedParent;
	target.name = preservedName;
	target.actorPersistentId = preservedActorPersistentId;
	target.rootPersistentId = preservedRootPersistentId;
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
	bool replaceRenderScene,
	LoadPolicy policy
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

	// Two-zone reload: everything that can fail happens in the transaction's
	// staging World/Scene/registry; the live document is replaced by a single
	// non-failing commit (02 §9.1). A preparation failure leaves the previous
	// scene fully intact and reports the error.
	ReloadTransaction transaction(context, policy);
	if (!transaction.prepare(asset, replaceRenderScene))
	{
		stats.error = transaction.stats().error;
		return stats;
	}
	if (!transaction.commit())
	{
		stats.error = transaction.stats().error;
		return stats;
	}

	const ReloadTransactionStats& transactionStats = transaction.stats();
	stats.actors = transactionStats.actors;
	stats.worldMeshes = transactionStats.meshes;
	stats.worldLights = transactionStats.lights;
	stats.worldCameras = transactionStats.cameras;
	stats.sceneObjects = transactionStats.sceneObjects;
	stats.sceneRoots = transactionStats.sceneRoots;
	stats.renderSceneRebuilt = transactionStats.renderSceneRebuilt;
	stats.previousWorldEnded = transactionStats.previousWorldEnded;
	stats.newWorldPlaying = transactionStats.newWorldPlaying;
	stats.oldWorldReleased = transactionStats.oldWorldReleased;
	stats.engineInitialized = transactionStats.engineInitialized;
	stats.previousWorldPresent = transactionStats.previousWorldPresent;
	stats.generation = transactionStats.generation;

	stats.cameraApplied = applyDocumentCamera(asset, context);
	stats.ok = true;
	return stats;
}
