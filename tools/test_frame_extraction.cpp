// M3 (07 C03 / contract extract+publication+Frozen) — RuntimeFrameExtraction +
// PublicationStub unit test, end-to-end through RenderScene::apply.
//
// Standalone CPU test: tools/test_frame_extraction.ps1 compiles this file with
// application/RuntimeFrameExtraction.cpp and renderer/scene/RenderScene.cpp
// (cl /std:c++20). No GL, no window, no GT scene.
//
// Coverage: PublicationStub reservation/publish/abandon rules (every rejection
// reason, sequence reuse after abandon, permanent frameId holes, epoch reset);
// first freeze full -> empty delta with seq still advancing; single-field mask
// per RenderProxyField; tree add/delete/insert-front/subtree-remove; parent move
// with child world; shared material bump; order swap; explicit/automatic
// generation (delete+recreate, raise while present, same-generation re-projection
// -> empty delta); forceFull and new-epoch full resetting seq + maxGeneration;
// markDirty watermarks (clear on publish only up to the frozen watermark,
// abandon clears nothing); frozen packet independence from the input; empty
// full and all-removed scene; removed stableId is not emitted as Remove again.
#include "application/RuntimeFrameExtraction.h"
#include "renderer/scene/RenderScene.h"
#include "renderer/ShadowInstanceVisibility.h"
#include <limits>
#include "third_party/glm/gtc/matrix_transform.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace GL_FRAME;
using namespace GL_RUNTIME;

static int g_checks = 0;
static int g_fails = 0;
static void check(bool cond, const char* what, int line)
{
	++g_checks;
	if (!cond)
	{
		++g_fails;
		std::printf("FAIL line %d: %s\n", line, what);
	}
}
#define CHECK(x) check((x), #x, __LINE__)

static bool sameStr(const std::string& a, const std::string& b) { return a == b; }
#define CHECK_STR(a, b) check(sameStr(std::string(a), std::string(b)), #a " == " #b, __LINE__)

static ProjectedNode makeNode(Id id, Id parent = 0, Id parentGen = 0)
{
	ProjectedNode n;
	n.stableId = id;
	n.parentStableId = parent;
	n.parentGeneration = parentGen;
	n.world = glm::mat4(1.0f);
	n.normal = glm::mat3(1.0f);
	n.transformValid = true;
	n.boundsMin = glm::vec3(-1.0f);
	n.boundsMax = glm::vec3(1.0f);
	n.boundsValid = true;
	n.mesh.kind = kProxyHandleMesh;
	n.mesh.slot = static_cast<std::uint32_t>(id);
	n.mesh.generation = 1;
	n.meshVersion = 1;
	n.material.kind = kProxyHandleMaterial;
	n.material.slot = 100;
	n.material.generation = 1;
	n.materialVersion = 1;
	n.materialFlags = 0;
	n.drawLayer = 0;
	n.blend = false;
	n.castShadow = true;
	n.projection = true;
	n.instancingBatchKey = 0;
	return n;
}

static ExtractionInput makeInput(Id epoch)
{
	ExtractionInput in;
	in.sceneEpoch = epoch;
	in.surfaceEpoch = 7;
	in.worldStamp = Stamp{ 3, 42, 9, 5 };
	in.time.worldTime = 1.25;
	in.time.tick = 75;
	in.time.sampleTime = 1.5;
	in.time.gameDt = 0.016;
	in.firstInput = 11;
	in.lastInput = 19;
	in.vfxGeneration = 4;
	in.previewToken = 6;
	return in;
}

static ViewData makeView(Id viewId)
{
	ViewData v;
	v.camera.viewId = viewId;
	v.camera.view = glm::mat4(1.0f);
	v.camera.projection = glm::mat4(2.0f);
	v.camera.eyeWorld = glm::vec3(0.0f, 1.0f, 5.0f);
	v.camera.forwardWorld = glm::vec3(0.0f, 0.0f, -1.0f);
	v.camera.upWorld = glm::vec3(0.0f, 1.0f, 0.0f);
	v.camera.nearPlane = 0.1f;
	v.camera.farPlane = 100.0f;
	v.camera.projectionKind = ProjectionKind::Perspective;
	v.camera.fovY = 50.0f;
	v.camera.pixelX = 0;
	v.camera.pixelY = 0;
	v.camera.pixelWidth = 1280;
	v.camera.pixelHeight = 720;
	v.camera.cameraVersion = 3;
	v.primaryDirectionalLight.direction = glm::vec3(0.3f, -1.0f, -0.2f);
	v.primaryDirectionalLight.color = glm::vec3(1.0f, 0.95f, 0.9f);
	v.primaryDirectionalLight.intensity = 2.0f;
	v.primaryDirectionalLight.castShadow = true;
	v.primaryDirectionalLight.shadowViewProjection = glm::mat4(3.0f);
	v.primaryDirectionalLight.shadowDepthBias = 0.001f;
	v.primaryDirectionalLight.shadowConfigVersion = 2;
	v.ambientLight.color = glm::vec3(0.2f, 0.25f, 0.3f);
	v.ambientLight.intensity = 0.4f;
	v.spotLightPresent = true;
	v.spotLight.position = glm::vec3(1.0f, 2.0f, 3.0f);
	v.spotLight.direction = glm::vec3(0.0f, -1.0f, 0.0f);
	v.spotLight.color = glm::vec3(1.0f, 1.0f, 0.8f);
	v.spotLight.intensity = 5.0f;
	v.spotLight.innerAngle = 10.0f;
	v.spotLight.outerAngle = 20.0f;
	v.pointLights.push_back(PointLightData{ glm::vec3(1.0f, 2.0f, 3.0f), glm::vec3(1.0f, 0.5f, 0.2f), 4.0f });
	v.pointLights.push_back(PointLightData{ glm::vec3(-1.0f, 0.0f, 2.0f), glm::vec3(0.2f, 0.5f, 1.0f), 3.0f });
	v.postProcess.exposure = 1.1f;
	v.postProcess.toneMappingMode = 1;
	v.postProcess.bloomEnabled = true;
	v.postProcess.bloomThreshold = 0.9f;
	v.postProcess.bloomIntensity = 0.05f;
	v.postProcess.bloomIterations = 5;
	v.postProcess.settingsVersion = 8;
	v.postProcess.passConfigVersion = 9;
	return v;
}

static FrameBlocks makeBlocks()
{
	FrameBlocks b;
	b.worldTimeSeconds = 12.5;
	b.timeTick = 750;
	b.worldRevision = 33;
	b.blocks.push_back(FrozenBlock{ "ui.panel", "hello frozen", 4 });
	b.blocks.push_back(FrozenBlock{ "vfx", "spark", 2 });
	b.instances.push_back(FrozenInstanceSource{ "vfx.instances", { glm::vec4(1, 2, 3, 4), glm::vec4(5, 6, 7, 8) }, 6 });
	b.uploads.push_back(FrozenUploadValue{ "upload.0", 99, 7 });
	b.opaqueExtraProxies.push_back("extra.a");
	b.capturePath = "out/capture.ppm";
	return b;
}

static RenderScene::ApplyStatus applyPacket(RenderScene& scene, const FramePacket& packet, int line)
{
	RenderScene::ApplyStatus st = scene.apply(packet.scene);
	if (!st.ok)
		std::printf("  apply rejected at line %d: reason=%s phase=%s detail=%s\n", line, st.reason.c_str(), st.phase.c_str(), st.detail.c_str());
	return st;
}
#define APPLY_OK(scene, packet) check(applyPacket((scene), (packet), __LINE__).ok, "apply ok", __LINE__)

static bool sameProxy(const RenderProxy& a, const RenderProxy& b)
{
	if (!(a.key == b.key)) return false;
	if (a.parentStableId != b.parentStableId || a.parentGeneration != b.parentGeneration) return false;
	if (a.world != b.world || a.normal != b.normal || a.transformValid != b.transformValid) return false;
	if (a.boundsMin != b.boundsMin || a.boundsMax != b.boundsMax || a.boundsValid != b.boundsValid) return false;
	if (!(a.mesh == b.mesh) || a.meshVersion != b.meshVersion) return false;
	if (!(a.material == b.material) || a.materialVersion != b.materialVersion || a.materialFlags != b.materialFlags) return false;
	if (a.drawLayer != b.drawLayer || a.blend != b.blend || a.castShadow != b.castShadow) return false;
	if (a.projection != b.projection || a.instancingBatchKey != b.instancingBatchKey) return false;
	if (a.traversalOrder != b.traversalOrder) return false;
	return true;
}

static void testPublicationStub()
{
	std::printf("== PublicationStub ==\n");
	PublicationStub stub;
	CHECK(stub.epoch() == 0);
	CHECK(stub.lastPublishedSeq() == 0);
	CHECK(stub.lastPublishedFrameId() == 0);
	CHECK(stub.lastFrameId() == 0);
	CHECK(!stub.reservationPending());

	// epoch 0 rejected
	{
		auto r = stub.tryBegin(0, 1);
		CHECK(!r.ok);
		CHECK_STR(r.reason, "epoch-zero");
		CHECK(!stub.reservationPending());
	}
	// frameId 0 rejected
	{
		auto r = stub.tryBegin(1, 0);
		CHECK(!r.ok);
		CHECK_STR(r.reason, "frame-id-reused");
	}
	// first reservation
	Ticket t1;
	{
		auto r = stub.tryBegin(1, 1);
		CHECK(r.ok);
		CHECK(r.ticket.frameId == 1);
		CHECK(r.ticket.sceneEpoch == 1);
		CHECK(r.ticket.publicationSeq == 1);
		CHECK(stub.reservationPending());
		CHECK(stub.reservedFrameId() == 1);
		CHECK(stub.reservedPublicationSeq() == 1);
		t1 = r.ticket;
	}
	// second tryBegin while pending
	{
		auto r = stub.tryBegin(1, 2);
		CHECK(!r.ok);
		CHECK_STR(r.reason, "reservation-pending");
	}
	// publish mismatches leave the reservation intact
	{
		Ticket bad = t1;
		bad.frameId = 99;
		auto r = stub.publish(bad);
		CHECK(!r.ok);
		CHECK_STR(r.reason, "frame-mismatch");
		CHECK(stub.reservationPending());
		bad = t1;
		bad.sceneEpoch = 2;
		r = stub.publish(bad);
		CHECK(!r.ok);
		CHECK_STR(r.reason, "ticket-mismatch");
		bad = t1;
		bad.publicationSeq = 5;
		r = stub.publish(bad);
		CHECK(!r.ok);
		CHECK_STR(r.reason, "sequence-mismatch");
		CHECK(stub.reservationPending());
	}
	// correct publish
	{
		auto r = stub.publish(t1);
		CHECK(r.ok);
		CHECK(!stub.reservationPending());
		CHECK(stub.lastPublishedSeq() == 1);
		CHECK(stub.lastPublishedFrameId() == 1);
		CHECK(stub.lastFrameId() == 1);
		CHECK(stub.publishedFrameIds().size() == 1 && stub.publishedFrameIds()[0] == 1);
		CHECK(stub.abandonedFrameIds().empty());
	}
	// publish with no reservation
	{
		auto r = stub.publish(t1);
		CHECK(!r.ok);
		CHECK_STR(r.reason, "no-reservation");
	}
	// frameId reuse (equal to lastFrameId)
	{
		auto r = stub.tryBegin(1, 1);
		CHECK(!r.ok);
		CHECK_STR(r.reason, "frame-id-reused");
	}
	// abandon: frameId becomes a permanent hole, seq is reused
	Ticket t2;
	{
		auto r = stub.tryBegin(1, 2);
		CHECK(r.ok);
		CHECK(r.ticket.publicationSeq == 2);
		t2 = r.ticket;
		auto a = stub.abandon(t2);
		CHECK(a.ok);
		CHECK(!stub.reservationPending());
		CHECK(stub.lastPublishedSeq() == 1);
		CHECK(stub.lastPublishedFrameId() == 1);
		CHECK(stub.lastFrameId() == 2);
		CHECK(stub.abandonedFrameIds().size() == 1 && stub.abandonedFrameIds()[0] == 2);
	}
	// hole is not reusable
	{
		auto r = stub.tryBegin(1, 2);
		CHECK(!r.ok);
		CHECK_STR(r.reason, "frame-id-reused");
	}
	// next frame reuses seq 2
	Ticket t3;
	{
		auto r = stub.tryBegin(1, 3);
		CHECK(r.ok);
		CHECK(r.ticket.publicationSeq == 2);
		t3 = r.ticket;
		auto p = stub.publish(t3);
		CHECK(p.ok);
		CHECK(stub.lastPublishedSeq() == 2);
		CHECK(stub.lastPublishedFrameId() == 3);
		CHECK(stub.publishedFrameIds().size() == 2 && stub.publishedFrameIds()[1] == 3);
	}
	// newer epoch while pending is rejected; after abandon it resets seq to 1
	{
		auto r = stub.tryBegin(1, 4);
		CHECK(r.ok);
		CHECK(r.ticket.publicationSeq == 3);
		auto r2 = stub.tryBegin(2, 5);
		CHECK(!r2.ok);
		CHECK_STR(r2.reason, "reservation-pending");
		auto a = stub.abandon(r.ticket);
		CHECK(a.ok);
		auto r3 = stub.tryBegin(2, 5);
		CHECK(r3.ok);
		CHECK(r3.ticket.publicationSeq == 1);
		CHECK(r3.ticket.sceneEpoch == 2);
		CHECK(stub.epoch() == 2);
		CHECK(stub.lastPublishedSeq() == 0);
		CHECK(stub.lastPublishedFrameId() == 3); // last successfully published frame, across epochs
		CHECK(stub.lastFrameId() == 5);
		auto p = stub.publish(r3.ticket);
		CHECK(p.ok);
		CHECK(stub.lastPublishedSeq() == 1);
		CHECK(stub.lastPublishedFrameId() == 5);
	}
	// older epoch rejected
	{
		auto r = stub.tryBegin(1, 6);
		CHECK(!r.ok);
		CHECK_STR(r.reason, "stale-epoch");
	}
	// frameId monotonic across epochs
	{
		auto r = stub.tryBegin(2, 5);
		CHECK(!r.ok);
		CHECK_STR(r.reason, "frame-id-reused");
		auto r2 = stub.tryBegin(2, 6);
		CHECK(r2.ok);
		CHECK(r2.ticket.publicationSeq == 2);
		// abandon with wrong ticket
		Ticket bad = r2.ticket;
		bad.frameId = 7;
		auto a = stub.abandon(bad);
		CHECK(!a.ok);
		CHECK_STR(a.reason, "frame-mismatch");
		CHECK(stub.reservationPending());
		bad = r2.ticket;
		bad.publicationSeq = 9;
		a = stub.abandon(bad);
		CHECK(!a.ok);
		CHECK_STR(a.reason, "sequence-mismatch");
		CHECK(stub.reservationPending());
		a = stub.abandon(r2.ticket);
		CHECK(a.ok);
		CHECK(!stub.reservationPending());
	}
	// reset clears everything
	{
		stub.reset();
		CHECK(stub.epoch() == 0);
		CHECK(stub.lastPublishedSeq() == 0);
		CHECK(stub.lastPublishedFrameId() == 0);
		CHECK(stub.lastFrameId() == 0);
		CHECK(!stub.reservationPending());
		CHECK(stub.abandonedFrameIds().empty());
		CHECK(stub.publishedFrameIds().empty());
		auto r = stub.tryBegin(1, 1);
		CHECK(r.ok);
		CHECK(r.ticket.publicationSeq == 1);
	}
}

static void testFirstFullAndEmptyDelta()
{
	std::printf("== first full + empty delta ==\n");
	PublicationStub stub;
	RuntimeFrameExtraction ex;
	RenderScene scene;

	ExtractionInput in = makeInput(1);
	in.nodes.push_back(makeNode(1));
	in.nodes.push_back(makeNode(2, 1, 1));
	in.nodes.push_back(makeNode(3));
	in.views.push_back(makeView(0));
	in.views.push_back(makeView(1));
	in.blocks = makeBlocks();

	auto res = stub.tryBegin(1, 10);
	CHECK(res.ok);
	FramePacket p1 = ex.freeze(in, res.ticket);
	CHECK(p1.scene.full);
	CHECK(p1.scene.sceneEpoch == 1);
	CHECK(p1.scene.frameId == 10);
	CHECK(p1.scene.publicationSeq == 1);
	CHECK(p1.scene.baseSeq == 0);
	CHECK(p1.scene.nextSeq == 1);
	CHECK(p1.scene.changes.size() == 3);
	for (std::size_t i = 0; i < p1.scene.changes.size(); ++i)
	{
		const ProxyChange& c = p1.scene.changes[i];
		CHECK(c.kind == ProxyChangeKind::Create);
		CHECK(c.mask == kAllRenderProxyFields);
		CHECK(c.key.sceneEpoch == 1);
		CHECK(c.key.generation == 1);
		CHECK(c.key.stableId == static_cast<Id>(i + 1));
		CHECK(c.value.key == c.key);
		CHECK(c.value.traversalOrder == static_cast<std::uint32_t>(i));
		CHECK(c.value.parentStableId == (i == 1 ? 1 : 0));
		CHECK(c.value.parentGeneration == (i == 1 ? 1 : 0));
	}
	CHECK(p1.header.ticket == res.ticket);
	CHECK(p1.header.world == in.worldStamp);
	CHECK(p1.header.time.worldTime == 1.25);
	CHECK(p1.header.time.tick == 75);
	CHECK(p1.header.firstInput == 11);
	CHECK(p1.header.lastInput == 19);
	CHECK(p1.header.vfxGeneration == 4);
	CHECK(p1.header.previewToken == 6);
	CHECK(p1.views.size() == 2);
	CHECK(p1.views[1].camera.viewId == 1);
	CHECK(p1.views[1].camera.pixelWidth == 1280);
	CHECK(p1.views[1].pointLights.size() == 2);
	CHECK(p1.blocks != nullptr);
	CHECK(p1.blocks.get() != &in.blocks);
	CHECK(p1.blocks->blocks.size() == 2 && p1.blocks->blocks[0].text == "hello frozen");
	CHECK(p1.blocks->instances.size() == 1 && p1.blocks->instances[0].values[1].w == 8.0f);
	CHECK(p1.blocks->uploads.size() == 1 && p1.blocks->uploads[0].value == 99);
	CHECK(p1.blocks->opaqueExtraProxies.size() == 1 && p1.blocks->opaqueExtraProxies[0] == "extra.a");
	CHECK(p1.blocks->capturePath == "out/capture.ppm");
	CHECK(p1.digest != 0);
	CHECK(p1.digest == packetDigestOf(p1));

	CHECK(ex.stats().freezeCount == 1);
	CHECK(ex.stats().fullPackets == 1);
	CHECK(ex.stats().deltaPackets == 0);
	CHECK(ex.stats().emptyPackets == 0);
	CHECK(ex.stats().creates == 3);
	CHECK(ex.stats().updates == 0);
	CHECK(ex.stats().removes == 0);
	CHECK(ex.stats().lastChanges == 3);
	CHECK(ex.stats().lastCreates == 3);
	CHECK(ex.stats().lastVisitedNodes == 3);
	CHECK(ex.stats().visitedNodesTotal == 3);
	CHECK(ex.stats().lastFrozenFrameId == 10);
	CHECK(ex.stats().lastFreezeWatermark == 0);
	CHECK(ex.stats().lastWasFull);
	CHECK(ex.stats().epoch == 1);
	CHECK(ex.hasPendingFreeze());
	CHECK(ex.pendingFrameId() == 10);

	CHECK(stub.publish(res.ticket).ok);
	APPLY_OK(scene, p1);
	CHECK(scene.summary().appliedSeq == 1);
	CHECK(scene.summary().proxyCount == 3);
	CHECK(scene.summary().fullApplies == 1);
	CHECK(scene.summary().contentDigest == packetDigestOfProxyList(scene.list()));
	CHECK(scene.list().size() == 3);
	CHECK(scene.list()[1].key.stableId == 2 && scene.list()[1].parentStableId == 1);
	CHECK(scene.findByIdentity(2) != nullptr);
	CHECK(ex.markPublished(10));
	CHECK(ex.stats().publishedPackets == 1);
	CHECK(ex.stats().lastPublishedFrameId == 10);
	CHECK(ex.stats().lastPublishedWatermark == 0);
	CHECK(!ex.hasPendingFreeze());
	CHECK(!ex.markPublished(10));
	CHECK(!ex.markAbandoned(10));

	// Identical input: empty delta, seq still advances.
	auto res2 = stub.tryBegin(1, 11);
	CHECK(res2.ok && res2.ticket.publicationSeq == 2);
	FramePacket p2 = ex.freeze(in, res2.ticket);
	CHECK(!p2.scene.full);
	CHECK(p2.scene.sceneEpoch == 1);
	CHECK(p2.scene.frameId == 11);
	CHECK(p2.scene.publicationSeq == 2);
	CHECK(p2.scene.baseSeq == 1);
	CHECK(p2.scene.nextSeq == 2);
	CHECK(p2.scene.changes.empty());
	CHECK(p2.digest != 0 && p2.digest == packetDigestOf(p2));
	CHECK(ex.stats().deltaPackets == 1);
	CHECK(ex.stats().emptyPackets == 1);
	CHECK(ex.stats().lastChanges == 0);
	CHECK(!ex.stats().lastWasFull);
	CHECK(ex.stats().lastFrozenFrameId == 11);
	CHECK(stub.publish(res2.ticket).ok);
	APPLY_OK(scene, p2);
	CHECK(scene.summary().appliedSeq == 2);
	CHECK(scene.summary().deltaApplies == 1);
	CHECK(scene.summary().emptyDeltas == 1);
	CHECK(scene.summary().proxyCount == 3);
	CHECK(ex.markPublished(11));
	CHECK(ex.stats().lastPublishedFrameId == 11);
}

static void testSingleFieldMasks()
{
	std::printf("== single-field masks ==\n");
	PublicationStub stub;
	RuntimeFrameExtraction ex;
	RenderScene scene;
	ExtractionInput in = makeInput(1);
	in.nodes.push_back(makeNode(1));
	in.nodes.push_back(makeNode(2, 1, 1));
	in.nodes.push_back(makeNode(3));

	Id frame = 100;
	auto step = [&](ExtractionInput& input, std::uint32_t expectedMask, ProxyChangeKind expectedKind, std::size_t expectedChanges, const char* label) -> FramePacket
	{
		auto res = stub.tryBegin(1, frame);
		CHECK(res.ok);
		FramePacket p = ex.freeze(input, res.ticket);
		++frame;
		CHECK(p.scene.changes.size() == expectedChanges);
		if (p.scene.changes.size() == expectedChanges && expectedChanges > 0)
		{
			const ProxyChange& c = p.scene.changes[0];
			if (c.kind != expectedKind || c.mask != expectedMask)
				std::printf("  [%s] got kind=%d mask=0x%X expected kind=%d mask=0x%X\n", label, static_cast<int>(c.kind), c.mask, static_cast<int>(expectedKind), expectedMask);
			CHECK(c.kind == expectedKind);
			CHECK(c.mask == expectedMask);
		}
		CHECK(stub.publish(res.ticket).ok);
		RenderScene::ApplyStatus st = applyPacket(scene, p, __LINE__);
		if (!st.ok)
			std::printf("  [%s] apply rejected: %s / %s / %s\n", label, st.reason.c_str(), st.phase.c_str(), st.detail.c_str());
		CHECK(st.ok);
		CHECK(ex.markPublished(res.ticket.frameId));
		return p;
	};

	// initial full
	{
		auto res = stub.tryBegin(1, frame++);
		FramePacket p = ex.freeze(in, res.ticket);
		CHECK(p.scene.full);
		CHECK(stub.publish(res.ticket).ok);
		APPLY_OK(scene, p);
		CHECK(ex.markPublished(res.ticket.frameId));
	}

	// Transform: world + normal
	{
		ExtractionInput next = in;
		next.nodes[1].world = glm::translate(glm::mat4(1.0f), glm::vec3(2.0f, 0.0f, 0.0f));
		next.nodes[1].normal = glm::mat3(1.0f);
		FramePacket p = step(next, static_cast<std::uint32_t>(RenderProxyField::Transform), ProxyChangeKind::Update, 1, "transform");
		CHECK(p.scene.changes[0].key.stableId == 2);
		CHECK(p.scene.changes[0].key.generation == 1);
		CHECK(p.scene.changes[0].value.world == next.nodes[1].world);
		in = next;
	}
	// transformValid only
	{
		ExtractionInput next = in;
		next.nodes[0].transformValid = false;
		step(next, static_cast<std::uint32_t>(RenderProxyField::Transform), ProxyChangeKind::Update, 1, "transformValid");
		in = next;
	}
	// Bounds
	{
		ExtractionInput next = in;
		next.nodes[0].boundsMax = glm::vec3(4.0f, 5.0f, 6.0f);
		step(next, static_cast<std::uint32_t>(RenderProxyField::Bounds), ProxyChangeKind::Update, 1, "bounds");
		in = next;
	}
	// Mesh handle
	{
		ExtractionInput next = in;
		next.nodes[0].mesh.slot = 77;
		step(next, static_cast<std::uint32_t>(RenderProxyField::Mesh), ProxyChangeKind::Update, 1, "mesh handle");
		in = next;
	}
	// Mesh version
	{
		ExtractionInput next = in;
		next.nodes[0].meshVersion = 2;
		step(next, static_cast<std::uint32_t>(RenderProxyField::Mesh), ProxyChangeKind::Update, 1, "mesh version");
		in = next;
	}
	// Material handle
	{
		ExtractionInput next = in;
		next.nodes[0].material.slot = 55;
		step(next, static_cast<std::uint32_t>(RenderProxyField::Material), ProxyChangeKind::Update, 1, "material handle");
		in = next;
	}
	// Material version
	{
		ExtractionInput next = in;
		next.nodes[0].materialVersion = 2;
		step(next, static_cast<std::uint32_t>(RenderProxyField::Material), ProxyChangeKind::Update, 1, "material version");
		in = next;
	}
	// Material flags
	{
		ExtractionInput next = in;
		next.nodes[0].materialFlags = 0x3;
		step(next, static_cast<std::uint32_t>(RenderProxyField::Material), ProxyChangeKind::Update, 1, "material flags");
		in = next;
	}
	// DrawLayer
	{
		ExtractionInput next = in;
		next.nodes[0].drawLayer = 2;
		step(next, static_cast<std::uint32_t>(RenderProxyField::DrawLayer), ProxyChangeKind::Update, 1, "drawLayer");
		in = next;
	}
	// Blend
	{
		ExtractionInput next = in;
		next.nodes[0].blend = true;
		step(next, static_cast<std::uint32_t>(RenderProxyField::Blend), ProxyChangeKind::Update, 1, "blend");
		in = next;
	}
	// CastShadow
	{
		ExtractionInput next = in;
		next.nodes[0].castShadow = false;
		step(next, static_cast<std::uint32_t>(RenderProxyField::CastShadow), ProxyChangeKind::Update, 1, "castShadow");
		in = next;
	}
	// Projection only
	{
		ExtractionInput next = in;
		next.nodes[0].projection = false;
		FramePacket p = step(next, static_cast<std::uint32_t>(RenderProxyField::Projection), ProxyChangeKind::Update, 1, "projection");
		CHECK((p.scene.changes[0].mask & static_cast<std::uint32_t>(RenderProxyField::Mesh)) == 0);
		CHECK(p.scene.changes[0].value.projection == false);
		in = next;
	}
	// InstanceBatch
	{
		ExtractionInput next = in;
		next.nodes[0].instancingBatchKey = 42;
		step(next, static_cast<std::uint32_t>(RenderProxyField::InstanceBatch), ProxyChangeKind::Update, 1, "instancingBatchKey");
		in = next;
	}
	// Order: swap nodes 0 and 2 (stableIds 1 and 3) -> two Order-only updates
	{
		ExtractionInput next = in;
		std::swap(next.nodes[0], next.nodes[2]);
		FramePacket p = step(next, static_cast<std::uint32_t>(RenderProxyField::Order), ProxyChangeKind::Update, 2, "order swap");
		CHECK(p.scene.changes[0].key.stableId == 3 && p.scene.changes[0].value.traversalOrder == 0);
		CHECK(p.scene.changes[1].key.stableId == 1 && p.scene.changes[1].value.traversalOrder == 2);
		CHECK(scene.list()[0].key.stableId == 3);
		CHECK(scene.list()[2].key.stableId == 1);
		in = next;
	}
	// Hierarchy: reparent root node 3 (index 0 after the swap) under root node 1 (generation 1)
	{
		ExtractionInput next = in;
		next.nodes[0].parentStableId = 1;
		next.nodes[0].parentGeneration = 1;
		FramePacket p = step(next, static_cast<std::uint32_t>(RenderProxyField::Hierarchy), ProxyChangeKind::Update, 1, "hierarchy");
		CHECK(p.scene.changes[0].key.stableId == 3);
		CHECK(p.scene.changes[0].value.parentStableId == 1);
		CHECK(p.scene.changes[0].value.parentGeneration == 1);
		CHECK(scene.findByIdentity(3)->parentStableId == 1);
		in = next;
	}
	// Mixed: transform + bounds on one node -> combined mask
	{
		ExtractionInput next = in;
		next.nodes[1].world = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 3.0f, 0.0f));
		next.nodes[1].boundsMin = glm::vec3(-2.0f);
		next.nodes[1].boundsMax = glm::vec3(2.0f);
		std::uint32_t expected = static_cast<std::uint32_t>(RenderProxyField::Transform) | static_cast<std::uint32_t>(RenderProxyField::Bounds);
		step(next, expected, ProxyChangeKind::Update, 1, "transform+bounds");
		in = next;
	}
	// Shared material change: nodes 1 and 2 share material slot 100; bump version -> 2 updates
	{
		ExtractionInput next = in;
		next.nodes[0].materialVersion = 3; // node stableId 3
		next.nodes[1].materialVersion = 3; // node stableId 2
		FramePacket p = step(next, static_cast<std::uint32_t>(RenderProxyField::Material), ProxyChangeKind::Update, 2, "shared material");
		CHECK(p.scene.changes[0].key.stableId == 3); // index 0 after the swap
		CHECK(p.scene.changes[1].key.stableId == 2);
		CHECK(p.scene.changes[0].value.materialVersion == 3);
		CHECK(p.scene.changes[1].value.materialVersion == 3);
		in = next;
	}
}

static void testTreeEdits()
{
	std::printf("== tree edits ==\n");
	PublicationStub stub;
	RuntimeFrameExtraction ex;
	RenderScene scene;
	ExtractionInput in = makeInput(1);
	in.nodes.push_back(makeNode(1));
	in.nodes.push_back(makeNode(2, 1, 1));
	in.nodes.push_back(makeNode(3));
	Id frame = 200;
	auto commit = [&](ExtractionInput& input) -> FramePacket
	{
		auto res = stub.tryBegin(1, frame++);
		CHECK(res.ok);
		FramePacket p = ex.freeze(input, res.ticket);
		CHECK(stub.publish(res.ticket).ok);
		RenderScene::ApplyStatus st = applyPacket(scene, p, __LINE__);
		if (!st.ok)
			std::printf("  apply rejected: %s / %s / %s\n", st.reason.c_str(), st.phase.c_str(), st.detail.c_str());
		CHECK(st.ok);
		CHECK(ex.markPublished(res.ticket.frameId));
		return p;
	};
	{
		auto res = stub.tryBegin(1, frame++);
		FramePacket p = ex.freeze(in, res.ticket);
		CHECK(stub.publish(res.ticket).ok);
		APPLY_OK(scene, p);
		CHECK(ex.markPublished(res.ticket.frameId));
	}

	// Add a new child under node 1 at the end -> single Create, generation 1.
	{
		ExtractionInput next = in;
		next.nodes.push_back(makeNode(4, 1, 1));
		FramePacket p = commit(next);
		CHECK(p.scene.changes.size() == 1);
		CHECK(p.scene.changes[0].kind == ProxyChangeKind::Create);
		CHECK(p.scene.changes[0].key.stableId == 4 && p.scene.changes[0].key.generation == 1);
		CHECK(p.scene.changes[0].mask == kAllRenderProxyFields);
		CHECK(p.scene.changes[0].value.traversalOrder == 3);
		CHECK(scene.summary().proxyCount == 4);
		in = next;
	}
	// Insert a new root at the front -> Create + Order updates for the rest.
	{
		ExtractionInput next = in;
		next.nodes.insert(next.nodes.begin(), makeNode(5));
		FramePacket p = commit(next);
		CHECK(p.scene.changes.size() == 5);
		CHECK(p.scene.changes[0].kind == ProxyChangeKind::Create && p.scene.changes[0].key.stableId == 5 && p.scene.changes[0].value.traversalOrder == 0);
		for (std::size_t i = 1; i < 5; ++i)
		{
			CHECK(p.scene.changes[i].kind == ProxyChangeKind::Update);
			CHECK(p.scene.changes[i].mask == static_cast<std::uint32_t>(RenderProxyField::Order));
			CHECK(p.scene.changes[i].value.traversalOrder == static_cast<std::uint32_t>(i));
		}
		CHECK(scene.list()[0].key.stableId == 5);
		CHECK(scene.list()[4].key.stableId == 4);
		in = next;
	}
	// Remove the front root -> Remove first, then Order updates for the rest.
	{
		ExtractionInput next = in;
		next.nodes.erase(next.nodes.begin());
		FramePacket p = commit(next);
		CHECK(p.scene.changes.size() == 5);
		CHECK(p.scene.changes[0].kind == ProxyChangeKind::Remove);
		CHECK(p.scene.changes[0].key.stableId == 5 && p.scene.changes[0].key.generation == 1);
		CHECK(p.scene.changes[0].mask == 0);
		CHECK(p.scene.changes[0].value.key.stableId == 0);
		CHECK(p.scene.changes[0].value.traversalOrder == 0);
		for (std::size_t i = 1; i < 5; ++i)
		{
			CHECK(p.scene.changes[i].kind == ProxyChangeKind::Update);
			CHECK(p.scene.changes[i].mask == static_cast<std::uint32_t>(RenderProxyField::Order));
		}
		CHECK(scene.summary().proxyCount == 4);
		CHECK(scene.findByIdentity(5) == nullptr);
		in = next;
	}
	// Add a grandchild under node 2 (stableId 6), then remove the whole subtree.
	{
		ExtractionInput next = in;
		next.nodes.push_back(makeNode(6, 2, 1));
		FramePacket p = commit(next);
		CHECK(p.scene.changes.size() == 1);
		CHECK(p.scene.changes[0].kind == ProxyChangeKind::Create && p.scene.changes[0].key.stableId == 6);
		in = next;
	}
	{
		ExtractionInput next = in;
		// remove node 2 (index 1) and node 6 (last)
		next.nodes.erase(next.nodes.begin() + 1);
		next.nodes.pop_back();
		FramePacket p = commit(next);
		// removes: stableId 2 (old order 1), stableId 6 (old order 4); then Order updates for 3 (->1) and 4 (->2); 1 stays 0
		CHECK(p.scene.changes.size() == 4);
		CHECK(p.scene.changes[0].kind == ProxyChangeKind::Remove && p.scene.changes[0].key.stableId == 2);
		CHECK(p.scene.changes[1].kind == ProxyChangeKind::Remove && p.scene.changes[1].key.stableId == 6);
		for (std::size_t i = 2; i < 4; ++i)
		{
			CHECK(p.scene.changes[i].kind == ProxyChangeKind::Update);
			CHECK(p.scene.changes[i].mask == static_cast<std::uint32_t>(RenderProxyField::Order));
		}
		CHECK(scene.summary().proxyCount == 3);
		CHECK(scene.findByIdentity(2) == nullptr && scene.findByIdentity(6) == nullptr);
		in = next;
	}
	// Parent move: move root 1 and the child 4 world together.
	{
		ExtractionInput next = in;
		next.nodes[0].world = glm::translate(glm::mat4(1.0f), glm::vec3(5.0f, 0.0f, 0.0f)); // stableId 1
		next.nodes[2].world = glm::translate(glm::mat4(1.0f), glm::vec3(5.0f, 1.0f, 0.0f)); // stableId 4 (child of 1; index 2 after removing 2 and 6)
		FramePacket p = commit(next);
		CHECK(p.scene.changes.size() == 2);
		CHECK(p.scene.changes[0].kind == ProxyChangeKind::Update && p.scene.changes[0].key.stableId == 1);
		CHECK(p.scene.changes[0].mask == static_cast<std::uint32_t>(RenderProxyField::Transform));
		CHECK(p.scene.changes[1].kind == ProxyChangeKind::Update && p.scene.changes[1].key.stableId == 4);
		CHECK(p.scene.changes[1].mask == static_cast<std::uint32_t>(RenderProxyField::Transform));
		CHECK(p.scene.changes[1].value.parentStableId == 1 && p.scene.changes[1].value.parentGeneration == 1);
		CHECK(scene.findByIdentity(4)->parentStableId == 1);
		CHECK(scene.findByIdentity(4)->parentGeneration == 1);
		CHECK(scene.findByIdentity(4)->world[3][0] == 5.0f);
		in = next;
	}
	// Delete + recreate with a higher generation (explicit 2, then auto).
	{
		ExtractionInput next = in;
		next.nodes.erase(next.nodes.begin() + 2); // remove stableId 4 (nodes are [1, 3, 4])
		FramePacket p = commit(next);
		CHECK(p.scene.changes.size() == 1 && p.scene.changes[0].kind == ProxyChangeKind::Remove && p.scene.changes[0].key.stableId == 4);
		in = next;
	}
	{
		ExtractionInput next = in;
		ProjectedNode n = makeNode(4, 1, 1);
		n.generation = 2;
		next.nodes.push_back(n);
		FramePacket p = commit(next);
		CHECK(p.scene.changes.size() == 1);
		CHECK(p.scene.changes[0].kind == ProxyChangeKind::Create);
		CHECK(p.scene.changes[0].key.stableId == 4 && p.scene.changes[0].key.generation == 2);
		CHECK(p.scene.changes[0].mask == kAllRenderProxyFields);
		CHECK(p.scene.changes[0].value.key == p.scene.changes[0].key);
		CHECK(scene.findByIdentity(4)->key.generation == 2);
		in = next;
	}
	// Delete again, recreate with generation 0 -> auto max+1 = 3.
	{
		ExtractionInput next = in;
		next.nodes.pop_back();
		commit(next);
		in = next;
	}
	{
		ExtractionInput next = in;
		next.nodes.push_back(makeNode(4, 1, 1));
		FramePacket p = commit(next);
		CHECK(p.scene.changes.size() == 1 && p.scene.changes[0].kind == ProxyChangeKind::Create);
		CHECK(p.scene.changes[0].key.stableId == 4 && p.scene.changes[0].key.generation == 3);
		CHECK(scene.findByIdentity(4)->key.generation == 3);
		in = next;
	}
	// Explicit generation below history is bumped to max+1 (4).
	{
		ExtractionInput next = in;
		next.nodes.pop_back();
		commit(next);
		in = next;
	}
	{
		ExtractionInput next = in;
		ProjectedNode n = makeNode(4, 1, 1);
		n.generation = 2; // stale on purpose
		next.nodes.push_back(n);
		FramePacket p = commit(next);
		CHECK(p.scene.changes.size() == 1 && p.scene.changes[0].kind == ProxyChangeKind::Create);
		CHECK(p.scene.changes[0].key.generation == 4);
		in = next;
	}
	// Generation raised while the stableId is still present: Remove old + Create new in one batch.
	{
		ExtractionInput next = in;
		next.nodes.back().generation = 9; // stableId 4 still present, generation raised
		FramePacket p = commit(next);
		CHECK(p.scene.changes.size() == 2);
		CHECK(p.scene.changes[0].kind == ProxyChangeKind::Remove && p.scene.changes[0].key.stableId == 4 && p.scene.changes[0].key.generation == 4);
		CHECK(p.scene.changes[1].kind == ProxyChangeKind::Create && p.scene.changes[1].key.stableId == 4 && p.scene.changes[1].key.generation == 9);
		CHECK(scene.findByIdentity(4)->key.generation == 9);
		in = next;
	}
	// Same input again: the explicit generation equals the published baseline's
	// current generation -> no churn, empty delta (regression for gen bump bug).
	{
		ExtractionInput next = in;
		FramePacket p = commit(next);
		CHECK(p.scene.changes.empty());
		CHECK(!p.scene.full);
		CHECK(scene.findByIdentity(4)->key.generation == 9);
	}
	// Explicit generation equal to the current baseline generation stays stable
	// across repeated frames (stableId 4 gen 9 is still present).
	{
		ExtractionInput next = in;
		next.nodes.back().generation = 9;
		FramePacket p = commit(next);
		CHECK(p.scene.changes.empty());
		CHECK(!p.scene.full);
	}
	// Remove everything -> only removes, scene empty.
	{
		ExtractionInput next = in;
		next.nodes.clear();
		FramePacket p = commit(next);
		CHECK(p.scene.changes.size() == 3);
		CHECK(p.scene.changes[0].kind == ProxyChangeKind::Remove && p.scene.changes[0].key.stableId == 1);
		CHECK(p.scene.changes[1].kind == ProxyChangeKind::Remove && p.scene.changes[1].key.stableId == 3);
		CHECK(p.scene.changes[2].kind == ProxyChangeKind::Remove && p.scene.changes[2].key.stableId == 4);
		CHECK(scene.summary().proxyCount == 0);
		in = next;
	}
	// Empty delta on an empty scene.
	{
		FramePacket p = commit(in);
		CHECK(p.scene.changes.empty());
		CHECK(!p.scene.full);
	}
}

static void testForceFullAndEpochs()
{
	std::printf("== forceFull + epochs ==\n");
	PublicationStub stub;
	RuntimeFrameExtraction ex;
	RenderScene scene;
	ExtractionInput in = makeInput(1);
	in.nodes.push_back(makeNode(1));
	in.nodes.push_back(makeNode(2, 1, 1));

	// epoch 1: full, then delete+recreate stableId 2 -> generation 2
	{
		auto r = stub.tryBegin(1, 1);
		FramePacket p = ex.freeze(in, r.ticket);
		CHECK(p.scene.full);
		CHECK(stub.publish(r.ticket).ok);
		APPLY_OK(scene, p);
		CHECK(ex.markPublished(1));
	}
	{
		ExtractionInput next = in;
		next.nodes.pop_back();
		auto r = stub.tryBegin(1, 2);
		FramePacket p = ex.freeze(next, r.ticket);
		CHECK(stub.publish(r.ticket).ok);
		APPLY_OK(scene, p);
		CHECK(ex.markPublished(2));
	}
	{
		ExtractionInput next = in;
		ProjectedNode n = makeNode(2, 1, 1);
		n.generation = 2;
		next.nodes[1] = n;
		auto r = stub.tryBegin(1, 3);
		FramePacket p = ex.freeze(next, r.ticket);
		CHECK(p.scene.changes.size() == 1 && p.scene.changes[0].key.generation == 2);
		CHECK(stub.publish(r.ticket).ok);
		APPLY_OK(scene, p);
		CHECK(ex.markPublished(3));
	}

	// New epoch 2, forceFull=true: full shape, generations reset to 1, seq 1.
	{
		ExtractionInput next = makeInput(2);
		next.nodes.push_back(makeNode(1));
		next.nodes.push_back(makeNode(2, 1, 1));
		auto r = stub.tryBegin(2, 4);
		CHECK(r.ok && r.ticket.publicationSeq == 1);
		FramePacket p = ex.freeze(next, r.ticket, true);
		CHECK(p.scene.full);
		CHECK(p.scene.baseSeq == 0 && p.scene.nextSeq == 1 && p.scene.publicationSeq == 1);
		CHECK(p.scene.sceneEpoch == 2);
		CHECK(p.scene.changes.size() == 2);
		CHECK(p.scene.changes[0].kind == ProxyChangeKind::Create && p.scene.changes[0].key.generation == 1);
		CHECK(p.scene.changes[1].kind == ProxyChangeKind::Create && p.scene.changes[1].key.generation == 1);
		CHECK(p.scene.changes[0].key.sceneEpoch == 2);
		CHECK(p.scene.changes[0].value.traversalOrder == 0 && p.scene.changes[1].value.traversalOrder == 1);
		CHECK(p.scene.changes[0].value.key == p.scene.changes[0].key);
		CHECK(ex.stats().fullPackets == 2);
		CHECK(ex.stats().lastWasFull);
		CHECK(stub.publish(r.ticket).ok);
		APPLY_OK(scene, p);
		CHECK(scene.summary().sceneEpoch == 2);
		CHECK(scene.summary().appliedSeq == 1);
		CHECK(scene.summary().fullApplies == 2);
		CHECK(scene.summary().proxyCount == 2);
		CHECK(scene.findByIdentity(2)->key.generation == 1);
		CHECK(ex.markPublished(4));
		in = next;
	}
	// Epoch 2: delete + recreate stableId 2 -> generation 2 (history was reset).
	{
		ExtractionInput next = in;
		next.nodes.pop_back();
		auto r = stub.tryBegin(2, 5);
		FramePacket p = ex.freeze(next, r.ticket);
		CHECK(!p.scene.full && p.scene.baseSeq == 1 && p.scene.nextSeq == 2);
		CHECK(p.scene.changes.size() == 1 && p.scene.changes[0].kind == ProxyChangeKind::Remove);
		CHECK(stub.publish(r.ticket).ok);
		APPLY_OK(scene, p);
		CHECK(ex.markPublished(5));
		in = next;
	}
	{
		ExtractionInput next = in;
		next.nodes.push_back(makeNode(2, 1, 1));
		auto r = stub.tryBegin(2, 6);
		FramePacket p = ex.freeze(next, r.ticket);
		CHECK(p.scene.changes.size() == 1 && p.scene.changes[0].kind == ProxyChangeKind::Create);
		CHECK(p.scene.changes[0].key.generation == 2);
		CHECK(stub.publish(r.ticket).ok);
		APPLY_OK(scene, p);
		CHECK(ex.markPublished(6));
		in = next;
	}

	// Same-epoch forceFull: extraction emits a full-shaped packet with the ticket's
	// seq; RenderScene rejects it (full-in-existing-epoch) by contract.
	{
		auto r = stub.tryBegin(2, 7);
		CHECK(r.ok && r.ticket.publicationSeq == 4);
		FramePacket p = ex.freeze(in, r.ticket, true);
		CHECK(p.scene.full);
		CHECK(p.scene.baseSeq == 0 && p.scene.nextSeq == 1);
		CHECK(p.scene.publicationSeq == 4);
		CHECK(p.scene.changes.size() == 2);
		CHECK(p.scene.changes[0].kind == ProxyChangeKind::Create && p.scene.changes[0].key.generation == 1);
		CHECK(stub.publish(r.ticket).ok);
		RenderScene::ApplyStatus st = applyPacket(scene, p, __LINE__);
		CHECK(!st.ok);
		CHECK_STR(st.reason, "full-in-existing-epoch");
		CHECK(scene.summary().faulted);
		// markPublished still advances the extraction baseline (the packet was
		// published by the stub); the next new-epoch full recovers the scene.
		CHECK(ex.markPublished(7));
	}
	// New epoch 3 full recovers the faulted scene.
	{
		ExtractionInput next = makeInput(3);
		next.nodes.push_back(makeNode(10));
		auto r = stub.tryBegin(3, 8);
		CHECK(r.ok && r.ticket.publicationSeq == 1);
		FramePacket p = ex.freeze(next, r.ticket);
		CHECK(p.scene.full);
		CHECK(p.scene.changes.size() == 1 && p.scene.changes[0].key.stableId == 10 && p.scene.changes[0].key.generation == 1);
		CHECK(stub.publish(r.ticket).ok);
		APPLY_OK(scene, p);
		CHECK(!scene.summary().faulted);
		CHECK(scene.summary().sceneEpoch == 3);
		CHECK(scene.summary().proxyCount == 1);
		CHECK(ex.markPublished(8));
	}
	// Without forceFull, a new epoch still yields a full packet.
	{
		ExtractionInput next = makeInput(4);
		next.nodes.push_back(makeNode(11));
		auto r = stub.tryBegin(4, 9);
		FramePacket p = ex.freeze(next, r.ticket);
		CHECK(p.scene.full);
		CHECK(p.scene.baseSeq == 0 && p.scene.nextSeq == 1 && p.scene.publicationSeq == 1);
		CHECK(p.scene.changes.size() == 1 && p.scene.changes[0].key.sceneEpoch == 4);
		CHECK(stub.publish(r.ticket).ok);
		APPLY_OK(scene, p);
		CHECK(ex.markPublished(9));
	}
}

static void testDirtyAndAbandon()
{
	std::printf("== dirty marks + abandon ==\n");
	PublicationStub stub;
	RuntimeFrameExtraction ex;
	RenderScene scene;
	ExtractionInput in = makeInput(1);
	in.nodes.push_back(makeNode(1));
	in.nodes.push_back(makeNode(2, 1, 1));

	// Initial full with no dirty marks.
	{
		auto r = stub.tryBegin(1, 1);
		FramePacket p = ex.freeze(in, r.ticket);
		CHECK(ex.stats().lastFreezeWatermark == 0);
		CHECK(stub.publish(r.ticket).ok);
		APPLY_OK(scene, p);
		CHECK(ex.markPublished(1));
		CHECK(ex.stats().dirtyClearedTotal == 0);
		CHECK(ex.stats().dirtyPending == 0);
	}
	// Two dirty marks before the freeze.
	CHECK(ex.markDirty(1, static_cast<std::uint32_t>(RenderProxyField::Transform)) == 1);
	CHECK(ex.markDirty(2, static_cast<std::uint32_t>(RenderProxyField::Bounds)) == 2);
	CHECK(ex.stats().dirtyMarksTotal == 2);
	CHECK(ex.stats().dirtyPending == 2);

	// Freeze at watermark 2; then a later edit (serial 3) must survive publish.
	FramePacket p2;
	{
		auto r = stub.tryBegin(1, 2);
		p2 = ex.freeze(in, r.ticket);
		CHECK(ex.stats().lastFreezeWatermark == 2);
		CHECK(ex.stats().lastPublishedWatermark == 0);
		CHECK(ex.markDirty(1, static_cast<std::uint32_t>(RenderProxyField::Material)) == 3);
		CHECK(ex.stats().dirtyPending == 3);
		CHECK(stub.publish(r.ticket).ok);
		APPLY_OK(scene, p2);
		CHECK(ex.markPublished(2));
		CHECK(ex.stats().dirtyClearedTotal == 2);
		CHECK(ex.stats().dirtyPending == 1);
		CHECK(ex.stats().lastPublishedWatermark == 2);
		CHECK(ex.stats().publishedPackets == 2);
	}
	// Freeze at watermark 3, abandon: nothing cleared, baseline unchanged, seq reused.
	{
		auto r = stub.tryBegin(1, 3);
		CHECK(r.ok && r.ticket.publicationSeq == 3);
		ExtractionInput next = in;
		next.nodes[0].world = glm::translate(glm::mat4(1.0f), glm::vec3(9.0f, 0.0f, 0.0f));
		FramePacket p = ex.freeze(next, r.ticket);
		CHECK(p.scene.changes.size() == 1);
		CHECK(ex.stats().lastFreezeWatermark == 3);
		CHECK(stub.abandon(r.ticket).ok);
		CHECK(ex.markAbandoned(3));
		CHECK(ex.stats().abandonedPackets == 1);
		CHECK(ex.stats().dirtyClearedTotal == 2);
		CHECK(ex.stats().dirtyPending == 1);
		CHECK(ex.stats().lastPublishedWatermark == 2);
		CHECK(!ex.hasPendingFreeze());
		CHECK(!ex.markAbandoned(3));
		CHECK(!ex.markPublished(3));
		CHECK(ex.stats().publishedPackets == 2);
	}
	// Next frame reuses seq 3 and diffs against the still-published baseline (in).
	{
		auto r = stub.tryBegin(1, 4);
		CHECK(r.ok && r.ticket.publicationSeq == 3);
		ExtractionInput next = in;
		next.nodes[0].world = glm::translate(glm::mat4(1.0f), glm::vec3(9.0f, 0.0f, 0.0f));
		FramePacket p = ex.freeze(next, r.ticket);
		CHECK(p.scene.baseSeq == 2 && p.scene.nextSeq == 3 && p.scene.publicationSeq == 3);
		CHECK(p.scene.changes.size() == 1);
		CHECK(p.scene.changes[0].kind == ProxyChangeKind::Update && p.scene.changes[0].key.stableId == 1);
		CHECK(p.scene.changes[0].mask == static_cast<std::uint32_t>(RenderProxyField::Transform));
		CHECK(ex.stats().lastFreezeWatermark == 3);
		CHECK(stub.publish(r.ticket).ok);
		APPLY_OK(scene, p);
		CHECK(ex.markPublished(4));
		CHECK(ex.stats().dirtyClearedTotal == 3);
		CHECK(ex.stats().dirtyPending == 0);
		CHECK(ex.stats().lastPublishedWatermark == 3);
	}
	// Wrong frameId for markPublished / markAbandoned leaves the pending freeze.
	{
		auto r = stub.tryBegin(1, 5);
		FramePacket p = ex.freeze(in, r.ticket);
		CHECK(ex.hasPendingFreeze());
		CHECK(!ex.markPublished(999));
		CHECK(!ex.markAbandoned(999));
		CHECK(ex.hasPendingFreeze());
		CHECK(ex.pendingFrameId() == 5);
		CHECK(stub.publish(r.ticket).ok);
		CHECK(ex.markPublished(5));
		CHECK(ex.stats().publishedPackets == 4);
	}
	// A second freeze before publish replaces the pending freeze.
	{
		auto r1 = stub.tryBegin(1, 6);
		FramePacket p6 = ex.freeze(in, r1.ticket);
		CHECK(ex.pendingFrameId() == 6);
		// (abandon the stub reservation for frame 6, then start frame 7)
		CHECK(stub.abandon(r1.ticket).ok);
		auto r2 = stub.tryBegin(1, 7);
		CHECK(r2.ok && r2.ticket.publicationSeq == 5);
		FramePacket p7 = ex.freeze(in, r2.ticket);
		CHECK(ex.pendingFrameId() == 7);
		CHECK(!ex.markPublished(6));
		CHECK(!ex.markAbandoned(6));
		CHECK(stub.publish(r2.ticket).ok);
		CHECK(ex.markPublished(7));
		CHECK(ex.stats().publishedPackets == 5);
		CHECK(ex.stats().abandonedPackets == 1);
	}
	// reset() clears serials, dirty marks, baseline and stats.
	{
		CHECK(ex.markDirty(1, 1) == 4);
		ex.reset();
		CHECK(ex.stats().freezeCount == 0);
		CHECK(ex.stats().dirtyMarksTotal == 0);
		CHECK(ex.stats().dirtyPending == 0);
		CHECK(ex.stats().dirtyClearedTotal == 0);
		CHECK(ex.stats().publishedPackets == 0);
		CHECK(ex.stats().abandonedPackets == 0);
		CHECK(ex.stats().creates == 0);
		CHECK(ex.stats().lastChanges == 0);
		CHECK(ex.stats().lastFrozenFrameId == 0);
		CHECK(ex.stats().lastPublishedFrameId == 0);
		CHECK(ex.stats().lastFreezeWatermark == 0);
		CHECK(ex.stats().lastPublishedWatermark == 0);
		CHECK(ex.stats().lastWasFull == false);
		CHECK(ex.stats().epoch == 0);
		CHECK(!ex.hasPendingFreeze());
		CHECK(ex.markDirty(1, 1) == 1);
		// After reset the next freeze is a full packet again.
		auto r = stub.tryBegin(1, 8);
		FramePacket p = ex.freeze(in, r.ticket);
		CHECK(p.scene.full);
		CHECK(p.scene.baseSeq == 0 && p.scene.nextSeq == 1);
		CHECK(p.scene.changes.size() == 2);
		CHECK(ex.stats().fullPackets == 1);
		CHECK(ex.stats().lastFreezeWatermark == 1);
		CHECK(stub.publish(r.ticket).ok);
		CHECK(ex.markPublished(8));
		CHECK(ex.stats().dirtyClearedTotal == 1);
		CHECK(ex.stats().dirtyPending == 0);
	}
}

static void testFrozenIndependence()
{
	std::printf("== frozen packet independence ==\n");
	PublicationStub stub;
	RuntimeFrameExtraction ex;
	ExtractionInput in = makeInput(1);
	in.nodes.push_back(makeNode(1));
	in.nodes.push_back(makeNode(2, 1, 1));
	in.views.push_back(makeView(0));
	in.blocks = makeBlocks();

	auto r = stub.tryBegin(1, 1);
	FramePacket p = ex.freeze(in, r.ticket);
	const std::uint64_t digest = p.digest;
	const glm::mat4 savedWorld = p.scene.changes[0].value.world;
	const std::string savedText = p.blocks->blocks[0].text;
	const std::string savedCapture = p.blocks->capturePath;
	const glm::mat4 savedView = p.views[0].camera.view;
	CHECK(p.digest == packetDigestOf(p));

	// Mutate every part of the input after the freeze.
	in.nodes[0].world = glm::translate(glm::mat4(1.0f), glm::vec3(100.0f, 0.0f, 0.0f));
	in.nodes.clear();
	in.views[0].camera.view = glm::mat4(9.0f);
	in.views.clear();
	in.blocks.blocks[0].text = "mutated";
	in.blocks.capturePath = "mutated";
	in.blocks.blocks.clear();
	in.blocks.instances.clear();
	in.sceneEpoch = 99;
	in.worldStamp.stateRevision = 999;

	CHECK(p.scene.changes.size() == 2);
	CHECK(p.scene.changes[0].value.world == savedWorld);
	CHECK(p.views.size() == 1 && p.views[0].camera.view == savedView);
	CHECK(p.blocks->blocks.size() == 2 && p.blocks->blocks[0].text == savedText);
	CHECK(p.blocks->capturePath == savedCapture);
	CHECK(p.blocks->instances.size() == 1);
	CHECK(p.scene.sceneEpoch == 1);
	CHECK(p.header.world.stateRevision == 42);
	CHECK(p.digest == digest);
	CHECK(packetDigestOf(p) == digest);
	CHECK(p.blocks.get() != &in.blocks);

	// The pending baseline is the frozen copy, not the mutated input.
	CHECK(stub.publish(r.ticket).ok);
	CHECK(ex.markPublished(1));

	// Fresh identical input -> empty delta (baseline came from the frozen copy).
	ExtractionInput fresh = makeInput(1);
	fresh.nodes.push_back(makeNode(1));
	fresh.nodes.push_back(makeNode(2, 1, 1));
	fresh.views.push_back(makeView(0));
	fresh.blocks = makeBlocks();
	auto r2 = stub.tryBegin(1, 2);
	FramePacket p2 = ex.freeze(fresh, r2.ticket);
	CHECK(p2.scene.changes.empty());
	CHECK(p2.scene.baseSeq == 1 && p2.scene.nextSeq == 2);
	CHECK(stub.publish(r2.ticket).ok);
	CHECK(ex.markPublished(2));

	// A packet that is never published does not move the baseline.
	{
		ExtractionInput changed = fresh;
		changed.nodes[0].world = glm::translate(glm::mat4(1.0f), glm::vec3(7.0f, 0.0f, 0.0f));
		auto r3 = stub.tryBegin(1, 3);
		FramePacket p3 = ex.freeze(changed, r3.ticket);
		CHECK(p3.scene.changes.size() == 1);
		CHECK(stub.abandon(r3.ticket).ok);
		CHECK(ex.markAbandoned(3));
		auto r4 = stub.tryBegin(1, 4);
		CHECK(r4.ticket.publicationSeq == 3);
		FramePacket p4 = ex.freeze(fresh, r4.ticket);
		CHECK(p4.scene.changes.empty());
		CHECK(p4.scene.baseSeq == 2 && p4.scene.nextSeq == 3);
		CHECK(stub.publish(r4.ticket).ok);
		CHECK(ex.markPublished(4));
	}
}

static void testEmptyFullAndAllRemoved()
{
	std::printf("== empty full / all removed ==\n");
	PublicationStub stub;
	RuntimeFrameExtraction ex;
	RenderScene scene;
	ExtractionInput empty = makeInput(1);
	{
		auto r = stub.tryBegin(1, 1);
		FramePacket p = ex.freeze(empty, r.ticket);
		CHECK(p.scene.full);
		CHECK(p.scene.changes.empty());
		CHECK(ex.stats().fullPackets == 1);
		CHECK(ex.stats().emptyPackets == 1);
		CHECK(ex.stats().lastChanges == 0);
		CHECK(stub.publish(r.ticket).ok);
		RenderScene::ApplyStatus st = applyPacket(scene, p, __LINE__);
		if (!st.ok)
			std::printf("  empty full apply: %s / %s / %s\n", st.reason.c_str(), st.phase.c_str(), st.detail.c_str());
		CHECK(st.ok);
		CHECK(scene.summary().proxyCount == 0);
		CHECK(ex.markPublished(1));
	}
	// Add one node, then remove it -> delta with only removes.
	{
		ExtractionInput one = empty;
		one.nodes.push_back(makeNode(1));
		auto r = stub.tryBegin(1, 2);
		FramePacket p = ex.freeze(one, r.ticket);
		CHECK(p.scene.changes.size() == 1 && p.scene.changes[0].kind == ProxyChangeKind::Create);
		CHECK(stub.publish(r.ticket).ok);
		APPLY_OK(scene, p);
		CHECK(ex.markPublished(2));
	}
	{
		auto r = stub.tryBegin(1, 3);
		FramePacket p = ex.freeze(empty, r.ticket);
		CHECK(p.scene.changes.size() == 1 && p.scene.changes[0].kind == ProxyChangeKind::Remove);
		CHECK(p.scene.changes[0].key.stableId == 1 && p.scene.changes[0].key.generation == 1);
		CHECK(stub.publish(r.ticket).ok);
		APPLY_OK(scene, p);
		CHECK(scene.summary().proxyCount == 0);
		CHECK(ex.markPublished(3));
	}
}

static void testShadowBounds()
{
	using namespace GLframework;
	const auto face = Frustum::fromViewProjection(glm::mat4(1));
	glm::mat4 m(1);
	const glm::vec3 center(0), half(.5f);
	CHECK(shadowInstanceVisible(face, m, center, half));
	m[3].x = 1.5f;
	CHECK(shadowInstanceVisible(face, m, center, half)); // tangent
	m[3].x = 2.f;
	CHECK(!shadowInstanceVisible(face, m, center, half));
	m[0].x = -3.f;
	CHECK(shadowInstanceVisible(face, m, center, half));
	m[3].x = 3.f;
	m[1].x = 2.f;
	CHECK(shadowInstanceVisible(face, m, center, half)); // shear
	m[3].x = 100.f;
	CHECK(!shadowInstanceVisible(face, m, center, half));
	m[1].w = .2f;
	CHECK(shadowInstanceVisible(face, m, center, half));
	m[1].w = 0;
	m[3].y = std::numeric_limits<float>::quiet_NaN();
	CHECK(shadowInstanceVisible(face, m, center, half));
}

// A moving subset may update the published scene only on commit. The
// validation of a later bad element must not leak an earlier good edit.
static void testSparsePublication()
{
	PublicationStub stub;
	RuntimeFrameExtraction ex;
	RenderScene scene;
	auto in = makeInput(1);
	for (Id id = 1; id <= 40; ++id) in.nodes.push_back(makeNode(id));
	auto next = [&](Id frame) {
		auto r = stub.tryBegin(1, frame);
		CHECK(r.ok);
		return ex.freeze(in, r.ticket);
	};
	auto first = next(1);
	CHECK(scene.apply(first.scene).ok);
	CHECK(stub.publish(first.header.ticket).ok);
	CHECK(ex.markPublished(1));
	in.nodes[1].world[3].x = 3.f;
	in.nodes[34].boundsMax.x = 4.f;
	auto abandoned = next(2);
	CHECK(ex.stats().baselineCopies == 2);
	CHECK(stub.abandon(abandoned.header.ticket).ok);
	CHECK(ex.markAbandoned(2));
	auto retry = next(3);
	CHECK(retry.scene.changes.size() == 2);
	CHECK(scene.apply(retry.scene).patched);
	CHECK(scene.findByIdentity(2)->world[3].x == 3.f);
	CHECK(scene.list()[34].boundsMax.x == 4.f);
	CHECK(scene.summary().contentDigest == scene.computeContentDigest());
	CHECK(stub.publish(retry.header.ticket).ok);
	CHECK(ex.markPublished(3));
	auto empty = next(4);
	CHECK(ex.stats().baselineCopies == 0 && empty.scene.changes.empty());
	CHECK(scene.apply(empty.scene).patched);
	CHECK(stub.publish(empty.header.ticket).ok);
	CHECK(ex.markPublished(4));
	const auto before = scene.computeContentDigest();
	in.nodes[1].world[3].x = 12.f;
	in.nodes[34].boundsMax.x = -10.f;
	auto invalid = next(5);
	CHECK(!scene.apply(invalid.scene).ok);
	CHECK(scene.computeContentDigest() == before);
	CHECK(scene.findByIdentity(2)->world[3].x == 3.f);
	CHECK(scene.summary().appliedSeq == empty.scene.nextSeq);
}

int main()
{
	testShadowBounds();
	testSparsePublication();
	testPublicationStub();
	testFirstFullAndEmptyDelta();
	testSingleFieldMasks();
	testTreeEdits();
	testForceFullAndEpochs();
	testDirtyAndAbandon();
	testFrozenIndependence();
	testEmptyFullAndAllRemoved();
	if (g_fails != 0)
	{
		std::printf("FrameExtraction tests FAILED (%d of %d checks failed)\n", g_fails, g_checks);
		return 1;
	}
	std::printf("FrameExtraction tests passed (%d checks)\n", g_checks);
	return 0;
}
