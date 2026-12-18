#include "profileCounters.h"

#include <atomic>

namespace GLframework
{
	std::atomic<std::uint64_t> ProfileCounters::shaderUses{ 0 };
	std::atomic<std::uint64_t> ProfileCounters::uniformUploads{ 0 };
	std::atomic<std::uint64_t> ProfileCounters::meshDraws{ 0 };

	namespace
	{
		// OPT-03: DSH_PROFILE_COUNTERS is read exactly once (thread-safe local
		// static). Default = disabled: the hot paths only test a plain bool and
		// never touch the atomics, while a set environment variable keeps the
		// historical enable-everything behaviour and the exit-time report.
		bool detectProfileCountersEnabled()
		{
			char* countersEnv = nullptr;
			size_t countersEnvSize = 0;
			_dupenv_s(&countersEnv, &countersEnvSize, "DSH_PROFILE_COUNTERS");
			const bool enabled = countersEnv != nullptr;
			free(countersEnv);
			return enabled;
		}
	}

	bool ProfileCounters::enabled()
	{
		static const bool value = detectProfileCountersEnabled();
		return value;
	}

	// Static instance: prints the counters when the process exits.
	static ProfileCountersReporter gProfileCountersReporter;
}
