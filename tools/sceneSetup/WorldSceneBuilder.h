#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "../../third_party/glm/glm.hpp"

namespace GLengine
{
	class World;
}

namespace GLframework
{
	class Object;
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

	// World-authority W3: one rendered node of the projection. The key is the
	// stable identity of the owning SceneComponent (persistent id, or a
	// deterministic component:<name> fallback for components that never got
	// one); the resource is the concrete render object (mesh / light / legacy
	// Object) the component maps to. The absolute world matrix comes from the
	// component cache, never from the mirror's own TRS composition.
	struct WorldProjectionNode
	{
		std::string key{};
		std::string parentKey{}; // nearest rendered ancestor; empty = scene root
		glm::mat4 worldMatrix{ 1.0f };
		std::shared_ptr<GLframework::Object> object{};
	};

	// Verification-only fault injection: -1 = no injection, n >= 0 = refuse to
	// stage the n-th visited node (0-based, ancestor-before-descendant order).
	struct WorldProjectionStageOptions
	{
		int failAtNode{ -1 };
	};

	// The candidate projection: derived from the engine World alone. Staging
	// never touches a render Scene or any render object, so a failed stage
	// leaves the previously published scene byte-for-byte intact.
	struct WorldProjectionStageResult
	{
		bool ok{ false };
		std::string error{};
		std::vector<WorldProjectionNode> nodes{};       // ancestor before descendant
		std::map<std::string, std::size_t> nodeIndex{}; // ordered: key -> nodes index
		int visitedActors{ 0 };
		int visitedSceneComponents{ 0 };
		int cameraObjects{ 0 };
		int duplicateKeys{ 0 };
	};

	// Per-key copy of a published projection (ordered by key). Resource identity
	// is the render object address: the same Object* must stay mapped to the
	// same component key across a rebuild.
	struct WorldProjectionSnapshot
	{
		struct Entry
		{
			std::string parentKey{};
			glm::mat4 worldMatrix{ 1.0f };
			std::uintptr_t resource{ 0 };
		};
		std::map<std::string, Entry> nodes{};
	};

	struct WorldProjectionDiff
	{
		bool same{ true };
		int compared{ 0 };
		int missing{ 0 };
		int matrixMismatch{ 0 };
		int resourceMismatch{ 0 };
		int parentMismatch{ 0 };
	};

	// Bumped once per successful publish; a failed stage/publish never does.
	std::uint64_t worldProjectionVersion();

	// WA V15 (ISS-W14): observation-only counters next to the projection
	// version. A stage records one walk of the World; a publish records one
	// mutation of the render Scene. They never change behavior and exist so the
	// idle-frame probe can prove that no full tree rebuild happens per frame.
	std::uint64_t worldProjectionStageCount();
	std::uint64_t worldProjectionPublishCount();
	void resetWorldProjectionCounters();

	// Stage a candidate from the World. Does not mutate the World, its
	// components or any render object.
	WorldProjectionStageResult stageWorldProjection(
		const GLengine::World& world,
		const WorldProjectionStageOptions& options = {});

	// Publish a staged candidate into the target Scene. All validation happens
	// before the first mutation: every node owns an object, every parent key
	// resolves to a node staged earlier, the key graph is acyclic and no object
	// is already attached to a different parent. Returns false with *error set
	// and leaves the Scene untouched when any check fails.
	bool publishWorldProjection(
		const WorldProjectionStageResult& staged,
		const std::shared_ptr<GLframework::Scene>& scene,
		WorldSceneBuildStats* stats,
		std::string* error = nullptr);

	WorldProjectionSnapshot snapshotWorldProjection(const WorldProjectionStageResult& staged);

	WorldProjectionDiff compareWorldProjectionSnapshots(
		const WorldProjectionSnapshot& lhs,
		const WorldProjectionSnapshot& rhs,
		float tolerance = 1.0e-5f);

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
	//
	// W3: build() is stage + publish of the single shared projection above;
	// there is no second matrix/resource mapping path.
	class WorldSceneBuilder
	{
	public:
		static WorldSceneBuildStats build(
			const GLengine::World& world,
			const std::shared_ptr<GLframework::Scene>& scene);
	};
}
