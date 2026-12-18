#include "PBRSceneRenderPass.h"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <iostream>

#include "framework/shader.h"
#include "materials/pbrMaterial/PBRMaterial.h"
#include "mesh/mesh.h"
#include "renderer/MaterialBindingContext.h"
#include "renderer/MeshDraw.h"
#include "renderer/PBRMaterialBinder.h"
#include "renderer/RenderState.h"
#include "renderer/ShaderLibrary.h"

using namespace GLframework;

namespace
{
	struct PassCacheCounters
	{
		unsigned long long renderCalls = 0;
		unsigned long long opaqueHits = 0;
		unsigned long long opaqueRebuilds = 0;
		unsigned long long transparentHits = 0;
		unsigned long long transparentRebuilds = 0;
	};

	PassCacheCounters& passCacheCounters()
	{
		static PassCacheCounters counters;
		return counters;
	}

	struct PassCacheStatsReporter
	{
		~PassCacheStatsReporter()
		{
			char* env = nullptr;
			size_t envSize = 0;
			_dupenv_s(&env, &envSize, "DSH_PBR_PASS_CACHE_STATS");
			const bool enabled = env != nullptr && env[0] != '\0';
			free(env);
			if (!enabled)
			{
				return;
			}
			const PassCacheCounters& counters = passCacheCounters();
			if (counters.renderCalls == 0)
			{
				return;
			}
			std::printf(
				"PBRSceneRenderPass cache: calls=%llu opaqueHits=%llu opaqueRebuilds=%llu transparentHits=%llu transparentRebuilds=%llu\n",
				counters.renderCalls,
				counters.opaqueHits,
				counters.opaqueRebuilds,
				counters.transparentHits,
				counters.transparentRebuilds);
		}
	};

	PassCacheStatsReporter g_passCacheStatsReporter;

	// Maps a material to its draw group (plain PBR, celestial PBR, instanced
	// PBR). Returns -1 for anything that is not a PBR material.
	int pbrGroupOf(const Material* material)
	{
		if (material == nullptr)
		{
			return -1;
		}
		switch (material->getMaterialType())
		{
		case MaterialType::PBRMaterial:
			return 0;
		case MaterialType::PBRCelestialMaterial:
			return 1;
		case MaterialType::PBRInstancedMaterial:
			return 2;
		default:
			return -1;
		}
	}

	constexpr int kPbrGroupCount = 3;

	bool drawWithBoundPass(
		const std::shared_ptr<Mesh>& mesh,
		const std::shared_ptr<Shader>& shader,
		const MaterialBindingContext& bindingContext,
		const Material*& lastMaterial
	)
	{
		const std::shared_ptr<Material>& material = mesh->getMaterialRef();
		const bool materialChanged = lastMaterial != material.get();
		if (materialChanged)
		{
			RenderState::applyMaterialState(*material);
			lastMaterial = material.get();
		}

		const auto pbrMaterial = std::static_pointer_cast<PBRMaterial>(material);
		if (!PBRMaterialBinder::bindObject(shader, pbrMaterial, mesh, bindingContext, materialChanged))
		{
			std::cout << "PBRSceneRenderPass: PBR material binding failed\n";
		}

		return MeshDraw::drawIndexed(mesh);
	}
}

struct PBRSceneRenderPass::Cache
{
	struct Entry
	{
		const Mesh* mesh = nullptr;
		const Material* material = nullptr;
		MaterialType type = MaterialType::PhongMaterial;
	};

	// Input-order snapshots used as the cache key; indices in the group lists
	// refer into these snapshots AND into the caller's vectors (same order).
	std::vector<Entry> opaqueEntries;
	std::vector<Entry> transparentEntries;

	// Opaque: stable-sorted indices (equivalent to sorting the whole opaque
	// list by material pointer and then filtering per group).
	std::vector<size_t> opaqueSorted;
	std::vector<size_t> opaqueByGroup[kPbrGroupCount];
	// Transparent: input-order indices per group.
	std::vector<size_t> transparentByGroup[kPbrGroupCount];

	bool opaqueReady = false;
	bool transparentReady = false;

	bool matchesOpaque(const std::vector<std::shared_ptr<Mesh>>& objects) const
	{
		if (!opaqueReady || opaqueEntries.size() != objects.size())
		{
			return false;
		}
		for (size_t i = 0; i < objects.size(); ++i)
		{
			const Mesh* mesh = objects[i].get();
			const Material* material = mesh != nullptr ? mesh->getMaterialRef().get() : nullptr;
			if (opaqueEntries[i].mesh != mesh || opaqueEntries[i].material != material)
			{
				return false;
			}
			// MaterialType::setMaterialType is public, so a reused material
			// pointer can change group without changing identity.
			if (material != nullptr && opaqueEntries[i].type != material->getMaterialType())
			{
				return false;
			}
		}
		return true;
	}

	bool matchesTransparent(const std::vector<std::shared_ptr<Mesh>>& objects) const
	{
		if (!transparentReady || transparentEntries.size() != objects.size())
		{
			return false;
		}
		for (size_t i = 0; i < objects.size(); ++i)
		{
			const Mesh* mesh = objects[i].get();
			const Material* material = mesh != nullptr ? mesh->getMaterialRef().get() : nullptr;
			if (transparentEntries[i].mesh != mesh || transparentEntries[i].material != material)
			{
				return false;
			}
			if (material != nullptr && transparentEntries[i].type != material->getMaterialType())
			{
				return false;
			}
		}
		return true;
	}

	void buildOpaque(const std::vector<std::shared_ptr<Mesh>>& objects)
	{
		opaqueEntries.clear();
		opaqueEntries.reserve(objects.size());
		for (const auto& mesh : objects)
		{
			Entry entry;
			entry.mesh = mesh.get();
			entry.material = mesh != nullptr ? mesh->getMaterialRef().get() : nullptr;
			entry.type = entry.material != nullptr ? entry.material->getMaterialType() : MaterialType::PhongMaterial;
			opaqueEntries.push_back(entry);
		}

		opaqueSorted.resize(opaqueEntries.size());
		for (size_t i = 0; i < opaqueSorted.size(); ++i)
		{
			opaqueSorted[i] = i;
		}
		// Material grouping is free for depth-tested opaque draws; the stable
		// sort keeps equal-material draws in their incoming order.
		std::stable_sort(
			opaqueSorted.begin(),
			opaqueSorted.end(),
			[this](size_t a, size_t b)
			{
				return opaqueEntries[a].material < opaqueEntries[b].material;
			}
		);
		for (auto& list : opaqueByGroup)
		{
			list.clear();
		}
		for (const size_t index : opaqueSorted)
		{
			const int group = pbrGroupOf(opaqueEntries[index].material);
			if (group >= 0)
			{
				opaqueByGroup[group].push_back(index);
			}
		}
		opaqueReady = true;
	}

	void buildTransparent(const std::vector<std::shared_ptr<Mesh>>& objects)
	{
		transparentEntries.clear();
		transparentEntries.reserve(objects.size());
		for (auto& list : transparentByGroup)
		{
			list.clear();
		}
		for (size_t i = 0; i < objects.size(); ++i)
		{
			const auto& mesh = objects[i];
			Entry entry;
			entry.mesh = mesh.get();
			entry.material = mesh != nullptr ? mesh->getMaterialRef().get() : nullptr;
			entry.type = entry.material != nullptr ? entry.material->getMaterialType() : MaterialType::PhongMaterial;
			transparentEntries.push_back(entry);
			const int group = pbrGroupOf(entry.material);
			if (group >= 0)
			{
				// Transparent draws must keep their incoming order.
				transparentByGroup[group].push_back(i);
			}
		}
		transparentReady = true;
	}

	void clearOpaque()
	{
		opaqueEntries.clear();
		opaqueSorted.clear();
		for (auto& list : opaqueByGroup)
		{
			list.clear();
		}
		opaqueReady = false;
	}

	void clearTransparent()
	{
		transparentEntries.clear();
		for (auto& list : transparentByGroup)
		{
			list.clear();
		}
		transparentReady = false;
	}
};

PBRSceneRenderPass::PBRSceneRenderPass()
	: mCache(std::make_unique<Cache>())
{
}

PBRSceneRenderPass::~PBRSceneRenderPass() = default;

int PBRSceneRenderPass::render(
	const std::vector<std::shared_ptr<Mesh>>& pbrOpacityObjects,
	const std::vector<std::shared_ptr<Mesh>>& pbrTransparentObjects,
	const ShaderLibrary& shaderLibrary,
	const MaterialBindingContext& bindingContext
) const
{
	++passCacheCounters().renderCalls;
	RenderState::invalidateCache();

	const bool hasOpaque = !pbrOpacityObjects.empty();
	const bool hasTransparent = !pbrTransparentObjects.empty();
	if (!hasOpaque && !hasTransparent)
	{
		return 0;
	}

	Cache& cache = *mCache;
	if (hasOpaque)
	{
		if (cache.matchesOpaque(pbrOpacityObjects))
		{
			++passCacheCounters().opaqueHits;
		}
		else
		{
			cache.buildOpaque(pbrOpacityObjects);
			++passCacheCounters().opaqueRebuilds;
		}
	}
	else
	{
		cache.clearOpaque();
	}
	if (hasTransparent)
	{
		if (cache.matchesTransparent(pbrTransparentObjects))
		{
			++passCacheCounters().transparentHits;
		}
		else
		{
			cache.buildTransparent(pbrTransparentObjects);
			++passCacheCounters().transparentRebuilds;
		}
	}
	else
	{
		cache.clearTransparent();
	}

	int drawCalls = 0;

	// Three draw groups (plain, celestial and instanced PBR) share one shader
	// each, so the pass-level constants are bound once per group instead of
	// once per object.
	const MaterialType groups[kPbrGroupCount] = {
		MaterialType::PBRMaterial,
		MaterialType::PBRCelestialMaterial,
		MaterialType::PBRInstancedMaterial
	};
	for (int group = 0; group < kPbrGroupCount; ++group)
	{
		// Keep the original call order: the shader lookup happens per group
		// before checking whether the group has anything to draw.
		const auto shader = shaderLibrary.get(groups[group]);
		const auto& opaqueIndices = cache.opaqueByGroup[group];
		const auto& transparentIndices = cache.transparentByGroup[group];
		if (opaqueIndices.empty() && transparentIndices.empty())
		{
			continue;
		}
		if (shader == nullptr)
		{
			continue;
		}

		shader->begin();
		PBRMaterialBinder::bindPass(shader, bindingContext);

		const Material* lastMaterial = nullptr;
		for (const size_t index : opaqueIndices)
		{
			const auto& mesh = pbrOpacityObjects[index];
			if (drawWithBoundPass(mesh, shader, bindingContext, lastMaterial))
			{
				++drawCalls;
			}
		}

		for (const size_t index : transparentIndices)
		{
			const auto& mesh = pbrTransparentObjects[index];
			if (drawWithBoundPass(mesh, shader, bindingContext, lastMaterial))
			{
				++drawCalls;
			}
		}

		shader->end();
	}

	return drawCalls;
}
