#pragma once

#include <cstdint>

// M4 instance-upload probe. Every device upload of instance matrices passes
// through InstancedMesh::uploadVisibleMatrices(); it records one attempt
// here. CPU-only preparation (prepareSolarBeltInstances / prepareView) must
// never reach it, so a verification running without a GL context can assert
// the counter stays zero.
namespace GL_RUNTIME
{
	inline std::uint64_t& instanceUploadAttemptCounter()
	{
		static std::uint64_t counter = 0;
		return counter;
	}

	inline std::uint64_t instanceUploadAttempts()
	{
		return instanceUploadAttemptCounter();
	}

	inline void resetInstanceUploadAttempts()
	{
		instanceUploadAttemptCounter() = 0;
	}

	inline void recordInstanceUploadAttempt()
	{
		++instanceUploadAttemptCounter();
	}
}
