#pragma once

#include <string>
#include <vector>
#include <utility>

#include "engine/serialization/GeometrySource.h"
#include "engine/serialization/PropertyBag.h"

namespace GLengine
{
	namespace Serialization
	{
		// One object of the scene document (design 6.4 [scene.object.N]).
		// P1 keeps the transform graph only: the component parameter sections
		// (geometry/material/light/camera) are written by P1-2.
		struct SceneAssetObject
		{
			int id{ 0 };
			std::string className;
			std::string name;
			int parent{ 0 };
			Vector3 position{ 0.0f };
			Vector3 rotation{ 0.0f };
			Vector3 scale{ 1.0f, 1.0f, 1.0f };
			bool castShadow{ true };
			int geometry{ 0 };
			int material{ 0 };
			// ISS-E41 / F6-6: optional explicit persistent ids for actors that do
			// not follow the preset-derived "scene-asset" identity (for example
			// actors created, duplicated or renamed by the editor). Empty means
			// "derive from <kind>:<id>" so legacy documents keep their exact bytes.
			std::string actorPersistentId;
			std::string rootPersistentId;

			bool operator==(const SceneAssetObject& other) const;
			bool operator!=(const SceneAssetObject& other) const { return !(*this == other); }
		};

		// One [scene.geometry.N] entry: the factory call that can rebuild the GL
		// buffers after a load (P1-2a).
		struct SceneAssetGeometry
		{
			int id{ 0 };
			GeometrySource source;

			bool operator==(const SceneAssetGeometry& other) const;
			bool operator!=(const SceneAssetGeometry& other) const { return !(*this == other); }
		};

		// One [scene.material.N] entry. P1-2a keeps identity (class + name); the
		// per-type parameter tables land in P1-2b.
		struct SceneAssetMaterial
		{
			int id{ 0 };
			std::string className;
			std::string name;
			// Type specific parameters travel as a bag so this layer never has to
			// know all 21 material classes; binding to concrete fields happens
			// where the material is instantiated (P1-5).
			PropertyBag parameters;

			bool operator==(const SceneAssetMaterial& other) const;
			bool operator!=(const SceneAssetMaterial& other) const { return !(*this == other); }
		};

		// One [scene.light.N] entry (P1-2c). A light is its own actor in the
		// scene graph, so the transform travels with the scene node
		// (position/rotation are applied to its SceneComponent) while the
		// photometric fields bind to the concrete GLframework::Light subclass.
		// The point falloff k0/k1/k2 is written for point lights only; a
		// directional light ignores it on read.
		struct SceneAssetLight
		{
			int id{ 0 };
			std::string className{ "PointLight" }; // PointLight | DirectionalLight
			std::string name;
			int parent{ 0 }; // parent object id, 0 = scene root
			Vector3 position{ 0.0f };
			Vector3 rotation{ 0.0f };
			Vector3 color{ 1.0f, 1.0f, 1.0f };
			float intensity{ 1.0f };
			float specularIntensity{ 1.0f };
			float k0{ 0.0f };
			float k1{ 0.0f };
			float k2{ 1.0f };
			bool castShadow{ true };
			// ISS-E41 / F6-6: optional explicit persistent ids (see SceneAssetObject).
			std::string actorPersistentId;
			std::string rootPersistentId;

			bool operator==(const SceneAssetLight& other) const;
			bool operator!=(const SceneAssetLight& other) const { return !(*this == other); }
		};

		// One [scene.camera.N] entry (P1-2c). "Facing" is stored as the view
		// basis (up/right) rather than a look-at target because
		// Camera::getViewMatrix derives its front vector as cross(up, right);
		// fov/aspect/near/far are the projection fields of the perspective
		// camera (the plain Camera only consumes near/far).
		struct SceneAssetCamera
		{
			int id{ 0 };
			std::string className{ "PerspectiveCamera" }; // PerspectiveCamera | Camera
			std::string name;
			int parent{ 0 }; // parent object id, 0 = scene root
			Vector3 position{ 0.0f, 0.0f, 5.0f };
			Vector3 up{ 0.0f, 1.0f, 0.0f };
			Vector3 right{ 1.0f, 0.0f, 0.0f };
			float fov{ 45.0f };
			float aspect{ 16.0f / 9.0f };
			float nearClip{ 0.1f };
			float farClip{ 1000.0f };
			// ISS-E41 / F6-6: optional explicit persistent ids (see SceneAssetObject).
			std::string actorPersistentId;
			std::string rootPersistentId;

			bool operator==(const SceneAssetCamera& other) const;
			bool operator!=(const SceneAssetCamera& other) const { return !(*this == other); }
		};

		// ISS-E39: one non-root SceneComponent of an actor that already has an owner
		// row ([scene.object.N] / [scene.light.N] / [scene.camera.N]). The owner row
		// recreates the actor and its root component; this optional row then attaches
		// the child below `parentPersistentId` (always another SceneComponent of the
		// same actor; empty = the owner's root component) and restores its relative
		// transform. The section only exists for documents that actually carry
		// non-root components, so existing documents keep their exact bytes.
		struct SceneAssetComponent
		{
			int index{ 0 }; // [scene.component.N] section index; unique within a document
			std::string ownerKind; // object | light | camera
			int ownerId{ 0 }; // id of the owning [scene.object.N]/[scene.light.N]/[scene.camera.N] row
			std::string persistentId;
			std::string parentPersistentId; // empty = owner root component
			std::string name;
			Vector3 position{ 0.0f };
			Vector3 rotation{ 0.0f };
			Vector3 scale{ 1.0f, 1.0f, 1.0f };

			bool operator==(const SceneAssetComponent& other) const
			{
				return index == other.index
					&& ownerKind == other.ownerKind
					&& ownerId == other.ownerId
					&& persistentId == other.persistentId
					&& parentPersistentId == other.parentPersistentId
					&& name == other.name
					&& position.x == other.position.x && position.y == other.position.y && position.z == other.position.z
					&& rotation.x == other.rotation.x && rotation.y == other.rotation.y && rotation.z == other.rotation.z
					&& scale.x == other.scale.x && scale.y == other.scale.y && scale.z == other.scale.z;
			}
			bool operator!=(const SceneAssetComponent& other) const { return !(*this == other); }
		};

		// One [scene.asset.N] manifest row (P2-6): every external file the document
		// references, written with the content hash that lets a load detect drift.
		// The hash is FNV-1a 64-bit over the raw file bytes as 16 lowercase hex
		// digits; it is empty when the file was already missing at save time.
		struct SceneAssetAssetManifest
		{
			int id{ 0 };
			std::string kind;   // asset handle kind token: texture | mesh | object | legacy-object | material
			std::string path;   // repository relative path used to load the file
			std::string handle; // "asset:..." handle other sections refer to
			std::string hash;   // FNV-1a 64 content hash, empty if unreadable

			bool operator==(const SceneAssetAssetManifest& other) const
			{
				return id == other.id
					&& kind == other.kind
					&& path == other.path
					&& handle == other.handle
					&& hash == other.hash;
			}
			bool operator!=(const SceneAssetAssetManifest& other) const { return !(*this == other); }
		};

		// Typed view of [scene.settings] (save-system design 6.8). The document
		// keeps a PropertyBag so unknown keys survive; this struct is the typed
		// contract the renderer reads.
		struct SceneSettings
		{
			Vector3 ambientColor{ 0.32f, 0.32f, 0.36f };
			float ambientIntensity{ 1.0f };
			std::string environment{ "default" };
			float postExposure{ 1.0f };
			int postToneMapping{ 0 };
			std::string background{ "starfield" };

			void writeTo(PropertyBag& bag) const;
			static SceneSettings readFrom(const PropertyBag& bag);
			bool operator==(const SceneSettings& other) const;
			bool operator!=(const SceneSettings& other) const { return !(*this == other); }
		};

		// [scene.generator.solar] (P1-4, design 6.10): the parameters that
		// regenerate the procedural solar system instead of storing 30+ object
		// transforms. A generator-built document writes this section; loading
		// re-runs the builder with the same options and the recorded simulation
		// time, so the belt keeps its seed and the layout is bit-identical.
		struct SceneAssetSolarGenerator
		{
			bool realScale{ false };
			float timeScale{ 1.0f };
			float orbitSpacing{ 1.0f };
			float orbitRadiusScale{ 1.0f };
			float simTime{ 0.0f };
			bool beltEnabled{ false };
			float beltDensity{ 1.0f };
			float beltRadiusFactor{ 1.16f };
			float beltWidthFactor{ 0.10f };
			unsigned int beltSeed{ 1337u };
			float beltSizeFactor{ 0.008f };
			bool beltCastShadows{ false };

			bool operator==(const SceneAssetSolarGenerator& other) const;
			bool operator!=(const SceneAssetSolarGenerator& other) const { return !(*this == other); }
		};

		// [scene.camera] (P1-4, no id): the orbit-rig state of the solar viewer.
		// This is not a [scene.camera.N] camera object: it drives the free orbit
		// rig (focus body, yaw/pitch/distance) and only makes sense for documents
		// whose [scene] generator is "solar". targetNode stays empty for the
		// procedural scene since the focus body is addressed by index.
		struct SceneAssetCameraRig
		{
			std::string mode{ "orbit" };
			std::string targetNode;
			int focus{ -1 };
			float focusYawOffset{ 135.0f };
			float yaw{ 0.0f };
			float pitch{ 0.0f };
			float distance{ 0.0f };
			float fov{ 45.0f };
			float nearClip{ 0.1f };
			float farClip{ 1000.0f };

			bool operator==(const SceneAssetCameraRig& other) const;
			bool operator!=(const SceneAssetCameraRig& other) const { return !(*this == other); }
		};

		// [scene.ids] (F2-5 / ADR-E015): the persistent-id high-water marks. Each
		// namespace keeps the value the *next* allocation will use, so deleting
		// the highest id never recycles it. Values are 0 when the document never
		// declared them (a fresh build derives max+1); keys this build does not
		// know are preserved in unknownEntries so a save never drops them.
		struct SceneAssetIds
		{
			int nextObject{ 0 };
			int nextLight{ 0 };
			int nextCamera{ 0 };
			std::vector<std::pair<std::string, std::string>> unknownEntries;

			bool operator==(const SceneAssetIds& other) const;
			bool operator!=(const SceneAssetIds& other) const { return !(*this == other); }
		};

		// SceneAsset v2 (save-system design 6.4): one text format for authored and
		// saved scenes. Sections this build does not model yet are preserved
		// verbatim so a build never drops data it does not understand.
		struct SceneAsset
		{
			static constexpr int kVersion = 2;

			std::string schema{ "engine.scene" };
			int version{ kVersion };
			std::string id;
			std::string mode{ "hybrid" };
			std::string name;
			std::string generator;
			std::string generatorVersion;
			PropertyBag settings;
			// P1-4: generator parameters and the orbit rig. The has* flags keep
			// default-valued sections out of documents that do not use them.
			bool hasSolarGenerator{ false };
			SceneAssetSolarGenerator solarGenerator;
			bool hasCameraRig{ false };
			SceneAssetCameraRig cameraRig;
			// F2-5: [scene.ids] high-water marks; the flag keeps the section out of
			// documents that never declared it.
			bool hasIds{ false };
			SceneAssetIds ids;
			std::vector<SceneAssetGeometry> geometries;
			std::vector<SceneAssetMaterial> materials;
			std::vector<SceneAssetLight> lights;
			std::vector<SceneAssetCamera> cameras;
			// P2-6: manifest of the external files the document references; it is
			// re-registered into the build AssetRegistry so refs resolve by handle.
			std::vector<SceneAssetAssetManifest> assets;
			std::vector<SceneAssetObject> objects;
			// ISS-E39: optional non-root SceneComponent rows ([scene.component.N]).
			std::vector<SceneAssetComponent> components;
			std::vector<std::string> unknownSections;

			std::string toText() const;
			static bool fromText(const std::string& text, SceneAsset& out, std::string* error);
			bool write(const std::string& path, std::string* error = nullptr) const;
			static bool read(const std::string& path, SceneAsset& out, std::string* error = nullptr);
			// P2-6: FNV-1a 64-bit content hash of a file ("%016llx" style, lowercase
			// hex). Returns an empty string and fills error when the file is missing
			// or unreadable; the caller decides whether that is fatal.
			static std::string fileHash(const std::string& path, std::string* error = nullptr);

			bool operator==(const SceneAsset& other) const;
			bool operator!=(const SceneAsset& other) const { return !(*this == other); }
		};

		// ISS-E41 / F6-6: legacy identity derivation. Rows without explicit
		// persistent ids keep using "<kind>:preset:scene-asset:<ownerKind>:<id>".
		std::string defaultSceneAssetActorPersistentId(const std::string& ownerKind, int id);
		std::string defaultSceneAssetRootPersistentId(const std::string& ownerKind, int id);
		// Clears explicit ids that equal the legacy derivation so a re-serialized
		// legacy document never starts writing the optional keys.
		void normalizeSceneAssetPersistentIds(SceneAsset& asset);
	}
}
