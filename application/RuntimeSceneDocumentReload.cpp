#include "RuntimeSceneDocumentReload.h"

#include <algorithm>
#include <memory>
#include <map>
#include <set>
#include <sstream>

#include "../camera/camera.h"
#include "../camera/perspectivecamera.h"
#include "../engine/AssetSubsystem.h"
#include "../engine/Actor.h"
#include "../engine/ActorAdapters.h"
#include "../engine/Level.h"
#include "../engine/World.h"
#include "../engine/serialization/SceneAssetWorldBuilder.h"
#include "../framework/scene.h"
#include "../light/directionalLight.h"
#include "../light/pointLight.h"
#include "../light/shadow/pointLightShadow/pointLightShadow.h"
#include "../renderer/PBRDeferredLightBuffer.h"
#include "../tools/sceneSetup/WorldSceneBuilder.h"
#include "AppRuntimeContext.h"
#include "RuntimeReloadTransaction.h"
#include "../tools/editor/EditCommand.h"
#include "../tools/editor/EditorSelectionState.h"

namespace
{
	constexpr float kDefaultCameraFov{ 60.0f };
	constexpr float kDefaultCameraAspect{ 16.0f / 9.0f };
	constexpr float kDefaultCameraNear{ 0.1f };
	constexpr float kDefaultCameraFar{ 1000.0f };

	// ISS-W03: MAX_POINT_LIGHTS of the forward PBR shaders
	// (shaders/pbr/pbr.frag and shaders/pbr/pbr_celestial.frag). The shader
	// loop is `i < POINT_LIGHT_NUM && i < MAX_POINT_LIGHTS` with POINT_LIGHT_NUM
	// coming from PointLightShadow::getMAX_POINT_LIGHT() (the light rig profile
	// count, 2 at startup).
	constexpr int kForwardPbrPointLightCapacity{ 4 };

	std::string cameraRowRootPersistentId(
		const GLengine::Serialization::SceneAssetCamera& row
	)
	{
		return row.rootPersistentId.empty()
			? GLengine::Serialization::defaultSceneAssetRootPersistentId("camera", row.id)
			: row.rootPersistentId;
	}

	std::string lightRowRootPersistentId(
		const GLengine::Serialization::SceneAssetLight& row
	)
	{
		return row.rootPersistentId.empty()
			? GLengine::Serialization::defaultSceneAssetRootPersistentId("light", row.id)
			: row.rootPersistentId;
	}

	// ISS-W03: what the default render path can actually shade. The deferred
	// light buffer accepts PBRDeferredLightBuffer::maxPointLights() (16) point
	// lights, but the default frame pass order (RendererFramePassRegistry::
	// defaultPassOrder) shades PBR objects through the forward PBR shader whose
	// loop is bounded by min(POINT_LIGHT_NUM, MAX_POINT_LIGHTS). The effective
	// capacity is the smaller of both; rows beyond it stay in the document and
	// are reported as capacity-exceeded instead of being silently dropped.
	int effectivePointLightCapacity(int* forwardOut, int* deferredOut)
	{
		const int deferred = GLframework::PBRDeferredLightBuffer::maxPointLights();
		const int forward = std::min(kForwardPbrPointLightCapacity,
			std::max(0, GLframework::PointLightShadow::getMAX_POINT_LIGHT()));
		if (forwardOut != nullptr) *forwardOut = forward;
		if (deferredOut != nullptr) *deferredOut = deferred;
		return std::min(forward, deferred);
	}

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

const GLengine::Serialization::SceneAssetCamera* GL_RUNTIME::findBoundCameraRow(
	const GLengine::Serialization::SceneAsset& asset,
	const GLframework::AppRuntimeContext& context
)
{
	const RuntimeCameraLightState& cameraLights = context.cameraLights;
	if (cameraLights.boundCameraId == 0 || cameraLights.boundCameraRootPersistentId.empty())
	{
		return nullptr;
	}
	for (const GLengine::Serialization::SceneAssetCamera& row : asset.cameras)
	{
		if (row.id == cameraLights.boundCameraId
			&& cameraRowRootPersistentId(row) == cameraLights.boundCameraRootPersistentId)
		{
			return &row;
		}
	}
	return nullptr;
}

bool GL_RUNTIME::cameraRowDrivesViewportPose(
	const GLengine::Serialization::SceneAssetCamera& row
)
{
	// A row with a parent transform stores a local pose; the runtime viewport
	// camera only consumes the row's own fields. Writing the viewport pose back
	// into such a row (or into its parent chain) would mix local and world
	// space, so parented rows keep their document fields and existing display.
	return row.parent == 0;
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
	const GLengine::Serialization::SceneAssetCamera* bound = findBoundCameraRow(asset, context);
	if (bound == nullptr || !cameraRowDrivesViewportPose(*bound))
	{
		// ISS-W04: unbound browse is view-only; ordinary capture never creates
		// a camera row and never writes a row the viewport is not bound to.
		return false;
	}

	GLengine::Serialization::SceneAssetCamera target = describeCamera(*camera);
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

	// Only the live pose fields are captured. Identity and placement fields
	// (id, parent, name, actorPersistentId, rootPersistentId, className) of the
	// bound row are preserved exactly. Aspect is also preserved from the
	// document: RuntimeViewport::syncCameraAspect overwrites the runtime
	// camera's mAspect on every window resize, so the runtime value is the
	// display aspect ratio, not the document field (ISS-W04). Camera aspect
	// edits go through the World camera component (captureLightAndCameraFields).
	const std::size_t index = static_cast<std::size_t>(bound - asset.cameras.data());
	GLengine::Serialization::SceneAssetCamera& row = asset.cameras[index];
	row.position = target.position;
	row.up = target.up;
	row.right = target.right;
	row.fov = target.fov;
	row.nearClip = target.nearClip;
	row.farClip = target.farClip;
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
	// ISS-W04: every application of a document rebinds the viewport camera to
	// that document's first row (or unbinds it when there is no row at all).
	context.cameraLights.boundCameraId = 0;
	context.cameraLights.boundCameraRootPersistentId.clear();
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
	if (source.id > 0)
	{
		context.cameraLights.boundCameraId = source.id;
		context.cameraLights.boundCameraRootPersistentId = cameraRowRootPersistentId(source);
	}
	return true;
}

std::string GL_RUNTIME::describeDocumentLightProjection(
	const DocumentLightProjectionStats& stats
)
{
	std::string directionalInactive{};
	std::string pointInactive{};
	for (const DocumentLightSlot& slot : stats.slots)
	{
		if (slot.active)
		{
			continue;
		}
		std::string& target = slot.kind == "DirectionalLight" ? directionalInactive : pointInactive;
		if (!target.empty())
		{
			target += ",";
		}
		target += std::to_string(slot.id) + ":" + (slot.reason.empty() ? "inactive" : slot.reason);
	}
	std::string activePoints{};
	for (const int id : stats.activePointIds)
	{
		if (!activePoints.empty())
		{
			activePoints += ",";
		}
		activePoints += std::to_string(id);
	}
	std::ostringstream out{};
	out << "directional{rows=" << stats.directionalRowCount
		<< ", active=" << (stats.directionalFromDocument ? std::to_string(stats.activeDirectionalId) : std::string("default"))
		<< ", inactive=[" << directionalInactive << "]}"
		<< "; point{rows=" << stats.pointRowCount
		<< ", capacity=" << stats.pointCapacity
		<< "(forward=" << stats.forwardPointCapacity << ",deferred=" << stats.deferredPointCapacity << ")"
		<< ", active=[" << activePoints << (stats.pointLightsFromDocument ? "" : "(default)")
		<< "], inactive=[" << pointInactive << "]}";
	return out.str();
}

bool GL_RUNTIME::applyDocumentLights(
	const GLengine::Serialization::SceneAsset& asset,
	GLframework::AppRuntimeContext& context,
	GLengine::World* world,
	DocumentLightProjectionStats* outStats
)
{
	RuntimeCameraLightState& cameraLights = context.cameraLights;
	DocumentLightProjectionStats stats{};
	int forwardCapacity = 0;
	int deferredCapacity = 0;
	stats.pointCapacity = effectivePointLightCapacity(&forwardCapacity, &deferredCapacity);
	stats.forwardPointCapacity = forwardCapacity;
	stats.deferredPointCapacity = deferredCapacity;

	// The original rig is remembered once, before any document light replaces
	// it. Deleting every document light of a class restores exactly this.
	if (!cameraLights.lightDefaultsCaptured)
	{
		cameraLights.defaultDirLight = cameraLights.dirLight;
		cameraLights.defaultPointLights = cameraLights.pointLights;
		cameraLights.lightDefaultsCaptured = true;
	}
	stats.defaultsCaptured = cameraLights.lightDefaultsCaptured;

	if (world == nullptr)
	{
		world = context.engineAttachments.engineWorld;
	}
	std::map<std::string, GLengine::LightComponent*> lightComponents{};
	if (world != nullptr)
	{
		if (GLengine::Level* level = world->getPersistentLevel())
		{
			for (const std::unique_ptr<GLengine::Actor>& actor : level->getActors())
			{
				if (!actor)
				{
					continue;
				}
				GLengine::SceneComponent* root = actor->getRootComponent();
				if (root == nullptr)
				{
					continue;
				}
				if (auto* lightComponent = dynamic_cast<GLengine::LightComponent*>(root))
				{
					lightComponents[root->getPersistentId()] = lightComponent;
				}
			}
		}
	}

	// Stable row order: ascending row id, original document order for equal ids.
	std::vector<const GLengine::Serialization::SceneAssetLight*> rows{};
	rows.reserve(asset.lights.size());
	for (const GLengine::Serialization::SceneAssetLight& row : asset.lights)
	{
		rows.push_back(&row);
	}
	std::stable_sort(rows.begin(), rows.end(),
		[](const GLengine::Serialization::SceneAssetLight* lhs,
			const GLengine::Serialization::SceneAssetLight* rhs)
		{
			return lhs->id < rhs->id;
		});

	std::set<int> seenDirectionalIds{};
	std::set<int> seenPointIds{};
	std::shared_ptr<GLframework::DirectionalLight> activeDirectional{ nullptr };
	std::vector<std::shared_ptr<GLframework::PointLight>> activePointLights{};
	for (const GLengine::Serialization::SceneAssetLight* row : rows)
	{
		DocumentLightSlot slot{};
		slot.id = row->id;
		slot.kind = row->className;
		const bool directionalRow = row->className == "DirectionalLight";
		const bool pointRow = row->className == "PointLight";
		if (directionalRow)
		{
			++stats.directionalRowCount;
		}
		else if (pointRow)
		{
			++stats.pointRowCount;
		}
		else
		{
			slot.reason = "unsupported-class";
			stats.slots.push_back(slot);
			continue;
		}
		if (row->id <= 0)
		{
			slot.reason = "invalid-id";
			stats.slots.push_back(slot);
			continue;
		}
		std::set<int>& seenIds = directionalRow ? seenDirectionalIds : seenPointIds;
		if (!seenIds.insert(row->id).second)
		{
			slot.reason = "duplicate-id";
			stats.slots.push_back(slot);
			continue;
		}
		const std::string persistentId = lightRowRootPersistentId(*row);
		const auto found = lightComponents.find(persistentId);
		GLengine::LightComponent* lightComponent =
			(found != lightComponents.end() && found->second != nullptr) ? found->second : nullptr;
		const std::shared_ptr<GLframework::Light> light =
			lightComponent != nullptr ? lightComponent->getLight() : nullptr;
		if (light == nullptr)
		{
			slot.reason = "missing-light";
			stats.slots.push_back(slot);
			continue;
		}
		if (directionalRow)
		{
			const std::shared_ptr<GLframework::DirectionalLight> directional =
				std::dynamic_pointer_cast<GLframework::DirectionalLight>(light);
			if (!directional)
			{
				slot.reason = "type-mismatch";
				stats.slots.push_back(slot);
				continue;
			}
			if (activeDirectional)
			{
				slot.reason = "occupied-by-" + std::to_string(stats.activeDirectionalId);
				stats.slots.push_back(slot);
				continue;
			}
			activeDirectional = directional;
			stats.activeDirectionalId = row->id;
			slot.active = true;
		}
		else
		{
			const std::shared_ptr<GLframework::PointLight> point =
				std::dynamic_pointer_cast<GLframework::PointLight>(light);
			if (!point)
			{
				slot.reason = "type-mismatch";
				stats.slots.push_back(slot);
				continue;
			}
			if (static_cast<int>(activePointLights.size()) >= stats.pointCapacity)
			{
				slot.reason = "capacity-exceeded";
				stats.slots.push_back(slot);
				continue;
			}
			activePointLights.push_back(point);
			stats.activePointIds.push_back(row->id);
			slot.active = true;
		}
		stats.slots.push_back(slot);
	}

	if (activeDirectional)
	{
		cameraLights.dirLight = activeDirectional;
		stats.directionalFromDocument = true;
	}
	else
	{
		stats.activeDirectionalId = 0;
		stats.directionalFromDocument = false;
		if (cameraLights.defaultDirLight != nullptr)
		{
			cameraLights.dirLight = cameraLights.defaultDirLight;
		}
	}
	if (!activePointLights.empty())
	{
		cameraLights.pointLights = std::move(activePointLights);
		stats.pointLightsFromDocument = true;
	}
	else
	{
		cameraLights.pointLights = cameraLights.defaultPointLights;
		stats.pointLightsFromDocument = false;
	}
	stats.diagnostic = describeDocumentLightProjection(stats);
	if (outStats != nullptr)
	{
		*outStats = stats;
	}
	return true;
}

bool GL_RUNTIME::projectCommittedRenderState(
	GLframework::AppRuntimeContext& context,
	const GLengine::Serialization::SceneAsset& asset,
	GLengine::World* world,
	DocumentLightProjectionStats* outLights
)
{
	// A07: the render inputs are recomputed from the committed document rows and
	// the committed World components every time this runs. Real commands modify
	// the World; nothing here reads pending Inspector drafts, so an uncommitted
	// edit never reaches the render slots, and once a command (or undo/redo)
	// lands in the World the very next frame renders from the new state instead
	// of waiting for a save.
	applyDocumentLights(asset, context, world, outLights);

	// Camera: only mirror the bound, unparented row's live pose. Rebinding and
	// the overview reset stay with applyDocumentCamera() (document open/reload),
	// so per-frame projection never changes which row the viewport follows and
	// never moves the view while browsing an unbound document.
	Camera* camera = context.cameraLights.camera;
	if (camera == nullptr)
	{
		return true;
	}
	const GLengine::Serialization::SceneAssetCamera* bound = findBoundCameraRow(asset, context);
	if (bound == nullptr || !cameraRowDrivesViewportPose(*bound))
	{
		return true;
	}
	camera->mPosition = glm::vec3(bound->position.x, bound->position.y, bound->position.z);
	camera->mUp = glm::vec3(bound->up.x, bound->up.y, bound->up.z);
	camera->mRight = glm::vec3(bound->right.x, bound->right.y, bound->right.z);
	if (auto* perspective = dynamic_cast<PerspectiveCamera*>(camera))
	{
		perspective->setFovy(bound->fov > 0.0f ? bound->fov : kDefaultCameraFov);
		perspective->mNear = bound->nearClip > 0.0f ? bound->nearClip : kDefaultCameraNear;
		perspective->mFar = bound->farClip > 0.0f ? bound->farClip : kDefaultCameraFar;
	}
	return true;
}

bool GL_RUNTIME::applyEditorCommittedRenderState(
	GLframework::AppRuntimeContext& context,
	const GLengine::Serialization::SceneAsset& asset,
	GLengine::World* world,
	DocumentLightProjectionStats* outLights
)
{
	return projectCommittedRenderState(context, asset, world, outLights);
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
	// W6: the camera/light projection is planned and applied by the transaction
	// itself (after the swap, inside the same commit); the reload no longer
	// applies it a second time on top of the committed state.
	stats.cameraPlanned = transactionStats.cameraPlanned;
	stats.lightsPlanned = transactionStats.lightsPlanned;
	stats.cameraApplied = transactionStats.cameraApplied;
	stats.lightsApplied = transactionStats.lightsApplied;
	stats.activeDirectionalId = transactionStats.activeDirectionalId;
	stats.activePointIds = transactionStats.activePointIds;
	stats.committedWithWarning = transactionStats.committedWithWarning;
	stats.quarantineRequired = transactionStats.quarantineRequired;
	stats.staleRejected = transactionStats.staleRejected;
	stats.duplicateCommit = transactionStats.duplicateCommit;
	stats.warning = transactionStats.warning;
	stats.ok = true;
	return stats;
}

namespace
{
	GL_RUNTIME::EditorReloadVerificationHooks gEditorReloadVerificationHooks{};

	std::uint64_t editorSessionStateRevision(const GL_RUNTIME::EditorSessionHistorySource& session)
	{
		std::uint64_t revision = 1;
		if (session.commands != nullptr) revision += session.commands->getStateRevision();
		if (session.transactions != nullptr) revision += session.transactions->getStateRevision();
		return revision;
	}

	std::uint64_t editorSessionOperationSerial(const GL_RUNTIME::EditorSessionHistorySource& session)
	{
		std::uint64_t serial = 0;
		if (session.commands != nullptr) serial += session.commands->getOperationSerial();
		if (session.transactions != nullptr) serial += session.transactions->getOperationSerial();
		return serial;
	}
}

void GL_RUNTIME::setEditorReloadVerificationHooks(GL_RUNTIME::EditorReloadVerificationHooks hooks)
{
	gEditorReloadVerificationHooks = std::move(hooks);
}

GL_RUNTIME::EditorReloadVerificationHooks& GL_RUNTIME::editorReloadVerificationHooks()
{
	return gEditorReloadVerificationHooks;
}

GL_RUNTIME::SceneDocumentReloadStats GL_RUNTIME::reloadEditorSceneFromDocument(
	GLframework::AppRuntimeContext& context,
	const GLengine::Serialization::SceneAsset& asset,
	const EditorSessionHistorySource& session,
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

	// A02: two-zone reload with a live session stamp. The expected stamp is
	// recorded at prepare (generation + both edit histories) and validated at
	// commit; any edit/undo/replace between the two rejects the candidate as
	// StaleCommit and leaves the previous session untouched.
	ReloadTransaction transaction(context, LoadPolicy::EditorStrict);
	transaction.setSessionStampProvider([&session]()
	{
		return SceneSessionStamp{
			GL_EDITOR::sharedDocumentGeneration(),
			editorSessionStateRevision(session),
			editorSessionOperationSerial(session)
		};
	});
	if (session.selection != nullptr)
	{
		GL_EDITOR::SelectionContext* selection = session.selection;
		transaction.setGenerationAdvancedCallback([selection](std::uint64_t generation)
		{
			// A02: the selection generation follows the new document generation
			// before endPlay/beginPlay run, so lifecycle observers never see an
			// old selection bound to the new World.
			GL_EDITOR::setSelectionGeneration(*selection, generation);
		});
	}
	EditorReloadVerificationHooks& hooks = gEditorReloadVerificationHooks;
	if (hooks.lifecycle)
	{
		transaction.setLifecycleObserver(hooks.lifecycle);
	}
	if (hooks.afterPrepare)
	{
		transaction.setAfterPrepareHookForVerification(hooks.afterPrepare);
	}
	if (!transaction.prepare(asset, replaceRenderScene))
	{
		stats.error = transaction.stats().error;
		return stats;
	}
	if (!transaction.commit())
	{
		stats.error = transaction.stats().error;
		stats.staleRejected = transaction.stats().staleRejected;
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
	stats.cameraPlanned = transactionStats.cameraPlanned;
	stats.lightsPlanned = transactionStats.lightsPlanned;
	stats.cameraApplied = transactionStats.cameraApplied;
	stats.lightsApplied = transactionStats.lightsApplied;
	stats.activeDirectionalId = transactionStats.activeDirectionalId;
	stats.activePointIds = transactionStats.activePointIds;
	stats.committedWithWarning = transactionStats.committedWithWarning;
	stats.quarantineRequired = transactionStats.quarantineRequired;
	stats.staleRejected = transactionStats.staleRejected;
	stats.duplicateCommit = transactionStats.duplicateCommit;
	stats.warning = transactionStats.warning;
	stats.ok = true;
	return stats;
}
