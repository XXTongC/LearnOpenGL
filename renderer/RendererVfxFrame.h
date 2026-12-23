#pragma once

// VFX effect system — frame-level VFX input handed to Renderer::render (07 C7).
//
// The renderer only borrows this value for the duration of one render() call.
// The owning frame host (VfxSession::freeze / the verification report) keeps
// the frozen WorldSnapshot and the extra opaque meshes alive until every view
// of the frame has been submitted; the renderer never copies or destroys them.
//
// snapshot == nullptr means "no VFX this frame": the render queue still merges
// extraOpaqueMeshes (if any) but the VfxAdditive step is skipped with reason
// "NoSnapshot".

#include <cstdint>
#include <memory>
#include <vector>

#include "renderer/vfx/VfxViewBuilder.h"

namespace GL_VFX
{
	struct WorldSnapshot;
}

namespace GLframework
{
	class Mesh;

	struct RendererVfxFrame
	{
		const GL_VFX::WorldSnapshot* snapshot{ nullptr };
		const std::vector<std::shared_ptr<Mesh>>* extraOpaqueMeshes{ nullptr };
		std::uint64_t sceneGeneration{ 0 };
		std::uint64_t frameId{ 0 };
		int viewportWidth{ 0 };
		int viewportHeight{ 0 };
		// Smooth presentation anchor of the solar ejection (design 10 §2);
		// inactive on the exact path.
		GL_VFX::SmoothAnchor smoothAnchor{};
	};
}
