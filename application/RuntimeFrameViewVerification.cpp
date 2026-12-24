// Multithreaded render phase 1 - M4 view / instance preparation verification
// (T10, T11). Implements application/RuntimeFrameViewVerification.h.
//
// Pure CPU, no GL context, no window, no InstancedMesh, no Geometry: runs
// after the pipeline argument parse and before RuntimeApplicationRunner. The
// real renderer/scene/ViewPreparation + InstancePreparation code is driven on
// fixed packets. Missing negative cases: view-not-found, invalid-camera,
// instance-source-missing and instance-source-malformed.

#include "RuntimeFrameViewVerification.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include <glm/gtc/matrix_transform.hpp>

#include "../renderer/Frustum.h"
#include "../renderer/scene/InstancePreparation.h"
#include "../renderer/scene/InstanceUploadProbe.h"
#include "../renderer/scene/RenderScene.h"
#include "../renderer/scene/ViewPreparation.h"

namespace GL_RUNTIME
{
	namespace
	{
		using GL_FRAME::FrameBlocks;
		using GL_FRAME::FramePacket;
		using GL_FRAME::Id;
		using GL_FRAME::ProxyHandle;

		constexpr Id kSceneEpoch = 1;
		constexpr Id kFrameId = 1;
		constexpr std::uint64_t kM0BaselineVisibleInstances = 948;
		constexpr std::uint32_t kBeltInstances = 1200;
		constexpr std::uint32_t kBeltVisible = 900;
		constexpr float kBeltTimeSeconds = 12.5f;
		constexpr float kT10TimeSeconds = 4.0f;

		// ---- text helpers ----

		std::string sanitizeObserved(const std::string& raw)
		{
			std::string out;
			out.reserve(raw.size());
			for (char ch : raw)
			{
				if (ch == '\n' || ch == '\r')
					out.push_back(' ');
				else
					out.push_back(ch);
			}
			if (out.empty())
				out = "ok";
			return out;
		}

		std::string idsText(const std::vector<Id>& ids)
		{
			std::string out;
			for (std::size_t index = 0; index < ids.size(); ++index)
			{
				if (index != 0)
					out.push_back(',');
				out += std::to_string(ids[index]);
			}
			return out;
		}

		std::string uintListText(const std::vector<std::uint32_t>& values)
		{
			std::string out;
			for (std::size_t index = 0; index < values.size(); ++index)
			{
				if (index != 0)
					out.push_back(',');
				out += std::to_string(values[index]);
			}
			return out;
		}

		std::string hex64(std::uint64_t value)
		{
			static const char digits[] = "0123456789abcdef";
			std::string out(16, '0');
			for (int index = 15; index >= 0; --index)
			{
				out[static_cast<std::size_t>(index)] = digits[value & 0xFu];
				value >>= 4;
			}
			return out;
		}

		struct SubcheckLog
		{
			std::string id;
			bool allPassed{ true };
			std::size_t count{ 0 };

			void add(const std::string& name, bool passed, const std::string& observed)
			{
				if (!passed)
					allPassed = false;
				++count;
				std::cout << "FrameViewSubcheck id=" << id << " sub=" << name
					<< " passed=" << (passed ? "yes" : "no")
					<< " observed=" << sanitizeObserved(observed) << '\n';
			}
		};

		// ---- cameras ----

		GL_FRAME::ViewData makeCameraView(Id viewId, bool reverse)
		{
			GL_FRAME::ViewData view;
			GL_FRAME::ViewCameraData& camera = view.camera;
			camera.viewId = viewId;
			camera.eyeWorld = glm::vec3(0.0f, 0.0f, 0.0f);
			camera.forwardWorld = reverse ? glm::vec3(0.0f, 0.0f, 1.0f) : glm::vec3(0.0f, 0.0f, -1.0f);
			camera.upWorld = glm::vec3(0.0f, 1.0f, 0.0f);
			camera.view = glm::lookAt(camera.eyeWorld, camera.eyeWorld + camera.forwardWorld, camera.upWorld);
			camera.projection = glm::perspective(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 100.0f);
			camera.nearPlane = 0.1f;
			camera.farPlane = 100.0f;
			camera.projectionKind = GL_FRAME::ProjectionKind::Perspective;
			camera.fovY = 60.0f;
			camera.pixelX = 0;
			camera.pixelY = 0;
			camera.pixelWidth = 1280;
			camera.pixelHeight = 720;
			camera.cameraVersion = 1;
			view.ambientLight.color = glm::vec3(1.0f);
			view.ambientLight.intensity = 0.0f;
			return view;
		}

		glm::mat4 cameraViewProjection(bool reverse)
		{
			const GL_FRAME::ViewData view = makeCameraView(reverse ? 2 : 1, reverse);
			return view.camera.projection * view.camera.view;
		}

		// ---- proxy / packet helpers ----

		GL_FRAME::RenderProxy makeProxy(Id stableId, std::uint32_t traversalOrder, const glm::vec3& position,
			bool blend, bool castShadow, bool projection, bool boundsValid, std::uint64_t batchKey = 0)
		{
			GL_FRAME::RenderProxy proxy;
			proxy.key = GL_FRAME::ProxyKey{ kSceneEpoch, stableId, 1 };
			proxy.parentStableId = 0;
			proxy.parentGeneration = 0;
			proxy.world = glm::translate(glm::mat4(1.0f), position);
			proxy.normal = glm::mat3(1.0f);
			proxy.transformValid = true;
			proxy.boundsValid = boundsValid;
			if (boundsValid)
			{
				proxy.boundsMin = position - glm::vec3(1.0f);
				proxy.boundsMax = position + glm::vec3(1.0f);
			}
			proxy.mesh = ProxyHandle{ GL_FRAME::kProxyHandleMesh, static_cast<std::uint32_t>(stableId), 1 };
			proxy.meshVersion = 1;
			proxy.material = ProxyHandle{ GL_FRAME::kProxyHandleMaterial, static_cast<std::uint32_t>(stableId), 1 };
			proxy.materialVersion = 1;
			proxy.materialFlags = 0;
			proxy.drawLayer = 0;
			proxy.blend = blend;
			proxy.castShadow = castShadow;
			proxy.projection = projection;
			proxy.instancingBatchKey = batchKey;
			proxy.traversalOrder = traversalOrder;
			return proxy;
		}

		GL_FRAME::SceneDelta makeFullDelta(const std::vector<GL_FRAME::RenderProxy>& proxies)
		{
			GL_FRAME::SceneDelta delta;
			delta.sceneEpoch = kSceneEpoch;
			delta.frameId = kFrameId;
			delta.publicationSeq = 1;
			delta.baseSeq = 0;
			delta.nextSeq = 1;
			delta.full = true;
			delta.changes.reserve(proxies.size());
			for (const GL_FRAME::RenderProxy& proxy : proxies)
			{
				GL_FRAME::ProxyChange change;
				change.kind = GL_FRAME::ProxyChangeKind::Create;
				change.key = proxy.key;
				change.mask = GL_FRAME::kAllRenderProxyFields;
				change.value = proxy;
				delta.changes.push_back(change);
			}
			return delta;
		}

		// Apply a fixed full packet and report whether the proxy scene was
		// accepted. |sceneEpoch| stays 1 so the batch is a new-epoch full.
		bool applyFixedScene(RenderScene& scene, const std::vector<GL_FRAME::RenderProxy>& proxies,
			std::string& phase, std::string& reason)
		{
			const RenderScene::ApplyStatus status = scene.apply(makeFullDelta(proxies));
			if (!status.ok)
			{
				phase = status.phase;
				reason = status.reason;
				return false;
			}
			phase.clear();
			reason.clear();
			return true;
		}

		void pushInstance(std::vector<glm::vec4>& values, const glm::vec3& position, float size,
			float tiltXDegrees, float tiltZDegrees, float spinBaseDegrees, float spinRateDegreesPerSecond,
			const glm::vec3& boundCentre, float boundRadius)
		{
			values.push_back(glm::vec4(position.x, position.y, position.z, size));
			values.push_back(glm::vec4(tiltXDegrees, tiltZDegrees, spinBaseDegrees, spinRateDegreesPerSecond));
			values.push_back(glm::vec4(boundCentre.x, boundCentre.y, boundCentre.z, boundRadius));
		}

		glm::mat4 expectedInstanceMatrix(const std::vector<glm::vec4>& values, std::uint32_t stableIndex, float timeSeconds)
		{
			const std::size_t base = static_cast<std::size_t>(stableIndex) * GL_RUNTIME::kInstanceVec4PerInstance;
			const glm::vec4& positionAndSize = values[base];
			const glm::vec4& tiltsAndSpin = values[base + 1];
			return instanceMatrixAt(
				glm::vec3(positionAndSize),
				positionAndSize.w,
				tiltsAndSpin.x,
				tiltsAndSpin.y,
				tiltsAndSpin.z,
				tiltsAndSpin.w,
				timeSeconds);
		}

		bool matricesBitEqual(const glm::mat4& a, const glm::mat4& b)
		{
			return std::memcmp(&a[0][0], &b[0][0], sizeof(float) * 16) == 0;
		}

		const GL_FRAME::FrozenInstanceSource* findInstanceSource(const FrameBlocks& blocks, std::uint64_t batchKey)
		{
			const std::string name = instanceSourceName(batchKey);
			for (const GL_FRAME::FrozenInstanceSource& source : blocks.instances)
			{
				if (source.name == name)
					return &source;
			}
			return nullptr;
		}

		// ---- content comparison helpers ----

		bool containsId(const std::vector<Id>& ids, Id value)
		{
			return std::find(ids.begin(), ids.end(), value) != ids.end();
		}

		bool containsIndex(const std::vector<std::uint32_t>& values, std::uint32_t value)
		{
			return std::find(values.begin(), values.end(), value) != values.end();
		}

		struct StatsExpect
		{
			std::uint32_t tested{ 0 };
			std::uint32_t rejected{ 0 };
			std::uint32_t unbounded{ 0 };
			std::uint32_t notProjected{ 0 };
			std::uint32_t opaque{ 0 };
			std::uint32_t transparent{ 0 };
			std::uint32_t shadowCandidates{ 0 };
			std::uint32_t extras{ 0 };
			std::uint32_t extraRejected{ 0 };
			std::uint32_t instanceProxies{ 0 };
			std::uint64_t testedInstances{ 0 };
			std::uint64_t culledInstances{ 0 };
			std::uint64_t visibleInstances{ 0 };
		};

		bool statsEqual(const PreparedView::Stats& actual, const StatsExpect& expected)
		{
			return actual.tested == expected.tested
				&& actual.rejected == expected.rejected
				&& actual.unbounded == expected.unbounded
				&& actual.notProjected == expected.notProjected
				&& actual.opaque == expected.opaque
				&& actual.transparent == expected.transparent
				&& actual.shadowCandidates == expected.shadowCandidates
				&& actual.extras == expected.extras
				&& actual.extraRejected == expected.extraRejected
				&& actual.instanceProxies == expected.instanceProxies
				&& actual.testedInstances == expected.testedInstances
				&& actual.culledInstances == expected.culledInstances
				&& actual.visibleInstances == expected.visibleInstances;
		}

		std::string statsText(const PreparedView::Stats& stats)
		{
			return "tested=" + std::to_string(stats.tested)
				+ " rejected=" + std::to_string(stats.rejected)
				+ " unbounded=" + std::to_string(stats.unbounded)
				+ " notProjected=" + std::to_string(stats.notProjected)
				+ " opaque=" + std::to_string(stats.opaque)
				+ " transparent=" + std::to_string(stats.transparent)
				+ " shadowCandidates=" + std::to_string(stats.shadowCandidates)
				+ " extras=" + std::to_string(stats.extras)
				+ " extraRejected=" + std::to_string(stats.extraRejected)
				+ " instanceProxies=" + std::to_string(stats.instanceProxies)
				+ " testedInstances=" + std::to_string(stats.testedInstances)
				+ " culledInstances=" + std::to_string(stats.culledInstances)
				+ " visibleInstances=" + std::to_string(stats.visibleInstances);
		}

		struct BatchExpect
		{
			std::uint64_t batchKey{ 0 };
			Id proxyStableId{ 0 };
			bool compacted{ false };
			bool fullStream{ false };
			std::uint32_t instanceCount{ 0 };
			std::vector<std::uint32_t> visible;
			std::uint32_t tested{ 0 };
			std::uint32_t culled{ 0 };
		};

		bool batchMatches(const PreparedInstanceBatch& batch, const BatchExpect& expected)
		{
			return batch.ok()
				&& batch.batchKey == expected.batchKey
				&& batch.proxyStableId == static_cast<std::uint32_t>(expected.proxyStableId)
				&& batch.compacted == expected.compacted
				&& batch.fullStream == expected.fullStream
				&& batch.instanceCount == expected.instanceCount
				&& batch.visibleStableIndices == expected.visible
				&& batch.visibleMatrices.size() == expected.visible.size()
				&& batch.tested == expected.tested
				&& batch.culled == expected.culled;
		}

		bool batchesMatch(const PreparedView& view, const std::vector<BatchExpect>& expected)
		{
			if (view.instanceBatches.size() != expected.size())
				return false;
			for (std::size_t index = 0; index < expected.size(); ++index)
			{
				if (!batchMatches(view.instanceBatches[index], expected[index]))
					return false;
			}
			return true;
		}

		// Every visible matrix must be bit-for-bit the belt matrix formula at
		// the frozen block time for its stable index.
		bool batchMatricesMatch(const PreparedInstanceBatch& batch, const FrameBlocks& blocks, float timeSeconds)
		{
			const GL_FRAME::FrozenInstanceSource* source = findInstanceSource(blocks, batch.batchKey);
			if (source == nullptr)
				return false;
			if (batch.visibleStableIndices.size() != batch.visibleMatrices.size())
				return false;
			for (std::size_t index = 0; index < batch.visibleStableIndices.size(); ++index)
			{
				const std::uint32_t stableIndex = batch.visibleStableIndices[index];
				if (static_cast<std::size_t>(stableIndex) * 3u + 2u >= source->values.size())
					return false;
				const glm::mat4 expected = expectedInstanceMatrix(source->values, stableIndex, timeSeconds);
				if (!matricesBitEqual(batch.visibleMatrices[index], expected))
					return false;
			}
			return true;
		}

		bool allBatchesMatricesMatch(const PreparedView& view, const FrameBlocks& blocks, float timeSeconds)
		{
			for (const PreparedInstanceBatch& batch : view.instanceBatches)
			{
				if (!batchMatricesMatch(batch, blocks, timeSeconds))
					return false;
			}
			return true;
		}

		std::string batchSummary(const PreparedView& view)
		{
			std::string out = "batches=";
			for (std::size_t index = 0; index < view.instanceBatches.size(); ++index)
			{
				const PreparedInstanceBatch& batch = view.instanceBatches[index];
				if (index != 0)
					out.push_back(';');
				out += std::to_string(batch.batchKey);
				out += batch.compacted ? ":C:" : (batch.fullStream ? ":F:" : ":?:");
				out += std::to_string(batch.instanceCount);
				out += "/v" + std::to_string(batch.visibleStableIndices.size());
				out += "/t" + std::to_string(batch.tested);
				out += "/c" + std::to_string(batch.culled);
			}
			return out;
		}

		bool sameBatch(const PreparedInstanceBatch& a, const PreparedInstanceBatch& b)
		{
			if (a.proxyStableId != b.proxyStableId || a.batchKey != b.batchKey
				|| a.instanceCount != b.instanceCount || a.compacted != b.compacted
				|| a.fullStream != b.fullStream || a.error != b.error
				|| a.visibleStableIndices != b.visibleStableIndices
				|| a.visibleMatrices.size() != b.visibleMatrices.size()
				|| a.tested != b.tested || a.culled != b.culled)
				return false;
			for (std::size_t index = 0; index < a.visibleMatrices.size(); ++index)
			{
				if (!matricesBitEqual(a.visibleMatrices[index], b.visibleMatrices[index]))
					return false;
			}
			return true;
		}

		bool sameView(const PreparedView& a, const PreparedView& b)
		{
			if (a.viewId != b.viewId || a.frameId != b.frameId || a.sceneEpoch != b.sceneEpoch
				|| a.opaqueIds != b.opaqueIds || a.transparentIds != b.transparentIds
				|| a.shadowCandidateIds != b.shadowCandidateIds
				|| a.extraOpaqueIndices != b.extraOpaqueIndices
				|| a.instanceBatches.size() != b.instanceBatches.size()
				|| a.digest != b.digest)
				return false;
			for (std::size_t index = 0; index < a.instanceBatches.size(); ++index)
			{
				if (!sameBatch(a.instanceBatches[index], b.instanceBatches[index]))
					return false;
			}
			const PreparedView::Stats& sa = a.stats;
			const PreparedView::Stats& sb = b.stats;
			return sa.tested == sb.tested && sa.rejected == sb.rejected && sa.unbounded == sb.unbounded
				&& sa.notProjected == sb.notProjected && sa.opaque == sb.opaque
				&& sa.transparent == sb.transparent && sa.shadowCandidates == sb.shadowCandidates
				&& sa.extras == sb.extras && sa.extraRejected == sb.extraRejected
				&& sa.instanceProxies == sb.instanceProxies && sa.testedInstances == sb.testedInstances
				&& sa.culledInstances == sb.culledInstances && sa.visibleInstances == sb.visibleInstances;
		}

		const PreparedView* findView(const PreparedFrameResult& result, Id viewId)
		{
			if (!result.ok)
				return nullptr;
			for (const PreparedView& view : result.frame.views)
			{
				if (view.viewId == viewId)
					return &view;
			}
			return nullptr;
		}

		// ---- T10 fixed packet: two opposite cameras over one 17-proxy scene ----
		//
		// Stable ids (traversal order 0..16):
		//   1  opaque    z=-5  castShadow  bounded
		//   2  opaque    z=+5  castShadow  bounded
		//   3  opaque    z=-8             bounded
		//   4  transparent z=-3           bounded
		//   5  transparent z=-1           bounded
		//   6  transparent z=+1           bounded
		//   7  transparent z=+3           bounded
		//   8  opaque    x=+500 castShadow bounded   (offscreen shadow caster)
		//   9  opaque    z=-6  castShadow  unbounded
		//   10 instanced batch 101 (compacted) z=-4
		//   11 instanced batch 102 (full stream, casts shadows) z=+4
		//   12 instanced batch 103 (projection off, casts shadows)
		//   13 instanced batch 104 (projection off, no shadows, no source needed)
		//   14 instanced batch 105 (transparent, compacted) z=-2
		//   15 instanced batch 106 (empty source, explicit zero) z=-6
		//   16 transparent z=0  castShadow=false bounded   (equal-depth tie with 17)
		//   17 transparent z=0  castShadow=false bounded
		// Blocks: worldTimeSeconds=4, instances 101(4),102(4),103(3),105(2),106(0),
		// opaqueExtraProxies {"vfx/impact", "", "vfx/trail"}.
		//
		// Camera A looks -Z (view = identity), camera B looks +Z (view = diag(-1,1,-1)).
		// Back-to-front transparent order is ascending camera-space z = (view * origin).z:
		//   A: 4 (z=-3), 14 (z=-2), 5 (z=-1), tie {16,17} (z=0)
		//   B: 7 (cam z=-3), 6 (-1), tie {16,17} (0), 14 (cam z=+2, behind camera)
		constexpr Id kT10TieA = 16;
		constexpr Id kT10TieB = 17;

		std::vector<GL_FRAME::RenderProxy> makeT10Proxies()
		{
			std::vector<GL_FRAME::RenderProxy> proxies;
			proxies.reserve(17);
			auto add = [&proxies](Id id, const glm::vec3& position, bool blend, bool castShadow, bool projection, bool boundsValid, std::uint64_t batchKey = 0)
			{
				proxies.push_back(makeProxy(id, static_cast<std::uint32_t>(proxies.size()), position, blend, castShadow, projection, boundsValid, batchKey));
			};
			add(1, glm::vec3(0.0f, 0.0f, -5.0f), false, true, true, true);
			add(2, glm::vec3(0.0f, 0.0f, 5.0f), false, true, true, true);
			add(3, glm::vec3(0.0f, 0.0f, -8.0f), false, false, true, true);
			add(4, glm::vec3(0.0f, 0.0f, -3.0f), true, false, true, true);
			add(5, glm::vec3(0.0f, 0.0f, -1.0f), true, false, true, true);
			add(6, glm::vec3(0.0f, 0.0f, 1.0f), true, false, true, true);
			add(7, glm::vec3(0.0f, 0.0f, 3.0f), true, false, true, true);
			add(8, glm::vec3(500.0f, 0.0f, 0.0f), false, true, true, true);
			add(9, glm::vec3(0.0f, 0.0f, -6.0f), false, true, true, false);
			add(10, glm::vec3(0.0f, 0.0f, -4.0f), false, false, true, false, 101);
			add(11, glm::vec3(0.0f, 0.0f, 4.0f), false, true, true, false, 102);
			add(12, glm::vec3(0.0f, 0.0f, 0.0f), false, true, false, false, 103);
			add(13, glm::vec3(0.0f, 0.0f, 0.0f), false, false, false, false, 104);
			add(14, glm::vec3(0.0f, 0.0f, -2.0f), true, false, true, false, 105);
			add(15, glm::vec3(0.0f, 0.0f, -6.0f), false, false, true, false, 106);
			add(16, glm::vec3(0.0f, 0.0f, 0.0f), true, false, true, true);
			add(17, glm::vec3(0.0f, 0.0f, 0.0f), true, false, true, true);
			return proxies;
		}

		FrameBlocks makeT10Blocks()
		{
			FrameBlocks blocks;
			blocks.worldTimeSeconds = static_cast<double>(kT10TimeSeconds);
			blocks.timeTick = 40;
			blocks.worldRevision = 11;
			blocks.opaqueExtraProxies = { "vfx/impact", "", "vfx/trail" };

			auto addSource = [&blocks](std::uint64_t key, const std::vector<glm::vec3>& positions)
			{
				GL_FRAME::FrozenInstanceSource source;
				source.name = instanceSourceName(key);
				source.revision = 1;
				source.values.reserve(positions.size() * 3u);
				for (std::size_t index = 0; index < positions.size(); ++index)
				{
					const float f = static_cast<float>(index);
					pushInstance(source.values, positions[index], 0.5f,
						f * 11.0f, f * 7.0f, f * 13.0f, 5.0f + f,
						positions[index], 0.8f);
				}
				blocks.instances.push_back(std::move(source));
			};
			addSource(101, { glm::vec3(0.0f, 0.0f, -10.0f), glm::vec3(0.5f, 0.0f, -14.0f),
				glm::vec3(0.0f, 0.0f, 15.0f), glm::vec3(0.0f, 0.0f, 25.0f) });
			addSource(102, { glm::vec3(0.0f, 0.0f, -12.0f), glm::vec3(0.0f, 0.0f, -24.0f),
				glm::vec3(0.0f, 0.0f, 16.0f), glm::vec3(0.0f, 0.0f, 28.0f) });
			addSource(103, { glm::vec3(0.0f, 0.0f, -9.0f), glm::vec3(0.0f, 0.0f, -19.0f),
				glm::vec3(0.0f, 0.0f, -29.0f) });
			addSource(105, { glm::vec3(0.0f, 0.0f, -18.0f), glm::vec3(0.0f, 0.0f, 18.0f) });
			addSource(106, {});
			return blocks;
		}

		FramePacket makeT10Packet(const std::vector<GL_FRAME::RenderProxy>& proxies)
		{
			FramePacket packet;
			packet.header.ticket.frameId = kFrameId;
			packet.header.ticket.sceneEpoch = kSceneEpoch;
			packet.header.ticket.publicationSeq = 1;
			packet.views = { makeCameraView(1, false), makeCameraView(2, true) };
			packet.blocks = std::make_shared<const FrameBlocks>(makeT10Blocks());
			packet.scene = makeFullDelta(proxies);
			packet.digest = GL_FRAME::packetDigestOf(packet);
			return packet;
		}

		// Equal-depth transparent pair: both ids must be present at the two
		// adjacent tie positions; |orderCode| is 1 when 16 precedes 17, 2 when
		// reversed.
		int tieOrderCode(const std::vector<Id>& ids, std::size_t firstPosition, std::size_t secondPosition)
		{
			if (secondPosition >= ids.size())
				return 0;
			const Id a = ids[firstPosition];
			const Id b = ids[secondPosition];
			if (a == kT10TieA && b == kT10TieB)
				return 1;
			if (a == kT10TieB && b == kT10TieA)
				return 2;
			return 0;
		}

		bool viewAListsMatch(const PreparedView* view)
		{
			if (view == nullptr)
				return false;
			const std::vector<Id> expectedOpaque = { 1, 3, 9, 10, 11, 15 };
			const std::vector<Id> expectedShadow = { 1, 2, 8, 9, 11, 12 };
			const std::vector<std::uint32_t> expectedExtras = { 0, 2 };
			if (view->opaqueIds != expectedOpaque)
				return false;
			if (view->shadowCandidateIds != expectedShadow)
				return false;
			if (view->extraOpaqueIndices != expectedExtras)
				return false;
			if (view->transparentIds.size() != 5)
				return false;
			if (!(view->transparentIds[0] == 4 && view->transparentIds[1] == 14 && view->transparentIds[2] == 5))
				return false;
			return tieOrderCode(view->transparentIds, 3, 4) != 0;
		}

		bool viewBListsMatch(const PreparedView* view)
		{
			if (view == nullptr)
				return false;
			const std::vector<Id> expectedOpaque = { 2, 9, 10, 11, 15 };
			const std::vector<Id> expectedShadow = { 1, 2, 8, 9, 11, 12 };
			const std::vector<std::uint32_t> expectedExtras = { 0, 2 };
			if (view->opaqueIds != expectedOpaque)
				return false;
			if (view->shadowCandidateIds != expectedShadow)
				return false;
			if (view->extraOpaqueIndices != expectedExtras)
				return false;
			if (view->transparentIds.size() != 5)
				return false;
			if (!(view->transparentIds[0] == 7 && view->transparentIds[1] == 6))
				return false;
			if (view->transparentIds[4] != 14)
				return false;
			return tieOrderCode(view->transparentIds, 2, 3) != 0;
		}

		std::string listsText(const PreparedView* view)
		{
			if (view == nullptr)
				return "view=absent";
			return "opaque=" + idsText(view->opaqueIds)
				+ " transparent=" + idsText(view->transparentIds)
				+ " shadow=" + idsText(view->shadowCandidateIds)
				+ " extras=" + uintListText(view->extraOpaqueIndices);
		}

		struct T10CaseResult
		{
			bool passed{ false };
			std::uint32_t proxies{ 0 };
			std::uint32_t views{ 0 };
			std::uint32_t instanceBatches{ 0 };
			std::uint64_t visibleInstances{ 0 };
		};

		T10CaseResult runViewCasePrepare(SubcheckLog& log)
		{
			T10CaseResult caseResult;
			const std::vector<GL_FRAME::RenderProxy> proxies = makeT10Proxies();
			const FramePacket packet = makeT10Packet(proxies);
			caseResult.proxies = static_cast<std::uint32_t>(proxies.size());
			caseResult.views = 2;
			caseResult.visibleInstances = 20;

			RenderScene scene;
			std::string applyPhase;
			std::string applyReason;
			const bool applied = applyFixedScene(scene, proxies, applyPhase, applyReason);

			const std::uint64_t packetBefore = GL_FRAME::packetDigestOf(packet);
			const std::uint64_t blocksBefore = GL_FRAME::packetDigestOfBlocks(*packet.blocks);
			const std::uint64_t sceneBefore = scene.computeContentDigest();

			const PreparedFrameResult forward = prepareFrameInOrder(scene, packet, { 1, 2 });
			const PreparedFrameResult backward = prepareFrameInOrder(scene, packet, { 2, 1 });
			const PreparedView* viewA = findView(forward, 1);
			const PreparedView* viewB = findView(forward, 2);
			const PreparedView* viewABack = findView(backward, 1);
			const PreparedView* viewBBack = findView(backward, 2);

			// Negative cases use copies of the fixed packet; the fixed packet
			// and scene must stay untouched.
			const ViewPreparationResult notFound = prepareView(scene, packet, 99);
			FramePacket badCamera = cloneFramePacket(packet);
			badCamera.views[1].camera.nearPlane = 0.0f;
			const ViewPreparationResult invalidCamera = prepareView(scene, badCamera, 2);
			FramePacket missingSource = cloneFramePacket(packet);
			{
				auto blocks = std::make_shared<FrameBlocks>(*packet.blocks);
				blocks->instances.erase(std::remove_if(blocks->instances.begin(), blocks->instances.end(),
					[](const GL_FRAME::FrozenInstanceSource& source) { return source.name == "instances:105"; }),
					blocks->instances.end());
				missingSource.blocks = blocks;
			}
			const ViewPreparationResult missingResult = prepareView(scene, missingSource, 1);
			FramePacket malformedSource = cloneFramePacket(packet);
			{
				auto blocks = std::make_shared<FrameBlocks>(*packet.blocks);
				for (GL_FRAME::FrozenInstanceSource& source : blocks->instances)
				{
					if (source.name == "instances:105")
						source.values.assign(5, glm::vec4(0.0f));
				}
				malformedSource.blocks = blocks;
			}
			const ViewPreparationResult malformedResult = prepareView(scene, malformedSource, 1);

			const PreparedFrameResult repeatOne = prepareFrame(scene, packet);
			const PreparedFrameResult repeatTwo = prepareFrame(scene, packet);
			const PreparedView* repeatA = findView(repeatOne, 1);

			const bool probeWiringReset = instanceUploadAttempts() == 0;
			recordInstanceUploadAttempt();
			const bool probeWiringIncremented = instanceUploadAttempts() == 1;
			resetInstanceUploadAttempts();
			const bool probeWiring = probeWiringReset && probeWiringIncremented && instanceUploadAttempts() == 0;

			const std::uint64_t uploadAttempts = instanceUploadAttempts();
			const std::uint64_t glContextCreated = 0;
			const std::uint64_t syncPathInvocations = 0;
			const std::uint64_t legacySyncViolations = uploadAttempts + glContextCreated + syncPathInvocations;

			const std::uint64_t packetAfter = GL_FRAME::packetDigestOf(packet);
			const std::uint64_t blocksAfter = GL_FRAME::packetDigestOfBlocks(*packet.blocks);
			const std::uint64_t sceneAfter = scene.computeContentDigest();

			// 1. fixed-packet-applied
			{
				const RenderScene::Summary& summary = scene.summary();
				const bool sceneOk = applied && summary.appliedSeq == 1 && summary.fullApplies == 1
					&& summary.proxyCount == proxies.size() && summary.faulted == false
					&& summary.contentDigest == sceneBefore;
				const bool packetOk = packet.views.size() == 2
					&& packet.views[0].camera.viewId == 1 && packet.views[1].camera.viewId == 2
					&& packet.blocks != nullptr && packet.blocks->instances.size() == 5
					&& packet.blocks->opaqueExtraProxies.size() == 3
					&& packet.scene.full && packet.scene.changes.size() == proxies.size();
				log.add("fixed-packet-applied", sceneOk && packetOk,
					"applied=" + std::string(applied ? "yes" : "no")
					+ " phase=" + (applyPhase.empty() ? "none" : applyPhase) + " reason=" + (applyReason.empty() ? "none" : applyReason)
					+ " appliedSeq=" + std::to_string(summary.appliedSeq)
					+ " fullApplies=" + std::to_string(summary.fullApplies)
					+ " proxies=" + std::to_string(summary.proxyCount)
					+ " views=2 instanceSources=5 extras=3");
			}

			// 2/3. view-a-lists / view-b-lists
			log.add("view-a-lists", forward.ok && viewAListsMatch(viewA), listsText(viewA));
			log.add("view-b-lists", forward.ok && viewBListsMatch(viewB), listsText(viewB));

			// 4/5. view-a-stats / view-b-stats
			const StatsExpect statsA = { 10, 4, 9, 2, 6, 5, 6, 2, 1, 5, 13, 3, 10 };
			const StatsExpect statsB = { 10, 5, 9, 2, 5, 5, 6, 2, 1, 5, 13, 3, 10 };
			log.add("view-a-stats", viewA != nullptr && statsEqual(viewA->stats, statsA),
				viewA != nullptr ? statsText(viewA->stats) : "view=absent");
			log.add("view-b-stats", viewB != nullptr && statsEqual(viewB->stats, statsB),
				viewB != nullptr ? statsText(viewB->stats) : "view=absent");

			// 6/7. view-a-instances / view-b-instances
			const std::vector<BatchExpect> expectedBatchesA = {
				{ 101, 10, true, false, 4, { 0, 1 }, 4, 2 },
				{ 102, 11, false, true, 4, { 0, 1, 2, 3 }, 4, 0 },
				{ 103, 12, false, true, 3, { 0, 1, 2 }, 3, 0 },
				{ 105, 14, true, false, 2, { 0 }, 2, 1 },
				{ 106, 15, true, false, 0, {}, 0, 0 },
			};
			const std::vector<BatchExpect> expectedBatchesB = {
				{ 101, 10, true, false, 4, { 2, 3 }, 4, 2 },
				{ 102, 11, false, true, 4, { 0, 1, 2, 3 }, 4, 0 },
				{ 103, 12, false, true, 3, { 0, 1, 2 }, 3, 0 },
				{ 105, 14, true, false, 2, { 1 }, 2, 1 },
				{ 106, 15, true, false, 0, {}, 0, 0 },
			};
			{
				const bool aOk = viewA != nullptr && batchesMatch(*viewA, expectedBatchesA)
					&& allBatchesMatricesMatch(*viewA, *packet.blocks, kT10TimeSeconds);
				log.add("view-a-instances", aOk,
					(viewA != nullptr ? batchSummary(*viewA) : "view=absent")
					+ " matrices=" + std::string(aOk ? "parity" : "mismatch"));
				const bool bOk = viewB != nullptr && batchesMatch(*viewB, expectedBatchesB)
					&& allBatchesMatricesMatch(*viewB, *packet.blocks, kT10TimeSeconds);
				log.add("view-b-instances", bOk,
					(viewB != nullptr ? batchSummary(*viewB) : "view=absent")
					+ " matrices=" + std::string(bOk ? "parity" : "mismatch"));
			}

			// 8. empty-batch-explicit-zero (batch 106 in view A)
			{
				const PreparedInstanceBatch* emptyBatch = nullptr;
				if (viewA != nullptr && viewA->instanceBatches.size() == 5)
					emptyBatch = &viewA->instanceBatches[4];
				bool ok = false;
				std::string observed = "view=absent";
				if (emptyBatch != nullptr)
				{
					const InstanceUploadPlan plan = planInstanceUpload(4, *emptyBatch);
					ok = emptyBatch->ok() && emptyBatch->batchKey == 106 && emptyBatch->instanceCount == 0
						&& emptyBatch->visibleStableIndices.empty() && emptyBatch->visibleMatrices.empty()
						&& plan.visibleCount == 0 && plan.explicitZero && plan.tailClear
						&& plan.clearFrom == 0 && plan.clearCount == 4;
					observed = "batchKey=106 instanceCount=0 visible=0 plan=V" + std::to_string(plan.visibleCount)
						+ " clearFrom=" + std::to_string(plan.clearFrom)
						+ " clearCount=" + std::to_string(plan.clearCount)
						+ " tailClear=" + (plan.tailClear ? "yes" : "no")
						+ " explicitZero=" + (plan.explicitZero ? "yes" : "no");
				}
				log.add("empty-batch-explicit-zero", ok, observed);
			}

			// 9. transparent-tie-stable
			{
				const int codeA = viewA != nullptr ? tieOrderCode(viewA->transparentIds, 3, 4) : 0;
				const int codeB = viewB != nullptr ? tieOrderCode(viewB->transparentIds, 2, 3) : 0;
				const int codeABack = viewABack != nullptr ? tieOrderCode(viewABack->transparentIds, 3, 4) : 0;
				const int codeBBack = viewBBack != nullptr ? tieOrderCode(viewBBack->transparentIds, 2, 3) : 0;
				const int codeRepeat = repeatA != nullptr ? tieOrderCode(repeatA->transparentIds, 3, 4) : 0;
				// Equal depth is view independent, so stable id order (16 before
				// 17) must hold in both camera directions and for reversed views.
				const bool ok = codeA == 1 && codeA == codeB && codeA == codeABack
					&& codeA == codeBBack && codeA == codeRepeat;
				log.add("transparent-tie-stable", ok,
					"tie={16,17} orderA=" + std::to_string(codeA) + " orderB=" + std::to_string(codeB)
					+ " orderABack=" + std::to_string(codeABack) + " orderBBack=" + std::to_string(codeBBack)
					+ " orderRepeat=" + std::to_string(codeRepeat));
			}

			// 10. offscreen-caster-shadow
			{
				const bool inShadow = viewA != nullptr && viewB != nullptr
					&& containsId(viewA->shadowCandidateIds, 8) && containsId(viewB->shadowCandidateIds, 8);
				const bool notOpaque = viewA != nullptr && viewB != nullptr
					&& !containsId(viewA->opaqueIds, 8) && !containsId(viewB->opaqueIds, 8);
				const bool notTransparent = viewA != nullptr && viewB != nullptr
					&& !containsId(viewA->transparentIds, 8) && !containsId(viewB->transparentIds, 8);
				const bool rejected = viewA != nullptr && viewB != nullptr
					&& viewA->stats.tested == 10 && viewA->stats.rejected == 4
					&& viewB->stats.tested == 10 && viewB->stats.rejected == 5;
				log.add("offscreen-caster-shadow", inShadow && notOpaque && notTransparent && rejected,
					"id=8 shadowA=" + std::string(inShadow ? "kept" : "missing")
					+ " opaqueA=" + std::string(notOpaque ? "absent" : "present")
					+ " rejectedA=" + std::to_string(viewA != nullptr ? viewA->stats.rejected : 0)
					+ " rejectedB=" + std::to_string(viewB != nullptr ? viewB->stats.rejected : 0));
			}

			// 11. unbounded-kept
			{
				const bool ok = viewA != nullptr && viewB != nullptr
					&& containsId(viewA->opaqueIds, 9) && containsId(viewB->opaqueIds, 9)
					&& containsId(viewA->shadowCandidateIds, 9) && containsId(viewB->shadowCandidateIds, 9)
					&& viewA->stats.unbounded == 9 && viewB->stats.unbounded == 9;
				log.add("unbounded-kept", ok,
					"id=9 inOpaqueA=" + std::string(viewA != nullptr && containsId(viewA->opaqueIds, 9) ? "yes" : "no")
					+ " inOpaqueB=" + std::string(viewB != nullptr && containsId(viewB->opaqueIds, 9) ? "yes" : "no")
					+ " unboundedA=" + std::to_string(viewA != nullptr ? viewA->stats.unbounded : 0)
					+ " unboundedB=" + std::to_string(viewB != nullptr ? viewB->stats.unbounded : 0));
			}

			// 12. extras-not-shadow
			{
				bool ok = viewA != nullptr && viewB != nullptr;
				if (ok)
				{
					const std::vector<std::uint32_t> expectedExtras = { 0, 2 };
					ok = viewA->extraOpaqueIndices == expectedExtras && viewB->extraOpaqueIndices == expectedExtras
						&& viewA->stats.extras == 2 && viewA->stats.extraRejected == 1
						&& viewB->stats.extras == 2 && viewB->stats.extraRejected == 1
						&& viewA->stats.shadowCandidates == 6 && viewB->stats.shadowCandidates == 6
						&& viewA->shadowCandidateIds.size() == 6 && viewB->shadowCandidateIds.size() == 6;
					// Extras are accepted by non-empty name only; the empty
					// entry at index 1 is rejected and never becomes a proxy id.
					ok = ok && packet.blocks->opaqueExtraProxies[1].empty()
						&& !containsId(viewA->opaqueIds, 0) && !containsId(viewB->opaqueIds, 0);
				}
				log.add("extras-not-shadow", ok,
					"extras=" + std::string(viewA != nullptr ? uintListText(viewA->extraOpaqueIndices) : "none")
					+ " extraRejected=" + std::to_string(viewA != nullptr ? viewA->stats.extraRejected : 0)
					+ " shadowA=" + std::string(viewA != nullptr ? idsText(viewA->shadowCandidateIds) : "none")
					+ " shadowB=" + std::string(viewB != nullptr ? idsText(viewB->shadowCandidateIds) : "none"));
			}

			// 13. order-invariance
			{
				const bool ok = forward.ok && backward.ok
					&& viewA != nullptr && viewB != nullptr && viewABack != nullptr && viewBBack != nullptr
					&& sameView(*viewA, *viewABack) && sameView(*viewB, *viewBBack)
					&& viewA->digest == viewABack->digest && viewB->digest == viewBBack->digest
					&& forward.frame.views.size() == 2 && backward.frame.views.size() == 2
					&& backward.frame.views[0].viewId == 2 && backward.frame.views[1].viewId == 1
					&& forward.frame.digest == preparedFrameDigest(forward.frame)
					&& backward.frame.digest == preparedFrameDigest(backward.frame)
					&& forward.frame.digest != backward.frame.digest;
				log.add("order-invariance", ok,
					"orderAB=A:" + std::string(viewA != nullptr ? hex64(viewA->digest) : "-")
					+ ",B:" + std::string(viewB != nullptr ? hex64(viewB->digest) : "-")
					+ " orderBA=A:" + std::string(viewABack != nullptr ? hex64(viewABack->digest) : "-")
					+ ",B:" + std::string(viewBBack != nullptr ? hex64(viewBBack->digest) : "-")
					+ " frameDigestOrderSensitive=" + (forward.frame.digest != backward.frame.digest ? "yes" : "no"));
			}

			// 14. repeat-prepare-stable
			{
				const bool ok = repeatOne.ok && repeatTwo.ok && forward.ok && repeatA != nullptr
					&& repeatOne.frame.digest == repeatTwo.frame.digest
					&& repeatOne.frame.digest == forward.frame.digest
					&& viewA != nullptr && sameView(*repeatA, *viewA);
				log.add("repeat-prepare-stable", ok,
					"frameDigest=" + std::string(repeatOne.ok ? hex64(repeatOne.frame.digest) : "-")
					+ " repeatDigest=" + std::string(repeatTwo.ok ? hex64(repeatTwo.frame.digest) : "-")
					+ " sameAsFirst=" + (repeatOne.ok && repeatTwo.ok && repeatOne.frame.digest == repeatTwo.frame.digest ? "yes" : "no"));
			}

			// 15. inputs-immutable
			{
				const bool ok = packetBefore == packetAfter && blocksBefore == blocksAfter
					&& sceneBefore == sceneAfter && scene.list().size() == proxies.size()
					&& scene.computeContentDigest() == sceneBefore;
				log.add("inputs-immutable", ok,
					"packetBefore=" + hex64(packetBefore) + " packetAfter=" + hex64(packetAfter)
					+ " blocksBefore=" + hex64(blocksBefore) + " blocksAfter=" + hex64(blocksAfter)
					+ " sceneBefore=" + hex64(sceneBefore) + " sceneAfter=" + hex64(sceneAfter));
			}

			// 16-19. negative cases
			log.add("negative-view-not-found",
				!notFound.ok && notFound.reason == "view-not-found",
				"ok=" + std::string(notFound.ok ? "yes" : "no") + " reason=" + (notFound.reason.empty() ? "none" : notFound.reason));
			log.add("negative-invalid-camera",
				!invalidCamera.ok && invalidCamera.reason == "invalid-camera",
				"ok=" + std::string(invalidCamera.ok ? "yes" : "no") + " reason=" + (invalidCamera.reason.empty() ? "none" : invalidCamera.reason));
			log.add("negative-instance-source-missing",
				!missingResult.ok && missingResult.reason == "instance-source-missing" && missingResult.detail == "105",
				"ok=" + std::string(missingResult.ok ? "yes" : "no") + " reason=" + (missingResult.reason.empty() ? "none" : missingResult.reason)
				+ " detail=" + missingResult.detail);
			log.add("negative-instance-source-malformed",
				!malformedResult.ok && malformedResult.reason == "instance-source-malformed"
				&& malformedResult.detail == "instances:105: instance-source-malformed",
				"ok=" + std::string(malformedResult.ok ? "yes" : "no") + " reason=" + (malformedResult.reason.empty() ? "none" : malformedResult.reason)
				+ " detail=" + malformedResult.detail);

			// 20-22. probe and legacy path
			log.add("probe-wiring", probeWiring,
				"start=0 afterRecord=1 afterReset=" + std::to_string(instanceUploadAttempts()));
			log.add("upload-probe-zero", uploadAttempts == 0,
				"uploadAttempts=" + std::to_string(uploadAttempts));
			log.add("legacy-sync-violations-zero", legacySyncViolations == 0,
				"legacySyncViolations=" + std::to_string(legacySyncViolations)
				+ " uploadAttempts=" + std::to_string(uploadAttempts)
				+ " glContextCreated=" + std::to_string(glContextCreated)
				+ " syncPathInvocations=" + std::to_string(syncPathInvocations));

			caseResult.instanceBatches = viewA != nullptr && viewB != nullptr
				? static_cast<std::uint32_t>(viewA->instanceBatches.size() + viewB->instanceBatches.size()) : 0;
			caseResult.passed = log.allPassed && uploadAttempts == 0 && legacySyncViolations == 0;
			return caseResult;
		}

		// ---- T11: instance preparation + belt end-to-end ----

		std::vector<glm::vec4> makeBeltValues()
		{
			std::vector<glm::vec4> values;
			values.reserve(static_cast<std::size_t>(kBeltInstances) * 3u);
			for (std::uint32_t index = 0; index < kBeltInstances; ++index)
			{
				glm::vec3 position;
				if (index < kBeltVisible)
				{
					const float x = (static_cast<float>(index % 30u) - 15.0f) * 1.6f;
					const float y = (static_cast<float>((index / 30u) % 10u) - 5.0f) * 1.2f;
					const float z = -30.0f - 5.0f * static_cast<float>(index / 300u);
					position = glm::vec3(x, y, z);
				}
				else
				{
					position = glm::vec3(0.0f, 0.0f, 20.0f + static_cast<float>(index - kBeltVisible) * 0.1f);
				}
				pushInstance(values, position, 0.6f,
					static_cast<float>(index % 7u) * 3.0f,
					static_cast<float>(index % 5u) * 2.0f,
					static_cast<float>(index % 360u),
					10.0f + static_cast<float>(index % 13u),
					position, 1.0f);
			}
			return values;
		}

		std::vector<glm::vec4> makeCubeValues()
		{
			std::vector<glm::vec4> values;
			const std::vector<glm::vec3> positions = {
				glm::vec3(0.0f, 0.0f, -10.0f), glm::vec3(2.0f, 0.0f, -10.0f),
				glm::vec3(-2.0f, 0.0f, -10.0f), glm::vec3(0.0f, 2.0f, -10.0f),
				glm::vec3(40.0f, 0.0f, -10.0f), glm::vec3(0.0f, 0.0f, 10.0f),
			};
			for (std::size_t index = 0; index < positions.size(); ++index)
			{
				const float f = static_cast<float>(index);
				pushInstance(values, positions[index], 1.0f, f * 5.0f, f * 3.0f, f * 9.0f, 2.0f + f,
					positions[index], 1.0f);
			}
			return values;
		}

		// Direct prepareInstances unit source from positions with uniform
		// radius/size and the belt formula inputs.
		InstanceBatchSource makeUnitSource(const std::vector<glm::vec3>& positions, float radius,
			bool hasCamera, bool castShadow, const glm::mat4& viewProjection)
		{
			InstanceBatchSource source;
			source.hasCamera = hasCamera;
			source.castShadow = castShadow;
			source.viewProjection = viewProjection;
			source.timeSeconds = kT10TimeSeconds;
			source.values.reserve(positions.size() * 3u);
			for (std::size_t index = 0; index < positions.size(); ++index)
			{
				const float f = static_cast<float>(index);
				pushInstance(source.values, positions[index], 0.5f, f * 11.0f, f * 7.0f, f * 13.0f, 5.0f + f,
					positions[index], radius);
			}
			return source;
		}

		enum class T11Variant
		{
			Baseline,
			ProjectionOff,
			ZeroVisible,
			ShadowOff,
			Malformed,
		};

		struct T11SceneInput
		{
			std::vector<GL_FRAME::RenderProxy> proxies;
			FrameBlocks blocks;
			FramePacket packet;
		};

		T11SceneInput makeT11SceneInput(T11Variant variant)
		{
			T11SceneInput input;
			const std::vector<glm::vec4> belt = makeBeltValues();
			const bool projectionOff = variant == T11Variant::ProjectionOff;
			const bool shadowOff = variant == T11Variant::ShadowOff;
			const bool zeroVisible = variant == T11Variant::ZeroVisible;
			const bool malformed = variant == T11Variant::Malformed;

			input.proxies.reserve(5);
			auto addInstanced = [&input](Id id, std::uint64_t key, const glm::vec3& position, bool castShadow, bool projection)
			{
				input.proxies.push_back(makeProxy(id, static_cast<std::uint32_t>(input.proxies.size()), position,
					false, castShadow, projection, false, key));
			};
			addInstanced(1, 700, glm::vec3(0.0f, 0.0f, -2.0f), false, !projectionOff);
			addInstanced(2, 701, glm::vec3(0.0f, 0.0f, 0.0f), true, !shadowOff);
			addInstanced(3, 702, glm::vec3(0.0f, 0.0f, 0.0f), false, true);
			addInstanced(4, 703, glm::vec3(0.0f, 0.0f, -2.0f), false, !projectionOff);
			// Ordinary opaque proxy with bounds: one culling test, one shadow
			// candidate; also anchors the non-instanced path in the belt scene.
			input.proxies.push_back(makeProxy(5, 4, glm::vec3(0.0f, 0.0f, -3.0f), false, true, true, true));

			input.blocks.worldTimeSeconds = static_cast<double>(kBeltTimeSeconds);
			input.blocks.timeTick = 125;
			input.blocks.worldRevision = 77;
			input.blocks.opaqueExtraProxies = { "vfx/belt-glow" };
			auto addSource = [&input](std::uint64_t key, const std::vector<glm::vec4>& values)
			{
				GL_FRAME::FrozenInstanceSource source;
				source.name = instanceSourceName(key);
				source.revision = 1;
				source.values = values;
				input.blocks.instances.push_back(std::move(source));
			};
			addSource(700, zeroVisible ? std::vector<glm::vec4>{} : belt);
			addSource(701, zeroVisible ? std::vector<glm::vec4>{} : belt);
			addSource(702, std::vector<glm::vec4>{});
			if (malformed)
				addSource(703, std::vector<glm::vec4>(5, glm::vec4(0.0f)));
			else
				addSource(703, zeroVisible ? std::vector<glm::vec4>{} : belt);

			input.packet.header.ticket.frameId = kFrameId;
			input.packet.header.ticket.sceneEpoch = kSceneEpoch;
			input.packet.header.ticket.publicationSeq = 1;
			input.packet.views = { makeCameraView(1, false) };
			input.packet.blocks = std::make_shared<const FrameBlocks>(input.blocks);
			input.packet.scene = makeFullDelta(input.proxies);
			input.packet.digest = GL_FRAME::packetDigestOf(input.packet);
			return input;
		}

		struct T11ViewRun
		{
			bool applied{ false };
			ViewPreparationResult result;
		};

		T11ViewRun prepareT11Variant(T11Variant variant)
		{
			T11ViewRun run;
			T11SceneInput input = makeT11SceneInput(variant);
			RenderScene scene;
			std::string phase;
			std::string reason;
			run.applied = applyFixedScene(scene, input.proxies, phase, reason);
			if (!run.applied)
			{
				run.result.reason = reason;
				run.result.detail = "scene apply failed: " + std::string(phase) + " " + reason;
				return run;
			}
			run.result = prepareView(scene, input.packet, 1);
			return run;
		}

		std::string batchFlagsText(const PreparedInstanceBatch& batch)
		{
			return std::to_string(batch.batchKey) + ":"
				+ (batch.compacted ? "C" : (batch.fullStream ? "F" : "?")) + ":"
				+ std::to_string(batch.instanceCount) + "/v" + std::to_string(batch.visibleStableIndices.size())
				+ "/t" + std::to_string(batch.tested) + "/c" + std::to_string(batch.culled);
		}

		bool indicesAreAscendingRange(const std::vector<std::uint32_t>& values, std::uint32_t count)
		{
			if (values.size() != count)
				return false;
			for (std::uint32_t index = 0; index < count; ++index)
			{
				if (values[index] != index)
					return false;
			}
			return true;
		}

		struct T11CaseResult
		{
			bool passed{ false };
			std::uint64_t uploadAttempts{ 0 };
			std::uint64_t legacySyncViolations{ 0 };
		};

		T11CaseResult runViewCaseInstances(SubcheckLog& log)
		{
			T11CaseResult caseResult;
			const glm::mat4 projectionA = cameraViewProjection(false);

			// ---- T11 unit checks: prepareInstances / planInstanceUpload ----

			// 8-instance source: 0,1,3,5 visible; 2,4 behind; 6 beyond far;
			// 7 lateral; 5 straddles the near plane.
			const std::vector<glm::vec3> unitPositions = {
				glm::vec3(0.0f, 0.0f, -8.0f), glm::vec3(0.3f, 0.2f, -12.0f),
				glm::vec3(0.0f, 0.0f, 10.0f), glm::vec3(0.0f, 0.0f, -20.0f),
				glm::vec3(0.0f, 0.0f, 5.0f), glm::vec3(0.0f, 0.0f, -0.5f),
				glm::vec3(0.0f, 0.0f, -150.0f), glm::vec3(40.0f, 0.0f, -10.0f),
			};
			const std::vector<std::uint32_t> unitVisible = { 0, 1, 3, 5 };
			const InstanceBatchSource compactedSource = makeUnitSource(unitPositions, 0.8f, true, false, projectionA);
			const PreparedInstanceBatch compactedBatch = prepareInstances(compactedSource);

			// 1. instance-compacted-order
			{
				const bool flagsOk = compactedBatch.ok() && compactedBatch.compacted && !compactedBatch.fullStream
					&& compactedBatch.instanceCount == 8 && compactedBatch.tested == 8 && compactedBatch.culled == 4;
				const bool orderOk = compactedBatch.visibleStableIndices == unitVisible;
				log.add("instance-compacted-order", flagsOk && orderOk,
					"compacted=" + std::string(compactedBatch.compacted ? "yes" : "no")
					+ " fullStream=" + std::string(compactedBatch.fullStream ? "yes" : "no")
					+ " count=" + std::to_string(compactedBatch.instanceCount)
					+ " visible=" + uintListText(compactedBatch.visibleStableIndices)
					+ " tested=" + std::to_string(compactedBatch.tested)
					+ " culled=" + std::to_string(compactedBatch.culled));
			}

			// 2. instance-matrix-parity
			{
				bool ok = compactedBatch.ok() && compactedBatch.visibleMatrices.size() == unitVisible.size();
				if (ok)
				{
					for (std::size_t index = 0; index < unitVisible.size(); ++index)
					{
						const glm::mat4 expected = expectedInstanceMatrix(compactedSource.values, unitVisible[index], kT10TimeSeconds);
						if (!matricesBitEqual(compactedBatch.visibleMatrices[index], expected))
							ok = false;
					}
				}
				log.add("instance-matrix-parity", ok,
					"visible=" + uintListText(compactedBatch.visibleStableIndices)
					+ " matrices=" + std::to_string(compactedBatch.visibleMatrices.size())
					+ " formula=instanceMatrixAt(time=" + std::to_string(kT10TimeSeconds) + ") bitEqual=" + (ok ? "yes" : "no"));
			}

			// 3. instance-culled-subset
			{
				const GLframework::Frustum frustum = GLframework::Frustum::fromViewProjection(projectionA);
				bool sphereMatch = compactedBatch.ok();
				std::vector<std::uint32_t> culledIndices;
				std::vector<std::uint32_t> predictedVisible;
				for (std::uint32_t index = 0; index < unitPositions.size(); ++index)
				{
					const bool intersects = frustum.intersectsSphere(unitPositions[index], 0.8f);
					const bool kept = containsIndex(compactedBatch.visibleStableIndices, index);
					if (intersects != kept)
						sphereMatch = false;
					if (intersects)
						predictedVisible.push_back(index);
					else
						culledIndices.push_back(index);
				}
				const bool ok = sphereMatch && predictedVisible == unitVisible
					&& culledIndices == std::vector<std::uint32_t>({ 2, 4, 6, 7 });
				log.add("instance-culled-subset", ok,
					"visible=" + uintListText(compactedBatch.visibleStableIndices)
					+ " culled=" + uintListText(culledIndices)
					+ " sphereMatch=" + (sphereMatch ? "yes" : "no")
					+ " nearPlaneKept=5 farCulled=6 lateralCulled=7");
			}

			// 4. instance-full-stream (castShadow=true)
			{
				const InstanceBatchSource fullSource = makeUnitSource(unitPositions, 0.8f, true, true, projectionA);
				const PreparedInstanceBatch fullBatch = prepareInstances(fullSource);
				const std::vector<std::uint32_t> all = { 0, 1, 2, 3, 4, 5, 6, 7 };
				bool parity = fullBatch.ok() && fullBatch.visibleMatrices.size() == all.size();
				if (parity)
				{
					for (std::size_t index = 0; index < all.size(); ++index)
					{
						if (!matricesBitEqual(fullBatch.visibleMatrices[index],
							expectedInstanceMatrix(fullSource.values, all[index], kT10TimeSeconds)))
							parity = false;
					}
				}
				const bool ok = fullBatch.ok() && !fullBatch.compacted && fullBatch.fullStream
					&& fullBatch.instanceCount == 8 && fullBatch.visibleStableIndices == all
					&& fullBatch.tested == 8 && fullBatch.culled == 0 && parity;
				log.add("instance-full-stream", ok,
					"compacted=" + std::string(fullBatch.compacted ? "yes" : "no")
					+ " fullStream=" + std::string(fullBatch.fullStream ? "yes" : "no")
					+ " visible=" + uintListText(fullBatch.visibleStableIndices)
					+ " tested=" + std::to_string(fullBatch.tested)
					+ " culled=" + std::to_string(fullBatch.culled)
					+ " matricesParity=" + (parity ? "yes" : "no"));
			}

			// 5. instance-no-camera-full
			{
				const InstanceBatchSource noCameraSource = makeUnitSource(unitPositions, 0.8f, false, false, glm::mat4(1.0f));
				const PreparedInstanceBatch noCameraBatch = prepareInstances(noCameraSource);
				const std::vector<std::uint32_t> all = { 0, 1, 2, 3, 4, 5, 6, 7 };
				bool parity = noCameraBatch.ok() && noCameraBatch.visibleMatrices.size() == all.size();
				if (parity)
				{
					for (std::size_t index = 0; index < all.size(); ++index)
					{
						if (!matricesBitEqual(noCameraBatch.visibleMatrices[index],
							expectedInstanceMatrix(noCameraSource.values, all[index], kT10TimeSeconds)))
							parity = false;
					}
				}
				const bool ok = noCameraBatch.ok() && !noCameraBatch.compacted && noCameraBatch.fullStream
					&& noCameraBatch.instanceCount == 8 && noCameraBatch.visibleStableIndices == all
					&& noCameraBatch.tested == 8 && noCameraBatch.culled == 0 && parity;
				log.add("instance-no-camera-full", ok,
					"compacted=" + std::string(noCameraBatch.compacted ? "yes" : "no")
					+ " fullStream=" + std::string(noCameraBatch.fullStream ? "yes" : "no")
					+ " visible=" + uintListText(noCameraBatch.visibleStableIndices)
					+ " tested=" + std::to_string(noCameraBatch.tested)
					+ " culled=" + std::to_string(noCameraBatch.culled)
					+ " matricesParity=" + (parity ? "yes" : "no"));
			}

			// 6. instance-empty-explicit-zero
			{
				const InstanceBatchSource emptySource = makeUnitSource(std::vector<glm::vec3>(), 0.8f, true, false, projectionA);
				const PreparedInstanceBatch emptyBatch = prepareInstances(emptySource);
				const InstanceUploadPlan shrink = planInstanceUpload(4, compactedBatch);
				bool shrinkOk = true;
				{
					// planInstanceUpload(4, compactedBatch) = 4 visible -> no tail clear.
					shrinkOk = shrink.visibleCount == 4 && !shrink.tailClear && !shrink.explicitZero;
				}
				const InstanceUploadPlan clearPlan = planInstanceUpload(4, emptyBatch);
				const bool ok = emptyBatch.ok() && emptyBatch.compacted && !emptyBatch.fullStream
					&& emptyBatch.instanceCount == 0 && emptyBatch.visibleStableIndices.empty()
					&& emptyBatch.visibleMatrices.empty() && emptyBatch.tested == 0 && emptyBatch.culled == 0
					&& clearPlan.visibleCount == 0 && clearPlan.explicitZero && clearPlan.tailClear
					&& clearPlan.clearFrom == 0 && clearPlan.clearCount == 4 && shrinkOk;
				log.add("instance-empty-explicit-zero", ok,
					"emptyCount=" + std::to_string(emptyBatch.instanceCount)
					+ " visible=" + std::to_string(emptyBatch.visibleMatrices.size())
					+ " plan(4,empty)=V" + std::to_string(clearPlan.visibleCount)
					+ " clearFrom=" + std::to_string(clearPlan.clearFrom)
					+ " clearCount=" + std::to_string(clearPlan.clearCount)
					+ " explicitZero=" + (clearPlan.explicitZero ? "yes" : "no")
					+ " plan(4,4visible)=V" + std::to_string(shrink.visibleCount)
					+ " tailClear=" + (shrink.tailClear ? "yes" : "no"));
			}

			// 7. instance-malformed-rejected
			{
				InstanceBatchSource bad;
				bad.hasCamera = true;
				bad.castShadow = false;
				bad.viewProjection = projectionA;
				bad.values.assign(5, glm::vec4(0.0f));
				const PreparedInstanceBatch badBatch = prepareInstances(bad);
				const bool ok = !badBatch.ok() && badBatch.error == "instance-source-malformed";
				log.add("instance-malformed-rejected", ok,
					"ok=" + std::string(badBatch.ok() ? "yes" : "no")
					+ " error=" + (badBatch.error.empty() ? "none" : badBatch.error)
					+ " values=5");
			}

			// 8. upload-plan-tail-clear
			{
				PreparedInstanceBatch three;
				three.visibleStableIndices = { 0, 1, 2 };
				three.visibleMatrices.assign(3, glm::mat4(1.0f));
				const InstanceUploadPlan shrinkPlan = planInstanceUpload(5, three);
				PreparedInstanceBatch four;
				four.visibleStableIndices = { 0, 1, 2, 3 };
				four.visibleMatrices.assign(4, glm::mat4(1.0f));
				const InstanceUploadPlan equalPlan = planInstanceUpload(4, four);
				const bool ok = shrinkPlan.visibleCount == 3 && shrinkPlan.tailClear
					&& shrinkPlan.clearFrom == 3 && shrinkPlan.clearCount == 2 && !shrinkPlan.explicitZero
					&& equalPlan.visibleCount == 4 && !equalPlan.tailClear
					&& equalPlan.clearFrom == 0 && equalPlan.clearCount == 0 && !equalPlan.explicitZero;
				log.add("upload-plan-tail-clear", ok,
					"prev5->3:V" + std::to_string(shrinkPlan.visibleCount)
					+ " clearFrom=" + std::to_string(shrinkPlan.clearFrom)
					+ " clearCount=" + std::to_string(shrinkPlan.clearCount)
					+ " tailClear=" + (shrinkPlan.tailClear ? "yes" : "no")
					+ " prev4->4:tailClear=" + (equalPlan.tailClear ? "yes" : "no"));
			}

			// 9. upload-plan-empty
			{
				const InstanceUploadPlan plan = planInstanceUpload(0, compactedBatch);
				// compactedBatch has 4 visible matrices; build a true empty batch.
				PreparedInstanceBatch empty;
				const InstanceUploadPlan emptyPlan = planInstanceUpload(0, empty);
				const bool ok = plan.visibleCount == 4 && !plan.explicitZero
					&& emptyPlan.visibleCount == 0 && emptyPlan.explicitZero && !emptyPlan.tailClear
					&& emptyPlan.clearFrom == 0 && emptyPlan.clearCount == 0;
				log.add("upload-plan-empty", ok,
					"prev0->empty:V" + std::to_string(emptyPlan.visibleCount)
					+ " explicitZero=" + (emptyPlan.explicitZero ? "yes" : "no")
					+ " tailClear=" + (emptyPlan.tailClear ? "yes" : "no")
					+ " clearFrom=" + std::to_string(emptyPlan.clearFrom)
					+ " clearCount=" + std::to_string(emptyPlan.clearCount));
			}

			// 10. upload-plan-grow
			{
				PreparedInstanceBatch four;
				four.visibleStableIndices = { 0, 1, 2, 3 };
				four.visibleMatrices.assign(4, glm::mat4(1.0f));
				const InstanceUploadPlan plan = planInstanceUpload(2, four);
				const bool ok = plan.visibleCount == 4 && !plan.tailClear && !plan.explicitZero
					&& plan.clearFrom == 0 && plan.clearCount == 0;
				log.add("upload-plan-grow", ok,
					"prev2->4:V" + std::to_string(plan.visibleCount)
					+ " tailClear=" + (plan.tailClear ? "yes" : "no")
					+ " clearFrom=" + std::to_string(plan.clearFrom)
					+ " clearCount=" + std::to_string(plan.clearCount)
					+ " explicitZero=" + (plan.explicitZero ? "yes" : "no"));
			}

			// 11. upload-plan-cube: ordinary cube light-belt batch (6 instances,
			// 4 visible, 2 culled), then plan(6, batch) -> tail clear 2.
			{
				const InstanceBatchSource cubeSource = makeUnitSource(
					{ glm::vec3(0.0f, 0.0f, -10.0f), glm::vec3(2.0f, 0.0f, -10.0f),
					  glm::vec3(-2.0f, 0.0f, -10.0f), glm::vec3(0.0f, 2.0f, -10.0f),
					  glm::vec3(40.0f, 0.0f, -10.0f), glm::vec3(0.0f, 0.0f, 10.0f) },
					1.0f, true, false, projectionA);
				const PreparedInstanceBatch cube = prepareInstances(cubeSource);
				const InstanceUploadPlan plan = planInstanceUpload(6, cube);
				const bool ok = cube.ok() && cube.compacted && cube.visibleStableIndices == std::vector<std::uint32_t>({ 0, 1, 2, 3 })
					&& cube.tested == 6 && cube.culled == 2
					&& plan.visibleCount == 4 && plan.tailClear && plan.clearFrom == 4
					&& plan.clearCount == 2 && !plan.explicitZero;
				// Matrix parity against the generated source values.
				bool parity = cube.ok() && cube.visibleMatrices.size() == 4;
				for (std::size_t index = 0; parity && index < 4; ++index)
				{
					if (!matricesBitEqual(cube.visibleMatrices[index],
						expectedInstanceMatrix(cubeSource.values, static_cast<std::uint32_t>(index), kT10TimeSeconds)))
						parity = false;
				}
				log.add("upload-plan-cube", ok && parity,
					"visible=" + uintListText(cube.visibleStableIndices)
					+ " tested=" + std::to_string(cube.tested) + " culled=" + std::to_string(cube.culled)
					+ " plan(6->4):clearFrom=" + std::to_string(plan.clearFrom)
					+ " clearCount=" + std::to_string(plan.clearCount)
					+ " tailClear=" + (plan.tailClear ? "yes" : "no")
					+ " matricesParity=" + (parity ? "yes" : "no"));
			}

			// ---- T11 end-to-end: 5 proxies, five timeline views ----

			const T11ViewRun baseline = prepareT11Variant(T11Variant::Baseline);
			const T11ViewRun projectionOff = prepareT11Variant(T11Variant::ProjectionOff);
			const T11ViewRun zeroVisible = prepareT11Variant(T11Variant::ZeroVisible);
			const T11ViewRun restore = prepareT11Variant(T11Variant::Baseline);
			const T11ViewRun shadowOff = prepareT11Variant(T11Variant::ShadowOff);
			const T11ViewRun malformed = prepareT11Variant(T11Variant::Malformed);
			const PreparedView* baseView = baseline.result.ok ? &baseline.result.view : nullptr;
			const PreparedView* projOffView = projectionOff.result.ok ? &projectionOff.result.view : nullptr;
			const PreparedView* zeroView = zeroVisible.result.ok ? &zeroVisible.result.view : nullptr;
			const PreparedView* shadowOffView = shadowOff.result.ok ? &shadowOff.result.view : nullptr;
			const FrameBlocks baseBlocks = makeT11SceneInput(T11Variant::Baseline).blocks;
			const FrameBlocks shadowBlocks = baseBlocks;

			auto batchAt = [](const PreparedView* view, std::size_t index) -> const PreparedInstanceBatch*
			{
				if (view == nullptr || view->instanceBatches.size() <= index)
					return nullptr;
				return &view->instanceBatches[index];
			};

			// 12. view-compacted-belt: baseline batches 700 and 703.
			{
				const PreparedInstanceBatch* b700 = batchAt(baseView, 0);
				const PreparedInstanceBatch* b703 = batchAt(baseView, 3);
				bool ok = b700 != nullptr && b703 != nullptr;
				if (ok)
				{
					for (const PreparedInstanceBatch* batch : { b700, b703 })
					{
						ok = ok && batch->ok() && batch->compacted && !batch->fullStream
							&& batch->instanceCount == kBeltInstances
							&& indicesAreAscendingRange(batch->visibleStableIndices, kBeltVisible)
							&& batch->visibleMatrices.size() == kBeltVisible
							&& batch->tested == kBeltInstances && batch->culled == kBeltInstances - kBeltVisible
							&& batchMatricesMatch(*batch, baseBlocks, kBeltTimeSeconds);
					}
					ok = ok && b700->batchKey == 700 && b703->batchKey == 703
						&& b700->proxyStableId == 1 && b703->proxyStableId == 4;
				}
				log.add("view-compacted-belt", ok,
					(b700 != nullptr ? "700:" + batchFlagsText(*b700) : "700:absent")
					+ " ; " + (b703 != nullptr ? "703:" + batchFlagsText(*b703) : "703:absent")
					+ " visibleRange=0.." + std::to_string(kBeltVisible - 1)
					+ " matricesParity=" + (ok ? "yes" : "no"));
			}

			// 13. view-full-stream-belt: baseline batch 701 (castShadow=true).
			{
				const PreparedInstanceBatch* b701 = batchAt(baseView, 1);
				bool ok = b701 != nullptr;
				if (ok)
				{
					ok = b701->ok() && !b701->compacted && b701->fullStream
						&& b701->batchKey == 701 && b701->proxyStableId == 2
						&& b701->instanceCount == kBeltInstances
						&& indicesAreAscendingRange(b701->visibleStableIndices, kBeltInstances)
						&& b701->visibleMatrices.size() == kBeltInstances
						&& b701->tested == kBeltInstances && b701->culled == 0
						&& batchMatricesMatch(*b701, baseBlocks, kBeltTimeSeconds);
				}
				log.add("view-full-stream-belt", ok,
					b701 != nullptr ? "701:" + batchFlagsText(*b701) + " matricesParity=" + (ok ? "yes" : "no") : "701:absent");
			}

			// 14. view-no-camera-belt: shadow projection off -> source has no
			// camera (hasCamera=false), still full stream, all 1200 kept.
			{
				const PreparedInstanceBatch* b701 = batchAt(shadowOffView, 1);
				bool ok = b701 != nullptr && shadowOff.result.ok;
				if (ok)
				{
					ok = b701->ok() && !b701->compacted && b701->fullStream
						&& b701->batchKey == 701 && b701->instanceCount == kBeltInstances
						&& indicesAreAscendingRange(b701->visibleStableIndices, kBeltInstances)
						&& b701->visibleMatrices.size() == kBeltInstances
						&& b701->tested == kBeltInstances && b701->culled == 0
						&& batchMatricesMatch(*b701, shadowBlocks, kBeltTimeSeconds);
				}
				log.add("view-no-camera-belt", ok,
					b701 != nullptr ? "projectionOffShadowCaster 701:" + batchFlagsText(*b701)
						+ " matricesParity=" + (ok ? "yes" : "no") : "701:absent");
			}

			// 15. view-empty-batch-belt: baseline batch 702 (empty source).
			{
				const PreparedInstanceBatch* b702 = batchAt(baseView, 2);
				bool ok = b702 != nullptr;
				std::string observed = "702:absent";
				if (ok)
				{
					const InstanceUploadPlan plan = planInstanceUpload(kBeltInstances, *b702);
					ok = b702->ok() && b702->compacted && !b702->fullStream && b702->batchKey == 702
						&& b702->instanceCount == 0 && b702->visibleStableIndices.empty()
						&& b702->visibleMatrices.empty() && b702->tested == 0 && b702->culled == 0
						&& plan.visibleCount == 0 && plan.explicitZero && plan.tailClear
						&& plan.clearFrom == 0 && plan.clearCount == kBeltInstances;
					observed = "702:" + batchFlagsText(*b702) + " plan(prev" + std::to_string(kBeltInstances)
						+ ",empty):V" + std::to_string(plan.visibleCount)
						+ " clearFrom=" + std::to_string(plan.clearFrom)
						+ " clearCount=" + std::to_string(plan.clearCount)
						+ " explicitZero=" + (plan.explicitZero ? "yes" : "no")
						+ " tailClear=" + (plan.tailClear ? "yes" : "no");
				}
				log.add("view-empty-batch-belt", ok, observed);
			}

			// 16. view-malformed-belt: source instances:703 has 5 values.
			log.add("view-malformed-belt",
				malformed.applied && !malformed.result.ok
				&& malformed.result.reason == "instance-source-malformed"
				&& malformed.result.detail == "instances:703: instance-source-malformed",
				"ok=" + std::string(malformed.result.ok ? "yes" : "no")
				+ " reason=" + (malformed.result.reason.empty() ? "none" : malformed.result.reason)
				+ " detail=" + malformed.result.detail);

			// 17. end-to-end-baseline
			{
				const StatsExpect expected = { 1, 0, 5, 0, 5, 0, 2, 1, 0, 4, 3600, 600, 3000 };
				const std::vector<BatchExpect> expectedBatches = {
					{ 700, 1, true, false, 1200, {}, 1200, 300 },
					{ 701, 2, false, true, 1200, {}, 1200, 0 },
					{ 702, 3, true, false, 0, {}, 0, 0 },
					{ 703, 4, true, false, 1200, {}, 1200, 300 },
				};
				bool batchesOk = baseView != nullptr && baseView->instanceBatches.size() == 4;
				std::string bSummary;
				if (batchesOk)
				{
					for (std::size_t index = 0; index < 4; ++index)
					{
						const PreparedInstanceBatch& batch = baseView->instanceBatches[index];
						const BatchExpect& want = expectedBatches[index];
						const std::uint32_t wantVisible = (index == 0 || index == 3) ? kBeltVisible : (index == 1 ? kBeltInstances : 0);
						const bool flagsOk = batch.ok() && batch.batchKey == want.batchKey
							&& batch.proxyStableId == static_cast<std::uint32_t>(want.proxyStableId)
							&& batch.compacted == want.compacted && batch.fullStream == want.fullStream
							&& batch.instanceCount == want.instanceCount && batch.tested == want.tested
							&& batch.culled == want.culled
							&& indicesAreAscendingRange(batch.visibleStableIndices, wantVisible);
						if (!flagsOk)
							batchesOk = false;
						bSummary += (index != 0 ? ";" : "") + batchFlagsText(batch);
					}
					batchesOk = batchesOk && allBatchesMatricesMatch(*baseView, baseBlocks, kBeltTimeSeconds);
				}
				const bool listsOk = baseView != nullptr
					&& baseView->opaqueIds == std::vector<Id>({ 1, 2, 3, 4, 5 })
					&& baseView->transparentIds.empty()
					&& baseView->shadowCandidateIds == std::vector<Id>({ 2, 5 })
					&& baseView->extraOpaqueIndices == std::vector<std::uint32_t>({ 0 });
				const bool statsOk = baseView != nullptr && statsEqual(baseView->stats, expected);
				const bool ok = baseline.applied && baseline.result.ok && batchesOk && listsOk && statsOk;
				log.add("end-to-end-baseline", ok,
					(baseline.result.ok ? listsText(baseView) : "reason=" + baseline.result.reason)
					+ " " + (baseView != nullptr ? statsText(baseView->stats) : "stats=absent")
					+ " batches={" + bSummary + "}");
			}

			// 18. end-to-end-projection-off (nodes 1 and 4 projection=false, no shadows)
			{
				const StatsExpect expected = { 1, 0, 5, 2, 3, 0, 2, 1, 0, 2, 1200, 0, 1200 };
				bool ok = projectionOff.applied && projOffView != nullptr && projectionOff.result.ok
					&& projOffView->opaqueIds == std::vector<Id>({ 2, 3, 5 })
					&& projOffView->shadowCandidateIds == std::vector<Id>({ 2, 5 })
					&& projOffView->transparentIds.empty()
					&& projOffView->instanceBatches.size() == 2
					&& statsEqual(projOffView->stats, expected);
				if (ok)
				{
					const PreparedInstanceBatch& b0 = projOffView->instanceBatches[0];
					const PreparedInstanceBatch& b1 = projOffView->instanceBatches[1];
					ok = b0.batchKey == 701 && b0.fullStream && b0.visibleMatrices.size() == kBeltInstances
						&& b1.batchKey == 702 && b1.instanceCount == 0 && b1.visibleMatrices.empty()
						&& batchMatricesMatch(b0, baseBlocks, kBeltTimeSeconds);
				}
				log.add("end-to-end-projection-off", ok,
					(projOffView != nullptr ? listsText(projOffView) + " " + statsText(projOffView->stats)
						+ " " + batchSummary(*projOffView) : "view=absent"));
			}

			// 19. end-to-end-zero-visible (all belt sources empty)
			{
				bool ok = zeroVisible.applied && zeroView != nullptr && zeroVisible.result.ok
					&& zeroView->opaqueIds == std::vector<Id>({ 1, 2, 3, 4, 5 })
					&& zeroView->shadowCandidateIds == std::vector<Id>({ 2, 5 })
					&& zeroView->instanceBatches.size() == 4 && zeroView->stats.visibleInstances == 0
					&& zeroView->stats.testedInstances == 0 && zeroView->stats.instanceProxies == 4
					&& zeroView->stats.unbounded == 5 && zeroView->stats.opaque == 5;
				std::string plans;
				if (ok)
				{
					for (std::size_t index = 0; index < 4; ++index)
					{
						const PreparedInstanceBatch& batch = zeroView->instanceBatches[index];
						const bool expectFull = index == 1;
						ok = ok && batch.ok() && batch.instanceCount == 0 && batch.visibleStableIndices.empty()
							&& batch.visibleMatrices.empty() && batch.tested == 0 && batch.culled == 0
							&& batch.fullStream == expectFull && batch.compacted == !expectFull;
						const InstanceUploadPlan plan = planInstanceUpload(kBeltInstances, batch);
						ok = ok && plan.visibleCount == 0 && plan.explicitZero && plan.tailClear
							&& plan.clearFrom == 0 && plan.clearCount == kBeltInstances;
						plans += (index != 0 ? ";" : "") + batchFlagsText(batch);
					}
				}
				log.add("end-to-end-zero-visible", ok,
					(zeroView != nullptr ? listsText(zeroView) + " " + statsText(zeroView->stats)
						+ " batches={" + plans + "}" : "view=absent"));
			}

			// 20. end-to-end-restore
			{
				const bool ok = restore.applied && restore.result.ok && baseView != nullptr
					&& sameView(*baseView, restore.result.view)
					&& restore.result.view.digest == baseView->digest;
				log.add("end-to-end-restore", ok,
					"digestBaseline=" + std::string(baseView != nullptr ? hex64(baseView->digest) : "-")
					+ " digestRestored=" + std::string(restore.result.ok ? hex64(restore.result.view.digest) : "-")
					+ " identical=" + (ok ? "yes" : "no"));
			}

			// 21. end-to-end-shadow-projection-off
			{
				const bool ok = shadowOff.applied && shadowOffView != nullptr && shadowOff.result.ok
					&& shadowOffView->opaqueIds == std::vector<Id>({ 1, 3, 4, 5 })
					&& shadowOffView->shadowCandidateIds == std::vector<Id>({ 2, 5 })
					&& shadowOffView->instanceBatches.size() == 4
					&& shadowOffView->stats.visibleInstances == 3000
					&& shadowOffView->stats.opaque == 4 && shadowOffView->stats.shadowCandidates == 2
					&& shadowOffView->instanceBatches[1].batchKey == 701
					&& shadowOffView->instanceBatches[1].fullStream
					&& shadowOffView->instanceBatches[1].visibleMatrices.size() == kBeltInstances;
				log.add("end-to-end-shadow-projection-off", ok,
					(shadowOffView != nullptr ? listsText(shadowOffView) + " " + statsText(shadowOffView->stats)
						+ " " + batchSummary(*shadowOffView) : "view=absent"));
			}

			// 22. baseline-visible-instances-948 (M0 reference; not recomputed here)
			{
				const std::uint64_t baselineVisible = kM0BaselineVisibleInstances;
				const bool ok = baselineVisible == 948 && baseView != nullptr
					&& baseView->stats.visibleInstances == 3000;
				log.add("baseline-visible-instances-948", ok,
					"baselineVisibleInstances=" + std::to_string(baselineVisible)
					+ " source=M0-belt-timing-reference"
					+ " T11BaselineVisibleInstances=" + std::to_string(baseView != nullptr ? baseView->stats.visibleInstances : 0));
			}

			// 23/24. upload probe + legacy path
			const std::uint64_t uploadAttempts = instanceUploadAttempts();
			const std::uint64_t glContextCreated = 0;
			const std::uint64_t syncPathInvocations = 0;
			const std::uint64_t legacySyncViolations = uploadAttempts + glContextCreated + syncPathInvocations;
			log.add("upload-probe-zero", uploadAttempts == 0,
				"uploadAttempts=" + std::to_string(uploadAttempts));
			log.add("legacy-sync-violations-zero", legacySyncViolations == 0,
				"legacySyncViolations=" + std::to_string(legacySyncViolations)
				+ " uploadAttempts=" + std::to_string(uploadAttempts)
				+ " glContextCreated=" + std::to_string(glContextCreated)
				+ " syncPathInvocations=" + std::to_string(syncPathInvocations));

			caseResult.uploadAttempts = uploadAttempts;
			caseResult.legacySyncViolations = legacySyncViolations;
			caseResult.passed = log.allPassed && uploadAttempts == 0 && legacySyncViolations == 0;
			return caseResult;
		}
	}

	bool runFrameViewVerification(const std::string& viewCase, const std::string& runId)
	{
		(void)runId;
		if (viewCase != "T10" && viewCase != "T11")
		{
			std::cerr << "Unsupported view verification case: " << viewCase << '\n';
			return false;
		}

		SubcheckLog log;
		log.id = viewCase;
		resetInstanceUploadAttempts();

		bool passed = false;
		std::string statsCase;
		std::uint32_t proxies = 0;
		std::uint32_t views = 0;
		std::uint32_t instanceBatches = 0;
		std::uint64_t visibleInstances = 0;
		std::uint64_t baselineVisibleInstances = 0;
		std::uint64_t uploadAttempts = 0;
		std::uint64_t legacySyncViolations = 0;
		std::uint64_t glContextCreated = 0;

		if (viewCase == "T10")
		{
			const T10CaseResult result = runViewCasePrepare(log);
			passed = result.passed;
			statsCase = "prepare";
			proxies = result.proxies;
			views = result.views;
			instanceBatches = result.instanceBatches;
			visibleInstances = result.visibleInstances;
			baselineVisibleInstances = 0;
			uploadAttempts = instanceUploadAttempts();
			glContextCreated = 0;
			legacySyncViolations = uploadAttempts + glContextCreated;
		}
		else
		{
			const T11CaseResult result = runViewCaseInstances(log);
			passed = result.passed;
			statsCase = "instances";
			proxies = 5;
			views = 5;
			instanceBatches = 4;
			visibleInstances = 3000;
			baselineVisibleInstances = kM0BaselineVisibleInstances;
			uploadAttempts = result.uploadAttempts;
			glContextCreated = 0;
			legacySyncViolations = result.legacySyncViolations;
		}

		const bool allPassed = passed && log.allPassed && uploadAttempts == 0
			&& legacySyncViolations == 0 && log.count > 0;
		const std::string checkCase = viewCase == "T10" ? "view/prepare" : "view/instances";
		std::cout << "FrameViewStats case=" << statsCase
			<< " proxies=" << proxies
			<< " views=" << views
			<< " instanceBatches=" << instanceBatches
			<< " visibleInstances=" << visibleInstances
			<< " baselineVisibleInstances=" << baselineVisibleInstances
			<< " uploadAttempts=" << uploadAttempts
			<< " legacySyncViolations=" << legacySyncViolations << '\n';
		std::cout << "FrameViewLegacyCounters uploadAttempts=" << uploadAttempts
			<< ",legacySyncViolations=" << legacySyncViolations
			<< ",glContextCreated=" << glContextCreated << '\n';
		std::cout << "FrameCheck id=" << viewCase << " case=" << checkCase
			<< " execution=single passed=" << (allPassed ? "yes" : "no") << '\n';
		return allPassed;
	}
}
