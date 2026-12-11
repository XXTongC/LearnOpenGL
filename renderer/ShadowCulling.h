#pragma once

#include "core.h"
#include "mesh/mesh.h"

namespace GLframework
{
	// Conservative world-space AABB of a mesh, derived from the geometry bounds
	// and the object's cached world matrix.
	struct ShadowCullBounds
	{
		glm::vec3 min{ 0.0f };
		glm::vec3 max{ 0.0f };
	};

	inline ShadowCullBounds computeShadowCullBounds(const Mesh& mesh)
	{
		ShadowCullBounds bounds{};
		const auto geometry = mesh.getGeometry();
		if (!geometry)
		{
			return bounds;
		}

		const glm::vec3 localMin = geometry->getBoundsMin();
		const glm::vec3 localMax = geometry->getBoundsMax();
		const glm::vec3 localCenter = (localMin + localMax) * 0.5f;
		const glm::vec3 localExtents = (localMax - localMin) * 0.5f;

		const glm::mat4 model = mesh.getModelMatrix();
		const glm::vec3 worldCenter = glm::vec3(model * glm::vec4(localCenter, 1.0f));
		const glm::mat3 basis(model);
		const glm::vec3 worldExtents =
			glm::abs(basis[0]) * localExtents.x +
			glm::abs(basis[1]) * localExtents.y +
			glm::abs(basis[2]) * localExtents.z;

		bounds.min = worldCenter - worldExtents;
		bounds.max = worldCenter + worldExtents;
		return bounds;
	}

	// Extracts the six frustum planes (left, right, bottom, top, near, far) from
	// a view-projection matrix (Gribb-Hartmann, OpenGL clip space -w..w).
	inline void buildFrustumPlanes(const glm::mat4& viewProjection, glm::vec4 planes[6])
	{
		const glm::vec4 row0(
			viewProjection[0][0], viewProjection[1][0], viewProjection[2][0], viewProjection[3][0]);
		const glm::vec4 row1(
			viewProjection[0][1], viewProjection[1][1], viewProjection[2][1], viewProjection[3][1]);
		const glm::vec4 row2(
			viewProjection[0][2], viewProjection[1][2], viewProjection[2][2], viewProjection[3][2]);
		const glm::vec4 row3(
			viewProjection[0][3], viewProjection[1][3], viewProjection[2][3], viewProjection[3][3]);

		planes[0] = row3 + row0;
		planes[1] = row3 - row0;
		planes[2] = row3 + row1;
		planes[3] = row3 - row1;
		planes[4] = row3 + row2;
		planes[5] = row3 - row2;

		for (int i = 0; i < 6; ++i)
		{
			const float length = glm::length(glm::vec3(planes[i]));
			if (length > 0.0f)
			{
				planes[i] /= length;
			}
		}
	}

	inline bool boundsIntersectFrustum(const ShadowCullBounds& bounds, const glm::vec4 planes[6])
	{
		for (int i = 0; i < 6; ++i)
		{
			const glm::vec4& plane = planes[i];
			const glm::vec3 positiveVertex(
				plane.x >= 0.0f ? bounds.max.x : bounds.min.x,
				plane.y >= 0.0f ? bounds.max.y : bounds.min.y,
				plane.z >= 0.0f ? bounds.max.z : bounds.min.z);

			if (glm::dot(glm::vec3(plane), positiveVertex) + plane.w < 0.0f)
			{
				return false;
			}
		}

		return true;
	}

	// Instanced meshes carry their transforms in per-instance matrices, which the
	// object-level AABB does not describe, so they are always treated as visible.
	inline bool isShadowCullable(const std::shared_ptr<Mesh>& mesh)
	{
		if (!mesh || !mesh->getGeometry())
		{
			return false;
		}

		return mesh->getType() != ObjectType::InstancedMesh;
	}

	inline bool isMeshVisibleInFrustum(
		const std::shared_ptr<Mesh>& mesh,
		const glm::vec4 planes[6]
	)
	{
		if (!isShadowCullable(mesh))
		{
			return true;
		}

		return boundsIntersectFrustum(computeShadowCullBounds(*mesh), planes);
	}
}
