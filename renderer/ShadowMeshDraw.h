#pragma once

#include <memory>
#include <vector>

namespace GLframework
{
	class Mesh;
	class Shader;

	class ShadowMeshDraw
	{
	public:
		static bool isPostProcessPass(const std::vector<std::shared_ptr<Mesh>>& meshes);
		static bool drawOpaque(const std::shared_ptr<Mesh>& mesh, Shader& shader);
		static bool draw(const std::shared_ptr<Mesh>& mesh);
	};
}
