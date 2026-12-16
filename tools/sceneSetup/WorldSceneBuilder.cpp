#include "WorldSceneBuilder.h"

#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <unordered_set>

#include "../../engine/Actor.h"
#include "../../engine/ActorAdapters.h"
#include "../../engine/ActorComponent.h"
#include "../../engine/Level.h"
#include "../../engine/SceneComponent.h"
#include "../../engine/Transform.h"
#include "../../engine/World.h"
#include "../../engine/WorldLegacySceneExporter.h"
#include "../../framework/object.h"
#include "../../framework/scene.h"
#include "../../light/light.h"
#include "../../mesh/mesh.h"

using namespace GLengine;

namespace
{
	// The render object a SceneComponent contributes to the Scene graph. A
	// camera has no render object: Camera does not derive from Object, so it is
	// counted and skipped here (the render camera is a renderer parameter).
	std::shared_ptr<GLframework::Object> getSceneObject(const SceneComponent& component)
	{
		if (const auto* meshComponent = dynamic_cast<const MeshComponent*>(&component))
		{
			return std::static_pointer_cast<GLframework::Object>(meshComponent->getMesh());
		}
		if (const auto* lightComponent = dynamic_cast<const LightComponent*>(&component))
		{
			return std::static_pointer_cast<GLframework::Object>(lightComponent->getLight());
		}
		if (const auto* legacyComponent = dynamic_cast<const LegacyObjectComponent*>(&component))
		{
			return legacyComponent->getObject();
		}

		return nullptr;
	}

	void classifySceneObject(
		const std::shared_ptr<GLframework::Object>& object,
		GL_SCENE::WorldSceneBuildStats& stats)
	{
		if (!object)
		{
			return;
		}

		switch (object->getType())
		{
		case GLframework::ObjectType::Mesh:
		case GLframework::ObjectType::InstancedMesh:
			++stats.meshObjects;
			break;
		case GLframework::ObjectType::Light:
			++stats.lightObjects;
			break;
		default:
			++stats.legacyObjects;
			break;
		}
	}

	std::atomic<std::uint64_t> gWorldProjectionVersion{ 0 };
	std::atomic<std::uint64_t> gWorldProjectionStageCount{ 0 };
	std::atomic<std::uint64_t> gWorldProjectionPublishCount{ 0 };

	// W3: the one walker that turns the engine World into projection nodes. Both
	// the full build and any candidate go through here, and the render Scene is
	// only written later by publishWorldProjection.
	//
	// Semantics kept from the pre-W3 builder:
	//  - a component without a render object (empty parent, camera) never
	//    swallows the accumulated transform: children attach to the nearest
	//    rendered ancestor and still receive their own absolute matrix;
	//  - a render object contributed twice is published once (first owner);
	//  - cameras are counted, never attached.
	struct ProjectionStageWalker
	{
		const GL_SCENE::WorldProjectionStageOptions& options;
		GL_SCENE::WorldProjectionStageResult& result;
		std::unordered_set<const SceneComponent*> visitedComponents{};
		std::unordered_map<const GLframework::Object*, std::string> objectOwnerKey{};

		void visit(const SceneComponent& component, const std::string& parentKey)
		{
			if (!result.ok || !visitedComponents.insert(&component).second)
			{
				return;
			}

			++result.visitedSceneComponents;
			if (dynamic_cast<const CameraComponent*>(&component) != nullptr)
			{
				++result.cameraObjects;
			}

			const std::shared_ptr<GLframework::Object> currentObject = getSceneObject(component);
			std::string childParentKey = parentKey;
			if (currentObject)
			{
				const auto existingOwner = objectOwnerKey.find(currentObject.get());
				if (existingOwner == objectOwnerKey.end())
				{
					const int order = static_cast<int>(result.nodes.size());
					if (options.failAtNode >= 0 && order == options.failAtNode)
					{
						result.ok = false;
						result.error = "injected projection fault at node " + std::to_string(order);
						return;
					}

					std::string baseKey = component.getPersistentId();
					if (baseKey.empty())
					{
						baseKey = "component:" + component.getName();
					}
					std::string key = baseKey;
					int suffix = 1;
					while (result.nodeIndex.find(key) != result.nodeIndex.end())
					{
						key = baseKey + "#" + std::to_string(++suffix);
					}
					if (suffix > 1)
					{
						++result.duplicateKeys;
					}

					GL_SCENE::WorldProjectionNode node{};
					node.key = key;
					node.parentKey = parentKey;
					node.worldMatrix = component.getWorldMatrix();
					node.object = currentObject;
					const std::size_t index = result.nodes.size();
					result.nodeIndex.emplace(key, index);
					result.nodes.push_back(std::move(node));
					objectOwnerKey.emplace(currentObject.get(), key);
					childParentKey = key;
				}
				else
				{
					// Same render object reached twice: it stays owned by the
					// first key, and its subtree attaches under that owner.
					childParentKey = existingOwner->second;
				}
			}

			for (const SceneComponent* child : component.getChildren())
			{
				if (child == nullptr)
				{
					continue;
				}
				visit(*child, childParentKey);
				if (!result.ok)
				{
					return;
				}
			}
		}
	};
}

std::uint64_t GL_SCENE::worldProjectionVersion()
{
	return gWorldProjectionVersion.load(std::memory_order_relaxed);
}

std::uint64_t GL_SCENE::worldProjectionStageCount()
{
	return gWorldProjectionStageCount.load(std::memory_order_relaxed);
}

std::uint64_t GL_SCENE::worldProjectionPublishCount()
{
	return gWorldProjectionPublishCount.load(std::memory_order_relaxed);
}

void GL_SCENE::resetWorldProjectionCounters()
{
	gWorldProjectionStageCount.store(0, std::memory_order_relaxed);
	gWorldProjectionPublishCount.store(0, std::memory_order_relaxed);
}

GL_SCENE::WorldProjectionStageResult GL_SCENE::stageWorldProjection(
	const GLengine::World& world,
	const WorldProjectionStageOptions& options)
{
	gWorldProjectionStageCount.fetch_add(1, std::memory_order_relaxed);
	// A stage starts valid: the walker clears ok (with an error) only when it
	// aborts, and publishWorldProjection relies on that flag. A default-made
	// result stays not-ok so an un-staged value can never be published.
	WorldProjectionStageResult result{};
	result.ok = true;
	const Level* level = world.getPersistentLevel();
	if (level == nullptr)
	{
		return result;
	}

	ProjectionStageWalker walker{ options, result };
	for (const auto& actor : level->getActors())
	{
		if (!actor)
		{
			continue;
		}

		++result.visitedActors;
		const SceneComponent* rootComponent = actor->getRootComponent();
		if (rootComponent == nullptr || rootComponent->getParent() != nullptr)
		{
			continue;
		}

		walker.visit(*rootComponent, std::string{});
		if (!result.ok)
		{
			return result;
		}
	}

	result.ok = true;
	return result;
}

bool GL_SCENE::publishWorldProjection(
	const WorldProjectionStageResult& staged,
	const std::shared_ptr<GLframework::Scene>& scene,
	WorldSceneBuildStats* stats,
	std::string* error)
{
	const auto fail = [error](const std::string& message)
	{
		if (error != nullptr)
		{
			*error = message;
		}
		return false;
	};

	if (!staged.ok)
	{
		return fail(staged.error.empty() ? std::string("projection stage failed") : staged.error);
	}
	if (!scene)
	{
		return fail("render scene is unavailable");
	}

	// ---- validation zone: nothing below mutates before every check passed ----
	const std::shared_ptr<GLframework::Object> sceneAsObject = scene;
	for (std::size_t i = 0; i < staged.nodes.size(); ++i)
	{
		const WorldProjectionNode& node = staged.nodes[i];
		if (!node.object)
		{
			return fail("projection node has no render object: " + node.key);
		}

		std::shared_ptr<GLframework::Object> expectedParent = sceneAsObject;
		if (!node.parentKey.empty())
		{
			const auto parent = staged.nodeIndex.find(node.parentKey);
			if (parent == staged.nodeIndex.end() || parent->second >= staged.nodes.size())
			{
				return fail("projection node parent is missing: " + node.key + " -> " + node.parentKey);
			}
			if (parent->second >= i)
			{
				return fail("projection parent is not staged before its child: " + node.key);
			}
			expectedParent = staged.nodes[parent->second].object;
			if (!expectedParent)
			{
				return fail("projection parent has no render object: " + node.parentKey);
			}
		}

		// A render object owned by another parent must never be silently
		// re-parented. W3: a parent change inside THIS projection (a subtree
		// reparent) is allowed when the old parent is the target scene or a
		// node of the same candidate; the publish zone detaches it before
		// attaching it to its new parent. Any other parent (for example an
		// older scene that is still alive, or a foreign node) is rejected.
		const std::shared_ptr<GLframework::Object> existingParent = node.object->getParent();
		if (existingParent && existingParent != expectedParent)
		{
			bool sameProjection = existingParent == sceneAsObject;
			for (std::size_t j = 0; !sameProjection && j < staged.nodes.size(); ++j)
			{
				sameProjection = staged.nodes[j].object == existingParent;
			}
			if (!sameProjection)
			{
				return fail("render object is already attached to another parent: " + node.key);
			}
		}
	}

	// The key graph must be acyclic. The visit order check above already rejects
	// parent-after-child, this walk also catches malformed hand-built results.
	{
		std::map<std::string, std::string> parentOf{};
		for (const WorldProjectionNode& node : staged.nodes)
		{
			parentOf[node.key] = node.parentKey;
		}
		for (const auto& entry : parentOf)
		{
			std::string cursor = entry.second;
			std::size_t steps = 0;
			while (!cursor.empty())
			{
				if (cursor == entry.first)
				{
					return fail("projection key graph has a cycle at: " + entry.first);
				}
				const auto next = parentOf.find(cursor);
				if (next == parentOf.end())
				{
					break;
				}
				cursor = next->second;
				if (++steps > parentOf.size())
				{
					return fail("projection key graph is malformed at: " + entry.first);
				}
			}
		}
	}

	// ---- publish zone: validation passed; only pointer moves and writes ----
	WorldSceneBuildStats published{};
	published.visitedActors = staged.visitedActors;
	published.visitedSceneComponents = staged.visitedSceneComponents;
	published.cameraObjects = staged.cameraObjects;
	for (const WorldProjectionNode& node : staged.nodes)
	{
		node.object->setWorldMatrix(node.worldMatrix);
		std::shared_ptr<GLframework::Object> parentObject{};
		if (!node.parentKey.empty())
		{
			parentObject = staged.nodes[staged.nodeIndex.at(node.parentKey)].object;
		}
		const std::shared_ptr<GLframework::Object> expectedParent = parentObject ? parentObject : sceneAsObject;
		const std::shared_ptr<GLframework::Object> currentParent = node.object->getParent();
		// W3: reparent inside the same projection: detach from the old parent
		// (the target scene or a staged node) before attaching to the new one.
		if (currentParent && currentParent != expectedParent)
		{
			currentParent->removeChild(node.object);
		}
		if (parentObject)
		{
			// addChild is a no-op when the object is already a child of this
			// same parent (republish of an unchanged slot).
			parentObject->addChild(node.object);
			++published.attachedObjects;
		}
		else
		{
			scene->addChild(node.object);
			++published.rootObjects;
		}
		++published.sceneObjects;
		classifySceneObject(node.object, published);
	}

	if (stats != nullptr)
	{
		*stats = published;
	}
	gWorldProjectionVersion.fetch_add(1, std::memory_order_relaxed);
	gWorldProjectionPublishCount.fetch_add(1, std::memory_order_relaxed);
	return true;
}

GL_SCENE::WorldProjectionSnapshot GL_SCENE::snapshotWorldProjection(
	const WorldProjectionStageResult& staged)
{
	WorldProjectionSnapshot snapshot{};
	for (const WorldProjectionNode& node : staged.nodes)
	{
		WorldProjectionSnapshot::Entry entry{};
		entry.parentKey = node.parentKey;
		entry.worldMatrix = node.worldMatrix;
		entry.resource = reinterpret_cast<std::uintptr_t>(node.object.get());
		snapshot.nodes[node.key] = entry;
	}
	return snapshot;
}

GL_SCENE::WorldProjectionDiff GL_SCENE::compareWorldProjectionSnapshots(
	const WorldProjectionSnapshot& lhs,
	const WorldProjectionSnapshot& rhs,
	float tolerance)
{
	WorldProjectionDiff diff{};
	const auto matrixNear = [tolerance](const glm::mat4& a, const glm::mat4& b)
	{
		for (int column = 0; column < 4; ++column)
		{
			for (int row = 0; row < 4; ++row)
			{
				if (!(std::fabs(a[column][row] - b[column][row]) <= tolerance))
				{
					return false;
				}
			}
		}
		return true;
	};

	for (const auto& item : lhs.nodes)
	{
		const auto other = rhs.nodes.find(item.first);
		if (other == rhs.nodes.end())
		{
			diff.same = false;
			++diff.missing;
			continue;
		}
		++diff.compared;
		if (item.second.parentKey != other->second.parentKey)
		{
			diff.same = false;
			++diff.parentMismatch;
		}
		if (item.second.resource != other->second.resource)
		{
			diff.same = false;
			++diff.resourceMismatch;
		}
		if (!matrixNear(item.second.worldMatrix, other->second.worldMatrix))
		{
			diff.same = false;
			++diff.matrixMismatch;
		}
	}
	for (const auto& item : rhs.nodes)
	{
		if (lhs.nodes.find(item.first) == lhs.nodes.end())
		{
			diff.same = false;
			++diff.missing;
		}
	}
	return diff;
}

GL_SCENE::WorldSceneBuildStats GL_SCENE::WorldSceneBuilder::build(
	const GLengine::World& world,
	const std::shared_ptr<GLframework::Scene>& scene)
{
	WorldSceneBuildStats stats{};
	if (!scene)
	{
		return stats;
	}

	const WorldProjectionStageResult staged = stageWorldProjection(world);
	if (!staged.ok)
	{
		return stats;
	}

	std::string error;
	if (!publishWorldProjection(staged, scene, &stats, &error))
	{
		return WorldSceneBuildStats{};
	}

	return stats;
}
