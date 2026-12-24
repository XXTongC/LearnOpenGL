// Multithreaded render phase 1 - M4 pure-CPU instance preparation.
// Implements renderer/scene/InstancePreparation.h: the belt's rock matrix,
// per-instance frustum culling / full-stream selection and the upload plan.
// No GL call and no device state is touched here; the sync belt path
// (scene/solar/SolarSystemScene.cpp prepareSolarBelt / beltRockMatrix) stays
// the reference for the matrix formula and the culling rules.

#include "InstancePreparation.h"

#include <cmath>
#include <cstddef>
#include <cstdint>

#include "../Frustum.h"

namespace GL_RUNTIME
{
	namespace
	{
		// One decoded instance record from the frozen 3-vec4 layout.
		struct DecodedInstance
		{
			glm::vec3 position{ 0.0f };
			float size{ 0.0f };
			float tiltXDegrees{ 0.0f };
			float tiltZDegrees{ 0.0f };
			float spinBaseDegrees{ 0.0f };
			float spinRateDegreesPerSecond{ 0.0f };
			glm::vec3 boundCentre{ 0.0f };
			float boundRadius{ 0.0f };
		};

		DecodedInstance decodeInstance(const std::vector<glm::vec4>& values, std::size_t index)
		{
			const std::size_t base = index * kInstanceVec4PerInstance;
			const glm::vec4& positionAndSize = values[base + 0];
			const glm::vec4& tiltsAndSpin = values[base + 1];
			const glm::vec4& bound = values[base + 2];
			DecodedInstance instance;
			instance.position = glm::vec3(positionAndSize);
			instance.size = positionAndSize.w;
			instance.tiltXDegrees = tiltsAndSpin.x;
			instance.tiltZDegrees = tiltsAndSpin.y;
			instance.spinBaseDegrees = tiltsAndSpin.z;
			instance.spinRateDegreesPerSecond = tiltsAndSpin.w;
			instance.boundCentre = glm::vec3(bound);
			instance.boundRadius = bound.w;
			return instance;
		}
	}

	glm::mat4 instanceMatrix(
		const glm::vec3& position,
		float size,
		float tiltXDegrees,
		float tiltZDegrees,
		float spinRadians)
	{
		// Bit-for-bit the old beltRockMatrix (SolarSystemScene.cpp): the same
		// float operations in the same order, so the uploaded matrices are
		// identical to the sync path.
		const float x = glm::radians(tiltXDegrees);
		const float z = glm::radians(tiltZDegrees);
		const float cx = std::cos(x);
		const float sx = std::sin(x);
		const float cz = std::cos(z);
		const float sz = std::sin(z);
		const float cy = std::cos(spinRadians);
		const float sy = std::sin(spinRadians);
		const float s = size;
		return glm::mat4(
			s * cy * cz, s * (cx * sz + sx * sy * cz), s * (sx * sz - cx * sy * cz), 0.0f,
			-s * cy * sz, s * (cx * cz - sx * sy * sz), s * (sx * cz + cx * sy * sz), 0.0f,
			s * sy, -s * sx * cy, s * cx * cy, 0.0f,
			position.x, position.y, position.z, 1.0f
		);
	}

	glm::mat4 instanceMatrixAt(
		const glm::vec3& position,
		float size,
		float tiltXDegrees,
		float tiltZDegrees,
		float spinBaseDegrees,
		float spinRateDegreesPerSecond,
		float timeSeconds)
	{
		// Same spin expression as prepareSolarBelt:
		// glm::radians(spinBase + spinRate * timeSeconds).
		return instanceMatrix(
			position,
			size,
			tiltXDegrees,
			tiltZDegrees,
			glm::radians(spinBaseDegrees + spinRateDegreesPerSecond * timeSeconds));
	}

	PreparedInstanceBatch prepareInstances(const InstanceBatchSource& source)
	{
		PreparedInstanceBatch batch;
		const std::size_t valueCount = source.values.size();
		if (valueCount % kInstanceVec4PerInstance != 0u)
		{
			batch.error = "instance-source-malformed";
			return batch;
		}
		const std::size_t count = valueCount / kInstanceVec4PerInstance;
		if (count > 0xFFFFFFFFull)
		{
			batch.error = "instance-source-malformed";
			return batch;
		}
		batch.instanceCount = static_cast<std::uint32_t>(count);
		// Compact only when a camera is present and the batch does not cast
		// shadows; otherwise keep the whole stream for the shadow views.
		// An empty batch keeps the same flags and yields empty lists.
		batch.compacted = source.hasCamera && !source.castShadow;
		batch.fullStream = !batch.compacted;
		batch.visibleStableIndices.reserve(count);
		batch.visibleMatrices.reserve(count);

		if (!batch.compacted)
		{
			// Full stream: every stable index in ascending order, no culling.
			for (std::size_t index = 0; index < count; ++index)
			{
				const DecodedInstance instance = decodeInstance(source.values, index);
				batch.visibleStableIndices.push_back(static_cast<std::uint32_t>(index));
				batch.visibleMatrices.push_back(instanceMatrixAt(
					instance.position,
					instance.size,
					instance.tiltXDegrees,
					instance.tiltZDegrees,
					instance.spinBaseDegrees,
					instance.spinRateDegreesPerSecond,
					source.timeSeconds));
				++batch.tested;
			}
			return batch;
		}

		// Compacted: sphere test on the static world bound, stable index order.
		// An invalid view projection makes Frustum fail open (keep everything),
		// and non-finite user data never crashes: the comparison is simply
		// false and the instance is kept.
		const GLframework::Frustum frustum = GLframework::Frustum::fromViewProjection(source.viewProjection);
		for (std::size_t index = 0; index < count; ++index)
		{
			const DecodedInstance instance = decodeInstance(source.values, index);
			++batch.tested;
			if (!frustum.intersectsSphere(instance.boundCentre, instance.boundRadius))
			{
				++batch.culled;
				continue;
			}
			batch.visibleStableIndices.push_back(static_cast<std::uint32_t>(index));
			batch.visibleMatrices.push_back(instanceMatrixAt(
				instance.position,
				instance.size,
				instance.tiltXDegrees,
				instance.tiltZDegrees,
				instance.spinBaseDegrees,
				instance.spinRateDegreesPerSecond,
				source.timeSeconds));
		}
		return batch;
	}

	InstanceUploadPlan planInstanceUpload(std::uint32_t previouslyUploadedCount, const PreparedInstanceBatch& batch)
	{
		// Mirrors InstancedMesh::uploadVisibleMatrices:
		//  - an empty batch is an explicit zero upload;
		//  - when the new visible count shrinks, the stale tail
		//    [visibleCount, previouslyUploadedCount) is zeroed.
		InstanceUploadPlan plan;
		plan.visibleCount = static_cast<std::uint32_t>(batch.visibleMatrices.size());
		plan.explicitZero = plan.visibleCount == 0;
		if (previouslyUploadedCount > plan.visibleCount)
		{
			plan.tailClear = true;
			plan.clearFrom = plan.visibleCount;
			plan.clearCount = previouslyUploadedCount - plan.visibleCount;
		}
		return plan;
	}
}
