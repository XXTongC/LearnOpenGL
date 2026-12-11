#pragma once

#include "material.h"
#include "texture.h"

#include <memory>
#include <utility>

namespace GLframework
{
	// Unlit textured material: final color = texture * intensity, no lighting.
	// Used by the sun disc and by the Earth night-side sphere (solar system demo).
	class UnlitTexturedMaterial : public Material
	{
	public:
		UnlitTexturedMaterial()
		{
			setMaterialType(MaterialType::UnlitTexturedMaterial);
		}

		UnlitTexturedMaterial(std::shared_ptr<Texture> diffuse, float intensity)
			: mDiffuse(std::move(diffuse)), mIntensity(intensity)
		{
			setMaterialType(MaterialType::UnlitTexturedMaterial);
		}

		void setDiffuseTexture(std::shared_ptr<Texture> diffuse)
		{
			mDiffuse = std::move(diffuse);
		}

		const std::shared_ptr<Texture>& getDiffuseTexture() const
		{
			return mDiffuse;
		}

		void setIntensity(float intensity)
		{
			mIntensity = intensity;
		}

		float getIntensity() const
		{
			return mIntensity;
		}

	private:
		std::shared_ptr<Texture> mDiffuse{ nullptr };
		float mIntensity{ 1.0f };
	};
}
