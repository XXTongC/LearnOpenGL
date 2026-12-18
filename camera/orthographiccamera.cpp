#include "orthographiccamera.h"
#include <cmath>
#include <cstring>

namespace
{
	// OPT-07: bitwise float comparison, see camera.cpp.
	bool sameFloatBits(float a, float b)
	{
		return std::memcmp(&a, &b, sizeof(float)) == 0;
	}
}

OrthographicCamera::~OrthographicCamera()
{
	
}

void OrthographicCamera::scale(float deltaScale)
{
	mScale -= deltaScale;
} 

const glm::mat4& OrthographicCamera::getProjectionMatrix() const
{
	// OPT-07: the ortho projection depends on mL/mR/mT/mB, mNear/mFar and the
	// zoom exponent mScale. Those are public fields, so the cache validates all
	// of them on every call; any change triggers the exact same glm::ortho
	// expression as before.
	if (!mProjectionMatrixValid
		|| !sameFloatBits(mProjectionInputs.left, mL)
		|| !sameFloatBits(mProjectionInputs.right, mR)
		|| !sameFloatBits(mProjectionInputs.top, mT)
		|| !sameFloatBits(mProjectionInputs.bottom, mB)
		|| !sameFloatBits(mProjectionInputs.nearClip, mNear)
		|| !sameFloatBits(mProjectionInputs.farClip, mFar)
		|| !sameFloatBits(mProjectionInputs.scale, mScale))
	{
		const auto scale = static_cast<float>(std::pow(2.0, mScale));
		mProjectionMatrix = glm::ortho(mL * scale, mR * scale, mB * scale, mT * scale, mNear, mFar);
		mProjectionInputs.left = mL;
		mProjectionInputs.right = mR;
		mProjectionInputs.top = mT;
		mProjectionInputs.bottom = mB;
		mProjectionInputs.nearClip = mNear;
		mProjectionInputs.farClip = mFar;
		mProjectionInputs.scale = mScale;
		mProjectionMatrixValid = true;
	}
	return mProjectionMatrix;
}
