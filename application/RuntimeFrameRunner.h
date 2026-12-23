#pragma once

#include <cstddef>
#include <cstdint>

#include "../third_party/glm/glm.hpp"

namespace GLframework
{
	struct AppRuntimeContext;
}

namespace GL_EXPERIMENTS
{
	class LegacyExperimentRunner;
}

namespace GL_RUNTIME
{
	struct RuntimeFrameCallbacks;
	struct RuntimeFrameConfig;

	// W3: what one rendered frame is asked to display. The runner records this
	// snapshot immediately before it submits the frame, so a caller can compare
	// "what was on screen" across a world/projection change (or prove that a
	// rejected change left it identical). It is observation only: recording it
	// never touches the scene graph, the renderer or the camera.
	struct RuntimeFrameDisplaySnapshot
	{
		bool valid{ false };
		std::uint64_t frameId{ 0 };
		std::uint64_t projectionVersion{ 0 };
		int framebufferWidth{ 0 };
		int framebufferHeight{ 0 };
		float cameraAspect{ 0.0f };
		glm::vec3 cameraPosition{ 0.0f };
		glm::vec3 cameraUp{ 0.0f };
		glm::vec3 cameraRight{ 0.0f };
		std::size_t sceneNodeCount{ 0 };
		std::uint64_t matrixChecksum{ 0 };
		bool hasAmbientLight{ false };
		bool hasDirectionalLight{ false };
		bool hasSpotLight{ false };
		std::size_t pointLightCount{ 0 };
	};

	class RuntimeFrameDisplayRecorder
	{
	public:
		// C02: frameId is the runtime frame id allocated before the tick; the
		// recorder stamps the same number on its display snapshot (and on the
		// VFX frame derived from it). 0 keeps the recorder's own counter for
		// non-verification runs.
		static void record(
			GLframework::AppRuntimeContext& context,
			int framebufferWidth,
			int framebufferHeight,
			std::uint64_t frameId = 0
		);

		static RuntimeFrameDisplaySnapshot snapshot();

		// Forgets the last snapshot and restarts frame numbering (verifications
		// start from a known state; a running application never calls this).
		static void reset();

		// WA V15 (ISS-W14): observation-only traversal statistics of the display
		// recorder. checksumSceneGraph is the only per-frame walk of the render
		// Scene; these counters let the idle-frame probe prove the walk stays
		// bounded and that no full tree rebuild happens per frame. They never
		// change what a frame records or draws.
		struct TraversalStats
		{
			std::uint64_t recordedFrames{ 0 };
			std::uint64_t visitedNodes{ 0 };
			std::uint64_t childListCopies{ 0 };
			std::size_t lastFrameNodes{ 0 };
			std::uint64_t lastFrameChildListCopies{ 0 };
			double totalRecordUs{ 0.0 };
			double lastRecordUs{ 0.0 };
		};
		static TraversalStats traversalStats();
		static void resetTraversalStats();
	};

	class RuntimeFrameRunner
	{
	public:
		static void run(
			GLframework::AppRuntimeContext& context,
			GL_EXPERIMENTS::LegacyExperimentRunner& legacyExperiments,
			const RuntimeFrameConfig& config
		);

		static void run(
			GLframework::AppRuntimeContext& context,
			GL_EXPERIMENTS::LegacyExperimentRunner& legacyExperiments,
			const RuntimeFrameConfig& config,
			const RuntimeFrameCallbacks& callbacks
		);
	};
}
