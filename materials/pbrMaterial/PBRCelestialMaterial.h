#pragma once

#include "PBRMaterial.h"

namespace GLframework
{
	// PBR material with a day/night split: the regular PBR lighting model
	// lights the day hemisphere, and a second (night) texture provides the
	// emissive city lights on the dark side. The blend is driven by the
	// sun direction, so a single sphere replaces the old two-sphere hack.
	class PBRCelestialMaterial : public PBRMaterial
	{
	public:
		PBRCelestialMaterial();

		void setNightMap(std::shared_ptr<Texture> texture);
		std::shared_ptr<Texture> getNightMap() const;

		void setSunPosition(glm::vec3 position);
		glm::vec3 getSunPosition() const;

		void setNightIntensity(float intensity);
		float getNightIntensity() const;

		void setNightAmbient(float intensity);
		float getNightAmbient() const;

		void setTerminatorRange(float start, float end);
		float getTerminatorStart() const;
		float getTerminatorEnd() const;

	private:
		std::shared_ptr<Texture> mNightMap{ nullptr };
		glm::vec3 mSunPosition{ 0.0f };
		float mNightIntensity{ 1.0f };
		float mNightAmbient{ 0.015f };
		float mTerminatorStart{ -0.05f };
		float mTerminatorEnd{ 0.06f };
	};
}
