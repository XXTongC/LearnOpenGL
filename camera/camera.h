#pragma once
#include "core.h"

class Camera
{
public:
	Camera(glm::vec3 position = { 0.0f, 0.0f, 5.0f }, glm::vec3 up= { 0.0f,1.0f,0.0f }, glm::vec3 right= { 1.0f,0.0f,0.0f })
		:mPosition(position),mUp(up),mRight(right)
	{}
	virtual ~Camera();

	// OPT-07: the view matrix is a pure function of mPosition/mUp/mRight.
	// Those fields are public and written directly (orbit/trackball controls,
	// scene reload, editor tools, verification probes), so the cache
	// revalidates the raw input values on each call instead of relying on a
	// dirty flag that such writes would have to remember to set. The returned
	// reference points at the cached matrix and stays valid until the camera is
	// modified again (single-threaded render/main thread use).
	const glm::mat4& getViewMatrix() const;
	virtual const glm::mat4& getProjectionMatrix() const;
	virtual void scale(float deltaScale);
public:
	glm::vec3 mPosition;
	glm::vec3 mUp;
	glm::vec3 mRight;
	float mNear;
	float mFar;
private:
	struct ViewInputs
	{
		glm::vec3 position;
		glm::vec3 up;
		glm::vec3 right;
	};

	mutable glm::mat4 mViewMatrix{ 1.0f };
	mutable ViewInputs mViewInputs{};
	mutable bool mViewMatrixValid{ false };
};
