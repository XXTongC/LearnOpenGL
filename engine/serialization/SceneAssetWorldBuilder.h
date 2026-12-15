#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

#include "engine/serialization/SceneAsset.h"

class Camera;

namespace GLframework
{
	class Renderer;
}

namespace GLengine
{
	class AssetRegistry;
	class World;

	namespace Serialization
	{
		// EditorStrict requires a staging world and registry. Both compatibility
		// modes keep the legacy downgrades and report them in the build stats.
		enum class LoadPolicy
		{
			EditorStrict,
			RuntimeCompat,
			VerificationCompat
		};

		// Everything the builder cannot derive from the document itself. The
		// renderer is needed for the GL resources a mesh owns (shader/geometry);
		// lights and cameras are owned by their actors, so nothing else has to be
		// tracked here. `assets` (P2-2) resolves "asset:..." texture references; a
		// null registry downgrades those refs to plain paths.
		struct SceneAssetBuildContext
		{
			GLframework::Renderer* renderer{ nullptr };
			GLengine::AssetRegistry* assets{ nullptr };
			LoadPolicy loadPolicy{ LoadPolicy::RuntimeCompat };
		};

		// Per-run counters. Every "skipped" number is an explicit downgrade: the
		// document asked for something this build cannot instantiate (see the
		// P1 notes in docs/03-plan-and-progress.md).
		struct SceneAssetBuildStats
		{
			int actorsCreated{ 0 };
			int componentsCreated{ 0 };
			int roots{ 0 };
			int parentLinks{ 0 };
			// ISS-E39: non-root SceneComponents recreated from [scene.component.N]
			// rows and attached below their owner's root or another component.
			int nestedComponentsCreated{ 0 };
			int nestedComponentLinks{ 0 };
			int meshesCreated{ 0 };
			int skippedMeshes{ 0 };
			int lightsCreated{ 0 };
			int unsupportedLights{ 0 };
			int camerasCreated{ 0 };
			int unsupportedCameras{ 0 };
			int unsupportedObjects{ 0 };
			// P2-1: material instantiation is per material section, not per object:
			// materialsCreated counts the meshes that received a material, while
			// unsupportedMaterials counts document material classes with no bound
			// MaterialFieldRegistry schema (they keep param.* untouched and fall
			// back to a default PBR material so references do not dangle).
			int materialsCreated{ 0 };
			int unsupportedMaterials{ 0 };
			int materialErrors{ 0 };
			// P2-2: texture slots of the bound document material classes, resolved
			// "texture.<slot>" references (Texture::createTexture caches by path, so
			// a file shared by several materials is uploaded once) and references
			// whose asset handle/file is missing (downgraded, never fatal).
			int textureSlots{ 0 };
			int textureRefs{ 0 };
			int missingTextures{ 0 };
			// P2-3: distinct "loaded" geometry files imported through AssimpLoader.
			// Repeated references to the same file reuse the cached Geometry and do
			// not increment this counter; a missing/unreadable file is counted by
			// skippedMeshes and keeps the object as a plain actor.
			int loadedMeshes{ 0 };
			// P2-5: two-phase reference resolution. Phase one collects every
			// document reference (object->geometry/material, material->texture,
			// geometry->loaded path) into declaration tables; phase two resolves
			// them. A reference whose target id is not declared, whose "asset:"
			// handle is unknown/wrong kind, or whose file does not exist is reported
			// instead of only downgrading in place. unresolvedRefs is the sum and
			// unresolvedDetails lists one "point: reason" line per failure; the
			// node itself is still kept, so resolution never drops scene content.
			int unresolvedRefs{ 0 };
			int unresolvedMissingDeclarations{ 0 };
			int unresolvedMissingFiles{ 0 };
			int unresolvedMissingHandles{ 0 };
			std::vector<std::string> unresolvedDetails;
			// P2-6: [scene.asset.N] manifest rows registered back into the build
			// AssetRegistry, plus the drift checks a load performs on them:
			// assetHashMismatches counts rows whose content hash no longer matches
			// the file on disk, assetMissingFiles counts rows whose file is gone.
			// Both are diagnostics (the row is still registered), never fatal.
			int assetsRegistered{ 0 };
			int assetHashMismatches{ 0 };
			int assetMissingFiles{ 0 };
			int assetErrors{ 0 };
			std::vector<std::string> assetDiagnostics;
			std::vector<std::string> unsupportedClasses;
			// F2-5 / ADR-E015: stable ids. idAssigned counts the engine objects
			// (actor + root component per node) that received a persistentId derived
			// from the document id; idRemapped counts the namespace high-water marks
			// the document did not declare and this build derived as max live + 1
			// (the lossless v1 -> [scene.ids] write-back). idsNextAvailable is the
			// write-back value in a fixed order ("object=N,light=N,camera=N"), 0 for
			// a namespace that is absent from the document.
			int idAssigned{ 0 };
			int idRemapped{ 0 };
			std::string idsNextAvailable;

			// Empty for a lossless build. Hash drift remains diagnostic only.
			std::string degradationSummary() const;
			bool operator==(const SceneAssetBuildStats& other) const;
		};

		// Instantiates a SceneAsset into an engine World: objects (with the
		// hierarchy and transforms), lights and cameras. The builder replaces the
		// persistent level, so a build always starts from an empty world.
		class SceneAssetWorldBuilder
		{
		public:
			static bool build(
				const SceneAsset& asset,
				World& world,
				SceneAssetBuildStats* stats,
				std::string* error);

			static bool build(
				const SceneAsset& asset,
				World& world,
				const SceneAssetBuildContext& context,
				SceneAssetBuildStats* stats,
				std::string* error);
		};

		struct SceneAssetPrepareResult
		{
			bool loaded{ false };
			bool built{ false };
			std::string path;
			std::string error;
			std::size_t objectCount{ 0 };
			std::size_t lightCount{ 0 };
			std::size_t cameraCount{ 0 };
			SceneAssetBuildStats stats{};

			bool ok() const { return loaded && built; }
		};

		// Prepared scene entry point (P1-6): read a .scene document, replace the
		// world's persistent level with its content and report what was created.
		SceneAssetPrepareResult prepareSceneFromAsset(
			const std::string& path,
			World& world,
			const SceneAssetBuildContext& context);
	}
}
