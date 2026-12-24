// Multithreaded render phase 1 - M4 per-view preparation.
// Implements renderer/scene/ViewPreparation.h: the device-free replacement for
// the CPU half of RenderQueue::build + prepareSolarBelt. Pure CPU: no GL call,
// no device state, no scene/GT pointer; the inputs (RenderScene + FramePacket)
// are only read, never mutated.

#include "ViewPreparation.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "../Frustum.h"
#include "InstancePreparation.h"
#include "RenderScene.h"

namespace GL_RUNTIME
{
	namespace
	{
		bool isFiniteMatrix(const glm::mat4& matrix)
		{
			for (int column = 0; column < 4; ++column)
			{
				for (int row = 0; row < 4; ++row)
				{
					if (!std::isfinite(matrix[column][row]))
					{
						return false;
					}
				}
			}
			return true;
		}

		// A camera is usable when both matrices are finite and the depth range
		// is sane (near > 0, far > near).
		bool isUsableCamera(const GL_FRAME::ViewCameraData& camera)
		{
			return isFiniteMatrix(camera.view)
				&& isFiniteMatrix(camera.projection)
				&& std::isfinite(camera.nearPlane)
				&& std::isfinite(camera.farPlane)
				&& camera.nearPlane > 0.0f
				&& camera.farPlane > camera.nearPlane;
		}

		// PreparedView.frameId / sceneEpoch come from the packet ticket; a
		// packet that only carries the scene delta (ticket left zero) falls
		// back to the delta's own frameId / sceneEpoch.
		GL_FRAME::Id packetFrameId(const GL_FRAME::FramePacket& packet)
		{
			return packet.header.ticket.frameId != 0 ? packet.header.ticket.frameId : packet.scene.frameId;
		}

		GL_FRAME::Id packetSceneEpoch(const GL_FRAME::FramePacket& packet)
		{
			return packet.header.ticket.sceneEpoch != 0 ? packet.header.ticket.sceneEpoch : packet.scene.sceneEpoch;
		}

		// Transparent draw entry: decorated in traversal order, then sorted on
		// the camera-space z only (same comparator as RenderQueue: equal depths
		// keep the same std::sort permutation).
		struct TransparentEntry
		{
			float cameraSpaceZ{ 0.0f };
			GL_FRAME::Id stableId{ 0 };
		};

		float cameraSpaceZ(const glm::mat4& view, const glm::mat4& world)
		{
			const glm::vec4 origin = world * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
			return (view * origin).z;
		}

		std::uint64_t hashIdList(std::uint64_t h, const std::vector<GL_FRAME::Id>& ids)
		{
			h = GL_FRAME::packetDigestMix(h, static_cast<std::uint64_t>(ids.size()));
			for (GL_FRAME::Id id : ids)
			{
				h = GL_FRAME::packetDigestMix(h, id);
			}
			return h;
		}
	}

	std::uint64_t preparedViewDigest(const PreparedView& view)
	{
		// FNV-1a 64 over every field of PreparedView (except |digest| itself):
		// identity, the four id lists, the instance batches (flags, indices,
		// matrices by float bits, counters, error) and every stats counter.
		std::uint64_t h = 1469598103934665603ull;
		h = GL_FRAME::packetDigestMix(h, view.viewId);
		h = GL_FRAME::packetDigestMix(h, view.frameId);
		h = GL_FRAME::packetDigestMix(h, view.sceneEpoch);
		h = hashIdList(h, view.opaqueIds);
		h = hashIdList(h, view.transparentIds);
		h = hashIdList(h, view.shadowCandidateIds);
		h = GL_FRAME::packetDigestMix(h, static_cast<std::uint64_t>(view.extraOpaqueIndices.size()));
		for (std::uint32_t index : view.extraOpaqueIndices)
		{
			h = GL_FRAME::packetDigestMix(h, index);
		}
		h = GL_FRAME::packetDigestMix(h, static_cast<std::uint64_t>(view.instanceBatches.size()));
		for (const PreparedInstanceBatch& batch : view.instanceBatches)
		{
			h = GL_FRAME::packetDigestMix(h, batch.proxyStableId);
			h = GL_FRAME::packetDigestMix(h, batch.batchKey);
			h = GL_FRAME::packetDigestMix(h, batch.instanceCount);
			h = GL_FRAME::packetDigestMix(h, batch.compacted ? 1u : 0u);
			h = GL_FRAME::packetDigestMix(h, batch.fullStream ? 1u : 0u);
			h = GL_FRAME::packetDigestMix(h, static_cast<std::uint64_t>(batch.visibleStableIndices.size()));
			for (std::uint32_t index : batch.visibleStableIndices)
			{
				h = GL_FRAME::packetDigestMix(h, index);
			}
			h = GL_FRAME::packetDigestMix(h, static_cast<std::uint64_t>(batch.visibleMatrices.size()));
			for (const glm::mat4& matrix : batch.visibleMatrices)
			{
				h = GL_FRAME::packetHashMat4(h, matrix);
			}
			h = GL_FRAME::packetDigestMix(h, batch.tested);
			h = GL_FRAME::packetDigestMix(h, batch.culled);
			h = GL_FRAME::packetHashString(h, batch.error);
		}
		const PreparedView::Stats& stats = view.stats;
		h = GL_FRAME::packetDigestMix(h, stats.tested);
		h = GL_FRAME::packetDigestMix(h, stats.rejected);
		h = GL_FRAME::packetDigestMix(h, stats.unbounded);
		h = GL_FRAME::packetDigestMix(h, stats.notProjected);
		h = GL_FRAME::packetDigestMix(h, stats.opaque);
		h = GL_FRAME::packetDigestMix(h, stats.transparent);
		h = GL_FRAME::packetDigestMix(h, stats.shadowCandidates);
		h = GL_FRAME::packetDigestMix(h, stats.extras);
		h = GL_FRAME::packetDigestMix(h, stats.extraRejected);
		h = GL_FRAME::packetDigestMix(h, stats.instanceProxies);
		h = GL_FRAME::packetDigestMix(h, stats.testedInstances);
		h = GL_FRAME::packetDigestMix(h, stats.culledInstances);
		h = GL_FRAME::packetDigestMix(h, stats.visibleInstances);
		return h;
	}

	std::uint64_t preparedFrameDigest(const PreparedFrame& frame)
	{
		// Order-sensitive over the view list: frame identity, view count, then
		// each view's (viewId, digest) in preparation order.
		std::uint64_t h = 1469598103934665603ull;
		h = GL_FRAME::packetDigestMix(h, frame.frameId);
		h = GL_FRAME::packetDigestMix(h, frame.sceneEpoch);
		h = GL_FRAME::packetDigestMix(h, static_cast<std::uint64_t>(frame.views.size()));
		for (const PreparedView& view : frame.views)
		{
			h = GL_FRAME::packetDigestMix(h, view.viewId);
			h = GL_FRAME::packetDigestMix(h, view.digest);
		}
		return h;
	}

	ViewPreparationResult prepareView(
		const RenderScene& scene,
		const GL_FRAME::FramePacket& packet,
		GL_FRAME::Id viewId)
	{
		ViewPreparationResult result;
		const GL_FRAME::ViewData* viewData = nullptr;
		if (viewId != 0)
		{
			for (const GL_FRAME::ViewData& candidate : packet.views)
			{
				if (candidate.camera.viewId == viewId)
				{
					viewData = &candidate;
					break;
				}
			}
		}
		if (!viewData)
		{
			result.reason = "view-not-found";
			result.detail = "viewId " + std::to_string(viewId);
			return result;
		}
		if (!isUsableCamera(viewData->camera))
		{
			result.reason = "invalid-camera";
			result.detail = "viewId " + std::to_string(viewId);
			return result;
		}

		PreparedView& view = result.view;
		view.viewId = viewData->camera.viewId;
		view.frameId = packetFrameId(packet);
		view.sceneEpoch = packetSceneEpoch(packet);

		const glm::mat4 viewProjection = viewData->camera.projection * viewData->camera.view;
		const GLframework::Frustum frustum = GLframework::Frustum::fromViewProjection(viewProjection);
		const GL_FRAME::FrameBlocks* blocks = packet.blocks.get();

		std::vector<TransparentEntry> transparentEntries;
		transparentEntries.reserve(scene.list().size());

		for (const GL_FRAME::RenderProxy& proxy : scene.list())
		{
			if (proxy.instancingBatchKey != 0)
			{
				// Instanced proxy: never frustum-culled at proxy level (the
				// per-instance sphere test happens in prepareInstances); it is
				// counted as unbounded. The batch is built when the proxy is
				// drawn by the camera or casts shadows.
				++view.stats.unbounded;
				if (!proxy.projection)
				{
					++view.stats.notProjected;
				}
				if (!proxy.blend && proxy.castShadow)
				{
					view.shadowCandidateIds.push_back(proxy.key.stableId);
				}
				if (proxy.projection)
				{
					if (!proxy.blend)
					{
						view.opaqueIds.push_back(proxy.key.stableId);
					}
					else
					{
						transparentEntries.push_back(TransparentEntry{
							cameraSpaceZ(viewData->camera.view, proxy.world), proxy.key.stableId });
					}
				}
				if (proxy.projection || proxy.castShadow)
				{
					const std::string sourceName = instanceSourceName(proxy.instancingBatchKey);
					const GL_FRAME::FrozenInstanceSource* instanceSource = nullptr;
					if (blocks != nullptr)
					{
						for (const GL_FRAME::FrozenInstanceSource& candidate : blocks->instances)
						{
							if (candidate.name == sourceName)
							{
								instanceSource = &candidate;
								break;
							}
						}
					}
					if (instanceSource == nullptr)
					{
						result.reason = "instance-source-missing";
						result.detail = std::to_string(proxy.instancingBatchKey);
						return result;
					}
					InstanceBatchSource source;
					source.values = instanceSource->values;
					source.timeSeconds = static_cast<float>(blocks->worldTimeSeconds);
					source.castShadow = proxy.castShadow;
					source.hasCamera = proxy.projection;
					source.viewProjection = viewProjection;
					PreparedInstanceBatch batch = prepareInstances(source);
					if (!batch.ok())
					{
						result.reason = "instance-source-malformed";
						result.detail = sourceName + ": " + batch.error;
						return result;
					}
					batch.proxyStableId = static_cast<std::uint32_t>(proxy.key.stableId);
					batch.batchKey = proxy.instancingBatchKey;
					view.stats.instanceProxies++;
					view.stats.testedInstances += batch.tested;
					view.stats.culledInstances += batch.culled;
					view.stats.visibleInstances += static_cast<std::uint64_t>(batch.visibleMatrices.size());
					view.instanceBatches.push_back(std::move(batch));
				}
				continue;
			}

			// Non-instanced proxy. projection == false removes it from the
			// colour-view lists (and from the frustum test, which only means
			// something for projected geometry); an opaque shadow caster still
			// stays a shadow candidate.
			if (!proxy.projection)
			{
				++view.stats.notProjected;
				if (!proxy.blend && proxy.castShadow)
				{
					view.shadowCandidateIds.push_back(proxy.key.stableId);
				}
				continue;
			}

			bool visible = true;
			if (proxy.boundsValid)
			{
				++view.stats.tested;
				if (!frustum.intersectsAabb(proxy.boundsMin, proxy.boundsMax))
				{
					++view.stats.rejected;
					visible = false;
				}
			}
			else
			{
				// No bounds: kept conservatively, never wrongly culled.
				++view.stats.unbounded;
			}

			// Shadow candidates are independent of camera visibility: an
			// offscreen opaque caster is still kept for the shadow views.
			// Transparent proxies are never shadow candidates.
			if (!proxy.blend && proxy.castShadow)
			{
				view.shadowCandidateIds.push_back(proxy.key.stableId);
			}
			if (!visible)
			{
				continue;
			}
			if (!proxy.blend)
			{
				view.opaqueIds.push_back(proxy.key.stableId);
			}
			else
			{
				transparentEntries.push_back(TransparentEntry{
					cameraSpaceZ(viewData->camera.view, proxy.world), proxy.key.stableId });
			}
		}

		// Frame-local VFX extras: accepted by non-empty name only, in packet
		// order. They have no proxy bounds (counted unbounded) and are never
		// shadow candidates.
		if (blocks != nullptr)
		{
			for (std::size_t index = 0; index < blocks->opaqueExtraProxies.size(); ++index)
			{
				if (blocks->opaqueExtraProxies[index].empty())
				{
					++view.stats.extraRejected;
					continue;
				}
				view.extraOpaqueIndices.push_back(static_cast<std::uint32_t>(index));
				++view.stats.unbounded;
				++view.stats.extras;
			}
		}

		// Back-to-front transparent order, exactly like RenderQueue: decorate
		// with camera-space z in traversal order, then std::sort on z only.
		std::sort(transparentEntries.begin(), transparentEntries.end(),
			[](const TransparentEntry& a, const TransparentEntry& b)
			{
				return a.cameraSpaceZ < b.cameraSpaceZ;
			});
		view.transparentIds.reserve(transparentEntries.size());
		for (const TransparentEntry& entry : transparentEntries)
		{
			view.transparentIds.push_back(entry.stableId);
		}

		view.stats.opaque = static_cast<std::uint32_t>(view.opaqueIds.size());
		view.stats.transparent = static_cast<std::uint32_t>(view.transparentIds.size());
		view.stats.shadowCandidates = static_cast<std::uint32_t>(view.shadowCandidateIds.size());
		view.stats.extras = static_cast<std::uint32_t>(view.extraOpaqueIndices.size());
		view.stats.instanceProxies = static_cast<std::uint32_t>(view.instanceBatches.size());
		view.digest = preparedViewDigest(view);
		result.ok = true;
		return result;
	}

	PreparedFrameResult prepareFrame(
		const RenderScene& scene,
		const GL_FRAME::FramePacket& packet)
	{
		std::vector<GL_FRAME::Id> order;
		order.reserve(packet.views.size());
		for (const GL_FRAME::ViewData& view : packet.views)
		{
			order.push_back(view.camera.viewId);
		}
		return prepareFrameInOrder(scene, packet, order);
	}

	PreparedFrameResult prepareFrameInOrder(
		const RenderScene& scene,
		const GL_FRAME::FramePacket& packet,
		const std::vector<GL_FRAME::Id>& order)
	{
		PreparedFrameResult result;
		result.frame.frameId = packetFrameId(packet);
		result.frame.sceneEpoch = packetSceneEpoch(packet);
		result.frame.views.reserve(order.size());
		for (GL_FRAME::Id viewId : order)
		{
			ViewPreparationResult viewResult = prepareView(scene, packet, viewId);
			if (!viewResult.ok)
			{
				result.reason = viewResult.reason;
				result.detail = viewResult.detail;
				return result;
			}
			result.frame.views.push_back(std::move(viewResult.view));
		}
		result.frame.digest = preparedFrameDigest(result.frame);
		result.ok = true;
		return result;
	}
}
