#include "engine/serialization/SceneAssetWorldBuilder.h"

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <utility>

#include "../../camera/camera.h"
#include "../../camera/perspectivecamera.h"
#include "../../framework/texture.h"
#include "../../light/directionalLight.h"
#include "../../light/pointLight.h"
#include "../../materials/pbrMaterial/PBRMaterial.h"
#include "../../materials/phongMaterial.h"
#include "../../mesh/mesh.h"
#include "../../renderer/renderer.h"
#include "engine/AssetRegistry.h"
#include "engine/Actor.h"
#include "engine/ActorAdapters.h"
#include "engine/Level.h"
#include "engine/PersistentIdPolicy.h"
#include "engine/SceneComponent.h"
#include "engine/World.h"
#include "engine/serialization/MaterialFieldRegistry.h"

namespace
{
	using GLengine::Level;
	using GLengine::makePersistentId;
	using GLengine::PersistentIdSource;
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
	using GLengine::Serialization::applyTextureFields;
	using GLengine::Serialization::MaterialFieldRegistry;
	using GLengine::Serialization::MaterialTextureStats;

	bool fail(std::string* error, const std::string& message)
	{
		if (error != nullptr)
		{
			*error = message;
		}
		return false;
	}

	// The text reader enforces positive, unique ids. Editor reload can also
	// receive in-memory rows, including rows that never passed through it.
	bool validateStrictIds(const SceneAsset& asset, std::string* error)
	{
		const auto check = [error](const auto& rows, auto idField, const char* kind)
		{
			std::set<int> ids;
			for (const auto& row : rows)
			{
				const int id = row.*idField;
				if (id <= 0 || !ids.insert(id).second)
				{
					return fail(error, std::string("invalid or duplicate ") + kind + " id " + std::to_string(id));
				}
			}
			return true;
		};
		return check(asset.objects, &SceneAssetObject::id, "object")
			&& check(asset.lights, &SceneAssetLight::id, "light")
			&& check(asset.cameras, &SceneAssetCamera::id, "camera")
			&& check(asset.geometries, &SceneAssetGeometry::id, "geometry")
			&& check(asset.materials, &SceneAssetMaterial::id, "material")
			&& check(asset.assets, &GLengine::Serialization::SceneAssetAssetManifest::id, "asset")
			&& check(asset.components, &GLengine::Serialization::SceneAssetComponent::index, "component");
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

	// P2-1: document class name -> bound MaterialType. "PBR"/"Phong" are the P0
	// document spellings; the full type names are accepted as aliases so assets
	// written by other tools bind instead of silently falling back.
	bool materialTypeFromClassName(const std::string& className, GLframework::MaterialType* type)
	{
		if (className == "PBR" || className == "PBRMaterial")
		{
			*type = GLframework::MaterialType::PBRMaterial;
			return true;
		}
		if (className == "Phong" || className == "PhongMaterial")
		{
			*type = GLframework::MaterialType::PhongMaterial;
			return true;
		}
		return false;
	}

	std::shared_ptr<GLframework::Material> instantiateMaterial(GLframework::MaterialType type)
	{
		if (type == GLframework::MaterialType::PhongMaterial)
		{
			return std::make_shared<GLframework::PhongMaterial>();
		}
		return std::make_shared<GLframework::PBRMaterial>();
	}

	// P2-5: shared reference classification used by both the resolution phase and
	// the reference pre-pass. "asset:" handles resolve through the optional
	// registry with an explicit kind whitelist; everything else is a repository
	// relative path. The failure classes stay separate (unknown handle / wrong
	// kind versus a path that no longer exists) so diagnostics stay actionable.
	enum class ReferenceStatus
	{
		Resolved,
		MissingHandle,
		MissingFile,
		InvalidReference,
	};

	bool isTextureReferenceKind(GLengine::AssetKind kind)
	{
		return kind == GLengine::AssetKind::Texture;
	}

	bool isMeshReferenceKind(GLengine::AssetKind kind)
	{
		return kind == GLengine::AssetKind::Mesh
			|| kind == GLengine::AssetKind::Object
			|| kind == GLengine::AssetKind::LegacyObject;
	}

	ReferenceStatus classifyReference(
		GLengine::AssetRegistry* assets,
		const std::string& reference,
		bool textureReference,
		std::string* resolvedPath)
	{
		if (resolvedPath == nullptr)
		{
			return ReferenceStatus::InvalidReference;
		}
		std::string path = reference;
		if (GLengine::isAssetHandle(reference))
		{
			if (assets == nullptr)
			{
				return ReferenceStatus::MissingHandle;
			}
			const GLengine::AssetDescriptor* descriptor =
				assets->find(GLengine::AssetHandle{ reference });
			const bool kindMatches = descriptor != nullptr
				&& (textureReference
					? isTextureReferenceKind(descriptor->kind)
					: isMeshReferenceKind(descriptor->kind));
			if (descriptor == nullptr || descriptor->path.empty() || !kindMatches)
			{
				return ReferenceStatus::MissingHandle;
			}
			path = descriptor->path;
		}
		if (path.empty())
		{
			return ReferenceStatus::InvalidReference;
		}
		*resolvedPath = path;
		std::error_code existsError;
		if (!std::filesystem::exists(path, existsError))
		{
			return ReferenceStatus::MissingFile;
		}
		return ReferenceStatus::Resolved;
	}

	// P2-2: one "texture.<slot>" reference becomes a live texture. "asset:..."
	// handles are looked up in the optional AssetRegistry (Texture assets only);
	// anything else is treated as a repository relative path. Texture's upload
	// constructor does not check stbi_load, so existence is verified first and a
	// missing file is reported instead of uploading a 0x0 image.
	bool resolveTextureReference(
		GLengine::AssetRegistry* assets,
		const std::string& reference,
		std::shared_ptr<GLframework::Texture>* texture)
	{
		if (texture == nullptr)
		{
			return false;
		}
		std::string path;
		if (classifyReference(assets, reference, true, &path) != ReferenceStatus::Resolved)
		{
			return false;
		}
		const std::shared_ptr<GLframework::Texture> created = GLframework::Texture::createTexture(path, 0);
		if (created == nullptr)
		{
			return false;
		}
		*texture = created;
		return true;
	}

	// P2-3: geometry references use the same shape as textures. "asset:..."
	// handles resolve through the optional AssetRegistry (Mesh/Object/LegacyObject
	// assets only); anything else is a repository relative path. Existence is
	// verified before assimp sees the path so a stale reference becomes a counted
	// downgrade instead of an importer error.
	bool resolveMeshReference(
		GLengine::AssetRegistry* assets,
		const std::string& reference,
		std::string* path)
	{
		if (path == nullptr)
		{
			return false;
		}
		std::string resolved;
		if (classifyReference(assets, reference, false, &resolved) != ReferenceStatus::Resolved)
		{
			return false;
		}
		*path = resolved;
		return true;
	}

	// P2-5: every unresolved reference is counted once and recorded with its
	// reference point ("object id=.. geometry id=..") and the failure class, so a
	// caller can report why a node lost its geometry/material/texture instead of
	// only seeing a downgraded count.
	void noteUnresolved(
		SceneAssetBuildStats& stats,
		const std::string& reason,
		const std::string& detail)
	{
		++stats.unresolvedRefs;
		stats.unresolvedDetails.push_back(reason + ": " + detail);
	}

	// P2-5 phase one: declaration tables for the whole document before anything is
	// resolved. This makes forward references (an object declared before the
	// geometry/material it points at) resolve exactly like backward references and
	// lets the build report every dangling reference up front. Material textures
	// are validated per declaration rather than per mesh instance so a shared
	// material is not counted once per object that uses it.
	void collectReferences(
		const SceneAsset& asset,
		const SceneAssetBuildContext& context,
		SceneAssetBuildStats& stats)
	{
		std::map<int, const SceneAssetObject*> objectDeclarations;
		std::map<int, const SceneAssetGeometry*> geometryDeclarations;
		std::map<int, const SceneAssetMaterial*> materialDeclarations;
		for (const SceneAssetObject& object : asset.objects)
		{
			objectDeclarations[object.id] = &object;
		}
		for (const SceneAssetGeometry& geometry : asset.geometries)
		{
			geometryDeclarations[geometry.id] = &geometry;
		}
		for (const SceneAssetMaterial& material : asset.materials)
		{
			materialDeclarations[material.id] = &material;
		}

		for (const std::pair<const int, const SceneAssetObject*>& entry : objectDeclarations)
		{
			const SceneAssetObject& object = *entry.second;
			if (object.geometry != 0 && geometryDeclarations.count(object.geometry) == 0)
			{
				++stats.unresolvedMissingDeclarations;
				noteUnresolved(stats, "missing declaration",
					"object id=" + std::to_string(object.id)
					+ " geometry id=" + std::to_string(object.geometry));
			}
			if (object.material != 0 && materialDeclarations.count(object.material) == 0)
			{
				++stats.unresolvedMissingDeclarations;
				noteUnresolved(stats, "missing declaration",
					"object id=" + std::to_string(object.id)
					+ " material id=" + std::to_string(object.material));
			}
		}

		for (const std::pair<const int, const SceneAssetMaterial*>& entry : materialDeclarations)
		{
			GLframework::MaterialType type{};
			if (!materialTypeFromClassName(entry.second->className, &type))
			{
				// Unbound classes keep param.* untouched (P2-1) and have no texture
				// schema to validate.
				continue;
			}
			for (const std::pair<std::string, GLengine::Serialization::PropertyValue>& field :
				entry.second->parameters.entries())
			{
				if (field.first.rfind("texture.", 0) != 0)
				{
					continue;
				}
				if (field.second.kind != GLengine::Serialization::PropertyKind::String
					&& field.second.kind != GLengine::Serialization::PropertyKind::AssetRef)
				{
					++stats.unresolvedMissingDeclarations;
					noteUnresolved(stats, "missing declaration",
						"material id=" + std::to_string(entry.first)
						+ " " + field.first + " is not a string reference");
					continue;
				}
				std::string path;
				const ReferenceStatus status =
					classifyReference(context.assets, field.second.s, true, &path);
				if (status == ReferenceStatus::MissingHandle)
				{
					++stats.unresolvedMissingHandles;
					noteUnresolved(stats, "missing handle",
						"material id=" + std::to_string(entry.first)
						+ " " + field.first + "=" + field.second.s);
				}
				else if (status == ReferenceStatus::MissingFile)
				{
					++stats.unresolvedMissingFiles;
					noteUnresolved(stats, "missing file",
						"material id=" + std::to_string(entry.first)
						+ " " + field.first + "=" + path);
				}
				else if (status == ReferenceStatus::InvalidReference)
				{
					++stats.unresolvedMissingDeclarations;
					noteUnresolved(stats, "missing declaration",
						"material id=" + std::to_string(entry.first)
						+ " " + field.first + " is empty");
				}
			}
		}

		for (const std::pair<const int, const SceneAssetGeometry*>& entry : geometryDeclarations)
		{
			if (entry.second->source.kind != GLengine::Serialization::GeometryKind::Loaded)
			{
				continue;
			}
			std::string path;
			const ReferenceStatus status =
				classifyReference(context.assets, entry.second->source.path, false, &path);
			if (status == ReferenceStatus::MissingHandle)
			{
				++stats.unresolvedMissingHandles;
				noteUnresolved(stats, "missing handle",
					"geometry id=" + std::to_string(entry.first)
					+ " path=" + entry.second->source.path);
			}
			else if (status == ReferenceStatus::MissingFile)
			{
				++stats.unresolvedMissingFiles;
				noteUnresolved(stats, "missing file",
					"geometry id=" + std::to_string(entry.first)
					+ " path=" + path);
			}
			else if (status == ReferenceStatus::InvalidReference)
			{
				++stats.unresolvedMissingDeclarations;
				noteUnresolved(stats, "missing declaration",
					"geometry id=" + std::to_string(entry.first)
					+ " has an empty loaded path");
			}
		}
	}

	// P2-6: [scene.asset.N] rows are registered into the same registry the
	// reference resolution uses, so "asset:..." refs in the document resolve by
	// handle without the caller pre-registering anything. The content hash is
	// verified here too: a missing file or changed bytes become diagnostics, and
	// the row is still registered so rendering keeps working on the best effort.
	void registerManifestAssets(
		const SceneAsset& asset,
		const SceneAssetBuildContext& context,
		SceneAssetBuildStats& stats)
	{
		for (const GLengine::Serialization::SceneAssetAssetManifest& entry : asset.assets)
		{
			const std::string point = "manifest asset id=" + std::to_string(entry.id);
			if (entry.handle.empty() || entry.path.empty())
			{
				++stats.assetErrors;
				stats.assetDiagnostics.push_back(point + " has an empty handle/path");
				continue;
			}
			GLengine::AssetKind kind = GLengine::AssetKind::Unknown;
			if (entry.kind == "texture") { kind = GLengine::AssetKind::Texture; }
			else if (entry.kind == "mesh") { kind = GLengine::AssetKind::Mesh; }
			else if (entry.kind == "object") { kind = GLengine::AssetKind::Object; }
			else if (entry.kind == "legacy-object") { kind = GLengine::AssetKind::LegacyObject; }
			else if (entry.kind == "material") { kind = GLengine::AssetKind::Material; }
			else
			{
				++stats.assetErrors;
				stats.assetDiagnostics.push_back(point + " has unknown kind=" + entry.kind);
				continue;
			}

			std::error_code existsError;
			const bool fileExists = std::filesystem::exists(entry.path, existsError);
			if (!fileExists)
			{
				++stats.assetMissingFiles;
				stats.assetDiagnostics.push_back("missing file: " + point + " path=" + entry.path);
			}
			if (context.assets != nullptr)
			{
				GLengine::AssetDescriptor descriptor;
				descriptor.handle.value = entry.handle;
				descriptor.kind = kind;
				descriptor.source = "scene-manifest";
				descriptor.name = entry.path;
				descriptor.path = entry.path;
				if (context.assets->registerAsset(descriptor))
				{
					++stats.assetsRegistered;
				}
				else
				{
					++stats.assetErrors;
					stats.assetDiagnostics.push_back("register rejected: " + point + " handle=" + entry.handle);
				}
			}
			if (!fileExists || entry.hash.empty())
			{
				continue;
			}
			std::string hashError;
			const std::string actual = SceneAsset::fileHash(entry.path, &hashError);
			if (actual.empty())
			{
				stats.assetDiagnostics.push_back("hash unreadable: " + point + " path=" + entry.path);
			}
			else if (actual != entry.hash)
			{
				++stats.assetHashMismatches;
				stats.assetDiagnostics.push_back("hash mismatch: " + point + " path=" + entry.path
					+ " expected=" + entry.hash + " actual=" + actual);
			}
		}
	}

	// Material binding is schema driven: the document's param.* bag is applied
	// through MaterialFieldRegistry::applyFields, so every class with a bound
	// schema needs no bespoke code here. An unbound class never fails the build:
	// the section keeps its param.* untouched, is counted by the build pre-pass,
	// and the object keeps a default PBR material so the reference does not dangle.
	std::shared_ptr<GLframework::Material> createMaterial(
		const SceneAssetMaterial* source,
		const SceneAssetBuildContext& context,
		SceneAssetBuildStats& stats)
	{
		GLframework::MaterialType type = GLframework::MaterialType::PBRMaterial;
		bool classBound = true;
		if (source != nullptr && !source->className.empty())
		{
			classBound = materialTypeFromClassName(source->className, &type);
		}
		const std::shared_ptr<GLframework::Material> material =
			instantiateMaterial(classBound ? type : GLframework::MaterialType::PBRMaterial);
		if (source == nullptr)
		{
			return material;
		}
		if (!source->name.empty())
		{
			material->setName(source->name);
		}
		if (!classBound)
		{
			return material;
		}
		std::string applyError;
		if (!applyFields(*material, source->parameters, &applyError))
		{
			// Downgrade instead of failing: the instance keeps whatever the schema
			// applied before the offending key (class defaults otherwise) and the
			// document's param.* bag is left untouched.
			++stats.materialErrors;
		}

		// P2-2: texture refs are applied after the value fields so a slot that is
		// part of the same document bag never affects param.* validation.
		MaterialTextureStats textureStats;
		const bool texturesApplied = applyTextureFields(
			*material,
			source->parameters,
			[&context](const std::string& reference, std::shared_ptr<GLframework::Texture>* texture)
			{
				return resolveTextureReference(context.assets, reference, texture);
			},
			&textureStats,
			&applyError);
		if (!texturesApplied)
		{
			++stats.materialErrors;
		}
		stats.textureRefs += textureStats.appliedRefs;
		stats.missingTextures += textureStats.missingTextures;
		return material;
	}

	// Rebuilds geometry from its factory recipe and binds the material of the
	// document class. Any missing piece (no renderer, unknown geometry/material
	// shader, load-only mesh) returns nullptr so the caller can fall back to a
	// plain object and count the skip instead of dropping the node. P2-3: loaded
	// geometries are imported once per resolved path and shared by every mesh that
	// references the same file.
	// Procedural geometry is immutable once uploaded. A different material
	// shader can require a different VAO layout for the same document id.
	using PrimitiveCache = std::map<int, std::map<const GLframework::Shader*, std::shared_ptr<GLframework::Geometry>>>;
	std::shared_ptr<GLframework::Mesh> createMesh(
		const SceneAsset& asset,
		const SceneAssetObject& source,
		const SceneAssetBuildContext& context,
		SceneAssetBuildStats& stats, PrimitiveCache& primitives,
		std::map<std::string, std::shared_ptr<GLframework::Geometry>>* geometryCache)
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
		const std::shared_ptr<GLframework::Material> material =
			createMaterial(findMaterial(asset, source.material), context, stats);
		// Rebuild with the shader of the bound material type so a Phong mesh gets
		// the Phong attribute layout instead of always using PBR.
		const std::shared_ptr<GLframework::Shader> shader =
			context.renderer->getShader(material->getMaterialType());
		if (!shader)
		{
			return nullptr;
		}
		GLengine::Serialization::GeometrySource effectiveSource = geometrySource->source;
		std::string rebuildError;
		std::shared_ptr<GLframework::Geometry> geometry;
		if (effectiveSource.kind == GLengine::Serialization::GeometryKind::Loaded)
		{
			std::string resolvedPath;
			if (!resolveMeshReference(context.assets, effectiveSource.path, &resolvedPath))
			{
				std::cerr << "[scene-asset] loaded geometry skipped: "
					<< effectiveSource.path << std::endl;
				return nullptr;
			}
			effectiveSource.path = resolvedPath;
			if (geometryCache != nullptr)
			{
				const auto cached = geometryCache->find(resolvedPath);
				if (cached != geometryCache->end())
				{
					geometry = cached->second;
				}
			}
			if (!geometry)
			{
				geometry = effectiveSource.rebuild(shader, &rebuildError);
				if (!geometry)
				{
					std::cerr << "[scene-asset] loaded geometry import failed: "
						<< resolvedPath << " (" << rebuildError << ")" << std::endl;
					return nullptr;
				}
				if (geometryCache != nullptr)
				{
					(*geometryCache)[resolvedPath] = geometry;
				}
				++stats.loadedMeshes;
			}
		}
		else
		{
			auto& resource = primitives[source.geometry][shader.get()];
			if (!resource) resource = effectiveSource.rebuild(shader, &rebuildError);
			geometry = resource;
		}
		if (!geometry)
		{
			return nullptr;
		}
		auto mesh = std::make_shared<GLframework::Mesh>(geometry, material);
		mesh->setCastShadow(source.castShadow);
		if (!source.name.empty())
		{
			mesh->setName(source.name);
		}
		++stats.materialsCreated;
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
		std::string SceneAssetBuildStats::degradationSummary() const
		{
			std::string result;
			const auto add = [&result](const char* name, int count)
			{
				if (count > 0)
				{
					if (!result.empty()) result += ", ";
					result += name;
					result += "=" + std::to_string(count);
				}
			};
			add("skippedMeshes", skippedMeshes);
			add("unsupportedObjects", unsupportedObjects);
			add("unsupportedLights", unsupportedLights);
			add("unsupportedCameras", unsupportedCameras);
			add("unsupportedMaterials", unsupportedMaterials);
			add("materialErrors", materialErrors);
			add("missingTextures", missingTextures);
			add("unresolvedRefs", unresolvedRefs);
			add("assetMissingFiles", assetMissingFiles);
			add("assetErrors", assetErrors);
			if (!unresolvedDetails.empty()) result += " (" + unresolvedDetails.front() + ")";
			else if (!unsupportedClasses.empty()) result += " (" + unsupportedClasses.front() + ")";
			else if ((assetMissingFiles || assetErrors) && !assetDiagnostics.empty())
				result += " (" + assetDiagnostics.front() + ")";
			return result;
		}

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
				&& materialsCreated == other.materialsCreated
				&& unsupportedMaterials == other.unsupportedMaterials
				&& materialErrors == other.materialErrors
				&& textureSlots == other.textureSlots
				&& textureRefs == other.textureRefs
				&& missingTextures == other.missingTextures
				&& loadedMeshes == other.loadedMeshes
				&& unresolvedRefs == other.unresolvedRefs
				&& unresolvedMissingDeclarations == other.unresolvedMissingDeclarations
				&& unresolvedMissingFiles == other.unresolvedMissingFiles
				&& unresolvedMissingHandles == other.unresolvedMissingHandles
				&& unresolvedDetails == other.unresolvedDetails
				&& assetsRegistered == other.assetsRegistered
				&& assetHashMismatches == other.assetHashMismatches
				&& assetMissingFiles == other.assetMissingFiles
				&& assetErrors == other.assetErrors
				&& assetDiagnostics == other.assetDiagnostics
				&& unsupportedClasses == other.unsupportedClasses
				&& idAssigned == other.idAssigned
				&& idRemapped == other.idRemapped
				&& idsNextAvailable == other.idsNextAvailable;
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
			const bool strict = context.loadPolicy == LoadPolicy::EditorStrict;
			if (strict && !validateStrictIds(asset, error))
			{
				return false;
			}
			// Replacing the persistent level is the only clear the engine offers
			// today (Level has no removeActor); it drops the previous scene with
			// all of its actors before the new one is spawned.
			Level& level = world.createPersistentLevel("Scene Asset");

			// P2-6: register the document manifest before reference resolution so
			// "asset:" refs in this same document resolve by handle (and drift in
			// the referenced files is reported instead of silently accepted).
			registerManifestAssets(asset, context, local);

			// P2-5 phase one: collect and validate every cross reference before any
			// actor/component is spawned. Forward references therefore resolve like
			// backward ones, and dangling references are counted with a diagnostic
			// while their nodes are still kept (never dropped, never a crash).
			collectReferences(asset, context, local);

			std::map<int, SceneComponent*> objectComponents;
			std::map<int, int> declaredParents;
			std::map<int, SceneComponent*> lightComponents;
			std::map<int, SceneComponent*> cameraComponents;
			// P2-3: loaded geometries are imported once per resolved path and shared
			// by every mesh that references the same file, matching the texture cache.
			std::map<std::string, std::shared_ptr<GLframework::Geometry>> geometryCache;
			PrimitiveCache primitives;

			// P2-1: material sections are document-wide, so unbound classes are
			// counted here even when no object references them; the document keeps
			// their param.* untouched and referenced meshes fall back to default PBR.
			// P2-2: the same pass sums the texture slots the bound classes expose so
			// the report states how many slots the build could have filled.
			for (const SceneAssetMaterial& source : asset.materials)
			{
				GLframework::MaterialType type{};
				if (!materialTypeFromClassName(source.className, &type))
				{
					++local.unsupportedMaterials;
					if (strict)
					{
						local.unsupportedClasses.push_back("material:" + source.className);
					}
					continue;
				}
				local.textureSlots += static_cast<int>(
					MaterialFieldRegistry::instance().textureFieldCount(type));
			}

			// F2-5 / ADR-E015: validate the documented id high-water marks before
			// anything is spawned, then derive the marks the document omitted (a v1
			// document has no [scene.ids]; max live + 1 keeps the next allocation
			// monotonic). A declared mark always wins, so deleting the highest id
			// never recycles it once the section was written back.
			int nextObjectId = 0;
			int nextLightId = 0;
			int nextCameraId = 0;
			const auto maxLiveId = [](const auto& nodes)
			{
				int maximum = 0;
				for (const auto& node : nodes)
				{
					maximum = std::max(maximum, node.id);
				}
				return maximum;
			};
			const auto resolveNextId = [&](const char* name, const char* label, int declared, int maximum, int* outNext)
			{
				if (strict && declared < 0)
				{
					return fail(error, std::string("invalid ") + name);
				}
				if (declared > 0)
				{
					if (declared <= maximum)
					{
						return fail(
							error,
							std::string(name) + "=" + std::to_string(declared)
								+ " must be greater than the maximum live " + label + " id " + std::to_string(maximum));
					}
					*outNext = declared;
					return true;
				}
				if (maximum == 0)
				{
					*outNext = 0;
					return true;
				}
				if (maximum == std::numeric_limits<int>::max())
				{
					return fail(error, std::string(label) + " id space is exhausted (cannot derive the next " + label + " id)");
				}
				*outNext = maximum + 1;
				++local.idRemapped;
				return true;
			};
			const int declaredObjectId = asset.hasIds ? asset.ids.nextObject : 0;
			const int declaredLightId = asset.hasIds ? asset.ids.nextLight : 0;
			const int declaredCameraId = asset.hasIds ? asset.ids.nextCamera : 0;
			if (!resolveNextId("next.object", "object", declaredObjectId, maxLiveId(asset.objects), &nextObjectId)
				|| !resolveNextId("next.light", "light", declaredLightId, maxLiveId(asset.lights), &nextLightId)
				|| !resolveNextId("next.camera", "camera", declaredCameraId, maxLiveId(asset.cameras), &nextCameraId))
			{
				return false;
			}
			local.idsNextAvailable = "object=" + std::to_string(nextObjectId)
				+ ",light=" + std::to_string(nextLightId)
				+ ",camera=" + std::to_string(nextCameraId);
			// The persistentId is the stable bridge back to the document id:
			// "<kind>:preset:scene-asset:<namespace>:<id>", so callers can recover
			// the document id (and namespace) without a second side table.
			// ISS-E41 / F6-6: an explicit row id wins over the legacy derivation;
			// empty fields keep the historical "scene-asset" identity.
			const auto assignPersistentId = [&local](
				SceneComponent* component,
				const char* namespaceName,
				int id,
				const std::string& actorPersistentId,
				const std::string& rootPersistentId)
			{
				const std::string namespaceSegment = namespaceName;
				component->setPersistentId(rootPersistentId.empty()
					? makePersistentId(
						"component",
						PersistentIdSource::PresetAssigned,
						"scene-asset",
						{ namespaceSegment, std::to_string(id) })
					: rootPersistentId);
				if (Actor* owner = component->getOwner())
				{
					owner->setPersistentId(actorPersistentId.empty()
						? makePersistentId(
							"actor",
							PersistentIdSource::PresetAssigned,
							"scene-asset",
							{ namespaceSegment, std::to_string(id) })
						: actorPersistentId);
				}
				local.idAssigned += 2;
			};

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
					const std::shared_ptr<GLframework::Mesh> mesh =
						createMesh(asset, source, context, local, primitives, &geometryCache);
					if (mesh)
					{
						MeshActor& actor = level.spawnActor<MeshActor>(mesh, actorName);
						actor.getMeshComponent()->setAssetBinding({ source.geometry, source.material });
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
				assignPersistentId(component, "object", source.id, source.actorPersistentId, source.rootPersistentId);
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
				assignPersistentId(component, "light", source.id, source.actorPersistentId, source.rootPersistentId);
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
				assignPersistentId(component, "camera", source.id, source.actorPersistentId, source.rootPersistentId);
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

			// ISS-E39: validate the optional non-root component rows before
			// spawning anything, then recreate them in document order and attach
			// them below their owner's root (or another component of the same owner).
			std::map<std::string, SceneComponent*> ownerRoots;
			for (const std::pair<const int, SceneComponent*>& entry : objectComponents)
			{
				ownerRoots["object#" + std::to_string(entry.first)] = entry.second;
			}
			for (const std::pair<const int, SceneComponent*>& entry : lightComponents)
			{
				ownerRoots["light#" + std::to_string(entry.first)] = entry.second;
			}
			for (const std::pair<const int, SceneComponent*>& entry : cameraComponents)
			{
				ownerRoots["camera#" + std::to_string(entry.first)] = entry.second;
			}
			if (strict)
			{
				// Editor write-back resolves rows by these identities across all
				// three namespaces. Check the effective ids, including derived ones.
				std::set<std::string> actorIds;
				std::set<std::string> rootIds;
				for (const auto& entry : ownerRoots)
				{
					const SceneComponent* root = entry.second;
					const Actor* actor = root->getOwner();
					if (actor && !actorIds.insert(actor->getPersistentId()).second)
					{
						return fail(error, "duplicate actor persistentId " + actor->getPersistentId());
					}
					if (!rootIds.insert(root->getPersistentId()).second)
					{
						return fail(error, "duplicate root persistentId " + root->getPersistentId());
					}
				}
				for (const auto& component : asset.components)
				{
					if (!rootIds.insert(component.persistentId).second)
						return fail(error, "duplicate component persistentId " + component.persistentId);
				}
			}
			const auto ownerKeyOf = [](const SceneAssetComponent& source)
			{
				return source.ownerKind + "#" + std::to_string(source.ownerId);
			};
			const auto componentKeyOf = [&ownerKeyOf](const SceneAssetComponent& source)
			{
				return ownerKeyOf(source) + "|" + source.persistentId;
			};
			std::set<std::string> seenComponentKeys;
			for (const SceneAssetComponent& source : asset.components)
			{
				const auto owner = ownerRoots.find(ownerKeyOf(source));
				if (owner == ownerRoots.end() || owner->second == nullptr)
				{
					return fail(error, "component " + std::to_string(source.index) + " owner " + source.ownerKind + ":" + std::to_string(source.ownerId) + " does not exist");
				}
				if (source.persistentId.empty())
				{
					return fail(error, "component " + std::to_string(source.index) + " has an empty persistentId");
				}
				if (!seenComponentKeys.insert(componentKeyOf(source)).second)
				{
					return fail(error, "component " + std::to_string(source.index) + " duplicates persistentId " + source.persistentId);
				}
				if (source.persistentId == owner->second->getPersistentId())
				{
					return fail(error, "component " + std::to_string(source.index) + " duplicates its owner root persistentId");
				}
			}
			for (const SceneAssetComponent& source : asset.components)
			{
				if (source.parentPersistentId.empty())
				{
					continue;
				}
				if (source.parentPersistentId == source.persistentId
					|| seenComponentKeys.count(ownerKeyOf(source) + "|" + source.parentPersistentId) == 0)
				{
					return fail(error, "component " + std::to_string(source.index) + " references missing parent component " + source.parentPersistentId);
				}
				// Walk the declared parent chain; a cycle would hang attachTo.
				std::string cursor = source.parentPersistentId;
				std::size_t steps = 0;
				while (!cursor.empty() && steps <= asset.components.size())
				{
					if (cursor == source.persistentId)
					{
						return fail(error, "component " + std::to_string(source.index) + " is part of a component parent cycle");
					}
					std::string next;
					for (const SceneAssetComponent& candidate : asset.components)
					{
						if (ownerKeyOf(candidate) == ownerKeyOf(source) && candidate.persistentId == cursor)
						{
							next = candidate.parentPersistentId;
							break;
						}
					}
					cursor = next;
					++steps;
				}
			}
			std::map<std::string, SceneComponent*> createdComponents;
			for (const SceneAssetComponent& source : asset.components)
			{
				const auto owner = ownerRoots.find(ownerKeyOf(source));
				if (owner == ownerRoots.end() || owner->second == nullptr)
				{
					continue;
				}
				Actor* actor = owner->second->getOwner();
				if (actor == nullptr)
				{
					return fail(error, "component " + std::to_string(source.index) + " owner has no actor");
				}
				const std::string name = source.name.empty() ? std::string("SceneComponent") : source.name;
				SceneComponent& created = actor->createComponent<SceneComponent>(name);
				created.setPersistentId(source.persistentId);
				created.setRelativeTransform(makeTransform(source.position, source.rotation, source.scale));
				createdComponents[componentKeyOf(source)] = &created;
				++local.nestedComponentsCreated;
				++local.componentsCreated;
			}
			for (const SceneAssetComponent& source : asset.components)
			{
				const auto created = createdComponents.find(componentKeyOf(source));
				const auto owner = ownerRoots.find(ownerKeyOf(source));
				if (created == createdComponents.end() || owner == ownerRoots.end() || owner->second == nullptr)
				{
					continue;
				}
				SceneComponent* parent = owner->second;
				if (!source.parentPersistentId.empty())
				{
					const auto foundParent = createdComponents.find(ownerKeyOf(source) + "|" + source.parentPersistentId);
					if (foundParent == createdComponents.end() || foundParent->second == nullptr)
					{
						return fail(error, "component " + std::to_string(source.index) + " could not resolve its parent component");
					}
					parent = foundParent->second;
				}
				if (parent == nullptr || !created->second->attachTo(parent))
				{
					return fail(error, "component " + std::to_string(source.index) + " could not attach to its parent");
				}
				++local.nestedComponentLinks;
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

			const std::string degradation = strict ? local.degradationSummary() : std::string{};
			if (stats != nullptr)
			{
				*stats = std::move(local);
			}
			return degradation.empty() || fail(error, "strict reload rejected the document: " + degradation);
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
