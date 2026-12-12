#include "profileCounters.h"

namespace GLframework
{
	std::atomic<std::uint64_t> ProfileCounters::shaderUses{ 0 };
	std::atomic<std::uint64_t> ProfileCounters::uniformUploads{ 0 };
	std::atomic<std::uint64_t> ProfileCounters::meshDraws{ 0 };

	// Static instance: prints the counters when the process exits.
	static ProfileCountersReporter gProfileCountersReporter;
}
