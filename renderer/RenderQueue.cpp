#include "RenderQueue.h"

#include <algorithm>
#include <limits>

#include "camera/camera.h"
#include "framework/scene.h"
#include "materials/material.h"
#include "mesh/mesh.h"

using namespace GLframework;

namespace
{
	bool isPbrMesh(const std::shared_ptr<Mesh>& mesh)
	{
		const auto material = mesh ? mesh->getMaterial() : nullptr;
		const auto type = material ? material->getMaterialType() : MaterialType::PhongMaterial;

		return type == MaterialType::PBRMaterial
			|| type == MaterialType::PBRCelestialMaterial
			|| type == MaterialType::PBRInstancedMaterial;
	}

	bool isTransparentMesh(const std::shared_ptr<Mesh>& mesh)
	{
		const auto material = mesh ? mesh->getMaterial() : nullptr;
		return material && material->getColorBlendState();
	}
}

void RenderQueue::build(const std::shared_ptr<Scene>& scene, Camera* camera)
{
	static const std::vector<std::shared_ptr<Mesh>> noExtraMeshes;
	build(scene, camera, noExtraMeshes);
}

void RenderQueue::build(const std::shared_ptr<Scene>& scene, Camera* camera, const std::vector<std::shared_ptr<Mesh>>& extraOpaqueMeshes)
{
	clear();
	if (scene == nullptr && extraOpaqueMeshes.empty())
	{
		return;
	}

	const VisibilityView view = camera
		? VisibilityView(camera->getProjectionMatrix() * camera->getViewMatrix())
		: VisibilityView{};
	if (scene != nullptr)
	{
		projectObject(scene, view);
	}
	// C7: VFX attachment meshes are frame-local opaque draw entries. They are
	// merged before the camera grouping (after scene objects) and get the same
	// visibility test and PBR / legacy classification, but they are never
	// shadow candidates and transparent extras are rejected.
	for (const auto& mesh : extraOpaqueMeshes)
	{
		enqueueExtra(mesh, view);
	}

	sortTransparentObjects(camera, mTransparentObjects);
	sortTransparentObjects(camera, mLegacyTransparentObjects);
	sortTransparentObjects(camera, mPbrTransparentObjects);
}

void RenderQueue::clear()
{
	mVisibility = {};
	mShadowCandidates.clear();
	mExtraOpaqueObjects.clear();
	mOpacityObjects.clear();
	mTransparentObjects.clear();
	mLegacyOpacityObjects.clear();
	mLegacyTransparentObjects.clear();
	mPbrOpacityObjects.clear();
	mPbrTransparentObjects.clear();
}

const std::vector<std::shared_ptr<Mesh>>& RenderQueue::getOpacityObjects() const
{
	return mOpacityObjects;
}

const std::vector<std::shared_ptr<Mesh>>& RenderQueue::getTransparentObjects() const
{
	return mTransparentObjects;
}

const std::vector<std::shared_ptr<Mesh>>& RenderQueue::getLegacyOpacityObjects() const
{
	return mLegacyOpacityObjects;
}

const std::vector<std::shared_ptr<Mesh>>& RenderQueue::getLegacyTransparentObjects() const
{
	return mLegacyTransparentObjects;
}

const std::vector<std::shared_ptr<Mesh>>& RenderQueue::getPbrOpacityObjects() const
{
	return mPbrOpacityObjects;
}

const std::vector<std::shared_ptr<Mesh>>& RenderQueue::getPbrTransparentObjects() const
{
	return mPbrTransparentObjects;
}

void RenderQueue::projectObject(const std::shared_ptr<Object>& object, const VisibilityView& view)
{
	if (object->getType() == ObjectType::Mesh || object->getType() == ObjectType::InstancedMesh)
	{
		enqueue(std::static_pointer_cast<Mesh>(object), view);
	}
	// A mesh bound does not cover its children.
	for (const auto& child : object->childrenView())
	{
		projectObject(child, view);
	}
}

void RenderQueue::enqueue(const std::shared_ptr<Mesh>& mesh, const VisibilityView& view)
{
	const bool transparent = isTransparentMesh(mesh);
	if (!transparent)
	{
		mShadowCandidates.push_back(mesh);
	}
	if (!view.visible(*mesh, &mVisibility))
	{
		return;
	}
	const bool pbr = isPbrMesh(mesh);
	if (transparent)
	{
		mTransparentObjects.push_back(mesh);
		(pbr ? mPbrTransparentObjects : mLegacyTransparentObjects).push_back(mesh);
	}
	else
	{
		mOpacityObjects.push_back(mesh);
		(pbr ? mPbrOpacityObjects : mLegacyOpacityObjects).push_back(mesh);
	}
}

void RenderQueue::enqueueExtra(const std::shared_ptr<Mesh>& mesh, const VisibilityView& view)
{
	if (mesh == nullptr)
	{
		return;
	}
	// The extra list only accepts opaque, non-shadow temporary meshes. A
	// transparent or missing-material mesh is rejected and counted as a
	// visibility rejection so callers can audit it.
	if (mesh->getMaterial() == nullptr || isTransparentMesh(mesh))
	{
		++mVisibility.rejected;
		return;
	}
	if (!view.visible(*mesh, &mVisibility))
	{
		return;
	}
	const bool pbr = isPbrMesh(mesh);
	mExtraOpaqueObjects.push_back(mesh);
	mOpacityObjects.push_back(mesh);
	(pbr ? mPbrOpacityObjects : mLegacyOpacityObjects).push_back(mesh);
}

void RenderQueue::sortTransparentObjects(Camera* camera, std::vector<std::shared_ptr<Mesh>>& objects)
{
	if (camera == nullptr || objects.size() < 2)
	{
		return;
	}

	// OPT-07 + OPT-13: the old comparator called camera->getViewMatrix() (a
	// full glm::lookAt) plus two mesh getModelMatrix() calls on every
	// comparison, i.e. O(n log n) redundant matrix work per transparent queue.
	// Fetch the (cached) view matrix once per queue and precompute each mesh's
	// camera-space z once (decorate-sort-undecorate). The key expression is
	// exactly the previous one, in the same evaluation order, so the sort keys
	// are bit-identical to the uncached comparator's values. std::sort is kept
	// (not stable_sort) so ordering semantics for equal depths are unchanged:
	// the comparator compares only the precomputed z values, in the same
	// initial traversal order as before.
	const glm::mat4 viewMatrix = camera->getViewMatrix();

	struct TransparentSortEntry
	{
		float cameraSpaceZ;
		std::shared_ptr<Mesh> mesh;
	};

	std::vector<TransparentSortEntry> entries;
	entries.reserve(objects.size());
	for (const auto& mesh : objects)
	{
		const auto worldPosition = mesh->getModelMatrix() * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
		const auto cameraPosition = viewMatrix * worldPosition;
		entries.push_back(TransparentSortEntry{ cameraPosition.z, mesh });
	}

	std::sort(
		entries.begin(),
		entries.end(),
		[](const TransparentSortEntry& a, const TransparentSortEntry& b)
		{
			return a.cameraSpaceZ < b.cameraSpaceZ;
		}
	);

	for (std::size_t i = 0; i < objects.size(); ++i)
	{
		objects[i] = std::move(entries[i].mesh);
	}
}
