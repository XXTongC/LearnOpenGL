#pragma once

// Multithreaded render phase 1 - M3 frame packet (contract C03).
//
// Pure value types plus header-only digest helpers. No GL, no scene, no solar
// types. A FramePacket is frozen by RuntimeFrameExtraction from a GT-owned
// projection and consumed by the render thread: it never holds a pointer,
// reference or shared_ptr into GT objects (see 07-contracts.md C03 and
// docs/multithread-render/docs/02-design.md).
//
// M3 scope: stable scene proxies, views, frozen blocks and the publication
// handshake (PublicationStub). Resources are still resolved by the old
// renderer during M3; M4 consumes these structures in prepareView().

#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>
#include <glm/glm.hpp>
#include "FrameTypes.h"

namespace GL_FRAME
{
	// ---- M3 proxy scene model (C03 "RenderProxy" / "ProxyChange") ----

	enum class RenderProxyField : std::uint32_t
	{
		Transform = 1u << 0,       // world, normal, transformValid
		Bounds = 1u << 1,          // boundsMin, boundsMax, boundsValid
		Mesh = 1u << 2,            // mesh handle + meshVersion + projection
		Material = 1u << 3,        // material handle + materialVersion + materialFlags
		DrawLayer = 1u << 4,       // drawLayer
		Blend = 1u << 5,           // blend
		CastShadow = 1u << 6,      // castShadow
		Projection = 1u << 7,      // projection
		InstanceBatch = 1u << 8,   // instancingBatchKey
		Order = 1u << 9,           // traversalOrder (stable traversal order)
		Hierarchy = 1u << 10,      // parentStableId, parentGeneration
	};
	constexpr std::uint32_t kAllRenderProxyFields = 0x7FFu;

	// Render-layer proxy handle. |kind| must match what the field requires.
	enum ProxyHandleKind : std::uint32_t
	{
		kProxyHandleNone = 0,
		kProxyHandleMesh = 1,
		kProxyHandleMaterial = 2,
	};

	struct ProxyHandle
	{
		std::uint32_t kind{ kProxyHandleNone };
		std::uint32_t slot{ 0 };
		std::uint32_t generation{ 0 };
		bool operator==(const ProxyHandle&) const = default;
		bool valid() const { return kind != kProxyHandleNone && generation != 0; }
	};

	// Stable identity of one render-layer proxy.
	//  - |sceneEpoch|: RT copy generation; changes on scene swap / full rebuild.
	//  - |stableId|: GT-stable identity of the object (stable across frames).
	//  - |generation|: bumped whenever a stableId is deleted and recreated
	//    (no ABA: an old generation key can never come back).
	struct ProxyKey
	{
		Id sceneEpoch{ 0 };
		Id stableId{ 0 };
		Id generation{ 0 };
		bool operator==(const ProxyKey&) const = default;
		bool operator<(const ProxyKey& other) const
		{
			if (sceneEpoch != other.sceneEpoch) return sceneEpoch < other.sceneEpoch;
			if (stableId != other.stableId) return stableId < other.stableId;
			return generation < other.generation;
		}
	};

	struct ProxyKeyHash
	{
		std::size_t operator()(const ProxyKey& key) const noexcept
		{
			std::uint64_t h = 1469598103934665603ull;
			h = (h ^ key.sceneEpoch) * 1099511628211ull;
			h = (h ^ key.stableId) * 1099511628211ull;
			h = (h ^ key.generation) * 1099511628211ull;
			return static_cast<std::size_t>(h ^ (h >> 29));
		}
	};

	// Complete render-layer state of one scene object. Frozen copies of these
	// values are what the RT consumes; nothing here points back into GT.
	struct RenderProxy
	{
		ProxyKey key{};
		Id parentStableId{ 0 };        // 0 = root (outside the proxy set)
		Id parentGeneration{ 0 };
		glm::mat4 world{ 1.0f };
		glm::mat3 normal{ 1.0f };
		bool transformValid{ true };
		glm::vec3 boundsMin{ 0.0f };
		glm::vec3 boundsMax{ 0.0f };
		bool boundsValid{ false };
		ProxyHandle mesh{};
		std::uint64_t meshVersion{ 0 };
		ProxyHandle material{};
		std::uint64_t materialVersion{ 0 };
		std::uint32_t materialFlags{ 0 };
		std::uint8_t drawLayer{ 0 };
		bool blend{ false };
		bool castShadow{ true };
		bool projection{ true };
		std::uint64_t instancingBatchKey{ 0 };
		std::uint32_t traversalOrder{ 0 };
	};

	enum class ProxyChangeKind : std::uint8_t
	{
		Create = 0,
		Update = 1,
		Remove = 2,
	};

	// One change in a SceneDelta batch.
	//  - Create: |mask| must be kAllRenderProxyFields; |value| is the complete
	//    proxy (key included).
	//  - Update: |mask| names the fields carried by |value|; unmasked fields
	//    are ignored (a field appears at most once because the mask is a set).
	//  - Remove: |mask| must be 0; |value| is ignored.
	struct ProxyChange
	{
		ProxyChangeKind kind{ ProxyChangeKind::Update };
		ProxyKey key{};
		std::uint32_t mask{ 0 };
		RenderProxy value{};
	};

	// One publication batch (C03 "SceneDelta").
	//  - full: baseSeq == 0, nextSeq == 1, publicationSeq == 1, creates only.
	//  - delta: baseSeq == applied seq, nextSeq == baseSeq + 1 == publicationSeq.
	struct SceneDelta
	{
		Id sceneEpoch{ 0 };
		Id frameId{ 0 };
		Id publicationSeq{ 0 };
		Id baseSeq{ 0 };
		Id nextSeq{ 0 };
		bool full{ false };
		std::vector<ProxyChange> changes;
	};

	// ---- View data (C03 "ViewData") ----

	enum class ProjectionKind : std::uint8_t
	{
		Perspective = 0,
		Orthographic = 1,
	};

	struct ViewCameraData
	{
		Id viewId{ 0 };
		glm::mat4 view{ 1.0f };
		glm::mat4 projection{ 1.0f };
		glm::vec3 eyeWorld{ 0.0f };
		glm::vec3 forwardWorld{ 0.0f, 0.0f, -1.0f };
		glm::vec3 upWorld{ 0.0f, 1.0f, 0.0f };
		float nearPlane{ 0.1f };
		float farPlane{ 100.0f };
		ProjectionKind projectionKind{ ProjectionKind::Perspective };
		float fovY{ 0.0f };
		int pixelX{ 0 };
		int pixelY{ 0 };
		int pixelWidth{ 1280 };
		int pixelHeight{ 720 };
		Id cameraVersion{ 0 };
	};

	struct DirectionalLightData
	{
		glm::vec3 direction{ 0.0f, -1.0f, 0.0f };
		glm::vec3 color{ 1.0f };
		float intensity{ 1.0f };
		bool castShadow{ true };
		glm::mat4 shadowViewProjection{ 1.0f };
		float shadowDepthBias{ 0.0f };
		Id shadowConfigVersion{ 0 };
	};

	struct AmbientLightData
	{
		glm::vec3 color{ 1.0f };
		float intensity{ 0.0f };
	};

	struct SpotLightData
	{
		glm::vec3 position{ 0.0f };
		glm::vec3 direction{ 0.0f, -1.0f, 0.0f };
		glm::vec3 color{ 1.0f };
		float intensity{ 0.0f };
		float innerAngle{ 0.0f };
		float outerAngle{ 0.0f };
	};

	struct PointLightData
	{
		glm::vec3 position{ 0.0f };
		glm::vec3 color{ 1.0f };
		float intensity{ 0.0f };
	};

	struct PostProcessData
	{
		float exposure{ 1.0f };
		int toneMappingMode{ 0 };
		bool bloomEnabled{ true };
		float bloomThreshold{ 1.0f };
		float bloomIntensity{ 0.04f };
		int bloomIterations{ 6 };
		Id settingsVersion{ 0 };
		Id passConfigVersion{ 0 };
	};

	struct ViewData
	{
		ViewCameraData camera{};
		DirectionalLightData primaryDirectionalLight{};
		AmbientLightData ambientLight{};
		bool spotLightPresent{ false };
		SpotLightData spotLight{};
		std::vector<PointLightData> pointLights;
		PostProcessData postProcess{};
	};

	// ---- FrameBlocks (C03 "FrameBlocks"): frozen shared blocks ----

	// One frozen read-only block (e.g. UI panel text, frozen VFX block).
	struct FrozenBlock
	{
		std::string name;
		std::string text;
		std::uint64_t revision{ 0 };
	};

	// One frozen read-only instance source (e.g. frozen VFX instance buffer).
	struct FrozenInstanceSource
	{
		std::string name;
		std::vector<glm::vec4> values;
		std::uint64_t revision{ 0 };
	};

	// One frozen value that still needs to be uploaded by the render thread.
	struct FrozenUploadValue
	{
		std::string name;
		std::uint64_t value{ 0 };
		std::uint64_t revision{ 0 };
	};

	struct FrameBlocks
	{
		double worldTimeSeconds{ 0.0 };
		std::uint64_t timeTick{ 0 };
		Id worldRevision{ 0 };
		std::vector<FrozenBlock> blocks;
		std::vector<FrozenInstanceSource> instances;
		std::vector<FrozenUploadValue> uploads;
		std::vector<std::string> opaqueExtraProxies;
		std::string capturePath;   // empty = no capture request
	};

	// A frozen frame. M7 (C09): the packet is move-only at the type level so a
	// handed-off frame can never be duplicated or accidentally still owned by
	// GT; verification code that needs an independent copy uses
	// cloneFramePacket() explicitly. |blocks| is a frozen shared block: the
	// packet is its last owner once it leaves GT.
	struct FramePacket
	{
		FramePacket() = default;
		~FramePacket() = default;
		FramePacket(const FramePacket&) = delete;
		FramePacket& operator=(const FramePacket&) = delete;
		FramePacket(FramePacket&&) noexcept = default;
		FramePacket& operator=(FramePacket&&) noexcept = default;

		FrameHeader header{};
		std::vector<ViewData> views;
		std::shared_ptr<const FrameBlocks> blocks;
		SceneDelta scene;
		std::uint64_t digest{ 0 };
	};

	// Explicit deep copy of a frozen packet (verification/tests only; the
	// exchange itself never copies a packet). |blocks| stays shared because
	// FrameBlocks is immutable; every other member is copied by value.
	inline FramePacket cloneFramePacket(const FramePacket& source)
	{
		FramePacket copy;
		copy.header = source.header;
		copy.views = source.views;
		copy.blocks = source.blocks;
		copy.scene = source.scene;
		copy.digest = source.digest;
		return copy;
	}

	// ---- Header-only digest helpers (FNV-1a 64 over the frozen values) ----

	inline std::uint64_t packetDigestMix(std::uint64_t h, std::uint64_t v)
	{
		h ^= v;
		h *= 1099511628211ull;
		return h;
	}

	inline std::uint64_t packetHashFloat(std::uint64_t h, float v)
	{
		std::uint32_t bits = 0;
		std::memcpy(&bits, &v, sizeof(bits));
		return packetDigestMix(h, bits);
	}

	inline std::uint64_t packetHashDouble(std::uint64_t h, double v)
	{
		std::uint64_t bits = 0;
		std::memcpy(&bits, &v, sizeof(bits));
		return packetDigestMix(h, bits);
	}

	inline std::uint64_t packetHashVec3(std::uint64_t h, const glm::vec3& v)
	{
		h = packetHashFloat(h, v.x);
		h = packetHashFloat(h, v.y);
		return packetHashFloat(h, v.z);
	}

	inline std::uint64_t packetHashVec4(std::uint64_t h, const glm::vec4& v)
	{
		h = packetHashFloat(h, v.x);
		h = packetHashFloat(h, v.y);
		h = packetHashFloat(h, v.z);
		return packetHashFloat(h, v.w);
	}

	inline std::uint64_t packetHashMat3(std::uint64_t h, const glm::mat3& m)
	{
		for (int c = 0; c < 3; ++c)
			for (int r = 0; r < 3; ++r)
				h = packetHashFloat(h, m[c][r]);
		return h;
	}

	inline std::uint64_t packetHashMat4(std::uint64_t h, const glm::mat4& m)
	{
		for (int c = 0; c < 4; ++c)
			for (int r = 0; r < 4; ++r)
				h = packetHashFloat(h, m[c][r]);
		return h;
	}

	inline std::uint64_t packetHashString(std::uint64_t h, const std::string& text)
	{
		h = packetDigestMix(h, static_cast<std::uint64_t>(text.size()));
		for (unsigned char ch : text)
			h = packetDigestMix(h, static_cast<std::uint64_t>(ch));
		return h;
	}

	inline std::uint64_t packetDigestOfProxy(std::uint64_t h, const RenderProxy& p)
	{
		h = packetDigestMix(h, p.key.sceneEpoch);
		h = packetDigestMix(h, p.key.stableId);
		h = packetDigestMix(h, p.key.generation);
		h = packetDigestMix(h, p.parentStableId);
		h = packetDigestMix(h, p.parentGeneration);
		h = packetHashMat4(h, p.world);
		h = packetHashMat3(h, p.normal);
		h = packetDigestMix(h, p.transformValid ? 1u : 0u);
		h = packetHashVec3(h, p.boundsMin);
		h = packetHashVec3(h, p.boundsMax);
		h = packetDigestMix(h, p.boundsValid ? 1u : 0u);
		h = packetDigestMix(h, (static_cast<std::uint64_t>(p.mesh.kind) << 32) ^ (static_cast<std::uint64_t>(p.mesh.slot) << 16) ^ static_cast<std::uint64_t>(p.mesh.generation));
		h = packetDigestMix(h, p.meshVersion);
		h = packetDigestMix(h, (static_cast<std::uint64_t>(p.material.kind) << 32) ^ (static_cast<std::uint64_t>(p.material.slot) << 16) ^ static_cast<std::uint64_t>(p.material.generation));
		h = packetDigestMix(h, p.materialVersion);
		h = packetDigestMix(h, p.materialFlags);
		h = packetDigestMix(h, p.drawLayer);
		h = packetDigestMix(h, p.blend ? 1u : 0u);
		h = packetDigestMix(h, p.castShadow ? 1u : 0u);
		h = packetDigestMix(h, p.projection ? 1u : 0u);
		h = packetDigestMix(h, p.instancingBatchKey);
		h = packetDigestMix(h, p.traversalOrder);
		return h;
	}

	// Digest of a proxy list in traversal order (callers pass a list already
	// sorted by traversalOrder).
	inline std::uint64_t packetDigestOfProxyList(const std::vector<RenderProxy>& ordered)
	{
		std::uint64_t h = 1469598103934665603ull;
		h = packetDigestMix(h, static_cast<std::uint64_t>(ordered.size()));
		for (const RenderProxy& p : ordered)
			h = packetDigestOfProxy(h, p);
		return h;
	}

	inline std::uint64_t packetDigestOfChange(std::uint64_t h, const ProxyChange& change)
	{
		h = packetDigestMix(h, static_cast<std::uint64_t>(change.kind));
		h = packetDigestMix(h, change.key.sceneEpoch);
		h = packetDigestMix(h, change.key.stableId);
		h = packetDigestMix(h, change.key.generation);
		h = packetDigestMix(h, change.mask);
		h = packetDigestMix(h, static_cast<std::uint64_t>(change.value.boundsValid ? 1u : 0u));
		h = packetHashVec3(h, change.value.boundsMin);
		h = packetHashVec3(h, change.value.boundsMax);
		h = packetHashMat4(h, change.value.world);
		h = packetHashMat3(h, change.value.normal);
		h = packetDigestMix(h, change.value.transformValid ? 1u : 0u);
		h = packetDigestMix(h, (static_cast<std::uint64_t>(change.value.mesh.kind) << 32) ^ (static_cast<std::uint64_t>(change.value.mesh.slot) << 16) ^ static_cast<std::uint64_t>(change.value.mesh.generation));
		h = packetDigestMix(h, change.value.meshVersion);
		h = packetDigestMix(h, (static_cast<std::uint64_t>(change.value.material.kind) << 32) ^ (static_cast<std::uint64_t>(change.value.material.slot) << 16) ^ static_cast<std::uint64_t>(change.value.material.generation));
		h = packetDigestMix(h, change.value.materialVersion);
		h = packetDigestMix(h, change.value.materialFlags);
		h = packetDigestMix(h, change.value.drawLayer);
		h = packetDigestMix(h, change.value.blend ? 1u : 0u);
		h = packetDigestMix(h, change.value.castShadow ? 1u : 0u);
		h = packetDigestMix(h, change.value.projection ? 1u : 0u);
		h = packetDigestMix(h, change.value.instancingBatchKey);
		h = packetDigestMix(h, change.value.traversalOrder);
		h = packetDigestMix(h, change.value.parentStableId);
		return packetDigestMix(h, change.value.parentGeneration);
	}

	inline std::uint64_t packetDigestSceneInto(std::uint64_t h, const SceneDelta& delta)
	{
		h = packetDigestMix(h, delta.sceneEpoch);
		h = packetDigestMix(h, delta.frameId);
		h = packetDigestMix(h, delta.publicationSeq);
		h = packetDigestMix(h, delta.baseSeq);
		h = packetDigestMix(h, delta.nextSeq);
		h = packetDigestMix(h, delta.full ? 1u : 0u);
		h = packetDigestMix(h, static_cast<std::uint64_t>(delta.changes.size()));
		for (const ProxyChange& change : delta.changes)
			h = packetDigestOfChange(h, change);
		return h;
	}

	inline std::uint64_t packetDigestOfSceneDelta(const SceneDelta& delta)
	{
		return packetDigestSceneInto(1469598103934665603ull, delta);
	}

	inline std::uint64_t packetDigestOfView(std::uint64_t h, const ViewData& view)
	{
		const ViewCameraData& camera = view.camera;
		h = packetDigestMix(h, camera.viewId);
		h = packetHashMat4(h, camera.view);
		h = packetHashMat4(h, camera.projection);
		h = packetHashVec3(h, camera.eyeWorld);
		h = packetHashVec3(h, camera.forwardWorld);
		h = packetHashVec3(h, camera.upWorld);
		h = packetHashFloat(h, camera.nearPlane);
		h = packetHashFloat(h, camera.farPlane);
		h = packetDigestMix(h, static_cast<std::uint64_t>(camera.projectionKind));
		h = packetHashFloat(h, camera.fovY);
		h = packetDigestMix(h, static_cast<std::uint64_t>(camera.pixelX));
		h = packetDigestMix(h, static_cast<std::uint64_t>(camera.pixelY));
		h = packetDigestMix(h, static_cast<std::uint64_t>(camera.pixelWidth));
		h = packetDigestMix(h, static_cast<std::uint64_t>(camera.pixelHeight));
		h = packetDigestMix(h, camera.cameraVersion);
		h = packetHashVec3(h, view.primaryDirectionalLight.direction);
		h = packetHashVec3(h, view.primaryDirectionalLight.color);
		h = packetHashFloat(h, view.primaryDirectionalLight.intensity);
		h = packetDigestMix(h, view.primaryDirectionalLight.castShadow ? 1u : 0u);
		h = packetHashMat4(h, view.primaryDirectionalLight.shadowViewProjection);
		h = packetHashFloat(h, view.primaryDirectionalLight.shadowDepthBias);
		h = packetDigestMix(h, view.primaryDirectionalLight.shadowConfigVersion);
		h = packetHashVec3(h, view.ambientLight.color);
		h = packetHashFloat(h, view.ambientLight.intensity);
		h = packetDigestMix(h, view.spotLightPresent ? 1u : 0u);
		h = packetHashVec3(h, view.spotLight.position);
		h = packetHashVec3(h, view.spotLight.direction);
		h = packetHashVec3(h, view.spotLight.color);
		h = packetHashFloat(h, view.spotLight.intensity);
		h = packetHashFloat(h, view.spotLight.innerAngle);
		h = packetHashFloat(h, view.spotLight.outerAngle);
		h = packetDigestMix(h, static_cast<std::uint64_t>(view.pointLights.size()));
		for (const PointLightData& light : view.pointLights)
		{
			h = packetHashVec3(h, light.position);
			h = packetHashVec3(h, light.color);
			h = packetHashFloat(h, light.intensity);
		}
		h = packetHashFloat(h, view.postProcess.exposure);
		h = packetDigestMix(h, static_cast<std::uint64_t>(view.postProcess.toneMappingMode));
		h = packetDigestMix(h, view.postProcess.bloomEnabled ? 1u : 0u);
		h = packetHashFloat(h, view.postProcess.bloomThreshold);
		h = packetHashFloat(h, view.postProcess.bloomIntensity);
		h = packetDigestMix(h, static_cast<std::uint64_t>(view.postProcess.bloomIterations));
		h = packetDigestMix(h, view.postProcess.settingsVersion);
		h = packetDigestMix(h, view.postProcess.passConfigVersion);
		return h;
	}

	inline std::uint64_t packetDigestOfBlocks(const FrameBlocks& blocks)
	{
		std::uint64_t h = 1469598103934665603ull;
		h = packetHashDouble(h, blocks.worldTimeSeconds);
		h = packetDigestMix(h, blocks.timeTick);
		h = packetDigestMix(h, blocks.worldRevision);
		h = packetDigestMix(h, static_cast<std::uint64_t>(blocks.blocks.size()));
		for (const FrozenBlock& block : blocks.blocks)
		{
			h = packetHashString(h, block.name);
			h = packetHashString(h, block.text);
			h = packetDigestMix(h, block.revision);
		}
		h = packetDigestMix(h, static_cast<std::uint64_t>(blocks.instances.size()));
		for (const FrozenInstanceSource& source : blocks.instances)
		{
			h = packetHashString(h, source.name);
			h = packetDigestMix(h, source.revision);
			h = packetDigestMix(h, static_cast<std::uint64_t>(source.values.size()));
			for (const glm::vec4& value : source.values)
				h = packetHashVec4(h, value);
		}
		h = packetDigestMix(h, static_cast<std::uint64_t>(blocks.uploads.size()));
		for (const FrozenUploadValue& upload : blocks.uploads)
		{
			h = packetHashString(h, upload.name);
			h = packetDigestMix(h, upload.value);
			h = packetDigestMix(h, upload.revision);
		}
		h = packetDigestMix(h, static_cast<std::uint64_t>(blocks.opaqueExtraProxies.size()));
		for (const std::string& name : blocks.opaqueExtraProxies)
			h = packetHashString(h, name);
		h = packetHashString(h, blocks.capturePath);
		return h;
	}

	inline std::uint64_t packetDigestOfHeader(std::uint64_t h, const FrameHeader& header)
	{
		h = packetDigestMix(h, header.ticket.frameId);
		h = packetDigestMix(h, header.ticket.sceneEpoch);
		h = packetDigestMix(h, header.ticket.surfaceEpoch);
		h = packetDigestMix(h, header.ticket.publicationSeq);
		h = packetDigestMix(h, header.world.documentGeneration);
		h = packetDigestMix(h, header.world.stateRevision);
		h = packetDigestMix(h, header.world.operationSerial);
		h = packetDigestMix(h, header.world.projectionVersion);
		h = packetDigestMix(h, static_cast<std::uint64_t>(header.time.worldTime * 1000000.0 + 0.5));
		h = packetDigestMix(h, static_cast<std::uint64_t>(header.time.tick));
		h = packetDigestMix(h, static_cast<std::uint64_t>(header.time.sampleTime * 1000000.0 + 0.5));
		h = packetDigestMix(h, header.time.reset ? 1u : 0u);
		h = packetDigestMix(h, header.firstInput);
		h = packetDigestMix(h, header.lastInput);
		h = packetDigestMix(h, header.vfxGeneration);
		return packetDigestMix(h, header.previewToken);
	}

	// Full digest of a frozen packet: header + views + blocks + scene delta.
	inline std::uint64_t packetDigestOf(const FramePacket& packet)
	{
		std::uint64_t h = packetDigestOfHeader(1469598103934665603ull, packet.header);
		h = packetDigestMix(h, static_cast<std::uint64_t>(packet.views.size()));
		for (const ViewData& view : packet.views)
			h = packetDigestOfView(h, view);
		h = packetDigestMix(h, packet.blocks ? packetDigestOfBlocks(*packet.blocks) : 0ull);
		return packetDigestSceneInto(h, packet.scene);
	}

	inline bool packetDigestOfSceneEqual(const FramePacket& packet, std::uint64_t sceneDeltaDigest)
	{
		return packetDigestOfSceneDelta(packet.scene) == sceneDeltaDigest;
	}
}
