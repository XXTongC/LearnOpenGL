#pragma once

#include "Frustum.h"
#include <cmath>

namespace GLframework
{
	// Test the transformed local box against one light view. Using the
	// absolute basis preserves a conservative extent for non-uniform scale,
	// reflection and shear. Degenerate input must never erase a caster.
	inline bool shadowInstanceVisible(const Frustum& frustum, const glm::mat4& world,
		const glm::vec3& localCenter, const glm::vec3& halfSize)
	{
		if (world[0].w != 0 || world[1].w != 0 || world[2].w != 0 || world[3].w != 1)
			return true;
		const glm::vec3 center(world * glm::vec4(localCenter, 1));
		const glm::mat3 basis(world);
		const auto extent = glm::abs(basis[0]) * halfSize.x + glm::abs(basis[1]) * halfSize.y
			+ glm::abs(basis[2]) * halfSize.z;
		const auto lo = center - extent, hi = center + extent;
		for (int axis = 0; axis < 3; ++axis)
			if (halfSize[axis] < 0 || !std::isfinite(lo[axis]) || !std::isfinite(hi[axis]))
				return true;
		return frustum.intersectsAabb(lo, hi);
	}
}
