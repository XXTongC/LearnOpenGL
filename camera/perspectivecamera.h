#pragma once
#include "camera.h"

class PerspectiveCamera : public Camera
{
public:
	PerspectiveCamera(glm::vec3 position = { 0.0f, 0.0f, 5.0f }, glm::vec3 up = { 0.0f,1.0f,0.0f }, glm::vec3 right = { 1.0f,0.0f,0.0f }
		,float mfovy = 0.0f, float maspect = 0.0f, float mnear = 0.0f, float mfar = 0.0f)
		:Camera(position, up, right),mFovy(mfovy),mAspect(maspect)
	{
		mNear = mnear;
		mFar = mfar;
	}

	PerspectiveCamera(
		float mfovy = 0.0f, float maspect = 0.0f, float mnear = 0.0f, float mfar = 0.0f)
		:Camera(),mFovy(mfovy), mAspect(maspect)
	{
		mNear = mnear;
		mFar = mfar;
	}
	~PerspectiveCamera();
	void setFovy(float value);
	void setAspect(float value);
	float getFovy() const;
	float getAspect()const;

	// OPT-07: cached projection; revalidated against the raw parameter values
	// because the fields are public and written directly by the viewport,
	// document reload, editor property commands and solvers.
	const glm::mat4& getProjectionMatrix() const override;
	void scale(float deltaScale) override;
public:
	float mFovy;
	float mAspect;

private:
	struct ProjectionInputs
	{
		float fovy;
		float aspect;
		float nearClip;
		float farClip;
	};

	mutable glm::mat4 mProjectionMatrix{ 1.0f };
	mutable ProjectionInputs mProjectionInputs{};
	mutable bool mProjectionMatrixValid{ false };
};
