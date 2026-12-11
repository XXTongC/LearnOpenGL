#pragma once

#include <glm/glm.hpp>

#include "material.h"

namespace GLframework
{
	// View-dependent rim glow rendered on a slightly larger shell around a
	// planet. Additive blending, no depth writes, inner faces only: the result
	// is a halo that only shows where the shell is not occluded by the planet.
	class AtmosphereMaterial : public Material
	{
	public:
		AtmosphereMaterial();

		void setColor(const glm::vec3& color);
		const glm::vec3& getColor() const;

		void setIntensity(float intensity);
		float getIntensity() const;

		void setSunPosition(const glm::vec3& position);
		const glm::vec3& getSunPosition() const;

		void setRadii(float planetRadius, float shellRadius);
		void setScaleHeight(float scaleHeight);
		float getScaleHeight() const;
		float getPlanetRadius() const;
		float getShellRadius() const;

	private:
		glm::vec3 mColor{ 0.30f, 0.55f, 1.0f };
		float mIntensity{ 1.0f };
		glm::vec3 mSunPosition{ 0.0f };
		float mPlanetRadius{ 1.0f };
		float mShellRadius{ 1.3f };
		float mScaleHeight{ 0.1f };
	};
}

