#pragma once

#include <glm/glm.hpp>
#include <cmath>

namespace GLframework
{
	// View-frustum planes extracted from a view-projection matrix (Gribb/Hartmann).
	// Planes point inward: a point is inside when dot(plane, vec4(p,1)) >= 0.
	class Frustum
	{
	public:
		static Frustum fromViewProjection(const glm::mat4& viewProjection)
		{
			Frustum frustum;
			const glm::mat4& m = viewProjection;
			frustum.mPlanes[0] = glm::vec4(m[0][3] + m[0][0], m[1][3] + m[1][0], m[2][3] + m[2][0], m[3][3] + m[3][0]);
			frustum.mPlanes[1] = glm::vec4(m[0][3] - m[0][0], m[1][3] - m[1][0], m[2][3] - m[2][0], m[3][3] - m[3][0]);
			frustum.mPlanes[2] = glm::vec4(m[0][3] + m[0][1], m[1][3] + m[1][1], m[2][3] + m[2][1], m[3][3] + m[3][1]);
			frustum.mPlanes[3] = glm::vec4(m[0][3] - m[0][1], m[1][3] - m[1][1], m[2][3] - m[2][1], m[3][3] - m[3][1]);
			frustum.mPlanes[4] = glm::vec4(m[0][3] + m[0][2], m[1][3] + m[1][2], m[2][3] + m[2][2], m[3][3] + m[3][2]);
			frustum.mPlanes[5] = glm::vec4(m[0][3] - m[0][2], m[1][3] - m[1][2], m[2][3] - m[2][2], m[3][3] - m[3][2]);
			for (auto& plane : frustum.mPlanes)
			{
				const float length = glm::length(glm::vec3(plane));
				if (!(length > 0.0f) || !std::isfinite(length) || !std::isfinite(plane.w))
				{
					return Frustum{}; // Invalid view: fail open on every plane.
				}
				plane /= length;
			}
			return frustum;
		}

		bool intersectsSphere(const glm::vec3& center, float radius) const
		{
			for (const auto& plane : mPlanes)
			{
				if (glm::dot(glm::vec3(plane), center) + plane.w < -radius - tolerance(plane, center))
				{
					return false;
				}
			}
			return true;
		}

		bool intersectsAabb(const glm::vec3& minimum, const glm::vec3& maximum) const
		{
			if (minimum.x > maximum.x || minimum.y > maximum.y || minimum.z > maximum.z)
			{
				return true;
			}
			for (const auto& plane : mPlanes)
			{
				const glm::vec3 positive{
					plane.x >= 0.0f ? maximum.x : minimum.x,
					plane.y >= 0.0f ? maximum.y : minimum.y,
					plane.z >= 0.0f ? maximum.z : minimum.z,
				};
				if (glm::dot(glm::vec3(plane), positive) + plane.w < -tolerance(plane, positive))
				{
					return false;
				}
			}
			return true;
		}

	private:
		// Plane extraction and a world-space dot product can round a touching
		// bound just outside. Keep a small scale-dependent safety margin.
		static float tolerance(const glm::vec4& plane, const glm::vec3& point)
		{
			return 1e-6f * (1.0f + std::abs(plane.w)
				+ std::abs(plane.x * point.x) + std::abs(plane.y * point.y) + std::abs(plane.z * point.z));
		}

		glm::vec4 mPlanes[6]{};
	};
}
