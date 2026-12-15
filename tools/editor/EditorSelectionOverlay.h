#pragma once

#include <cstdint>
#include <vector>

#include "EditorInputRouter.h"
#include "../../core.h"

namespace GL_EDITOR
{
	// F5-5a (edit/selection-design.md v1.0 §6 "高亮绘制与性能"; 02-design.md §5.1).
	//
	// Engineering contract:
	//  - the selection overlay is a pure wireframe builder plus a thin ImGui
	//    background-draw-list submitter. It never touches GL state, materials,
	//    the depth buffer or shadow parameters, so it cannot change rendered
	//    pixels when the caller does not draw it;
	//  - every box is a CPU-readable local AABB (the same proxy bounds used by
	//    F5-4 picking). Its eight corners are transformed by the box's world
	//    matrix and its twelve edges are clipped in homogeneous clip space
	//    (P * V * M, OpenGL -1..1) against the six frustum planes, divided by
	//    w, mapped into contentRect (logical pixels, origin top-left) and then
	//    clamped to that rectangle. Edges crossing the near plane are cut
	//    there instead of being projected into screen-spanning garbage;
	//  - secondary boxes are emitted before primary boxes so the primary style
	//    is painted last (on top). Deduplication of proxies and the choice of
	//    primary/secondary are the caller's responsibility;
	//  - an empty segment list submits nothing to ImGui.

	// A local AABB plus the model matrix that places it in the world.
	struct EditorOverlayBox
	{
		glm::vec3 localMin{ 0.0f };
		glm::vec3 localMax{ 0.0f };
		glm::mat4 worldMatrix{ 1.0f };
		bool primary{ false };
	};

	// A screen-space line segment in logical pixels relative to the content
	// rectangle's top-left corner (which is exactly ImGui's logical space when
	// the rectangle is passed in window logical coordinates).
	struct EditorOverlaySegment
	{
		float x0{ 0.0f };
		float y0{ 0.0f };
		float x1{ 0.0f };
		float y1{ 0.0f };
		bool primary{ false };
	};

	// Builds the wireframe segments for the given boxes.
	//  - viewProjection is P * V (view * projection order as in glm:
	//    clip = viewProjection * worldMatrix * (x, y, z, 1));
	//  - contentRect is the on-screen scene content rectangle in logical pixels;
	//  - output order: all secondary (primary == false) segments first, then all
	//    primary segments; input order is preserved inside each group;
	//  - rejectedBoxes (optional) receives the number of boxes that produced no
	//    segment at all (fully behind the camera, fully off the content rect,
	//    degenerate/NaN matrices or an invalid content rectangle);
	//  - clippedSegments (optional) receives the number of surviving segments
	//    whose endpoints were shortened by either the frustum planes or the
	//    content rectangle. Edges dropped entirely are not counted as segments.
	std::vector<EditorOverlaySegment> buildSelectionOverlaySegments(
		const glm::mat4& viewProjection,
		const GL_EDITOR::EditorRect& contentRect,
		const std::vector<EditorOverlayBox>& boxes,
		std::uint32_t* rejectedBoxes = nullptr,
		std::uint32_t* clippedSegments = nullptr);

	// Submits the segments to ImGui's background draw list (drawn above the
	// scene image, below ordinary panels). Primary = orange, 2.0 logical px;
	// secondary = blue, 1.0 logical px. Empty lists and non-finite endpoints are
	// skipped without touching ImGui, so the call is safe without a UI context.
	void drawSelectionOverlay(const std::vector<EditorOverlaySegment>& segments);
	void drawSelectionRect(const EditorRect& rect);

	// Pure-data self check for buildSelectionOverlaySegments (no GL, no ImGui
	// context needed: drawSelectionOverlay is only exercised with an empty
	// list). All fields must be true for passed == true.
	struct EditorOverlaySelfCheck
	{
		bool passed{ false };
		bool identityBoxEdges{ false };
		bool nearClip{ false };
		bool fullyBehindRejected{ false };
		bool screenClip{ false };
		bool nanRejected{ false };
		bool primaryOrdering{ false };
		bool emptyNoDraw{ false };
		bool screenMapping{ false };
		std::uint32_t segmentCount{ 0 }; // segments of the two-box ordering case (24)
		std::uint32_t clippedCount{ 0 }; // clipped segments of the near-plane case
	};

	EditorOverlaySelfCheck runEditorSelectionOverlaySelfCheck();
}
