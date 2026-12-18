#include "LightResourceBinder.h"

#include <cstdio>
#include <string>

#include "framework/shader.h"
#include "light/ambientLight.h"
#include "light/directionalLight.h"
#include "light/pointLight.h"
#include "light/shadow/pointLightShadow/pointLightShadow.h"
#include "light/spotLight.h"

using namespace GLframework;

void LightResourceBinder::bindForwardLights(
	const std::shared_ptr<Shader>& shader,
	const std::shared_ptr<DirectionalLight>& dirLight,
	const std::shared_ptr<SpotLight>& spotLight,
	const std::vector<std::shared_ptr<PointLight>>& pointLights,
	const std::shared_ptr<AmbientLight>& ambient
)
{
	shader->setVector3("spotLight.position", spotLight->getPosition());
	shader->setVector3("spotLight.color", spotLight->getColor());
	shader->setFloat("spotLight.specularIntensity", spotLight->getSpecularIntensity());
	shader->setVector3("spotLight.targetDirection", spotLight->getDirection());
	shader->setFloat("spotLight.innerLine", glm::cos(glm::radians(spotLight->getInnerAngle())));
	shader->setFloat("spotLight.outLine", glm::cos(glm::radians(spotLight->getOutAngle())));

	shader->setVector3("directionalLight.color", dirLight->getColor());
	shader->setVector3("directionalLight.direction", dirLight->getDirection());
	shader->setFloat("directionalLight.specularIntensity", dirLight->getSpecularIntensity());
	shader->setFloat("directionalLight.intensity", dirLight->getIntensity());

	for (size_t i = 0; i < pointLights.size(); i++)
	{
		const auto& pointLight = pointLights[i];
		// OPT-03: build the uniform names in stack buffers instead of
		// concatenating std::string temporaries per light per bind; the
		// string_view setters hash the buffer in place (no allocation).
		char colorName[64];
		char positionName[64];
		char specularIntensityName[64];
		char k2Name[64];
		char k1Name[64];
		char k0Name[64];
		std::snprintf(colorName, sizeof(colorName), "pointLights[%zu].color", i);
		std::snprintf(positionName, sizeof(positionName), "pointLights[%zu].position", i);
		std::snprintf(specularIntensityName, sizeof(specularIntensityName), "pointLights[%zu].specularIntensity", i);
		std::snprintf(k2Name, sizeof(k2Name), "pointLights[%zu].k2", i);
		std::snprintf(k1Name, sizeof(k1Name), "pointLights[%zu].k1", i);
		std::snprintf(k0Name, sizeof(k0Name), "pointLights[%zu].k0", i);

		shader->setVector3(colorName, pointLight->getColor());
		shader->setVector3(positionName, pointLight->getPosition());
		shader->setFloat(specularIntensityName, pointLight->getSpecularIntensity());
		shader->setFloat(k2Name, pointLight->getK2());
		shader->setFloat(k1Name, pointLight->getK1());
		shader->setFloat(k0Name, pointLight->getK0());
	}
	shader->setInt("POINT_LIGHT_NUM", PointLightShadow::getMAX_POINT_LIGHT());

	shader->setVector3("ambientColor", ambient->getColor());
}
