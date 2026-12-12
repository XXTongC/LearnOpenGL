#pragma once
#include <atomic>
#include <cstdio>
#include <cstdint>
#include <cstdlib>

namespace GLframework
{
	// Lightweight per-run counters used to attribute the cost of the per-object
	// render submission path (kept out of release builds unless requested).
	struct ProfileCounters
	{
		static std::atomic<std::uint64_t> shaderUses;
		static std::atomic<std::uint64_t> uniformUploads;
		static std::atomic<std::uint64_t> meshDraws;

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
			char* countersEnv = nullptr;
			size_t countersEnvSize = 0;
			_dupenv_s(&countersEnv, &countersEnvSize, "DSH_PROFILE_COUNTERS");
			const bool enabled = countersEnv != nullptr;
			free(countersEnv);
			if (!enabled)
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
