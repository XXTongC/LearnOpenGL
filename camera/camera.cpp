#include "camera.h"

#include <cstring>

namespace
{
	// OPT-07: compare raw float bits so the cache is an exact memoisation of the
	// inputs that glm::lookAt consumes. Bitwise equality never treats a changed
	// value as unchanged (and a repeated value is always a hit), so the cached
	// matrix is bit-for-bit what the uncached branch would have computed.
	bool sameFloatBits(float a, float b)
	{
		return std::memcmp(&a, &b, sizeof(float)) == 0;
	}

	bool sameVec3Bits(const glm::vec3& a, const glm::vec3& b)
	{
		return sameFloatBits(a.x, b.x)
			&& sameFloatBits(a.y, b.y)
			&& sameFloatBits(a.z, b.z);
	}
}

Camera::~Camera()
{
	
}

void Camera::scale(float deltaScale)
{
	
}

const glm::mat4& Camera::getViewMatrix() const
{
	// OPT-07: view = lookAt(mPosition, mPosition + cross(mUp, mRight), mUp).
	// mPosition/mUp/mRight are public and written directly by camera controls,
	// scene reload and editor probes, so the cache validates the raw inputs
	// instead of trusting a dirty flag. Any change to position, up or right is
	// picked up by the very next call.
	if (!mViewMatrixValid
		|| !sameVec3Bits(mViewInputs.position, mPosition)
		|| !sameVec3Bits(mViewInputs.up, mUp)
		|| !sameVec3Bits(mViewInputs.right, mRight))
	{
		const glm::vec3 front = glm::cross(mUp, mRight);
		const glm::vec3 center = mPosition + front;
		mViewMatrix = glm::lookAt(mPosition, center, mUp);
		mViewInputs.position = mPosition;
		mViewInputs.up = mUp;
		mViewInputs.right = mRight;
		mViewMatrixValid = true;
	}
	return mViewMatrix;
}

const glm::mat4& Camera::getProjectionMatrix() const
{
	static const glm::mat4 identity = glm::identity<glm::mat4>();
	return identity;
}
