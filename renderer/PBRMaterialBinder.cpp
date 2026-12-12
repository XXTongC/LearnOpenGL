#include "PBRMaterialBinder.h"

#include "camera/camera.h"
#include "framework/shader.h"
#include "materials/pbrMaterial/PBRCelestialMaterial.h"
#include "materials/pbrMaterial/PBRMaterial.h"
#include "mesh/mesh.h"
#include "renderer/LightResourceBinder.h"
#include "renderer/MaterialBindingContext.h"
#include "renderer/PBRIBLResourceBinder.h"
#include "renderer/PBRObjectUniformBinder.h"
#include "renderer/PerObjectUniformBuffer.h"
#include "renderer/PBRShadowResourceBinder.h"
#include "renderer/PBRSurfaceResourceBinder.h"

using namespace GLframework;

void PBRMaterialBinder::bindPass(
	const std::shared_ptr<Shader>& shader,
	const MaterialBindingContext& context
)
{
	if (!shader || context.camera == nullptr)
	{
		return;
	}

	PerObjectUniformBuffer::getInstance().uploadFrame(context.camera->getViewMatrix(), context.camera->getProjectionMatrix());

	LightResourceBinder::bindForwardLights(shader, context.dirLight, context.spotLight, context.getPointLights(), context.ambient);
	PBRShadowResourceBinder::bind(shader, context);
	PBRIBLResourceBinder::bindFrame(shader, context.environmentTargets);
}

bool PBRMaterialBinder::bindObject(
	const std::shared_ptr<Shader>& shader,
	const std::shared_ptr<PBRMaterial>& material,
	const std::shared_ptr<Mesh>& mesh,
	const MaterialBindingContext& context,
	bool bindMaterialLayer
)
{
	if (!shader || !material || !mesh || context.camera == nullptr)
	{
		return false;
	}

	PerObjectUniformBuffer::getInstance().uploadObject(
		mesh->getModelMatrix(),
		mesh->getNormalMatrix(),
		context.camera->mPosition,
		material->getOpacity()
	);
	if (!bindMaterialLayer)
	{
		return true;
	}

	PBRSurfaceResourceBinder::bind(shader, material);
	PBRIBLResourceBinder::bindMaterial(shader, material, context.environmentTargets);

	if (material->getMaterialType() == MaterialType::PBRCelestialMaterial)
	{
		const auto celestial = std::static_pointer_cast<PBRCelestialMaterial>(material);
		const auto nightMap = celestial->getNightMap();
		shader->setInt("useCelestialNightMap", nightMap ? 1 : 0);
		if (nightMap)
		{
			shader->setInt("celestialNightMap", nightMap->getUnit());
			nightMap->Bind();
		}
		shader->setVector3("celestialSunPosition", celestial->getSunPosition());
		shader->setFloat("celestialNightIntensity", celestial->getNightIntensity());
		shader->setFloat("celestialNightAmbient", celestial->getNightAmbient());
		shader->setFloat("celestialTermStart", celestial->getTerminatorStart());
		shader->setFloat("celestialTermEnd", celestial->getTerminatorEnd());
	}

	return true;
}

bool PBRMaterialBinder::bind(
	const std::shared_ptr<Shader>& shader,
	const std::shared_ptr<PBRMaterial>& material,
	const std::shared_ptr<Mesh>& mesh,
	const MaterialBindingContext& context
)
{
	bindPass(shader, context);
	return bindObject(shader, material, mesh, context);
}
