#include "ShadowMeshDraw.h"

#include "framework/shader.h"
#include "materials/material.h"
#include "mesh/mesh.h"
#include "renderer/MeshDraw.h"

using namespace GLframework;

bool ShadowMeshDraw::isPostProcessPass(const std::vector<std::shared_ptr<Mesh>>& meshes)
{
	for (const auto& mesh : meshes)
	{
		const auto material = mesh ? mesh->getMaterial() : nullptr;
		if (!material || material->getMaterialType() != MaterialType::ScreenMaterial)
		{
			return false;
		}
	}

	return true;
}

bool ShadowMeshDraw::drawOpaque(const std::shared_ptr<Mesh>& mesh, Shader& shader)
{
	if (!mesh || !mesh->getCastShadow()) return false;
	const auto& material = mesh->getMaterialRef();
	const bool instanceStream = mesh->getType() == ObjectType::InstancedMesh
		&& material && material->getMaterialType() == MaterialType::PBRInstancedMaterial;
	shader.setInt("useInstanceMatrix", instanceStream ? 1 : 0);
	shader.setMat4("modelMatrix", mesh->getModelMatrix());
	return MeshDraw::drawIndexed(mesh);
}

bool ShadowMeshDraw::draw(const std::shared_ptr<Mesh>& mesh)
{
	// Opt-out casters (asteroid belt, effect meshes) skip every shadow pass.
	if (!mesh || !mesh->getCastShadow())
	{
		return false;
	}
	return MeshDraw::drawIndexed(mesh);
}
