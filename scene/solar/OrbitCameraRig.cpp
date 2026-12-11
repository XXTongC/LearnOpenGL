#include "OrbitCameraRig.h"

#include <algorithm>
#include <cmath>

#include "../../third_party/glm/gtc/constants.hpp"
#include "../../camera/camera.h"

namespace
{
	constexpr float kMinPitchDegrees = -85.0f;
	constexpr float kMaxPitchDegrees = 85.0f;

	float wrapDegrees(float degrees)
	{
		float wrapped = std::fmod(degrees, 360.0f);
		if (wrapped < 0.0f)
		{
			wrapped += 360.0f;
		}
		return wrapped;
	}

	glm::vec3 rigDirection(const GL_SOLAR::OrbitCameraRig& rig)
	{
		const float yaw = glm::radians(rig.yawDegrees);
		const float pitch = glm::radians(rig.pitchDegrees);
		const float cosPitch = std::cos(pitch);
		return {
			cosPitch * std::cos(yaw),
			std::sin(pitch),
			cosPitch * std::sin(yaw)
		};
	}
}

namespace GL_SOLAR
{
	glm::vec3 rigEyePosition(const OrbitCameraRig& rig)
	{
		return rig.target + rigDirection(rig) * rig.distance;
	}

	void applyRigToCamera(const OrbitCameraRig& rig, Camera& camera)
	{
		const glm::vec3 eye = rigEyePosition(rig);
		const glm::vec3 front = glm::normalize(rig.target - eye);
		const glm::vec3 worldUp{ 0.0f, 1.0f, 0.0f };

		// Degenerate only at the poles, which orbitRig clamps away from.
		const glm::vec3 right = glm::normalize(glm::cross(front, worldUp));

		camera.mPosition = eye;
		camera.mRight = right;
		camera.mUp = glm::normalize(glm::cross(right, front));
	}

	OrbitCameraRig rigFromCamera(const Camera& camera, const glm::vec3& target)
	{
		OrbitCameraRig rig{};
		rig.target = target;

		const glm::vec3 offset = camera.mPosition - target;
		rig.distance = glm::length(offset);
		if (rig.distance <= 1e-4f)
		{
			return rig;
		}

		const glm::vec3 direction = offset / rig.distance;
		rig.pitchDegrees = glm::degrees(std::asin(std::clamp(direction.y, -1.0f, 1.0f)));
		rig.yawDegrees = wrapDegrees(glm::degrees(std::atan2(direction.z, direction.x)));
		return rig;
	}

	void orbitRig(OrbitCameraRig& rig, float deltaYawDegrees, float deltaPitchDegrees)
	{
		rig.yawDegrees = wrapDegrees(rig.yawDegrees + deltaYawDegrees);
		rig.pitchDegrees = std::clamp(
			rig.pitchDegrees + deltaPitchDegrees,
			kMinPitchDegrees,
			kMaxPitchDegrees
		);
	}

	void zoomRig(OrbitCameraRig& rig, float wheelSteps)
	{
		rig.distance *= std::pow(0.9f, wheelSteps);
		rig.distance = std::clamp(rig.distance, rig.minDistance, rig.maxDistance);
	}

	void focusRig(OrbitCameraRig& rig, const glm::vec3& target, float bodyRadius)
	{
		rig.target = target;
		const float framedDistance = std::max(bodyRadius * 6.0f, 0.5f);
		rig.distance = std::clamp(framedDistance, rig.minDistance, rig.maxDistance);
	}
}
