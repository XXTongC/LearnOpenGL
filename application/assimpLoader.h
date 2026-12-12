#pragma once

#include <memory>
#include <string>

#include "AssimpMaterialImporter.h"

namespace GLframework
{
	class Geometry;
	class Object;
	class Renderer;
	class Shader;
}

namespace GL_APPLICATION
{
	class AssimpLoader
	{
	public:
		static std::shared_ptr<GLframework::Object> load(
			const std::string& path, 
			std::shared_ptr<GLframework::Renderer> renderer
		);
		static std::shared_ptr<GLframework::Object> load(
			const std::string& path,
			std::shared_ptr<GLframework::Renderer> renderer,
			const AssimpMaterialImportOptions& materialOptions
		);
		static std::shared_ptr<GLframework::Object> loadPBR(
			const std::string& path,
			std::shared_ptr<GLframework::Renderer> renderer
		);

		// P2-3: production geometry resolver for SceneAsset's "loaded" kind. Reads
		// one model file and merges every aiMesh into a single GL Geometry bound to
		// `shader` (the shader of the material class the document requested), so
		// the scene-asset builder does not have to create a whole Object tree and
		// re-bind materials. Returns nullptr and fills `error` when assimp cannot
		// read the file or the file contains no triangles.
		static std::shared_ptr<GLframework::Geometry> loadGeometry(
			const std::string& path,
			std::shared_ptr<GLframework::Shader> shader,
			std::string* error = nullptr
		);
	};
}
