#pragma once

#include "Frustum.h"
#include "mesh/mesh.h"

namespace GLframework
{
	struct VisibilityStats
	{
		int tested{};
		int rejected{};
		int unbounded{};
	};

	// Immutable per-view query. A default view accepts everything. The view
	// never changes the scene or the visibility of another camera/light.
	class VisibilityView
	{
	public:
		VisibilityView() = default;
		explicit VisibilityView(const glm::mat4& viewProjection)
			: mFrustum(Frustum::fromViewProjection(viewProjection)), mEnabled(true) {}

		bool intersectsSphere(const glm::vec3& center, float radius) const
		{
			return !mEnabled || radius < 0 || mFrustum.intersectsSphere(center, radius);
		}

		bool intersects(const WorldBounds& bounds) const
		{
			return !mEnabled || mFrustum.intersectsAabb(bounds.minimum, bounds.maximum);
		}

		bool visible(const Mesh& mesh, VisibilityStats* stats = nullptr) const
		{
			const auto* bounds = mEnabled && usesModelPosition(mesh) ? mesh.worldBounds() : nullptr;
			if (!bounds)
			{
				if (stats) ++stats->unbounded;
				return true;
			}
			const bool accepted = intersects(*bounds);
			if (stats)
			{
				++stats->tested;
				if (!accepted) ++stats->rejected;
			}
			return accepted;
		}

	private:
		// Opt in only shaders whose positions are bounded by the model AABB.
		// Screen, sky, clip-depth overrides, displacement, instance streams and new shaders pass through.
		static bool usesModelPosition(const Mesh& mesh)
		{
			const auto& material = mesh.getMaterialRef();
			if (!material) return false;
			switch (material->getMaterialType())
			{
			case MaterialType::PhongMaterial:
			case MaterialType::PBRMaterial:
			case MaterialType::PBRCelestialMaterial:
			case MaterialType::WhiteMaterial:
			case MaterialType::DepthMaterial:
			case MaterialType::OpacityMaskMaterial:
			case MaterialType::PhongEnvMaterial:
			case MaterialType::PhongEnvSphereMaterial:
			case MaterialType::PhongNormalMaterial:
			case MaterialType::PhongParallaxMaterial:
			case MaterialType::PhongShadowMaterial:
			case MaterialType::PhongCSMShadowMaterial:
			case MaterialType::PhongPointShadowMaterial:
			case MaterialType::UnlitTexturedMaterial:
				return true;
			default:
				return false;
			}
		}

		Frustum mFrustum{};
		bool mEnabled{};
	};
}
