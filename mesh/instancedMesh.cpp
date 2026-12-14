#include "instancedMesh.h"
#include <algorithm>
using namespace GLframework;

void InstancedMesh::sortMatrix(glm::mat4 viewMatrix)
{
	// Reordering only changes the upload order; stable instance indices keep
	// their identity (picking maps a visible slot back through
	// getStableIndexForVisibleSlot).
	std::sort(mVisibleInstanceIndices.begin(), mVisibleInstanceIndices.end(),
		[this, viewMatrix](const std::uint32_t leftIndex, const std::uint32_t rightIndex)
	{
		const glm::mat4& leftMatrix = mInstanceMatrices[leftIndex];
		const glm::mat4& rightMatrix = mInstanceMatrices[rightIndex];
		const glm::vec4 leftWorld = leftMatrix * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
		const glm::vec4 rightWorld = rightMatrix * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
		const glm::vec4 leftCamera = viewMatrix * leftWorld;
		const glm::vec4 rightCamera = viewMatrix * rightWorld;
		return leftCamera.z < rightCamera.z;
	});

	mVisibleMatrices.clear();
	mVisibleMatrices.reserve(mVisibleInstanceIndices.size());
	for (const std::uint32_t stableIndex : mVisibleInstanceIndices)
	{
		mVisibleMatrices.push_back(mInstanceMatrices[stableIndex]);
	}
}


int InstancedMesh::getMatricesUpdateState() const
{
	return mMatricesUpdateState;
}

void InstancedMesh::setMatricesUpdateState(int value)
{
	mMatricesUpdateState = value;
}

void InstancedMesh::updateMatrices()
{
	mMatricesUpdateState = 0;
	// Rebuild the compact upload list from the stable subset, then upload it.
	// Legacy loaders write mInstanceMatrices directly and rely on this call; the
	// caller must call markInstanceMatricesChanged() when the content changed.
	mVisibleMatrices.clear();
	mVisibleMatrices.reserve(mVisibleInstanceIndices.size());
	for (const std::uint32_t stableIndex : mVisibleInstanceIndices)
	{
		if (stableIndex < mInstanceMatrices.size())
		{
			mVisibleMatrices.push_back(mInstanceMatrices[stableIndex]);
		}
	}
	uploadVisibleMatrices();
}


unsigned int InstancedMesh::getMatrixVbo() const
{
	return mMatrixVbo;
}

void InstancedMesh::setMatrixVbo(unsigned int value)
{
	mMatrixVbo = value;
}



unsigned int InstancedMesh::getInstanceCount() const
{
	return mInstanceCount;
}

void InstancedMesh::setInstanceCount(unsigned int value)
{
	const unsigned int bounded = std::min<unsigned int>(value, static_cast<unsigned int>(mInstanceMatrices.size()));
	mVisibleInstanceIndices.resize(bounded);
	for (unsigned int index = 0; index < bounded; ++index)
	{
		mVisibleInstanceIndices[index] = index;
	}
	mInstanceCount = bounded;
	updateMatrices();
}
