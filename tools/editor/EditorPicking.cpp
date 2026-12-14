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
			glm::mat4 inverseWorld{ 1.0f };
			if (isSingular(candidate.worldMatrix, inverseWorld))
			{
				++invalidCandidates;
				continue;
			}
			glm::vec3 worldCorners[8]{};
			for (int corner = 0; corner < 8; ++corner)
			{
				const glm::vec3 local(
					(corner & 1) != 0 ? candidate.localBoundsMax.x : candidate.localBoundsMin.x,
					(corner & 2) != 0 ? candidate.localBoundsMax.y : candidate.localBoundsMin.y,
					(corner & 4) != 0 ? candidate.localBoundsMax.z : candidate.localBoundsMin.z
				);
				worldCorners[corner] = glm::vec3(candidate.worldMatrix * glm::vec4(local, 1.0f));
			}
			glm::vec3 worldMin = worldCorners[0];
			glm::vec3 worldMax = worldCorners[0];
			for (int corner = 1; corner < 8; ++corner)
			{
				worldMin = glm::min(worldMin, worldCorners[corner]);
				worldMax = glm::max(worldMax, worldCorners[corner]);
			}
			if (!worldAabbInsideFrustum(viewProjection, worldMin, worldMax))
			{
				++result.frustumCulledCount;
				continue;
			}

			++result.testedCount;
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
							candidate.key = makeKey(*object);
							candidate.key.hasInstance = true;
							candidate.key.stableInstanceIndex = stableIndex;
							candidate.key.instanceSetEpoch = epoch;
							candidate.worldMatrix = object->getModelMatrix() * stable[stableIndex];
							candidate.localBoundsMin = boundsMin;
							candidate.localBoundsMax = boundsMax;
							candidate.object = object;
							candidates.push_back(candidate);
						}
					}
					else
					{
						EditorPickCandidate candidate{};
						candidate.key = makeKey(*object);
						candidate.worldMatrix = object->getModelMatrix();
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
