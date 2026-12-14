#include "gamecameracontrol.h"

GameCameraControl::~GameCameraControl()
{
	
}

bool GameCameraControl::isNavigationModifierHeld() const
{
	// UE-style viewport navigation: hold the right mouse button and use WASD.
	// Maya-style viewport navigation: hold Alt and use WASD.  A bare WASD press
	// must never move the camera, otherwise typing or shortcuts would steer it.
	if (mRightMouseDown)
	{
		return true;
	}
	const auto leftAlt = mKeyMap.find(GLFW_KEY_LEFT_ALT);
	if (leftAlt != mKeyMap.end() && leftAlt->second)
	{
		return true;
	}
	const auto rightAlt = mKeyMap.find(GLFW_KEY_RIGHT_ALT);
	if (rightAlt != mKeyMap.end() && rightAlt->second)
	{
		return true;
	}
	return false;
}

void GameCameraControl::update()
{
	if (mCamera == nullptr)
	{
		return;
	}
	if (!isNavigationModifierHeld())
	{
		return;
	}

	//最终的移动方向
	glm::vec3 direction(0.0f);
	auto front = glm::cross(mCamera->mUp, mCamera->mRight);
	auto right = mCamera->mRight;
	auto up = glm::vec3{0.0f,1.0f,0.0f};
	if(mKeyMap[GLFW_KEY_W])
		direction += front;
	if (mKeyMap[GLFW_KEY_S])
		direction -= front;
	if (mKeyMap[GLFW_KEY_A])
		direction -= right;
	if (mKeyMap[GLFW_KEY_D])
		direction += right;
	if (mKeyMap[GLFW_KEY_SPACE])
		direction += up;
	if (mKeyMap[GLFW_KEY_LEFT_CONTROL])
		direction -= up;
	if (glm::length(direction) != 0.0f)
	{
		direction = glm::normalize(direction);
		mCamera->mPosition += direction * mMoveSpeed;
		mEdited = true;
	}
}


void GameCameraControl::pitch(float angle)
{
	mPicth += angle;
	if(mPicth>89.0f||mPicth<-89.0f)
	{
		mPicth -= angle;
		return;
	}
	//gamecameracontrol中，pitch不会影响mPosition
	auto mat = glm::rotate(glm::mat4(1.0f), glm::radians(angle), mCamera->mRight);
	mCamera->mUp = mat * glm::vec4(mCamera->mUp, 0.0f);
}

void GameCameraControl::yaw(float angle)
{
	auto mat = glm::rotate(glm::mat4(1.0f), glm::radians(angle), glm::vec3{ 0.0f,1.0f,0.0f });
	mCamera->mUp = mat * glm::vec4(mCamera->mUp, 0.0f);
	mCamera->mRight = mat * glm::vec4(mCamera->mRight, 0.0f);
}


void GameCameraControl::onCursor(double xpos, double ypos)
{
	//1 计算经线和纬线旋转的增量角度（正负性）
	float deltaX = (xpos - mCurrentX) * mSensitivity;
	float deltaY = (ypos - mCurrentY) * mSensitivity;

	//2 分开pitch和yaw角的各自计算
	//并且记得反转一下x,y以适应主观变换
	if (mRightMouseDown)
	{
		pitch(-deltaY);
		yaw(-deltaX);
		mEdited = true;
	}
	

	mCurrentX = xpos;
	mCurrentY = ypos;
}
