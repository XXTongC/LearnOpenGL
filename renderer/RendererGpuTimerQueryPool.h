#pragma once

#include <cstdint>
#include <deque>
#include <string>
#include <vector>

#include "RendererFramePassRegistry.h"

namespace GLframework
{
	struct RendererFrameStats;

	class RendererGpuTimerQueryPool
	{
	public:
		inline static thread_local bool holdForVerification{};
		~RendererGpuTimerQueryPool();

		void beginFrame(bool enabled, RendererFrameStats& stats);
		unsigned int beginPass(RendererFramePassKey key);
		void endPass(unsigned int queryId);
		void endFrame(RendererFrameStats& stats);
		void reset();

	private:
		struct PendingQuery
		{
			unsigned int id{ 0 };
			RendererFramePassKey key{ RendererFramePassKey::BeginFrame };
			std::uint64_t frameId{ 0 };
			std::uint64_t viewId{ 0 };
			std::string passName{};
		};

		unsigned int acquireQuery();
		void collectAvailableFrames(RendererFrameStats& stats);
		void releaseQuery(unsigned int queryId);
		void releaseFrameQueries(std::vector<PendingQuery>& queries, const char* reason);
		void updatePendingStats(RendererFrameStats& stats) const;

		std::deque<std::vector<PendingQuery>> mPendingFrames{};
		std::vector<PendingQuery> mCurrentFrameQueries{};
		std::vector<unsigned int> mReusableQueries{};
		unsigned int mOpenQueryId{ 0 };
		RendererFramePassKey mOpenQueryKey{ RendererFramePassKey::BeginFrame };
		std::uint64_t mCurrentFrameId{ 0 };
		std::uint64_t mCurrentViewId{ 0 };
		bool mEnabled{ false };
	};
}
