#pragma once

// Multithreaded render phase 1 - M4 pure-CPU instance preparation.
//
// The solar belt's visible list used to be generated and uploaded in one
// pass (`prepareSolarBelt` called `InstancedMesh::uploadVisibleMatricesDirect`
// inside its culling loop). M4 splits that into:
//   1. a pure-CPU step (this header) that decides which stable instance
//      indices are visible and builds their matrices, with NO GL call and no
//      device state, and
//   2. an explicit device upload step (InstancedMesh / SolarSystemScene).
//
// This header only depends on glm + <vector>/<string>: it compiles and runs
// without a GL context (T11).
//
// Frozen instance source layout (FrameBlocks::instances values, 3 vec4 per
// instance = 12 floats, stable instance index order):
//   float [12*i +  0.. 2] position xyz          vec4[3*i + 0].xyz
//   float [12*i +  3]     uniform size          vec4[3*i + 0].w
//   float [12*i +  4]     tiltX in degrees      vec4[3*i + 1].x
//   float [12*i +  5]     tiltZ in degrees      vec4[3*i + 1].y
//   float [12*i +  6]     spinBase in degrees   vec4[3*i + 1].z
//   float [12*i +  7]     spinRate (deg/s)      vec4[3*i + 1].w
//   float [12*i +  8..10] world bound centre    vec4[3*i + 2].xyz
//   float [12*i + 11]     world bound radius    vec4[3*i + 2].w
//
// Rules (mirroring the sync belt path `prepareSolarBelt`):
//  - compact only when a camera is present, the batch does NOT cast shadows
//    and bounds are available; otherwise keep the whole stream in ascending
//    stable index order (shadows need the offscreen instances);
//  - the frustum test is a sphere test on (bound centre, bound radius);
//  - an empty batch is valid and yields empty lists (explicit zero; the
//    upload side clears the previously visible prefix);
//  - the matrix formula is the belt's `beltRockMatrix` bit-for-bit.

#include <cstdint>
#include <string>
#include <vector>
#include <glm/glm.hpp>

namespace GL_RUNTIME
{
	// Number of vec4 values per instance in a frozen instance source.
	inline constexpr std::uint32_t kInstanceVec4PerInstance = 3u;

	// One frozen instanced batch (one asteroid belt group, one proxy).
	struct InstanceBatchSource
	{
		// Flattened frozen values: kInstanceVec4PerInstance vec4 per instance,
		// in stable instance index order. Empty = explicit zero-instance batch.
		std::vector<glm::vec4> values;
		float timeSeconds{ 0.0f };
		bool castShadow{ false };
		bool hasCamera{ false };
		glm::mat4 viewProjection{ 1.0f };
	};

	struct PreparedInstanceBatch
	{
		// Identity of the owning instanced proxy (stable id + batch key).
		std::uint32_t proxyStableId{ 0 };
		std::uint64_t batchKey{ 0 };
		std::uint32_t instanceCount{ 0 };      // stable count in the source
		bool compacted{ false };               // true: per-instance frustum culling applied
		bool fullStream{ false };              // true: all instances kept (shadow caster / no camera)
		// Ascending stable instance indices and their matrices, same order.
		std::vector<std::uint32_t> visibleStableIndices;
		std::vector<glm::mat4> visibleMatrices;
		std::uint32_t tested{ 0 };
		std::uint32_t culled{ 0 };
		std::string error;                     // empty = ok
		bool ok() const { return error.empty(); }
	};

	// The belt's rock matrix (identical formula to the old beltRockMatrix).
	// tiltX/tiltZ are in degrees; spin is in radians.
	glm::mat4 instanceMatrix(
		const glm::vec3& position,
		float size,
		float tiltXDegrees,
		float tiltZDegrees,
		float spinRadians);

	// Convenience wrapper: spinRadians = radians(spinBase + spinRate*timeSeconds).
	glm::mat4 instanceMatrixAt(
		const glm::vec3& position,
		float size,
		float tiltXDegrees,
		float tiltZDegrees,
		float spinBaseDegrees,
		float spinRateDegreesPerSecond,
		float timeSeconds);

	// Pure-CPU preparation of one instanced batch. Never touches GL.
	PreparedInstanceBatch prepareInstances(const InstanceBatchSource& source);

	// Pure description of the device-side tail-clear upload (mirrors
	// InstancedMesh::uploadVisibleMatrices): given how many slots were
	// uploaded previously, how many slots the new batch fills and how many
	// stale slots must be zeroed. An empty batch is an explicit zero upload.
	struct InstanceUploadPlan
	{
		std::uint32_t visibleCount{ 0 };
		std::uint32_t clearFrom{ 0 };
		std::uint32_t clearCount{ 0 };
		bool tailClear{ false };
		bool explicitZero{ false };
	};

	InstanceUploadPlan planInstanceUpload(std::uint32_t previouslyUploadedCount, const PreparedInstanceBatch& batch);
}
