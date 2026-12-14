#include "WorldSceneBuilder.h"

#include <memory>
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

	void buildComponentRecursive(
		const SceneComponent& component,
		const std::shared_ptr<GLframework::Object>& parentObject,
		const std::shared_ptr<GLframework::Scene>& scene,
		std::unordered_set<const SceneComponent*>& visitedComponents,
		std::unordered_set<GLframework::Object*>& attachedObjects,
		GL_SCENE::WorldSceneBuildStats& stats)
	{
		if (!visitedComponents.insert(&component).second)
		{
			return;
		}

		++stats.visitedSceneComponents;
		if (dynamic_cast<const CameraComponent*>(&component) != nullptr)
		{
			++stats.cameraObjects;
		}

		const std::shared_ptr<GLframework::Object> currentObject = getSceneObject(component);
		if (currentObject && attachedObjects.insert(currentObject.get()).second)
		{
			// F2-7 (ADR-E020): the render mirror takes the component's absolute
			// world matrix instead of re-composing parent * local transforms on
			// its own side. The engine hierarchy is already authoritative, so
			// applying it again would double the parent transform; the mirror
			// also keeps shear intact because no TRS decomposition happens here.
			currentObject->setWorldMatrix(component.getWorldMatrix());
			if (parentObject)
			{
				parentObject->addChild(currentObject);
				++stats.attachedObjects;
			}
			else
			{
				scene->addChild(currentObject);
				++stats.rootObjects;
			}

			++stats.sceneObjects;
			classifySceneObject(currentObject, stats);
		}

		for (const SceneComponent* child : component.getChildren())
		{
			if (child == nullptr)
			{
				continue;
			}

			buildComponentRecursive(
				*child,
				// A component without a render object (an empty parent) must not
				// swallow the accumulated transform of its subtree: children are
				// attached to the nearest ancestor that does have an object, and
				// their own absolute world matrix already contains the empty
				// parent's transform.
				currentObject ? currentObject : parentObject,
				scene,
				visitedComponents,
				attachedObjects,
				stats);
		}
	}
}

GL_SCENE::WorldSceneBuildStats GL_SCENE::WorldSceneBuilder::build(
	const GLengine::World& world,
	const std::shared_ptr<GLframework::Scene>& scene)
{
	WorldSceneBuildStats stats{};
	const Level* level = world.getPersistentLevel();
	if (level == nullptr || !scene)
	{
		return stats;
	}

	std::unordered_set<const SceneComponent*> visitedComponents{};
	std::unordered_set<GLframework::Object*> attachedObjects{};
	for (const auto& actor : level->getActors())
	{
		if (!actor)
		{
			continue;
		}

		++stats.visitedActors;
		const SceneComponent* rootComponent = actor->getRootComponent();
		if (rootComponent == nullptr || rootComponent->getParent() != nullptr)
		{
			continue;
		}

		buildComponentRecursive(*rootComponent, nullptr, scene, visitedComponents, attachedObjects, stats);
	}

	return stats;
}
