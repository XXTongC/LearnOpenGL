#include "PBRSceneRenderPass.h"

#include <algorithm>
#include <iostream>

#include "framework/shader.h"
#include "materials/pbrMaterial/PBRMaterial.h"
#include "mesh/mesh.h"
#include "renderer/MaterialBindingContext.h"
#include "renderer/MeshDraw.h"
#include "renderer/PBRMaterialBinder.h"
#include "renderer/RenderState.h"
#include "renderer/ShaderLibrary.h"

using namespace GLframework;

namespace
{
	bool materialUsesGroup(const std::shared_ptr<Mesh>& mesh, MaterialType group)
	{
		if (!mesh)
		{
			return false;
		}
		const auto material = mesh->getMaterial();
		if (!material)
		{
			return false;
		}
		const auto type = material->getMaterialType();
		if (type != MaterialType::PBRMaterial
			&& type != MaterialType::PBRCelestialMaterial
			&& type != MaterialType::PBRInstancedMaterial)
		{
			return false;
		}
		return type == group;
	}

	std::shared_ptr<PBRMaterial> pbrMaterialOf(const std::shared_ptr<Mesh>& mesh)
	{
		return std::static_pointer_cast<PBRMaterial>(mesh->getMaterial());
	}

	bool drawWithBoundPass(
		const std::shared_ptr<Mesh>& mesh,
		const std::shared_ptr<Shader>& shader,
		const MaterialBindingContext& bindingContext,
		const Material*& lastMaterial
	)
	{
		const auto material = pbrMaterialOf(mesh);
		const bool materialChanged = lastMaterial != material.get();
		if (materialChanged)
		{
			RenderState::applyMaterialState(*material);
			lastMaterial = material.get();
		}

		if (!PBRMaterialBinder::bindObject(shader, material, mesh, bindingContext, materialChanged))
		{
			std::cout << "PBRSceneRenderPass: PBR material binding failed\n";
		}

		return MeshDraw::drawIndexed(mesh);
	}
}

int PBRSceneRenderPass::render(
	const std::vector<std::shared_ptr<Mesh>>& pbrOpacityObjects,
	const std::vector<std::shared_ptr<Mesh>>& pbrTransparentObjects,
	const ShaderLibrary& shaderLibrary,
	const MaterialBindingContext& bindingContext
) const
{
	int drawCalls = 0;

	// Opaque draws are depth-tested, so grouping them by material is free and
	// turns most material changes into cache hits; transparent draws keep their
	// order.
	std::vector<std::shared_ptr<Mesh>> opaqueSorted = pbrOpacityObjects;
	std::stable_sort(
		opaqueSorted.begin(),
		opaqueSorted.end(),
		[](const std::shared_ptr<Mesh>& a, const std::shared_ptr<Mesh>& b)
		{
			return a->getMaterial().get() < b->getMaterial().get();
		}
	);

	RenderState::invalidateCache();

	// Two draw groups (plain PBR and celestial PBR) share one shader each, so the
	// pass-level constants are bound once per group instead of once per object.
	const MaterialType groups[] = {
		MaterialType::PBRMaterial,
		MaterialType::PBRCelestialMaterial,
		MaterialType::PBRInstancedMaterial
	};
	for (const MaterialType group : groups)
	{
		const auto shader = shaderLibrary.get(group);
		if (shader == nullptr)
		{
			continue;
		}

		bool hasObjects = false;
		for (const auto& mesh : opaqueSorted)
		{
			if (materialUsesGroup(mesh, group))
			{
				hasObjects = true;
				break;
			}
		}
		if (!hasObjects)
		{
			for (const auto& mesh : pbrTransparentObjects)
			{
				if (materialUsesGroup(mesh, group))
				{
					hasObjects = true;
					break;
				}
			}
		}
		if (!hasObjects)
		{
			continue;
		}

		shader->begin();
		PBRMaterialBinder::bindPass(shader, bindingContext);

		const Material* lastMaterial = nullptr;
		for (const auto& mesh : opaqueSorted)
		{
			if (materialUsesGroup(mesh, group) && drawWithBoundPass(mesh, shader, bindingContext, lastMaterial))
			{
				++drawCalls;
			}
		}

		for (const auto& mesh : pbrTransparentObjects)
		{
			if (materialUsesGroup(mesh, group) && drawWithBoundPass(mesh, shader, bindingContext, lastMaterial))
			{
				++drawCalls;
			}
		}

		shader->end();
	}

	return drawCalls;
}
