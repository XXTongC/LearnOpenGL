#include "EditorPicking.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <sstream>
#include <unordered_set>
#include <cstdio>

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

	// ---------------------------------------------------------------------
	// FIX-3 / ISS-E37: scene pick acceleration.
	//
	// pickSceneAt() used to rebuild the full candidate list on every click and
	// then linearly filter 1250 candidates (Debug|x64: ~9.5 ms p50). The cache
	// below keeps a compact, flat snapshot of the scene-side pick data and a
	// static BVH over the candidates' world AABBs. A snapshot is rebuilt only
	// when one of the observed revisions changes:
	//   - Object::getTransformRevision() (any transform / hierarchy change),
	//   - the scene identity or the document generation,
	//   - the per-host topology / geometry / instance revisions.
	// The public collectScenePickCandidates()/pickNearest() path stays
	// untouched and keeps its exact per-candidate semantics (the synthetic
	// picking verification drives it directly).
	// ---------------------------------------------------------------------

	struct PickCacheHost
	{
		const GLframework::Object* object{ nullptr };
		std::uint32_t type{ 0 }; // 1 mesh, 2 instanced mesh
		std::uint64_t serialId{ 0 };
		const void* geometry{ nullptr };
		std::uint64_t instanceRevision{ 0 };
		std::uint64_t instanceSetEpoch{ 0 };
		std::uint64_t visibleRevision{ 0 };
		std::size_t visibleCount{ 0 };
		std::size_t stableCount{ 0 };
	};

	struct PickCacheCandidate
	{
		glm::vec3 localMin{ 0.0f }; // widened local bounds (exact model test)
		glm::vec3 localMax{ 0.0f };
		glm::mat4 inverseWorld{ 1.0f };
		float worldMin[3]{ 0.0f, 0.0f, 0.0f };
		float worldMax[3]{ 0.0f, 0.0f, 0.0f };
		std::uint64_t serialId{ 0 };
		std::uint32_t objectIndex{ 0 };
		std::uint32_t stableInstanceIndex{ 0 };
		std::uint64_t instanceSetEpoch{ 0 };
		bool hasInstance{ false };
		bool invalid{ false };
	};

	struct PickCacheNode
	{
		float min[3]{ 0.0f, 0.0f, 0.0f };
		float max[3]{ 0.0f, 0.0f, 0.0f };
		// Leaf: [first, first + count) into order[]. Inner: count == 0 and
		// left/right are child node indices.
		std::uint32_t first{ 0 };
		std::uint32_t count{ 0 };
		std::uint32_t left{ 0 };
		std::uint32_t right{ 0 };
	};

	struct ScenePickCache
	{
		std::shared_ptr<GLframework::Scene> scene{};
		std::uint64_t documentGeneration{ 0 };
		std::uint64_t transformRevision{ 0 };
		std::vector<PickCacheHost> hosts{};
		std::vector<PickCacheCandidate> candidates{};
		std::vector<std::shared_ptr<GLframework::Object>> objects{}; // unique mesh hosts (strong refs)
		std::vector<std::uint32_t> order{}; // valid candidate indices, permuted by the BVH build
		std::vector<PickCacheNode> nodes{};
		std::vector<glm::vec3> centroids{}; // parallel to candidates (build only)
		std::uint32_t root{ 0 };
		bool hasRoot{ false };
		std::uint32_t singularCount{ 0 };
	};

	ScenePickCache& scenePickCache()
	{
		// The editor (GUI and headless verification) drives picking from one
		// thread; the cache is a single-slot snapshot like the rest of the
		// editor-side transient state.
		static ScenePickCache cache;
		return cache;
	}

	bool pickCacheTopologyMatches(
		const ScenePickCache& cache,
		std::size_t& cursor,
		const std::shared_ptr<GLframework::Object>& object
	)
	{
		if (!object)
		{
			return true;
		}
		const GLframework::ObjectType type = object->getType();
		const bool isMesh = type == GLframework::ObjectType::Mesh
			|| type == GLframework::ObjectType::InstancedMesh;
		if (isMesh)
		{
			if (cursor >= cache.hosts.size())
			{
				return false;
			}
			const PickCacheHost& expected = cache.hosts[cursor];
			++cursor;
			const std::uint32_t kind = type == GLframework::ObjectType::InstancedMesh ? 2u : 1u;
			if (expected.object != object.get() || expected.type != kind
				|| expected.serialId != object->getSerialId())
			{
				return false;
			}
			auto mesh = std::static_pointer_cast<GLframework::Mesh>(object);
			if (expected.geometry != mesh->getGeometry().get())
			{
				return false;
			}
			if (kind == 2u)
			{
				auto instanced = std::static_pointer_cast<GLframework::InstancedMesh>(object);
				if (expected.instanceRevision != instanced->getInstanceRevision()
					|| expected.instanceSetEpoch != instanced->getInstanceSetEpoch()
					|| expected.visibleRevision != instanced->getVisibleRevision()
					|| expected.visibleCount != instanced->getVisibleInstanceIndices().size()
					|| expected.stableCount != instanced->getCpuInstanceMatrices().size())
				{
					return false;
				}
			}
		}
		for (const auto& child : object->getChildren())
		{
			if (!pickCacheTopologyMatches(cache, cursor, child))
			{
				return false;
			}
		}
		return true;
	}

	bool pickCacheMatches(
		const ScenePickCache& cache,
		const std::shared_ptr<GLframework::Scene>& scene,
		std::uint64_t documentGeneration
	)
	{
		if (!scene || cache.scene.get() != scene.get() || cache.documentGeneration != documentGeneration)
		{
			return false;
		}
		if (cache.transformRevision != GLframework::Object::getTransformRevision())
		{
			return false;
		}
		std::size_t cursor = 0;
		if (!pickCacheTopologyMatches(cache, cursor, std::static_pointer_cast<GLframework::Object>(scene)))
		{
			return false;
		}
		return cursor == cache.hosts.size();
	}

	void pickCacheBuildNode(ScenePickCache& cache, std::uint32_t begin, std::uint32_t end, std::uint32_t nodeIndex)
	{
		const std::uint32_t count = end - begin;
		if (count <= 4)
		{
			cache.nodes[nodeIndex].first = begin;
			cache.nodes[nodeIndex].count = count;
			return;
		}
		float centroidMin[3] = { std::numeric_limits<float>::infinity(), std::numeric_limits<float>::infinity(), std::numeric_limits<float>::infinity() };
		float centroidMax[3] = { -std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity() };
		for (std::uint32_t index = begin; index < end; ++index)
		{
			const glm::vec3& centroid = cache.centroids[cache.order[index]];
			for (int axis = 0; axis < 3; ++axis)
			{
				if (centroid[axis] < centroidMin[axis]) centroidMin[axis] = centroid[axis];
				if (centroid[axis] > centroidMax[axis]) centroidMax[axis] = centroid[axis];
			}
		}
		int splitAxis = 0;
		float bestExtent = -1.0f;
		for (int axis = 0; axis < 3; ++axis)
		{
			const float extent = centroidMax[axis] - centroidMin[axis];
			if (extent > bestExtent)
			{
				bestExtent = extent;
				splitAxis = axis;
			}
		}
		if (!(bestExtent > 1e-6f))
		{
			cache.nodes[nodeIndex].first = begin;
			cache.nodes[nodeIndex].count = count;
			return;
		}
		const std::uint32_t mid = begin + count / 2;
		std::nth_element(
			cache.order.begin() + begin,
			cache.order.begin() + mid,
			cache.order.begin() + end,
			[&cache, splitAxis](std::uint32_t left, std::uint32_t right)
			{
				return cache.centroids[left][splitAxis] < cache.centroids[right][splitAxis];
			});
		const std::uint32_t leftIndex = static_cast<std::uint32_t>(cache.nodes.size());
		cache.nodes.push_back(PickCacheNode{});
		const std::uint32_t rightIndex = static_cast<std::uint32_t>(cache.nodes.size());
		cache.nodes.push_back(PickCacheNode{});
		cache.nodes[nodeIndex].count = 0;
		cache.nodes[nodeIndex].left = leftIndex;
		cache.nodes[nodeIndex].right = rightIndex;
		pickCacheBuildNode(cache, begin, mid, leftIndex);
		pickCacheBuildNode(cache, mid, end, rightIndex);
	}

	void pickCacheComputeBounds(ScenePickCache& cache, std::uint32_t nodeIndex)
	{
		float minX = std::numeric_limits<float>::infinity();
		float minY = std::numeric_limits<float>::infinity();
		float minZ = std::numeric_limits<float>::infinity();
		float maxX = -std::numeric_limits<float>::infinity();
		float maxY = -std::numeric_limits<float>::infinity();
		float maxZ = -std::numeric_limits<float>::infinity();
		const PickCacheNode& node = cache.nodes[nodeIndex];
		if (node.count > 0)
		{
			for (std::uint32_t index = 0; index < node.count; ++index)
			{
				const PickCacheCandidate& candidate = cache.candidates[cache.order[node.first + index]];
				minX = std::min(minX, candidate.worldMin[0]);
				minY = std::min(minY, candidate.worldMin[1]);
				minZ = std::min(minZ, candidate.worldMin[2]);
				maxX = std::max(maxX, candidate.worldMax[0]);
				maxY = std::max(maxY, candidate.worldMax[1]);
				maxZ = std::max(maxZ, candidate.worldMax[2]);
			}
		}
		else
		{
			pickCacheComputeBounds(cache, node.left);
			pickCacheComputeBounds(cache, node.right);
			const PickCacheNode& left = cache.nodes[node.left];
			const PickCacheNode& right = cache.nodes[node.right];
			minX = std::min(left.min[0], right.min[0]);
			minY = std::min(left.min[1], right.min[1]);
			minZ = std::min(left.min[2], right.min[2]);
			maxX = std::max(left.max[0], right.max[0]);
			maxY = std::max(left.max[1], right.max[1]);
			maxZ = std::max(left.max[2], right.max[2]);
		}
		// Conservative node bounds: inflate by a tiny relative epsilon so the
		// slab prefilters can never prune a leaf due to rounding.
		PickCacheNode& target = cache.nodes[nodeIndex];
		const float mins[3] = { minX, minY, minZ };
		const float maxs[3] = { maxX, maxY, maxZ };
		for (int axis = 0; axis < 3; ++axis)
		{
			const float epsilon = 1e-4f * (1.0f + std::max(std::fabs(mins[axis]), std::fabs(maxs[axis])));
			target.min[axis] = mins[axis] - epsilon;
			target.max[axis] = maxs[axis] + epsilon;
		}
	}

	// Column-major 4x4 product used to compose instanced candidates without
	// going through glm's debug-build expression templates (the cache build is
	// dominated by this multiply in Debug).
	void pickCacheMultiplyMat4(const float* left, const float* right, float* out)
	{
		for (int column = 0; column < 4; ++column)
		{
			for (int row = 0; row < 4; ++row)
			{
				out[column * 4 + row] =
					left[0 * 4 + row] * right[column * 4 + 0]
					+ left[1 * 4 + row] * right[column * 4 + 1]
					+ left[2 * 4 + row] * right[column * 4 + 2]
					+ left[3 * 4 + row] * right[column * 4 + 3];
			}
		}
	}

	bool buildPickCache(
		ScenePickCache& cache,
		const std::shared_ptr<GLframework::Scene>& scene,
		std::uint64_t documentGeneration,
		std::string& error
	)
	{
		// Invalidate first so a failed rebuild can never leave a stale-but-valid
		// claim behind.
		cache.scene.reset();
		cache.documentGeneration = 0;
		cache.transformRevision = 0;
		cache.hosts.clear();
		cache.candidates.clear();
		cache.objects.clear();
		cache.order.clear();
		cache.nodes.clear();
		cache.centroids.clear();
		cache.root = 0;
		cache.hasRoot = false;
		cache.singularCount = 0;
		if (!scene)
		{
			error = "scene-null";
			return false;
		}

		bool ok = true;
		const auto objectIndexFor = [&cache](const std::shared_ptr<GLframework::Object>& host) -> std::uint32_t
		{
			for (std::size_t index = 0; index < cache.objects.size(); ++index)
			{
				if (cache.objects[index] == host)
				{
					return static_cast<std::uint32_t>(index);
				}
			}
			cache.objects.push_back(host);
			return static_cast<std::uint32_t>(cache.objects.size() - 1);
		};

		const auto walk = [&](const auto& self, const std::shared_ptr<GLframework::Object>& object) -> void
		{
			if (!object)
			{
				return;
			}
			const GLframework::ObjectType type = object->getType();
			const bool isMesh = type == GLframework::ObjectType::Mesh
				|| type == GLframework::ObjectType::InstancedMesh;
			if (isMesh)
			{
				auto mesh = std::static_pointer_cast<GLframework::Mesh>(object);
				if (!mesh->getGeometry())
				{
					ok = false;
					error = "mesh-without-geometry";
				}
				else
				{
					const bool instancedType = type == GLframework::ObjectType::InstancedMesh;
					PickCacheHost host{};
					host.object = object.get();
					host.type = instancedType ? 2u : 1u;
					host.serialId = object->getSerialId();
					host.geometry = mesh->getGeometry().get();
					if (instancedType)
					{
						auto instanced = std::static_pointer_cast<GLframework::InstancedMesh>(object);
						host.instanceRevision = instanced->getInstanceRevision();
						host.instanceSetEpoch = instanced->getInstanceSetEpoch();
						host.visibleRevision = instanced->getVisibleRevision();
						host.visibleCount = instanced->getVisibleInstanceIndices().size();
						host.stableCount = instanced->getCpuInstanceMatrices().size();
					}
					cache.hosts.push_back(host);

					const glm::vec3 boundsMin = mesh->getGeometry()->getBoundsMin();
					const glm::vec3 boundsMax = mesh->getGeometry()->getBoundsMax();
					const std::uint64_t serialId = object->getSerialId();
					const std::uint32_t objectIndex = objectIndexFor(object);
					const glm::mat4 hostWorld = object->getModelMatrix();

					const auto appendCandidate = [&](const float* matrix, bool hasInstance, std::uint32_t stableIndex, std::uint64_t epoch)
					{
						PickCacheCandidate candidate{};
						candidate.serialId = serialId;
						candidate.objectIndex = objectIndex;
						candidate.hasInstance = hasInstance;
						candidate.stableInstanceIndex = stableIndex;
						candidate.instanceSetEpoch = epoch;
						// The exact model test widens degenerate axes exactly like
						// intersectPickSegmentModelAabb() does.
						glm::vec3 localMin = glm::min(boundsMin, boundsMax);
						glm::vec3 localMax = glm::max(boundsMin, boundsMax);
						for (int axis = 0; axis < 3; ++axis)
						{
							if (std::fabs(localMax[axis] - localMin[axis]) <= 1e-9f)
							{
								localMin[axis] -= 1e-6f;
								localMax[axis] += 1e-6f;
							}
						}
						candidate.localMin = localMin;
						candidate.localMax = localMax;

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
							candidate.invalid = true;
							++cache.singularCount;
							cache.centroids.push_back(glm::vec3(0.0f));
							cache.candidates.push_back(candidate);
							return;
						}
						const glm::mat4 inverseWorld = glm::inverse(glm::make_mat4(matrix));
						if (!isFiniteMatrix(inverseWorld))
						{
							candidate.invalid = true;
							++cache.singularCount;
							cache.centroids.push_back(glm::vec3(0.0f));
							cache.candidates.push_back(candidate);
							return;
						}
						candidate.inverseWorld = inverseWorld;
						// Tight world AABB of the transformed local box (same
						// arithmetic as pickNearest's hot loop).
						const float centerX = (boundsMin.x + boundsMax.x) * 0.5f;
						const float centerY = (boundsMin.y + boundsMax.y) * 0.5f;
						const float centerZ = (boundsMin.z + boundsMax.z) * 0.5f;
						const float extentX = std::fabs(boundsMax.x - boundsMin.x) * 0.5f;
						const float extentY = std::fabs(boundsMax.y - boundsMin.y) * 0.5f;
						const float extentZ = std::fabs(boundsMax.z - boundsMin.z) * 0.5f;
						const float worldCenterX = matrix[0] * centerX + matrix[4] * centerY + matrix[8] * centerZ + matrix[12];
						const float worldCenterY = matrix[1] * centerX + matrix[5] * centerY + matrix[9] * centerZ + matrix[13];
						const float worldCenterZ = matrix[2] * centerX + matrix[6] * centerY + matrix[10] * centerZ + matrix[14];
						const float worldExtentX = std::fabs(matrix[0]) * extentX + std::fabs(matrix[4]) * extentY + std::fabs(matrix[8]) * extentZ;
						const float worldExtentY = std::fabs(matrix[1]) * extentX + std::fabs(matrix[5]) * extentY + std::fabs(matrix[9]) * extentZ;
						const float worldExtentZ = std::fabs(matrix[2]) * extentX + std::fabs(matrix[6]) * extentY + std::fabs(matrix[10]) * extentZ;
						candidate.worldMin[0] = worldCenterX - worldExtentX;
						candidate.worldMin[1] = worldCenterY - worldExtentY;
						candidate.worldMin[2] = worldCenterZ - worldExtentZ;
						candidate.worldMax[0] = worldCenterX + worldExtentX;
						candidate.worldMax[1] = worldCenterY + worldExtentY;
						candidate.worldMax[2] = worldCenterZ + worldExtentZ;
						cache.centroids.push_back(glm::vec3(worldCenterX, worldCenterY, worldCenterZ));
						cache.candidates.push_back(candidate);
					};

					if (instancedType)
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
								error = "instance-index-out-of-range";
								continue;
							}
							float instanceWorld[16] = {};
							pickCacheMultiplyMat4(&hostWorld[0][0], &stable[stableIndex][0][0], instanceWorld);
							appendCandidate(instanceWorld, true, stableIndex, epoch);
						}
					}
					else
					{
						appendCandidate(&hostWorld[0][0], false, 0, 0);
					}
				}
			}
			for (const auto& child : object->getChildren())
			{
				self(self, child);
			}
		};
		walk(walk, std::static_pointer_cast<GLframework::Object>(scene));
		if (!ok)
		{
			return false;
		}

		for (std::uint32_t index = 0; index < static_cast<std::uint32_t>(cache.candidates.size()); ++index)
		{
			if (!cache.candidates[index].invalid)
			{
				cache.order.push_back(index);
			}
		}
		if (!cache.order.empty())
		{
			cache.nodes.reserve(cache.order.size());
			cache.nodes.push_back(PickCacheNode{});
			cache.root = 0;
			pickCacheBuildNode(cache, 0, static_cast<std::uint32_t>(cache.order.size()), 0);
			pickCacheComputeBounds(cache, 0);
			cache.hasRoot = true;
		}
		cache.scene = scene;
		cache.documentGeneration = documentGeneration;
		cache.transformRevision = GLframework::Object::getTransformRevision();
		return true;
	}

	std::size_t prewarmScenePickBounds(const std::shared_ptr<GLframework::Scene>& scene)
	{
		std::size_t visited = 0;
		if (!scene)
		{
			return visited;
		}
		const auto walk = [&](const auto& self, const std::shared_ptr<GLframework::Object>& object) -> void
		{
			if (!object)
			{
				return;
			}
			const GLframework::ObjectType type = object->getType();
			if (type == GLframework::ObjectType::Mesh || type == GLframework::ObjectType::InstancedMesh)
			{
				auto mesh = std::static_pointer_cast<GLframework::Mesh>(object);
				if (mesh->getGeometry())
				{
					mesh->getGeometry()->prepareBounds();
					++visited;
				}
			}
			for (const auto& child : object->getChildren())
			{
				self(self, child);
			}
		};
		walk(walk, std::static_pointer_cast<GLframework::Object>(scene));
		return visited;
	}

	// Shared segment/AABB slab test. Returns the entry parameter in [0,1].
	bool pickSlab(
		const float minimum[3],
		const float maximum[3],
		const EditorPickRay& ray,
		float& tEnter
	)
	{
		float tMin = 0.0f;
		float tMax = 1.0f;
		const float origins[3] = { ray.origin.x, ray.origin.y, ray.origin.z };
		const float deltas[3] = { ray.delta.x, ray.delta.y, ray.delta.z };
		for (int axis = 0; axis < 3; ++axis)
		{
			const float origin = origins[axis];
			const float direction = deltas[axis];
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
				const float swap = axisMin;
				axisMin = axisMax;
				axisMax = swap;
			}
			if (axisMin > tMin)
			{
				tMin = axisMin;
			}
			if (axisMax < tMax)
			{
				tMax = axisMax;
			}
			if (tMin > tMax)
			{
				return false;
			}
		}
		if (tMax < 0.0f || tMin > 1.0f)
		{
			return false;
		}
		tEnter = tMin;
		return true;
	}

	// Exact local-space test with the cached inverse (mirrors the body of
	// intersectPickSegmentModelAabb after its singular-matrix check).
	bool intersectCachedModelAabb(
		const PickCacheCandidate& candidate,
		const EditorPickRay& ray,
		float& tOut,
		bool& rayNotFinite
	)
	{
		rayNotFinite = false;
		const glm::mat4& inverse = candidate.inverseWorld;
		const float ox = inverse[0][0] * ray.origin.x + inverse[1][0] * ray.origin.y + inverse[2][0] * ray.origin.z + inverse[3][0];
		const float oy = inverse[0][1] * ray.origin.x + inverse[1][1] * ray.origin.y + inverse[2][1] * ray.origin.z + inverse[3][1];
		const float oz = inverse[0][2] * ray.origin.x + inverse[1][2] * ray.origin.y + inverse[2][2] * ray.origin.z + inverse[3][2];
		const float dx = inverse[0][0] * ray.delta.x + inverse[1][0] * ray.delta.y + inverse[2][0] * ray.delta.z;
		const float dy = inverse[0][1] * ray.delta.x + inverse[1][1] * ray.delta.y + inverse[2][1] * ray.delta.z;
		const float dz = inverse[0][2] * ray.delta.x + inverse[1][2] * ray.delta.y + inverse[2][2] * ray.delta.z;
		if (!std::isfinite(dx) || !std::isfinite(dy) || !std::isfinite(dz))
		{
			rayNotFinite = true;
			return false;
		}
		float tMin = 0.0f;
		float tMax = 1.0f;
		const float origins[3] = { ox, oy, oz };
		const float deltas[3] = { dx, dy, dz };
		const float minimums[3] = { candidate.localMin.x, candidate.localMin.y, candidate.localMin.z };
		const float maximums[3] = { candidate.localMax.x, candidate.localMax.y, candidate.localMax.z };
		for (int axis = 0; axis < 3; ++axis)
		{
			const float origin = origins[axis];
			const float direction = deltas[axis];
			if (std::fabs(direction) < kSlabEpsilon)
			{
				if (origin < minimums[axis] || origin > maximums[axis])
				{
					return false;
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
			if (axisMin > tMin)
			{
				tMin = axisMin;
			}
			if (axisMax < tMax)
			{
				tMax = axisMax;
			}
			if (tMin > tMax)
			{
				return false;
			}
		}
		if (tMax < 0.0f || tMin > 1.0f)
		{
			return false;
		}
		tOut = tMin;
		return true;
	}

	// Canonical key order for scene-pick candidates: every candidate shares the
	// same domain/kind/generation/nameSpace/docId/persistentId constants, so the
	// ordering reduces to serialId, hasInstance, epoch, stable index (this is
	// exactly canonicalLess() restricted to keys produced by
	// collectScenePickCandidates()).
	bool pickCacheKeyLess(const PickCacheCandidate& left, const PickCacheCandidate& right)
	{
		if (left.serialId != right.serialId)
		{
			return left.serialId < right.serialId;
		}
		if (left.hasInstance != right.hasInstance)
		{
			return !left.hasInstance;
		}
		if (left.instanceSetEpoch != right.instanceSetEpoch)
		{
			return left.instanceSetEpoch < right.instanceSetEpoch;
		}
		return left.stableInstanceIndex < right.stableInstanceIndex;
	}

	SelectionKey makeCachedSelectionKey(const PickCacheCandidate& candidate, std::uint64_t documentGeneration)
	{
		SelectionKey key{};
		key.domain = SelectionDomain::Scene;
		key.kind = SelectionTargetKind::Object;
		key.documentGeneration = documentGeneration;
		key.nameSpace = "primary";
		key.docId = 0;
		key.persistentId = "";
		key.serialId = candidate.serialId;
		key.hasInstance = candidate.hasInstance;
		key.stableInstanceIndex = candidate.stableInstanceIndex;
		key.instanceSetEpoch = candidate.instanceSetEpoch;
		return key;
	}

	struct PickCacheHit
	{
		float t{ 0.0f };
		std::uint32_t index{ 0 };
	};

	EditorPickResult pickNearestCached(
		const ScenePickCache& cache,
		const EditorPickRay& ray,
		std::uint64_t documentGeneration,
		std::uint32_t& hitCandidateIndex
	)
	{
		EditorPickResult result{};
		result.candidateCount = static_cast<std::uint32_t>(cache.candidates.size());
		hitCandidateIndex = 0xFFFFFFFFu;
		std::vector<PickCacheHit> hits;
		hits.reserve(8);
		std::uint32_t tested = 0;
		std::uint32_t invalidLocal = 0;
		if (cache.hasRoot)
		{
			struct StackEntry
			{
				std::uint32_t node;
				float tEnter;
			};
			StackEntry stack[64];
			int stackSize = 0;
			float rootEnter = 0.0f;
			if (pickSlab(cache.nodes[cache.root].min, cache.nodes[cache.root].max, ray, rootEnter))
			{
				stack[stackSize].node = cache.root;
				stack[stackSize].tEnter = rootEnter;
				++stackSize;
			}
			bool anyHit = false;
			float minT = std::numeric_limits<float>::infinity();
			while (stackSize > 0)
			{
				const StackEntry entry = stack[--stackSize];
				// Anything entering beyond the tie band of the best t seen so
				// far can neither be closer nor win a canonical tie-break.
				if (anyHit && entry.tEnter > minT + kTieRelativeTolerance * std::max(1.0f, minT))
				{
					continue;
				}
				const PickCacheNode& node = cache.nodes[entry.node];
				if (node.count == 0)
				{
					const PickCacheNode& left = cache.nodes[node.left];
					const PickCacheNode& right = cache.nodes[node.right];
					float leftEnter = 0.0f;
					float rightEnter = 0.0f;
					const bool hitLeft = pickSlab(left.min, left.max, ray, leftEnter);
					const bool hitRight = pickSlab(right.min, right.max, ray, rightEnter);
					const float limit = anyHit
						? minT + kTieRelativeTolerance * std::max(1.0f, minT)
						: std::numeric_limits<float>::infinity();
					const bool useLeft = hitLeft && leftEnter <= limit;
					const bool useRight = hitRight && rightEnter <= limit;
					// Nearer subtree is pushed last so it is visited first.
					if (useLeft && useRight)
					{
						if (leftEnter <= rightEnter)
						{
							stack[stackSize].node = node.right;
							stack[stackSize].tEnter = rightEnter;
							++stackSize;
							stack[stackSize].node = node.left;
							stack[stackSize].tEnter = leftEnter;
							++stackSize;
						}
						else
						{
							stack[stackSize].node = node.left;
							stack[stackSize].tEnter = leftEnter;
							++stackSize;
							stack[stackSize].node = node.right;
							stack[stackSize].tEnter = rightEnter;
							++stackSize;
						}
					}
					else if (useLeft)
					{
						stack[stackSize].node = node.left;
						stack[stackSize].tEnter = leftEnter;
						++stackSize;
					}
					else if (useRight)
					{
						stack[stackSize].node = node.right;
						stack[stackSize].tEnter = rightEnter;
						++stackSize;
					}
				}
				else
				{
					for (std::uint32_t index = 0; index < node.count; ++index)
					{
						const std::uint32_t candidateIndex = cache.order[node.first + index];
						const PickCacheCandidate& candidate = cache.candidates[candidateIndex];
						if (candidate.invalid)
						{
							continue;
						}
						float worldEnter = 0.0f;
						if (!pickSlab(candidate.worldMin, candidate.worldMax, ray, worldEnter))
						{
							continue;
						}
						++tested;
						float t = 0.0f;
						bool rayNotFinite = false;
						if (!intersectCachedModelAabb(candidate, ray, t, rayNotFinite))
						{
							if (rayNotFinite)
							{
								++invalidLocal;
							}
							continue;
						}
						hits.push_back(PickCacheHit{ t, candidateIndex });
						anyHit = true;
						if (t < minT)
						{
							minT = t;
						}
					}
				}
			}
		}
		result.testedCount = tested;
		// The accelerated path does not perform per-candidate frustum culling;
		// the BVH ray pruning replaces it. Frustum culling statistics remain
		// available through pickNearest().
		result.frustumCulledCount = 0;
		if (hits.empty())
		{
			if (cache.singularCount > 0 || invalidLocal > 0)
			{
				result.status = ResolveStatus::Invalid;
				result.reason = "no-valid-candidates";
			}
			else
			{
				result.status = ResolveStatus::Miss;
				result.reason = "no-hit";
			}
			return result;
		}
		// Deterministic reduction: order hits by (t, canonical key), then run
		// the same closer/tied rule as pickNearest().
		std::sort(hits.begin(), hits.end(), [&cache](const PickCacheHit& left, const PickCacheHit& right)
		{
			if (left.t != right.t)
			{
				return left.t < right.t;
			}
			return pickCacheKeyLess(cache.candidates[left.index], cache.candidates[right.index]);
		});
		std::uint32_t bestIndex = hits[0].index;
		float bestT = hits[0].t;
		for (std::size_t index = 1; index < hits.size(); ++index)
		{
			const float t = hits[index].t;
			const PickCacheCandidate& candidate = cache.candidates[hits[index].index];
			const PickCacheCandidate& best = cache.candidates[bestIndex];
			const bool closer = t < bestT;
			const float tolerance = kTieRelativeTolerance * std::max(1.0f, std::fmin(bestT, t));
			const bool tied = std::fabs(t - bestT) <= tolerance;
			if (closer && !tied)
			{
				bestT = t;
				bestIndex = hits[index].index;
			}
			else if (tied && pickCacheKeyLess(candidate, best))
			{
				bestT = t;
				bestIndex = hits[index].index;
			}
		}
		hitCandidateIndex = bestIndex;
		result.status = ResolveStatus::Hit;
		result.hit = EditorPickHit{ makeCachedSelectionKey(cache.candidates[bestIndex], documentGeneration), bestT };
		result.reason.clear();
		return result;
	}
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

	EditorBoxPickResult pickBox(const PickFrame& frame, const EditorRect& rect,
		const std::vector<EditorPickCandidate>& candidates)
	{
		const auto& viewport = frame.contentRect;
		if (!frame.valid || frame.contentWidth <= 0 || frame.contentHeight <= 0
			|| !(rect.width > 0 && rect.height > 0)
			|| !viewport.contains(rect.x, rect.y)
			|| !viewport.contains(rect.x + rect.width, rect.y + rect.height))
			return {};

		// Remap the rectangle to [-1,1]^2 in clip space. The original z and
		// w survive, so near/far clipping also works for perspective views.
		glm::mat4 crop(1.0f);
		crop[0][0] = static_cast<float>(viewport.width / rect.width);
		crop[1][1] = static_cast<float>(viewport.height / rect.height);
		crop[3][0] = static_cast<float>((viewport.width - 2 * (rect.x - viewport.x)) / rect.width - 1);
		crop[3][1] = static_cast<float>(1 - (viewport.height - 2 * (rect.y - viewport.y)) / rect.height);
		const glm::mat4 view = glm::transpose(glm::make_mat4(frame.viewMatrix.data()));
		const glm::mat4 projection = glm::transpose(glm::make_mat4(frame.projectionMatrix.data()));
		const glm::mat4 clip = crop * projection * view;
		glm::mat4 inverse{};
		if (!isFiniteMatrix(clip) || isSingular(clip, inverse)) return {};

		EditorBoxPickResult result{};
		result.generation = frame.documentGeneration;
		std::unordered_set<GLframework::Object*> seen;
		for (const auto& candidate : candidates)
		{
			if (candidate.key.documentGeneration != frame.documentGeneration)
				return { ResolveStatus::Stale };
			if (!candidate.object || isSingular(candidate.worldMatrix, inverse)) return {};
			for (int axis = 0; axis < 3; ++axis)
			{
				const float low = candidate.localBoundsMin[axis], high = candidate.localBoundsMax[axis];
				if (!std::isfinite(low) || !std::isfinite(high) || low > high) return {};
			}
			const glm::mat4 localClip = clip * candidate.worldMatrix;
			if (!isFiniteMatrix(localClip)) return {};
			if (worldAabbInsideFrustum(localClip, candidate.localBoundsMin, candidate.localBoundsMax)
				&& seen.insert(candidate.object.get()).second)
				result.objects.push_back(candidate.object);
		}
		result.status = result.objects.empty() ? ResolveStatus::Miss : ResolveStatus::Hit;
		return result;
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
		// before touching the scene cache so the error is independent of scene
		// state.
		EditorPickRay ray{};
		std::string rayError;
		if (!buildPickRay(frame, static_cast<float>(contentX), static_cast<float>(contentY), ray, &rayError))
		{
			outcome.result.status = ResolveStatus::Invalid;
			outcome.result.reason = rayError.empty() ? "pick-ray-failed" : rayError;
			return outcome;
		}
		ScenePickCache& cache = scenePickCache();
		if (!pickCacheMatches(cache, scene, frame.documentGeneration))
		{
			std::string buildError;
			if (!buildPickCache(cache, scene, frame.documentGeneration, buildError))
			{
				outcome.result.status = ResolveStatus::Invalid;
				outcome.result.reason = buildError.empty() ? "candidate-collection-failed" : buildError;
				outcome.result.pickMicroseconds = std::chrono::duration<double, std::micro>(
					std::chrono::steady_clock::now() - start).count();
				return outcome;
			}
		}
		std::uint32_t hitCandidateIndex = 0xFFFFFFFFu;
		outcome.result = pickNearestCached(cache, ray, frame.documentGeneration, hitCandidateIndex);
		const double elapsedMicros = std::chrono::duration<double, std::micro>(
			std::chrono::steady_clock::now() - start).count();
		outcome.result.pickMicroseconds = elapsedMicros;
		if (outcome.result.status == ResolveStatus::Hit && outcome.result.hit.has_value()
			&& hitCandidateIndex < cache.candidates.size())
		{
			const PickCacheCandidate& candidate = cache.candidates[hitCandidateIndex];
			outcome.object = cache.objects[candidate.objectIndex];
			outcome.hasInstance = candidate.hasInstance;
			outcome.stableInstanceIndex = candidate.stableInstanceIndex;
		}
		return outcome;
	}

	// ---- M9 frozen picking (T18) -----------------------------------------
	// The functions below evaluate the same ray/frustum/slab/nearest rules as
	// pickNearest()/pickBox(), but only read the value-only candidates frozen
	// for the displayed frame. They never touch live objects or the pick cache.

	namespace
	{
		bool frozenBoundsValid(const FrozenPickCandidate& candidate)
		{
			for (int axis = 0; axis < 3; ++axis)
			{
				const float low = candidate.localBoundsMin[axis];
				const float high = candidate.localBoundsMax[axis];
				if (!std::isfinite(low) || !std::isfinite(high) || low > high)
				{
					return false;
				}
			}
			return true;
		}

		bool frozenMatrixUsable(const glm::mat4& worldMatrix)
		{
			// Same threshold as isSingular(): a finite 4x4 whose inverse exists.
			glm::mat4 inverse{ 1.0f };
			return isFiniteMatrix(worldMatrix) && !isSingular(worldMatrix, inverse);
		}

		// Host identity: the key without its instance extension. Two candidates
		// of the same host (host-level + instances, or several instances) share
		// this identity and collapse to one box-pick entry.
		SelectionKey hostIdentityOf(const SelectionKey& key)
		{
			SelectionKey host = key;
			host.hasInstance = false;
			host.stableInstanceIndex = 0;
			host.instanceSetEpoch = 0;
			host.label.clear();
			return host;
		}

		bool sameHostIdentity(const SelectionKey& left, const SelectionKey& right)
		{
			return sameSelectionIdentity(hostIdentityOf(left), hostIdentityOf(right));
		}

		// Identity comparison that ignores the document generation (everything
		// else, including the instance extension and the persistent id).
		bool sameIdentityIgnoringGeneration(const SelectionKey& left, const SelectionKey& right)
		{
			SelectionKey a = left;
			SelectionKey b = right;
			a.documentGeneration = 0;
			b.documentGeneration = 0;
			return sameSelectionIdentity(a, b);
		}

		// Weaker identity used only to tell "missing" from "degraded": a live
		// key that still carries the pinned key's persistent id, or its
		// namespace serial, but not its full identity (a renamed namespace, a
		// dropped/added persistent id, a re-minted instance set epoch, ...).
		bool frozenIdentityDegraded(const SelectionKey& pinned, const SelectionKey& live)
		{
			if (live.documentGeneration != pinned.documentGeneration)
			{
				return false;
			}
			if (live.domain != pinned.domain || live.kind != pinned.kind)
			{
				return false;
			}
			if (!pinned.persistentId.empty() && pinned.persistentId == live.persistentId)
			{
				return true;
			}
			if (pinned.serialId != 0 && pinned.serialId == live.serialId)
			{
				return true;
			}
			return false;
		}
	}

	bool collectFrozenPickCandidates(
		const std::shared_ptr<GLframework::Scene>& scene,
		std::uint64_t documentGeneration,
		std::vector<FrozenPickCandidate>& candidates,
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

		// hostOrder: 0-based position of the pickable host (Mesh / InstancedMesh)
		// in DFS pre-order. It is stable for a given scene topology and gives
		// box de-duplication and ordering a pointer-free anchor.
		std::uint64_t hostOrder = 0;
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
					const SelectionKey baseKey = makeKey(*object);
					const glm::mat4 hostWorld = object->getModelMatrix();
					const std::uint64_t order = hostOrder++;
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
							FrozenPickCandidate candidate{};
							candidate.key = baseKey;
							candidate.key.hasInstance = true;
							candidate.key.stableInstanceIndex = stableIndex;
							candidate.key.instanceSetEpoch = epoch;
							candidate.hostOrder = order;
							candidate.stableInstanceIndex = stableIndex;
							candidate.hasInstance = true;
							candidate.worldMatrix = hostWorld * stable[stableIndex];
							candidate.localBoundsMin = boundsMin;
							candidate.localBoundsMax = boundsMax;
							candidates.push_back(candidate);
						}
					}
					else
					{
						FrozenPickCandidate candidate{};
						candidate.key = baseKey;
						candidate.hostOrder = order;
						candidate.stableInstanceIndex = 0;
						candidate.hasInstance = false;
						candidate.worldMatrix = hostWorld;
						candidate.localBoundsMin = boundsMin;
						candidate.localBoundsMax = boundsMax;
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

	EditorPickResult pickNearestFrozen(
		const PickFrame& frame,
		const EditorPickRay& ray,
		const std::vector<FrozenPickCandidate>& candidates,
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
		if (query.documentGeneration != frame.documentGeneration)
		{
			result.status = ResolveStatus::Stale;
			result.reason = "generation-mismatch";
			return finish();
		}
		// Whole-batch generation check: every frozen candidate must belong to
		// the frame the query is anchored to. A single foreign key makes the
		// whole query Stale instead of being silently skipped.
		for (const FrozenPickCandidate& candidate : candidates)
		{
			if (candidate.key.documentGeneration != frame.documentGeneration)
			{
				result.status = ResolveStatus::Stale;
				result.reason = "candidate-generation-mismatch";
				return finish();
			}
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

		// Same per-query frustum plane setup as pickNearest().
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
		const FrozenPickCandidate* best = nullptr;
		std::uint32_t invalidCandidates = 0;

		for (const FrozenPickCandidate& candidate : candidates)
		{
			++result.candidateCount;
			// Singular / non-finite matrix or malformed bounds: Invalid, never
			// a silent Miss (and never a silent skip).
			if (!frozenMatrixUsable(candidate.worldMatrix) || !frozenBoundsValid(candidate))
			{
				++invalidCandidates;
				continue;
			}
			const float* matrix = &candidate.worldMatrix[0][0];
			// Tight world AABB of the transformed local box (same math as live).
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
			// Conservative world-space segment / AABB slab pre-test.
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
				// Deterministic tie-break, same as pickNearest(): canonical key order.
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

	EditorFrozenBoxPickResult pickBoxFrozen(
		const PickFrame& frame,
		const EditorRect& rect,
		const std::vector<FrozenPickCandidate>& candidates
	)
	{
		EditorFrozenBoxPickResult result{};
		result.generation = frame.documentGeneration;

		const auto& viewport = frame.contentRect;
		if (!frame.valid || frame.contentWidth <= 0 || frame.contentHeight <= 0
			|| !(rect.width > 0 && rect.height > 0)
			|| !viewport.contains(rect.x, rect.y)
			|| !viewport.contains(rect.x + rect.width, rect.y + rect.height))
		{
			return result; // Invalid (default status)
		}

		// Same crop * projection * view clip-space frustum as pickBox().
		glm::mat4 crop(1.0f);
		crop[0][0] = static_cast<float>(viewport.width / rect.width);
		crop[1][1] = static_cast<float>(viewport.height / rect.height);
		crop[3][0] = static_cast<float>((viewport.width - 2 * (rect.x - viewport.x)) / rect.width - 1);
		crop[3][1] = static_cast<float>(1 - (viewport.height - 2 * (rect.y - viewport.y)) / rect.height);
		const glm::mat4 view = glm::transpose(glm::make_mat4(frame.viewMatrix.data()));
		const glm::mat4 projection = glm::transpose(glm::make_mat4(frame.projectionMatrix.data()));
		const glm::mat4 clip = crop * projection * view;
		glm::mat4 inverse{};
		if (!isFiniteMatrix(clip) || isSingular(clip, inverse))
		{
			return result; // Invalid
		}

		// Whole-batch generation check before any test: a single foreign key
		// makes the box query Stale.
		for (const FrozenPickCandidate& candidate : candidates)
		{
			if (candidate.key.documentGeneration != frame.documentGeneration)
			{
				result.status = ResolveStatus::Stale;
				result.reason = "candidate-generation-mismatch";
				return result;
			}
		}

		// Traversal order: hostOrder ascending, ties (instances of one host) keep
		// their candidate order. A host appears at most once, keyed by its first
		// matching candidate in that order.
		std::vector<std::size_t> order(candidates.size());
		for (std::size_t index = 0; index < candidates.size(); ++index)
		{
			order[index] = index;
		}
		std::stable_sort(order.begin(), order.end(), [&candidates](std::size_t left, std::size_t right)
		{
			return candidates[left].hostOrder < candidates[right].hostOrder;
		});

		std::vector<SelectionKey> seenHosts;
		seenHosts.reserve(candidates.size());
		for (const std::size_t index : order)
		{
			const FrozenPickCandidate& candidate = candidates[index];
			// Singular matrix or malformed bounds: the whole box query is
			// Invalid (mirrors pickBox()).
			if (!frozenMatrixUsable(candidate.worldMatrix) || !frozenBoundsValid(candidate))
			{
				return result;
			}
			const glm::mat4 localClip = clip * candidate.worldMatrix;
			if (!isFiniteMatrix(localClip))
			{
				return result;
			}
			if (!worldAabbInsideFrustum(localClip, candidate.localBoundsMin, candidate.localBoundsMax))
			{
				continue;
			}
			bool alreadySeen = false;
			for (const SelectionKey& host : seenHosts)
			{
				if (sameHostIdentity(host, candidate.key))
				{
					alreadySeen = true;
					break;
				}
			}
			if (!alreadySeen)
			{
				seenHosts.push_back(candidate.key);
				result.keys.push_back(candidate.key);
			}
		}

		result.status = result.keys.empty() ? ResolveStatus::Miss : ResolveStatus::Hit;
		if (result.status == ResolveStatus::Hit)
		{
			result.reason.clear();
		}
		return result;
	}

	bool resolveFrozenKeysLive(
		const std::vector<SelectionKey>& pinnedKeys,
		const std::vector<EditorPickCandidate>& liveCandidates,
		std::uint64_t currentGeneration,
		std::vector<SelectionKey>& resolvedKeys,
		std::string& reason
	)
	{
		resolvedKeys.clear();
		reason.clear();
		for (const SelectionKey& pinned : pinnedKeys)
		{
			if (pinned.documentGeneration != currentGeneration)
			{
				reason = "old-generation";
				resolvedKeys.clear();
				return false;
			}

			// 1. Exact identity (sameSelectionIdentity: identity fields,
			//    instance extension and document generation).
			std::vector<const SelectionKey*> exact;
			std::vector<const SelectionKey*> sameIdentityOtherGeneration;
			for (const EditorPickCandidate& candidate : liveCandidates)
			{
				if (sameSelectionIdentity(pinned, candidate.key))
				{
					exact.push_back(&candidate.key);
				}
				else if (sameIdentityIgnoringGeneration(pinned, candidate.key))
				{
					sameIdentityOtherGeneration.push_back(&candidate.key);
				}
			}
			if (exact.size() > 1)
			{
				reason = "ambiguous";
				resolvedKeys.clear();
				return false;
			}
			if (exact.size() == 1)
			{
				const SelectionKey& matched = *exact.front();
				if (matched.documentGeneration != currentGeneration)
				{
					reason = "old-generation";
					resolvedKeys.clear();
					return false;
				}
				// Push the live key as-is (including its label / current
				// attributes) so the selection model adopts live state.
				resolvedKeys.push_back(matched);
				continue;
			}

			// 2. No current-generation identity match.
			if (!sameIdentityOtherGeneration.empty())
			{
				reason = "old-generation";
				resolvedKeys.clear();
				return false;
			}

			// 3. Weaker identity only: the object looks like the pinned one but
			//    its identity/attributes degraded (namespace, persistent id,
			//    instance-set epoch, ...).
			bool degraded = false;
			for (const EditorPickCandidate& candidate : liveCandidates)
			{
				if (frozenIdentityDegraded(pinned, candidate.key))
				{
					degraded = true;
					break;
				}
			}
			if (degraded)
			{
				reason = "degraded";
				resolvedKeys.clear();
				return false;
			}

			reason = "missing";
			resolvedKeys.clear();
			return false;
		}
		return true;
	}
}
