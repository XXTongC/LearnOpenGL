#pragma once
#include <cstdint>

namespace GLframework
{
	// The renderer must key its shadow caches by the submitted revision,
	// even when GT has already moved the live world to a newer revision.
	inline thread_local const std::uint64_t* submittedTransformRevision{};
}
