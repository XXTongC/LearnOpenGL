#include "RenderScene.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace GL_RUNTIME
{
	namespace
	{
		using GL_FRAME::Id;
		using GL_FRAME::ProxyChange;
		using GL_FRAME::ProxyChangeKind;
		using GL_FRAME::ProxyHandle;
		using GL_FRAME::ProxyKey;
		using GL_FRAME::RenderProxy;

		constexpr std::uint32_t kFieldTransform = static_cast<std::uint32_t>(GL_FRAME::RenderProxyField::Transform);
		constexpr std::uint32_t kFieldBounds = static_cast<std::uint32_t>(GL_FRAME::RenderProxyField::Bounds);
		constexpr std::uint32_t kFieldMesh = static_cast<std::uint32_t>(GL_FRAME::RenderProxyField::Mesh);
		constexpr std::uint32_t kFieldMaterial = static_cast<std::uint32_t>(GL_FRAME::RenderProxyField::Material);
		constexpr std::uint32_t kFieldDrawLayer = static_cast<std::uint32_t>(GL_FRAME::RenderProxyField::DrawLayer);
		constexpr std::uint32_t kFieldBlend = static_cast<std::uint32_t>(GL_FRAME::RenderProxyField::Blend);
		constexpr std::uint32_t kFieldCastShadow = static_cast<std::uint32_t>(GL_FRAME::RenderProxyField::CastShadow);
		constexpr std::uint32_t kFieldProjection = static_cast<std::uint32_t>(GL_FRAME::RenderProxyField::Projection);
		constexpr std::uint32_t kFieldInstanceBatch = static_cast<std::uint32_t>(GL_FRAME::RenderProxyField::InstanceBatch);
		constexpr std::uint32_t kFieldOrder = static_cast<std::uint32_t>(GL_FRAME::RenderProxyField::Order);
		constexpr std::uint32_t kFieldHierarchy = static_cast<std::uint32_t>(GL_FRAME::RenderProxyField::Hierarchy);
		constexpr std::uint32_t kAllFields = GL_FRAME::kAllRenderProxyFields;

		bool finiteVec3(const glm::vec3& v)
		{
			return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
		}

		bool finiteMat3(const glm::mat3& m)
		{
			for (int c = 0; c < 3; ++c)
				for (int r = 0; r < 3; ++r)
					if (!std::isfinite(m[c][r]))
						return false;
			return true;
		}

		bool finiteMat4(const glm::mat4& m)
		{
			for (int c = 0; c < 4; ++c)
				for (int r = 0; r < 4; ++r)
					if (!std::isfinite(m[c][r]))
						return false;
			return true;
		}

		std::string keyText(const ProxyKey& key)
		{
			return "stableId=" + std::to_string(key.stableId) + " generation=" + std::to_string(key.generation);
		}

		// Validate one mesh/material handle tuple. Returns nullptr when valid,
		// otherwise a reason token ("invalid-handle" / "invalid-value").
		const char* validateHandleField(const ProxyHandle& handle, std::uint32_t expectedKind,
			std::uint64_t version, const char* fieldName, std::string& detail)
		{
			if (handle.kind == GL_FRAME::kProxyHandleNone)
			{
				if (handle.slot != 0 || handle.generation != 0)
				{
					detail = std::string(fieldName) + ": handle kind is none but slot/generation is not zero";
					return "invalid-handle";
				}
				if (version != 0)
				{
					detail = std::string(fieldName) + ": non-zero version without a handle";
					return "invalid-value";
				}
				return nullptr;
			}
			if (handle.kind != expectedKind)
			{
				detail = std::string(fieldName) + ": handle kind " + std::to_string(handle.kind) + " does not match expected kind " + std::to_string(expectedKind);
				return "invalid-handle";
			}
			if (handle.generation == 0)
			{
				detail = std::string(fieldName) + ": handle generation is zero";
				return "invalid-handle";
			}
			if (version == 0)
			{
				detail = std::string(fieldName) + ": version must be >= 1";
				return "stale-version";
			}
			return nullptr;
		}

		// Validate the values named by |mask| (handles, versions >= 1, finite
		// world/normal/bounds, boundsMin <= boundsMax when boundsValid).
		// Version downgrade checks (stale-version) live in validateBatch because
		// they need the previously applied proxy.
		const char* validateMaskedValues(const RenderProxy& v, std::uint32_t mask, std::string& detail)
		{
			if (mask & kFieldMesh)
			{
				const char* reason = validateHandleField(v.mesh, GL_FRAME::kProxyHandleMesh, v.meshVersion, "mesh", detail);
				if (reason != nullptr)
					return reason;
			}
			if (mask & kFieldMaterial)
			{
				const char* reason = validateHandleField(v.material, GL_FRAME::kProxyHandleMaterial, v.materialVersion, "material", detail);
				if (reason != nullptr)
					return reason;
			}
			if (mask & kFieldTransform)
			{
				if (!finiteMat4(v.world))
				{
					detail = "world matrix is not finite";
					return "invalid-value";
				}
				if (!finiteMat3(v.normal))
				{
					detail = "normal matrix is not finite";
					return "invalid-value";
				}
			}
			if (mask & kFieldBounds)
			{
				if (!finiteVec3(v.boundsMin) || !finiteVec3(v.boundsMax))
				{
					detail = "bounds are not finite";
					return "invalid-value";
				}
				if (v.boundsValid)
				{
					if (v.boundsMin.x > v.boundsMax.x || v.boundsMin.y > v.boundsMax.y || v.boundsMin.z > v.boundsMax.z)
					{
						detail = "boundsMin exceeds boundsMax";
						return "invalid-value";
					}
				}
			}
			return nullptr;
		}

		const char* valueReasonPhase(const char* reason)
		{
			return (reason != nullptr && std::string(reason) == "stale-version") ? "versions" : "values";
		}

		RenderProxy applyMasked(const RenderProxy& current, const RenderProxy& incoming, std::uint32_t mask)
		{
			RenderProxy p = current;
			if (mask & kFieldTransform)
			{
				p.world = incoming.world;
				p.normal = incoming.normal;
				p.transformValid = incoming.transformValid;
			}
			if (mask & kFieldBounds)
			{
				p.boundsMin = incoming.boundsMin;
				p.boundsMax = incoming.boundsMax;
				p.boundsValid = incoming.boundsValid;
			}
			if (mask & kFieldMesh)
			{
				p.mesh = incoming.mesh;
				p.meshVersion = incoming.meshVersion;
			}
			if (mask & kFieldMaterial)
			{
				p.material = incoming.material;
				p.materialVersion = incoming.materialVersion;
				p.materialFlags = incoming.materialFlags;
			}
			if (mask & kFieldDrawLayer)
				p.drawLayer = incoming.drawLayer;
			if (mask & kFieldBlend)
				p.blend = incoming.blend;
			if (mask & kFieldCastShadow)
				p.castShadow = incoming.castShadow;
			if (mask & kFieldProjection)
				p.projection = incoming.projection;
			if (mask & kFieldInstanceBatch)
				p.instancingBatchKey = incoming.instancingBatchKey;
			if (mask & kFieldOrder)
				p.traversalOrder = incoming.traversalOrder;
			if (mask & kFieldHierarchy)
			{
				p.parentStableId = incoming.parentStableId;
				p.parentGeneration = incoming.parentGeneration;
			}
			return p;
		}
	}

	RenderScene::RenderScene(std::size_t capacity)
		: capacity_(capacity)
	{
	}

	RenderScene::ApplyStatus RenderScene::reject(const char* reason, const char* phase, std::string detail, bool fault)
	{
		ApplyStatus status;
		status.ok = false;
		status.reason = reason != nullptr ? reason : "";
		status.phase = phase != nullptr ? phase : "";
		status.detail = std::move(detail);
		++summary_.rejectedApplies;
		summary_.lastRejectReason = status.reason;
		summary_.lastRejectPhase = status.phase;
		if (fault)
		{
			summary_.faulted = true;
			summary_.faultReason = status.reason;
		}
		return status;
	}

	RenderScene::ApplyStatus RenderScene::apply(const GL_FRAME::SceneDelta& delta)
	{
		// ---- epoch / sequence gate (phase "epoch" / "sequence") ----
		if (delta.sceneEpoch == 0)
			return reject("invalid-sequence", "epoch", "sceneEpoch is 0", true);
		if (delta.nextSeq == 0)
			return reject("invalid-sequence", "sequence", "nextSeq is 0", true);

		const Id appliedEpoch = summary_.sceneEpoch;
		if (delta.sceneEpoch < appliedEpoch)
			return reject("stale-epoch", "epoch",
				"sceneEpoch " + std::to_string(delta.sceneEpoch) + " < appliedEpoch " + std::to_string(appliedEpoch), false);

		if (delta.sceneEpoch == appliedEpoch)
		{
			// Same epoch: incremental only, no gaps, no ticket reuse, no frameId reuse.
			if (summary_.faulted)
				return reject("epoch-faulted", "epoch",
					"epoch " + std::to_string(delta.sceneEpoch) + " is faulted (" + summary_.faultReason + "); only a new-epoch full packet recovers", true);
			if (delta.full)
				return reject("full-in-existing-epoch", "epoch",
					"full packet in already-applied epoch " + std::to_string(delta.sceneEpoch), true);
			if (delta.baseSeq != summary_.appliedSeq)
				return reject("base-seq-gap", "sequence",
					"baseSeq " + std::to_string(delta.baseSeq) + " != appliedSeq " + std::to_string(summary_.appliedSeq), true);
			if (delta.nextSeq != delta.baseSeq + 1 || delta.publicationSeq != delta.nextSeq)
				return reject("sequence-ticket", "sequence",
					"nextSeq " + std::to_string(delta.nextSeq) + " / publicationSeq " + std::to_string(delta.publicationSeq) + " do not follow baseSeq " + std::to_string(delta.baseSeq), true);
			if (delta.frameId != 0 && delta.frameId <= summary_.lastFrameId)
				return reject("frame-id-reused", "sequence",
					"frameId " + std::to_string(delta.frameId) + " <= lastFrameId " + std::to_string(summary_.lastFrameId), true);
		}
		else
		{
			// New epoch: must be a full packet starting a fresh sequence. Only an
			// already-applied epoch can be faulted; a malformed first packet on an
			// empty target leaves the target faulted=false so a valid full can
			// still start it.
			if (!delta.full || delta.baseSeq != 0 || delta.nextSeq != 1 || delta.publicationSeq != 1)
				return reject("new-epoch-not-full", "epoch",
					"new epoch " + std::to_string(delta.sceneEpoch) + " requires full with baseSeq=0 nextSeq=1 publicationSeq=1", appliedEpoch != 0);
			if (delta.frameId != 0 && delta.frameId <= summary_.lastFrameId)
				return reject("frame-id-reused", "sequence",
					"frameId " + std::to_string(delta.frameId) + " <= lastFrameId " + std::to_string(summary_.lastFrameId), true);
		}

		// A sorted, unique stream of value edits preserves all structural
		// invariants. Preflight every edit before mutating either index.
		// Irregular input uses the full validator and its exact diagnostics.
		bool patch = !delta.full && ordered_.size() <= capacity_;
		std::size_t nextOrder = 0;
		for (const auto& change : delta.changes)
		{
			if (!patch) break;
			const auto& value = change.value;
			const auto mask = change.mask;
			const auto it = map_.find(change.key);
			std::string detail;
			patch = change.kind == ProxyChangeKind::Update && it != map_.end()
				&& value.key == change.key && mask && !(mask & ~(kFieldTransform | kFieldBounds))
				&& it->second.traversalOrder >= nextOrder
				&& !validateMaskedValues(value, mask, detail);
			if (patch) nextOrder = std::size_t(it->second.traversalOrder) + 1;
		}
		if (patch)
		{
			for (const auto& change : delta.changes)
			{
				auto& current = map_.at(change.key);
				current = applyMasked(current, change.value, change.mask);
				ordered_[current.traversalOrder] = current;
			}
			summary_.appliedSeq = delta.nextSeq;
			if (delta.frameId) summary_.lastFrameId = delta.frameId;
			++summary_.deltaApplies;
			summary_.appliedUpdates += delta.changes.size();
			if (delta.changes.empty()) ++summary_.emptyDeltas;
			else summary_.contentDigest = computeContentDigest();
			ApplyStatus accepted;
			accepted.ok = accepted.patched = true;
			return accepted;
		}

		// ---- validate the whole batch into staging containers ----
		ProxyMap nextMap;
		std::vector<RenderProxy> nextOrdered;
		std::uint64_t nextDigest = 0;
		Id nextEpoch = delta.sceneEpoch;
		Id nextSeq = delta.nextSeq;
		ApplyStatus status;
		if (!validateBatch(delta, nextMap, nextOrdered, nextDigest, nextEpoch, nextSeq, status))
			return reject(status.reason.c_str(), status.phase.c_str(), status.detail, true);

		// ---- commit atomically ----
		map_ = std::move(nextMap);
		ordered_ = std::move(nextOrdered);

		// Generation history: per stableId monotonic inside the epoch chain;
		// reset by an accepted new-epoch full. Removed stableIds keep their
		// highest generation so a same-generation recreate is rejected.
		std::unordered_map<Id, Id> nextMaxGeneration;
		if (!delta.full)
			nextMaxGeneration = maxGeneration_;
		for (const ProxyChange& change : delta.changes)
		{
			if (change.kind != ProxyChangeKind::Create)
				continue;
			auto it = nextMaxGeneration.find(change.key.stableId);
			if (it == nextMaxGeneration.end())
				nextMaxGeneration.emplace(change.key.stableId, change.key.generation);
			else if (it->second < change.key.generation)
				it->second = change.key.generation;
		}
		maxGeneration_ = std::move(nextMaxGeneration);
		lastGeneration_.clear();
		for (const auto& entry : map_)
			lastGeneration_[entry.first.stableId] = entry.first.generation;

		summary_.sceneEpoch = nextEpoch;
		summary_.appliedSeq = nextSeq;
		if (delta.frameId != 0)
			summary_.lastFrameId = delta.frameId;
		summary_.proxyCount = static_cast<std::uint64_t>(ordered_.size());
		summary_.contentDigest = nextDigest;
		summary_.faulted = false;
		summary_.faultReason.clear();
		if (delta.full)
		{
			++summary_.fullApplies;
		}
		else
		{
			++summary_.deltaApplies;
			if (delta.changes.empty())
				++summary_.emptyDeltas;
		}
		for (const ProxyChange& change : delta.changes)
		{
			if (change.kind == ProxyChangeKind::Create)
				++summary_.appliedCreates;
			else if (change.kind == ProxyChangeKind::Update)
				++summary_.appliedUpdates;
			else if (change.kind == ProxyChangeKind::Remove)
				++summary_.appliedRemoves;
		}

		ApplyStatus accepted;
		accepted.ok = true;
		return accepted;
	}

	bool RenderScene::validateBatch(const GL_FRAME::SceneDelta& delta, ProxyMap& nextMap,
		std::vector<GL_FRAME::RenderProxy>& nextOrdered, std::uint64_t& nextDigest,
		GL_FRAME::Id& nextEpoch, GL_FRAME::Id& nextSeq, ApplyStatus& status) const
	{
		auto fail = [&status](const char* reason, const char* phase, std::string detail) -> bool
		{
			status.ok = false;
			status.reason = reason;
			status.phase = phase;
			status.detail = std::move(detail);
			return false;
		};

		const bool full = delta.full;
		const std::size_t changeCount = delta.changes.size();

		// ================= pass 1: keys / masks (phase "keys") =================
		std::unordered_set<ProxyKey, GL_FRAME::ProxyKeyHash> seenKeys;
		std::unordered_set<ProxyKey, GL_FRAME::ProxyKeyHash> simKeySet;
		std::unordered_map<Id, Id> simStableGen;   // stableId -> generation present in simulated state
		std::unordered_map<Id, Id> maxGenSeen;     // stableId -> highest generation accepted so far
		if (!full)
		{
			simKeySet.reserve(map_.size() + changeCount + 1);
			simStableGen.reserve(map_.size() + changeCount + 1);
			for (const auto& entry : map_)
			{
				simKeySet.insert(entry.first);
				simStableGen[entry.first.stableId] = entry.first.generation;
			}
			maxGenSeen = maxGeneration_;
		}
		seenKeys.reserve(changeCount * 2 + 1);

		for (std::size_t i = 0; i < changeCount; ++i)
		{
			const ProxyChange& change = delta.changes[i];
			const ProxyKey& key = change.key;
			const std::string where = "#" + std::to_string(i) + " " + keyText(key) + ": ";

			if (!seenKeys.insert(key).second)
				return fail("duplicate-key", "keys", where + "key appears more than once in the batch");
			if (key.sceneEpoch != delta.sceneEpoch)
				return fail("key-epoch", "keys", where + "key.sceneEpoch != delta.sceneEpoch " + std::to_string(delta.sceneEpoch));
			if (key.generation == 0)
				return fail("missing-key", "keys", where + "key.generation is 0");
			if (key.stableId == 0)
				return fail("invalid-value", "values", where + "stableId is 0");

			if (change.kind == ProxyChangeKind::Create)
			{
				if (full && change.mask != kAllFields)
				{
					if (change.mask == 0)
						return fail("empty-create", "keys", where + "full create carries an empty mask");
					return fail("invalid-mask", "keys", where + "full create mask must be kAllRenderProxyFields");
				}
				if (!full && change.mask == 0)
					return fail("empty-create", "keys", where + "create carries an empty mask");
				if (change.mask != kAllFields)
					return fail("invalid-mask", "keys", where + "create mask must be kAllRenderProxyFields");
				// Same key still present -> create-existing. Otherwise a stale
				// generation (<= highest ever seen for the stableId) is reported
				// as stale-generation even when an older generation is still live;
				// a higher generation for a stableId that is still present is
				// create-existing (the old generation must be removed first).
				if (simKeySet.find(key) != simKeySet.end())
					return fail("create-existing", "keys", where + "key already exists in the target");
				auto mit = maxGenSeen.find(key.stableId);
				if (mit != maxGenSeen.end() && key.generation <= mit->second)
					return fail("stale-generation", "keys", where + "generation must be greater than the highest seen generation " + std::to_string(mit->second));
				if (simStableGen.find(key.stableId) != simStableGen.end())
					return fail("create-existing", "keys", where + "stableId already exists in the target with a different generation; remove it first");
				maxGenSeen[key.stableId] = key.generation;
				simKeySet.insert(key);
				simStableGen[key.stableId] = key.generation;
			}
			else if (change.kind == ProxyChangeKind::Update)
			{
				if (full)
					return fail("invalid-mask", "keys", where + "full packets allow Create changes only");
				if (change.mask == 0)
					return fail("invalid-mask", "keys", where + "update mask is empty");
				if ((change.mask & ~kAllFields) != 0)
					return fail("invalid-mask", "keys", where + "update mask has unknown bits " + std::to_string(change.mask & ~kAllFields));
				if (simKeySet.find(key) == simKeySet.end())
				{
					if (simStableGen.find(key.stableId) != simStableGen.end())
						return fail("stale-key", "keys", where + "stableId exists with a different generation");
					return fail("unknown-key", "keys", where + "update key is not present in the target");
				}
			}
			else if (change.kind == ProxyChangeKind::Remove)
			{
				if (full)
					return fail("invalid-mask", "keys", where + "full packets allow Create changes only");
				if (change.mask != 0)
					return fail("invalid-mask", "keys", where + "remove mask must be 0");
				if (simKeySet.find(key) == simKeySet.end())
				{
					if (simStableGen.find(key.stableId) != simStableGen.end())
						return fail("stale-key", "keys", where + "stableId exists with a different generation");
					return fail("unknown-key", "keys", where + "remove key is not present in the target");
				}
				simKeySet.erase(key);
				simStableGen.erase(key.stableId);
			}
			else
			{
				return fail("invalid-mask", "keys", where + "unknown change kind");
			}
		}

		// ============ pass 2: values / versions / dependencies ============
		nextMap.clear();
		if (!full)
			nextMap = map_;
		std::unordered_map<Id, Id> curStableGen;
		std::unordered_map<Id, Id> curParent;
		curStableGen.reserve(nextMap.size() + changeCount + 1);
		curParent.reserve(nextMap.size() + changeCount + 1);
		for (const auto& entry : nextMap)
		{
			curStableGen[entry.first.stableId] = entry.first.generation;
			curParent[entry.first.stableId] = entry.second.parentStableId;
		}
		std::unordered_set<Id> removedStableIds;

		// Shared parent validation: exists in the simulated state (target or an
		// earlier change of this batch) with exactly parentGeneration, is not
		// removed by this batch and does not introduce an ancestor cycle.
		auto checkParent = [&](Id nodeStableId, Id parentStableId, Id parentGeneration, const std::string& where, std::string& detail) -> const char*
		{
			if (parentStableId == 0)
				return nullptr;
			if (parentStableId == nodeStableId)
			{
				detail = where + "node lists itself as parent";
				return "dependency";
			}
			if (removedStableIds.find(parentStableId) != removedStableIds.end())
			{
				detail = where + "parent stableId " + std::to_string(parentStableId) + " is removed by this batch";
				return "parent-removed";
			}
			auto pit = curStableGen.find(parentStableId);
			if (pit == curStableGen.end())
			{
				detail = where + "parent stableId " + std::to_string(parentStableId) + " does not exist in the target or earlier in this batch";
				return "missing-parent";
			}
			if (pit->second != parentGeneration)
			{
				detail = where + "parent stableId " + std::to_string(parentStableId) + " has generation " + std::to_string(pit->second) + " but parentGeneration is " + std::to_string(parentGeneration);
				return "dependency";
			}
			Id cursor = parentStableId;
			std::size_t guard = 0;
			while (cursor != 0 && guard <= curParent.size() + 1)
			{
				if (cursor == nodeStableId)
				{
					detail = where + "parent chain loops back to the node (cycle)";
					return "dependency";
				}
				auto it = curParent.find(cursor);
				if (it == curParent.end())
					break;
				cursor = it->second;
				++guard;
			}
			return nullptr;
		};

		for (std::size_t i = 0; i < changeCount; ++i)
		{
			const ProxyChange& change = delta.changes[i];
			const ProxyKey& key = change.key;
			const std::string where = "#" + std::to_string(i) + " " + keyText(key) + ": ";
			std::string detail;

			if (change.kind == ProxyChangeKind::Create)
			{
				const RenderProxy& incoming = change.value;
				if (incoming.key != key)
					return fail("invalid-value", "values", where + "create value.key must equal change.key");
				if (incoming.parentStableId != 0 && incoming.parentGeneration == 0)
					return fail("invalid-value", "values", where + "non-zero parentStableId requires parentGeneration >= 1");
				const char* reason = validateMaskedValues(incoming, kAllFields, detail);
				if (reason != nullptr)
					return fail(reason, valueReasonPhase(reason), where + detail);

				reason = checkParent(key.stableId, incoming.parentStableId, incoming.parentGeneration, where, detail);
				if (reason != nullptr)
					return fail(reason, "dependencies", where + detail);

				RenderProxy proxy = incoming;
				proxy.key = key;
				nextMap[key] = proxy;
				curStableGen[key.stableId] = key.generation;
				curParent[key.stableId] = proxy.parentStableId;
				removedStableIds.erase(key.stableId);
			}
			else if (change.kind == ProxyChangeKind::Update)
			{
				auto it = nextMap.find(key);
				if (it == nextMap.end())
					return fail("unknown-key", "keys", where + "update key is not present in the target");
				const RenderProxy& incoming = change.value;
				const std::uint32_t mask = change.mask;
				if (incoming.key != key)
					return fail("invalid-value", "values", where + "update value.key must equal change.key");
				if ((mask & kFieldHierarchy) && incoming.parentStableId != 0 && incoming.parentGeneration == 0)
					return fail("invalid-value", "values", where + "non-zero parentStableId requires parentGeneration >= 1");

				const char* reason = validateMaskedValues(incoming, mask, detail);
				if (reason != nullptr)
					return fail(reason, valueReasonPhase(reason), where + detail);

				// Masked Mesh/Material versions must never go backwards and
				// must stay consistent with the replaced handle.
				if (mask & kFieldMesh)
				{
					if (incoming.meshVersion < it->second.meshVersion)
						return fail("stale-version", "versions", where + "meshVersion " + std::to_string(incoming.meshVersion) + " < applied meshVersion " + std::to_string(it->second.meshVersion));
				}
				if (mask & kFieldMaterial)
				{
					if (incoming.materialVersion < it->second.materialVersion)
						return fail("stale-version", "versions", where + "materialVersion " + std::to_string(incoming.materialVersion) + " < applied materialVersion " + std::to_string(it->second.materialVersion));
				}

				if (mask & kFieldHierarchy)
				{
					reason = checkParent(key.stableId, incoming.parentStableId, incoming.parentGeneration, where, detail);
					if (reason != nullptr)
						return fail(reason, "dependencies", where + detail);
				}

				RenderProxy updated = applyMasked(it->second, incoming, mask);
				updated.key = key;
				it->second = updated;
				if (mask & kFieldHierarchy)
					curParent[key.stableId] = updated.parentStableId;
			}
			else if (change.kind == ProxyChangeKind::Remove)
			{
				auto it = nextMap.find(key);
				if (it == nextMap.end())
					return fail("unknown-key", "keys", where + "remove key is not present in the target");
				nextMap.erase(it);
				curStableGen.erase(key.stableId);
				curParent.erase(key.stableId);
				removedStableIds.insert(key.stableId);
			}
		}

		// After the whole batch: every parent must still exist with the declared
		// generation (catches a parent removed later in the same batch, a parent
		// recreated with a different generation, ...).
		for (const auto& entry : nextMap)
		{
			const RenderProxy& proxy = entry.second;
			if (proxy.parentStableId == 0)
				continue;
			const std::string where = keyText(entry.first) + ": ";
			auto pit = curStableGen.find(proxy.parentStableId);
			if (pit == curStableGen.end())
			{
				if (removedStableIds.find(proxy.parentStableId) != removedStableIds.end())
					return fail("parent-removed", "dependencies", where + "parent stableId " + std::to_string(proxy.parentStableId) + " was removed by this batch but is still referenced");
				return fail("missing-parent", "dependencies", where + "parent stableId " + std::to_string(proxy.parentStableId) + " does not exist");
			}
			if (pit->second != proxy.parentGeneration)
			{
				return fail("dependency", "dependencies", where + "parent stableId " + std::to_string(proxy.parentStableId) + " has generation " + std::to_string(pit->second) + " but parentGeneration is " + std::to_string(proxy.parentGeneration));
			}
		}

		// ================== pass 3: stable traversal order (phase "order") ==================
		const std::size_t count = nextMap.size();
		if (full)
		{
			// Full packets carry creates already in traversal order.
			for (std::size_t i = 0; i < changeCount; ++i)
			{
				if (delta.changes[i].value.traversalOrder != i)
					return fail("order", "order", "#" + std::to_string(i) + ": full packet create traversalOrder " + std::to_string(delta.changes[i].value.traversalOrder) + " != index " + std::to_string(i));
			}
		}
		std::vector<std::uint8_t> seenOrder(count, 0);
		for (const auto& entry : nextMap)
		{
			const std::uint32_t order = entry.second.traversalOrder;
			if (order >= count)
				return fail("order", "order", keyText(entry.first) + ": traversalOrder " + std::to_string(order) + " is outside 0.." + std::to_string(count == 0 ? 0 : count - 1));
			if (seenOrder[order] != 0)
				return fail("order", "order", keyText(entry.first) + ": traversalOrder " + std::to_string(order) + " is used by more than one proxy");
			seenOrder[order] = 1;
		}

		// ================== pass 4: capacity (phase "capacity") ==================
		if (count > capacity_)
			return fail("capacity", "capacity", "proxy count " + std::to_string(count) + " exceeds capacity " + std::to_string(capacity_));

		rebuildOrdered(nextMap, nextOrdered);
		nextDigest = GL_FRAME::packetDigestOfProxyList(nextOrdered);
		nextEpoch = delta.sceneEpoch;
		nextSeq = delta.nextSeq;
		return true;
	}

	void RenderScene::clear()
	{
		map_.clear();
		ordered_.clear();
		maxGeneration_.clear();
		lastGeneration_.clear();
		summary_ = Summary{};
		summary_.contentDigest = computeContentDigest();
	}

	const GL_FRAME::RenderProxy* RenderScene::find(const GL_FRAME::ProxyKey& key) const
	{
		auto it = map_.find(key);
		return it == map_.end() ? nullptr : &it->second;
	}

	const GL_FRAME::RenderProxy* RenderScene::findByIdentity(GL_FRAME::Id stableId) const
	{
		auto it = lastGeneration_.find(stableId);
		if (it == lastGeneration_.end())
			return nullptr;
		return find(ProxyKey{ summary_.sceneEpoch, stableId, it->second });
	}

	std::uint64_t RenderScene::computeContentDigest() const
	{
		return GL_FRAME::packetDigestOfProxyList(ordered_);
	}

	void RenderScene::setCapacity(std::size_t capacity)
	{
		capacity_ = capacity;
	}

	void RenderScene::rebuildOrdered(const ProxyMap& map, std::vector<GL_FRAME::RenderProxy>& ordered)
	{
		ordered.clear();
		ordered.reserve(map.size());
		for (const auto& entry : map)
			ordered.push_back(entry.second);
		std::sort(ordered.begin(), ordered.end(), [](const RenderProxy& a, const RenderProxy& b)
		{
			if (a.traversalOrder != b.traversalOrder)
				return a.traversalOrder < b.traversalOrder;
			if (a.key.stableId != b.key.stableId)
				return a.key.stableId < b.key.stableId;
			return a.key.generation < b.key.generation;
		});
	}
}
