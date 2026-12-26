#pragma once

// Multithreaded render phase 1 - M3 GT-side freeze and delta extraction
// (contract C03 "extract", "publication", "Frozen"). Pure CPU: no GL, no
// window, no scene/GT pointers. The input is a GT-owned projection borrowed
// for the duration of freeze(); the output FramePacket is a complete frozen
// value copy that never references GT objects.
//
// M3 scope: the projection is a plain value description of the scene
// (ProjectedNode list in stable traversal order + views + frozen blocks);
// the old renderer still draws during M3. M4 consumes the frozen packet in
// prepareView(); M7 replaces PublicationStub with the real Lease.
//
// Semantics:
//  - freeze(src, ticket): first freeze of an epoch (or forceFull) is a full
//    packet (baseSeq 0, nextSeq 1, publicationSeq 1, creates only). Later
//    freezes in the same epoch diff the current projection against the last
//    *published* proxies and emit only changed proxies/fields (empty delta
//    still consumes a sequence number).
//  - GT edit watermarks: markDirty(stableId, fieldMask) records an edit with
//    a monotonic serial; freeze() snapshots the watermark (the serial at
//    freeze time) together with the packet; markPublished() clears only the
//    dirty marks with serial <= that frozen watermark (writes after the
//    freeze stay pending), an abandoned freeze clears nothing.
//  - publication: PublicationStub reserves frameId/publicationSeq before the
//    freeze (tryBegin), publish() consumes the reserved sequence and
//    abandon() releases the sequence for reuse while the frameId stays a
//    permanent hole (frameIds are never reused; publicationSeq is reused
//    after an unpublishable cancel).

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>
#include "../engine/frame/FramePacket.h"

namespace GL_RUNTIME
{
	// One node of the GT-owned projection, in stable traversal order (the
	// index in ExtractionInput::nodes is the proxy traversal order).
	// Borrowed by freeze(): every value is copied, nothing is retained.
	struct ProjectedNode
	{
		GL_FRAME::Id stableId{ 0 };
		GL_FRAME::Id parentStableId{ 0 };      // 0 = root
		GL_FRAME::Id parentGeneration{ 0 };
		// GT stable-id generation. 0 = let extraction assign/keep: an existing
		// stableId keeps its generation, a new stableId starts at 1. GT must
		// pass a higher generation when a stableId is deleted and recreated.
		GL_FRAME::Id generation{ 0 };
		glm::mat4 world{ 1.0f };
		glm::mat3 normal{ 1.0f };
		bool transformValid{ true };
		glm::vec3 boundsMin{ 0.0f };
		glm::vec3 boundsMax{ 0.0f };
		bool boundsValid{ false };
		GL_FRAME::ProxyHandle mesh{};
		std::uint64_t meshVersion{ 0 };
		GL_FRAME::ProxyHandle material{};
		std::uint64_t materialVersion{ 0 };
		std::uint32_t materialFlags{ 0 };
		std::uint8_t drawLayer{ 0 };
		bool blend{ false };
		bool castShadow{ true };
		bool projection{ true };
		std::uint64_t instancingBatchKey{ 0 };
	};

	// One GT frame. Borrowed by freeze(); copied into the packet.
	struct ExtractionInput
	{
		GL_FRAME::Id sceneEpoch{ 0 };
		GL_FRAME::Id surfaceEpoch{ 0 };
		GL_FRAME::Stamp worldStamp{};
		GL_FRAME::FrameTime time{};
		GL_FRAME::Id firstInput{ 0 };
		GL_FRAME::Id lastInput{ 0 };
		GL_FRAME::Id vfxGeneration{ 0 };
		GL_FRAME::Id previewToken{ 0 };
		std::vector<ProjectedNode> nodes;      // GT traversal order
		std::vector<GL_FRAME::ViewData> views;
		GL_FRAME::FrameBlocks blocks;
	};

	// M3 publication handshake stand-in for the real Lease (M7). Single
	// in-flight reservation per epoch.
	class PublicationStub
	{
	public:
		struct Reservation
		{
			bool ok{ false };
			GL_FRAME::Ticket ticket{};
			std::string reason;   // "reservation-pending" | "stale-epoch" | "frame-id-reused" | "epoch-zero"
		};
		struct Result
		{
			bool ok{ false };
			std::string reason;   // "no-reservation" | "ticket-mismatch" | "sequence-mismatch" | "frame-mismatch"
		};

		void reset();   // clears epoch/sequence/frame counters and reservations

		// Reserve the next publication for |frameId| in |sceneEpoch|.
		//  - epoch must be >= current epoch; a newer epoch resets the sequence
		//    (next publicationSeq = 1). An older epoch is rejected "stale-epoch".
		//  - frameId must be strictly greater than the last frameId handed out
		//    (holes are allowed: a cancelled frameId is never reused);
		//    rejected "frame-id-reused" otherwise.
		//  - at most one unpublished reservation is outstanding
		//    ("reservation-pending" for a second tryBegin).
		//  - publicationSeq = lastPublishedSeq + 1.
		Reservation tryBegin(GL_FRAME::Id sceneEpoch, GL_FRAME::Id frameId);
		// Consume the reserved publicationSeq (must equal lastPublishedSeq+1
		// and match the outstanding reservation).
		Result publish(const GL_FRAME::Ticket& ticket);
		// Cancel an unpublished frame: the frameId stays a permanent hole, the
		// reserved publicationSeq becomes reusable, and no sequence is consumed.
		Result abandon(const GL_FRAME::Ticket& ticket);

		GL_FRAME::Id epoch() const { return epoch_; }
		GL_FRAME::Id lastPublishedSeq() const { return lastPublishedSeq_; }
		GL_FRAME::Id lastPublishedFrameId() const { return lastPublishedFrameId_; }
		GL_FRAME::Id lastFrameId() const { return lastFrameId_; }
		bool reservationPending() const { return reserved_; }
		GL_FRAME::Id reservedFrameId() const { return reservation_.frameId; }
		GL_FRAME::Id reservedPublicationSeq() const { return reservation_.publicationSeq; }
		const std::vector<GL_FRAME::Id>& abandonedFrameIds() const { return abandonedFrameIds_; }
		const std::vector<GL_FRAME::Id>& publishedFrameIds() const { return publishedFrameIds_; }

	private:
		GL_FRAME::Id epoch_{ 0 };
		GL_FRAME::Id lastPublishedSeq_{ 0 };
		GL_FRAME::Id lastPublishedFrameId_{ 0 };
		GL_FRAME::Id lastFrameId_{ 0 };
		bool reserved_{ false };
		GL_FRAME::Ticket reservation_{};
		std::vector<GL_FRAME::Id> abandonedFrameIds_;
		std::vector<GL_FRAME::Id> publishedFrameIds_;
	};

	class RuntimeFrameExtraction
	{
	public:
		struct Stats
		{
			std::uint64_t freezeCount{ 0 };
			std::uint64_t fullPackets{ 0 };
			std::uint64_t deltaPackets{ 0 };
			std::uint64_t emptyPackets{ 0 };
			std::uint64_t publishedPackets{ 0 };
			std::uint64_t abandonedPackets{ 0 };
			std::uint64_t creates{ 0 };
			std::uint64_t updates{ 0 };
			std::uint64_t removes{ 0 };
			std::uint64_t dirtyMarksTotal{ 0 };
			std::uint64_t dirtyClearedTotal{ 0 };
			std::uint64_t dirtyPending{ 0 };
			std::uint64_t lastVisitedNodes{ 0 };
			std::uint64_t visitedNodesTotal{ 0 };
			std::uint64_t lastChanges{ 0 };
			std::uint64_t lastCreates{ 0 };
			std::uint64_t lastUpdates{ 0 };
			std::uint64_t lastRemoves{ 0 };
			GL_FRAME::Id lastFrozenFrameId{ 0 };
			GL_FRAME::Id lastPublishedFrameId{ 0 };
			std::uint64_t lastFreezeWatermark{ 0 };
			std::uint64_t lastPublishedWatermark{ 0 };
			bool lastWasFull{ false };
			std::size_t baselineCopies{};
			GL_FRAME::Id epoch{ 0 };
		};

		RuntimeFrameExtraction() = default;

		// Forget published proxies, pending freezes, watermarks and stats.
		void reset();

		// GT edit watermark: record that |fieldMask| of |stableId| was edited
		// after the last freeze. Returns the monotonic edit serial (>= 1).
		// Content diffing stays authoritative for the emitted delta; the dirty
		// marks drive watermark clearing and stats.
		std::uint64_t markDirty(GL_FRAME::Id stableId, std::uint32_t fieldMask);

		// Read the watermark, freeze a full or incremental packet for |ticket|.
		// The packet is a complete value copy; after this call the caller may
		// mutate or destroy the input projection with no effect on the packet.
		// |forceFull| forces a full packet (used on explicit rebuild).
		// The freeze becomes pending until markPublished/markAbandoned.
		GL_FRAME::FramePacket freeze(const ExtractionInput& src, const GL_FRAME::Ticket& ticket, bool forceFull = false);

		// Commit the pending freeze for |frameId|: the frozen proxies become the
		// diff baseline and dirty marks with serial <= the frozen watermark are
		// cleared (later writes stay pending). Returns false when |frameId| is
		// not the pending freeze.
		bool markPublished(GL_FRAME::Id frameId);

		// Drop the pending freeze for |frameId| without moving the baseline or
		// clearing any dirty mark. Returns false when |frameId| is not pending.
		bool markAbandoned(GL_FRAME::Id frameId);

		bool hasPendingFreeze() const { return pending_.valid; }
		GL_FRAME::Id pendingFrameId() const { return pending_.frameId; }

		const Stats& stats() const { return stats_; }

	private:
		struct PendingFreeze
		{
			bool valid{ false };
			GL_FRAME::Id frameId{ 0 };
			GL_FRAME::Id epoch{ 0 };
			GL_FRAME::Id nextSeq{ 0 };
			std::uint64_t watermark{ 0 };
			std::unordered_map<GL_FRAME::Id, GL_FRAME::RenderProxy> proxies;   // candidate baseline by stableId
			std::unordered_map<GL_FRAME::Id, GL_FRAME::Id> maxGeneration;      // candidate generation history
			std::uint64_t frozenChanges{ 0 };
			bool wasFull{ false };
			bool patchOnly{};
			std::vector<GL_FRAME::RenderProxy> updates;
		};

		struct DirtyMark
		{
			std::uint64_t serial{ 0 };
			GL_FRAME::Id stableId{ 0 };
			std::uint32_t fieldMask{ 0 };
		};

		void resetStats();
		static GL_FRAME::RenderProxy buildProxy(const ProjectedNode& node, GL_FRAME::Id epoch, GL_FRAME::Id generation, std::uint32_t order);

		GL_FRAME::Id publishedEpoch_{ 0 };
		GL_FRAME::Id publishedSeq_{ 0 };
		std::unordered_map<GL_FRAME::Id, GL_FRAME::RenderProxy> published_;
		std::unordered_map<GL_FRAME::Id, GL_FRAME::Id> publishedMaxGeneration_;
		std::uint64_t editSerial_{ 0 };
		std::vector<DirtyMark> dirty_;
		PendingFreeze pending_{};
		Stats stats_{};
	};
}
