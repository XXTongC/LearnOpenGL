#include "atmosphereMaterial.h"

#include "MaterialTypes.h"

using namespace GLframework;

AtmosphereMaterial::AtmosphereMaterial()
{
	setMaterialType(MaterialType::AtmosphereMaterial);
	setDepthWrite(false);
	// The glow must never be occluded by depth: it is redrawn as a background
	// layer before the opaque scene, and nearer objects cover it by overdraw.
	setDepthTest(false);
	setColorBlendState(true);
	setSFactor(GL_ONE);
	setDFactor(GL_ONE);
	setFaceCullingState(true);
	setCullFace(GL_FRONT);
}

void AtmosphereMaterial::setColor(const glm::vec3& color)
{
	mColor = color;
}

const glm::vec3& AtmosphereMaterial::getColor() const
{
	return mColor;
}

void AtmosphereMaterial::setIntensity(float intensity)
{
	mIntensity = intensity;
}

float AtmosphereMaterial::getIntensity() const
{
	return mIntensity;
}

void AtmosphereMaterial::setSunPosition(const glm::vec3& position)
{
	mSunPosition = position;
}

const glm::vec3& AtmosphereMaterial::getSunPosition() const
{
	return mSunPosition;
}

void AtmosphereMaterial::setRadii(float planetRadius, float shellRadius)
{
	mPlanetRadius = planetRadius;
	mShellRadius = shellRadius;
}

float AtmosphereMaterial::getPlanetRadius() const
{
	return mPlanetRadius;
}

float AtmosphereMaterial::getShellRadius() const
{
	return mShellRadius;
}

void AtmosphereMaterial::setScaleHeight(float scaleHeight)
{
	mScaleHeight = scaleHeight;
}

float AtmosphereMaterial::getScaleHeight() const
{
	return mScaleHeight;
}

