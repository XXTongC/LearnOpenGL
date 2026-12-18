#include "perspectivecamera.h"

#include <cstring>

namespace
{
	// OPT-07: bitwise float comparison, see camera.cpp. Keeps the cached
	// projection identical to the uncached glm::perspective evaluation.
	bool sameFloatBits(float a, float b)
	{
		return std::memcmp(&a, &b, sizeof(float)) == 0;
	}
}

PerspectiveCamera::~PerspectiveCamera()
{
	
}

void PerspectiveCamera::setFovy(float value)
{
	mFovy = value;
}

void PerspectiveCamera::setAspect(float value)
{
	//mAspect = value;
}

void PerspectiveCamera::scale(float deltaScale)
{
	auto front = glm::cross(mUp, mRight);
	mPosition += front * deltaScale;
}

float PerspectiveCamera::getAspect() const
{
	return mAspect;
}

float PerspectiveCamera::getFovy() const
{
	return mFovy;
}


const glm::mat4& PerspectiveCamera::getProjectionMatrix() const
{
	// OPT-07: projection depends only on mFovy (degrees), mAspect, mNear and
	// mFar. All four are public fields mutated directly in several places, so
	// the cache compares the raw values on every call and recomputes as soon
	// as any of them changes (FOV zoom, resize, near/far edits, reload).
	if (!mProjectionMatrixValid
		|| !sameFloatBits(mProjectionInputs.fovy, mFovy)
		|| !sameFloatBits(mProjectionInputs.aspect, mAspect)
		|| !sameFloatBits(mProjectionInputs.nearClip, mNear)
		|| !sameFloatBits(mProjectionInputs.farClip, mFar))
	{
		// mFovy is an angle in degrees and must be converted to radians.
		mProjectionMatrix = glm::perspective(glm::radians(mFovy), mAspect, mNear, mFar);
		mProjectionInputs.fovy = mFovy;
		mProjectionInputs.aspect = mAspect;
		mProjectionInputs.nearClip = mNear;
		mProjectionInputs.farClip = mFar;
		mProjectionMatrixValid = true;
	}
	return mProjectionMatrix;
}
