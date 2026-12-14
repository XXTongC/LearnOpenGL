#pragma once
#include "cameracontrol.h"
#include "core.h"

class GameCameraControl : public CameraControl
{
public:
	GameCameraControl(bool l = false, bool r = false, bool m = false, float x = 0.0f, float y = 0.0f, float sensitivity = 0.2f)
		:CameraControl(l, r, m, x, y, sensitivity)
	{}
	~GameCameraControl();
	void update() override;
	// UE/Maya style: WASD only moves the camera while a navigation
	// modifier is held (right mouse button or Alt).
	bool isNavigationModifierHeld() const;
	void onCursor(double xpos, double ypos) override;
	void setMoveSpeed(float speed) { mMoveSpeed = speed; }
	// True when user input moved or rotated the camera since the last call.
	bool consumeEdited()
	{
		const bool edited = mEdited;
		mEdited = false;
		return edited;
	}
private:
	void pitch(float angle);
	void yaw(float angle);
private:
	float mPicth{ 0.0f };
	float mMoveSpeed{ 0.01f };
	bool mEdited{ false };
};
