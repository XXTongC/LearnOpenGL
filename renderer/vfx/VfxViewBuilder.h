#pragma once

// VFX effect system — CPU view packet builder (task book 07 C5, F4).
//
// buildView() turns one frozen WorldSnapshot plus one camera view into an
// immutable ViewPacket: world-space ribbon vertices (two layers per effect),
// sprite instances and bounded draw ranges. It is pure CPU: it never queries
// or modifies GL state, never mutates the snapshot and never writes into
// another view's packet. Two views of the same frame are independent: callers
// may build them in any order or on different threads and get the same data.
//
// Geometry conventions (design 02 §4):
//   * Ribbon: per segment, age-clip -> arc-length resample (both ends kept) ->
//     at most 64 points per layer => at most 126 triangles per layer. Tangent
//     is a central difference; side = cross(tangent, direction to camera) with
//     projection / camera-right / camera-up fallbacks and adjacent-side sign
//     consistency. Segments are never joined across a break; the centerline is
//     clipped against the near plane with interpolated intersections so nothing
//     behind the camera is ever divided by a near-zero w.
//   * Sprite: one camera-facing quad per core / spark; worldRadius is already
//     a world radius. Pixel floors are only applied to the core (inner core)
//     and fade with the age curve so width still reaches zero at end of life.
//   * Visibility: world bounds cover history points, core and particles,
//     inflated by the maximum possible half width, noise, pixel floor and
//     sprite radius; an effect whose bounds cannot be estimated is kept. The
//     effect is culled by the existing VisibilityView frustum; a core outside
//     the view can still leave a visible residual trail.
//
// Linear HDR colour is unpremultiplied in the packet: linearColor already
// contains recipe/effect intensity and birth radianceScale; coverage is the
// radiance curve clamped to [0,1]. The shader multiplies linearColor *
// coverage * texture falloff and never multiplies a source alpha again.
//
// Smooth presentation (design 10 §2, M2): ViewInput::smoothAnchor carries the
// continuous anchor of one effect (the solar ejection). When active, buildView
// draws a temporary copy of that effect whose history is clipped to u, whose
// same-time sample is replaced by the anchor and whose head is the anchor
// point; the snapshot itself is never modified. With an inactive anchor (the
// default) the packet is byte-for-byte the exact-path packet.

#include <cstddef>
#include <cstdint>
#include <vector>

#include "engine/vfx/EffectRecipe.h"
#include "engine/vfx/EffectWorld.h"
#include "engine/vfx/VfxTypes.h"
#include "engine/vfx/VfxVec3.h"
#include "third_party/glm/glm.hpp"

namespace GL_VFX
{
	inline constexpr std::size_t kRibbonMaxPointsPerLayer = 64u;
	inline constexpr std::size_t kRibbonMaxTrianglesPerLayer = 126u;

	// One ribbon vertex (07 C5). Position is world space; UV.x runs along the
	// arc length in [0,1], UV.y across the width in [0,1]; linearColor is
	// linear HDR radiance including recipe/effect intensity; coverage is the
	// age radiance in [0,1].
	struct RibbonVertex
	{
		float position[3]{ 0.0f, 0.0f, 0.0f };
		float uv[2]{ 0.0f, 0.0f };
		float ageNormalized{ 0.0f };
		float linearColor[3]{ 0.0f, 0.0f, 0.0f };
		float coverage{ 0.0f };
		// Arc distances from the real segment start/end, in units of the
		// respective layer's cap length. Remain continuous through view clipping.
		float endDistance[2]{ 1.0f, 1.0f };
	};

	enum class SpritePrimitive : std::uint32_t
	{
		Core = 0,
		Spark = 1,
	};

	// One sprite instance (07 C5); the renderer draws all of them with one
	// instanced quad. center is world space; worldRadius is the quad half
	// extent in world units; rotationRadians rotates the quad in the camera
	// plane.
	struct SpriteInstance
	{
		float center[3]{ 0.0f, 0.0f, 0.0f };
		float worldRadius{ 0.0f };
		float linearColor[3]{ 0.0f, 0.0f, 0.0f };
		float coverage{ 0.0f };
		float rotationRadians{ 0.0f };
		std::uint32_t primitive{ 0 };
	};

	// One indexed draw range of the ribbon vertex/index buffers (one per
	// segment layer). baseVertex is the first vertex of the layer in
	// ViewPacket::ribbonVertices.
	struct DrawRange
	{
		std::uint32_t firstIndex{ 0 };
		std::uint32_t indexCount{ 0 };
		std::uint32_t baseVertex{ 0 };
		std::uint32_t effectIndex{ 0 };
		std::uint32_t layer{ 0 };
	};

	// Continuous presentation anchor of one effect (design 10 §2, 07 C02).
	// u is the continuous relative tick; position/arcLength/emitScale/
	// radianceScale/segmentId are the values of the flight at u. The caller
	// sets active=false whenever u leaves [emitTick, endTick] or the body is
	// not present; buildView never extrapolates on its own.
	struct SmoothAnchor
	{
		bool active{ false };
		EffectId effectId{};          // target effect id (compared with snapshot.effects[i].id)
		double u{ 0.0 };              // continuous tick coordinate (may be fractional)
		Vec3 position{};              // continuous anchor world position
		double arcLength{ 0.0 };
		float emitScale{ 1.0f };
		float radianceScale{ 1.0f };
		std::uint32_t segmentId{ 1 };
	};

	// Everything buildView needs for one camera view (07 C5 ViewInput).
	struct ViewInput
	{
		std::uint64_t sceneGeneration{ 0 };
		std::uint64_t frameId{ 0 };
		std::uint32_t viewId{ 0 };
		glm::mat4 view{ 1.0f };
		glm::mat4 projection{ 1.0f };
		Vec3 cameraPosition{};
		Vec3 cameraRight{ 1.0, 0.0, 0.0 };
		Vec3 cameraUp{ 0.0, 1.0, 0.0 };
		float nearClip{ 0.0f };
		int viewportWidth{ 0 };
		int viewportHeight{ 0 };
		bool orthographic{ false };
		SmoothAnchor smoothAnchor{};
	};

	// Counters filled by buildView (07 C5 ViewPacket statistics).
	struct ViewBuildStats
	{
		int activeEffects{ 0 };        // live effects in the snapshot
		int visibleEffects{ 0 };       // effects passing the view frustum test
		int culledEffects{ 0 };        // effects rejected by the frustum test
		int historyPoints{ 0 };        // raw centerline samples inspected
		int ribbonVertices{ 0 };       // vertices written (both layers)
		int ribbonTriangles{ 0 };      // triangles written (both layers)
		int ribbonLayers{ 0 };         // draw ranges (segment layers)
		int spriteInstances{ 0 };      // sprite instances written
		int liveParticles{ 0 };        // raw spark snapshots in visible effects
		int dropped{ 0 };              // degenerate / non-finite / culled geometry
		int nonFiniteSkipped{ 0 };     // non-finite positions / samples skipped
		int resampledSegments{ 0 };    // segments rebuilt by arc-length resampling
	};

	// Self-contained view packet (07 C5). contains() only refers to its own
	// vectors; no pointer reaches into the snapshot or another packet.
	struct ViewPacket
	{
		bool valid{ false };           // false = empty packet (zero viewport / no content)
		std::uint64_t sceneGeneration{ 0 };
		std::uint64_t frameId{ 0 };
		std::uint32_t viewId{ 0 };
		Tick sourceTick{ 0 };
		glm::mat4 view{ 1.0f };
		glm::mat4 projection{ 1.0f };
		bool orthographic{ false };
		int viewportWidth{ 0 };
		int viewportHeight{ 0 };

		std::vector<RibbonVertex> ribbonVertices;
		std::vector<std::uint32_t> ribbonIndices;
		std::vector<DrawRange> ribbonRanges;
		std::vector<SpriteInstance> sprites;
		ViewBuildStats stats{};
	};

	// Builds the immutable packet for one view of a frozen frame (07 C5).
	// A zero / negative viewport returns an empty success packet without any
	// division. Non-finite view/projection matrices are rejected as
	// InvalidField; a snapshot from another scene generation is rejected as
	// StalePacket. Degenerate geometry degrades to a smaller packet, never to
	// NaN vertices.
	Result<ViewPacket> buildView(const WorldSnapshot& frame, const ViewInput& view);
}
