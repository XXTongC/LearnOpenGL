// Pure-CPU unit tests for M4 instance preparation (InstancePreparation) and
// per-view preparation (ViewPreparation). No GL context, no window, no GPU.
//
// Build (g++ 12, MSYS2):
//   g++ -std=c++20 -O2 -I<repo> -I<repo>/third_party
//       tools/test_view_preparation.cpp
//       renderer/scene/InstancePreparation.cpp
//       renderer/scene/ViewPreparation.cpp
//       renderer/scene/RenderScene.cpp -o test_view_preparation.exe
//
// Covers:
//  - instanceMatrix / instanceMatrixAt vs a hand-written reference and the old
//    T*S*Rx*Ry*Rz GLM chain;
//  - prepareInstances: compacted cull (camera + no shadow), full stream
//    (shadow caster / no camera), empty batch, malformed source, non-finite
//    bounds (kept, no crash), stable ascending indices, per-instance matrices;
//  - planInstanceUpload: grow / equal / shrink / explicit zero / tail clear;
//  - prepareView on a two-camera fixture (A looks at the origin from +Z, B from
//    -Z): opaque, transparent (camera-space z ascending, equal depth stable),
//    shadow candidates (offscreen casters kept, transparent/extras never),
//    extra opaque indices (empty names rejected), per-instance batches and
//    every stats counter;
//  - order swap [A,B] vs [B,A] (per-view data identical, frame digest
//    order-sensitive), prepareFrame, repeated preparation, input immutability;
//  - error tokens: view-not-found, invalid-camera (near/far/NaN/Inf),
//    instance-source-missing / instance-source-malformed;
//  - digest sensitivity: every PreparedView / PreparedFrame field changes the
//    digest.
//
// Output: one summary line
//   View preparation test: checks=<N> passed=yes
// and exit code 0 on success, 1 on failure.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include "../engine/frame/FramePacket.h"
#include "../renderer/scene/InstancePreparation.h"
#include "../renderer/scene/RenderScene.h"
#include "../renderer/scene/ViewPreparation.h"

using namespace GL_RUNTIME;
using GL_FRAME::Id;
using GL_FRAME::RenderProxy;

// ---------------------------------------------------------------------------
// Tiny check framework
// ---------------------------------------------------------------------------

static int g_checks = 0;
static int g_failures = 0;
static const char* g_test = "";

static void checkImpl(bool ok, const char* expr, const char* file, int line)
{
	++g_checks;
	if (ok)
	{
		return;
	}
	++g_failures;
	std::printf("FAIL [%s] %s:%d: %s\n", g_test, file, line, expr);
}

#define CHECK(cond) checkImpl((cond) ? true : false, #cond, __FILE__, __LINE__)

static std::string idsToString(const std::vector<Id>& ids)
{
	std::string s;
	for (std::size_t i = 0; i < ids.size(); ++i)
	{
		if (i != 0)
		{
			s += ",";
		}
		s += std::to_string(ids[i]);
	}
	return s;
}

template <typename T>
static std::string numsToString(const std::vector<T>& values)
{
	std::string s;
	for (std::size_t i = 0; i < values.size(); ++i)
	{
		if (i != 0)
		{
			s += ",";
		}
		s += std::to_string(static_cast<unsigned long long>(values[i]));
	}
	return s;
}

static void checkIdVec(const std::vector<Id>& actual, const std::vector<Id>& expected, const char* what)
{
	CHECK(actual == expected);
	if (actual != expected)
	{
		std::printf("  %s: actual=[%s] expected=[%s]\n", what, idsToString(actual).c_str(), idsToString(expected).c_str());
	}
}

static void checkU32Vec(const std::vector<std::uint32_t>& actual, const std::vector<std::uint32_t>& expected, const char* what)
{
	CHECK(actual == expected);
	if (actual != expected)
	{
		std::printf("  %s: actual=[%s] expected=[%s]\n", what, numsToString(actual).c_str(), numsToString(expected).c_str());
	}
}

// ---------------------------------------------------------------------------
// Shared fixture helpers
// ---------------------------------------------------------------------------

struct InstSpec
{
	glm::vec3 pos{ 0.0f };
	float size{ 0.5f };
	float tiltX{ 0.0f };
	float tiltZ{ 0.0f };
	float spinBase{ 0.0f };
	float spinRate{ 0.0f };
	glm::vec3 boundCentre{ 0.0f };
	float boundRadius{ 1.0f };
};

static std::vector<glm::vec4> flattenInstances(const std::vector<InstSpec>& specs)
{
	std::vector<glm::vec4> values;
	values.reserve(specs.size() * kInstanceVec4PerInstance);
	for (const InstSpec& s : specs)
	{
		values.push_back(glm::vec4(s.pos, s.size));
		values.push_back(glm::vec4(s.tiltX, s.tiltZ, s.spinBase, s.spinRate));
		values.push_back(glm::vec4(s.boundCentre, s.boundRadius));
	}
	return values;
}

static RenderProxy makeProxy(Id epoch, Id stableId, std::uint32_t order, const glm::vec3& pos)
{
	RenderProxy p{};
	p.key.sceneEpoch = epoch;
	p.key.stableId = stableId;
	p.key.generation = 1;
	p.parentStableId = 0;
	p.parentGeneration = 0;
	p.world = glm::translate(glm::mat4(1.0f), pos);
	p.normal = glm::mat3(1.0f);
	p.transformValid = true;
	p.boundsMin = pos - glm::vec3(1.0f);
	p.boundsMax = pos + glm::vec3(1.0f);
	p.boundsValid = true;
	p.mesh.kind = GL_FRAME::kProxyHandleMesh;
	p.mesh.slot = static_cast<std::uint32_t>(stableId);
	p.mesh.generation = 1;
	p.meshVersion = 1;
	p.material.kind = GL_FRAME::kProxyHandleMaterial;
	p.material.slot = 1;
	p.material.generation = 1;
	p.materialVersion = 1;
	p.materialFlags = 0;
	p.drawLayer = 0;
	p.blend = false;
	p.castShadow = true;
	p.projection = true;
	p.instancingBatchKey = 0;
	p.traversalOrder = order;
	return p;
}

static RenderProxy makeInstancedProxy(Id epoch, Id stableId, std::uint32_t order, std::uint64_t key, bool blend, bool castShadow, bool projection)
{
	RenderProxy p = makeProxy(epoch, stableId, order, glm::vec3(0.0f));
	p.instancingBatchKey = key;
	p.blend = blend;
	p.castShadow = castShadow;
	p.projection = projection;
	return p;
}

static GL_FRAME::SceneDelta fullDelta(Id epoch, Id frameId, const std::vector<RenderProxy>& proxies)
{
	GL_FRAME::SceneDelta d{};
	d.sceneEpoch = epoch;
	d.frameId = frameId;
	d.publicationSeq = 1;
	d.baseSeq = 0;
	d.nextSeq = 1;
	d.full = true;
	d.changes.reserve(proxies.size());
	for (std::size_t i = 0; i < proxies.size(); ++i)
	{
		GL_FRAME::ProxyChange c{};
		c.kind = GL_FRAME::ProxyChangeKind::Create;
		c.key = proxies[i].key;
		c.mask = GL_FRAME::kAllRenderProxyFields;
		c.value = proxies[i];
		c.value.traversalOrder = static_cast<std::uint32_t>(i);
		d.changes.push_back(c);
	}
	return d;
}

static GL_RUNTIME::RenderScene::ApplyStatus applyFull(GL_RUNTIME::RenderScene& scene, Id epoch, Id frameId, const std::vector<RenderProxy>& proxies)
{
	return scene.apply(fullDelta(epoch, frameId, proxies));
}

static GL_FRAME::ViewData makeView(Id viewId, const glm::vec3& eye, const glm::vec3& target, float nearPlane = 0.1f, float farPlane = 100.0f)
{
	GL_FRAME::ViewData v{};
	v.camera.viewId = viewId;
	v.camera.view = glm::lookAt(eye, target, glm::vec3(0.0f, 1.0f, 0.0f));
	v.camera.projection = glm::perspective(glm::radians(60.0f), 16.0f / 9.0f, nearPlane, farPlane);
	v.camera.eyeWorld = eye;
	v.camera.forwardWorld = glm::normalize(target - eye);
	v.camera.upWorld = glm::vec3(0.0f, 1.0f, 0.0f);
	v.camera.nearPlane = nearPlane;
	v.camera.farPlane = farPlane;
	v.camera.projectionKind = GL_FRAME::ProjectionKind::Perspective;
	v.camera.fovY = glm::radians(60.0f);
	v.camera.pixelX = 0;
	v.camera.pixelY = 0;
	v.camera.pixelWidth = 1280;
	v.camera.pixelHeight = 720;
	v.camera.cameraVersion = 1;
	return v;
}

static glm::mat4 viewProjectionOf(const GL_FRAME::ViewData& view)
{
	return view.camera.projection * view.camera.view;
}

// Reference camera-space z (geometric definition, independent of the view
// matrix layout): forward distance negated.
static float referenceCameraSpaceZ(const GL_FRAME::ViewData& view, const glm::vec3& worldPoint)
{
	return -glm::dot(worldPoint - view.camera.eyeWorld, view.camera.forwardWorld);
}

static bool matricesBitEqual(const glm::mat4& a, const glm::mat4& b)
{
	return std::memcmp(&a, &b, sizeof(glm::mat4)) == 0;
}

// ---------------------------------------------------------------------------
// 1. instanceMatrix / instanceMatrixAt
// ---------------------------------------------------------------------------

static void testInstanceMatrix()
{
	g_test = "instance-matrix";
	const glm::vec3 pos(1.5f, -2.25f, 3.75f);
	const float size = 0.65f;
	const float tiltX = 17.0f;
	const float tiltZ = -33.0f;
	const float spinBase = 41.0f;
	const float spinRate = 23.0f;
	const float timeSeconds = 12.5f;
	const float spin = glm::radians(spinBase + spinRate * timeSeconds);

	const glm::mat4 m = instanceMatrix(pos, size, tiltX, tiltZ, spin);

	// Hand-written reference: the belt's beltRockMatrix formula, same float ops.
	{
		const float x = glm::radians(tiltX);
		const float z = glm::radians(tiltZ);
		const float cx = std::cos(x);
		const float sx = std::sin(x);
		const float cz = std::cos(z);
		const float sz = std::sin(z);
		const float cy = std::cos(spin);
		const float sy = std::sin(spin);
		const float s = size;
		const glm::mat4 ref(
			s * cy * cz, s * (cx * sz + sx * sy * cz), s * (sx * sz - cx * sy * cz), 0.0f,
			-s * cy * sz, s * (cx * cz - sx * sy * sz), s * (sx * cz + cx * sy * sz), 0.0f,
			s * sy, -s * sx * cy, s * cx * cy, 0.0f,
			pos.x, pos.y, pos.z, 1.0f);
		CHECK(matricesBitEqual(m, ref));
	}

	// GLM chain reference: T * S * Rx(tiltX) * Ry(spin) * Rz(tiltZ), the old
	// audit/perf_belt/belt_matrix_verify.cpp construction.
	{
		glm::mat4 chain(1.0f);
		chain = glm::translate(chain, pos);
		chain = glm::scale(chain, glm::vec3(size));
		chain = glm::rotate(chain, glm::radians(tiltX), glm::vec3(1.0f, 0.0f, 0.0f));
		chain = glm::rotate(chain, spin, glm::vec3(0.0f, 1.0f, 0.0f));
		chain = glm::rotate(chain, glm::radians(tiltZ), glm::vec3(0.0f, 0.0f, 1.0f));
		float maxDiff = 0.0f;
		for (int c = 0; c < 4; ++c)
		{
			for (int r = 0; r < 4; ++r)
			{
				maxDiff = std::max(maxDiff, std::fabs(m[c][r] - chain[c][r]));
			}
		}
		CHECK(maxDiff < 1e-5f);
		// Translation column must be exactly the position.
		CHECK(m[3][0] == pos.x && m[3][1] == pos.y && m[3][2] == pos.z && m[3][3] == 1.0f);
		// Bottom row of the upper 3x3 must be zero.
		CHECK(m[0][3] == 0.0f && m[1][3] == 0.0f && m[2][3] == 0.0f);
	}

	// Degenerate case: zero tilt and zero spin is translate * uniform scale.
	{
		const glm::mat4 idm = instanceMatrix(glm::vec3(2.0f, 3.0f, 4.0f), 2.0f, 0.0f, 0.0f, 0.0f);
		CHECK(idm[3][0] == 2.0f && idm[3][1] == 3.0f && idm[3][2] == 4.0f && idm[3][3] == 1.0f);
		CHECK(idm[0][0] == 2.0f && idm[1][1] == 2.0f && idm[2][2] == 2.0f);
		CHECK(idm[0][1] == 0.0f && idm[0][2] == 0.0f && idm[1][0] == 0.0f && idm[1][2] == 0.0f && idm[2][0] == 0.0f && idm[2][1] == 0.0f);
	}

	// instanceMatrixAt == instanceMatrix(radians(spinBase + spinRate * t)).
	{
		const glm::mat4 at = instanceMatrixAt(pos, size, tiltX, tiltZ, spinBase, spinRate, timeSeconds);
		CHECK(matricesBitEqual(at, m));
		const glm::mat4 at2 = instanceMatrixAt(pos, size, tiltX, tiltZ, spinBase, spinRate, 3.25f);
		const glm::mat4 m2 = instanceMatrix(pos, size, tiltX, tiltZ, glm::radians(spinBase + spinRate * 3.25f));
		CHECK(matricesBitEqual(at2, m2));
		CHECK(!matricesBitEqual(at2, at));
		// The slow belt spin actually rotates: 90 degrees must move the local
		// X axis onto the local Z axis.
		const glm::mat4 quarter = instanceMatrixAt(glm::vec3(0.0f), 1.0f, 0.0f, 0.0f, 0.0f, 90.0f, 1.0f);
		CHECK(std::fabs(quarter[0][0]) < 1e-5f && std::fabs(quarter[0][2] - (-1.0f)) < 1e-5f);
		CHECK(std::fabs(quarter[2][0] - 1.0f) < 1e-5f && std::fabs(quarter[2][2]) < 1e-5f);
	}
}

// ---------------------------------------------------------------------------
// 2. prepareInstances
// ---------------------------------------------------------------------------

static const std::vector<InstSpec> kFourInstances = {
	{ glm::vec3(0.0f, 0.0f, 0.0f), 0.5f, 10.0f, 20.0f, 30.0f, 45.0f, glm::vec3(0.0f, 0.0f, 0.0f), 1.0f },
	{ glm::vec3(0.0f, 0.0f, 20.0f), 0.6f, 15.0f, 25.0f, 35.0f, 50.0f, glm::vec3(0.0f, 0.0f, 20.0f), 1.0f },
	{ glm::vec3(0.0f, 0.0f, -20.0f), 0.7f, 20.0f, 30.0f, 40.0f, 55.0f, glm::vec3(0.0f, 0.0f, -20.0f), 1.0f },
	{ glm::vec3(0.0f, 0.0f, 500.0f), 0.8f, 25.0f, 35.0f, 45.0f, 60.0f, glm::vec3(0.0f, 0.0f, 500.0f), 1.0f },
};

static void checkInstanceMatrices(const PreparedInstanceBatch& batch, const std::vector<InstSpec>& specs, float timeSeconds, const char* label)
{
	CHECK(batch.visibleMatrices.size() == batch.visibleStableIndices.size());
	for (std::size_t i = 0; i < batch.visibleStableIndices.size() && i < batch.visibleMatrices.size(); ++i)
	{
		const std::uint32_t index = batch.visibleStableIndices[i];
		if (index >= specs.size())
		{
			CHECK(false);
			continue;
		}
		const InstSpec& s = specs[index];
		const glm::mat4 expected = instanceMatrixAt(s.pos, s.size, s.tiltX, s.tiltZ, s.spinBase, s.spinRate, timeSeconds);
		CHECK(matricesBitEqual(batch.visibleMatrices[i], expected));
		if (!matricesBitEqual(batch.visibleMatrices[i], expected))
		{
			std::printf("  %s matrix[%zu] (stable index %u) does not match instanceMatrixAt\n", label, i, index);
		}
	}
}

static void testInstancePrepare()
{
	g_test = "instance-prepare";
	const std::vector<glm::vec4> values = flattenInstances(kFourInstances);
	const float timeSeconds = 12.5f;
	const GL_FRAME::ViewData viewA = makeView(101, glm::vec3(0.0f, 0.0f, 10.0f), glm::vec3(0.0f));
	const glm::mat4 vpA = viewProjectionOf(viewA);

	// (a) compacted: camera + no shadow caster -> per-instance sphere cull.
	{
		InstanceBatchSource src;
		src.values = values;
		src.timeSeconds = timeSeconds;
		src.hasCamera = true;
		src.castShadow = false;
		src.viewProjection = vpA;
		const PreparedInstanceBatch batch = prepareInstances(src);
		CHECK(batch.ok());
		CHECK(batch.error.empty());
		CHECK(batch.compacted);
		CHECK(!batch.fullStream);
		CHECK(batch.instanceCount == 4u);
		checkU32Vec(batch.visibleStableIndices, { 0u, 2u }, "compacted indices");
		CHECK(batch.tested == 4u);
		CHECK(batch.culled == 2u);
		CHECK(batch.visibleMatrices.size() == 2u);
		checkInstanceMatrices(batch, kFourInstances, timeSeconds, "compacted");
	}

	// (b) shadow caster: full stream, every stable index ascending, no cull.
	{
		InstanceBatchSource src;
		src.values = values;
		src.timeSeconds = timeSeconds;
		src.hasCamera = true;
		src.castShadow = true;
		src.viewProjection = vpA;
		const PreparedInstanceBatch batch = prepareInstances(src);
		CHECK(batch.ok());
		CHECK(!batch.compacted);
		CHECK(batch.fullStream);
		CHECK(batch.instanceCount == 4u);
		checkU32Vec(batch.visibleStableIndices, { 0u, 1u, 2u, 3u }, "full-stream indices");
		CHECK(batch.tested == 4u);
		CHECK(batch.culled == 0u);
		CHECK(batch.visibleMatrices.size() == 4u);
		checkInstanceMatrices(batch, kFourInstances, timeSeconds, "full-stream");
	}

	// (c) no camera, no shadow -> full stream (the camera is not present).
	{
		InstanceBatchSource src;
		src.values = values;
		src.timeSeconds = timeSeconds;
		src.hasCamera = false;
		src.castShadow = false;
		const PreparedInstanceBatch batch = prepareInstances(src);
		CHECK(batch.ok());
		CHECK(!batch.compacted);
		CHECK(batch.fullStream);
		checkU32Vec(batch.visibleStableIndices, { 0u, 1u, 2u, 3u }, "no-camera indices");
		CHECK(batch.tested == 4u && batch.culled == 0u);
		checkInstanceMatrices(batch, kFourInstances, timeSeconds, "no-camera");
	}

	// (d) no camera, shadow caster -> full stream as well.
	{
		InstanceBatchSource src;
		src.values = values;
		src.timeSeconds = timeSeconds;
		src.hasCamera = false;
		src.castShadow = true;
		const PreparedInstanceBatch batch = prepareInstances(src);
		CHECK(batch.ok());
		CHECK(!batch.compacted);
		CHECK(batch.fullStream);
		checkU32Vec(batch.visibleStableIndices, { 0u, 1u, 2u, 3u }, "no-camera-shadow indices");
	}

	// (e) empty batch, compacted: valid, empty lists, counted as an explicit zero.
	{
		InstanceBatchSource src;
		src.hasCamera = true;
		src.castShadow = false;
		src.viewProjection = vpA;
		const PreparedInstanceBatch batch = prepareInstances(src);
		CHECK(batch.ok());
		CHECK(batch.compacted);
		CHECK(!batch.fullStream);
		CHECK(batch.instanceCount == 0u);
		CHECK(batch.visibleStableIndices.empty());
		CHECK(batch.visibleMatrices.empty());
		CHECK(batch.tested == 0u && batch.culled == 0u);
	}

	// (f) empty batch, full stream: flags stay fullStream.
	{
		InstanceBatchSource src;
		src.hasCamera = false;
		src.castShadow = true;
		const PreparedInstanceBatch batch = prepareInstances(src);
		CHECK(batch.ok());
		CHECK(!batch.compacted);
		CHECK(batch.fullStream);
		CHECK(batch.instanceCount == 0u);
		CHECK(batch.visibleStableIndices.empty());
		CHECK(batch.visibleMatrices.empty());
	}

	// (g) malformed source: vec4 count not a multiple of 3 -> error token, no
	// partial output.
	{
		const std::size_t badSizes[] = { 1u, 2u, 4u, 5u };
		for (std::size_t badSize : badSizes)
		{
			InstanceBatchSource src;
			src.values.assign(badSize, glm::vec4(0.0f));
			src.hasCamera = true;
			src.castShadow = false;
			src.viewProjection = vpA;
			const PreparedInstanceBatch batch = prepareInstances(src);
			CHECK(!batch.ok());
			CHECK(batch.error == "instance-source-malformed");
			CHECK(batch.visibleStableIndices.empty());
			CHECK(batch.visibleMatrices.empty());
			CHECK(batch.instanceCount == 0u);
		}
	}

	// (h) non-finite bounds and radii never crash; an instance whose sphere
	// test is inconclusive is kept (fail open), while a NaN position with a
	// finite out-of-frustum bound is still culled.
	{
		std::vector<InstSpec> specs = {
			{ glm::vec3(0.0f, 0.0f, 0.0f), 0.5f, 0.0f, 0.0f, 0.0f, 0.0f, glm::vec3(std::numeric_limits<float>::quiet_NaN()), 1.0f },
			{ glm::vec3(0.0f, 0.0f, 0.0f), 0.5f, 0.0f, 0.0f, 0.0f, 0.0f, glm::vec3(0.0f, 0.0f, 500.0f), std::numeric_limits<float>::quiet_NaN() },
			{ glm::vec3(0.0f, 0.0f, 0.0f), 0.5f, 0.0f, 0.0f, 0.0f, 0.0f, glm::vec3(0.0f, 0.0f, 500.0f), 1.0e9f },
			{ glm::vec3(std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f), 0.5f, 0.0f, 0.0f, 0.0f, 0.0f, glm::vec3(0.0f, 0.0f, 0.0f), 1.0f },
			{ glm::vec3(0.0f), 0.5f, 0.0f, 0.0f, 0.0f, 0.0f, glm::vec3(0.0f, 0.0f, 500.0f), std::numeric_limits<float>::infinity() },
			{ glm::vec3(std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f), 0.5f, 0.0f, 0.0f, 0.0f, 0.0f, glm::vec3(0.0f, 0.0f, 500.0f), 1.0f },
		};
		InstanceBatchSource src;
		src.values = flattenInstances(specs);
		src.hasCamera = true;
		src.castShadow = false;
		src.viewProjection = vpA;
		const PreparedInstanceBatch batch = prepareInstances(src);
		CHECK(batch.ok());
		CHECK(batch.instanceCount == 6u);
		CHECK(batch.tested == 6u);
		CHECK(batch.culled == 1u);
		checkU32Vec(batch.visibleStableIndices, { 0u, 1u, 2u, 3u, 4u }, "non-finite-bounds kept");
		CHECK(batch.visibleMatrices.size() == 5u);
	}

	// (i) an invalid view projection fails open in the compacted branch: all
	// instances kept (Frustum::fromViewProjection returns an identity frustum).
	{
		InstanceBatchSource src;
		src.values = values;
		src.timeSeconds = timeSeconds;
		src.hasCamera = true;
		src.castShadow = false;
		src.viewProjection = glm::mat4(std::numeric_limits<float>::quiet_NaN());
		const PreparedInstanceBatch batch = prepareInstances(src);
		CHECK(batch.ok());
		CHECK(batch.compacted);
		checkU32Vec(batch.visibleStableIndices, { 0u, 1u, 2u, 3u }, "invalid-vp kept");
		CHECK(batch.tested == 4u && batch.culled == 0u);
	}

	// (j) time dependence: the same source at a different time gives the same
	// visible list but different matrices.
	{
		InstanceBatchSource src;
		src.values = values;
		src.timeSeconds = 0.0f;
		src.hasCamera = true;
		src.castShadow = false;
		src.viewProjection = vpA;
		const PreparedInstanceBatch t0 = prepareInstances(src);
		src.timeSeconds = 5.0f;
		const PreparedInstanceBatch t5 = prepareInstances(src);
		CHECK(t0.ok() && t5.ok());
		checkU32Vec(t0.visibleStableIndices, { 0u, 2u }, "t0 indices");
		checkU32Vec(t5.visibleStableIndices, { 0u, 2u }, "t5 indices");
		CHECK(!matricesBitEqual(t0.visibleMatrices[0], t5.visibleMatrices[0]));
		checkInstanceMatrices(t0, kFourInstances, 0.0f, "t0");
		checkInstanceMatrices(t5, kFourInstances, 5.0f, "t5");
	}
}

// ---------------------------------------------------------------------------
// 3. planInstanceUpload
// ---------------------------------------------------------------------------

static PreparedInstanceBatch fakeBatch(std::uint32_t visibleCount)
{
	PreparedInstanceBatch b;
	b.instanceCount = visibleCount;
	for (std::uint32_t i = 0; i < visibleCount; ++i)
	{
		b.visibleStableIndices.push_back(i);
		b.visibleMatrices.push_back(glm::mat4(1.0f));
	}
	return b;
}

static void testPlanInstanceUpload()
{
	g_test = "upload-plan";

	// shrink: previously 5 slots, new visible 3 -> clear tail [3,5)
	{
		const InstanceUploadPlan p = planInstanceUpload(5u, fakeBatch(3u));
		CHECK(p.visibleCount == 3u);
		CHECK(p.tailClear);
		CHECK(p.clearFrom == 3u);
		CHECK(p.clearCount == 2u);
		CHECK(!p.explicitZero);
	}

	// equal: previously 3, new 3 -> nothing to clear
	{
		const InstanceUploadPlan p = planInstanceUpload(3u, fakeBatch(3u));
		CHECK(p.visibleCount == 3u);
		CHECK(!p.tailClear);
		CHECK(p.clearFrom == 0u);
		CHECK(p.clearCount == 0u);
		CHECK(!p.explicitZero);
	}

	// grow: previously 2, new 4 -> nothing to clear
	{
		const InstanceUploadPlan p = planInstanceUpload(2u, fakeBatch(4u));
		CHECK(p.visibleCount == 4u);
		CHECK(!p.tailClear);
		CHECK(p.clearFrom == 0u);
		CHECK(p.clearCount == 0u);
		CHECK(!p.explicitZero);
	}

	// first upload: previously 0, new 2
	{
		const InstanceUploadPlan p = planInstanceUpload(0u, fakeBatch(2u));
		CHECK(p.visibleCount == 2u);
		CHECK(!p.tailClear);
		CHECK(p.clearFrom == 0u);
		CHECK(p.clearCount == 0u);
		CHECK(!p.explicitZero);
	}

	// empty batch, nothing uploaded before: explicit zero, no tail
	{
		const InstanceUploadPlan p = planInstanceUpload(0u, fakeBatch(0u));
		CHECK(p.visibleCount == 0u);
		CHECK(p.explicitZero);
		CHECK(!p.tailClear);
		CHECK(p.clearFrom == 0u);
		CHECK(p.clearCount == 0u);
	}

	// empty batch after 2 slots: explicit zero + tail clear [0,2)
	{
		const InstanceUploadPlan p = planInstanceUpload(2u, fakeBatch(0u));
		CHECK(p.visibleCount == 0u);
		CHECK(p.explicitZero);
		CHECK(p.tailClear);
		CHECK(p.clearFrom == 0u);
		CHECK(p.clearCount == 2u);
	}

	// empty batch after 1 slot
	{
		const InstanceUploadPlan p = planInstanceUpload(1u, fakeBatch(0u));
		CHECK(p.visibleCount == 0u);
		CHECK(p.explicitZero);
		CHECK(p.tailClear);
		CHECK(p.clearFrom == 0u);
		CHECK(p.clearCount == 1u);
	}

	// realistic batch: compacted, all instances culled -> explicit zero over 4
	// previously uploaded slots.
	{
		const GL_FRAME::ViewData view = makeView(101, glm::vec3(0.0f, 0.0f, 10.0f), glm::vec3(0.0f));
		const std::vector<InstSpec> specs = {
			{ glm::vec3(0.0f, 0.0f, 500.0f), 0.5f, 0.0f, 0.0f, 0.0f, 30.0f, glm::vec3(0.0f, 0.0f, 500.0f), 1.0f },
			{ glm::vec3(0.0f, 0.0f, -500.0f), 0.5f, 0.0f, 0.0f, 0.0f, 30.0f, glm::vec3(0.0f, 0.0f, -500.0f), 1.0f },
		};
		InstanceBatchSource src;
		src.values = flattenInstances(specs);
		src.timeSeconds = 1.0f;
		src.hasCamera = true;
		src.castShadow = false;
		src.viewProjection = viewProjectionOf(view);
		const PreparedInstanceBatch batch = prepareInstances(src);
		CHECK(batch.ok());
		CHECK(batch.compacted);
		CHECK(batch.tested == 2u && batch.culled == 2u);
		CHECK(batch.visibleStableIndices.empty());
		const InstanceUploadPlan p = planInstanceUpload(4u, batch);
		CHECK(p.visibleCount == 0u);
		CHECK(p.explicitZero);
		CHECK(p.tailClear);
		CHECK(p.clearFrom == 0u);
		CHECK(p.clearCount == 4u);
	}
}

// ---------------------------------------------------------------------------
// 4. Two-camera / two-view fixture and its hand-computed expectations
// ---------------------------------------------------------------------------

// Non-instanced proxies (stable id -> position / flags):
//   1  opaque      (0,0,0)    castShadow      visible A, B
//   2  opaque      (0,0,20)   castShadow      A: behind; B: visible
//   3  opaque      (0,0,-20)  castShadow      A: visible; B: behind
//   4  opaque      (0,0,20)   no shadow       A: culled; B: visible
//   5  opaque      (0,0,20)   no bounds       unbounded, kept in A and B
//   6  transparent (0,0,1)    castShadow      visible A, B
//   7  transparent (0,0,2)    castShadow      visible A, B
//   8  transparent (0,0,3)    castShadow      visible A, B
//   9  transparent (0,0,20)   castShadow      A: behind; B: visible
//  10  transparent (0,0,-20)  castShadow      A: visible; B: behind
//  11  opaque      (0,0,0)    projection=0    not projected; shadow candidate
//  12  transparent (0,0,0)    projection=0    not projected; never a shadow candidate
//  13  opaque      (0,0,500)  castShadow      outside both frusta; shadow candidate
//  14  opaque      (0,0,500)  no shadow       outside both frusta; not a candidate
//  15  transparent (0,0,5)    castShadow      visible A, B (equal depth with 16)
//  16  transparent (0,0,5)    castShadow      visible A, B
// Instanced proxies (world == identity, instances live in the frozen source):
//  20  key 1001 opaque     castShadow=0 projection=1  compacted
//  21  key 1002 opaque     castShadow=1 projection=1  full stream + shadow candidate
//  22  key 1003 transparent castShadow=0 projection=1  compacted + transparent
//  23  key 1004 opaque     castShadow=0 projection=0  no batch, no source needed
//  24  key 1005 opaque     castShadow=1 projection=0  full stream + shadow candidate
//  25  key 1006 opaque     castShadow=0 projection=1  compacted, empty source
//
// Instance data (keys 1001/1002/1003/1005): 4 instances at z = 0, 20, -20, 500
// with unit-radius bounds. Camera A (eye 0,0,10 looking -Z) sees 0 and -20;
// camera B (eye 0,0,-10 looking +Z) sees 0 and 20.
//
// Camera-space z (view * world * origin):  A: z-10;  B: -(z+10).
//   transparent z:  6:-9/-11  7:-8/-12  8:-7/-13  9:culled/-30  10:-30/culled
//                   15:-5/-15 16:-5/-15 22:-10/-10
//   A order: 10(-30), 22(-10), 6(-9), 7(-8), 8(-7), 15(-5), 16(-5)
//   B order: 9(-30), 15(-15), 16(-15), 8(-13), 7(-12), 6(-11), 22(-10)

static void buildDualViewFixture(GL_RUNTIME::RenderScene& scene, GL_FRAME::FramePacket& packet, std::vector<InstSpec>& specsOut)
{
	const Id epoch = 1;
	std::vector<RenderProxy> proxies;
	proxies.reserve(64);
	auto add = [&](Id id, const glm::vec3& pos) -> RenderProxy&
	{
		proxies.push_back(makeProxy(epoch, id, static_cast<std::uint32_t>(proxies.size()), pos));
		return proxies.back();
	};

	add(1, glm::vec3(0.0f, 0.0f, 0.0f));
	add(2, glm::vec3(0.0f, 0.0f, 20.0f));
	add(3, glm::vec3(0.0f, 0.0f, -20.0f));
	add(4, glm::vec3(0.0f, 0.0f, 20.0f)).castShadow = false;
	add(5, glm::vec3(0.0f, 0.0f, 20.0f)).boundsValid = false;
	add(6, glm::vec3(0.0f, 0.0f, 1.0f)).blend = true;
	add(7, glm::vec3(0.0f, 0.0f, 2.0f)).blend = true;
	add(8, glm::vec3(0.0f, 0.0f, 3.0f)).blend = true;
	add(9, glm::vec3(0.0f, 0.0f, 20.0f)).blend = true;
	add(10, glm::vec3(0.0f, 0.0f, -20.0f)).blend = true;
	add(11, glm::vec3(0.0f, 0.0f, 0.0f)).projection = false;
	{
		RenderProxy& p = add(12, glm::vec3(0.0f, 0.0f, 0.0f));
		p.blend = true;
		p.projection = false;
	}
	add(13, glm::vec3(0.0f, 0.0f, 500.0f));
	add(14, glm::vec3(0.0f, 0.0f, 500.0f)).castShadow = false;
	add(15, glm::vec3(0.0f, 0.0f, 5.0f)).blend = true;
	add(16, glm::vec3(0.0f, 0.0f, 5.0f)).blend = true;

	{
		RenderProxy& p = add(20, glm::vec3(0.0f));
		p.instancingBatchKey = 1001; p.blend = false; p.castShadow = false; p.projection = true;
	}
	{
		RenderProxy& p = add(21, glm::vec3(0.0f));
		p.instancingBatchKey = 1002; p.blend = false; p.castShadow = true; p.projection = true;
	}
	{
		RenderProxy& p = add(22, glm::vec3(0.0f));
		p.instancingBatchKey = 1003; p.blend = true; p.castShadow = false; p.projection = true;
	}
	{
		RenderProxy& p = add(23, glm::vec3(0.0f));
		p.instancingBatchKey = 1004; p.blend = false; p.castShadow = false; p.projection = false;
	}
	{
		RenderProxy& p = add(24, glm::vec3(0.0f));
		p.instancingBatchKey = 1005; p.blend = false; p.castShadow = true; p.projection = false;
	}
	{
		RenderProxy& p = add(25, glm::vec3(0.0f));
		p.instancingBatchKey = 1006; p.blend = false; p.castShadow = false; p.projection = true;
	}

	specsOut = { kFourInstances.begin(), kFourInstances.end() };
	const std::vector<glm::vec4> values = flattenInstances(specsOut);

	auto blocks = std::make_shared<GL_FRAME::FrameBlocks>();
	blocks->worldTimeSeconds = 12.5;
	blocks->timeTick = 750;
	blocks->worldRevision = 3;
	const std::uint64_t sourceKeys[] = { 1001ull, 1002ull, 1003ull, 1005ull };
	for (std::uint64_t key : sourceKeys)
	{
		GL_FRAME::FrozenInstanceSource src;
		src.name = instanceSourceName(key);
		src.values = values;
		src.revision = 1;
		blocks->instances.push_back(src);
	}
	{
		// Explicit zero-instance batch: key 1005? no: key 1006 (proxy 25).
		GL_FRAME::FrozenInstanceSource empty;
		empty.name = instanceSourceName(1006);
		empty.revision = 1;
		blocks->instances.push_back(empty);
	}
	blocks->opaqueExtraProxies = { "vfx:trail", "", "vfx:spark" };

	packet = GL_FRAME::FramePacket{};
	packet.header.ticket.frameId = 7;
	packet.header.ticket.sceneEpoch = 1;
	packet.header.ticket.surfaceEpoch = 1;
	packet.header.ticket.publicationSeq = 1;
	packet.header.world.documentGeneration = 1;
	packet.header.world.stateRevision = 5;
	packet.header.world.operationSerial = 9;
	packet.header.world.projectionVersion = 2;
	packet.views = {
		makeView(101, glm::vec3(0.0f, 0.0f, 10.0f), glm::vec3(0.0f)),
		makeView(102, glm::vec3(0.0f, 0.0f, -10.0f), glm::vec3(0.0f)),
	};
	packet.blocks = blocks;
	packet.scene = fullDelta(epoch, 7, proxies);

	const GL_RUNTIME::RenderScene::ApplyStatus applied = scene.apply(packet.scene);
	CHECK(applied.ok);
	if (!applied.ok)
	{
		std::printf("  fixture scene apply failed: reason=%s phase=%s detail=%s\n", applied.reason.c_str(), applied.phase.c_str(), applied.detail.c_str());
	}
}

static const std::vector<Id> kOpaqueA = { 1, 3, 5, 20, 21, 25 };
static const std::vector<Id> kOpaqueB = { 1, 2, 4, 5, 20, 21, 25 };
static const std::vector<Id> kTransparentA = { 10, 22, 6, 7, 8, 15, 16 };
static const std::vector<Id> kTransparentB = { 9, 15, 16, 8, 7, 6, 22 };
static const std::vector<Id> kShadowCandidates = { 1, 2, 3, 5, 11, 13, 21, 24 };
static const std::vector<std::uint32_t> kExtraOpaque = { 0u, 2u };

struct ExpectedBatch
{
	Id proxyId;
	std::uint64_t batchKey;
	std::uint32_t instanceCount;
	bool compacted;
	bool fullStream;
	std::vector<std::uint32_t> visible;
	std::uint32_t tested;
	std::uint32_t culled;
};

static const std::vector<ExpectedBatch> kBatchesA = {
	{ 20, 1001, 4u, true, false, { 0u, 2u }, 4u, 2u },
	{ 21, 1002, 4u, false, true, { 0u, 1u, 2u, 3u }, 4u, 0u },
	{ 22, 1003, 4u, true, false, { 0u, 2u }, 4u, 2u },
	{ 24, 1005, 4u, false, true, { 0u, 1u, 2u, 3u }, 4u, 0u },
	{ 25, 1006, 0u, true, false, {}, 0u, 0u },
};

static const std::vector<ExpectedBatch> kBatchesB = {
	{ 20, 1001, 4u, true, false, { 0u, 1u }, 4u, 2u },
	{ 21, 1002, 4u, false, true, { 0u, 1u, 2u, 3u }, 4u, 0u },
	{ 22, 1003, 4u, true, false, { 0u, 1u }, 4u, 2u },
	{ 24, 1005, 4u, false, true, { 0u, 1u, 2u, 3u }, 4u, 0u },
	{ 25, 1006, 0u, true, false, {}, 0u, 0u },
};

struct ExpectedStats
{
	std::uint32_t tested;
	std::uint32_t rejected;
	std::uint32_t unbounded;
	std::uint32_t notProjected;
	std::uint32_t opaque;
	std::uint32_t transparent;
	std::uint32_t shadowCandidates;
	std::uint32_t extras;
	std::uint32_t extraRejected;
	std::uint32_t instanceProxies;
	std::uint64_t testedInstances;
	std::uint64_t culledInstances;
	std::uint64_t visibleInstances;
};

static const ExpectedStats kStatsA = { 13, 5, 9, 4, 6, 7, 8, 2, 1, 5, 16, 4, 12 };
static const ExpectedStats kStatsB = { 13, 4, 9, 4, 7, 7, 8, 2, 1, 5, 16, 4, 12 };

static void checkStats(const PreparedView::Stats& a, const ExpectedStats& e, const char* label)
{
	const bool all =
		a.tested == e.tested && a.rejected == e.rejected && a.unbounded == e.unbounded && a.notProjected == e.notProjected
		&& a.opaque == e.opaque && a.transparent == e.transparent && a.shadowCandidates == e.shadowCandidates
		&& a.extras == e.extras && a.extraRejected == e.extraRejected && a.instanceProxies == e.instanceProxies
		&& a.testedInstances == e.testedInstances && a.culledInstances == e.culledInstances && a.visibleInstances == e.visibleInstances;
	CHECK(all);
	if (!all)
	{
		std::printf("  %s stats mismatch:\n    actual:   tested=%u rejected=%u unbounded=%u notProjected=%u opaque=%u transparent=%u shadow=%u extras=%u extraRejected=%u instanceProxies=%u testedInst=%llu culledInst=%llu visibleInst=%llu\n"
			"    expected: tested=%u rejected=%u unbounded=%u notProjected=%u opaque=%u transparent=%u shadow=%u extras=%u extraRejected=%u instanceProxies=%u testedInst=%llu culledInst=%llu visibleInst=%llu\n",
			label,
			a.tested, a.rejected, a.unbounded, a.notProjected, a.opaque, a.transparent, a.shadowCandidates, a.extras, a.extraRejected, a.instanceProxies,
			static_cast<unsigned long long>(a.testedInstances), static_cast<unsigned long long>(a.culledInstances), static_cast<unsigned long long>(a.visibleInstances),
			e.tested, e.rejected, e.unbounded, e.notProjected, e.opaque, e.transparent, e.shadowCandidates, e.extras, e.extraRejected, e.instanceProxies,
			static_cast<unsigned long long>(e.testedInstances), static_cast<unsigned long long>(e.culledInstances), static_cast<unsigned long long>(e.visibleInstances));
	}
}

static void checkBatches(const std::vector<PreparedInstanceBatch>& actual, const std::vector<ExpectedBatch>& expected, const std::vector<InstSpec>& specs, float timeSeconds, const char* label)
{
	CHECK(actual.size() == expected.size());
	if (actual.size() != expected.size())
	{
		std::printf("  %s batch count: actual=%zu expected=%zu\n", label, actual.size(), expected.size());
		return;
	}
	for (std::size_t i = 0; i < actual.size(); ++i)
	{
		const PreparedInstanceBatch& b = actual[i];
		const ExpectedBatch& e = expected[i];
		CHECK(b.proxyStableId == static_cast<std::uint32_t>(e.proxyId));
		CHECK(b.batchKey == e.batchKey);
		CHECK(b.compacted == e.compacted);
		CHECK(b.fullStream == e.fullStream);
		CHECK(b.ok());
		CHECK(b.error.empty());
		CHECK(b.instanceCount == e.instanceCount);
		CHECK(b.instanceCount == static_cast<std::uint32_t>(specs.size()) || e.instanceCount == 0u);
		checkU32Vec(b.visibleStableIndices, e.visible, label);
		CHECK(b.visibleMatrices.size() == e.visible.size());
		CHECK(b.tested == e.tested);
		CHECK(b.culled == e.culled);
		CHECK(b.tested == b.culled + static_cast<std::uint32_t>(e.visible.size()));
		checkInstanceMatrices(b, specs, timeSeconds, label);
	}
}

static void testDualView()
{
	g_test = "dual-view";
	GL_RUNTIME::RenderScene scene;
	GL_FRAME::FramePacket packet;
	std::vector<InstSpec> specs;
	buildDualViewFixture(scene, packet, specs);
	if (scene.list().size() != 22u)
	{
		std::printf("  fixture scene has %zu proxies (expected 22)\n", scene.list().size());
		CHECK(false);
	}
	const float timeSeconds = 12.5f;
	const GL_FRAME::ViewData& camA = packet.views[0];
	const GL_FRAME::ViewData& camB = packet.views[1];

	// Sanity of the hand-computed camera-space z reference values: geometric
	// definition vs the actual view matrices.
	{
		const glm::vec3 probe(0.0f, 0.0f, 5.0f);
		CHECK(std::fabs(referenceCameraSpaceZ(camA, probe) - (-5.0f)) < 1e-5f);
		CHECK(std::fabs(referenceCameraSpaceZ(camB, probe) - (-15.0f)) < 1e-5f);
		const glm::vec4 va = camA.camera.view * glm::vec4(probe, 1.0f);
		const glm::vec4 vb = camB.camera.view * glm::vec4(probe, 1.0f);
		CHECK(std::fabs(va.z - (-5.0f)) < 1e-4f);
		CHECK(std::fabs(vb.z - (-15.0f)) < 1e-4f);
		CHECK(std::fabs((camA.camera.view * glm::vec4(0.0f, 0.0f, 1.0f, 1.0f)).z - (-9.0f)) < 1e-4f);
		CHECK(std::fabs((camB.camera.view * glm::vec4(0.0f, 0.0f, 1.0f, 1.0f)).z - (-11.0f)) < 1e-4f);
	}

	// ---- view A ----
	const ViewPreparationResult ra = prepareView(scene, packet, 101);
	CHECK(ra.ok);
	CHECK(ra.reason.empty());
	CHECK(ra.detail.empty());
	CHECK(ra.view.viewId == 101);
	CHECK(ra.view.frameId == 7);
	CHECK(ra.view.sceneEpoch == 1);
	checkIdVec(ra.view.opaqueIds, kOpaqueA, "A opaqueIds");
	checkIdVec(ra.view.transparentIds, kTransparentA, "A transparentIds");
	checkIdVec(ra.view.shadowCandidateIds, kShadowCandidates, "A shadowCandidateIds");
	checkU32Vec(ra.view.extraOpaqueIndices, kExtraOpaque, "A extraOpaqueIndices");
	checkBatches(ra.view.instanceBatches, kBatchesA, specs, timeSeconds, "A");
	checkStats(ra.view.stats, kStatsA, "A");
	CHECK(ra.view.digest != 0);
	CHECK(ra.view.digest == preparedViewDigest(ra.view));

	// ---- view B ----
	const ViewPreparationResult rb = prepareView(scene, packet, 102);
	CHECK(rb.ok);
	CHECK(rb.reason.empty());
	CHECK(rb.view.viewId == 102);
	CHECK(rb.view.frameId == 7);
	CHECK(rb.view.sceneEpoch == 1);
	checkIdVec(rb.view.opaqueIds, kOpaqueB, "B opaqueIds");
	checkIdVec(rb.view.transparentIds, kTransparentB, "B transparentIds");
	checkIdVec(rb.view.shadowCandidateIds, kShadowCandidates, "B shadowCandidateIds");
	checkU32Vec(rb.view.extraOpaqueIndices, kExtraOpaque, "B extraOpaqueIndices");
	checkBatches(rb.view.instanceBatches, kBatchesB, specs, timeSeconds, "B");
	checkStats(rb.view.stats, kStatsB, "B");
	CHECK(rb.view.digest != 0);
	CHECK(rb.view.digest == preparedViewDigest(rb.view));
	CHECK(ra.view.digest != rb.view.digest);

	// ---- equal-depth pair 15/16: same camera-space z, adjacent and ordered
	// like the old RenderQueue (decorate in traversal order, std::sort on z).
	{
		struct RefEntry { float z; Id id; };
		std::vector<RefEntry> refA = {
			{ -9.0f, 6 }, { -8.0f, 7 }, { -7.0f, 8 }, { -30.0f, 10 }, { -5.0f, 15 }, { -5.0f, 16 }, { -10.0f, 22 },
		};
		std::sort(refA.begin(), refA.end(), [](const RefEntry& a, const RefEntry& b) { return a.z < b.z; });
		std::vector<Id> refIdsA;
		for (const RefEntry& e : refA) refIdsA.push_back(e.id);
		checkIdVec(ra.view.transparentIds, refIdsA, "A transparent reference sort");

		std::vector<RefEntry> refB = {
			{ -11.0f, 6 }, { -12.0f, 7 }, { -13.0f, 8 }, { -30.0f, 9 }, { -15.0f, 15 }, { -15.0f, 16 }, { -10.0f, 22 },
		};
		std::sort(refB.begin(), refB.end(), [](const RefEntry& a, const RefEntry& b) { return a.z < b.z; });
		std::vector<Id> refIdsB;
		for (const RefEntry& e : refB) refIdsB.push_back(e.id);
		checkIdVec(rb.view.transparentIds, refIdsB, "B transparent reference sort");

		for (const std::vector<Id>* list : { &ra.view.transparentIds, &rb.view.transparentIds })
		{
			const std::vector<Id>::const_iterator it = std::find(list->begin(), list->end(), 15);
			CHECK(it != list->end());
			if (it != list->end())
			{
				CHECK(std::next(it) != list->end());
				if (std::next(it) != list->end())
				{
					CHECK(*std::next(it) == 16);
				}
			}
		}
	}

	// ---- transparent ordering is z ascending, not id order ----
	{
		// z ascending for A: 10 (-30) first, 22 (-10) second; B starts with 9.
		CHECK(ra.view.transparentIds.front() == 10);
		CHECK(rb.view.transparentIds.front() == 9);
		// transparent offscreen is neither drawn nor a shadow candidate
		CHECK(std::find(ra.view.transparentIds.begin(), ra.view.transparentIds.end(), 9) == ra.view.transparentIds.end());
		CHECK(std::find(rb.view.transparentIds.begin(), rb.view.transparentIds.end(), 10) == rb.view.transparentIds.end());
		CHECK(std::find(ra.view.shadowCandidateIds.begin(), ra.view.shadowCandidateIds.end(), 6) == ra.view.shadowCandidateIds.end());
		CHECK(std::find(ra.view.shadowCandidateIds.begin(), ra.view.shadowCandidateIds.end(), 12) == ra.view.shadowCandidateIds.end());
		CHECK(std::find(ra.view.shadowCandidateIds.begin(), ra.view.shadowCandidateIds.end(), 2) != ra.view.shadowCandidateIds.end());
		// offscreen opaque casters stay as shadow candidates in both views
		for (Id id : { 2, 3, 13 })
		{
			CHECK(std::find(ra.view.shadowCandidateIds.begin(), ra.view.shadowCandidateIds.end(), id) != ra.view.shadowCandidateIds.end());
			CHECK(std::find(rb.view.shadowCandidateIds.begin(), rb.view.shadowCandidateIds.end(), id) != rb.view.shadowCandidateIds.end());
		}
		// unbounded opaque (5) is drawn in both views
		CHECK(std::find(ra.view.opaqueIds.begin(), ra.view.opaqueIds.end(), 5) != ra.view.opaqueIds.end());
		CHECK(std::find(rb.view.opaqueIds.begin(), rb.view.opaqueIds.end(), 5) != rb.view.opaqueIds.end());
		// offscreen opaque non-caster (4, 14) never appears
		CHECK(std::find(ra.view.opaqueIds.begin(), ra.view.opaqueIds.end(), 4) == ra.view.opaqueIds.end());
		CHECK(std::find(ra.view.opaqueIds.begin(), ra.view.opaqueIds.end(), 14) == ra.view.opaqueIds.end());
	}

	// ---- batch matrices match the frozen source at the packet's world time ----
	{
		const PreparedInstanceBatch& batch20 = ra.view.instanceBatches[0];
		CHECK(batch20.proxyStableId == 20u && batch20.batchKey == 1001u);
		CHECK(batch20.visibleMatrices.size() == 2u);
		if (batch20.visibleMatrices.size() == 2u)
		{
			CHECK(matricesBitEqual(batch20.visibleMatrices[0], instanceMatrixAt(specs[0].pos, specs[0].size, specs[0].tiltX, specs[0].tiltZ, specs[0].spinBase, specs[0].spinRate, timeSeconds)));
			CHECK(matricesBitEqual(batch20.visibleMatrices[1], instanceMatrixAt(specs[2].pos, specs[2].size, specs[2].tiltX, specs[2].tiltZ, specs[2].spinBase, specs[2].spinRate, timeSeconds)));
		}
		// proxy 21 full stream: matrices for all four instances in order
		const PreparedInstanceBatch& batch21 = ra.view.instanceBatches[1];
		CHECK(batch21.fullStream && !batch21.compacted);
		CHECK(batch21.visibleMatrices.size() == 4u);
		for (std::uint32_t i = 0; i < 4u && i < batch21.visibleMatrices.size(); ++i)
		{
			CHECK(matricesBitEqual(batch21.visibleMatrices[i], instanceMatrixAt(specs[i].pos, specs[i].size, specs[i].tiltX, specs[i].tiltZ, specs[i].spinBase, specs[i].spinRate, timeSeconds)));
		}
		// proxy 22 transparent: compacted, same visible set as A camera
		const PreparedInstanceBatch& batch22 = ra.view.instanceBatches[2];
		CHECK(batch22.proxyStableId == 22u && batch22.batchKey == 1003u);
		CHECK(batch22.compacted && !batch22.fullStream);
		checkU32Vec(batch22.visibleStableIndices, { 0u, 2u }, "batch22 A");
		// proxy 24 projection=false shadow caster: full stream without a camera
		const PreparedInstanceBatch& batch24 = ra.view.instanceBatches[3];
		CHECK(batch24.proxyStableId == 24u && batch24.batchKey == 1005u);
		CHECK(batch24.fullStream && !batch24.compacted);
		checkU32Vec(batch24.visibleStableIndices, { 0u, 1u, 2u, 3u }, "batch24 A");
		// proxy 25 empty source: compacted empty batch
		const PreparedInstanceBatch& batch25 = ra.view.instanceBatches[4];
		CHECK(batch25.proxyStableId == 25u && batch25.batchKey == 1006u);
		CHECK(batch25.instanceCount == 0u);
		CHECK(batch25.visibleStableIndices.empty());
		CHECK(batch25.visibleMatrices.empty());
		CHECK(batch25.tested == 0u && batch25.culled == 0u);
		CHECK(batch25.compacted && !batch25.fullStream);
	}
}

// ---------------------------------------------------------------------------
// 5. Order swap, prepareFrame, repeated preparation, input immutability
// ---------------------------------------------------------------------------

static bool sameBatch(const PreparedInstanceBatch& a, const PreparedInstanceBatch& b)
{
	if (a.proxyStableId != b.proxyStableId || a.batchKey != b.batchKey || a.instanceCount != b.instanceCount
		|| a.compacted != b.compacted || a.fullStream != b.fullStream || a.tested != b.tested || a.culled != b.culled
		|| a.error != b.error || a.visibleStableIndices != b.visibleStableIndices
		|| a.visibleMatrices.size() != b.visibleMatrices.size())
	{
		return false;
	}
	for (std::size_t i = 0; i < a.visibleMatrices.size(); ++i)
	{
		if (!matricesBitEqual(a.visibleMatrices[i], b.visibleMatrices[i]))
		{
			return false;
		}
	}
	return true;
}

static bool sameStats(const PreparedView::Stats& a, const PreparedView::Stats& b)
{
	return a.tested == b.tested && a.rejected == b.rejected && a.unbounded == b.unbounded && a.notProjected == b.notProjected
		&& a.opaque == b.opaque && a.transparent == b.transparent && a.shadowCandidates == b.shadowCandidates
		&& a.extras == b.extras && a.extraRejected == b.extraRejected && a.instanceProxies == b.instanceProxies
		&& a.testedInstances == b.testedInstances && a.culledInstances == b.culledInstances && a.visibleInstances == b.visibleInstances;
}

static bool sameViewData(const PreparedView& a, const PreparedView& b)
{
	if (a.viewId != b.viewId || a.frameId != b.frameId || a.sceneEpoch != b.sceneEpoch || a.digest != b.digest)
	{
		return false;
	}
	if (a.opaqueIds != b.opaqueIds || a.transparentIds != b.transparentIds || a.shadowCandidateIds != b.shadowCandidateIds
		|| a.extraOpaqueIndices != b.extraOpaqueIndices || a.instanceBatches.size() != b.instanceBatches.size()
		|| !sameStats(a.stats, b.stats))
	{
		return false;
	}
	for (std::size_t i = 0; i < a.instanceBatches.size(); ++i)
	{
		if (!sameBatch(a.instanceBatches[i], b.instanceBatches[i]))
		{
			return false;
		}
	}
	return true;
}

static void testOrderAndImmutability()
{
	g_test = "order-immutability";
	GL_RUNTIME::RenderScene scene;
	GL_FRAME::FramePacket packet;
	std::vector<InstSpec> specs;
	buildDualViewFixture(scene, packet, specs);

	const std::uint64_t sceneDigestBefore = scene.summary().contentDigest;
	const std::uint64_t sceneCountBefore = scene.summary().proxyCount;
	const std::size_t sceneListBefore = scene.list().size();
	const std::uint64_t packetDigestBefore = GL_FRAME::packetDigestOf(packet);
	const std::size_t packetViewsBefore = packet.views.size();
	const std::size_t packetInstancesBefore = packet.blocks->instances.size();
	const std::size_t packetExtrasBefore = packet.blocks->opaqueExtraProxies.size();

	const PreparedFrameResult ab = prepareFrameInOrder(scene, packet, { 101, 102 });
	const PreparedFrameResult ba = prepareFrameInOrder(scene, packet, { 102, 101 });
	CHECK(ab.ok);
	CHECK(ba.ok);
	CHECK(ab.reason.empty() && ba.reason.empty());
	CHECK(ab.frame.frameId == 7 && ba.frame.frameId == 7);
	CHECK(ab.frame.sceneEpoch == 1 && ba.frame.sceneEpoch == 1);
	CHECK(ab.frame.views.size() == 2u && ba.frame.views.size() == 2u);

	// Preparation order is preserved in PreparedFrame.views.
	CHECK(ab.frame.views[0].viewId == 101);
	CHECK(ab.frame.views[1].viewId == 102);
	CHECK(ba.frame.views[0].viewId == 102);
	CHECK(ba.frame.views[1].viewId == 101);

	// Per-view data is identical regardless of the order.
	const PreparedView& a1 = ab.frame.views[0];
	const PreparedView& b1 = ab.frame.views[1];
	const PreparedView& b2 = ba.frame.views[0];
	const PreparedView& a2 = ba.frame.views[1];
	CHECK(sameViewData(a1, a2));
	CHECK(sameViewData(b1, b2));
	CHECK(a1.digest == a2.digest);
	CHECK(b1.digest == b2.digest);
	CHECK(a1.digest != b1.digest);
	CHECK(a1.digest == preparedViewDigest(a1));
	CHECK(b1.digest == preparedViewDigest(b1));

	// The frame digest is order-sensitive: [A,B] != [B,A], and each equals the
	// helper over its own view list.
	CHECK(ab.frame.digest == preparedFrameDigest(ab.frame));
	CHECK(ba.frame.digest == preparedFrameDigest(ba.frame));
	CHECK(ab.frame.digest != ba.frame.digest);
	CHECK(ab.frame.digest != 0 && ba.frame.digest != 0);

	// prepareFrame prepares every view in packet.views order == [A,B].
	const PreparedFrameResult def = prepareFrame(scene, packet);
	CHECK(def.ok);
	CHECK(def.frame.views.size() == 2u);
	CHECK(def.frame.frameId == 7 && def.frame.sceneEpoch == 1);
	CHECK(def.frame.digest == ab.frame.digest);
	if (def.frame.views.size() == 2u)
	{
		CHECK(sameViewData(def.frame.views[0], a1));
		CHECK(sameViewData(def.frame.views[1], b1));
	}

	// Repeated preparation of the same view is deterministic (no simulation,
	// no hidden state).
	{
		const ViewPreparationResult again = prepareView(scene, packet, 101);
		CHECK(again.ok);
		CHECK(again.view.digest == a1.digest);
		CHECK(sameViewData(again.view, a1));
		const ViewPreparationResult againB = prepareView(scene, packet, 102);
		CHECK(againB.ok);
		CHECK(sameViewData(againB.view, b1));
	}

	// A single-view frame uses the same per-view digest as inside a multi-view
	// frame; its frame digest differs from the two-view frame.
	{
		const PreparedFrameResult single = prepareFrameInOrder(scene, packet, { 102 });
		CHECK(single.ok);
		CHECK(single.frame.views.size() == 1u);
		if (single.frame.views.size() == 1u)
		{
			CHECK(single.frame.views[0].viewId == 102);
			CHECK(single.frame.views[0].digest == b1.digest);
			CHECK(sameViewData(single.frame.views[0], b1));
		}
		CHECK(single.frame.digest == preparedFrameDigest(single.frame));
		CHECK(single.frame.digest != ab.frame.digest);
	}

	// An empty order is valid: no views, deterministic frame digest.
	{
		const PreparedFrameResult none = prepareFrameInOrder(scene, packet, {});
		CHECK(none.ok);
		CHECK(none.frame.views.empty());
		CHECK(none.frame.frameId == 7 && none.frame.sceneEpoch == 1);
		CHECK(none.frame.digest == preparedFrameDigest(none.frame));
		CHECK(none.frame.digest != 0);
		CHECK(none.frame.digest != ab.frame.digest);
	}

	// Inputs are read-only: neither the packet nor the RenderScene changed.
	CHECK(GL_FRAME::packetDigestOf(packet) == packetDigestBefore);
	CHECK(packet.views.size() == packetViewsBefore);
	CHECK(packet.blocks->instances.size() == packetInstancesBefore);
	CHECK(packet.blocks->opaqueExtraProxies.size() == packetExtrasBefore);
	CHECK(scene.summary().contentDigest == sceneDigestBefore);
	CHECK(scene.summary().proxyCount == sceneCountBefore);
	CHECK(scene.list().size() == sceneListBefore);
	CHECK(!scene.summary().faulted);
	CHECK(scene.summary().rejectedApplies == 0u);
}

// ---------------------------------------------------------------------------
// 6. Error paths
// ---------------------------------------------------------------------------

using CamMutator = void (*)(GL_FRAME::ViewCameraData&);

static void camNearZero(GL_FRAME::ViewCameraData& c) { c.nearPlane = 0.0f; }
static void camNearNegative(GL_FRAME::ViewCameraData& c) { c.nearPlane = -0.5f; }
static void camFarEqualsNear(GL_FRAME::ViewCameraData& c) { c.farPlane = c.nearPlane; }
static void camFarLessNear(GL_FRAME::ViewCameraData& c) { c.farPlane = 0.01f; }
static void camNearNaN(GL_FRAME::ViewCameraData& c) { c.nearPlane = std::numeric_limits<float>::quiet_NaN(); }
static void camFarInf(GL_FRAME::ViewCameraData& c) { c.farPlane = std::numeric_limits<float>::infinity(); }
static void camFarNaN(GL_FRAME::ViewCameraData& c) { c.farPlane = std::numeric_limits<float>::quiet_NaN(); }
static void camViewNaN(GL_FRAME::ViewCameraData& c) { c.view[3][0] = std::numeric_limits<float>::quiet_NaN(); }
static void camViewInf(GL_FRAME::ViewCameraData& c) { c.view[2][2] = std::numeric_limits<float>::infinity(); }
static void camProjectionNaN(GL_FRAME::ViewCameraData& c) { c.projection[0][0] = std::numeric_limits<float>::quiet_NaN(); }
static void camProjectionInf(GL_FRAME::ViewCameraData& c) { c.projection[1][1] = -std::numeric_limits<float>::infinity(); }

static void expectInvalidCamera(const GL_RUNTIME::RenderScene& scene, const GL_FRAME::FramePacket& packet, Id viewId, CamMutator mutate)
{
	GL_FRAME::FramePacket bad = GL_FRAME::cloneFramePacket(packet);
	GL_FRAME::ViewCameraData* camera = nullptr;
	for (GL_FRAME::ViewData& view : bad.views)
	{
		if (view.camera.viewId == viewId)
		{
			camera = &view.camera;
		}
	}
	CHECK(camera != nullptr);
	if (camera == nullptr)
	{
		return;
	}
	mutate(*camera);
	const ViewPreparationResult r = prepareView(scene, bad, viewId);
	CHECK(!r.ok);
	CHECK(r.reason == "invalid-camera");
	CHECK(!r.detail.empty());
	CHECK(r.view.digest == 0);
}

static void testErrors()
{
	g_test = "errors";

	// ---- view-not-found ----
	{
		GL_RUNTIME::RenderScene scene;
		GL_FRAME::FramePacket packet;
		packet.views = { makeView(101, glm::vec3(0.0f, 0.0f, 10.0f), glm::vec3(0.0f)) };
		packet.header.ticket.frameId = 2;
		packet.header.ticket.sceneEpoch = 1;

		ViewPreparationResult r = prepareView(scene, packet, 999);
		CHECK(!r.ok);
		CHECK(r.reason == "view-not-found");
		CHECK(r.view.digest == 0);

		r = prepareView(scene, packet, 0);
		CHECK(!r.ok);
		CHECK(r.reason == "view-not-found");

		GL_FRAME::FramePacket emptyPacket;
		r = prepareView(scene, emptyPacket, 101);
		CHECK(!r.ok);
		CHECK(r.reason == "view-not-found");

		const PreparedFrameResult fr = prepareFrameInOrder(scene, emptyPacket, { 101 });
		CHECK(!fr.ok);
		CHECK(fr.reason == "view-not-found");
		CHECK(fr.frame.views.empty());
		CHECK(fr.frame.digest == 0);
	}

	// ---- invalid-camera: near/far sanity, non-finite view / projection ----
	{
		GL_RUNTIME::RenderScene scene;
		const std::vector<RenderProxy> proxies = { makeProxy(1, 1, 0, glm::vec3(0.0f)) };
		CHECK(applyFull(scene, 1, 1, proxies).ok);
		GL_FRAME::FramePacket packet;
		packet.views = {
			makeView(101, glm::vec3(0.0f, 0.0f, 10.0f), glm::vec3(0.0f)),
			makeView(102, glm::vec3(0.0f, 0.0f, -10.0f), glm::vec3(0.0f)),
		};
		packet.header.ticket.frameId = 3;
		packet.header.ticket.sceneEpoch = 1;

		// Baseline: both views valid.
		CHECK(prepareView(scene, packet, 101).ok);
		CHECK(prepareView(scene, packet, 102).ok);

		expectInvalidCamera(scene, packet, 101, camNearZero);
		expectInvalidCamera(scene, packet, 101, camNearNegative);
		expectInvalidCamera(scene, packet, 101, camFarEqualsNear);
		expectInvalidCamera(scene, packet, 101, camFarLessNear);
		expectInvalidCamera(scene, packet, 101, camNearNaN);
		expectInvalidCamera(scene, packet, 101, camFarNaN);
		expectInvalidCamera(scene, packet, 101, camFarInf);
		expectInvalidCamera(scene, packet, 101, camViewNaN);
		expectInvalidCamera(scene, packet, 101, camViewInf);
		expectInvalidCamera(scene, packet, 101, camProjectionNaN);
		expectInvalidCamera(scene, packet, 101, camProjectionInf);
		expectInvalidCamera(scene, packet, 102, camNearZero);
		expectInvalidCamera(scene, packet, 102, camViewNaN);

		// A bad camera on B leaves A preparable; a frame containing B fails
		// with the same token and carries no partial views.
		{
			GL_FRAME::FramePacket bad = GL_FRAME::cloneFramePacket(packet);
			bad.views[1].camera.nearPlane = 0.0f;
			const ViewPreparationResult ra = prepareView(scene, bad, 101);
			CHECK(ra.ok);
			const ViewPreparationResult rb = prepareView(scene, bad, 102);
			CHECK(!rb.ok);
			CHECK(rb.reason == "invalid-camera");
			const PreparedFrameResult f1 = prepareFrameInOrder(scene, bad, { 102, 101 });
			CHECK(!f1.ok);
			CHECK(f1.reason == "invalid-camera");
			CHECK(f1.frame.views.empty());
			CHECK(f1.frame.digest == 0);
			const PreparedFrameResult f2 = prepareFrameInOrder(scene, bad, { 101 });
			CHECK(f2.ok);
			CHECK(f2.frame.views.size() == 1u);
			if (f2.frame.views.size() == 1u)
			{
				CHECK(sameViewData(f2.frame.views[0], ra.view));
			}
		}
	}

	// ---- instance-source-missing / instance-source-malformed ----
	{
		GL_RUNTIME::RenderScene scene;
		CHECK(applyFull(scene, 1, 1, { makeInstancedProxy(1, 5, 0, 77, false, false, true) }).ok);
		GL_FRAME::FramePacket packet;
		packet.views = { makeView(101, glm::vec3(0.0f, 0.0f, 10.0f), glm::vec3(0.0f)) };
		packet.header.ticket.frameId = 2;
		packet.header.ticket.sceneEpoch = 1;

		// blocks == null
		ViewPreparationResult r = prepareView(scene, packet, 101);
		CHECK(!r.ok);
		CHECK(r.reason == "instance-source-missing");
		CHECK(r.detail == "77");
		CHECK(r.view.digest == 0);

		// blocks present, but only another key is frozen
		{
			auto blocks = std::make_shared<GL_FRAME::FrameBlocks>();
			GL_FRAME::FrozenInstanceSource other;
			other.name = instanceSourceName(78);
			other.values = flattenInstances(kFourInstances);
			other.revision = 1;
			blocks->instances.push_back(other);
			packet.blocks = blocks;
			r = prepareView(scene, packet, 101);
			CHECK(!r.ok);
			CHECK(r.reason == "instance-source-missing");
			CHECK(r.detail == "77");

			const PreparedFrameResult fr = prepareFrame(scene, packet);
			CHECK(!fr.ok);
			CHECK(fr.reason == "instance-source-missing");
			CHECK(fr.frame.views.empty());
		}

		// source name matches, but the vec4 count is not a multiple of 3
		{
			auto blocks = std::make_shared<GL_FRAME::FrameBlocks>();
			GL_FRAME::FrozenInstanceSource bad;
			bad.name = instanceSourceName(77);
			bad.values = { glm::vec4(0.0f), glm::vec4(0.0f), glm::vec4(0.0f), glm::vec4(0.0f) };
			bad.revision = 1;
			blocks->instances.push_back(bad);
			packet.blocks = blocks;
			r = prepareView(scene, packet, 101);
			CHECK(!r.ok);
			CHECK(r.reason == "instance-source-malformed");
			CHECK(r.detail.find("instances:77") != std::string::npos);
			CHECK(r.view.digest == 0);
		}

		// correct source -> batch with proxy identity filled in
		{
			auto blocks = std::make_shared<GL_FRAME::FrameBlocks>();
			blocks->worldTimeSeconds = 12.5;
			GL_FRAME::FrozenInstanceSource good;
			good.name = instanceSourceName(77);
			good.values = flattenInstances({
				{ glm::vec3(0.0f, 0.0f, 0.0f), 0.5f, 10.0f, 20.0f, 30.0f, 45.0f, glm::vec3(0.0f, 0.0f, 0.0f), 1.0f },
				{ glm::vec3(0.0f, 0.0f, 500.0f), 0.6f, 15.0f, 25.0f, 35.0f, 50.0f, glm::vec3(0.0f, 0.0f, 500.0f), 1.0f },
			});
			good.revision = 1;
			blocks->instances.push_back(good);
			packet.blocks = blocks;
			r = prepareView(scene, packet, 101);
			CHECK(r.ok);
			CHECK(r.view.opaqueIds == std::vector<Id>{ 5 });
			CHECK(r.view.instanceBatches.size() == 1u);
			if (r.view.instanceBatches.size() == 1u)
			{
				const PreparedInstanceBatch& b = r.view.instanceBatches[0];
				CHECK(b.proxyStableId == 5u);
				CHECK(b.batchKey == 77u);
				CHECK(b.compacted && !b.fullStream);
				CHECK(b.instanceCount == 2u);
				checkU32Vec(b.visibleStableIndices, { 0u }, "single-proxy batch");
				CHECK(b.tested == 2u && b.culled == 1u);
			}
			CHECK(r.view.stats.instanceProxies == 1u);
			CHECK(r.view.stats.testedInstances == 2u);
			CHECK(r.view.stats.culledInstances == 1u);
			CHECK(r.view.stats.visibleInstances == 1u);
			CHECK(r.view.stats.unbounded == 1u);
			CHECK(r.view.stats.shadowCandidates == 0u);
		}
	}

	// ---- instanced proxy with projection == false and castShadow == false:
	// no batch, no instance source needed ----
	{
		GL_RUNTIME::RenderScene scene;
		CHECK(applyFull(scene, 1, 1, { makeInstancedProxy(1, 6, 0, 99, false, false, false), makeProxy(1, 7, 1, glm::vec3(0.0f)) }).ok);
		GL_FRAME::FramePacket packet;
		packet.views = { makeView(101, glm::vec3(0.0f, 0.0f, 10.0f), glm::vec3(0.0f)) };
		packet.header.ticket.frameId = 2;
		packet.header.ticket.sceneEpoch = 1;
		// packet.blocks == null
		const ViewPreparationResult r = prepareView(scene, packet, 101);
		CHECK(r.ok);
		CHECK(r.view.instanceBatches.empty());
		CHECK(r.view.stats.instanceProxies == 0u);
		CHECK(r.view.stats.notProjected == 1u);
		CHECK(r.view.stats.unbounded == 1u);
		CHECK(r.view.stats.tested == 1u);
		CHECK(r.view.stats.rejected == 0u);
		CHECK(r.view.opaqueIds == std::vector<Id>{ 7 });
		// Proxy 7 is a plain opaque, non-instanced proxy; makeProxy defaults
		// castShadow to true so it is the only shadow candidate here.
		CHECK(r.view.shadowCandidateIds == std::vector<Id>{ 7 });
		CHECK(r.view.transparentIds.empty());
	}

	// ---- instanced proxy with projection == false and castShadow == true:
	// full-stream batch is still required (shadow views need offscreen data) ----
	{
		GL_RUNTIME::RenderScene scene;
		CHECK(applyFull(scene, 1, 1, { makeInstancedProxy(1, 6, 0, 88, false, true, false) }).ok);
		GL_FRAME::FramePacket packet;
		packet.views = { makeView(101, glm::vec3(0.0f, 0.0f, 10.0f), glm::vec3(0.0f)) };
		packet.header.ticket.frameId = 2;
		packet.header.ticket.sceneEpoch = 1;

		ViewPreparationResult r = prepareView(scene, packet, 101);
		CHECK(!r.ok);
		CHECK(r.reason == "instance-source-missing");
		CHECK(r.detail == "88");

		auto blocks = std::make_shared<GL_FRAME::FrameBlocks>();
		GL_FRAME::FrozenInstanceSource src;
		src.name = instanceSourceName(88);
		src.values = flattenInstances({
			{ glm::vec3(0.0f, 0.0f, 0.0f), 0.5f, 0.0f, 0.0f, 0.0f, 30.0f, glm::vec3(0.0f, 0.0f, 0.0f), 1.0f },
			{ glm::vec3(0.0f, 0.0f, 500.0f), 0.5f, 0.0f, 0.0f, 0.0f, 30.0f, glm::vec3(0.0f, 0.0f, 500.0f), 1.0f },
		});
		src.revision = 1;
		blocks->instances.push_back(src);
		packet.blocks = blocks;

		r = prepareView(scene, packet, 101);
		CHECK(r.ok);
		CHECK(r.view.instanceBatches.size() == 1u);
		if (r.view.instanceBatches.size() == 1u)
		{
			const PreparedInstanceBatch& b = r.view.instanceBatches[0];
			CHECK(b.fullStream && !b.compacted);
			checkU32Vec(b.visibleStableIndices, { 0u, 1u }, "shadow-only instance batch");
			CHECK(b.tested == 2u && b.culled == 0u);
		}
		CHECK(r.view.shadowCandidateIds == std::vector<Id>{ 6 });
		CHECK(r.view.opaqueIds.empty());
		CHECK(r.view.transparentIds.empty());
		CHECK(r.view.stats.notProjected == 1u);
		CHECK(r.view.stats.unbounded == 1u);
	}

	// ---- invalid camera wins over a missing instance source ----
	{
		GL_RUNTIME::RenderScene scene;
		CHECK(applyFull(scene, 1, 1, { makeInstancedProxy(1, 5, 0, 77, false, false, true) }).ok);
		GL_FRAME::FramePacket packet;
		packet.views = { makeView(101, glm::vec3(0.0f, 0.0f, 10.0f), glm::vec3(0.0f)) };
		packet.views[0].camera.nearPlane = 0.0f;
		packet.header.ticket.frameId = 2;
		packet.header.ticket.sceneEpoch = 1;
		const ViewPreparationResult r = prepareView(scene, packet, 101);
		CHECK(!r.ok);
		CHECK(r.reason == "invalid-camera");
	}

	// ---- empty scene is valid: no proxies, no blocks, empty lists ----
	{
		GL_RUNTIME::RenderScene scene;
		GL_FRAME::FramePacket packet;
		packet.views = { makeView(101, glm::vec3(0.0f, 0.0f, 10.0f), glm::vec3(0.0f)) };
		packet.header.ticket.frameId = 2;
		packet.header.ticket.sceneEpoch = 1;
		const ViewPreparationResult r = prepareView(scene, packet, 101);
		CHECK(r.ok);
		CHECK(r.view.opaqueIds.empty());
		CHECK(r.view.transparentIds.empty());
		CHECK(r.view.shadowCandidateIds.empty());
		CHECK(r.view.extraOpaqueIndices.empty());
		CHECK(r.view.instanceBatches.empty());
		checkStats(r.view.stats, ExpectedStats{ 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 }, "empty");
		CHECK(r.view.digest != 0);
		CHECK(r.view.digest == preparedViewDigest(r.view));
	}

	// ---- frame identity falls back to the scene delta when the ticket is zero ----
	{
		GL_RUNTIME::RenderScene scene;
		CHECK(applyFull(scene, 4, 11, { makeProxy(4, 1, 0, glm::vec3(0.0f)) }).ok);
		GL_FRAME::FramePacket packet;
		packet.views = { makeView(101, glm::vec3(0.0f, 0.0f, 10.0f), glm::vec3(0.0f)) };
		packet.scene = scene.list().empty() ? GL_FRAME::SceneDelta{} : fullDelta(4, 11, { makeProxy(4, 1, 0, glm::vec3(0.0f)) });
		// ticket left zero on purpose
		const ViewPreparationResult r = prepareView(scene, packet, 101);
		CHECK(r.ok);
		CHECK(r.view.frameId == 11);
		CHECK(r.view.sceneEpoch == 4);
		const PreparedFrameResult fr = prepareFrame(scene, packet);
		CHECK(fr.ok);
		CHECK(fr.frame.frameId == 11);
		CHECK(fr.frame.sceneEpoch == 4);
	}
}

// ---------------------------------------------------------------------------
// 7. Digest sensitivity
// ---------------------------------------------------------------------------

static void mutOpaqueAppend(PreparedView& v) { v.opaqueIds.push_back(999); }
static void mutOpaqueSwap(PreparedView& v) { std::swap(v.opaqueIds[0], v.opaqueIds[1]); }
static void mutTransparentPop(PreparedView& v) { v.transparentIds.pop_back(); }
static void mutTransparentSwap(PreparedView& v) { std::swap(v.transparentIds[0], v.transparentIds[1]); }
static void mutShadowAppend(PreparedView& v) { v.shadowCandidateIds.push_back(999); }
static void mutExtraAppend(PreparedView& v) { v.extraOpaqueIndices.push_back(5); }
static void mutExtraSwap(PreparedView& v) { std::swap(v.extraOpaqueIndices[0], v.extraOpaqueIndices[1]); }
static void mutBatchVisible(PreparedView& v) { v.instanceBatches[0].visibleStableIndices[0] += 7; }
static void mutBatchMatrix(PreparedView& v) { v.instanceBatches[0].visibleMatrices[0][3][0] += 0.5f; }
static void mutBatchMatrixSign(PreparedView& v) { v.instanceBatches[0].visibleMatrices[0][0][0] = -v.instanceBatches[0].visibleMatrices[0][0][0]; }
static void mutBatchCompacted(PreparedView& v) { v.instanceBatches[0].compacted = !v.instanceBatches[0].compacted; }
static void mutBatchFullStream(PreparedView& v) { v.instanceBatches[0].fullStream = !v.instanceBatches[0].fullStream; }
static void mutBatchKey(PreparedView& v) { v.instanceBatches[0].batchKey += 1; }
static void mutBatchProxyId(PreparedView& v) { v.instanceBatches[0].proxyStableId += 1; }
static void mutBatchCount(PreparedView& v) { v.instanceBatches[0].instanceCount += 1; }
static void mutBatchTested(PreparedView& v) { v.instanceBatches[0].tested += 1; }
static void mutBatchCulled(PreparedView& v) { v.instanceBatches[0].culled += 1; }
static void mutBatchError(PreparedView& v) { v.instanceBatches[0].error = "x"; }
static void mutBatchPop(PreparedView& v) { v.instanceBatches.pop_back(); }
static void mutStatsTested(PreparedView& v) { v.stats.tested += 1; }
static void mutStatsRejected(PreparedView& v) { v.stats.rejected += 1; }
static void mutStatsUnbounded(PreparedView& v) { v.stats.unbounded += 1; }
static void mutStatsNotProjected(PreparedView& v) { v.stats.notProjected += 1; }
static void mutStatsOpaque(PreparedView& v) { v.stats.opaque += 1; }
static void mutStatsTransparent(PreparedView& v) { v.stats.transparent += 1; }
static void mutStatsShadow(PreparedView& v) { v.stats.shadowCandidates += 1; }
static void mutStatsExtras(PreparedView& v) { v.stats.extras += 1; }
static void mutStatsExtraRejected(PreparedView& v) { v.stats.extraRejected += 1; }
static void mutStatsInstanceProxies(PreparedView& v) { v.stats.instanceProxies += 1; }
static void mutStatsTestedInstances(PreparedView& v) { v.stats.testedInstances += 1; }
static void mutStatsCulledInstances(PreparedView& v) { v.stats.culledInstances += 1; }
static void mutStatsVisibleInstances(PreparedView& v) { v.stats.visibleInstances += 1; }
static void mutFrameId(PreparedView& v) { v.frameId += 1; }
static void mutSceneEpoch(PreparedView& v) { v.sceneEpoch += 1; }
static void mutViewId(PreparedView& v) { v.viewId += 1; }

static void testDigestSensitivity()
{
	g_test = "digest-sensitivity";
	GL_RUNTIME::RenderScene scene;
	GL_FRAME::FramePacket packet;
	std::vector<InstSpec> specs;
	buildDualViewFixture(scene, packet, specs);

	const ViewPreparationResult baseResult = prepareView(scene, packet, 101);
	const ViewPreparationResult otherResult = prepareView(scene, packet, 102);
	CHECK(baseResult.ok && otherResult.ok);
	if (!baseResult.ok || !otherResult.ok)
	{
		return;
	}
	const PreparedView base = baseResult.view;
	const std::uint64_t baseDigest = base.digest;
	CHECK(baseDigest != 0);
	CHECK(preparedViewDigest(base) == baseDigest);

	// Deterministic on identical content (the stored digest is not part of the
	// hash input, so clearing it must not change the result).
	{
		PreparedView copy = base;
		copy.digest = 0;
		CHECK(preparedViewDigest(copy) == baseDigest);
	}

	struct MutatorCase { const char* name; void (*fn)(PreparedView&); };
	const MutatorCase cases[] = {
		{ "opaqueIds append", mutOpaqueAppend },
		{ "opaqueIds order", mutOpaqueSwap },
		{ "transparentIds pop", mutTransparentPop },
		{ "transparentIds order", mutTransparentSwap },
		{ "shadowCandidateIds append", mutShadowAppend },
		{ "extraOpaqueIndices append", mutExtraAppend },
		{ "extraOpaqueIndices order", mutExtraSwap },
		{ "batch visible index", mutBatchVisible },
		{ "batch matrix element", mutBatchMatrix },
		{ "batch matrix sign bit", mutBatchMatrixSign },
		{ "batch compacted flag", mutBatchCompacted },
		{ "batch fullStream flag", mutBatchFullStream },
		{ "batch key", mutBatchKey },
		{ "batch proxyStableId", mutBatchProxyId },
		{ "batch instanceCount", mutBatchCount },
		{ "batch tested", mutBatchTested },
		{ "batch culled", mutBatchCulled },
		{ "batch error", mutBatchError },
		{ "batch removed", mutBatchPop },
		{ "stats.tested", mutStatsTested },
		{ "stats.rejected", mutStatsRejected },
		{ "stats.unbounded", mutStatsUnbounded },
		{ "stats.notProjected", mutStatsNotProjected },
		{ "stats.opaque", mutStatsOpaque },
		{ "stats.transparent", mutStatsTransparent },
		{ "stats.shadowCandidates", mutStatsShadow },
		{ "stats.extras", mutStatsExtras },
		{ "stats.extraRejected", mutStatsExtraRejected },
		{ "stats.instanceProxies", mutStatsInstanceProxies },
		{ "stats.testedInstances", mutStatsTestedInstances },
		{ "stats.culledInstances", mutStatsCulledInstances },
		{ "stats.visibleInstances", mutStatsVisibleInstances },
		{ "viewId", mutViewId },
		{ "frameId", mutFrameId },
		{ "sceneEpoch", mutSceneEpoch },
	};
	for (const MutatorCase& c : cases)
	{
		PreparedView mutated = base;
		c.fn(mutated);
		const std::uint64_t changed = preparedViewDigest(mutated);
		CHECK(changed != baseDigest);
		if (changed == baseDigest)
		{
			std::printf("  digest unchanged for mutation: %s\n", c.name);
		}
	}

	// Same content prepared twice -> same digest (checked above); different
	// views -> different digest.
	CHECK(baseDigest != otherResult.view.digest);

	// preparedFrameDigest sensitivity.
	PreparedFrame frame;
	frame.frameId = 7;
	frame.sceneEpoch = 1;
	frame.views = { base, otherResult.view };
	const std::uint64_t frameDigest = preparedFrameDigest(frame);
	CHECK(frameDigest != 0);
	{
		PreparedFrame m = frame;
		m.views[0].digest += 1;
		CHECK(preparedFrameDigest(m) != frameDigest);
	}
	{
		PreparedFrame m = frame;
		std::swap(m.views[0], m.views[1]);
		CHECK(preparedFrameDigest(m) != frameDigest);
	}
	{
		PreparedFrame m = frame;
		m.frameId += 1;
		CHECK(preparedFrameDigest(m) != frameDigest);
	}
	{
		PreparedFrame m = frame;
		m.sceneEpoch += 1;
		CHECK(preparedFrameDigest(m) != frameDigest);
	}
	{
		PreparedFrame m = frame;
		m.views.pop_back();
		CHECK(preparedFrameDigest(m) != frameDigest);
	}
	{
		PreparedFrame m = frame;
		m.views.push_back(m.views[0]);
		CHECK(preparedFrameDigest(m) != frameDigest);
	}
	// Frame digest mixes in the per-view digest only: mutating view content
	// without refreshing its digest leaves the frame digest unchanged; callers
	// refresh it through prepareView/prepareFrame.
	{
		PreparedFrame m = frame;
		m.views[0].opaqueIds.push_back(12345);
		CHECK(preparedFrameDigest(m) == frameDigest);
	}
	// A real change in prepared view content under the same scene/packet
	// identity (new FrameBlocks time) changes both digests.
	{
		GL_FRAME::FramePacket p3 = GL_FRAME::cloneFramePacket(packet);
		auto blocks = std::make_shared<GL_FRAME::FrameBlocks>(*packet.blocks);
		blocks->worldTimeSeconds = 13.5;
		p3.blocks = blocks;
		const PreparedFrameResult f3 = prepareFrame(scene, p3);
		const PreparedFrameResult f1 = prepareFrame(scene, packet);
		CHECK(f3.ok && f1.ok);
		CHECK(f3.frame.views[0].digest != f1.frame.views[0].digest);
		CHECK(f3.frame.digest != f1.frame.digest);
	}
	// Frame digest also mixes in the frame identity from the packet (ticket
	// fallback), which prepareFrame/prepareFrameInOrder fill from the packet.
	{
		GL_FRAME::FramePacket p2 = GL_FRAME::cloneFramePacket(packet);
		p2.header.ticket.frameId = 8;
		const PreparedFrameResult f2 = prepareFrame(scene, p2);
		const PreparedFrameResult f1 = prepareFrame(scene, packet);
		CHECK(f1.ok && f2.ok);
		CHECK(f1.frame.digest != f2.frame.digest);
		CHECK(f1.frame.views[0].digest != f2.frame.views[0].digest);
	}
}

// ---------------------------------------------------------------------------
// main
// ---------------------------------------------------------------------------

int main()
{
	testInstanceMatrix();
	testInstancePrepare();
	testPlanInstanceUpload();
	testDualView();
	testOrderAndImmutability();
	testErrors();
	testDigestSensitivity();

	if (g_failures == 0)
	{
		std::printf("View preparation test: checks=%d passed=yes\n", g_checks);
		return 0;
	}
	std::printf("View preparation test: checks=%d passed=no (failures=%d)\n", g_checks, g_failures);
	return 1;
}
