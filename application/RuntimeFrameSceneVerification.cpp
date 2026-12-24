// M3 / F5-6 T07-T09 verification: scene freeze, incremental delta and idle
// frames driven end to end through the real M3 pipeline:
//
//   ExtractionInput -> RuntimeFrameExtraction::freeze -> publication ticket ->
//   PublicationStub -> RenderScene::apply
//
// Pure CPU: no window, no GL context, no engine startup. Evidence goes to
// stdout as FrameSubcheck / FrameSceneStats / FrameSceneLegacyCounters /
// FrameCheck lines (see RuntimeFrameSceneVerification.h).

#include "RuntimeFrameSceneVerification.h"

#include "RuntimeFrameExtraction.h"
#include "../engine/frame/FramePacket.h"
#include "../renderer/scene/RenderScene.h"
#include "../tools/editor/EditorDocument.h"
#include "../tools/sceneSetup/WorldSceneBuilder.h"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace GL_RUNTIME
{
	namespace
	{
		using namespace GL_FRAME;

		// ---- small reporting helpers ------------------------------------

		template <typename... Args>
		std::string text(Args&&... args)
		{
			std::ostringstream out;
			(out << ... << args);
			return out.str();
		}

		std::string hex64(std::uint64_t value)
		{
			std::ostringstream out;
			out << std::hex << value;
			return out.str();
		}

		// One-line observed payload: no whitespace and no control characters so
		// the evidence parser can treat it as a single token.
		std::string sanitizeObserved(const std::string& raw)
		{
			std::string out;
			out.reserve(raw.size());
			for (const char c : raw)
			{
				const unsigned char u = static_cast<unsigned char>(c);
				if (u <= 0x20u || u == 0x7Fu)
					out.push_back('_');
				else
					out.push_back(c);
			}
			if (out.empty())
				out = "-";
			if (out.size() > 360)
			{
				out.resize(357);
				out += "...";
			}
			return out;
		}

		constexpr std::uint32_t fieldMask(RenderProxyField field)
		{
			return static_cast<std::uint32_t>(field);
		}

		constexpr std::uint32_t kMaskTransform = fieldMask(RenderProxyField::Transform);
		constexpr std::uint32_t kMaskBounds = fieldMask(RenderProxyField::Bounds);
		constexpr std::uint32_t kMaskMesh = fieldMask(RenderProxyField::Mesh);
		constexpr std::uint32_t kMaskMaterial = fieldMask(RenderProxyField::Material);

		struct SubcheckLog
		{
			std::string caseId;
			bool allPassed{ true };
			int count{ 0 };

			bool add(const std::string& name, bool passed, const std::string& observed)
			{
				std::cout << "FrameSubcheck id=" << caseId << " sub=" << name
					<< " passed=" << (passed ? "yes" : "no")
					<< " observed=" << sanitizeObserved(observed) << std::endl;
				++count;
				allPassed = allPassed && passed;
				return passed;
			}
		};

		void emitFrameCheck(const SubcheckLog& log, const char* checkCase)
		{
			const bool passed = log.count > 0 && log.allPassed;
			std::cout << "FrameCheck id=" << log.caseId << " case=" << checkCase
				<< " execution=single passed=" << (passed ? "yes" : "no") << std::endl;
		}

		// Legacy V15 paths must stay untouched by the M3 scene path: world
		// projection staging/publish/version and EditorDocument full exports all
		// stay at zero. Reads the real counters (no world is staged here).
		bool legacyCountersZero(std::string* observed)
		{
			GL_EDITOR::EditorDocument document(nullptr, nullptr);
			const std::uint64_t worldStage = GL_SCENE::worldProjectionStageCount();
			const std::uint64_t worldPublish = GL_SCENE::worldProjectionPublishCount();
			const std::uint64_t worldVersion = GL_SCENE::worldProjectionVersion();
			const std::uint64_t docFullExport = document.fullExportCount();
			if (observed != nullptr)
				*observed = text("worldStage=", worldStage, ",worldPublish=", worldPublish,
					",worldVersion=", worldVersion, ",docFullExport=", docFullExport);
			return worldStage == 0 && worldPublish == 0 && worldVersion == 0 && docFullExport == 0;
		}

		// ---- synthetic GT projection ------------------------------------

		ProxyHandle meshHandle(std::uint32_t slot, std::uint32_t generation = 1)
		{
			return ProxyHandle{ kProxyHandleMesh, slot, generation };
		}

		ProxyHandle materialHandle(std::uint32_t slot, std::uint32_t generation = 1)
		{
			return ProxyHandle{ kProxyHandleMaterial, slot, generation };
		}

		struct NodeSpec
		{
			Id stableId{ 0 };
			Id parent{ 0 };
			Id generation{ 0 };        // 0 = let extraction assign/keep
			glm::mat4 local{ 1.0f };
			ProxyHandle mesh{};
			std::uint64_t meshVersion{ 1 };
			ProxyHandle material{};
			std::uint64_t materialVersion{ 1 };
			std::uint32_t materialFlags{ 1 };
			std::uint8_t drawLayer{ 0 };
			bool blend{ false };
			bool castShadow{ true };
			bool projection{ true };
			std::uint64_t instancingBatchKey{ 0 };
			bool boundsValid{ true };
		};

		glm::mat4 translateOf(float x, float y, float z)
		{
			return glm::translate(glm::mat4(1.0f), glm::vec3(x, y, z));
		}

		glm::mat4 worldOf(const std::vector<NodeSpec>& list, Id stableId)
		{
			for (const NodeSpec& node : list)
			{
				if (node.stableId != stableId)
					continue;
				if (node.parent == 0)
					return node.local;
				return worldOf(list, node.parent) * node.local;
			}
			return glm::mat4(1.0f);
		}

		glm::mat3 normalOf(const glm::mat4& world)
		{
			return glm::transpose(glm::inverse(glm::mat3(world)));
		}

		bool nearMat4(const glm::mat4& a, const glm::mat4& b, float epsilon = 1e-4f)
		{
			for (int c = 0; c < 4; ++c)
				for (int r = 0; r < 4; ++r)
					if (std::fabs(a[c][r] - b[c][r]) > epsilon)
						return false;
			return true;
		}

		bool nearMat3(const glm::mat3& a, const glm::mat3& b, float epsilon = 1e-4f)
		{
			for (int c = 0; c < 3; ++c)
				for (int r = 0; r < 3; ++r)
					if (std::fabs(a[c][r] - b[c][r]) > epsilon)
						return false;
			return true;
		}

		bool nearVec3(const glm::vec3& a, const glm::vec3& b, float epsilon = 1e-5f)
		{
			return std::fabs(a.x - b.x) <= epsilon && std::fabs(a.y - b.y) <= epsilon && std::fabs(a.z - b.z) <= epsilon;
		}

		bool nearVec4(const glm::vec4& a, const glm::vec4& b, float epsilon = 1e-5f)
		{
			return nearVec3(glm::vec3(a), glm::vec3(b), epsilon) && std::fabs(a.w - b.w) <= epsilon;
		}

		bool sameWorld(const RenderProxy& proxy, const std::vector<NodeSpec>& list, Id stableId)
		{
			const glm::mat4 expected = worldOf(list, stableId);
			return nearMat4(proxy.world, expected) && nearMat3(proxy.normal, normalOf(expected));
		}

		std::vector<ProjectedNode> buildNodes(const std::vector<NodeSpec>& specs)
		{
			const std::size_t count = specs.size();
			std::vector<ProjectedNode> nodes;
			nodes.reserve(count);
			for (std::size_t i = 0; i < count; ++i)
			{
				const NodeSpec& spec = specs[i];
				glm::mat4 parentWorld(1.0f);
				Id parentGeneration = 0;
				if (spec.parent != 0)
				{
					for (std::size_t j = 0; j < i; ++j)
					{
						if (specs[j].stableId != spec.parent)
							continue;
						parentWorld = worldOf(specs, spec.parent);
						parentGeneration = specs[j].generation != 0 ? specs[j].generation : 1;
						break;
					}
				}
				const glm::mat4 world = parentWorld * spec.local;
				ProjectedNode node;
				node.stableId = spec.stableId;
				node.parentStableId = spec.parent;
				node.parentGeneration = parentGeneration;
				node.generation = spec.generation;
				node.world = world;
				node.normal = normalOf(world);
				node.transformValid = true;
				const glm::vec3 center(world[3]);
				node.boundsMin = spec.boundsValid ? center - glm::vec3(1.0f) : glm::vec3(0.0f);
				node.boundsMax = spec.boundsValid ? center + glm::vec3(1.0f) : glm::vec3(0.0f);
				node.boundsValid = spec.boundsValid;
				node.mesh = spec.mesh;
				node.meshVersion = spec.meshVersion;
				node.material = spec.material;
				node.materialVersion = spec.materialVersion;
				node.materialFlags = spec.materialFlags;
				node.drawLayer = spec.drawLayer;
				node.blend = spec.blend;
				node.castShadow = spec.castShadow;
				node.projection = spec.projection;
				node.instancingBatchKey = spec.instancingBatchKey;
				nodes.push_back(node);
			}
			return nodes;
		}

		ViewData makeViewV1()
		{
			ViewData view;
			view.camera.viewId = 7;
			view.camera.eyeWorld = glm::vec3(2.0f, 3.0f, 5.0f);
			view.camera.forwardWorld = glm::normalize(glm::vec3(-0.3f, -0.35f, -1.0f));
			view.camera.upWorld = glm::vec3(0.0f, 1.0f, 0.0f);
			view.camera.view = glm::lookAt(view.camera.eyeWorld, view.camera.eyeWorld + view.camera.forwardWorld, view.camera.upWorld);
			view.camera.fovY = 60.0f;
			view.camera.projection = glm::perspective(glm::radians(view.camera.fovY), 16.0f / 9.0f, 0.1f, 500.0f);
			view.camera.nearPlane = 0.1f;
			view.camera.farPlane = 500.0f;
			view.camera.projectionKind = ProjectionKind::Perspective;
			view.camera.pixelX = 0;
			view.camera.pixelY = 0;
			view.camera.pixelWidth = 1280;
			view.camera.pixelHeight = 720;
			view.camera.cameraVersion = 3;
			view.primaryDirectionalLight.direction = glm::normalize(glm::vec3(-0.5f, -1.0f, -0.25f));
			view.primaryDirectionalLight.color = glm::vec3(1.0f, 0.98f, 0.95f);
			view.primaryDirectionalLight.intensity = 1.2f;
			view.primaryDirectionalLight.castShadow = true;
			view.primaryDirectionalLight.shadowViewProjection =
				glm::translate(glm::mat4(1.0f), glm::vec3(0.5f, 0.5f, 0.5f)) * glm::scale(glm::mat4(1.0f), glm::vec3(0.1f, 0.1f, 0.1f));
			view.primaryDirectionalLight.shadowDepthBias = 0.001f;
			view.primaryDirectionalLight.shadowConfigVersion = 2;
			view.ambientLight.color = glm::vec3(0.25f, 0.27f, 0.3f);
			view.ambientLight.intensity = 0.2f;
			view.spotLightPresent = true;
			view.spotLight.position = glm::vec3(0.0f, 6.0f, 0.0f);
			view.spotLight.direction = glm::vec3(0.0f, -1.0f, 0.0f);
			view.spotLight.color = glm::vec3(1.0f, 0.9f, 0.8f);
			view.spotLight.intensity = 2.0f;
			view.spotLight.innerAngle = 0.3f;
			view.spotLight.outerAngle = 0.5f;
			PointLightData point;
			point.position = glm::vec3(1.0f, 2.0f, 3.0f);
			point.color = glm::vec3(1.0f, 0.5f, 0.25f);
			point.intensity = 2.5f;
			view.pointLights.push_back(point);
			view.postProcess.exposure = 1.0f;
			view.postProcess.toneMappingMode = 1;
			view.postProcess.bloomEnabled = true;
			view.postProcess.bloomThreshold = 0.9f;
			view.postProcess.bloomIntensity = 0.05f;
			view.postProcess.bloomIterations = 5;
			view.postProcess.settingsVersion = 4;
			view.postProcess.passConfigVersion = 6;
			return view;
		}

		FrameBlocks makeBlocksV1(Id worldRevision)
		{
			FrameBlocks blocks;
			blocks.worldTimeSeconds = 10.0 + static_cast<double>(worldRevision) * 0.5;
			blocks.timeTick = worldRevision * 10;
			blocks.worldRevision = worldRevision;
			blocks.blocks.push_back(FrozenBlock{ "status", "v1 ready", 1 });
			FrozenInstanceSource instance;
			instance.name = "highlight";
			instance.values.push_back(glm::vec4(1.0f, 0.5f, 0.25f, 1.0f));
			instance.revision = 3;
			blocks.instances.push_back(instance);
			blocks.uploads.push_back(FrozenUploadValue{ "exposureBias", 7, 1 });
			blocks.opaqueExtraProxies.push_back("capture/aux");
			blocks.capturePath = "captures/v1";
			return blocks;
		}

		ExtractionInput buildSceneInput(const std::vector<NodeSpec>& specs, Id sceneEpoch, Id worldGeneration, Id worldRevision)
		{
			ExtractionInput input;
			input.sceneEpoch = sceneEpoch;
			input.surfaceEpoch = sceneEpoch;
			input.worldStamp = Stamp{ worldGeneration, worldRevision, worldRevision + 1, worldRevision + 2 };
			input.time.sampledAt = static_cast<Ns>(1000000000) + static_cast<Ns>(worldRevision) * 16000000;
			input.time.rawElapsed = static_cast<Ns>(worldRevision) * 16000000;
			input.time.gameDt = 1.0 / 60.0;
			input.time.worldTime = 10.0 + static_cast<double>(worldRevision) * 0.5;
			input.time.sampleTime = input.time.worldTime + 0.25;
			input.time.tick = static_cast<std::int64_t>(worldRevision) * 10;
			input.time.paused = false;
			input.time.clamped = false;
			input.time.reset = false;
			input.time.anomaly = false;
			input.firstInput = sceneEpoch * 100 + worldRevision;
			input.lastInput = input.firstInput + 1;
			input.vfxGeneration = sceneEpoch * 10 + worldRevision + 2;
			input.previewToken = sceneEpoch * 10 + worldRevision + 4;
			input.nodes = buildNodes(specs);
			input.views.push_back(makeViewV1());
			input.blocks = makeBlocksV1(worldRevision);
			return input;
		}

		// All node-local edits of T07 "v2": shared material bump, node 2 moved
		// and re-meshed. Everything else keeps its value.
		std::vector<NodeSpec> makeT07SpecsV2(const std::vector<NodeSpec>& v1)
		{
			std::vector<NodeSpec> v2 = v1;
			for (NodeSpec& node : v2)
			{
				if (node.material.slot == 1)
				{
					node.materialVersion = 2;
					node.materialFlags = 3;
				}
				if (node.stableId == 2)
				{
					node.local = translateOf(3.0f, 0.0f, 0.0f);
					node.mesh = meshHandle(4, 2);
					node.meshVersion = 2;
				}
			}
			return v2;
		}

		// Payload edits of T07 "v2": camera, lights, post-process, blocks and
		// header inputs all change (so a new packet has much more than proxies).
		void applyT07PayloadV2(ExtractionInput& input)
		{
			ViewData& view = input.views[0];
			ViewCameraData& camera = view.camera;
			camera.eyeWorld = glm::vec3(3.5f, 3.25f, 5.0f);
			camera.forwardWorld = glm::normalize(glm::vec3(-0.5f, -0.4f, -1.0f));
			camera.upWorld = glm::vec3(0.0f, 1.0f, 0.0f);
			camera.view = glm::lookAt(camera.eyeWorld, camera.eyeWorld + camera.forwardWorld, camera.upWorld);
			camera.fovY = 72.0f;
			camera.nearPlane = 0.2f;
			camera.farPlane = 600.0f;
			camera.projection = glm::perspective(glm::radians(camera.fovY), 16.0f / 9.0f, camera.nearPlane, camera.farPlane);
			camera.pixelWidth = 1920;
			camera.pixelHeight = 1080;
			camera.cameraVersion = 4;
			view.primaryDirectionalLight.direction = glm::normalize(glm::vec3(-0.4f, -0.8f, -0.3f));
			view.primaryDirectionalLight.color = glm::vec3(1.0f, 0.95f, 0.85f);
			view.primaryDirectionalLight.intensity = 1.6f;
			view.primaryDirectionalLight.castShadow = false;
			view.primaryDirectionalLight.shadowViewProjection =
				glm::translate(glm::mat4(1.0f), glm::vec3(-0.25f, 0.1f, 0.2f)) * glm::scale(glm::mat4(1.0f), glm::vec3(0.2f, 0.2f, 0.2f));
			view.primaryDirectionalLight.shadowDepthBias = 0.002f;
			view.primaryDirectionalLight.shadowConfigVersion = 3;
			view.ambientLight.color = glm::vec3(0.3f, 0.32f, 0.36f);
			view.ambientLight.intensity = 0.35f;
			view.spotLight.position = glm::vec3(1.0f, 7.0f, 0.0f);
			view.spotLight.direction = glm::vec3(0.1f, -1.0f, 0.0f);
			view.spotLight.color = glm::vec3(1.0f, 0.85f, 0.7f);
			view.spotLight.intensity = 2.5f;
			view.spotLight.innerAngle = 0.35f;
			view.spotLight.outerAngle = 0.55f;
			view.pointLights[0].position = glm::vec3(4.0f, 5.0f, 6.0f);
			view.pointLights[0].color = glm::vec3(0.6f, 0.8f, 1.0f);
			view.pointLights[0].intensity = 3.5f;
			PointLightData second;
			second.position = glm::vec3(7.0f, 8.0f, 9.0f);
			second.color = glm::vec3(0.4f, 0.5f, 0.6f);
			second.intensity = 1.25f;
			view.pointLights.push_back(second);
			view.postProcess.exposure = 1.25f;
			view.postProcess.toneMappingMode = 2;
			view.postProcess.bloomEnabled = false;
			view.postProcess.bloomThreshold = 0.75f;
			view.postProcess.bloomIntensity = 0.08f;
			view.postProcess.bloomIterations = 7;
			view.postProcess.settingsVersion = 5;
			view.postProcess.passConfigVersion = 7;
			FrameBlocks& blocks = input.blocks;
			blocks.worldTimeSeconds = input.time.worldTime;
			blocks.timeTick = static_cast<std::uint64_t>(input.time.tick);
			blocks.worldRevision = input.worldStamp.stateRevision * 10 + 1;
			blocks.blocks.clear();
			blocks.blocks.push_back(FrozenBlock{ "status", "v2 edited", 2 });
			blocks.blocks.push_back(FrozenBlock{ "overlay", "hud v2 / 60 fps", 2 });
			blocks.instances.clear();
			FrozenInstanceSource instance;
			instance.name = "highlight";
			instance.values.push_back(glm::vec4(0.5f, 0.25f, 0.125f, 1.0f));
			instance.values.push_back(glm::vec4(0.25f, 0.5f, 0.75f, 1.0f));
			instance.revision = 5;
			blocks.instances.push_back(instance);
			blocks.uploads.clear();
			blocks.uploads.push_back(FrozenUploadValue{ "exposureBias", 9, 2 });
			blocks.uploads.push_back(FrozenUploadValue{ "frameFlag", 3, 4 });
			blocks.opaqueExtraProxies.clear();
			blocks.opaqueExtraProxies.push_back("capture/aux");
			blocks.opaqueExtraProxies.push_back("capture/extra");
			blocks.capturePath = "captures/v2";
		}

		// "v2" of T07 is the v1 source mutated in place: v1 node set (5 nodes),
		// all payload/header fields rewritten.
		ExtractionInput makeT07InputV2(const std::vector<NodeSpec>& v1)
		{
			ExtractionInput input = buildSceneInput(v1, 1, 10, 1);
			input.nodes = buildNodes(makeT07SpecsV2(v1));
			input.worldStamp = Stamp{ 11, 2, 3, 4 };
			input.time.sampledAt = static_cast<Ns>(1016000000);
			input.time.rawElapsed = 32000000;
			input.time.gameDt = 1.0 / 60.0;
			input.time.worldTime = 11.0;
			input.time.sampleTime = 11.25;
			input.time.tick = 20;
			input.firstInput = 102;
			input.lastInput = 103;
			input.vfxGeneration = 14;
			input.previewToken = 16;
			applyT07PayloadV2(input);
			return input;
		}

		// Names of the ViewData fields that differ between two views.
		std::string diffViewFields(const ViewData& a, const ViewData& b)
		{
			std::string diff;
			auto add = [&diff](const char* name)
			{
				if (!diff.empty())
					diff += "+";
				diff += name;
			};
			if (a.camera.viewId != b.camera.viewId) add("camera.viewId");
			if (!nearMat4(a.camera.view, b.camera.view)) add("camera.view");
			if (!nearMat4(a.camera.projection, b.camera.projection)) add("camera.projection");
			if (!nearVec3(a.camera.eyeWorld, b.camera.eyeWorld)) add("camera.eyeWorld");
			if (!nearVec3(a.camera.forwardWorld, b.camera.forwardWorld)) add("camera.forwardWorld");
			if (!nearVec3(a.camera.upWorld, b.camera.upWorld)) add("camera.upWorld");
			if (a.camera.nearPlane != b.camera.nearPlane) add("camera.nearPlane");
			if (a.camera.farPlane != b.camera.farPlane) add("camera.farPlane");
			if (a.camera.projectionKind != b.camera.projectionKind) add("camera.projectionKind");
			if (a.camera.fovY != b.camera.fovY) add("camera.fovY");
			if (a.camera.pixelX != b.camera.pixelX) add("camera.pixelX");
			if (a.camera.pixelY != b.camera.pixelY) add("camera.pixelY");
			if (a.camera.pixelWidth != b.camera.pixelWidth) add("camera.pixelWidth");
			if (a.camera.pixelHeight != b.camera.pixelHeight) add("camera.pixelHeight");
			if (a.camera.cameraVersion != b.camera.cameraVersion) add("camera.cameraVersion");
			const DirectionalLightData& la = a.primaryDirectionalLight;
			const DirectionalLightData& lb = b.primaryDirectionalLight;
			if (!nearVec3(la.direction, lb.direction)) add("light.direction");
			if (!nearVec3(la.color, lb.color)) add("light.color");
			if (la.intensity != lb.intensity) add("light.intensity");
			if (la.castShadow != lb.castShadow) add("light.castShadow");
			if (!nearMat4(la.shadowViewProjection, lb.shadowViewProjection)) add("light.shadowViewProjection");
			if (la.shadowDepthBias != lb.shadowDepthBias) add("light.shadowDepthBias");
			if (la.shadowConfigVersion != lb.shadowConfigVersion) add("light.shadowConfigVersion");
			if (!nearVec3(a.ambientLight.color, b.ambientLight.color)) add("ambient.color");
			if (a.ambientLight.intensity != b.ambientLight.intensity) add("ambient.intensity");
			if (a.spotLightPresent != b.spotLightPresent) add("spotPresent");
			if (!nearVec3(a.spotLight.position, b.spotLight.position)) add("spot.position");
			if (!nearVec3(a.spotLight.direction, b.spotLight.direction)) add("spot.direction");
			if (!nearVec3(a.spotLight.color, b.spotLight.color)) add("spot.color");
			if (a.spotLight.intensity != b.spotLight.intensity) add("spot.intensity");
			if (a.spotLight.innerAngle != b.spotLight.innerAngle) add("spot.innerAngle");
			if (a.spotLight.outerAngle != b.spotLight.outerAngle) add("spot.outerAngle");
			if (a.pointLights.size() != b.pointLights.size())
				add("pointLights.size");
			else
			{
				for (std::size_t i = 0; i < a.pointLights.size(); ++i)
				{
					const PointLightData& pa = a.pointLights[i];
					const PointLightData& pb = b.pointLights[i];
					if (!nearVec3(pa.position, pb.position)) add(text("point[", i, "].position").c_str());
					if (!nearVec3(pa.color, pb.color)) add(text("point[", i, "].color").c_str());
					if (pa.intensity != pb.intensity) add(text("point[", i, "].intensity").c_str());
				}
			}
			if (a.postProcess.exposure != b.postProcess.exposure) add("post.exposure");
			if (a.postProcess.toneMappingMode != b.postProcess.toneMappingMode) add("post.toneMappingMode");
			if (a.postProcess.bloomEnabled != b.postProcess.bloomEnabled) add("post.bloomEnabled");
			if (a.postProcess.bloomThreshold != b.postProcess.bloomThreshold) add("post.bloomThreshold");
			if (a.postProcess.bloomIntensity != b.postProcess.bloomIntensity) add("post.bloomIntensity");
			if (a.postProcess.bloomIterations != b.postProcess.bloomIterations) add("post.bloomIterations");
			if (a.postProcess.settingsVersion != b.postProcess.settingsVersion) add("post.settingsVersion");
			if (a.postProcess.passConfigVersion != b.postProcess.passConfigVersion) add("post.passConfigVersion");
			return diff;
		}

		// ---- T07 scene/freeze -------------------------------------------

		std::vector<NodeSpec> makeT07SpecsV1()
		{
			std::vector<NodeSpec> specs;
			{
				NodeSpec node;
				node.stableId = 1;
				node.local = translateOf(0.0f, 0.0f, 0.0f);
				node.mesh = meshHandle(1);
				node.material = materialHandle(1);
				node.materialFlags = 1;
				node.instancingBatchKey = 11;
				specs.push_back(node);
			}
			{
				NodeSpec node;
				node.stableId = 2;
				node.parent = 1;
				node.local = translateOf(1.0f, 0.0f, 0.0f);
				node.mesh = meshHandle(2);
				node.material = materialHandle(1);
				node.materialFlags = 1;
				node.instancingBatchKey = 12;
				specs.push_back(node);
			}
			{
				NodeSpec node;
				node.stableId = 3;
				node.parent = 2;
				node.local = translateOf(2.0f, 0.0f, 0.0f);
				node.mesh = meshHandle(2);
				node.material = materialHandle(1);
				node.materialFlags = 1;
				node.instancingBatchKey = 13;
				specs.push_back(node);
			}
			{
				NodeSpec node;
				node.stableId = 4;
				node.local = translateOf(0.0f, 4.0f, 0.0f);
				node.mesh = meshHandle(3);
				node.material = materialHandle(2);
				node.materialFlags = 2;
				node.instancingBatchKey = 14;
				specs.push_back(node);
			}
			{
				NodeSpec node;
				node.stableId = 5;
				node.parent = 2;
				node.local = translateOf(0.0f, 0.0f, 2.0f);
				node.mesh = meshHandle(3);
				node.material = materialHandle(1);
				node.materialFlags = 1;
				node.instancingBatchKey = 15;
				specs.push_back(node);
			}
			for (NodeSpec& node : specs)
			{
				node.generation = 1;
				node.meshVersion = 1;
				node.materialVersion = 1;
			}
			return specs;
		}

		bool runSceneCaseFreeze()
		{
			SubcheckLog sub{ "T07" };
			const Id epoch = 1;
			const std::vector<NodeSpec> specsV1 = makeT07SpecsV1();
			const std::vector<NodeSpec> specsV2 = makeT07SpecsV2(specsV1);

			RuntimeFrameExtraction extraction;
			PublicationStub publication;
			RenderScene scene;

			// ---- frame 1: full freeze of the v1 projection ----------------
			ExtractionInput source = buildSceneInput(specsV1, epoch, 10, 1);
			const FrameBlocks* sourceBlocksAddress = &source.blocks;
			const PublicationStub::Reservation reservation1 = publication.tryBegin(epoch, 1);
			FramePacket packet1 = extraction.freeze(source, reservation1.ticket);
			const PublicationStub::Result publish1 = publication.publish(reservation1.ticket);
			const bool marked1 = extraction.markPublished(1);
			const RenderScene::ApplyStatus apply1 = scene.apply(packet1.scene);

			const std::uint64_t oldDigest = packetDigestOf(packet1);
			const std::uint64_t oldBlocksDigest = packetDigestOfBlocks(*packet1.blocks);
			const std::uint64_t oldSceneDigest = packetDigestOfSceneDelta(packet1.scene);
			const std::uint64_t oldHeaderDigest = packetDigestOfHeader(1469598103934665603ull, packet1.header);
			const bool oldDigestMatches = packet1.digest == oldDigest;

			std::optional<FramePacket> oldPacket;
			oldPacket.emplace(std::move(packet1));
			FramePacket& old = *oldPacket;

			// ---- single-field slice (separate extractor) ------------------
			// One camera field changes: the packet digest must change while the
			// header/blocks/scene-delta digests stay identical.
			{
				ExtractionInput sliceBase = buildSceneInput(specsV1, epoch, 10, 1);
				RuntimeFrameExtraction sliceExtraction;
				PublicationStub slicePublication;
				const PublicationStub::Reservation rs1 = slicePublication.tryBegin(epoch, 1);
				FramePacket ps1 = sliceExtraction.freeze(sliceBase, rs1.ticket);

				ExtractionInput sliceChanged = sliceBase;
				sliceChanged.views[0].camera.eyeWorld.x += 1.0f;
				FramePacket ps2 = sliceExtraction.freeze(sliceChanged, rs1.ticket);

				const std::uint64_t sliceSeed = 1469598103934665603ull;
				const std::string diff = diffViewFields(ps1.views[0], ps2.views[0]);
				const std::uint64_t viewDigest1 = packetDigestOfView(sliceSeed, ps1.views[0]);
				const std::uint64_t viewDigest2 = packetDigestOfView(sliceSeed, ps2.views[0]);
				const bool headerSame = packetDigestOfHeader(sliceSeed, ps1.header) == packetDigestOfHeader(sliceSeed, ps2.header);
				const bool blocksSame = packetDigestOfBlocks(*ps1.blocks) == packetDigestOfBlocks(*ps2.blocks);
				const bool sceneSame = packetDigestOfSceneDelta(ps1.scene) == packetDigestOfSceneDelta(ps2.scene);
				const bool sliceOk = ps1.digest == packetDigestOf(ps1) && ps2.digest == packetDigestOf(ps2)
					&& ps2.digest != ps1.digest
					&& diff == "camera.eyeWorld"
					&& viewDigest1 != viewDigest2
					&& headerSame && blocksSame && sceneSame
					&& ps1.scene.full && ps2.scene.full
					&& ps2.scene.changes.size() == 5
					&& ps2.scene.baseSeq == 0 && ps2.scene.nextSeq == 1
					&& ps2.scene.publicationSeq == 1 && ps2.scene.frameId == 1;
				// Stash for the new-packet subcheck.
				sub.add("single-field-slice", sliceOk, text("sliceDiff=", diff,
					",digestChanged=", (ps2.digest != ps1.digest ? "yes" : "no"),
					",headerDigestSame=", (headerSame ? "yes" : "no"),
					",viewDigestChanged=", (viewDigest1 != viewDigest2 ? "yes" : "no"),
					",blocksDigestSame=", (blocksSame ? "yes" : "no"),
					",sceneDeltaDigestSame=", (sceneSame ? "yes" : "no"),
					",sliceSceneChanges=", ps2.scene.changes.size()));
			}

			// ---- mutate the source in place to v2 -------------------------
			// (the old packet must not observe any of this)
			source.nodes = buildNodes(specsV2);
			source.worldStamp = Stamp{ 11, 2, 3, 4 };
			source.time.sampledAt = static_cast<Ns>(1016000000);
			source.time.rawElapsed = 32000000;
			source.time.worldTime = 11.0;
			source.time.sampleTime = 11.25;
			source.time.tick = 20;
			source.firstInput = 102;
			source.lastInput = 103;
			source.vfxGeneration = 14;
			source.previewToken = 16;
			applyT07PayloadV2(source);

			// ---- frozen-old-summary --------------------------------------
			{
				const std::uint64_t recomputed = packetDigestOf(old);
				const std::uint64_t recomputedBlocks = packetDigestOfBlocks(*old.blocks);
				const std::uint64_t recomputedScene = packetDigestOfSceneDelta(old.scene);
				const std::uint64_t recomputedHeader = packetDigestOfHeader(1469598103934665603ull, old.header);
				const ViewData& view = old.views[0];
				const bool cameraUnchanged = nearVec3(view.camera.eyeWorld, glm::vec3(2.0f, 3.0f, 5.0f))
					&& view.camera.fovY == 60.0f && view.camera.pixelWidth == 1280 && view.camera.cameraVersion == 3;
				const bool lightUnchanged = view.primaryDirectionalLight.intensity == 1.2f
					&& view.primaryDirectionalLight.castShadow == true
					&& view.ambientLight.intensity == 0.2f
					&& view.pointLights.size() == 1 && view.pointLights[0].intensity == 2.5f
					&& view.spotLight.intensity == 2.0f
					&& view.postProcess.exposure == 1.0f && view.postProcess.bloomIterations == 5;
				const FrameBlocks& blocks = *old.blocks;
				const bool blocksUnchanged = blocks.blocks.size() == 1
					&& blocks.blocks[0].text == "v1 ready" && blocks.blocks[0].revision == 1
					&& blocks.worldTimeSeconds == 10.5 && blocks.timeTick == 10
					&& blocks.worldRevision == 1
					&& blocks.instances.size() == 1 && blocks.instances[0].revision == 3
					&& blocks.uploads.size() == 1 && blocks.uploads[0].value == 7
					&& blocks.opaqueExtraProxies.size() == 1
					&& blocks.capturePath == "captures/v1";
				const FrameHeader& header = old.header;
				const bool headerUnchanged = header.time.worldTime == 10.5 && header.time.tick == 10
					&& header.world.documentGeneration == 10
					&& header.firstInput == 101 && header.lastInput == 102
					&& header.vfxGeneration == 13 && header.previewToken == 15;
				const RenderProxy* node2 = nullptr;
				const RenderProxy* node1 = nullptr;
				for (const ProxyChange& change : old.scene.changes)
				{
					if (change.value.key.stableId == 2)
						node2 = &change.value;
					if (change.value.key.stableId == 1)
						node1 = &change.value;
				}
				const bool proxiesUnchanged = old.scene.full && old.scene.changes.size() == 5
					&& node2 != nullptr && node2->meshVersion == 1 && node2->mesh.slot == 2
					&& node2->materialVersion == 1 && nearMat4(node2->world, translateOf(1.0f, 0.0f, 0.0f))
					&& node1 != nullptr && node1->material.slot == 1 && node1->materialFlags == 1;
				const bool ok = oldDigestMatches && old.digest == oldDigest
					&& recomputed == oldDigest && recomputedBlocks == oldBlocksDigest
					&& recomputedScene == oldSceneDigest && recomputedHeader == oldHeaderDigest
					&& cameraUnchanged && lightUnchanged && blocksUnchanged && headerUnchanged && proxiesUnchanged;
				sub.add("frozen-old-summary", ok, text("digestStable=", (recomputed == oldDigest ? "yes" : "no"),
					",digest=", hex64(oldDigest),
					",camera=2,3,5,fov60", (cameraUnchanged ? "" : ",cameraBAD"),
					",light=1.2/0.2/2.5", (lightUnchanged ? "" : ",lightBAD"),
					",blocks=v1_ready/rev1/worldRev1", (blocksUnchanged ? "" : ",blocksBAD"),
					",header=10.5/tick10/gen10/in101", (headerUnchanged ? "" : ",headerBAD"),
					",proxies=5gen1", (proxiesUnchanged ? "" : ",proxiesBAD")));
			}

			// ---- aliasing: the frozen packet owns a private copy of the input ----
			{
				const bool exclusive = old.blocks.use_count() == 1;
				const bool distinct = old.blocks.get() != sourceBlocksAddress;
				const std::weak_ptr<const FrameBlocks> weakBlocks = old.blocks;
				const bool alive = !weakBlocks.expired();
				const bool textKept = old.blocks->blocks.size() == 1 && old.blocks->blocks[0].text == "v1 ready"
					&& old.blocks->capturePath == "captures/v1";
				const bool digestKept = packetDigestOf(old) == oldDigest && packetDigestOfBlocks(*old.blocks) == oldBlocksDigest;
				const bool ok = exclusive && distinct && alive && textKept && digestKept;
				sub.add("aliasing", ok, text("blocksOwnerCount=", old.blocks.use_count(),
					",privateCopy=", (distinct ? "yes" : "no"),
					",text=v1_ready", (textKept ? "" : "_BAD"),
					",digestKept=", (digestKept ? "yes" : "no")));
			}

			// ---- deferred-release: one owner survives 3 scheduling slices ----
			{
				auto consume = [](const FramePacket& packet) -> std::string
				{
					const ViewData& view = packet.views[0];
					const RenderProxy& first = packet.scene.changes.empty() ? RenderProxy{} : packet.scene.changes[0].value;
					return text("digest=", hex64(packetDigestOf(packet)),
						"|blocks=", hex64(packetDigestOfBlocks(*packet.blocks)),
						"|text=", packet.blocks->blocks[0].text,
						"|capture=", packet.blocks->capturePath,
						"|eye=", view.camera.eyeWorld.x, ",", view.camera.eyeWorld.y, ",", view.camera.eyeWorld.z,
						"|fov=", view.camera.fovY,
						"|proxies=", packet.scene.changes.size(),
						"|firstWorldX=", first.world[3][0]);
				};
				const std::string first = consume(old);
				std::weak_ptr<const FrameBlocks> weakBlocks = old.blocks;
				std::optional<FramePacket> carried = std::move(oldPacket);
				for (int slice = 0; slice < 3; ++slice)
				{
					FramePacket next = std::move(*carried);
					carried.reset();
					carried.emplace(std::move(next));
				}
				const std::string second = consume(*carried);
				const bool alive = !weakBlocks.expired();
				carried.reset();
				oldPacket.reset();
				const bool released = weakBlocks.expired();
				const bool ok = first == second && alive && released;
				sub.add("deferred-release", ok, text("slices=3,firstSecondEqual=", (first == second ? "yes" : "no"),
					",aliveBeforeLastConsume=", (alive ? "yes" : "no"),
					",releasedAfterLastConsume=", (released ? "yes" : "no"),
					",signature=", first));
			}

			// ---- new-packet: the next freeze reflects every v2 value ----
			{
				const PublicationStub::Reservation reservation2 = publication.tryBegin(epoch, 2);
				FramePacket packet2 = extraction.freeze(source, reservation2.ticket);
				const PublicationStub::Result publish2 = publication.publish(reservation2.ticket);
				const bool marked2 = extraction.markPublished(2);
				const std::uint64_t blocksDigest2 = packetDigestOfBlocks(*packet2.blocks);
				const std::uint64_t headerDigest2 = packetDigestOfHeader(1469598103934665603ull, packet2.header);
				const bool packetFresh = packet2.digest == packetDigestOf(packet2)
					&& packet2.digest != oldDigest
					&& blocksDigest2 != oldBlocksDigest && headerDigest2 != oldHeaderDigest;

				const FrameHeader& header = packet2.header;
				const bool headerOk = header.time.worldTime == 11.0 && header.time.tick == 20
					&& header.world.documentGeneration == 11 && header.world.stateRevision == 2
					&& header.firstInput == 102 && header.lastInput == 103
					&& header.vfxGeneration == 14 && header.previewToken == 16
					&& header.ticket.frameId == 2 && header.ticket.sceneEpoch == 1
					&& header.ticket.publicationSeq == 2;
				const ViewData& view = packet2.views[0];
				const ViewCameraData& camera = view.camera;
				const bool cameraOk = nearVec3(camera.eyeWorld, glm::vec3(3.5f, 3.25f, 5.0f))
					&& camera.fovY == 72.0f && camera.nearPlane == 0.2f && camera.farPlane == 600.0f
					&& camera.pixelWidth == 1920 && camera.pixelHeight == 1080 && camera.cameraVersion == 4
					&& camera.viewId == 7;
				const bool lightsOk = nearVec3(view.primaryDirectionalLight.direction, glm::normalize(glm::vec3(-0.4f, -0.8f, -0.3f)))
					&& nearVec3(view.primaryDirectionalLight.color, glm::vec3(1.0f, 0.95f, 0.85f))
					&& view.primaryDirectionalLight.intensity == 1.6f
					&& view.primaryDirectionalLight.castShadow == false
					&& view.primaryDirectionalLight.shadowDepthBias == 0.002f
					&& view.primaryDirectionalLight.shadowConfigVersion == 3
					&& nearVec3(view.ambientLight.color, glm::vec3(0.3f, 0.32f, 0.36f))
					&& view.ambientLight.intensity == 0.35f
					&& view.spotLightPresent && view.spotLight.intensity == 2.5f
					&& nearVec3(view.spotLight.position, glm::vec3(1.0f, 7.0f, 0.0f))
					&& view.pointLights.size() == 2
					&& nearVec3(view.pointLights[0].position, glm::vec3(4.0f, 5.0f, 6.0f))
					&& view.pointLights[0].intensity == 3.5f
					&& view.pointLights[1].intensity == 1.25f;
				const bool postOk = view.postProcess.exposure == 1.25f
					&& view.postProcess.toneMappingMode == 2
					&& view.postProcess.bloomEnabled == false
					&& view.postProcess.bloomThreshold == 0.75f
					&& view.postProcess.bloomIntensity == 0.08f
					&& view.postProcess.bloomIterations == 7
					&& view.postProcess.settingsVersion == 5
					&& view.postProcess.passConfigVersion == 7;
				const FrameBlocks& blocks = *packet2.blocks;
				const bool blocksOk = blocks.blocks.size() == 2
					&& blocks.blocks[0].name == "status" && blocks.blocks[0].text == "v2 edited" && blocks.blocks[0].revision == 2
					&& blocks.blocks[1].name == "overlay" && blocks.blocks[1].text == "hud v2 / 60 fps"
					&& blocks.worldTimeSeconds == 11.0 && blocks.timeTick == 20 && blocks.worldRevision == 21
					&& blocks.instances.size() == 1 && blocks.instances[0].revision == 5
					&& blocks.instances[0].values.size() == 2
					&& nearVec4(blocks.instances[0].values[0], glm::vec4(0.5f, 0.25f, 0.125f, 1.0f))
					&& nearVec4(blocks.instances[0].values[1], glm::vec4(0.25f, 0.5f, 0.75f, 1.0f))
					&& blocks.uploads.size() == 2 && blocks.uploads[0].value == 9 && blocks.uploads[0].revision == 2
					&& blocks.uploads[1].name == "frameFlag" && blocks.uploads[1].value == 3
					&& blocks.opaqueExtraProxies.size() == 2
					&& blocks.capturePath == "captures/v2";

				const SceneDelta& delta = packet2.scene;
				const bool deltaHead = delta.full == false && delta.frameId == 2
					&& delta.baseSeq == 1 && delta.nextSeq == 2 && delta.publicationSeq == 2;
				const bool deltaShape = delta.changes.size() == 4
					&& delta.changes[0].kind == ProxyChangeKind::Update && delta.changes[0].key == ProxyKey{ 1, 1, 1 } && delta.changes[0].mask == kMaskMaterial
					&& delta.changes[1].kind == ProxyChangeKind::Update && delta.changes[1].key == ProxyKey{ 1, 2, 1 } && delta.changes[1].mask == (kMaskTransform | kMaskBounds | kMaskMesh | kMaskMaterial)
					&& delta.changes[2].kind == ProxyChangeKind::Update && delta.changes[2].key == ProxyKey{ 1, 3, 1 } && delta.changes[2].mask == (kMaskTransform | kMaskBounds | kMaskMaterial)
					&& delta.changes[3].kind == ProxyChangeKind::Update && delta.changes[3].key == ProxyKey{ 1, 5, 1 } && delta.changes[3].mask == (kMaskTransform | kMaskBounds | kMaskMaterial);
				const bool value2Ok = nearMat4(delta.changes[1].value.world, translateOf(3.0f, 0.0f, 0.0f))
					&& nearMat3(delta.changes[1].value.normal, glm::mat3(1.0f))
					&& delta.changes[1].value.mesh == meshHandle(4, 2) && delta.changes[1].value.meshVersion == 2
					&& delta.changes[1].value.material == materialHandle(1, 1) && delta.changes[1].value.materialVersion == 2
					&& delta.changes[1].value.materialFlags == 3;
				const bool value3Ok = nearMat4(delta.changes[2].value.world, translateOf(5.0f, 0.0f, 0.0f))
					&& delta.changes[2].value.materialVersion == 2 && delta.changes[2].value.mesh.slot == 2
					&& delta.changes[2].value.meshVersion == 1;
				const bool value5Ok = nearMat4(delta.changes[3].value.world, translateOf(3.0f, 0.0f, 2.0f))
					&& delta.changes[3].value.materialVersion == 2;

				// End to end: frame 2 is a delta over frame 1, so it applies to
				// the same scene that consumed frame 1.
				const RenderScene::ApplyStatus applySecond = scene.apply(packet2.scene);
				const RenderScene::Summary& secondSummary = scene.summary();
				const RenderProxy* p1 = scene.find(ProxyKey{ 1, 1, 1 });
				const RenderProxy* p2 = scene.find(ProxyKey{ 1, 2, 1 });
				const RenderProxy* p3 = scene.find(ProxyKey{ 1, 3, 1 });
				const RenderProxy* p4 = scene.find(ProxyKey{ 1, 4, 1 });
				const RenderProxy* p5 = scene.find(ProxyKey{ 1, 5, 1 });
				const bool summaryOk = applySecond.ok && secondSummary.proxyCount == 5
					&& secondSummary.fullApplies == 1 && secondSummary.deltaApplies == 1
					&& secondSummary.appliedCreates == 5 && secondSummary.appliedUpdates == 4
					&& secondSummary.appliedRemoves == 0 && secondSummary.appliedSeq == 2
					&& secondSummary.contentDigest == scene.computeContentDigest();
				const bool p1Ok = p1 != nullptr && nearMat4(p1->world, glm::mat4(1.0f))
					&& p1->material == materialHandle(1, 1) && p1->materialVersion == 2 && p1->materialFlags == 3
					&& p1->mesh == meshHandle(1) && p1->meshVersion == 1;
				const bool p2Ok = p2 != nullptr && nearMat4(p2->world, translateOf(3.0f, 0.0f, 0.0f))
					&& nearMat3(p2->normal, glm::mat3(1.0f))
					&& p2->mesh == meshHandle(4, 2) && p2->meshVersion == 2
					&& p2->material == materialHandle(1, 1) && p2->materialVersion == 2 && p2->materialFlags == 3
					&& p2->traversalOrder == 1;
				const bool p3Ok = p3 != nullptr && nearMat4(p3->world, translateOf(5.0f, 0.0f, 0.0f))
					&& p3->materialVersion == 2 && p3->mesh == meshHandle(2) && p3->meshVersion == 1
					&& p3->traversalOrder == 2;
				const bool p4Ok = p4 != nullptr && nearMat4(p4->world, translateOf(0.0f, 4.0f, 0.0f))
					&& p4->material == materialHandle(2, 1) && p4->materialVersion == 1 && p4->materialFlags == 2
					&& p4->mesh == meshHandle(3) && p4->traversalOrder == 3;
				const bool p5Ok = p5 != nullptr && nearMat4(p5->world, translateOf(3.0f, 0.0f, 2.0f))
					&& p5->materialVersion == 2 && p5->mesh == meshHandle(3) && p5->traversalOrder == 4;
				const bool sceneOk = summaryOk && p1Ok && p2Ok && p3Ok && p4Ok && p5Ok;

				const bool ok = publish2.ok && marked2 && packetFresh && headerOk && cameraOk && lightsOk && postOk
					&& blocksOk && deltaHead && deltaShape && value2Ok && value3Ok && value5Ok && sceneOk;
				sub.add("new-packet", ok, text("digestChanged=", (packetFresh ? "yes" : "no"),
					",header=11.0/tick20/gen11", (headerOk ? "" : "_BAD"),
					",camera=3.5,3.25,5/fov72", (cameraOk ? "" : "_BAD"),
					",lights=1.6/0.35/2pts", (lightsOk ? "" : "_BAD"),
					",post=1.25/mode2/bloomOff", (postOk ? "" : "_BAD"),
					",blocks=v2_edited/rev2/worldRev21", (blocksOk ? "" : "_BAD"),
					",delta=inc/base1/next2", (deltaHead ? "" : "_BAD"),
					",changes=", delta.changes.size(), "/keys=1+2+3+5/masks=", hex64(deltaShape ? 0x8u : 0u),
					",masks=", text("0x", hex64(delta.changes.size() > 3 ? delta.changes[0].mask : 0), "/0x", hex64(delta.changes.size() > 3 ? delta.changes[1].mask : 0), "/0x", hex64(delta.changes.size() > 3 ? delta.changes[2].mask : 0), "/0x", hex64(delta.changes.size() > 3 ? delta.changes[3].mask : 0)),
					",values=", (value2Ok && value3Ok && value5Ok ? "ok" : "BAD"),
					",apply=inc/5proxies/updates4", (sceneOk ? "" : "_BAD"),
					",applyParts=sum", (summaryOk ? "ok" : "BAD"), "/p1", (p1Ok ? "ok" : "BAD"),
					"/p2", (p2Ok ? "ok" : "BAD"), "/p3", (p3Ok ? "ok" : "BAD"),
					"/p4", (p4Ok ? "ok" : "BAD"), "/p5", (p5Ok ? "ok" : "BAD"),
					",firstSceneOk=", (apply1.ok && publish1.ok && marked1 && reservation1.ok ? "yes" : "no")));
			}

			// Optional stats + legacy counters, then the final FrameCheck.
			{
				const RenderScene::Summary& sum = scene.summary();
				std::cout << "FrameSceneStats case=freeze nodes=" << sum.proxyCount
					<< " frames=" << (sum.fullApplies + sum.deltaApplies)
					<< " fullApplies=" << sum.fullApplies
					<< " deltaApplies=" << sum.deltaApplies
					<< " emptyDeltas=" << sum.emptyDeltas
					<< " creates=" << sum.appliedCreates
					<< " updates=" << sum.appliedUpdates
					<< " removes=" << sum.appliedRemoves << std::endl;
				std::string legacyObserved;
				const bool legacy = legacyCountersZero(&legacyObserved);
				std::cout << "FrameSceneLegacyCounters " << legacyObserved << std::endl;
				sub.add("legacy-counters-zero", legacy, legacyObserved);
			}
			emitFrameCheck(sub, "freeze");
			return sub.count > 0 && sub.allPassed;
		}

		bool runSceneCaseDelta()
		{
			SubcheckLog sub{ "T08" };
			const Id epoch = 1;
			const Id epoch2 = 2;
			std::vector<NodeSpec> specs;
			{
				auto add = [&specs](Id stableId, Id parent, const glm::vec3& local, std::uint32_t meshSlot,
					std::uint32_t materialSlot, std::uint32_t materialFlags, std::uint8_t drawLayer, bool blend)
				{
					NodeSpec node;
					node.stableId = stableId;
					node.parent = parent;
					node.generation = 1;
					node.local = translateOf(local.x, local.y, local.z);
					node.mesh = meshHandle(meshSlot);
					node.meshVersion = 1;
					node.material = materialHandle(materialSlot);
					node.materialVersion = 1;
					node.materialFlags = materialFlags;
					node.drawLayer = drawLayer;
					node.blend = blend;
					node.castShadow = true;
					node.projection = true;
					node.instancingBatchKey = stableId;
					specs.push_back(node);
				};
				add(10, 0, glm::vec3(1.0f, 0.0f, 0.0f), 1, 1, 0x1u, 0, false);
				add(11, 10, glm::vec3(0.0f, 2.0f, 0.0f), 2, 1, 0x1u, 1, false);
				add(12, 11, glm::vec3(0.0f, 0.0f, 3.0f), 1, 1, 0x1u, 0, true);
				add(20, 0, glm::vec3(6.0f, 0.0f, 0.0f), 3, 2, 0x2u, 2, false);
				add(21, 20, glm::vec3(0.0f, 4.0f, 0.0f), 3, 2, 0x2u, 0, false);
				add(30, 0, glm::vec3(-4.0f, 0.0f, 0.0f), 4, 3, 0x1u, 1, false);
			}
			auto changeIndexOf = [](const std::vector<ProxyChange>& changes, Id stableId, Id generation) -> int
			{
				for (std::size_t i = 0; i < changes.size(); ++i)
					if (changes[i].key.stableId == stableId && changes[i].key.generation == generation)
						return static_cast<int>(i);
				return -1;
			};

			RenderScene scene;
			RuntimeFrameExtraction extraction;
			PublicationStub publication;

			std::string stepError;
			auto frameStep = [&](Id frameId, const std::vector<NodeSpec>& frameSpecs, FramePacket* outPacket,
				std::string* error, bool applyToScene = true) -> bool
			{
				*error = "none";
				const ExtractionInput in = buildSceneInput(frameSpecs, epoch, 1, 1);
				const PublicationStub::Reservation reservation = publication.tryBegin(epoch, frameId);
				if (!reservation.ok)
				{
					*error = text("tryBegin:", reservation.reason);
					return false;
				}
				const FramePacket packet = extraction.freeze(in, reservation.ticket);
				const PublicationStub::Result published = publication.publish(reservation.ticket);
				if (!published.ok)
				{
					*error = text("publish:", published.reason);
					return false;
				}
				if (!extraction.markPublished(frameId))
				{
					*error = text("markPublished:", frameId);
					return false;
				}
				if (applyToScene)
				{
					const RenderScene::ApplyStatus status = scene.apply(packet.scene);
					if (!status.ok)
					{
						*error = text("apply:", status.reason, "/", status.phase);
						return false;
					}
				}
				if (outPacket != nullptr)
					*outPacket = cloneFramePacket(packet);
				return true;
			};

			// F1: baseline full packet.
			FramePacket p1;
			const bool s1 = frameStep(1, specs, &p1, &stepError);
			const RenderScene::Summary m1 = scene.summary();
			const bool f1Ok = s1 && m1.sceneEpoch == epoch && m1.appliedSeq == 1 && m1.lastFrameId == 1
				&& m1.proxyCount == 6 && m1.fullApplies == 1 && m1.deltaApplies == 0 && m1.emptyDeltas == 0
				&& m1.appliedCreates == 6 && m1.appliedUpdates == 0 && m1.appliedRemoves == 0
				&& m1.rejectedApplies == 0 && !m1.faulted && m1.contentDigest == scene.computeContentDigest()
				&& m1.contentDigest != 0 && p1.scene.full && p1.scene.changes.size() == 6
				&& scene.find(ProxyKey{ epoch, 10, 1 }) != nullptr;
			const std::uint64_t digestAfterF1 = m1.contentDigest;

			// F2: parent move. Node 10 moves by (0, 3, 0); children 11 and 12
			// follow through the hierarchy while nodes 20/21/30 stay put.
			specs[0].local = translateOf(1.0f, 3.0f, 0.0f);
			FramePacket p2;
			const bool s2 = frameStep(2, specs, &p2, &stepError);
			{
				bool ok = s2 && p2.scene.full == false && p2.scene.baseSeq == 1 && p2.scene.nextSeq == 2
					&& p2.scene.frameId == 2 && p2.scene.publicationSeq == 2 && p2.scene.changes.size() == 3;
				std::string why;
				if (!ok)
					why = text("step=", stepError, ",changes=", p2.scene.changes.size());
				const std::uint32_t expectMask = kMaskTransform | kMaskBounds;
				const Id order[3] = { 10, 11, 12 };
				for (int i = 0; i < 3 && ok; ++i)
				{
					const ProxyChange& ch = p2.scene.changes[static_cast<std::size_t>(i)];
					if (ch.kind != ProxyChangeKind::Update || ch.key != ProxyKey{ epoch, order[i], 1 } || ch.mask != expectMask)
					{
						ok = false;
						why = text("change", i, ":kind=", static_cast<int>(ch.kind), ",id=", ch.key.stableId,
							",gen=", ch.key.generation, ",mask=0x", hex64(ch.mask));
					}
					else if (!nearMat4(ch.value.world, worldOf(specs, order[i]))
						|| !nearMat3(ch.value.normal, normalOf(worldOf(specs, order[i]))))
					{
						ok = false;
						why = text("change", i, ":worldOrNormalMismatch,id=", order[i]);
					}
				}
				for (Id id : order)
				{
					const RenderProxy* applied = scene.find(ProxyKey{ epoch, id, 1 });
					if (ok && (applied == nullptr || !sameWorld(*applied, specs, id)))
					{
						ok = false;
						why = text("appliedMissingOrWorld,id=", id);
					}
				}
				const RenderScene::Summary m2 = scene.summary();
				const bool stateOk = m2.appliedSeq == 2 && m2.lastFrameId == 2 && m2.appliedUpdates == 3
					&& m2.appliedCreates == 6 && m2.appliedRemoves == 0 && m2.proxyCount == 6
					&& m2.contentDigest == scene.computeContentDigest() && m2.contentDigest != digestAfterF1 && !m2.faulted;
				if (!stateOk)
					why = text(why, "state:seq=", m2.appliedSeq, ",updates=", m2.appliedUpdates,
						",digestChanged=", (m2.contentDigest != digestAfterF1 ? "yes" : "no"));
				const bool moveOk = f1Ok && ok && stateOk;
				const std::string observed = text("updates=3,keys=10+11+12,masks=0x3/0x3/0x3,world10=1,3,0,world11=1,5,0,world12=1,5,3,childrenUpdated=yes,appliedSeq=",
					m2.appliedSeq, ",appliedUpdates=", m2.appliedUpdates, ",digestChanged=", (m2.contentDigest != digestAfterF1 ? "yes" : "no"),
					moveOk ? "" : text(",why=", !f1Ok ? "baselineF1" : (why.empty() ? "none" : why)));
				sub.add("parent-move", moveOk, observed);
			}

			// F3: shared material. Material slot 1 (used by 10, 11 and 12)
			// bumps to version 2 / flags 5; node 20 keeps material slot 2.
			const std::uint64_t digestAfterF2 = scene.summary().contentDigest;
			for (NodeSpec& node : specs)
			{
				if (node.material.slot == 1)
				{
					node.materialVersion = 2;
					node.materialFlags = 0x5u;
				}
			}
			FramePacket p3;
			const bool s3 = frameStep(3, specs, &p3, &stepError);
			{
				bool ok = s3 && p3.scene.full == false && p3.scene.baseSeq == 2 && p3.scene.nextSeq == 3
					&& p3.scene.frameId == 3 && p3.scene.publicationSeq == 3 && p3.scene.changes.size() == 3;
				std::string why;
				if (!ok)
					why = text("step=", stepError, ",changes=", p3.scene.changes.size());
				const Id order[3] = { 10, 11, 12 };
				for (int i = 0; i < 3 && ok; ++i)
				{
					const ProxyChange& ch = p3.scene.changes[static_cast<std::size_t>(i)];
					if (ch.kind != ProxyChangeKind::Update || ch.key != ProxyKey{ epoch, order[i], 1 } || ch.mask != kMaskMaterial
						|| ch.value.materialVersion != 2 || ch.value.materialFlags != 0x5u || !(ch.value.material == materialHandle(1, 1)))
					{
						ok = false;
						why = text("change", i, ":kind=", static_cast<int>(ch.kind), ",id=", ch.key.stableId,
							",mask=0x", hex64(ch.mask), ",ver=", ch.value.materialVersion, ",flags=", ch.value.materialFlags);
					}
				}
				const RenderProxy* applied10 = scene.find(ProxyKey{ epoch, 10, 1 });
				const RenderProxy* applied11 = scene.find(ProxyKey{ epoch, 11, 1 });
				const RenderProxy* applied12 = scene.find(ProxyKey{ epoch, 12, 1 });
				const RenderProxy* applied20 = scene.find(ProxyKey{ epoch, 20, 1 });
				const bool usersOk = applied10 != nullptr && applied11 != nullptr && applied12 != nullptr
					&& applied10->materialVersion == 2 && applied10->materialFlags == 0x5u
					&& applied11->materialVersion == 2 && applied11->materialFlags == 0x5u
					&& applied12->materialVersion == 2 && applied12->materialFlags == 0x5u;
				const bool unrelatedOk = applied20 != nullptr && applied20->material == materialHandle(2, 1)
					&& applied20->materialVersion == 1 && applied20->materialFlags == 0x2u;
				const RenderScene::Summary m3 = scene.summary();
				const bool stateOk = m3.appliedSeq == 3 && m3.lastFrameId == 3 && m3.appliedUpdates == 6
					&& m3.appliedCreates == 6 && m3.proxyCount == 6 && m3.contentDigest == scene.computeContentDigest()
					&& m3.contentDigest != digestAfterF2 && !m3.faulted;
				if (!usersOk)
					why = text(why, "usersOfSharedMaterialNotApplied");
				if (!unrelatedOk)
					why = text(why, "unrelatedNode20Changed");
				if (!stateOk)
					why = text(why, "state:seq=", m3.appliedSeq, ",updates=", m3.appliedUpdates);
				const bool matOk = ok && usersOk && unrelatedOk && stateOk;
				sub.add("shared-material", matOk, text("updates=3,keys=10+11+12,mask=0x", hex64(kMaskMaterial),
					",material=1/1,version=2,flags=5,unrelatedNode20Kept=yes,appliedSeq=", m3.appliedSeq,
					",appliedUpdates=", m3.appliedUpdates, matOk ? "" : text(",why=", why.empty() ? "none" : why)));
			}

			// F4: delete + recreate. Node 30 is removed as generation 1 and
			// immediately recreated as generation 2 with new transforms and
			// resources inside the same delta batch.
			const std::uint64_t digestAfterF3 = scene.summary().contentDigest;
			{
				NodeSpec& recreated = specs[5];
				recreated.generation = 2;
				recreated.local = translateOf(-6.0f, 1.0f, 0.0f);
				recreated.mesh = meshHandle(8, 1);
				recreated.meshVersion = 1;
				recreated.material = materialHandle(4, 1);
				recreated.materialVersion = 1;
				recreated.materialFlags = 0x4u;
				recreated.drawLayer = 2;
				recreated.blend = true;
				recreated.castShadow = false;
				recreated.projection = true;
			}
			FramePacket p4;
			const bool s4 = frameStep(4, specs, &p4, &stepError);
			{
				const int removeIdx = changeIndexOf(p4.scene.changes, 30, 1);
				const int createIdx = changeIndexOf(p4.scene.changes, 30, 2);
				bool ok = s4 && p4.scene.full == false && p4.scene.baseSeq == 3 && p4.scene.nextSeq == 4
					&& p4.scene.frameId == 4 && p4.scene.publicationSeq == 4 && p4.scene.changes.size() == 2
					&& removeIdx >= 0 && createIdx >= 0 && removeIdx != createIdx;
				std::string why;
				if (!ok)
					why = text("step=", stepError, ",changes=", p4.scene.changes.size(), ",removeIdx=", removeIdx, ",createIdx=", createIdx);
				if (ok)
				{
					const ProxyChange& rem = p4.scene.changes[static_cast<std::size_t>(removeIdx)];
					const ProxyChange& cre = p4.scene.changes[static_cast<std::size_t>(createIdx)];
					const bool remOk = rem.kind == ProxyChangeKind::Remove && rem.key == ProxyKey{ epoch, 30, 1 } && rem.mask == 0;
					const bool creOk = cre.kind == ProxyChangeKind::Create && cre.key == ProxyKey{ epoch, 30, 2 }
						&& cre.mask == kAllRenderProxyFields && cre.value.key == cre.key
						&& cre.value.key.generation == 2 && nearMat4(cre.value.world, translateOf(-6.0f, 1.0f, 0.0f))
						&& cre.value.mesh == meshHandle(8, 1) && cre.value.material == materialHandle(4, 1)
						&& cre.value.materialFlags == 0x4u && cre.value.drawLayer == 2 && cre.value.blend
						&& !cre.value.castShadow && cre.value.projection;
					if (!remOk || !creOk)
					{
						ok = false;
						why = text("removeOk=", remOk ? "yes" : "no", ",createOk=", creOk ? "yes" : "no",
							",kinds=", static_cast<int>(rem.kind), "/", static_cast<int>(cre.kind),
							",remMask=0x", hex64(rem.mask), ",creMask=0x", hex64(cre.mask));
					}
				}
				const RenderProxy* old30 = scene.find(ProxyKey{ epoch, 30, 1 });
				const RenderProxy* new30 = scene.find(ProxyKey{ epoch, 30, 2 });
				const RenderProxy* byIdentity = scene.findByIdentity(30);
				const bool stateOk = old30 == nullptr && new30 != nullptr && byIdentity != nullptr
					&& byIdentity->key == ProxyKey{ epoch, 30, 2 } && new30->key.generation == 2
					&& nearMat4(new30->world, translateOf(-6.0f, 1.0f, 0.0f))
					&& new30->mesh == meshHandle(8, 1) && new30->material == materialHandle(4, 1)
					&& new30->materialFlags == 0x4u && new30->drawLayer == 2 && new30->blend && !new30->castShadow;
				const RenderScene::Summary m4 = scene.summary();
				const bool counters = m4.appliedSeq == 4 && m4.lastFrameId == 4 && m4.appliedCreates == 7
					&& m4.appliedUpdates == 6 && m4.appliedRemoves == 1 && m4.proxyCount == 6 && !m4.faulted
					&& m4.contentDigest == scene.computeContentDigest() && m4.contentDigest != digestAfterF3;
				if (!stateOk)
					why = text(why, "state:old30=", (old30 != nullptr ? "yes" : "no"), ",new30=", (new30 != nullptr ? "yes" : "no"),
						",byIdentity=", (byIdentity != nullptr ? "yes" : "no"));
				if (!counters)
					why = text(why, "counters:seq=", m4.appliedSeq, ",creates=", m4.appliedCreates,
						",updates=", m4.appliedUpdates, ",removes=", m4.appliedRemoves, ",proxies=", m4.proxyCount);
				const bool delOk = ok && stateOk && counters;
				sub.add("delete-recreate", delOk, text("changes=2,removeKey=30/1,removeMask=0,createKey=30/2,createMask=0x",
					hex64(kAllRenderProxyFields), ",generation=2,newWorld=-6,1,0,newMesh=8/1,newMaterial=4/1,oldLookup=none,byIdentity=30/2,appliedSeq=",
					m4.appliedSeq, ",creates=", m4.appliedCreates, ",updates=", m4.appliedUpdates, ",removes=", m4.appliedRemoves,
					delOk ? "" : text(",why=", why.empty() ? "none" : why)));
			}

			// F5: nothing projected changed after recreation: an empty delta
			// must keep generation 2 (no ABA, no churn).
			const std::uint64_t digestAfterF4 = scene.summary().contentDigest;
			FramePacket p5;
			const bool s5 = frameStep(5, specs, &p5, &stepError);
			{
				const RenderScene::Summary m5 = scene.summary();
				const RuntimeFrameExtraction::Stats e5 = extraction.stats();
				const RenderProxy* gen1 = scene.find(ProxyKey{ epoch, 30, 1 });
				const RenderProxy* gen2 = scene.find(ProxyKey{ epoch, 30, 2 });
				const RenderProxy* gen3 = scene.find(ProxyKey{ epoch, 30, 3 });
				const RenderProxy* byIdentity = scene.findByIdentity(30);
				const bool ok = s5 && p5.scene.full == false && p5.scene.changes.empty()
					&& p5.scene.baseSeq == 4 && p5.scene.nextSeq == 5 && p5.scene.frameId == 5 && p5.scene.publicationSeq == 5
					&& gen2 != nullptr && gen2->key.generation == 2 && gen1 == nullptr && gen3 == nullptr
					&& byIdentity != nullptr && byIdentity->key == ProxyKey{ epoch, 30, 2 }
					&& m5.appliedSeq == 5 && m5.lastFrameId == 5 && m5.emptyDeltas == 1 && m5.deltaApplies == 4
					&& m5.appliedCreates == 7 && m5.appliedUpdates == 6 && m5.appliedRemoves == 1 && m5.proxyCount == 6 && !m5.faulted
					&& m5.contentDigest == digestAfterF4 && m5.contentDigest == scene.computeContentDigest()
					&& e5.lastWasFull == false && e5.lastChanges == 0 && e5.lastCreates == 0 && e5.lastUpdates == 0
					&& e5.lastRemoves == 0 && e5.lastVisitedNodes == 6 && e5.emptyPackets == 1 && e5.lastFrozenFrameId == 5;
				sub.add("recreate-stable", ok, text("changes=0,kind=none,generation=2,key=30/2,lookupOld1=none,lookupOld3=none,appliedSeq=",
					m5.appliedSeq, ",emptyDeltas=", m5.emptyDeltas, ",creates=", m5.appliedCreates, ",updates=", m5.appliedUpdates,
					",removes=", m5.appliedRemoves, ",visited=", e5.lastVisitedNodes, ",digestUnchanged=",
					(m5.contentDigest == digestAfterF4 ? "yes" : "no"),
					ok ? "" : text(",why=", s5 ? "assert" : text("step:", stepError))));
			}

			// F6 (setup for the reject probes): a mesh bump on node 20 is one
			// Mesh update and leaves node 21 untouched.
			const std::uint64_t digestAfterF5 = scene.summary().contentDigest;
			for (NodeSpec& node : specs)
			{
				if (node.stableId == 20)
				{
					node.mesh = meshHandle(5, 2);
					node.meshVersion = 2;
				}
			}
			FramePacket p6;
			const bool s6 = frameStep(6, specs, &p6, &stepError);
			const RenderScene::Summary m6 = scene.summary();
			const RenderProxy* node20Applied = scene.find(ProxyKey{ epoch, 20, 1 });
			const bool f6Ok = s6 && p6.scene.full == false && p6.scene.baseSeq == 5 && p6.scene.nextSeq == 6
				&& p6.scene.frameId == 6 && p6.scene.publicationSeq == 6 && p6.scene.changes.size() == 1
				&& p6.scene.changes[0].kind == ProxyChangeKind::Update && p6.scene.changes[0].key == ProxyKey{ epoch, 20, 1 }
				&& p6.scene.changes[0].mask == kMaskMesh && p6.scene.changes[0].value.mesh == meshHandle(5, 2)
				&& p6.scene.changes[0].value.meshVersion == 2
				&& m6.appliedSeq == 6 && m6.lastFrameId == 6 && m6.appliedUpdates == 7 && m6.deltaApplies == 5
				&& m6.emptyDeltas == 1 && m6.contentDigest == scene.computeContentDigest() && m6.contentDigest != digestAfterF5
				&& !m6.faulted && node20Applied != nullptr && node20Applied->mesh == meshHandle(5, 2) && node20Applied->meshVersion == 2;

			// F7: node 20 mesh/version bump to slot 6 gen 3 v3. The packet is
			// frozen and published but NOT applied yet, so the probes below run
			// against the state after F6 (appliedSeq 6).
			for (NodeSpec& node : specs)
			{
				if (node.stableId == 20)
				{
					node.mesh = meshHandle(6, 3);
					node.meshVersion = 3;
				}
			}
			FramePacket p7;
			const bool s7 = frameStep(7, specs, &p7, &stepError, false);
			const RenderScene::Summary m7pending = scene.summary();
			const RuntimeFrameExtraction::Stats e7pending = extraction.stats();
			const bool f7PendingOk = s7 && p7.scene.full == false && p7.scene.baseSeq == 6 && p7.scene.nextSeq == 7
				&& p7.scene.frameId == 7 && p7.scene.publicationSeq == 7 && p7.scene.changes.size() == 1
				&& p7.scene.changes[0].kind == ProxyChangeKind::Update && p7.scene.changes[0].key == ProxyKey{ epoch, 20, 1 }
				&& p7.scene.changes[0].mask == kMaskMesh && p7.scene.changes[0].value.mesh == meshHandle(6, 3)
				&& p7.scene.changes[0].value.meshVersion == 3
				&& publication.lastPublishedSeq() == 7 && publication.lastPublishedFrameId() == 7
				&& e7pending.lastPublishedFrameId == 7
				&& m7pending.appliedSeq == 6 && m7pending.lastFrameId == 6 && !m7pending.faulted
				&& node20Applied != nullptr && node20Applied->mesh == meshHandle(5, 2);
			const bool probeBaseOk = f1Ok && f6Ok && f7PendingOk;
			const std::string baseWhy = !f1Ok ? "baselineF1"
				: (!f6Ok ? text("f6:step=", stepError) : (f7PendingOk ? "" : text("f7Pending:step=", stepError)));

			auto probeReject = [&](const std::string& label, const SceneDelta& bad, const char* expectedReason,
				const char* expectedPhase, bool expectFault, std::string* observed) -> bool
			{
				RenderScene probe = scene;
				const RenderScene::Summary before = probe.summary();
				const std::uint64_t recomputedBefore = probe.computeContentDigest();
				const std::vector<RenderProxy> listBefore = probe.list();
				const RenderScene::ApplyStatus status = probe.apply(bad);
				const RenderScene::Summary after = probe.summary();
				const std::vector<RenderProxy>& listAfter = probe.list();
				const bool reasonOk = !status.ok && status.reason == expectedReason && status.phase == expectedPhase;
				const bool stateUnchanged = after.appliedSeq == before.appliedSeq && after.lastFrameId == before.lastFrameId
					&& after.proxyCount == before.proxyCount && after.appliedCreates == before.appliedCreates
					&& after.appliedUpdates == before.appliedUpdates && after.appliedRemoves == before.appliedRemoves
					&& after.emptyDeltas == before.emptyDeltas && after.fullApplies == before.fullApplies
					&& after.deltaApplies == before.deltaApplies && after.contentDigest == before.contentDigest
					&& after.sceneEpoch == before.sceneEpoch && probe.computeContentDigest() == recomputedBefore
					&& after.contentDigest == recomputedBefore;
				bool listSame = listBefore.size() == listAfter.size();
				for (std::size_t i = 0; listSame && i < listBefore.size(); ++i)
				{
					const RenderProxy& a = listBefore[i];
					const RenderProxy& b = listAfter[i];
					listSame = a.key == b.key && a.parentStableId == b.parentStableId && a.parentGeneration == b.parentGeneration
						&& nearMat4(a.world, b.world) && nearMat3(a.normal, b.normal) && a.transformValid == b.transformValid
						&& nearVec3(a.boundsMin, b.boundsMin) && nearVec3(a.boundsMax, b.boundsMax) && a.boundsValid == b.boundsValid
						&& a.mesh == b.mesh && a.meshVersion == b.meshVersion && a.material == b.material
						&& a.materialVersion == b.materialVersion && a.materialFlags == b.materialFlags
						&& a.drawLayer == b.drawLayer && a.blend == b.blend && a.castShadow == b.castShadow
						&& a.projection == b.projection && a.instancingBatchKey == b.instancingBatchKey
						&& a.traversalOrder == b.traversalOrder;
				}
				const bool counters = after.rejectedApplies == before.rejectedApplies + 1
					&& after.lastRejectReason == expectedReason && after.lastRejectPhase == expectedPhase
					&& after.faulted == expectFault && (!expectFault || after.faultReason == expectedReason);
				const bool ok = reasonOk && stateUnchanged && listSame && counters;
				*observed = text(label, ":", status.reason.empty() ? "-" : status.reason, "/", status.phase.empty() ? "-" : status.phase,
					",expected=", expectedReason, "/", expectedPhase, ",faulted=", (after.faulted ? "yes" : "no"),
					",stateUnchanged=", (stateUnchanged && listSame ? "yes" : "no"), ",appliedSeq=", after.appliedSeq,
					",digestUnchanged=", (after.contentDigest == before.contentDigest ? "yes" : "no"),
					",rejected=", (after.rejectedApplies == before.rejectedApplies + 1 ? "yes" : "no"), ok ? "" : ",FAIL");
				return ok;
			};

			// Probe 1: stale mesh version on an Update (applied is v2, delta says v1).
			bool staleVersionOk = probeBaseOk;
			std::string staleVersionObs = baseWhy;
			{
				SceneDelta bad = p7.scene;
				const int idx = changeIndexOf(bad.changes, 20, 1);
				if (idx < 0)
				{
					staleVersionOk = false;
					staleVersionObs = "noNode20ChangeInP7";
				}
				else
				{
					bad.changes[static_cast<std::size_t>(idx)].value.meshVersion = 1;
					std::string obs;
					const bool probeOk = probeReject("staleVersion", bad, "stale-version", "versions", true, &obs);
					staleVersionOk = staleVersionOk && probeOk;
					staleVersionObs = probeBaseOk ? obs : text("base=", baseWhy, ",", obs);
				}
			}
			sub.add("stale-version", staleVersionOk, staleVersionObs);

			// Probe 2: stale key generation on an Update (key {1,30,1}, target is gen 2).
			bool staleKeyOk = probeBaseOk;
			std::string staleKeyObs = baseWhy;
			{
				const RenderProxy* target = scene.find(ProxyKey{ epoch, 30, 2 });
				if (target == nullptr)
				{
					staleKeyOk = false;
					staleKeyObs = "missingNode30Gen2";
				}
				else
				{
					SceneDelta bad = p7.scene;
					bad.changes.clear();
					ProxyChange ch;
					ch.kind = ProxyChangeKind::Update;
					ch.key = ProxyKey{ epoch, 30, 1 };
					ch.mask = kMaskMaterial;
					ch.value = *target;
					ch.value.key = ch.key;
					ch.value.materialVersion = 9;
					bad.changes.push_back(ch);
					std::string obs;
					const bool probeOk = probeReject("staleKey", bad, "stale-key", "keys", true, &obs);
					staleKeyOk = staleKeyOk && probeOk;
					staleKeyObs = probeBaseOk ? obs : text("base=", baseWhy, ",", obs);
				}
			}
			sub.add("stale-key", staleKeyOk, staleKeyObs);

			// Probe 3: base sequence gap (applied is 6, delta claims base 5).
			bool gapOk = probeBaseOk;
			std::string gapObs = baseWhy;
			{
				SceneDelta bad = p7.scene;
				bad.baseSeq = 5;
				bad.nextSeq = 6;
				bad.publicationSeq = 6;
				std::string obs;
				const bool probeOk = probeReject("baseSeqGap", bad, "base-seq-gap", "sequence", true, &obs);
				gapOk = gapOk && probeOk;
				gapObs = probeBaseOk ? obs : text("base=", baseWhy, ",", obs);
			}
			sub.add("base-seq-gap", gapOk, gapObs);

			// Probe 4: trailing changes with invalid values (NaN transform, mesh
			// mask carrying a material handle) must reject the whole batch.
			bool tailOk = probeBaseOk;
			std::string tailObs = baseWhy;
			{
				const RenderProxy* node21 = scene.find(ProxyKey{ epoch, 21, 1 });
				if (node21 == nullptr)
				{
					tailOk = false;
					tailObs = "missingNode21";
				}
				else
				{
					SceneDelta badNan = p7.scene;
					{
						ProxyChange tail;
						tail.kind = ProxyChangeKind::Update;
						tail.key = ProxyKey{ epoch, 21, 1 };
						tail.mask = kMaskTransform;
						tail.value = *node21;
						tail.value.key = tail.key;
						tail.value.world[3][1] = std::numeric_limits<float>::quiet_NaN();
						badNan.changes.push_back(tail);
					}
					std::string obsNan;
					const bool nanOk = probeReject("tailNaNTransform", badNan, "invalid-value", "values", true, &obsNan);
					SceneDelta badHandle = p7.scene;
					{
						ProxyChange tail;
						tail.kind = ProxyChangeKind::Update;
						tail.key = ProxyKey{ epoch, 21, 1 };
						tail.mask = kMaskMesh;
						tail.value = *node21;
						tail.value.key = tail.key;
						tail.value.mesh = ProxyHandle{ kProxyHandleMaterial, 3, 1 };
						tail.value.meshVersion = 1;
						badHandle.changes.push_back(tail);
					}
					std::string obsHandle;
					const bool handleOk = probeReject("tailMeshHandle", badHandle, "invalid-handle", "values", true, &obsHandle);
					tailOk = tailOk && nanOk && handleOk;
					tailObs = probeBaseOk ? text(obsNan, ";", obsHandle) : text("base=", baseWhy, ",", obsNan, ";", obsHandle);
				}
			}
			sub.add("invalid-tail", tailOk, tailObs);

			// Now apply the legit F7 packet; probes must not have disturbed the
			// real scene and the pending frame 7 must apply cleanly.
			const RenderScene::ApplyStatus st7 = scene.apply(p7.scene);
			const RenderScene::Summary m7 = scene.summary();
			const RenderProxy* applied20v3 = scene.find(ProxyKey{ epoch, 20, 1 });
			const bool f7AppliedOk = st7.ok && m7.appliedSeq == 7 && m7.lastFrameId == 7 && m7.appliedUpdates == 8
				&& m7.deltaApplies == 6 && m7.emptyDeltas == 1 && m7.proxyCount == 6 && !m7.faulted
				&& m7.contentDigest == scene.computeContentDigest() && m7.contentDigest != digestAfterF5
				&& applied20v3 != nullptr && applied20v3->mesh == meshHandle(6, 3) && applied20v3->meshVersion == 3
				&& m7.rejectedApplies == 0;
			const std::string f7Why = f7AppliedOk ? "" : text("f7Apply:ok=", (st7.ok ? "yes" : "no"), ",reason=", st7.reason,
				",seq=", m7.appliedSeq, ",updates=", m7.appliedUpdates, ",proxies=", m7.proxyCount);

			// F41 (changed after freeze): markDirty(20) serial 1 -> freeze ->
			// markDirty(20) serial 2 (the watermark moves while the packet is
			// frozen) -> publish clears serial 1, serial 2 stays pending.
			const std::uint64_t dirtySerial1 = extraction.markDirty(20, kMaskMesh);
			for (NodeSpec& node : specs)
			{
				if (node.stableId == 20)
				{
					node.mesh = meshHandle(7, 4);
					node.meshVersion = 4;
				}
			}
			FramePacket p41;
			bool f41Issued = false;
			bool f41Applied = false;
			bool f41PendingState = false;
			bool f42Ok = false;
			bool f42Cleared = false;
			std::string f41Why;
			{
				const ExtractionInput in41 = buildSceneInput(specs, epoch, 1, 1);
				const PublicationStub::Reservation res41 = publication.tryBegin(epoch, 41);
				if (res41.ok)
				{
					p41 = extraction.freeze(in41, res41.ticket);
					const std::uint64_t dirtySerial2 = extraction.markDirty(20, kMaskMesh);
					const PublicationStub::Result published41 = publication.publish(res41.ticket);
					const bool marked41 = extraction.markPublished(41);
					const RuntimeFrameExtraction::Stats e41 = extraction.stats();
					const RenderScene::ApplyStatus st41 = scene.apply(p41.scene);
					const RenderScene::Summary m41 = scene.summary();
					f41PendingState = dirtySerial1 == 1 && dirtySerial2 == 2 && e41.dirtyMarksTotal == 2
						&& e41.dirtyPending == 1 && e41.lastFreezeWatermark == 1 && e41.lastPublishedWatermark == 1
						&& e41.dirtyClearedTotal == 1 && !extraction.hasPendingFreeze();
					const bool shape41 = p41.scene.full == false && p41.scene.baseSeq == 7 && p41.scene.nextSeq == 8
						&& p41.scene.frameId == 41 && p41.scene.publicationSeq == 8 && p41.scene.changes.size() == 1
						&& p41.scene.changes[0].kind == ProxyChangeKind::Update
						&& p41.scene.changes[0].key == ProxyKey{ epoch, 20, 1 }
						&& p41.scene.changes[0].mask == kMaskMesh
						&& p41.scene.changes[0].value.mesh == meshHandle(7, 4)
						&& p41.scene.changes[0].value.meshVersion == 4;
					const RenderProxy* applied20 = scene.find(ProxyKey{ epoch, 20, 1 });
					f41Applied = st41.ok && m41.appliedSeq == 8 && m41.lastFrameId == 41 && m41.appliedUpdates == 9
						&& applied20 != nullptr && applied20->mesh == meshHandle(7, 4) && applied20->meshVersion == 4;
					f41Issued = res41.ok && res41.ticket.publicationSeq == 8 && published41.ok && marked41 && shape41;
					if (!f41Issued)
						f41Why = text("f41:res=", res41.ok ? "yes" : "no", ",seq=", res41.ticket.publicationSeq,
							",pub=", (published41.ok ? "yes" : "no"), ",mark=", (marked41 ? "yes" : "no"),
							",changes=", p41.scene.changes.size(), ",base=", p41.scene.baseSeq);
					else if (!f41PendingState)
						f41Why = text("f41Pending:serial1=", dirtySerial1, ",serial2=", dirtySerial2, ",pending=", e41.dirtyPending,
							",marks=", e41.dirtyMarksTotal, ",cleared=", e41.dirtyClearedTotal, ",freezeWm=", e41.lastFreezeWatermark,
							",pubWm=", e41.lastPublishedWatermark);
					else if (!f41Applied)
						f41Why = text("f41Apply:ok=", (st41.ok ? "yes" : "no"), ",seq=", m41.appliedSeq,
							",updates=", m41.appliedUpdates);

					// F42: a later frozen packet has only the serial-2 change;
					// publishing it clears the pending dirty watermark.
					for (NodeSpec& node : specs)
					{
						if (node.stableId == 20)
						{
							node.mesh = meshHandle(10, 5);
							node.meshVersion = 5;
						}
					}
					FramePacket p42;
					const bool s42 = frameStep(42, specs, &p42, &stepError);
					const RuntimeFrameExtraction::Stats e42 = extraction.stats();
					const RenderScene::Summary m42 = scene.summary();
					const RenderProxy* applied20v5 = scene.find(ProxyKey{ epoch, 20, 1 });
					const bool shape42 = s42 && p42.scene.full == false && p42.scene.baseSeq == 8 && p42.scene.nextSeq == 9
						&& p42.scene.frameId == 42 && p42.scene.publicationSeq == 9 && p42.scene.changes.size() == 1
						&& p42.scene.changes[0].kind == ProxyChangeKind::Update
						&& p42.scene.changes[0].key == ProxyKey{ epoch, 20, 1 }
						&& p42.scene.changes[0].mask == kMaskMesh
						&& p42.scene.changes[0].value.mesh == meshHandle(10, 5)
						&& p42.scene.changes[0].value.meshVersion == 5;
					f42Cleared = e42.dirtyPending == 0 && e42.dirtyClearedTotal == 2 && e42.dirtyMarksTotal == 2
						&& e42.lastPublishedWatermark == 2 && e42.lastFreezeWatermark == 2;
					f42Ok = shape42 && f42Cleared && m42.appliedSeq == 9 && m42.lastFrameId == 42
						&& m42.appliedUpdates == 10 && m42.proxyCount == 6 && !m42.faulted
						&& m42.contentDigest == scene.computeContentDigest()
						&& applied20v5 != nullptr && applied20v5->mesh == meshHandle(10, 5) && applied20v5->meshVersion == 5;
					if (!shape42)
						f41Why = text(f41Why, "f42Shape:step=", stepError, ",changes=", p42.scene.changes.size());
					else if (!f42Cleared)
						f41Why = text(f41Why, "f42Pending:pending=", e42.dirtyPending, ",cleared=", e42.dirtyClearedTotal,
							",marks=", e42.dirtyMarksTotal, ",pubWm=", e42.lastPublishedWatermark);
					else if (!f42Ok)
						f41Why = text(f41Why, "f42Apply:seq=", m42.appliedSeq, ",updates=", m42.appliedUpdates);
				}
				else
				{
					f41Why = text("f41:tryBegin:", res41.reason);
				}
			}
			{
				const bool ok = f7PendingOk && f7AppliedOk && f41Issued && f41PendingState && f41Applied && f42Ok && f42Cleared;
				std::string why = !f7PendingOk ? baseWhy : (!f7AppliedOk ? f7Why : f41Why);
				sub.add("changed-after-freeze", ok, text("serial1=", dirtySerial1, ",afterFreezePending=1,publish41Pending=1,cleared41=1,serial2=2,publish42Pending=0,cleared42=2,frame41Changes=1,frame41MeshVersion=4,frame42Changes=1,frame42MeshVersion=5,reissuedFull=no,appliedSeq=9",
					ok ? "" : text(",why=", why.empty() ? "assert" : why)));
			}

			// F43 (cancel): a dirty edit is frozen into frame 43, then abandoned
			// before publication. F44 reuses the freed publication sequence 10.
			FramePacket p43;
			PublicationStub::Reservation res43;
			bool cancelIssued = false;
			bool cancelState = false;
			bool cancelShape = false;
			std::string cancelWhy;
			{
				std::vector<NodeSpec> specs43 = specs;
				for (NodeSpec& node : specs43)
					if (node.stableId == 12)
						node.materialVersion = 9;
				const ExtractionInput in43 = buildSceneInput(specs43, epoch, 1, 1);
				res43 = publication.tryBegin(epoch, 43);
				if (res43.ok)
				{
					p43 = extraction.freeze(in43, res43.ticket);
					const bool abandonedExt = extraction.markAbandoned(43);
					const PublicationStub::Result abandonedPub = publication.abandon(res43.ticket);
					const RuntimeFrameExtraction::Stats e43 = extraction.stats();
					const bool pendingFrameCleared = !extraction.hasPendingFreeze() && extraction.pendingFrameId() == 0;
					cancelIssued = res43.ticket.publicationSeq == 10 && res43.ticket.frameId == 43
						&& abandonedExt && abandonedPub.ok;
					const std::vector<Id> abandonedIds = publication.abandonedFrameIds();
					cancelState = pendingFrameCleared && !publication.reservationPending()
						&& publication.lastPublishedSeq() == 9 && publication.lastPublishedFrameId() == 42
						&& publication.lastFrameId() == 43
						&& abandonedIds.size() == 1 && abandonedIds[0] == 43
						&& e43.abandonedPackets == 1 && e43.publishedPackets == 9 && e43.lastPublishedFrameId == 42;
					cancelShape = p43.scene.full == false && p43.scene.baseSeq == 9 && p43.scene.nextSeq == 10
						&& p43.scene.frameId == 43 && p43.scene.publicationSeq == 10 && p43.scene.changes.size() == 1
						&& p43.scene.changes[0].kind == ProxyChangeKind::Update
						&& p43.scene.changes[0].key == ProxyKey{ epoch, 12, 1 }
						&& p43.scene.changes[0].mask == kMaskMaterial
						&& p43.scene.changes[0].value.materialVersion == 9;
					if (!cancelIssued)
						cancelWhy = text("issue:extAbandon=", (abandonedExt ? "yes" : "no"), ",pubAbandon=", (abandonedPub.ok ? "yes" : "no"),
							",reason=", abandonedPub.reason, ",seq=", res43.ticket.publicationSeq);
					else if (!cancelShape)
						cancelWhy = text("shape:changes=", p43.scene.changes.size(), ",base=", p43.scene.baseSeq, ",next=", p43.scene.nextSeq);
					else if (!cancelState)
						cancelWhy = text("state:pending=", (publication.reservationPending() ? "yes" : "no"), ",lastSeq=", publication.lastPublishedSeq(),
							",lastPubFrame=", publication.lastPublishedFrameId(), ",lastFrame=", publication.lastFrameId(),
							",abandoned=", e43.abandonedPackets, ",published=", e43.publishedPackets, ",pendingFrame=", (pendingFrameCleared ? "none" : "stuck"));
				}
				else
				{
					cancelWhy = text("tryBegin:", res43.reason);
				}
			}
			FramePacket p44;
			std::vector<NodeSpec> specs44 = specs;
			const RenderProxy* node12Applied = nullptr;
			{
				for (NodeSpec& node : specs44)
					if (node.stableId == 21)
					{
						node.mesh = meshHandle(11, 2);
						node.meshVersion = 2;
					}
				const ExtractionInput in44 = buildSceneInput(specs44, epoch, 1, 1);
				const PublicationStub::Reservation res44 = publication.tryBegin(epoch, 44);
				bool f44Issued = false;
				bool f44Applied = false;
				std::string f44Why;
				if (res44.ok)
				{
					p44 = extraction.freeze(in44, res44.ticket);
					const PublicationStub::Result published44 = publication.publish(res44.ticket);
					const bool marked44 = extraction.markPublished(44);
					const RuntimeFrameExtraction::Stats e44 = extraction.stats();
					const std::vector<Id> publishedIds = publication.publishedFrameIds();
					bool has44 = false;
					bool has43 = false;
					for (Id id : publishedIds)
					{
						has44 = has44 || id == 44;
						has43 = has43 || id == 43;
					}
					const std::vector<Id> abandonedIds = publication.abandonedFrameIds();
					const bool reuseOk = res44.ticket.publicationSeq == 10 && res44.ticket.frameId == 44
						&& res44.ticket.sceneEpoch == epoch && published44.ok && marked44
						&& publication.lastPublishedSeq() == 10 && publication.lastPublishedFrameId() == 44
						&& publication.lastFrameId() == 44 && has44 && !has43
						&& abandonedIds.size() == 1 && abandonedIds[0] == 43 && !publication.reservationPending();
					const bool shape44 = p44.scene.full == false && p44.scene.baseSeq == 9 && p44.scene.nextSeq == 10
						&& p44.scene.frameId == 44 && p44.scene.publicationSeq == 10 && p44.scene.changes.size() == 1
						&& p44.scene.changes[0].kind == ProxyChangeKind::Update
						&& p44.scene.changes[0].key == ProxyKey{ epoch, 21, 1 }
						&& p44.scene.changes[0].mask == kMaskMesh
						&& p44.scene.changes[0].value.mesh == meshHandle(11, 2)
						&& p44.scene.changes[0].value.meshVersion == 2;
					const RenderScene::ApplyStatus st44 = scene.apply(p44.scene);
					const RenderScene::Summary m44 = scene.summary();
					const RenderProxy* applied21 = scene.find(ProxyKey{ epoch, 21, 1 });
					node12Applied = scene.find(ProxyKey{ epoch, 12, 1 });
					f44Issued = reuseOk && shape44;
					f44Applied = st44.ok && m44.appliedSeq == 10 && m44.lastFrameId == 44 && m44.appliedUpdates == 11
						&& m44.appliedCreates == 7 && m44.appliedRemoves == 1 && m44.proxyCount == 6 && !m44.faulted
						&& m44.contentDigest == scene.computeContentDigest()
						&& applied21 != nullptr && applied21->mesh == meshHandle(11, 2) && applied21->meshVersion == 2
						&& node12Applied != nullptr && node12Applied->materialVersion == 2 && node12Applied->materialFlags == 0x5u
						&& abandonedIds.size() == 1 && abandonedIds[0] == 43
						&& e44.abandonedPackets == 1 && e44.publishedPackets == 10 && e44.lastPublishedFrameId == 44;
					if (!reuseOk)
						f44Why = text("reuse:seq=", res44.ticket.publicationSeq, ",pub=", (published44.ok ? "yes" : "no"),
							",mark=", (marked44 ? "yes" : "no"), ",has44=", (has44 ? "yes" : "no"), ",has43=", (has43 ? "yes" : "no"),
							",pending=", (publication.reservationPending() ? "yes" : "no"));
					else if (!shape44)
						f44Why = text("shape:changes=", p44.scene.changes.size(), ",base=", p44.scene.baseSeq, ",next=", p44.scene.nextSeq);
					else if (!f44Applied)
						f44Why = text("apply:ok=", (st44.ok ? "yes" : "no"), ",reason=", st44.reason, ",seq=", m44.appliedSeq,
							",updates=", m44.appliedUpdates, ",node12v=", (node12Applied != nullptr ? node12Applied->materialVersion : 0));
				}
				else
				{
					f44Why = text("tryBegin44:", res44.reason);
				}
				const bool cancelOk = f7PendingOk && f7AppliedOk && f42Ok && cancelIssued && cancelState && cancelShape && f44Issued && f44Applied;
				std::string why = cancelWhy.empty() ? f44Why : cancelWhy;
				if (!f7PendingOk || !f7AppliedOk || !f42Ok)
					why = text("base:", f7PendingOk ? "" : baseWhy, f7AppliedOk ? "" : f7Why);
				sub.add("cancel", cancelOk, text("abandonedFrame=43,abandonedSeq=10,extractionNotified=yes,notificationCleared=no,frame43DeltaChanges=1,frame43MaterialVersion=9,reservationReleased=yes,reusedSeq=10,frame44Key=21/1,frame44Changes=1,abandonedNeverApplied=yes,staleEditLeaked=",
					(node12Applied != nullptr && node12Applied->materialVersion != 2 ? "yes" : "no"),
					",publishedSeq=10,publishedFrame=44,appliedSeq=", scene.summary().appliedSeq,
					cancelOk ? "" : text(",why=", why.empty() ? "assert" : why)));
			}

			// F45: nothing changed since F44 -> empty incremental packet.
			const std::uint64_t digestAfterF44 = scene.summary().contentDigest;
			FramePacket p45;
			const bool s45 = frameStep(45, specs44, &p45, &stepError);
			{
				const RenderScene::Summary m45 = scene.summary();
				const RuntimeFrameExtraction::Stats e45 = extraction.stats();
				const bool ok = s45 && p45.scene.full == false && p45.scene.changes.empty()
					&& p45.scene.baseSeq == 10 && p45.scene.nextSeq == 11 && p45.scene.frameId == 45 && p45.scene.publicationSeq == 11
					&& m45.appliedSeq == 11 && m45.lastFrameId == 45 && m45.emptyDeltas == 2 && m45.deltaApplies == 10
					&& m45.fullApplies == 1 && m45.appliedCreates == 7 && m45.appliedUpdates == 11 && m45.appliedRemoves == 1
					&& m45.proxyCount == 6 && !m45.faulted && m45.rejectedApplies == 0
					&& m45.contentDigest == digestAfterF44 && m45.contentDigest == scene.computeContentDigest()
					&& e45.lastWasFull == false && e45.lastChanges == 0 && e45.lastCreates == 0 && e45.lastUpdates == 0
					&& e45.lastRemoves == 0 && e45.lastVisitedNodes == 6 && e45.emptyPackets == 2 && e45.lastFrozenFrameId == 45;
				sub.add("empty-delta", ok, text("changes=0,kind=none,baseSeq=10,nextSeq=11,publicationSeq=11,appliedSeq=", m45.appliedSeq,
					",lastFrameId=", m45.lastFrameId, ",emptyDeltas=", m45.emptyDeltas, ",deltaApplies=", m45.deltaApplies,
					",fullApplies=", m45.fullApplies, ",digestUnchanged=", (m45.contentDigest == digestAfterF44 ? "yes" : "no"),
					",visited=", e45.lastVisitedNodes, ",extEmptyPackets=", e45.emptyPackets,
					ok ? "" : text(",why=", s45 ? "assert" : text("step:", stepError))));
			}

			// Recovery: a bogus delta from the old sequence (base 8 vs applied
			// 11) faults the current epoch; every later same-epoch apply is
			// rejected as epoch-faulted; only a full packet of a new epoch
			// recovers the scene.
			const RenderScene::Summary mBeforeBogus = scene.summary();
			const std::uint64_t digestAt11 = mBeforeBogus.contentDigest;
			SceneDelta bogus;
			{
				bogus = p44.scene;
				bogus.frameId = 46;
				bogus.baseSeq = 8;
				bogus.nextSeq = 9;
				bogus.publicationSeq = 9;
			}
			const RenderScene::ApplyStatus bogus1 = scene.apply(bogus);
			const RenderScene::Summary smBogus1 = scene.summary();
			const bool bogus1Ok = !bogus1.ok && bogus1.reason == "base-seq-gap" && bogus1.phase == "sequence"
				&& smBogus1.faulted && smBogus1.faultReason == "base-seq-gap" && smBogus1.appliedSeq == 11
				&& smBogus1.lastFrameId == 45 && smBogus1.proxyCount == 6 && smBogus1.rejectedApplies == 1
				&& smBogus1.lastRejectReason == "base-seq-gap" && smBogus1.lastRejectPhase == "sequence"
				&& smBogus1.contentDigest == digestAt11 && scene.computeContentDigest() == digestAt11;
			const RenderScene::ApplyStatus bogus2 = scene.apply(bogus);
			const RenderScene::Summary smBogus2 = scene.summary();
			const bool bogus2Ok = !bogus2.ok && bogus2.reason == "epoch-faulted" && bogus2.phase == "epoch"
				&& smBogus2.faulted && !smBogus2.faultReason.empty() && smBogus2.appliedSeq == 11
				&& smBogus2.lastFrameId == 45 && smBogus2.proxyCount == 6 && smBogus2.rejectedApplies == 2
				&& smBogus2.lastRejectReason == "epoch-faulted" && smBogus2.lastRejectPhase == "epoch"
				&& smBogus2.contentDigest == digestAt11 && scene.computeContentDigest() == digestAt11;
			const bool bogusPartOk = bogus1Ok && bogus2Ok;
			const std::string bogusObs = text("bogus1=", bogus1.reason, "/", bogus1.phase, ",bogus2=", bogus2.reason, "/", bogus2.phase,
				",faulted=", (smBogus2.faulted ? "yes" : "no"), ",faultReason=", (smBogus2.faultReason.empty() ? "-" : smBogus2.faultReason),
				",appliedSeq=", smBogus2.appliedSeq,
				",rejected=", smBogus2.rejectedApplies, ",digestUnchanged=", (smBogus2.contentDigest == digestAt11 ? "yes" : "no"));

			// Epoch 2 full packet: all nodes are re-created in the new epoch;
			// node 12 additionally carries material version 3 / flags 5.
			std::vector<NodeSpec> specsE2 = specs;
			for (NodeSpec& node : specsE2)
			{
				node.generation = 0;
				if (node.stableId == 12)
				{
					node.materialVersion = 3;
					node.materialFlags = 0x5u;
				}
			}
			const ExtractionInput inE2 = buildSceneInput(specsE2, epoch2, 20, 1);
			const PublicationStub::Reservation res48 = publication.tryBegin(epoch2, 48);
			FramePacket p48;
			bool recIssued = false;
			bool recShape = false;
			bool recApplied = false;
			std::string recWhy;
			if (res48.ok)
			{
				p48 = extraction.freeze(inE2, res48.ticket);
				const PublicationStub::Result published48 = publication.publish(res48.ticket);
				const bool marked48 = extraction.markPublished(48);
				const RuntimeFrameExtraction::Stats e48 = extraction.stats();
				recIssued = res48.ticket.frameId == 48 && res48.ticket.sceneEpoch == epoch2
					&& res48.ticket.publicationSeq == 1 && published48.ok && marked48;
				bool createShape = p48.scene.changes.size() == 6;
				const Id expectIds[6] = { 10, 11, 12, 20, 21, 30 };
				for (std::size_t i = 0; createShape && i < 6; ++i)
				{
					const ProxyChange& ch = p48.scene.changes[i];
					createShape = ch.kind == ProxyChangeKind::Create && ch.key.sceneEpoch == epoch2
						&& ch.key.stableId == expectIds[i] && ch.key.generation == 1
						&& ch.mask == kAllRenderProxyFields && ch.value.key == ch.key
						&& ch.value.traversalOrder == static_cast<std::uint32_t>(i);
				}
				recShape = p48.scene.full == true && p48.scene.sceneEpoch == epoch2 && p48.scene.baseSeq == 0
					&& p48.scene.nextSeq == 1 && p48.scene.publicationSeq == 1 && p48.scene.frameId == 48
					&& createShape && e48.fullPackets == 2 && e48.lastWasFull && e48.epoch == epoch2
					&& e48.lastFrozenFrameId == 48 && e48.publishedPackets == 12 && e48.abandonedPackets == 1;
				if (!recIssued)
					recWhy = text("res:seq=", res48.ticket.publicationSeq, ",epoch=", res48.ticket.sceneEpoch,
						",pub=", (published48.ok ? "yes" : "no"), ",reason=", published48.reason, ",mark=", (marked48 ? "yes" : "no"));
				else if (!recShape)
					recWhy = text("shape:full=", (p48.scene.full ? "yes" : "no"), ",epoch=", p48.scene.sceneEpoch,
						",base=", p48.scene.baseSeq, ",next=", p48.scene.nextSeq, ",changes=", p48.scene.changes.size(),
						",fullPackets=", e48.fullPackets, ",publishedPackets=", e48.publishedPackets, ",abandoned=", e48.abandonedPackets);
				if (recIssued && recShape)
				{
					const RenderScene::ApplyStatus st48 = scene.apply(p48.scene);
					const RenderScene::Summary m48 = scene.summary();
					const RenderProxy* byIdentity30 = scene.findByIdentity(30);
					const RenderProxy* byIdentity12 = scene.findByIdentity(12);
					bool allEpoch2 = m48.proxyCount == 6;
					for (const RenderProxy& proxy : scene.list())
						allEpoch2 = allEpoch2 && proxy.key.sceneEpoch == epoch2;
					recApplied = st48.ok && m48.sceneEpoch == epoch2 && m48.appliedSeq == 1 && m48.lastFrameId == 48
						&& m48.proxyCount == 6 && m48.fullApplies == 2 && !m48.faulted && m48.rejectedApplies == 2
						&& m48.contentDigest == scene.computeContentDigest() && m48.contentDigest != digestAt11
						&& byIdentity30 != nullptr && byIdentity30->key == ProxyKey{ epoch2, 30, 1 }
						&& scene.find(ProxyKey{ epoch, 30, 1 }) == nullptr && scene.find(ProxyKey{ epoch, 30, 2 }) == nullptr
						&& scene.find(ProxyKey{ epoch2, 30, 1 }) != nullptr
						&& byIdentity12 != nullptr && byIdentity12->materialVersion == 3 && byIdentity12->materialFlags == 0x5u
						&& scene.find(ProxyKey{ epoch2, 10, 1 }) != nullptr && allEpoch2;
					if (!recApplied)
						recWhy = text("apply:ok=", (st48.ok ? "yes" : "no"), ",reason=", st48.reason, ",epoch=", m48.sceneEpoch,
							",seq=", m48.appliedSeq, ",full=", m48.fullApplies, ",faulted=", (m48.faulted ? "yes" : "no"),
							",rejected=", m48.rejectedApplies, ",oldGen=", (scene.find(ProxyKey{ epoch, 30, 2 }) != nullptr ? "leaked" : "none"),
							",id30=", (byIdentity30 != nullptr ? byIdentity30->key.sceneEpoch : 0));
				}
			}
			else
			{
				recWhy = text("tryBegin48:", res48.reason);
			}
			{
				const bool ok = bogusPartOk && recIssued && recShape && recApplied;
				sub.add("new-epoch-recovery", ok, text(bogusObs, ",newEpoch=", epoch2, ",fullPacket=yes,creates=6,allGen=1,oldEpochLookups=none,byIdentity30=2/30/1,node12MaterialVersion=3,flags=5,appliedSeq=",
					scene.summary().appliedSeq, ",fullApplies=", scene.summary().fullApplies,
					ok ? "" : text(",why=", recWhy.empty() ? "assert" : recWhy)));
			}

			// A stale-epoch delta (epoch 1) must be rejected as stale-epoch
			// without faulting epoch 2 and without touching any proxy.
			{
				const RenderScene::Summary mPre = scene.summary();
				const std::uint64_t digestE2 = mPre.contentDigest;
				std::vector<RenderProxy> listPre = scene.list();
				SceneDelta stale;
				stale.sceneEpoch = epoch;
				stale.frameId = 49;
				stale.publicationSeq = 11;
				stale.baseSeq = 10;
				stale.nextSeq = 11;
				stale.full = false;
				const RenderProxy* node10E2 = scene.find(ProxyKey{ epoch2, 10, 1 });
				if (node10E2 != nullptr)
				{
					ProxyChange ch;
					ch.kind = ProxyChangeKind::Update;
					ch.key = ProxyKey{ epoch, 10, 1 };
					ch.mask = kMaskMaterial;
					ch.value = *node10E2;
					ch.value.key = ch.key;
					ch.value.materialVersion = 99;
					ch.value.materialFlags = 0x7Fu;
					stale.changes.push_back(ch);
				}
				const RenderScene::ApplyStatus staleStatus = scene.apply(stale);
				const RenderScene::Summary mStale = scene.summary();
				const RenderProxy* still10 = scene.find(ProxyKey{ epoch2, 10, 1 });
				bool listSame = listPre.size() == scene.list().size();
				for (std::size_t i = 0; listSame && i < listPre.size(); ++i)
				{
					const RenderProxy& a = listPre[i];
					const RenderProxy& b = scene.list()[i];
					listSame = a.key == b.key && nearMat4(a.world, b.world) && nearMat3(a.normal, b.normal)
						&& a.mesh == b.mesh && a.meshVersion == b.meshVersion && a.material == b.material
						&& a.materialVersion == b.materialVersion && a.materialFlags == b.materialFlags
						&& a.drawLayer == b.drawLayer && a.blend == b.blend && a.castShadow == b.castShadow
						&& a.projection == b.projection && a.instancingBatchKey == b.instancingBatchKey
						&& a.traversalOrder == b.traversalOrder && nearVec3(a.boundsMin, b.boundsMin) && nearVec3(a.boundsMax, b.boundsMax);
				}
				const bool ok = !staleStatus.ok && staleStatus.reason == "stale-epoch" && staleStatus.phase == "epoch"
					&& !mStale.faulted && mStale.appliedSeq == 1 && mStale.lastFrameId == 48 && mStale.proxyCount == 6
					&& mStale.sceneEpoch == epoch2 && mStale.rejectedApplies == 3
					&& mStale.lastRejectReason == "stale-epoch" && mStale.lastRejectPhase == "epoch"
					&& mStale.contentDigest == digestE2 && scene.computeContentDigest() == digestE2 && listSame
					&& node10E2 != nullptr && still10 != nullptr && still10->materialVersion == 2 && still10->materialFlags == 0x5u
					&& still10->material == materialHandle(1, 1) && scene.find(ProxyKey{ epoch, 10, 1 }) == nullptr;
				sub.add("stale-epoch-ignored", ok, text("reason=", staleStatus.reason, "/", staleStatus.phase,
					",faulted=", (mStale.faulted ? "yes" : "no"), ",appliedSeq=", mStale.appliedSeq, ",lastFrameId=", mStale.lastFrameId,
					",sceneEpoch=", mStale.sceneEpoch, ",rejected=", mStale.rejectedApplies,
					",digestUnchanged=", (mStale.contentDigest == digestE2 ? "yes" : "no"),
					",node10Version=", (still10 != nullptr ? still10->materialVersion : 0),
					",node10Flags=", (still10 != nullptr ? still10->materialFlags : 0),
					",oldEpochLookup=", (scene.find(ProxyKey{ epoch, 10, 1 }) == nullptr ? "none" : "leaked"),
					ok ? "" : ",FAIL,why=", (!staleStatus.ok ? "" : "accepted"), ",listSame=", (listSame ? "yes" : "no")));
			}

			{
				const RenderScene::Summary sum = scene.summary();
				std::cout << "FrameSceneStats case=delta"
					<< " nodes=" << scene.list().size()
					<< " frames=" << (sum.fullApplies + sum.deltaApplies)
					<< " fullApplies=" << sum.fullApplies
					<< " deltaApplies=" << sum.deltaApplies
					<< " emptyDeltas=" << sum.emptyDeltas
					<< " creates=" << sum.appliedCreates
					<< " updates=" << sum.appliedUpdates
					<< " removes=" << sum.appliedRemoves << std::endl;
				std::string legacyObserved;
				const bool legacy = legacyCountersZero(&legacyObserved);
				std::cout << "FrameSceneLegacyCounters " << legacyObserved << std::endl;
				sub.add("legacy-counters-zero", legacy, legacyObserved);
			}
			emitFrameCheck(sub, "delta");
			return sub.count > 0 && sub.allPassed;
		}

		bool runSceneCaseIdle()
		{
			SubcheckLog sub{ "T09" };
			const Id epoch = 1;
			const Id kNodeCount = 128;
			const Id kIdleFrames = 300;
			const Id leafId = 128;

			// 128 nodes over a deep hierarchy (root 1 -> 2 -> 10 -> 11 -> 14,
			// plus branches); leaf 128 is the only node that will move.
			std::vector<NodeSpec> specs;
			specs.reserve(kNodeCount);
			for (Id id = 1; id <= kNodeCount; ++id)
			{
				Id parent = 0;
				if (id >= 2 && id <= 9)
					parent = 1;
				else if (id >= 10 && id <= 39)
					parent = 2;
				else if (id >= 40 && id <= 59)
					parent = 3;
				else if (id >= 60 && id <= 79)
					parent = 4;
				else if (id >= 80 && id <= 94)
					parent = 5;
				else if (id >= 95 && id <= 104)
					parent = 6;
				else if (id >= 105 && id <= 114)
					parent = 7;
				else if (id >= 115 && id <= 122)
					parent = 8;
				else if (id >= 123 && id <= 128)
					parent = 9;
				if (id >= 11 && id <= 13)
					parent = 10;
				if (id == 14)
					parent = 11;
				NodeSpec node;
				node.stableId = id;
				node.parent = parent;
				node.generation = 0;
				node.local = id == 1 ? glm::mat4(1.0f)
					: translateOf(static_cast<float>(id) * 0.25f, static_cast<float>(id % 5) * 0.5f, static_cast<float>(id % 3) * 0.25f);
				node.mesh = meshHandle((id % 8) + 1);
				node.meshVersion = 1;
				node.material = materialHandle((id % 4) + 1);
				node.materialVersion = 1;
				node.materialFlags = 1;
				node.drawLayer = static_cast<std::uint8_t>(id % 3);
				node.blend = false;
				node.castShadow = true;
				node.projection = true;
				node.instancingBatchKey = id;
				node.boundsValid = true;
				specs.push_back(node);
			}

			RenderScene scene;
			RuntimeFrameExtraction extraction;
			PublicationStub publication;
			const ExtractionInput idle = buildSceneInput(specs, epoch, 1, 1);

			std::uint64_t digest1 = 0;
			Id stableFrames = 0;
			Id seqFrames = 0;
			bool coldOk = false;
			std::string loopError;
			for (Id frameId = 1; frameId <= kIdleFrames; ++frameId)
			{
				const PublicationStub::Reservation reservation = publication.tryBegin(epoch, frameId);
				if (!reservation.ok)
				{
					loopError = text("tryBegin@", frameId, ":", reservation.reason);
					break;
				}
				const FramePacket packet = extraction.freeze(idle, reservation.ticket);
				const PublicationStub::Result published = publication.publish(reservation.ticket);
				const bool marked = extraction.markPublished(frameId);
				const RenderScene::ApplyStatus status = scene.apply(packet.scene);
				const RenderScene::Summary sum = scene.summary();
				const RuntimeFrameExtraction::Stats est = extraction.stats();
				if (frameId == 1)
				{
					digest1 = sum.contentDigest;
					bool coldShapes = packet.blocks != nullptr && packet.scene.full == true && packet.scene.sceneEpoch == epoch
						&& packet.scene.baseSeq == 0 && packet.scene.nextSeq == 1 && packet.scene.publicationSeq == 1
						&& packet.scene.frameId == 1 && packet.scene.changes.size() == kNodeCount;
					for (std::size_t i = 0; coldShapes && i < packet.scene.changes.size(); ++i)
					{
						const ProxyChange& ch = packet.scene.changes[i];
						const Id id = static_cast<Id>(i) + 1;
						coldShapes = ch.kind == ProxyChangeKind::Create && ch.key == ProxyKey{ epoch, id, 1 }
							&& ch.mask == kAllRenderProxyFields && ch.value.key == ch.key
							&& ch.value.traversalOrder == static_cast<std::uint32_t>(i);
					}
					coldOk = coldShapes && digest1 != 0 && est.lastVisitedNodes == kNodeCount
						&& est.visitedNodesTotal == kNodeCount && est.lastCreates == kNodeCount && est.creates == kNodeCount
						&& est.updates == 0 && est.removes == 0 && est.lastChanges == kNodeCount && est.lastWasFull
						&& est.fullPackets == 1 && est.lastFrozenFrameId == 1 && est.lastPublishedFrameId == 1;
				}
				const bool perFrame = published.ok && marked && status.ok
					&& packet.blocks != nullptr && packet.scene.full == (frameId == 1)
					&& packet.scene.changes.size() == (frameId == 1 ? kNodeCount : 0u)
					&& packet.scene.baseSeq == frameId - 1 && packet.scene.nextSeq == frameId
					&& packet.scene.publicationSeq == frameId && packet.scene.frameId == frameId
					&& sum.sceneEpoch == epoch && sum.appliedSeq == frameId && sum.lastFrameId == frameId
					&& sum.emptyDeltas == frameId - 1 && sum.fullApplies == 1 && sum.deltaApplies == frameId - 1
					&& sum.appliedCreates == kNodeCount && sum.appliedUpdates == 0 && sum.appliedRemoves == 0
					&& sum.proxyCount == kNodeCount && sum.rejectedApplies == 0 && !sum.faulted
					&& sum.contentDigest == digest1 && sum.contentDigest == scene.computeContentDigest()
					&& est.lastVisitedNodes == kNodeCount && est.visitedNodesTotal == kNodeCount * frameId
					&& est.lastChanges == (frameId == 1 ? kNodeCount : 0u)
					&& est.lastCreates == (frameId == 1 ? kNodeCount : 0u)
					&& est.lastUpdates == 0 && est.lastRemoves == 0 && est.lastWasFull == (frameId == 1)
					&& est.emptyPackets == frameId - 1 && est.fullPackets == 1 && est.creates == kNodeCount
					&& est.updates == 0 && est.removes == 0 && est.freezeCount == frameId
					&& est.publishedPackets == frameId && est.lastFrozenFrameId == frameId
					&& est.lastPublishedFrameId == frameId;
				if (perFrame)
					++stableFrames;
				const bool seqThisFrame = status.ok && packet.scene.frameId == frameId
					&& packet.scene.baseSeq == frameId - 1 && packet.scene.nextSeq == frameId
					&& packet.scene.publicationSeq == frameId && sum.appliedSeq == frameId && sum.lastFrameId == frameId;
				if (seqThisFrame)
					++seqFrames;
				if (!perFrame && loopError.empty())
					loopError = text("frame", frameId, ":apply=", (status.ok ? "ok" : status.reason), ",seq=", sum.appliedSeq,
						",empty=", sum.emptyDeltas, ",deltaApplies=", sum.deltaApplies, ",changes=", packet.scene.changes.size(),
						",visited=", est.lastVisitedNodes, ",emptyPackets=", est.emptyPackets, ",creates=", est.creates);
			}
			const bool idleOk = loopError.empty() && stableFrames == kIdleFrames;
			const RenderScene::Summary smIdle = scene.summary();
			const RuntimeFrameExtraction::Stats esIdle = extraction.stats();

			sub.add("cold-first-frame-builds-only-what-needed", coldOk,
				text("coldFrames=1,coldVisited=", kNodeCount, ",nodeCount=", kNodeCount, ",coldCreates=", kNodeCount,
					",coldUpdates=0,coldRemoves=0,coldChanges=", kNodeCount, ",changesKey=1..128/1,mask=0x", hex64(kAllRenderProxyFields),
					",keyOrderAscending=yes,fullPacket=yes,blocksAttached=yes,digestNonZero=", (digest1 != 0 ? "yes" : "no")));
			sub.add("idle-only-one-full", idleOk && smIdle.fullApplies == 1 && esIdle.fullPackets == 1 && digest1 != 0,
				text("fullApplies=", smIdle.fullApplies, ",totalFrames=", kIdleFrames, ",extFullPackets=", esIdle.fullPackets,
					",fullPacketCreates=", kNodeCount, ",coldDigestNonZero=", (digest1 != 0 ? "yes" : "no"),
					idleOk ? "" : text(",why=", loopError.empty() ? "unstableFrames" : loopError)));
			sub.add("idle-empty-299", idleOk && smIdle.emptyDeltas == kIdleFrames - 1 && smIdle.deltaApplies == kIdleFrames - 1
				&& esIdle.emptyPackets == kIdleFrames - 1,
				text("emptyDeltas=", smIdle.emptyDeltas, ",deltaApplies=", smIdle.deltaApplies,
					",extEmptyPackets=", esIdle.emptyPackets, ",fullApplies=", smIdle.fullApplies,
					idleOk ? "" : text(",why=", loopError.empty() ? "unstableFrames" : loopError)));
			sub.add("idle-no-changes", idleOk && smIdle.appliedCreates == kNodeCount && smIdle.appliedUpdates == 0
				&& smIdle.appliedRemoves == 0 && esIdle.updates == 0 && esIdle.removes == 0 && esIdle.creates == kNodeCount,
				text("creates=", smIdle.appliedCreates, ",updates=", smIdle.appliedUpdates, ",removes=", smIdle.appliedRemoves,
					",extCreates=", esIdle.creates, ",extUpdates=", esIdle.updates, ",extRemoves=", esIdle.removes,
					",firstChangeCount=", kNodeCount, ",idleChanges=", esIdle.lastChanges,
					idleOk ? "" : text(",why=", loopError.empty() ? "unstableFrames" : loopError)));
			sub.add("idle-seq-monotonic", idleOk && seqFrames == kIdleFrames && smIdle.appliedSeq == kIdleFrames
				&& smIdle.lastFrameId == kIdleFrames && publication.lastPublishedSeq() == kIdleFrames
				&& publication.lastPublishedFrameId() == kIdleFrames,
				text("appliedSeq=", smIdle.appliedSeq, ",lastFrameId=", smIdle.lastFrameId, ",seqFrames=", seqFrames,
					",publishedSeq=", publication.lastPublishedSeq(), ",publishedFrame=", publication.lastPublishedFrameId(),
					",baseSeqNext=ok,baseSeqLast=", kIdleFrames - 1,
					idleOk ? "" : text(",why=", loopError.empty() ? "unstableFrames" : loopError)));
			sub.add("idle-content-stable", idleOk && stableFrames == kIdleFrames && digest1 == smIdle.contentDigest
				&& smIdle.contentDigest == scene.computeContentDigest() && digest1 != 0,
				text("digest=", hex64(digest1), ",stableFrames=", stableFrames, ",computeMatch=",
					(smIdle.contentDigest == scene.computeContentDigest() ? "yes" : "no"), ",nodeCount=", smIdle.proxyCount,
					",uniqueDigests=1", idleOk ? "" : text(",why=", loopError.empty() ? "unstableFrames" : loopError)));

			std::cout << "FrameSceneStats case=idle"
				<< " nodes=" << smIdle.proxyCount
				<< " frames=" << (smIdle.fullApplies + smIdle.deltaApplies)
				<< " fullApplies=" << smIdle.fullApplies
				<< " deltaApplies=" << smIdle.deltaApplies
				<< " emptyDeltas=" << smIdle.emptyDeltas
				<< " creates=" << smIdle.appliedCreates
				<< " updates=" << smIdle.appliedUpdates
				<< " removes=" << smIdle.appliedRemoves << std::endl;

			// Frame 301: move only the leaf (stable id 128, traversal order
			// 127) by +1 on X. Exactly one Update for that leaf must be emitted
			// and every other proxy must keep its applied world.
			const glm::mat4 leafWorldBefore = worldOf(specs, leafId);
			const glm::mat4 leafWorldAfter = translateOf(1.0f, 0.0f, 0.0f) * leafWorldBefore;
			const RenderProxy* leafBefore = scene.findByIdentity(leafId);
			const bool leafBeforeOk = leafBefore != nullptr && nearMat4(leafBefore->world, leafWorldBefore)
				&& leafBefore->traversalOrder == 127u && leafBefore->key == ProxyKey{ epoch, leafId, 1 };
			std::vector<NodeSpec> moved = specs;
			moved[127].local = translateOf(moved[127].local[3][0] + 1.0f, moved[127].local[3][1], moved[127].local[3][2]);
			const ExtractionInput inMove = buildSceneInput(moved, epoch, 1, 1);

			FramePacket pMove;
			bool moveIssued = false;
			bool moveShape = false;
			bool moveApplied = false;
			std::string moveWhy;
			bool othersUnchanged = false;
			{
				const PublicationStub::Reservation reservation = publication.tryBegin(epoch, 301);
				if (reservation.ok)
				{
					pMove = extraction.freeze(inMove, reservation.ticket);
					const PublicationStub::Result published = publication.publish(reservation.ticket);
					const bool marked = extraction.markPublished(301);
					const RenderScene::ApplyStatus status = scene.apply(pMove.scene);
					const RenderScene::Summary sm = scene.summary();
					const RuntimeFrameExtraction::Stats es = extraction.stats();
					const RenderProxy* leafAfter = scene.findByIdentity(leafId);
					const RenderProxy* r1 = scene.find(ProxyKey{ epoch, 1, 1 });
					const RenderProxy* r9 = scene.find(ProxyKey{ epoch, 9, 1 });
					const RenderProxy* r127 = scene.find(ProxyKey{ epoch, 127, 1 });
					othersUnchanged = r1 != nullptr && r9 != nullptr && r127 != nullptr
						&& sameWorld(*r1, specs, 1) && sameWorld(*r9, specs, 9) && sameWorld(*r127, specs, 127);
					moveIssued = reservation.ticket.frameId == 301 && reservation.ticket.sceneEpoch == epoch
						&& reservation.ticket.publicationSeq == 301 && published.ok && marked;
					const std::uint32_t expectMask = kMaskTransform | kMaskBounds;
					bool shapeOk = pMove.scene.full == false && pMove.scene.changes.size() == 1
						&& pMove.scene.baseSeq == 300 && pMove.scene.nextSeq == 301
						&& pMove.scene.frameId == 301 && pMove.scene.publicationSeq == 301;
					if (shapeOk)
					{
						const ProxyChange& ch = pMove.scene.changes[0];
						shapeOk = ch.kind == ProxyChangeKind::Update && ch.key == ProxyKey{ epoch, leafId, 1 }
							&& ch.mask == expectMask && ch.value.key == ch.key
							&& ch.value.parentStableId == 9 && ch.value.parentGeneration == 1
							&& ch.value.traversalOrder == 127u
							&& nearMat4(ch.value.world, leafWorldAfter)
							&& nearMat3(ch.value.normal, normalOf(leafWorldAfter))
							&& ch.value.mesh == meshHandle((leafId % 8) + 1);
					}
					moveShape = moveIssued && shapeOk;
					const bool extOk = es.lastVisitedNodes == kNodeCount && es.visitedNodesTotal == kNodeCount * 301
						&& es.lastChanges == 1 && es.lastCreates == 0 && es.lastUpdates == 1 && es.lastRemoves == 0
						&& es.updates == 1 && es.creates == kNodeCount && es.removes == 0
						&& es.lastWasFull == false && es.emptyPackets == 299 && es.fullPackets == 1
						&& es.freezeCount == 301 && es.publishedPackets == 301 && es.lastFrozenFrameId == 301
						&& es.lastPublishedFrameId == 301;
					moveApplied = status.ok && sm.appliedSeq == 301 && sm.lastFrameId == 301 && sm.emptyDeltas == 299
						&& sm.deltaApplies == 300 && sm.fullApplies == 1 && sm.appliedCreates == kNodeCount
						&& sm.appliedUpdates == 1 && sm.appliedRemoves == 0 && sm.proxyCount == kNodeCount
						&& !sm.faulted && sm.rejectedApplies == 0 && sm.contentDigest == scene.computeContentDigest()
						&& sm.contentDigest != digest1
						&& leafAfter != nullptr && leafAfter->key == ProxyKey{ epoch, leafId, 1 }
						&& nearMat4(leafAfter->world, leafWorldAfter)
						&& nearMat3(leafAfter->normal, normalOf(leafWorldAfter))
						&& leafAfter->parentStableId == 9 && leafAfter->parentGeneration == 1
						&& leafAfter->traversalOrder == 127u
						&& othersUnchanged && extOk;
					if (!moveIssued)
						moveWhy = text("issue:seq=", reservation.ticket.publicationSeq, ",pub=", (published.ok ? "yes" : "no"), ",mark=", (marked ? "yes" : "no"));
					else if (!shapeOk)
						moveWhy = text("shape:changes=", pMove.scene.changes.size(), ",base=", pMove.scene.baseSeq, ",next=", pMove.scene.nextSeq,
							",kind=", (pMove.scene.changes.empty() ? -1 : static_cast<int>(pMove.scene.changes[0].kind)),
							",mask=0x", (pMove.scene.changes.empty() ? std::string("0") : hex64(pMove.scene.changes[0].mask)));
					else if (!moveApplied)
						moveWhy = text("apply:ok=", (status.ok ? "yes" : "no"), ",reason=", status.reason, ",seq=", sm.appliedSeq,
							",updates=", sm.appliedUpdates, ",empty=", sm.emptyDeltas, ",deltaApplies=", sm.deltaApplies,
							",digestChanged=", (sm.contentDigest != digest1 ? "yes" : "no"), ",extVisited=", es.lastVisitedNodes,
							",extChanges=", es.lastChanges, ",extUpdates=", es.lastUpdates, ",others=", (othersUnchanged ? "yes" : "no"));
				}
				else
				{
					moveWhy = text("tryBegin301:", reservation.reason);
				}
			}

			// Frame 302: roll the leaf back to its idle local transform. The
			// restored content digest must equal the idle digest exactly.
			const ExtractionInput inRollback = buildSceneInput(specs, epoch, 1, 1);
			FramePacket pBack;
			bool backIssued = false;
			bool backShape = false;
			bool backApplied = false;
			std::string backWhy;
			bool restoredOthers = false;
			{
				const PublicationStub::Reservation reservation = publication.tryBegin(epoch, 302);
				if (reservation.ok)
				{
					pBack = extraction.freeze(inRollback, reservation.ticket);
					const PublicationStub::Result published = publication.publish(reservation.ticket);
					const bool marked = extraction.markPublished(302);
					const RenderScene::ApplyStatus status = scene.apply(pBack.scene);
					const RenderScene::Summary sm = scene.summary();
					const RuntimeFrameExtraction::Stats es = extraction.stats();
					const RenderProxy* leafAfter = scene.findByIdentity(leafId);
					const RenderProxy* r1 = scene.find(ProxyKey{ epoch, 1, 1 });
					const RenderProxy* r9 = scene.find(ProxyKey{ epoch, 9, 1 });
					const RenderProxy* r127 = scene.find(ProxyKey{ epoch, 127, 1 });
					restoredOthers = r1 != nullptr && r9 != nullptr && r127 != nullptr
						&& sameWorld(*r1, specs, 1) && sameWorld(*r9, specs, 9) && sameWorld(*r127, specs, 127);
					backIssued = reservation.ticket.frameId == 302 && reservation.ticket.sceneEpoch == epoch
						&& reservation.ticket.publicationSeq == 302 && published.ok && marked;
					const std::uint32_t expectMask = kMaskTransform | kMaskBounds;
					bool shapeOk = pBack.scene.full == false && pBack.scene.changes.size() == 1
						&& pBack.scene.baseSeq == 301 && pBack.scene.nextSeq == 302
						&& pBack.scene.frameId == 302 && pBack.scene.publicationSeq == 302;
					if (shapeOk)
					{
						const ProxyChange& ch = pBack.scene.changes[0];
						shapeOk = ch.kind == ProxyChangeKind::Update && ch.key == ProxyKey{ epoch, leafId, 1 }
							&& ch.mask == expectMask && ch.value.key == ch.key
							&& ch.value.parentStableId == 9 && ch.value.parentGeneration == 1
							&& ch.value.traversalOrder == 127u
							&& nearMat4(ch.value.world, leafWorldBefore)
							&& nearMat3(ch.value.normal, normalOf(leafWorldBefore));
					}
					backShape = backIssued && shapeOk;
					const bool extOk = es.lastVisitedNodes == kNodeCount && es.visitedNodesTotal == kNodeCount * 302
						&& es.lastChanges == 1 && es.lastCreates == 0 && es.lastUpdates == 1 && es.lastRemoves == 0
						&& es.updates == 2 && es.creates == kNodeCount && es.removes == 0
						&& es.lastWasFull == false && es.emptyPackets == 299 && es.fullPackets == 1
						&& es.freezeCount == 302 && es.publishedPackets == 302 && es.lastFrozenFrameId == 302
						&& es.lastPublishedFrameId == 302;
					backApplied = status.ok && sm.appliedSeq == 302 && sm.lastFrameId == 302 && sm.emptyDeltas == 299
						&& sm.deltaApplies == 301 && sm.fullApplies == 1 && sm.appliedCreates == kNodeCount
						&& sm.appliedUpdates == 2 && sm.appliedRemoves == 0 && sm.proxyCount == kNodeCount
						&& !sm.faulted && sm.rejectedApplies == 0 && sm.contentDigest == digest1
						&& sm.contentDigest == scene.computeContentDigest()
						&& leafAfter != nullptr && leafAfter->key == ProxyKey{ epoch, leafId, 1 }
						&& nearMat4(leafAfter->world, leafWorldBefore)
						&& nearMat3(leafAfter->normal, normalOf(leafWorldBefore))
						&& leafAfter->parentStableId == 9 && leafAfter->parentGeneration == 1
						&& leafAfter->traversalOrder == 127u && restoredOthers && extOk;
					if (!backIssued)
						backWhy = text("issue:seq=", reservation.ticket.publicationSeq, ",pub=", (published.ok ? "yes" : "no"), ",mark=", (marked ? "yes" : "no"));
					else if (!shapeOk)
						backWhy = text("shape:changes=", pBack.scene.changes.size(), ",base=", pBack.scene.baseSeq, ",next=", pBack.scene.nextSeq);
					else if (!backApplied)
						backWhy = text("apply:ok=", (status.ok ? "yes" : "no"), ",reason=", status.reason, ",seq=", sm.appliedSeq,
							",updates=", sm.appliedUpdates, ",empty=", sm.emptyDeltas, ",deltaApplies=", sm.deltaApplies,
							",digestRestored=", (sm.contentDigest == digest1 ? "yes" : "no"), ",computeMatch=",
							(sm.contentDigest == scene.computeContentDigest() ? "yes" : "no"), ",extVisited=", es.lastVisitedNodes,
							",extChanges=", es.lastChanges, ",others=", (restoredOthers ? "yes" : "no"));
				}
				else
				{
					backWhy = text("tryBegin302:", reservation.reason);
				}
			}
			const bool leafOk = idleOk && leafBeforeOk && moveIssued && moveShape && moveApplied
				&& backIssued && backShape && backApplied;
			const std::string leafWhy = !idleOk ? (loopError.empty() ? "idleUnstable" : loopError)
				: (!leafBeforeOk ? "leafBeforeMismatch" : (moveWhy.empty() ? backWhy : moveWhy));
			sub.add("idle-leaf-move", leafOk,
				text("leaf=", leafId, ",leafTraversalOrder=127,leafBeforeX=", leafWorldBefore[3][0], ",leafAfterX=", leafWorldAfter[3][0],
					",moveChanges=1,moveMask=0x", hex64(kMaskTransform | kMaskBounds), ",moveKey=128/1,extVisited=128,appliedSeq=301,updates=1,othersUnchanged=",
					(othersUnchanged ? "yes" : "no"), ",digestChanged=", (moveApplied ? "yes" : "no"),
					",rollbackChanges=1,rollbackOrder=302,appliedSeq=302,updates2=", (backApplied ? "yes" : "no"),
					",digestRestored=", (backApplied ? "yes" : "no"), ",proxyCount=128",
					leafOk ? "" : text(",why=", leafWhy.empty() ? "assert" : leafWhy)));

			{
				std::string legacyObserved;
				const bool legacy = legacyCountersZero(&legacyObserved);
				std::cout << "FrameSceneLegacyCounters " << legacyObserved << std::endl;
				sub.add("idle-no-archives", leafOk && legacy, text(legacyObserved, ",archives=0,idleFullExports=0"));
				sub.add("legacy-counters-zero", legacy, legacyObserved);
			}
			emitFrameCheck(sub, "idle");
			return sub.count > 0 && sub.allPassed;
		}
	} // namespace

	bool runFrameSceneVerification(const std::string& sceneCase, const std::string& runId)
	{
		(void)runId;
		try
		{
			if (sceneCase == "T07")
				return runSceneCaseFreeze();
			if (sceneCase == "T08")
				return runSceneCaseDelta();
			if (sceneCase == "T09")
				return runSceneCaseIdle();
			std::cout << "FrameCheck id=" << sceneCase << " case=unknown execution=single passed=no" << std::endl;
			return false;
		}
		catch (const std::exception& error)
		{
			std::cout << "FrameCheck id=" << sceneCase << " case=error execution=single passed=no" << std::endl;
			std::cout << "FrameSceneError " << sanitizeObserved(error.what()) << std::endl;
			return false;
		}
		catch (...)
		{
			std::cout << "FrameCheck id=" << sceneCase << " case=error execution=single passed=no" << std::endl;
			std::cout << "FrameSceneError unknown" << std::endl;
			return false;
		}
	}
}
