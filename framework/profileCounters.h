#pragma once
#include <atomic>
#include <cstdio>
#include <cstdint>
#include <cstdlib>

namespace GLframework
{
	// Lightweight per-run counters used to attribute the cost of the per-object
	// render submission path (kept out of release builds unless requested).
	//
	// OPT-03: counting is opt-in. `DSH_PROFILE_COUNTERS` is read once (first
	// use) and only when it is set do the hot loops touch the atomics; in the
	// default disabled case each `add...` call is a single relaxed load of a
	// plain bool. `reset()` and the reporter keep the same semantics.
	struct ProfileCounters
	{
		static std::atomic<std::uint64_t> shaderUses;
		static std::atomic<std::uint64_t> uniformUploads;
		static std::atomic<std::uint64_t> meshDraws;

		static bool enabled();

		static void addShaderUses(std::uint64_t count = 1)
		{
			if (enabled())
			{
				shaderUses.fetch_add(count, std::memory_order_relaxed);
			}
		}

		static void addUniformUploads(std::uint64_t count = 1)
		{
			if (enabled())
			{
				uniformUploads.fetch_add(count, std::memory_order_relaxed);
			}
		}

		static void addMeshDraws(std::uint64_t count = 1)
		{
			if (enabled())
			{
				meshDraws.fetch_add(count, std::memory_order_relaxed);
			}
		}

		static void reset()
		{
			shaderUses.store(0);
			uniformUploads.store(0);
			meshDraws.store(0);
		}
	};

	struct ProfileCountersReporter
	{
		~ProfileCountersReporter()
		{
			if (!ProfileCounters::enabled())
			{
				return;
			}
			if (ProfileCounters::shaderUses.load() == 0 && ProfileCounters::uniformUploads.load() == 0)
			{
				return;
			}
			std::printf(
				"Profile counters: shaderUses=%llu uniformUploads=%llu meshDraws=%llu\n",
				static_cast<unsigned long long>(ProfileCounters::shaderUses.load()),
				static_cast<unsigned long long>(ProfileCounters::uniformUploads.load()),
				static_cast<unsigned long long>(ProfileCounters::meshDraws.load()));
			std::fflush(stdout);
		}
	};
}
