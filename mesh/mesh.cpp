#include "mesh.h"

using namespace GLframework;



void Mesh::setGeometry(std::shared_ptr<Geometry> geometry)
{
	mGeometry = std::move(geometry);
	mBoundsValid = false;
}

void Mesh::setMaterial(std::shared_ptr<Material> material)
{
	mMaterial = material;
}

std::shared_ptr<Geometry> Mesh::getGeometry() const
{
	return mGeometry;
}

std::shared_ptr<Material> Mesh::getMaterial() const
{
	return mMaterial;
}

const std::shared_ptr<Material>& Mesh::getMaterialRef() const
{
	return mMaterial;
}

const WorldBounds* Mesh::worldBounds() const
{
	if (getType() != ObjectType::Mesh || !mGeometry || !mGeometry->hasPositionBounds())
	{
		return nullptr;
	}
	const auto model = getModelMatrix();
	if (mBoundsValid && mBoundsModel == model)
	{
		return &mCachedBounds;
	}
	// Only affine transforms preserve this center/half-extents construction.
	if (model[0].w != 0 || model[1].w != 0 || model[2].w != 0 || model[3].w != 1)
	{
		return nullptr;
	}
	const auto lo = mGeometry->getBoundsMin();
	const auto hi = mGeometry->getBoundsMax();
	const auto halfSize = (hi - lo) * 0.5f;
	const glm::vec3 center(model * glm::vec4((lo + hi) * 0.5f, 1.0f));
	const glm::mat3 basis(model);
	const auto extent = glm::abs(basis[0]) * halfSize.x
		+ glm::abs(basis[1]) * halfSize.y
		+ glm::abs(basis[2]) * halfSize.z;
	const WorldBounds bounds{ center - extent, center + extent };
	for (int axis = 0; axis < 3; ++axis)
	{
		if (!std::isfinite(bounds.minimum[axis]) || !std::isfinite(bounds.maximum[axis]))
		{
			return nullptr;
		}
	}
	mBoundsModel = model;
	mCachedBounds = bounds;
	mBoundsValid = true;
	return &mCachedBounds;
}
