#include "PBRCelestialMaterial.h"

#include <utility>

using namespace GLframework;

PBRCelestialMaterial::PBRCelestialMaterial()
{
	setMaterialType(MaterialType::PBRCelestialMaterial);
}

void PBRCelestialMaterial::setNightMap(std::shared_ptr<Texture> texture)
{
	mNightMap = std::move(texture);
}

std::shared_ptr<Texture> PBRCelestialMaterial::getNightMap() const
{
	return mNightMap;
}

void PBRCelestialMaterial::setSunPosition(glm::vec3 position)
{
	mSunPosition = position;
}

glm::vec3 PBRCelestialMaterial::getSunPosition() const
{
	return mSunPosition;
}

void PBRCelestialMaterial::setNightIntensity(float intensity)
{
	mNightIntensity = intensity;
}

float PBRCelestialMaterial::getNightIntensity() const
{
	return mNightIntensity;
}

void PBRCelestialMaterial::setNightAmbient(float intensity)
{
	mNightAmbient = intensity;
}

float PBRCelestialMaterial::getNightAmbient() const
{
	return mNightAmbient;
}

void PBRCelestialMaterial::setTerminatorRange(float start, float end)
{
	mTerminatorStart = start;
	mTerminatorEnd = end;
}

float PBRCelestialMaterial::getTerminatorStart() const
{
	return mTerminatorStart;
}

float PBRCelestialMaterial::getTerminatorEnd() const
{
	return mTerminatorEnd;
}
