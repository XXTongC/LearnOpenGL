#pragma once
#include <memory>
#include <cstdint>

namespace GLframework { struct AppRuntimeContext; }
namespace GLengine { struct RendererFrameResult; }

namespace GL_RUNTIME
{
	struct RuntimeFrameConfig;
	struct RuntimeFrameCallbacks;

	// GT acquires capacity before advancing any clock. Each accepted
	// ticket owns its frozen proxy tree and UI until FIFO collection.
	class RuntimeProductionFrames
	{
	public:
		explicit RuntimeProductionFrames(bool threaded);
		~RuntimeProductionFrames();
		bool pump();
		bool begin(unsigned frame, bool limited);
		void worldInterval(std::int64_t begin, std::int64_t end);
		bool present(GLframework::AppRuntimeContext& context, const RuntimeFrameConfig& config,
			const RuntimeFrameCallbacks& callbacks, GLengine::RendererFrameResult& result);
	private:
		struct Impl;
		std::unique_ptr<Impl> impl_;
	};
}
