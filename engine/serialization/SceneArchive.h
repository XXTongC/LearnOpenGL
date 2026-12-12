#pragma once

#include <map>
#include <string>
#include <vector>

#include "engine/serialization/PropertyBag.h"

namespace GLengine
{
	namespace Serialization
	{
		// One saved scene object (actor or component). Properties carry the
		// reflected values; children are nested components for actors.
		struct ArchiveObject
		{
			std::string className;
			std::string name;
			PropertyBag properties;
			std::vector<ArchiveObject> components;

			bool operator==(const ArchiveObject& other) const;
			bool operator!=(const ArchiveObject& other) const { return !(*this == other); }
		};

		// v2 scene document. Text format, human diffable, one object per block:
		//   text2.scene
		//   version 2
		//   scene "Solar System"
		//   [settings]
		//     key = value
		//   [objects]
		//     object MeshActor "Earth"
		//       key = value
		//       [components]
		//         component MeshComponent "Mesh Component"
		//           key = value
		// Arrays are repeated keys inside a block (`tag = "planet"` twice); on
		// read the values are kept in PropertyBag order so a roundtrip is exact.
		struct SceneArchive
		{
			static constexpr int kVersion = 2;

			int version{ kVersion };
			std::string sceneName;
			PropertyBag settings;
			std::vector<std::string> tags;
			std::vector<ArchiveObject> objects;

			bool write(const std::string& path, std::string* error = nullptr) const;
			static bool read(const std::string& path, SceneArchive& out, std::string* error = nullptr);

			std::string toText() const;
			static bool fromText(const std::string& text, SceneArchive& out, std::string* error = nullptr);

			bool operator==(const SceneArchive& other) const;
			bool operator!=(const SceneArchive& other) const { return !(*this == other); }
		};
	}
}
