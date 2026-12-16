#pragma once

#include <memory>
#include <string>
#include <vector>

class Camera;
class CameraControl;

namespace GLframework
{
	class AmbientLight;
	class DirectionalLight;
	class PointLight;
	class SpotLight;
}

namespace GL_RUNTIME
{
	struct RuntimeCameraLightState
	{
		Camera* camera{ nullptr };
		CameraControl* cameracontrol{ nullptr };
		std::shared_ptr<GLframework::AmbientLight> ambientLight{ nullptr };
		std::shared_ptr<GLframework::DirectionalLight> dirLight{ nullptr };
		std::shared_ptr<GLframework::SpotLight> spotLight{ nullptr };
		std::vector<std::shared_ptr<GLframework::PointLight>> pointLights{};

		// ISS-W04: the document camera row the runtime viewport camera is bound
		// to. Bound once when the document is applied (first row); afterwards
		// every viewport/document write resolves the row through this identity
		// instead of assuming "cameras.front()". boundCameraId == 0 means the
		// viewport is unbound: browsing only changes the view.
		int boundCameraId{ 0 };
		std::string boundCameraRootPersistentId{};

		// ISS-W03: the scene's original light rig for the light classes a
		// document can replace (directional slot and point light list). Captured
		// once before the first document light projection so removing every
		// document light of a class restores the original default for that
		// class. Ambient and spot lights are never replaced and not stored here.
		bool lightDefaultsCaptured{ false };
		std::shared_ptr<GLframework::DirectionalLight> defaultDirLight{ nullptr };
		std::vector<std::shared_ptr<GLframework::PointLight>> defaultPointLights{};
	};
}
