#include "EditorPicking.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <sstream>

#include "../../framework/object.h"
#include "../../framework/scene.h"
#include "../../framework/geometry.h"
#include "../../mesh/mesh.h"
#include "../../mesh/instancedMesh.h"

namespace
{
	constexpr float kTieRelativeTolerance = 1e-5f;
	constexpr float kSlabEpsilon = 1e-6f;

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

	bool isSingular(const glm::mat4& matrix, glm::mat4& inverseOut)
	{
		const float determinant = glm::determinant(matrix);
		const float scale = std::fabs(glm::determinant(glm::mat3(matrix)));
		if (!std::isfinite(determinant) || std::fabs(determinant) <= 1e-12f)
		{
			return true;
		}
		inverseOut = glm::inverse(matrix);
		return !isFiniteMatrix(inverseOut)
			|| !std::isfinite(scale)
			|| scale <= 1e-12f;
	}

	std::string formatFloat(float value)
	{
		std::ostringstream stream;
		stream.precision(6);
		stream << std::fixed << value;
		return stream.str();
	}
}

namespace GL_EDITOR
{
	std::string canonicalKeyText(const SelectionKey& key)
	{
		std::ostringstream stream;
		stream << static_cast<int>(key.domain) << '|'
			<< static_cast<int>(key.kind) << '|'
			<< key.nameSpace << '|'
			<< key.docId << '|'
			<< key.persistentId << '|'
			<< key.serialId << '|'
			<< (key.hasInstance ? 1 : 0) << '|'
			<< key.stableInstanceIndex << '|'
			<< key.instanceSetEpoch << '|'
			<< key.documentGeneration;
		return stream.str();
	}

	bool buildPickRay(
		const PickFrame& frame,
		float contentX,
		float contentY,
		EditorPickRay& ray,
		std::string* error
	)
	{
		ray = EditorPickRay{};
		const auto fail = [&ray, error](const std::string& message)
		{
			ray.valid = false;
			ray.reason = message;
			if (error != nullptr)
			{
				*error = message;
			}
			return false;
		};

		if (!frame.valid)
		{
			return fail("frame-invalid");
		}
		if (frame.contentWidth <= 0 || frame.contentHeight <= 0)
		{
			return fail("content-size-invalid");
		}
		if (contentX < 0.0f || contentY < 0.0f
			|| contentX > static_cast<float>(frame.contentWidth)
			|| contentY > static_cast<float>(frame.contentHeight))
		{
			return fail("point-outside-content");
		}

		glm::mat4 view{ 1.0f };
		glm::mat4 projection{ 1.0f };
		for (int row = 0; row < 4; ++row)
		{
			for (int column = 0; column < 4; ++column)
			{
				view[column][row] = frame.viewMatrix[row * 4 + column];
				projection[column][row] = frame.projectionMatrix[row * 4 + column];
			}
		}

		const glm::mat4 viewProjection = projection * view;
		glm::mat4 inverseViewProjection{ 1.0f };
		if (isSingular(viewProjection, inverseViewProjection))
		{
			return fail("view-projection-singular");
		}

		const float halfWidth = static_cast<float>(frame.contentWidth) * 0.5f;
		const float halfHeight = static_cast<float>(frame.contentHeight) * 0.5f;
		const float ndcX = (contentX - halfWidth) / halfWidth;
		const float ndcY = (halfHeight - contentY) / halfHeight;

		const glm::vec4 nearClip(ndcX, ndcY, -1.0f, 1.0f);
		const glm::vec4 farClip(ndcX, ndcY, 1.0f, 1.0f);
		glm::vec4 nearWorld = inverseViewProjection * nearClip;
		glm::vec4 farWorld = inverseViewProjection * farClip;
		if (std::fabs(nearWorld.w) <= 1e-8f || std::fabs(farWorld.w) <= 1e-8f)
		{
			return fail("clip-w-degenerate");
		}
		nearWorld /= nearWorld.w;
		farWorld /= farWorld.w;

		const glm::vec3 origin(nearWorld);
		const glm::vec3 delta(glm::vec3(farWorld) - origin);
		if (!std::isfinite(origin.x) || !std::isfinite(origin.y) || !std::isfinite(origin.z)
			|| !std::isfinite(delta.x) || !std::isfinite(delta.y) || !std::isfinite(delta.z))
		{
			return fail("ray-not-finite");
		}
		if (glm::dot(delta, delta) <= 1e-20f)
		{
			return fail("ray-degenerate");
		}

		ray.valid = true;
		ray.origin = origin;
		ray.delta = delta;
		ray.reason.clear();
		return true;
	}

	bool intersectPickSegmentModelAabb(
		const glm::mat4& worldMatrix,
		const glm::vec3& localBoundsMin,
		const glm::vec3& localBoundsMax,
		const EditorPickRay& ray,
		float* tOut,
		std::string* error
	)
	{
		if (!ray.valid || tOut == nullptr)
		{
			if (error != nullptr)
			{
				*error = "ray-invalid";
			}
			return false;
		}
		glm::mat4 inverseWorld{ 1.0f };
		if (isSingular(worldMatrix, inverseWorld))
		{
			if (error != nullptr)
			{
				*error = "world-matrix-singular";
			}
			return false;
		}

		const glm::vec4 localOrigin4 = inverseWorld * glm::vec4(ray.origin, 1.0f);
		const glm::vec4 localDelta4 = inverseWorld * glm::vec4(ray.delta, 0.0f);
		const glm::vec3 localOrigin(localOrigin4);
		// Deliberately unnormalized: t stays the world-space segment parameter.
		const glm::vec3 localDelta(localDelta4);
		if (!std::isfinite(localDelta.x) || !std::isfinite(localDelta.y) || !std::isfinite(localDelta.z))
		{
			if (error != nullptr)
			{
				*error = "local-ray-not-finite";
			}
			return false;
		}

		glm::vec3 minimum = glm::min(localBoundsMin, localBoundsMax);
		glm::vec3 maximum = glm::max(localBoundsMin, localBoundsMax);
		// Degenerate boxes still behave like a point/plane; widen by a tiny epsilon
		// so the slab test cannot divide by a zero direction component.
		for (int axis = 0; axis < 3; ++axis)
		{
			if (std::fabs(maximum[axis] - minimum[axis]) <= 1e-9f)
			{
				minimum[axis] -= 1e-6f;
				maximum[axis] += 1e-6f;
			}
		}

		float tMin = 0.0f;
		float tMax = 1.0f;
		for (int axis = 0; axis < 3; ++axis)
		{
			const float origin = localOrigin[axis];
			const float direction = localDelta[axis];
			if (std::fabs(direction) < kSlabEpsilon)
			{
				if (origin < minimum[axis] || origin > maximum[axis])
				{
					return false;
				}
				continue;
			}
			const float inverseDirection = 1.0f / direction;
			float axisMin = (minimum[axis] - origin) * inverseDirection;
			float axisMax = (maximum[axis] - origin) * inverseDirection;
			if (axisMin > axisMax)
			{
				std::swap(axisMin, axisMax);
			}
			tMin = std::max(tMin, axisMin);
			tMax = std::min(tMax, axisMax);
			if (tMin > tMax)
			{
				return false;
			}
		}
		if (tMax < 0.0f || tMin > 1.0f)
		{
			return false;
		}
		*tOut = tMin;
		return true;
	}

	bool worldAabbInsideFrustum(
		const glm::mat4& viewProjection,
		const glm::vec3& worldMin,
		const glm::vec3& worldMax
	)
	{
		glm::vec4 planes[6]{};
		for (int column = 0; column < 4; ++column)
		{
			planes[0][column] = viewProjection[column][3] + viewProjection[column][0];
			planes[1][column] = viewProjection[column][3] - viewProjection[column][0];
			planes[2][column] = viewProjection[column][3] + viewProjection[column][1];
			planes[3][column] = viewProjection[column][3] - viewProjection[column][1];
			planes[4][column] = viewProjection[column][3] + viewProjection[column][2];
			planes[5][column] = viewProjection[column][3] - viewProjection[column][2];
		}
		for (auto& plane : planes)
		{
			const float length = glm::length(glm::vec3(plane));
			if (length <= 1e-12f)
			{
				return true; // conservative: never cull on a degenerate plane
			}
			plane /= length;
		}

		for (const glm::vec4& plane : planes)
		{
			bool anyInside = false;
			for (int corner = 0; corner < 8 && !anyInside; ++corner)
			{
				const glm::vec3 point(
					(corner & 1) != 0 ? worldMax.x : worldMin.x,
					(corner & 2) != 0 ? worldMax.y : worldMin.y,
					(corner & 4) != 0 ? worldMax.z : worldMin.z
				);
				const float distance = plane.x * point.x + plane.y * point.y + plane.z * point.z + plane.w;
				if (distance >= 0.0f)
				{
					anyInside = true;
				}
			}
			if (!anyInside)
			{
				return false;
			}
		}
		return true;
	}

	EditorPickResult pickNearest(
		const PickFrame& frame,
		const EditorPickRay& ray,
		const std::vector<EditorPickCandidate>& candidates,
		const EditorPickQuery& query
	)
	{
		EditorPickResult result{};
		const auto started = std::chrono::steady_clock::now();
		const auto finish = [&result, started]()
		{
			const auto elapsed = std::chrono::steady_clock::now() - started;
			result.pickMicroseconds = std::chrono::duration<double, std::micro>(elapsed).count();
			return result;
		};

		if (!ray.valid)
		{
			result.status = ResolveStatus::Invalid;
			result.reason = ray.reason.empty() ? "ray-invalid" : ray.reason;
			return finish();
		}
		if (!frame.valid)
		{
			result.status = ResolveStatus::Invalid;
			result.reason = "frame-invalid";
			return finish();
		}
		if (query.documentGeneration != 0
			&& frame.documentGeneration != 0
			&& query.documentGeneration != frame.documentGeneration)
		{
			result.status = ResolveStatus::Stale;
			result.reason = "generation-mismatch";
			return finish();
		}

		glm::mat4 view{ 1.0f };
		glm::mat4 projection{ 1.0f };
		for (int row = 0; row < 4; ++row)
		{
			for (int column = 0; column < 4; ++column)
			{
				view[column][row] = frame.viewMatrix[row * 4 + column];
				projection[column][row] = frame.projectionMatrix[row * 4 + column];
			}
		}
		const glm::mat4 viewProjection = projection * view;

		// FIX-3 (edit/selection-design.md §6): hot-path restructuring. The
		// original per-candidate path inverted every world matrix, transformed
		// eight corners and re-normalised six frustum planes per candidate,
		// which measured about 21 ms/query in Debug|x64 for 1250 candidates.
		// The order below keeps the exact same acceptance semantics:
		//   1. singular matrices are still classified Invalid;
		//   2. the same tight world AABB (AABB of the transformed local box) is
		//      tested against the same six normalized frustum planes;
		//   3. a conservative world-space ray/AABB slab test rejects candidates
		//      before the exact local-space box test; the exact test, tie
		//      tolerance and canonical key tie-break are unchanged.
		// Frustum planes are built and normalized once per query.
		float planeCoefficients[6][4]{};
		{
			for (int column = 0; column < 4; ++column)
			{
				planeCoefficients[0][column] = viewProjection[column][3] + viewProjection[column][0];
				planeCoefficients[1][column] = viewProjection[column][3] - viewProjection[column][0];
				planeCoefficients[2][column] = viewProjection[column][3] + viewProjection[column][1];
				planeCoefficients[3][column] = viewProjection[column][3] - viewProjection[column][1];
				planeCoefficients[4][column] = viewProjection[column][3] + viewProjection[column][2];
				planeCoefficients[5][column] = viewProjection[column][3] - viewProjection[column][2];
			}
			for (int index = 0; index < 6; ++index)
			{
				const float length = std::sqrt(
					planeCoefficients[index][0] * planeCoefficients[index][0]
					+ planeCoefficients[index][1] * planeCoefficients[index][1]
					+ planeCoefficients[index][2] * planeCoefficients[index][2]);
				if (length > 1e-12f)
				{
					const float inverseLength = 1.0f / length;
					for (int column = 0; column < 4; ++column)
					{
						planeCoefficients[index][column] *= inverseLength;
					}
				}
				else
				{
					// Degenerate plane: never cull (matches worldAabbInsideFrustum).
					planeCoefficients[index][0] = 0.0f;
					planeCoefficients[index][1] = 0.0f;
					planeCoefficients[index][2] = 0.0f;
					planeCoefficients[index][3] = 1.0f;
				}
			}
		}
		const float rayOriginX = ray.origin.x;
		const float rayOriginY = ray.origin.y;
		const float rayOriginZ = ray.origin.z;
		const float rayDeltaX = ray.delta.x;
		const float rayDeltaY = ray.delta.y;
		const float rayDeltaZ = ray.delta.z;

		float bestT = std::numeric_limits<float>::infinity();
		const EditorPickCandidate* best = nullptr;
		std::uint32_t invalidCandidates = 0;

		for (const EditorPickCandidate& candidate : candidates)
		{
			++result.candidateCount;
			if (candidate.key.documentGeneration != 0
				&& frame.documentGeneration != 0
				&& candidate.key.documentGeneration != frame.documentGeneration)
			{
				continue;
			}
			// Affine matrices: determinant of the 4x4 equals the determinant of
			// the upper-left 3x3, which is what isSingular() compares against
			// 1e-12 (plus a finite check).
			const float* matrix = &candidate.worldMatrix[0][0];
			const float m00 = matrix[0];
			const float m01 = matrix[4];
			const float m02 = matrix[8];
			const float m10 = matrix[1];
			const float m11 = matrix[5];
			const float m12 = matrix[9];
			const float m20 = matrix[2];
			const float m21 = matrix[6];
			const float m22 = matrix[10];
			const float determinant3 =
				m00 * (m11 * m22 - m12 * m21)
				- m01 * (m10 * m22 - m12 * m20)
				+ m02 * (m10 * m21 - m11 * m20);
			if (!std::isfinite(determinant3) || std::fabs(determinant3) <= 1e-12f)
			{
				++invalidCandidates;
				continue;
			}
			// Tight world AABB of the transformed local box:
			// center' = M * center, extent' = |M| * extent.
			const float centerX = (candidate.localBoundsMin.x + candidate.localBoundsMax.x) * 0.5f;
			const float centerY = (candidate.localBoundsMin.y + candidate.localBoundsMax.y) * 0.5f;
			const float centerZ = (candidate.localBoundsMin.z + candidate.localBoundsMax.z) * 0.5f;
			const float extentX = std::fabs(candidate.localBoundsMax.x - candidate.localBoundsMin.x) * 0.5f;
			const float extentY = std::fabs(candidate.localBoundsMax.y - candidate.localBoundsMin.y) * 0.5f;
			const float extentZ = std::fabs(candidate.localBoundsMax.z - candidate.localBoundsMin.z) * 0.5f;
			const float worldCenterX = matrix[0] * centerX + matrix[4] * centerY + matrix[8] * centerZ + matrix[12];
			const float worldCenterY = matrix[1] * centerX + matrix[5] * centerY + matrix[9] * centerZ + matrix[13];
			const float worldCenterZ = matrix[2] * centerX + matrix[6] * centerY + matrix[10] * centerZ + matrix[14];
			const float worldExtentX = std::fabs(matrix[0]) * extentX + std::fabs(matrix[4]) * extentY + std::fabs(matrix[8]) * extentZ;
			const float worldExtentY = std::fabs(matrix[1]) * extentX + std::fabs(matrix[5]) * extentY + std::fabs(matrix[9]) * extentZ;
			const float worldExtentZ = std::fabs(matrix[2]) * extentX + std::fabs(matrix[6]) * extentY + std::fabs(matrix[10]) * extentZ;
			const float worldMinX = worldCenterX - worldExtentX;
			const float worldMinY = worldCenterY - worldExtentY;
			const float worldMinZ = worldCenterZ - worldExtentZ;
			const float worldMaxX = worldCenterX + worldExtentX;
			const float worldMaxY = worldCenterY + worldExtentY;
			const float worldMaxZ = worldCenterZ + worldExtentZ;
			// Frustum test: the AABB is outside a plane iff its farthest corner
			// along the plane normal is behind the plane (p-vertex). Equivalent
			// to worldAabbInsideFrustum's "any corner with distance >= 0" loop.
			bool insideFrustum = true;
			for (int index = 0; index < 6; ++index)
			{
				const float* plane = planeCoefficients[index];
				const float px = plane[0] >= 0.0f ? worldMaxX : worldMinX;
				const float py = plane[1] >= 0.0f ? worldMaxY : worldMinY;
				const float pz = plane[2] >= 0.0f ? worldMaxZ : worldMinZ;
				if (plane[0] * px + plane[1] * py + plane[2] * pz + plane[3] < 0.0f)
				{
					insideFrustum = false;
					break;
				}
			}
			if (!insideFrustum)
			{
				++result.frustumCulledCount;
				continue;
			}

			++result.testedCount;
			// Conservative world-space segment/AABB slab pre-test. A ray that
			// misses the world AABB cannot hit the transformed local box; hits
			// fall through to the exact local-space test below.
			bool slabHit = true;
			{
				float tMinWorld = 0.0f;
				float tMaxWorld = 1.0f;
				const float origins[3] = { rayOriginX, rayOriginY, rayOriginZ };
				const float deltas[3] = { rayDeltaX, rayDeltaY, rayDeltaZ };
				const float minimums[3] = { worldMinX, worldMinY, worldMinZ };
				const float maximums[3] = { worldMaxX, worldMaxY, worldMaxZ };
				for (int axis = 0; axis < 3; ++axis)
				{
					const float origin = origins[axis];
					const float direction = deltas[axis];
					if (std::fabs(direction) < kSlabEpsilon)
					{
						if (origin < minimums[axis] || origin > maximums[axis])
						{
							slabHit = false;
							break;
						}
						continue;
					}
					const float inverseDirection = 1.0f / direction;
					float axisMin = (minimums[axis] - origin) * inverseDirection;
					float axisMax = (maximums[axis] - origin) * inverseDirection;
					if (axisMin > axisMax)
					{
						const float swap = axisMin;
						axisMin = axisMax;
						axisMax = swap;
					}
					if (axisMin > tMinWorld)
					{
						tMinWorld = axisMin;
					}
					if (axisMax < tMaxWorld)
					{
						tMaxWorld = axisMax;
					}
					if (tMinWorld > tMaxWorld)
					{
						slabHit = false;
						break;
					}
				}
				if (tMaxWorld < 0.0f || tMinWorld > 1.0f)
				{
					slabHit = false;
				}
			}
			if (!slabHit)
			{
				continue;
			}

			float t = 0.0f;
			std::string intersectError;
			if (!intersectPickSegmentModelAabb(
				candidate.worldMatrix,
				candidate.localBoundsMin,
				candidate.localBoundsMax,
				ray,
				&t,
				&intersectError))
			{
				if (!intersectError.empty())
				{
					++invalidCandidates;
				}
				continue;
			}

			const bool closer = t < bestT;
			const float tolerance = kTieRelativeTolerance * std::max(1.0f, std::fmin(bestT, t));
			const bool tied = best != nullptr && std::fabs(t - bestT) <= tolerance;
			if (closer && !tied)
			{
				bestT = t;
				best = &candidate;
			}
			else if (tied && canonicalLess(candidate.key, best->key))
			{
				// Deterministic tie-break: canonical key order, not pointer order.
				bestT = t;
				best = &candidate;
			}
		}

		if (invalidCandidates > 0 && best == nullptr)
		{
			result.status = ResolveStatus::Invalid;
			result.reason = "no-valid-candidates";
			return finish();
		}
		if (best == nullptr)
		{
			result.status = ResolveStatus::Miss;
			result.reason = "no-hit";
			return finish();
		}

		result.status = ResolveStatus::Hit;
		result.hit = EditorPickHit{ best->key, bestT };
		result.reason.clear();
		return finish();
	}

	bool collectScenePickCandidates(
		const std::shared_ptr<GLframework::Scene>& scene,
		std::uint64_t documentGeneration,
		std::vector<EditorPickCandidate>& candidates,
		std::string* error
	)
	{
		candidates.clear();
		std::string walkError;
		bool ok = true;

		const auto makeKey = [documentGeneration](const GLframework::Object& object)
		{
			SelectionKey key{};
			key.domain = SelectionDomain::Scene;
			key.kind = SelectionTargetKind::Object;
			key.documentGeneration = documentGeneration;
			key.nameSpace = "primary";
			key.serialId = object.getSerialId();
			return key;
		};

		const auto walk = [&](const auto& self, const std::shared_ptr<GLframework::Object>& object) -> void
		{
			if (!object)
			{
				return;
			}
			if (object->getType() == GLframework::ObjectType::Mesh
				|| object->getType() == GLframework::ObjectType::InstancedMesh)
			{
				auto mesh = std::static_pointer_cast<GLframework::Mesh>(object);
				if (!mesh->getGeometry())
				{
					ok = false;
					walkError = "mesh-without-geometry";
				}
				else
				{
					const glm::vec3 boundsMin = mesh->getGeometry()->getBoundsMin();
					const glm::vec3 boundsMax = mesh->getGeometry()->getBoundsMax();
					// FIX-3 (edit/selection-design.md §6): hoist the per-object
					// work out of the instance loop. `getModelMatrix()` walks the
					// parent chain and composes TRS; calling it once per instance
					// dominated candidate collection in the benchmark.
					const SelectionKey baseKey = makeKey(*object);
					const glm::mat4 hostWorld = object->getModelMatrix();
					if (object->getType() == GLframework::ObjectType::InstancedMesh)
					{
						auto instanced = std::static_pointer_cast<GLframework::InstancedMesh>(object);
						const std::vector<glm::mat4>& stable = instanced->getCpuInstanceMatrices();
						const std::vector<std::uint32_t>& visible = instanced->getVisibleInstanceIndices();
						const std::uint64_t epoch = instanced->getInstanceSetEpoch();
						for (const std::uint32_t stableIndex : visible)
						{
							if (stableIndex >= stable.size())
							{
								ok = false;
								walkError = "instance-index-out-of-range";
								continue;
							}
							EditorPickCandidate candidate{};
							candidate.key = baseKey;
							candidate.key.hasInstance = true;
							candidate.key.stableInstanceIndex = stableIndex;
							candidate.key.instanceSetEpoch = epoch;
							candidate.worldMatrix = hostWorld * stable[stableIndex];
							candidate.localBoundsMin = boundsMin;
							candidate.localBoundsMax = boundsMax;
							candidate.object = object;
							candidates.push_back(candidate);
						}
					}
					else
					{
						EditorPickCandidate candidate{};
						candidate.key = baseKey;
						candidate.worldMatrix = hostWorld;
						candidate.localBoundsMin = boundsMin;
						candidate.localBoundsMax = boundsMax;
						candidate.object = object;
						candidates.push_back(candidate);
					}
				}
			}
			for (const auto& child : object->getChildren())
			{
				self(self, child);
			}
		};

		if (!scene)
		{
			if (error != nullptr)
			{
				*error = "scene-null";
			}
			return false;
		}
		walk(walk, std::static_pointer_cast<GLframework::Object>(scene));
		if (!ok)
		{
			if (error != nullptr)
			{
				*error = walkError;
			}
			return false;
		}
		return true;
	}

	EditorPickClickOutcome pickSceneAt(
		const PickFrame& frame,
		double contentX,
		double contentY,
		const std::shared_ptr<GLframework::Scene>& scene
	)
	{
		EditorPickClickOutcome outcome{};
		if (!frame.valid)
		{
			outcome.result.status = ResolveStatus::Invalid;
			outcome.result.reason = "pick-frame-invalid";
			return outcome;
		}
		const auto start = std::chrono::steady_clock::now();
		// A click outside the scene content rectangle is Invalid (never Miss):
		// it must not be allowed to clear the current selection. Reject it
		// before walking the scene so the error is independent of scene state.
		EditorPickRay ray{};
		std::string rayError;
		if (!buildPickRay(frame, static_cast<float>(contentX), static_cast<float>(contentY), ray, &rayError))
		{
			outcome.result.status = ResolveStatus::Invalid;
			outcome.result.reason = rayError.empty() ? "pick-ray-failed" : rayError;
			return outcome;
		}
		std::vector<EditorPickCandidate> candidates;
		std::string collectError;
		if (!collectScenePickCandidates(scene, frame.documentGeneration, candidates, &collectError))
		{
			outcome.result.status = ResolveStatus::Invalid;
			outcome.result.reason = collectError.empty() ? "candidate-collection-failed" : collectError;
			return outcome;
		}
		EditorPickQuery query{};
		query.documentGeneration = frame.documentGeneration;
		outcome.result = pickNearest(frame, ray, candidates, query);
		const double elapsedMicros = std::chrono::duration<double, std::micro>(
			std::chrono::steady_clock::now() - start).count();
		outcome.result.pickMicroseconds = elapsedMicros;
		if (outcome.result.status == ResolveStatus::Hit && outcome.result.hit.has_value())
		{
			const std::string hitText = canonicalKeyText(outcome.result.hit->key);
			for (const EditorPickCandidate& candidate : candidates)
			{
				if (canonicalKeyText(candidate.key) == hitText)
				{
					outcome.object = candidate.object;
					outcome.hasInstance = candidate.key.hasInstance;
					outcome.stableInstanceIndex = candidate.key.stableInstanceIndex;
					break;
				}
			}
		}
		return outcome;
	}
}
