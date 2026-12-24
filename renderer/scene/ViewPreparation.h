#pragma once

// Multithreaded render phase 1 - M4 per-view preparation (contract C03
// "prepareView" / "PreparedView" / "PreparedFrame").
//
// Pure CPU: no GL call, no device state, no scene/GT pointer. The input is the
// RT-owned RenderScene (frozen proxies in stable traversal order) plus the
// FramePacket (view data + frozen blocks); the output is one PreparedView per
// view. A PreparedView is private to its view: preparing view B never mutates
// the result of view A, and preparing the same view twice yields identical
// data (no simulation happens here).
//
// This module is the device-free replacement for the CPU half of the old sync
// path (`RenderQueue::build` + `prepareSolarBelt`). The old path mixed visible
// list generation with GL uploads; prepareView only produces immutable data:
//
//   opaqueIds             visible opaque proxy stable ids, traversal order
//   transparentIds        visible transparent proxy stable ids, sorted
//                         back-to-front exactly like RenderQueue: decorate
//                         with camera-space z (view * world * origin) in
//                         traversal order, then std::sort on z ascending
//                         (equal depths keep the same std::sort permutation)
//   shadowCandidateIds    opaque proxies with castShadow == true, traversal
//                         order, independent of camera visibility (offscreen
//                         shadow casters are kept); transparent proxies and
//                         VFX extras are never shadow candidates
//   extraOpaqueIndices    indices into packet.blocks->opaqueExtraProxies that
//                         are accepted as frame-local opaque draw entries,
//                         packet order; extras get no proxy bounds (kept
//                         conservatively, stats.unbounded) and are never part
//                         of shadowCandidateIds
//   instanceBatches       one PreparedInstanceBatch per instanced proxy
//                         (instancingBatchKey != 0), traversal order; the
//                         frozen per-instance source is looked up in
//                         packet.blocks->instances by instanceSourceName()
//
// Proxy visibility rules (mirroring VisibilityView + RenderQueue):
//  - instanced proxies are never frustum-culled at proxy level (their
//    per-instance culling happens in prepareInstances); counted unbounded;
//  - a non-instanced proxy without bounds (boundsValid == false) is kept
//    (counted unbounded) - never wrongly culled;
//  - bounded proxies are tested with Frustum::fromViewProjection(projection *
//    view).intersectsAabb(boundsMin, boundsMax);
//  - projection == false removes the proxy from the colour-view lists; an
//    opaque proxy with castShadow == true stays a shadow candidate.
//
// PreparedFrame holds the views in the requested preparation order. T10
// prepares the same two views in both orders and compares per-view data.

#include <cstdint>
#include <string>
#include <vector>
#include <glm/glm.hpp>
#include "../../engine/frame/FramePacket.h"
#include "InstancePreparation.h"

namespace GL_RUNTIME
{
	class RenderScene;

	// Frozen instance source name convention in FrameBlocks::instances:
	//   "instances:<decimal instancingBatchKey>"
	inline std::string instanceSourceName(std::uint64_t batchKey)
	{
		return "instances:" + std::to_string(batchKey);
	}

	struct PreparedView
	{
		GL_FRAME::Id viewId{ 0 };
		GL_FRAME::Id frameId{ 0 };
		GL_FRAME::Id sceneEpoch{ 0 };

		std::vector<GL_FRAME::Id> opaqueIds;            // visible opaque proxies, traversal order
		std::vector<GL_FRAME::Id> transparentIds;       // draw order (camera-space z ascending)
		std::vector<GL_FRAME::Id> shadowCandidateIds;   // opaque castShadow proxies, traversal order
		std::vector<std::uint32_t> extraOpaqueIndices;  // indices into blocks->opaqueExtraProxies
		std::vector<PreparedInstanceBatch> instanceBatches;

		struct Stats
		{
			std::uint32_t tested{ 0 };          // bounded proxies frustum-tested
			std::uint32_t rejected{ 0 };        // bounded proxies culled
			std::uint32_t unbounded{ 0 };       // proxies kept without a bounds test
			std::uint32_t notProjected{ 0 };    // projection == false proxies
			std::uint32_t opaque{ 0 };          // opaqueIds.size()
			std::uint32_t transparent{ 0 };     // transparentIds.size()
			std::uint32_t shadowCandidates{ 0 }; // shadowCandidateIds.size()
			std::uint32_t extras{ 0 };          // extraOpaqueIndices.size()
			std::uint32_t extraRejected{ 0 };   // empty-name extras rejected
			std::uint32_t instanceProxies{ 0 }; // instanceBatches.size()
			std::uint64_t testedInstances{ 0 };
			std::uint64_t culledInstances{ 0 };
			std::uint64_t visibleInstances{ 0 };
		};
		Stats stats{};
		// Order-sensitive digest of every field above (+ stats); computed by
		// prepareView/prepareFrameInOrder. Used for the T10 order-swap check.
		std::uint64_t digest{ 0 };
	};

	struct ViewPreparationResult
	{
		bool ok{ false };
		PreparedView view{};
		// Machine-readable failure token:
		//   "view-not-found" | "invalid-camera" | "instance-source-missing" |
		//   "instance-source-malformed"
		std::string reason;
		std::string detail;
	};

	// Prepare one view. |scene| must already hold the applied proxy scene.
	ViewPreparationResult prepareView(
		const RenderScene& scene,
		const GL_FRAME::FramePacket& packet,
		GL_FRAME::Id viewId);

	struct PreparedFrame
	{
		GL_FRAME::Id frameId{ 0 };
		GL_FRAME::Id sceneEpoch{ 0 };
		std::vector<PreparedView> views;   // in preparation order
		std::uint64_t digest{ 0 };         // order-sensitive over views (digest + viewId)
	};

	struct PreparedFrameResult
	{
		bool ok{ false };
		PreparedFrame frame{};
		std::string reason;
		std::string detail;
	};

	// Prepare every view in packet.views order.
	PreparedFrameResult prepareFrame(
		const RenderScene& scene,
		const GL_FRAME::FramePacket& packet);

	// Prepare the listed views in the given order (T10 swaps the order of two
	// opposite cameras: [A,B] vs [B,A]); the per-view data must be identical.
	PreparedFrameResult prepareFrameInOrder(
		const RenderScene& scene,
		const GL_FRAME::FramePacket& packet,
		const std::vector<GL_FRAME::Id>& order);

	// Digest helpers (FNV-1a 64).
	std::uint64_t preparedViewDigest(const PreparedView& view);
	std::uint64_t preparedFrameDigest(const PreparedFrame& frame);
}
