// Multithreaded render phase 1 - M3 GT-side freeze and delta extraction
// (contract C03 "extract", "publication", "Frozen").
//
// Pure CPU: no GL, no window, no scene/GT pointers. The GT-owned projection is
// borrowed only for the duration of freeze(); the returned FramePacket is a
// complete value copy (views and blocks are deep-copied) that never references
// GT objects. See RuntimeFrameExtraction.h for the contract.
//
// Delta layout: removes first (ascending old traversalOrder), then creates and
// updates in ascending new traversalOrder. The GT projection is in stable
// traversal order, so a parent is created before its children; RenderScene
// accepts a parent that exists in the target or was created earlier in the
// same batch.

#include "RuntimeFrameExtraction.h"

#include <algorithm>
#include <cstddef>
#include <unordered_set>
#include <utility>

namespace GL_RUNTIME
{
	namespace
	{
		// Field-level diff of two proxies that share the same key. Only the
		// fields named by the returned mask are carried by an Update change.
		std::uint32_t changedFields(const GL_FRAME::RenderProxy& before, const GL_FRAME::RenderProxy& after)
		{
			using GL_FRAME::RenderProxyField;
			std::uint32_t mask = 0;
			if (before.world != after.world || before.normal != after.normal || before.transformValid != after.transformValid)
				mask |= static_cast<std::uint32_t>(RenderProxyField::Transform);
			if (before.boundsMin != after.boundsMin || before.boundsMax != after.boundsMax || before.boundsValid != after.boundsValid)
				mask |= static_cast<std::uint32_t>(RenderProxyField::Bounds);
			if (before.mesh != after.mesh || before.meshVersion != after.meshVersion)
				mask |= static_cast<std::uint32_t>(RenderProxyField::Mesh);
			if (before.material != after.material || before.materialVersion != after.materialVersion || before.materialFlags != after.materialFlags)
				mask |= static_cast<std::uint32_t>(RenderProxyField::Material);
			if (before.drawLayer != after.drawLayer)
				mask |= static_cast<std::uint32_t>(RenderProxyField::DrawLayer);
			if (before.blend != after.blend)
				mask |= static_cast<std::uint32_t>(RenderProxyField::Blend);
			if (before.castShadow != after.castShadow)
				mask |= static_cast<std::uint32_t>(RenderProxyField::CastShadow);
			if (before.projection != after.projection)
				mask |= static_cast<std::uint32_t>(RenderProxyField::Projection);
			if (before.instancingBatchKey != after.instancingBatchKey)
				mask |= static_cast<std::uint32_t>(RenderProxyField::InstanceBatch);
			if (before.traversalOrder != after.traversalOrder)
				mask |= static_cast<std::uint32_t>(RenderProxyField::Order);
			if (before.parentStableId != after.parentStableId || before.parentGeneration != after.parentGeneration)
				mask |= static_cast<std::uint32_t>(RenderProxyField::Hierarchy);
			return mask;
		}

		GL_FRAME::ProxyChange makeChange(GL_FRAME::ProxyChangeKind kind, const GL_FRAME::ProxyKey& key, std::uint32_t mask, const GL_FRAME::RenderProxy& value)
		{
			GL_FRAME::ProxyChange change;
			change.kind = kind;
			change.key = key;
			change.mask = mask;
			change.value = value;
			return change;
		}
	}

	// ---- PublicationStub --------------------------------------------------

	void PublicationStub::reset()
	{
		epoch_ = 0;
		lastPublishedSeq_ = 0;
		lastPublishedFrameId_ = 0;
		lastFrameId_ = 0;
		reserved_ = false;
		reservation_ = {};
		abandonedFrameIds_.clear();
		publishedFrameIds_.clear();
	}

	PublicationStub::Reservation PublicationStub::tryBegin(GL_FRAME::Id sceneEpoch, GL_FRAME::Id frameId)
	{
		Reservation result;
		if (sceneEpoch == 0)
		{
			result.reason = "epoch-zero";
			return result;
		}
		if (sceneEpoch < epoch_)
		{
			result.reason = "stale-epoch";
			return result;
		}
		if (reserved_)
		{
			result.reason = "reservation-pending";
			return result;
		}
		if (frameId <= lastFrameId_)
		{
			result.reason = "frame-id-reused";
			return result;
		}

		if (sceneEpoch > epoch_)
		{
			// A newer epoch restarts the publication sequence; frameIds stay
			// globally monotonic across epochs.
			epoch_ = sceneEpoch;
			lastPublishedSeq_ = 0;
		}
		lastFrameId_ = frameId;
		reserved_ = true;
		reservation_.frameId = frameId;
		reservation_.sceneEpoch = sceneEpoch;
		reservation_.surfaceEpoch = 0;
		reservation_.publicationSeq = lastPublishedSeq_ + 1;

		result.ok = true;
		result.ticket = reservation_;
		return result;
	}

	PublicationStub::Result PublicationStub::publish(const GL_FRAME::Ticket& ticket)
	{
		Result result;
		if (!reserved_)
		{
			result.reason = "no-reservation";
			return result;
		}
		if (ticket.frameId != reservation_.frameId)
		{
			result.reason = "frame-mismatch";
			return result;
		}
		if (ticket.sceneEpoch != reservation_.sceneEpoch)
		{
			result.reason = "ticket-mismatch";
			return result;
		}
		if (ticket.publicationSeq != reservation_.publicationSeq || ticket.publicationSeq != lastPublishedSeq_ + 1)
		{
			result.reason = "sequence-mismatch";
			return result;
		}

		lastPublishedSeq_ = ticket.publicationSeq;
		lastPublishedFrameId_ = ticket.frameId;
		publishedFrameIds_.push_back(ticket.frameId);
		reserved_ = false;
		reservation_ = {};
		result.ok = true;
		return result;
	}

	PublicationStub::Result PublicationStub::abandon(const GL_FRAME::Ticket& ticket)
	{
		Result result;
		if (!reserved_)
		{
			result.reason = "no-reservation";
			return result;
		}
		if (ticket.frameId != reservation_.frameId)
		{
			result.reason = "frame-mismatch";
			return result;
		}
		if (ticket.sceneEpoch != reservation_.sceneEpoch)
		{
			result.reason = "ticket-mismatch";
			return result;
		}
		if (ticket.publicationSeq != reservation_.publicationSeq || ticket.publicationSeq != lastPublishedSeq_ + 1)
		{
			result.reason = "sequence-mismatch";
			return result;
		}

		// The frameId stays a permanent hole; the reserved publicationSeq is
		// released for reuse because no sequence is consumed.
		abandonedFrameIds_.push_back(ticket.frameId);
		reserved_ = false;
		reservation_ = {};
		result.ok = true;
		return result;
	}

	// ---- RuntimeFrameExtraction -------------------------------------------

	void RuntimeFrameExtraction::reset()
	{
		publishedEpoch_ = 0;
		publishedSeq_ = 0;
		published_.clear();
		publishedMaxGeneration_.clear();
		editSerial_ = 0;
		dirty_.clear();
		pending_ = PendingFreeze{};
		resetStats();
	}

	void RuntimeFrameExtraction::resetStats()
	{
		stats_ = Stats{};
	}

	std::uint64_t RuntimeFrameExtraction::markDirty(GL_FRAME::Id stableId, std::uint32_t fieldMask)
	{
		++editSerial_;
		DirtyMark mark;
		mark.serial = editSerial_;
		mark.stableId = stableId;
		mark.fieldMask = fieldMask;
		dirty_.push_back(mark);
		++stats_.dirtyMarksTotal;
		stats_.dirtyPending = static_cast<std::uint64_t>(dirty_.size());
		return editSerial_;
	}

	GL_FRAME::RenderProxy RuntimeFrameExtraction::buildProxy(const ProjectedNode& node, GL_FRAME::Id epoch, GL_FRAME::Id generation, std::uint32_t order)
	{
		GL_FRAME::RenderProxy proxy;
		proxy.key.sceneEpoch = epoch;
		proxy.key.stableId = node.stableId;
		proxy.key.generation = generation;
		proxy.parentStableId = node.parentStableId;
		proxy.parentGeneration = node.parentGeneration;
		proxy.world = node.world;
		proxy.normal = node.normal;
		proxy.transformValid = node.transformValid;
		proxy.boundsMin = node.boundsMin;
		proxy.boundsMax = node.boundsMax;
		proxy.boundsValid = node.boundsValid;
		proxy.mesh = node.mesh;
		proxy.meshVersion = node.meshVersion;
		proxy.material = node.material;
		proxy.materialVersion = node.materialVersion;
		proxy.materialFlags = node.materialFlags;
		proxy.drawLayer = node.drawLayer;
		proxy.blend = node.blend;
		proxy.castShadow = node.castShadow;
		proxy.projection = node.projection;
		proxy.instancingBatchKey = node.instancingBatchKey;
		proxy.traversalOrder = order;
		return proxy;
	}

	GL_FRAME::FramePacket RuntimeFrameExtraction::freeze(const ExtractionInput& src, const GL_FRAME::Ticket& ticket, bool forceFull)
	{
		using GL_FRAME::Id;
		using GL_FRAME::ProxyChange;
		using GL_FRAME::ProxyChangeKind;
		using GL_FRAME::RenderProxy;

		++stats_.freezeCount;
		stats_.epoch = src.sceneEpoch;
		stats_.lastFrozenFrameId = ticket.frameId;
		stats_.lastVisitedNodes = static_cast<std::uint64_t>(src.nodes.size());
		stats_.visitedNodesTotal += stats_.lastVisitedNodes;

		// First freeze of an epoch (or an explicit rebuild) is a full packet;
		// later freezes diff against the last *published* proxies.
		const bool full = forceFull || publishedSeq_ == 0 || publishedEpoch_ != src.sceneEpoch;
		const std::uint64_t watermark = editSerial_;

		// Stable identities at the same traversal positions prove uniqueness
		// and rule out creates/removals. Keep the published maps read-only
		// until the queue accepts the packet, including on abandonment.
		bool patchOnly = !full && src.nodes.size() == published_.size();
		for (std::size_t i = 0; patchOnly && i < src.nodes.size(); ++i)
		{
			const auto& node = src.nodes[i];
			const auto it = published_.find(node.stableId);
			patchOnly = it != published_.end() && it->second.traversalOrder == i
				&& (!node.generation || node.generation == it->second.key.generation);
		}
		std::unordered_map<Id, RenderProxy> candidate;
		std::unordered_map<Id, Id> maxGeneration;
		if (!full && !patchOnly)
		{
			candidate = published_;
			maxGeneration = publishedMaxGeneration_;
		}

		std::vector<ProxyChange> upserts;
		upserts.reserve(patchOnly ? stats_.lastChanges : src.nodes.size());
		std::vector<std::pair<std::uint32_t, ProxyChange>> removals;
		std::unordered_set<Id> present;
		if (!patchOnly) present.reserve(src.nodes.size());

		for (std::size_t index = 0; index < src.nodes.size(); ++index)
		{
			const ProjectedNode& node = src.nodes[index];
			const Id stableId = node.stableId;

			if (patchOnly)
			{
				const auto& before = published_.at(stableId);
				const auto proxy = buildProxy(node, src.sceneEpoch, before.key.generation, static_cast<std::uint32_t>(index));
				const auto mask = changedFields(before, proxy);
				if (mask) upserts.push_back(makeChange(ProxyChangeKind::Update, proxy.key, mask, proxy));
				continue;
			}

			// Generation: 0 lets extraction assign/keep; an explicit value is
			// kept unless it would collide with the generation history.
			Id generation = 0;
			const auto baseline = candidate.find(stableId);
			const auto history = maxGeneration.find(stableId);
			if (node.generation != 0)
			{
				generation = node.generation;
				// The explicit generation of the incarnation that is still in
				// the published baseline is the current generation, not a
				// conflict: the same incarnation is projected again (GT keeps
				// passing its generation every frame). Only a different
				// explicit generation that does not exceed the history is
				// bumped to max+1.
				const bool sameAsBaseline = baseline != candidate.end() && baseline->second.key.generation == generation;
				if (!sameAsBaseline && history != maxGeneration.end() && generation <= history->second)
					generation = history->second + 1;
			}
			else if (baseline != candidate.end())
			{
				generation = baseline->second.key.generation;
			}
			else if (history != maxGeneration.end())
			{
				generation = history->second + 1;
			}
			else
			{
				generation = 1;
			}

			const RenderProxy proxy = buildProxy(node, src.sceneEpoch, generation, static_cast<std::uint32_t>(index));
			present.insert(stableId);

			if (full || baseline == candidate.end())
			{
				upserts.push_back(makeChange(ProxyChangeKind::Create, proxy.key, GL_FRAME::kAllRenderProxyFields, proxy));
			}
			else if (baseline->second.key.generation != generation)
			{
				// A stableId whose generation was raised while it is still in
				// the baseline cannot be expressed as an Update: remove the old
				// key and create the new one in the same batch (removes first).
				removals.emplace_back(baseline->second.traversalOrder,
					makeChange(ProxyChangeKind::Remove, baseline->second.key, 0, RenderProxy{}));
				upserts.push_back(makeChange(ProxyChangeKind::Create, proxy.key, GL_FRAME::kAllRenderProxyFields, proxy));
			}
			else
			{
				const std::uint32_t mask = changedFields(baseline->second, proxy);
				if (mask != 0)
					upserts.push_back(makeChange(ProxyChangeKind::Update, proxy.key, mask, proxy));
			}

			candidate[stableId] = proxy;
			const Id previousMax = history != maxGeneration.end() ? history->second : 0;
			maxGeneration[stableId] = std::max(previousMax, generation);
		}

		if (!full && !patchOnly)
		{
			for (const auto& entry : published_)
			{
				if (present.find(entry.first) == present.end())
				{
					removals.emplace_back(entry.second.traversalOrder,
						makeChange(ProxyChangeKind::Remove, entry.second.key, 0, RenderProxy{}));
					// Removed proxies leave the baseline; the generation history
					// (maxGeneration) stays so a recreated stableId is bumped.
					candidate.erase(entry.first);
				}
			}
		}
		std::stable_sort(removals.begin(), removals.end(),
			[](const std::pair<std::uint32_t, ProxyChange>& a, const std::pair<std::uint32_t, ProxyChange>& b) { return a.first < b.first; });

		std::vector<ProxyChange> changes;
		if (removals.empty()) changes.swap(upserts);
		else changes.reserve(removals.size() + upserts.size());
		for (auto& removal : removals)
			changes.push_back(std::move(removal.second));
		for (auto& upsert : upserts)
			changes.push_back(std::move(upsert));

		std::uint64_t creates = 0;
		std::uint64_t updates = 0;
		std::uint64_t removes = 0;
		for (const ProxyChange& change : changes)
		{
			switch (change.kind)
			{
			case ProxyChangeKind::Create: ++creates; break;
			case ProxyChangeKind::Update: ++updates; break;
			case ProxyChangeKind::Remove: ++removes; break;
			}
		}
		const std::uint64_t changeCount = static_cast<std::uint64_t>(changes.size());

		// Complete frozen value copy: header, views and blocks are copied, the
		// proxies are values; nothing points back into GT.
		GL_FRAME::FramePacket packet;
		packet.header.ticket = ticket;
		packet.header.world = src.worldStamp;
		packet.header.time = src.time;
		packet.header.firstInput = src.firstInput;
		packet.header.lastInput = src.lastInput;
		packet.header.vfxGeneration = src.vfxGeneration;
		packet.header.previewToken = src.previewToken;
		packet.views = src.views;
		packet.blocks = std::make_shared<const GL_FRAME::FrameBlocks>(src.blocks);

		GL_FRAME::SceneDelta& delta = packet.scene;
		delta.sceneEpoch = src.sceneEpoch;
		delta.frameId = ticket.frameId;
		delta.publicationSeq = ticket.publicationSeq;
		delta.full = full;
		if (full)
		{
			delta.baseSeq = 0;
			delta.nextSeq = 1;
		}
		else
		{
			delta.baseSeq = publishedSeq_;
			delta.nextSeq = publishedSeq_ + 1;
		}
		delta.changes = std::move(changes);
		packet.digest = GL_FRAME::packetDigestOf(packet);

		pending_.valid = true;
		pending_.frameId = ticket.frameId;
		pending_.epoch = src.sceneEpoch;
		pending_.nextSeq = delta.nextSeq;
		pending_.watermark = watermark;
		pending_.proxies = std::move(candidate);
		pending_.maxGeneration = std::move(maxGeneration);
		pending_.frozenChanges = changeCount;
		pending_.wasFull = full;
		pending_.patchOnly = patchOnly;
		pending_.updates.clear();
		if (patchOnly)
		{
			pending_.updates.reserve(delta.changes.size());
			for (const auto& change : delta.changes) pending_.updates.push_back(change.value);
		}
		stats_.baselineCopies = patchOnly ? pending_.updates.size() : src.nodes.size();

		stats_.lastChanges = changeCount;
		stats_.lastCreates = creates;
		stats_.lastUpdates = updates;
		stats_.lastRemoves = removes;
		stats_.creates += creates;
		stats_.updates += updates;
		stats_.removes += removes;
		stats_.lastFreezeWatermark = watermark;
		stats_.lastWasFull = full;
		if (full)
			++stats_.fullPackets;
		else
			++stats_.deltaPackets;
		if (changeCount == 0)
			++stats_.emptyPackets;

		return packet;
	}

	bool RuntimeFrameExtraction::markPublished(GL_FRAME::Id frameId)
	{
		if (!pending_.valid || pending_.frameId != frameId)
			return false;

		// The frozen candidates become the diff baseline; the published epoch
		// and sequence advance together.
		if (pending_.patchOnly)
		{
			for (const auto& proxy : pending_.updates)
				published_.at(proxy.key.stableId) = proxy;
		}
		else
		{
			published_ = std::move(pending_.proxies);
			publishedMaxGeneration_ = std::move(pending_.maxGeneration);
		}
		publishedEpoch_ = pending_.epoch;
		publishedSeq_ = pending_.nextSeq;

		// Clear only the dirty marks that were already frozen (serial <= the
		// frozen watermark); edits recorded after the freeze stay pending.
		std::vector<DirtyMark> remaining;
		remaining.reserve(dirty_.size());
		for (const DirtyMark& mark : dirty_)
		{
			if (mark.serial <= pending_.watermark)
			{
				++stats_.dirtyClearedTotal;
			}
			else
			{
				remaining.push_back(mark);
			}
		}
		dirty_.swap(remaining);
		stats_.dirtyPending = static_cast<std::uint64_t>(dirty_.size());

		++stats_.publishedPackets;
		stats_.lastPublishedFrameId = frameId;
		stats_.lastPublishedWatermark = pending_.watermark;
		pending_ = PendingFreeze{};
		return true;
	}

	bool RuntimeFrameExtraction::markAbandoned(GL_FRAME::Id frameId)
	{
		if (!pending_.valid || pending_.frameId != frameId)
			return false;

		// Drop the pending freeze only: the baseline, the published sequence and
		// every dirty mark stay untouched.
		++stats_.abandonedPackets;
		pending_ = PendingFreeze{};
		return true;
	}
}
