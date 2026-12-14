#pragma once

#include <memory>

namespace GLengine
{
	class World;
}

namespace GLframework
{
	class Scene;
}

namespace GL_SCENE
{
	// P2-4: counters reported by the World -> render Scene mapping. The counts
	// are graph facts (objects attached to the Scene), not draw statistics.
	struct WorldSceneBuildStats
	{
		int visitedActors{ 0 };
		int visitedSceneComponents{ 0 };
		int sceneObjects{ 0 };
		int meshObjects{ 0 };
		int lightObjects{ 0 };
		int cameraObjects{ 0 };
		int legacyObjects{ 0 };
		int attachedObjects{ 0 };
		int rootObjects{ 0 };
	};

	// Maps an engine World to the render-side Scene graph: every actor's
	// SceneComponent becomes the render object it owns (Mesh/Light/legacy
	// Object), keeping the component hierarchy. F2-7 (ADR-E020): each render
	// object receives the component's absolute world matrix, so the mirror never
	// re-applies parent transforms and shear survives without TRS decomposition.
	//
	// Cameras are counted but not attached: Camera is not a GLframework::Object,
	// so the render camera stays a renderer parameter (the runtime keeps the
	// camera rig it already prepared). The scene graph therefore only holds the
	// objects the renderer can draw.
	class WorldSceneBuilder
	{
	public:
		static WorldSceneBuildStats build(
			const GLengine::World& world,
			const std::shared_ptr<GLframework::Scene>& scene);
	};
}
