#pragma once

#include <string>
#include <vector>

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

		// SceneAsset v2 (save-system design 6.4): one text format for authored and
		// saved scenes. Sections this build does not model yet (camera, generator,
		// material, geometry, ...) are preserved verbatim so a build never drops
		// data it does not understand.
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
			std::vector<SceneAssetGeometry> geometries;
			std::vector<SceneAssetMaterial> materials;
			std::vector<SceneAssetObject> objects;
			std::vector<std::string> unknownSections;

			std::string toText() const;
			static bool fromText(const std::string& text, SceneAsset& out, std::string* error);
			bool write(const std::string& path, std::string* error = nullptr) const;
			static bool read(const std::string& path, SceneAsset& out, std::string* error = nullptr);

			bool operator==(const SceneAsset& other) const;
			bool operator!=(const SceneAsset& other) const { return !(*this == other); }
		};
	}
}
