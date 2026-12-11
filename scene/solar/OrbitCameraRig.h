#pragma once

#include "../../third_party/glm/glm.hpp"

class Camera;

namespace GL_SOLAR
{
	// Spherical orbit state around a target point. Angles are degrees; the
	// camera always looks at |target|. Pitch is clamped just short of the poles
	// so the up vector stays well defined.
	struct OrbitCameraRig
	{
		glm::vec3 target{ 0.0f, 0.0f, 0.0f };
		float distance{ 111.0f };
		float yawDegrees{ 90.0f };
		float pitchDegrees{ 34.0f };
		float minDistance{ 0.5f };
		float maxDistance{ 2000.0f };
	};

	// Camera position implied by |rig|.
	glm::vec3 rigEyePosition(const OrbitCameraRig& rig);

	// Writes position/orientation into |camera| so it looks at rig.target.
	void applyRigToCamera(const OrbitCameraRig& rig, Camera& camera);

	// Recovers a rig matching the camera's current pose and |target|.
	OrbitCameraRig rigFromCamera(const Camera& camera, const glm::vec3& target);

	// Adds to the orbit angles. Pitch is clamped to +/-85 degrees and the
	// yaw wraps into [0, 360).
	void orbitRig(OrbitCameraRig& rig, float deltaYawDegrees, float deltaPitchDegrees);

	// Multiplies the distance by 0.9^|wheelSteps| (positive = zoom in), then
	// clamps to [minDistance, maxDistance].
	void zoomRig(OrbitCameraRig& rig, float wheelSteps);

	// Aims the rig at |target|, framing a body of |bodyRadius|. The orbit
	// angles are preserved so focusing does not spin the view around.
	void focusRig(OrbitCameraRig& rig, const glm::vec3& target, float bodyRadius);
}
