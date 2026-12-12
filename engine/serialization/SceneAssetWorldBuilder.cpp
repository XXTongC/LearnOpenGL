#include "engine/serialization/SceneAssetWorldBuilder.h"

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <utility>

#include "../../camera/camera.h"
#include "../../camera/perspectivecamera.h"
#include "../../light/directionalLight.h"
#include "../../light/pointLight.h"
#include "../../materials/pbrMaterial/PBRMaterial.h"
#include "../../mesh/mesh.h"
#include "../../renderer/renderer.h"
#include "engine/Actor.h"
#include "engine/ActorAdapters.h"
#include "engine/Level.h"
#include "engine/SceneComponent.h"
#include "engine/World.h"

namespace
{
	using GLengine::Level;
	using GLengine::SceneComponent;
	using GLengine::Transform;
	using GLengine::Vector3;
	using GLengine::Serialization::SceneAsset;
	using GLengine::Serialization::SceneAssetBuildContext;
	using GLengine::Serialization::SceneAssetBuildStats;
	using GLengine::Serialization::SceneAssetCamera;
	using GLengine::Serialization::SceneAssetGeometry;
	using GLengine::Serialization::SceneAssetLight;
	using GLengine::Serialization::SceneAssetMaterial;
	using GLengine::Serialization::SceneAssetObject;

	bool fail(std::string* error, const std::string& message)
	{
		if (error != nullptr)
		{
			*error = message;
		}
		return false;
	}

	glm::vec3 toGlm(const Vector3& value)
	{
		return glm::vec3(value.x, value.y, value.z);
	}

	Transform makeTransform(const Vector3& location, const Vector3& rotation, const Vector3& scale)
	{
		Transform transform{};
		transform.location = location;
		transform.rotation = rotation;
		transform.scale = scale;
		return transform;
	}

	Transform makeTransform(const Vector3& location, const Vector3& rotation)
	{
		return makeTransform(location, rotation, Vector3{ 1.0f, 1.0f, 1.0f });
	}

	Transform makeTransform(const Vector3& location)
	{
		return makeTransform(location, Vector3{ 0.0f, 0.0f, 0.0f });
	}

	const SceneAssetGeometry* findGeometry(const SceneAsset& asset, int id)
	{
		for (const SceneAssetGeometry& geometry : asset.geometries)
		{
			if (geometry.id == id)
			{
				return &geometry;
			}
		}
		return nullptr;
	}

	const SceneAssetMaterial* findMaterial(const SceneAsset& asset, int id)
	{
		for (const SceneAssetMaterial& material : asset.materials)
		{
			if (material.id == id)
			{
				return &material;
			}
		}
		return nullptr;
	}

	// Only the PBR surface/IBL fields exist as document parameters today; any
	// other parameter stays in the bag and is ignored here on purpose (the
	// material classes it would bind to are P2 work).
	std::shared_ptr<GLframework::PBRMaterial> createMaterial(const SceneAssetMaterial* source)
	{
		auto material = std::make_shared<GLframework::PBRMaterial>();
		GLframework::PBRSurfaceInput surface{};
		GLframework::PBRIblInput ibl{};
		if (source != nullptr)
		{
			Vector3 albedo{ 1.0f, 1.0f, 1.0f };
			if (source->parameters.getVec3("albedo", &albedo))
			{
				surface.albedo = toGlm(albedo);
			}
			Vector3 emissive{ 0.0f, 0.0f, 0.0f };
			if (!source->parameters.getVec3("emissiveColor", &emissive))
			{
				source->parameters.getVec3("emissive", &emissive);
			}
			surface.emissiveColor = toGlm(emissive);
			source->parameters.getFloat("metallic", &surface.metallic);
			source->parameters.getFloat("roughness", &surface.roughness);
			source->parameters.getFloat("ao", &surface.ao);
			source->parameters.getFloat("emissiveIntensity", &surface.emissiveIntensity);
			source->parameters.getBool("useIbl", &ibl.useIbl);
			source->parameters.getFloat("iblDiffuseStrength", &ibl.diffuseStrength);
			source->parameters.getFloat("iblSpecularStrength", &ibl.specularStrength);
		}
		material->setSurface(surface);
		material->setIbl(ibl);
		if (source != nullptr && !source->name.empty())
		{
			material->setName(source->name);
		}
		return material;
	}

	// Rebuilds geometry from its factory recipe and binds a PBR material. Any
	// missing piece (no renderer, unknown geometry reference, load-only mesh)
	// returns nullptr so the caller can fall back to a plain object and count the
	// skip instead of dropping the node from the hierarchy.
	std::shared_ptr<GLframework::Mesh> createMesh(
		const SceneAsset& asset,
		const SceneAssetObject& source,
		const SceneAssetBuildContext& context)
	{
		if (context.renderer == nullptr)
		{
			return nullptr;
		}
		const SceneAssetGeometry* geometrySource = findGeometry(asset, source.geometry);
		if (geometrySource == nullptr)
		{
			return nullptr;
		}
		const std::shared_ptr<GLframework::Shader> shader =
			context.renderer->getShader(GLframework::MaterialType::PBRMaterial);
		if (!shader)
		{
			return nullptr;
		}
		const std::shared_ptr<GLframework::Geometry> geometry = geometrySource->source.rebuild(shader);
		if (!geometry)
		{
			return nullptr;
		}
		const std::shared_ptr<GLframework::PBRMaterial> material = createMaterial(findMaterial(asset, source.material));
		auto mesh = std::make_shared<GLframework::Mesh>(geometry, material);
		if (!source.name.empty())
		{
			mesh->setName(source.name);
		}
		return mesh;
	}

	std::shared_ptr<GLframework::Light> createLight(const SceneAssetLight& source)
	{
		std::shared_ptr<GLframework::Light> light;
		if (source.className == "PointLight")
		{
			auto point = std::make_shared<GLframework::PointLight>();
			point->setK(source.k2, source.k1, source.k0);
			light = point;
		}
		else if (source.className == "DirectionalLight")
		{
			light = std::make_shared<GLframework::DirectionalLight>();
		}
		else
		{
			return nullptr;
		}
		light->setColor(toGlm(source.color));
		light->setIntensity(source.intensity);
		light->setSpecularIntensity(source.specularIntensity);
		light->setCastShadow(source.castShadow);
		return light;
	}

	std::shared_ptr<Camera> createCamera(const SceneAssetCamera& source)
	{
		if (source.className != "PerspectiveCamera" && source.className != "Camera")
		{
			return nullptr;
		}
		std::shared_ptr<Camera> camera;
		if (source.className == "PerspectiveCamera")
		{
			// Construct through the projection-only overload so the defaults are
			// explicit; setAspect() in this build is a no-op, the field is read
			// directly by getProjectionMatrix().
			const float fov = source.fov > 0.0f ? source.fov : 45.0f;
			const float aspect = source.aspect > 0.0f ? source.aspect : (16.0f / 9.0f);
			camera = std::make_shared<PerspectiveCamera>(fov, aspect, source.nearClip, source.farClip);
		}
		else
		{
			camera = std::make_shared<Camera>();
		}
		camera->mPosition = toGlm(source.position);
		camera->mUp = toGlm(source.up);
		camera->mRight = toGlm(source.right);
		camera->mNear = source.nearClip;
		camera->mFar = source.farClip;
		return camera;
	}

	// Walks the declared parent chain; both a self reference and a longer loop
	// come back as a cycle. Missing parents are reported by the caller so this
	// only has to terminate.
	bool hasParentCycle(const std::map<int, int>& parents, int id)
	{
		std::set<int> visited;
		int current = id;
		while (current != 0)
		{
			if (!visited.insert(current).second)
			{
				return true;
			}
			const auto it = parents.find(current);
			if (it == parents.end())
			{
				return false;
			}
			current = it->second;
		}
		return false;
	}
}

namespace GLengine
{
	namespace Serialization
	{
		bool SceneAssetBuildStats::operator==(const SceneAssetBuildStats& other) const
		{
			return actorsCreated == other.actorsCreated
				&& componentsCreated == other.componentsCreated
				&& roots == other.roots
				&& parentLinks == other.parentLinks
				&& meshesCreated == other.meshesCreated
				&& skippedMeshes == other.skippedMeshes
				&& lightsCreated == other.lightsCreated
				&& unsupportedLights == other.unsupportedLights
				&& camerasCreated == other.camerasCreated
				&& unsupportedCameras == other.unsupportedCameras
				&& unsupportedObjects == other.unsupportedObjects
				&& unsupportedClasses == other.unsupportedClasses;
		}

		bool SceneAssetWorldBuilder::build(
			const SceneAsset& asset,
			World& world,
			SceneAssetBuildStats* stats,
			std::string* error)
		{
			return build(asset, world, SceneAssetBuildContext{}, stats, error);
		}

		bool SceneAssetWorldBuilder::build(
			const SceneAsset& asset,
			World& world,
			const SceneAssetBuildContext& context,
			SceneAssetBuildStats* stats,
			std::string* error)
		{
			SceneAssetBuildStats local;
			// Replacing the persistent level is the only clear the engine offers
			// today (Level has no removeActor); it drops the previous scene with
			// all of its actors before the new one is spawned.
			Level& level = world.createPersistentLevel("Scene Asset");

			std::map<int, SceneComponent*> objectComponents;
			std::map<int, int> declaredParents;
			std::map<int, SceneComponent*> lightComponents;
			std::map<int, SceneComponent*> cameraComponents;

			// Pass 1: every object section becomes an actor with a scene root.
			for (const SceneAssetObject& source : asset.objects)
			{
				if (objectComponents.count(source.id) != 0)
				{
					return fail(error, "duplicate object id " + std::to_string(source.id));
				}
				const std::string actorName = source.name.empty() ? std::string("Object") : source.name;
				SceneComponent* component = nullptr;
				if (source.className == "Object" || source.className == "Actor")
				{
					Actor& actor = level.spawnActor<Actor>(actorName);
					component = &actor.createComponent<SceneComponent>(actorName + " Root");
					actor.setRootComponent(component);
				}
				else if (source.className == "Mesh" || source.className == "MeshActor")
				{
					const std::shared_ptr<GLframework::Mesh> mesh = createMesh(asset, source, context);
					if (mesh)
					{
						MeshActor& actor = level.spawnActor<MeshActor>(mesh, actorName);
						component = actor.getRootComponent();
						++local.meshesCreated;
					}
					else
					{
						// Downgrade instead of dropping the node: the hierarchy and
						// the transform still survive, only the mesh is missing.
						Actor& actor = level.spawnActor<Actor>(actorName);
						component = &actor.createComponent<SceneComponent>(actorName + " Root");
						actor.setRootComponent(component);
						++local.skippedMeshes;
					}
				}
				else
				{
					++local.unsupportedObjects;
					local.unsupportedClasses.push_back(source.className);
					continue;
				}
				if (component == nullptr)
				{
					return fail(error, "object " + std::to_string(source.id) + " has no root component");
				}
				component->setRelativeTransform(makeTransform(source.position, source.rotation, source.scale));
				objectComponents[source.id] = component;
				declaredParents[source.id] = source.parent;
				++local.actorsCreated;
				++local.componentsCreated;
			}

			for (const SceneAssetLight& source : asset.lights)
			{
				const std::shared_ptr<GLframework::Light> light = createLight(source);
				if (!light)
				{
					++local.unsupportedLights;
					local.unsupportedClasses.push_back("light:" + source.className);
					continue;
				}
				const std::string actorName = source.name.empty() ? source.className : source.name;
				LightActor& actor = level.spawnActor<LightActor>(light, actorName);
				SceneComponent* component = actor.getRootComponent();
				if (component == nullptr)
				{
					return fail(error, "light " + std::to_string(source.id) + " has no root component");
				}
				component->setRelativeTransform(makeTransform(source.position, source.rotation));
				lightComponents[source.id] = component;
				++local.actorsCreated;
				++local.componentsCreated;
				++local.lightsCreated;
			}

			for (const SceneAssetCamera& source : asset.cameras)
			{
				const std::shared_ptr<Camera> camera = createCamera(source);
				if (!camera)
				{
					++local.unsupportedCameras;
					local.unsupportedClasses.push_back("camera:" + source.className);
					continue;
				}
				const std::string actorName = source.name.empty() ? source.className : source.name;
				CameraActor& actor = level.spawnActor<CameraActor>(camera, actorName);
				SceneComponent* component = actor.getRootComponent();
				if (component == nullptr)
				{
					return fail(error, "camera " + std::to_string(source.id) + " has no root component");
				}
				component->setRelativeTransform(makeTransform(source.position));
				cameraComponents[source.id] = component;
				++local.actorsCreated;
				++local.componentsCreated;
				++local.camerasCreated;
			}

			// Pass 2: validate the whole graph before touching it, so a broken
			// document leaves the world exactly as pass 1 built it instead of
			// half-attached.
			for (const std::pair<const int, int>& entry : declaredParents)
			{
				if (entry.second == 0)
				{
					continue;
				}
				if (objectComponents.count(entry.second) == 0)
				{
					return fail(
						error,
						"object " + std::to_string(entry.first) + " references missing parent " + std::to_string(entry.second));
				}
				if (hasParentCycle(declaredParents, entry.first))
				{
					return fail(error, "object " + std::to_string(entry.first) + " is part of a parent cycle");
				}
			}
			for (const SceneAssetLight& source : asset.lights)
			{
				if (source.parent != 0 && objectComponents.count(source.parent) == 0)
				{
					return fail(
						error,
						"light " + std::to_string(source.id) + " references missing parent " + std::to_string(source.parent));
				}
			}
			for (const SceneAssetCamera& source : asset.cameras)
			{
				if (source.parent != 0 && objectComponents.count(source.parent) == 0)
				{
					return fail(
						error,
						"camera " + std::to_string(source.id) + " references missing parent " + std::to_string(source.parent));
				}
			}

			// Pass 3: attach. Every node whose parent is 0 (or absent) roots the
			// level, which is what the reported root count means.
			for (const SceneAssetObject& source : asset.objects)
			{
				const auto component = objectComponents.find(source.id);
				if (component == objectComponents.end())
				{
					continue; // unsupported class, already counted
				}
				if (source.parent == 0)
				{
					++local.roots;
					continue;
				}
				component->second->attachTo(objectComponents[source.parent]);
				++local.parentLinks;
			}
			for (const SceneAssetLight& source : asset.lights)
			{
				const auto component = lightComponents.find(source.id);
				if (component == lightComponents.end())
				{
					continue;
				}
				if (source.parent == 0)
				{
					++local.roots;
					continue;
				}
				component->second->attachTo(objectComponents[source.parent]);
				++local.parentLinks;
			}
			for (const SceneAssetCamera& source : asset.cameras)
			{
				const auto component = cameraComponents.find(source.id);
				if (component == cameraComponents.end())
				{
					continue;
				}
				if (source.parent == 0)
				{
					++local.roots;
					continue;
				}
				component->second->attachTo(objectComponents[source.parent]);
				++local.parentLinks;
			}

			if (stats != nullptr)
			{
				*stats = std::move(local);
			}
			return true;
		}

		SceneAssetPrepareResult prepareSceneFromAsset(
			const std::string& path,
			World& world,
			const SceneAssetBuildContext& context)
		{
			SceneAssetPrepareResult result;
			result.path = path;

			SceneAsset asset;
			std::string error;
			if (!SceneAsset::read(path, asset, &error))
			{
				result.error = error;
				return result;
			}
			result.loaded = true;
			result.objectCount = static_cast<std::size_t>(asset.objects.size());
			result.lightCount = static_cast<std::size_t>(asset.lights.size());
			result.cameraCount = static_cast<std::size_t>(asset.cameras.size());

			if (!SceneAssetWorldBuilder::build(asset, world, context, &result.stats, &error))
			{
				result.error = error;
				return result;
			}
			result.built = true;
			return result;
		}
	}
}
