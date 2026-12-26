#pragma once

// Multithreaded render phase 1 - M3 render-thread proxy scene (contract C03
// "apply"). Pure CPU: no GL, no scene/GT types, no GT pointers. The scene is
// owned by the render thread and is the only authority the render side reads
// during M3 shadow comparison (the old renderer still draws in M3).
//
// apply() validates a whole SceneDelta batch (sequence, epoch, keys, values,
// handles, versions, dependencies, capacity and the stable traversal order)
// and publishes it atomically: a rejected batch leaves the target summary and
// content completely unchanged and stops the current epoch (faulted) until a
// new-epoch full packet is applied. See 07-contracts.md C03 and
// docs/multithread-render/docs/02-design.md.

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>
#include "../../engine/frame/FramePacket.h"

namespace GL_RUNTIME
{
	class RenderScene
	{
	public:
		static constexpr std::size_t kDefaultCapacity = 8192;

		struct ApplyStatus
		{
			bool ok{ false };
			// Short machine-readable reason token on failure:
			//   "invalid-sequence", "stale-epoch", "epoch-faulted",
			//   "full-in-existing-epoch", "new-epoch-not-full", "base-seq-gap",
			//   "sequence-ticket", "duplicate-key", "missing-key", "unknown-key",
			//   "key-epoch", "create-existing", "stale-generation",
			//   "stale-key", "invalid-mask", "invalid-handle", "invalid-value",
			//   "stale-version", "missing-parent", "parent-removed",
			//   "dependency", "order", "capacity", "empty-create".
			std::string reason;
			// "sequence" | "epoch" | "keys" | "values" | "versions" |
			// "dependencies" | "order" | "capacity".
			std::string phase;
			std::string detail;
			bool patched{};
		};

		struct Summary
		{
			GL_FRAME::Id sceneEpoch{ 0 };
			GL_FRAME::Id appliedSeq{ 0 };
			GL_FRAME::Id lastFrameId{ 0 };
			std::uint64_t proxyCount{ 0 };
			std::uint64_t fullApplies{ 0 };
			std::uint64_t deltaApplies{ 0 };   // successful incremental applies (incl. empty)
			std::uint64_t emptyDeltas{ 0 };    // successful incremental applies with no changes
			std::uint64_t appliedCreates{ 0 };
			std::uint64_t appliedUpdates{ 0 };
			std::uint64_t appliedRemoves{ 0 };
			std::uint64_t rejectedApplies{ 0 };
			bool faulted{ false };             // current epoch stopped; only a new-epoch full recovers
			std::string faultReason;
			std::string lastRejectReason;
			std::string lastRejectPhase;
			std::uint64_t contentDigest{ 0 };  // digest of the ordered proxy list
		};

		RenderScene() = default;
		explicit RenderScene(std::size_t capacity);

		// Validate + publish one batch atomically (see the contract above).
		// Rules implemented by RenderScene.cpp:
		//  - Epoch/sequence gate runs first (phase "epoch"/"sequence"):
		//      * delta.sceneEpoch == 0 or nextSeq == 0 -> reject "invalid-sequence".
		//      * delta.sceneEpoch < appliedEpoch -> reject "stale-epoch" (no state
		//        change at all, not even faulted; no ABA).
		//      * same epoch: faulted -> "epoch-faulted"; full -> "full-in-existing-
		//        epoch"; baseSeq != appliedSeq -> "base-seq-gap"; nextSeq !=
		//        baseSeq + 1 or publicationSeq != nextSeq -> "sequence-ticket";
		//        frameId != 0 && frameId <= lastFrameId -> "frame-id-reused".
		//      * new epoch (appliedEpoch == 0 or delta.sceneEpoch > appliedEpoch):
		//        must be full with baseSeq == 0, nextSeq == 1, publicationSeq == 1
		//        else reject "new-epoch-not-full" (faults the current epoch if any).
		//      * an accepted new-epoch full replaces the whole content and clears
		//        faulted.
		//  - full: every change must be Create with mask == kAllRenderProxyFields;
		//    changes must be ordered by value.traversalOrder == index (0..n-1).
		//  - incremental: Create (mask all fields, new key, new stableId in target,
		//    generation > any generation seen before for that stableId),
		//    Update (existing key, mask != 0 and subset of kAllRenderProxyFields,
		//    masked Mesh/Material versions must be >= the applied version,
		//    parent fields validated when Hierarchy is masked),
		//    Remove (mask == 0, existing key).
		//  - common validation: non-empty stableId; handles valid and of the
		//    right kind (mesh: kind == kProxyHandleMesh, material: kind ==
		//    kProxyHandleMaterial), versions >= 1; world/normal/bounds finite;
		//    when Bounds is set and boundsValid then boundsMin <= boundsMax;
		//    parent (parentStableId != 0) must exist in the target or be created
		//    earlier in this batch with exactly parentGeneration and must not be
		//    removed by this batch; a node may not be its own ancestor.
		//  - after simulating the whole batch: every proxy's parent must exist
		//    with the declared generation; parentStableId == 0 for roots;
		//    traversalOrder values must be a permutation of 0..count-1; count
		//    must not exceed capacity.
		//  - on success: appliedSeq = nextSeq, lastFrameId, counters and
		//    contentDigest updated, faulted = false.
		//  - on rejection: content, appliedSeq, epoch unchanged; rejectedApplies++;
		//    lastRejectReason/lastRejectPhase set; faulted = true (current epoch
		//    stopped) except for "stale-epoch".
		ApplyStatus apply(const GL_FRAME::SceneDelta& delta);

		// Replace the target with the given ordered list (recovery helper for
		// snapshots only; validates duplicates/order). Not used by apply().
		void clear();

		const Summary& summary() const { return summary_; }

		// Proxies in stable traversal order (traversalOrder 0..count-1).
		const std::vector<GL_FRAME::RenderProxy>& list() const { return ordered_; }

		// Find by exact key; nullptr if absent.
		const GL_FRAME::RenderProxy* find(const GL_FRAME::ProxyKey& key) const;

		// Find the current generation of a stableId; nullptr if absent.
		const GL_FRAME::RenderProxy* findByIdentity(GL_FRAME::Id stableId) const;

		// Recompute the content digest from |list()|.
		std::uint64_t computeContentDigest() const;

		void setCapacity(std::size_t capacity);
		std::size_t capacity() const { return capacity_; }

	private:
		using ProxyMap = std::unordered_map<GL_FRAME::ProxyKey, GL_FRAME::RenderProxy, GL_FRAME::ProxyKeyHash>;

		ApplyStatus reject(const char* reason, const char* phase, std::string detail, bool fault);
		bool validateBatch(const GL_FRAME::SceneDelta& delta, ProxyMap& nextMap,
			std::vector<GL_FRAME::RenderProxy>& nextOrdered, std::uint64_t& nextDigest,
			GL_FRAME::Id& nextEpoch, GL_FRAME::Id& nextSeq, ApplyStatus& status) const;
		static void rebuildOrdered(const ProxyMap& map, std::vector<GL_FRAME::RenderProxy>& ordered);

		std::size_t capacity_{ kDefaultCapacity };
		ProxyMap map_;
		std::vector<GL_FRAME::RenderProxy> ordered_;
		// Highest generation ever accepted per stableId (across epochs is
		// reset with a new epoch; monotonic inside the epoch chain).
		std::unordered_map<GL_FRAME::Id, GL_FRAME::Id> maxGeneration_;
		std::unordered_map<GL_FRAME::Id, GL_FRAME::Id> lastGeneration_;
		Summary summary_{};
	};
}
