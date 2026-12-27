#ifdef DSH_T23_PROBE
#include "../tools/t23/Probe.h"
#endif
#include "RendererGpuTimerQueryPool.h"

#include <algorithm>
#include <cstdio>
#include <utility>

#include "core.h"
#include "engine/frame/FrameTrace.h"
#include "RendererFrameStats.h"

using namespace GLframework;

namespace
{
	bool traceGpuActive()
	{
		return GL_FRAME::FrameTrace::instance().mode() == GL_FRAME::TraceMode::Gpu;
	}

	void accumulateGpuPassTime(
		RendererFrameStats& stats,
		RendererFramePassKey key,
		std::uint64_t elapsedNs
	)
	{
		stats.rendererGpuTimingAvailable = true;
		++stats.rendererGpuTimedPassCount;
		stats.rendererGpuFrameTimeNs += elapsedNs;

		switch (key)
		{
		case RendererFramePassKey::BeginFrame:
			stats.rendererGpuBeginFrameTimeNs += elapsedNs;
			break;
		case RendererFramePassKey::ShadowMaps:
			stats.rendererGpuShadowMapsTimeNs += elapsedNs;
			break;
		case RendererFramePassKey::PBRShadowAtlas:
			stats.rendererGpuPbrShadowAtlasTimeNs += elapsedNs;
			break;
		case RendererFramePassKey::PBRDepthPrepass:
			stats.rendererGpuPbrDepthPrepassTimeNs += elapsedNs;
			break;
		case RendererFramePassKey::PBRGBuffer:
			stats.rendererGpuPbrGBufferTimeNs += elapsedNs;
			break;
		case RendererFramePassKey::PBRDeferredLighting:
			stats.rendererGpuPbrDeferredLightingTimeNs += elapsedNs;
			break;
		case RendererFramePassKey::PBRDeferredTiledLightDebug:
			stats.rendererGpuPbrDeferredTiledLightDebugTimeNs += elapsedNs;
			break;
		case RendererFramePassKey::PBRDeferredClusteredLightDebug:
			stats.rendererGpuPbrDeferredClusteredLightDebugTimeNs += elapsedNs;
			break;
		case RendererFramePassKey::PBRGBufferDebug:
			stats.rendererGpuPbrGBufferDebugTimeNs += elapsedNs;
			break;
		case RendererFramePassKey::PBROpaqueScene:
			stats.rendererGpuPbrOpaqueSceneTimeNs += elapsedNs;
			break;
		case RendererFramePassKey::PBRTransparentScene:
			stats.rendererGpuPbrTransparentSceneTimeNs += elapsedNs;
			break;
		default:
			break;
		}
	}

	GL_FRAME::GpuSample makeGpuSample(
		const std::string& runId,
		std::uint64_t frameId,
		std::uint64_t viewId,
		const std::string& passName,
		std::uint64_t durationNs,
		GL_FRAME::GpuStatus status,
		const char* reason,
		std::uint64_t readAtFrame
	)
	{
		GL_FRAME::GpuSample sample;
		sample.runId = runId;
		sample.frameId = frameId;
		sample.viewId = viewId;
		sample.pass = passName;
		sample.durationNs = durationNs;
		sample.status = status;
		sample.reason = reason != nullptr ? reason : "";
		sample.readAtFrame = readAtFrame;
		return sample;
	}
}

RendererGpuTimerQueryPool::~RendererGpuTimerQueryPool()
{
	// The trace singleton may already be destroyed at static teardown, so the
	// destructor releases GL queries without recording missing samples. Shutdown
	// paths record them explicitly through reset() or closePendingGpu().
	if (mOpenQueryId != 0)
	{
		glEndQuery(GL_TIME_ELAPSED);
		releaseQuery(mOpenQueryId);
		mOpenQueryId = 0;
	}

	releaseFrameQueries(mCurrentFrameQueries, nullptr);
	while (!mPendingFrames.empty())
	{
		releaseFrameQueries(mPendingFrames.front(), nullptr);
		mPendingFrames.pop_front();
	}

	if (!mReusableQueries.empty())
	{
		glDeleteQueries(static_cast<GLsizei>(mReusableQueries.size()), mReusableQueries.data());
		mReusableQueries.clear();
	}

	mEnabled = false;
	mCurrentFrameId = 0;
	mCurrentViewId = 0;
}

void RendererGpuTimerQueryPool::beginFrame(bool enabled, RendererFrameStats& stats)
{
	stats.cpuFrameId = GL_FRAME::FrameTrace::instance().currentFrameId();
	if (!enabled)
	{
		reset();
		return;
	}

	mEnabled = true;
	mCurrentFrameQueries.clear();
	mCurrentFrameId = GL_FRAME::FrameTrace::instance().currentFrameId();
#ifdef DSH_T23_PROBE
	if (T23::source) mCurrentFrameId = T23::source;
#endif
	mCurrentViewId = GL_FRAME::kMainViewId;
	stats.rendererGpuTimingEnabled = true;
	stats.rendererGpuTimingDeferredReadback = true;

	if (!holdForVerification) collectAvailableFrames(stats);
	if (mPendingFrames.size() >= 8)
	{
		if (holdForVerification) std::puts("QuerySaturated pending=8");
		stats.rendererGpuTimingDroppedQueries += static_cast<int>(mPendingFrames.front().size());
		releaseFrameQueries(mPendingFrames.front(), "query-capacity");
		mPendingFrames.pop_front();
	}
	updatePendingStats(stats);
}

unsigned int RendererGpuTimerQueryPool::beginPass(RendererFramePassKey key)
{
	if (!mEnabled)
	{
		return 0;
	}

	if (mOpenQueryId != 0)
	{
		// GL_TIME_ELAPSED queries cannot nest on the same target. The outer
		// query keeps running and the inner pass is recorded as missing.
		if (traceGpuActive() && mCurrentFrameId != 0)
		{
			const std::string runId = GL_FRAME::FrameTrace::instance().runId();
			const std::string passName = RendererFramePassRegistry::keyName(key);
			GL_FRAME::FrameTrace& trace = GL_FRAME::FrameTrace::instance();
			trace.expectGpu(makeGpuSample(runId, mCurrentFrameId, mCurrentViewId, passName, 0,
				GL_FRAME::GpuStatus::Pending, "", 0));
			trace.attachGpu(makeGpuSample(runId, mCurrentFrameId, mCurrentViewId, passName, 0,
				GL_FRAME::GpuStatus::Missing, "nested-outer", mCurrentFrameId));
		}
		return 0;
	}

	const unsigned int queryId = acquireQuery();
	if (queryId == 0)
	{
		if (traceGpuActive() && mCurrentFrameId != 0)
		{
			const std::string runId = GL_FRAME::FrameTrace::instance().runId();
			const std::string passName = RendererFramePassRegistry::keyName(key);
			GL_FRAME::FrameTrace& trace = GL_FRAME::FrameTrace::instance();
			trace.expectGpu(makeGpuSample(runId, mCurrentFrameId, mCurrentViewId, passName, 0,
				GL_FRAME::GpuStatus::Pending, "", 0));
			trace.attachGpu(makeGpuSample(runId, mCurrentFrameId, mCurrentViewId, passName, 0,
				GL_FRAME::GpuStatus::Missing, "query-unavailable", mCurrentFrameId));
		}
		return 0;
	}

	mOpenQueryId = queryId;
	mOpenQueryKey = key;
	if (traceGpuActive() && mCurrentFrameId != 0)
	{
		const std::string runId = GL_FRAME::FrameTrace::instance().runId();
		const std::string passName = RendererFramePassRegistry::keyName(key);
		GL_FRAME::FrameTrace::instance().expectGpu(makeGpuSample(runId, mCurrentFrameId, mCurrentViewId,
			passName, 0, GL_FRAME::GpuStatus::Pending, "", 0));
	}
	glBeginQuery(GL_TIME_ELAPSED, queryId);
	return queryId;
}

void RendererGpuTimerQueryPool::endPass(unsigned int queryId)
{
	if (!mEnabled || queryId == 0 || queryId != mOpenQueryId)
	{
		return;
	}

	glEndQuery(GL_TIME_ELAPSED);
	PendingQuery pending;
	pending.id = queryId;
	pending.key = mOpenQueryKey;
	pending.frameId = mCurrentFrameId;
	pending.viewId = mCurrentViewId;
	pending.passName = RendererFramePassRegistry::keyName(mOpenQueryKey);
	mCurrentFrameQueries.push_back(std::move(pending));
	mOpenQueryId = 0;
	mOpenQueryKey = RendererFramePassKey::BeginFrame;
}

void RendererGpuTimerQueryPool::endFrame(RendererFrameStats& stats)
{
	if (!mEnabled)
	{
		return;
	}

	if (!mCurrentFrameQueries.empty())
	{
#ifdef DSH_T23_PROBE
		T23::group(static_cast<unsigned>(mCurrentFrameQueries.size()), mPendingFrames.size() + 1);
#endif
		mPendingFrames.push_back(std::move(mCurrentFrameQueries));
		mCurrentFrameQueries.clear();
	}

	updatePendingStats(stats);
}

void RendererGpuTimerQueryPool::reset()
{
	if (mOpenQueryId != 0)
	{
		glEndQuery(GL_TIME_ELAPSED);
		if (traceGpuActive() && mCurrentFrameId != 0)
		{
			GL_FRAME::FrameTrace::instance().attachGpu(makeGpuSample(
				GL_FRAME::FrameTrace::instance().runId(),
				mCurrentFrameId,
				mCurrentViewId,
				RendererFramePassRegistry::keyName(mOpenQueryKey),
				0,
				GL_FRAME::GpuStatus::Missing,
				"reset",
				mCurrentFrameId));
		}
		releaseQuery(mOpenQueryId);
		mOpenQueryId = 0;
		mOpenQueryKey = RendererFramePassKey::BeginFrame;
	}

	releaseFrameQueries(mCurrentFrameQueries, "reset");
	while (!mPendingFrames.empty())
	{
		releaseFrameQueries(mPendingFrames.front(), "reset");
		mPendingFrames.pop_front();
	}

	if (!mReusableQueries.empty())
	{
		glDeleteQueries(static_cast<GLsizei>(mReusableQueries.size()), mReusableQueries.data());
		mReusableQueries.clear();
	}

	mEnabled = false;
	mCurrentFrameId = 0;
	mCurrentViewId = 0;
}

unsigned int RendererGpuTimerQueryPool::acquireQuery()
{
	if (!mReusableQueries.empty())
	{
		const unsigned int queryId = mReusableQueries.back();
		mReusableQueries.pop_back();
		return queryId;
	}

	GLuint queryId = 0;
	glGenQueries(1, &queryId);
	return queryId;
}

void RendererGpuTimerQueryPool::collectAvailableFrames(RendererFrameStats& stats)
{
	for (auto frameIt = mPendingFrames.begin(); frameIt != mPendingFrames.end();)
	{
		auto& queries = *frameIt;
		for (auto queryIt = queries.begin(); queryIt != queries.end();)
		{
			GLint available = GL_FALSE;
			glGetQueryObjectiv(queryIt->id, GL_QUERY_RESULT_AVAILABLE, &available);
			if (available != GL_TRUE)
			{
				++queryIt;
				continue;
			}

			GLuint64 elapsedNs = 0;
			glGetQueryObjectui64v(queryIt->id, GL_QUERY_RESULT, &elapsedNs);
			const std::uint64_t elapsed = static_cast<std::uint64_t>(elapsedNs);
#ifdef DSH_T23_PROBE
			T23::query(static_cast<unsigned>(queryIt->frameId), static_cast<unsigned>(queryIt->key), elapsed);
#endif
			accumulateGpuPassTime(stats, queryIt->key, elapsed);

			if (traceGpuActive() && queryIt->frameId != 0)
			{
				const std::uint64_t readAtFrame = std::max(mCurrentFrameId, queryIt->frameId);
				GL_FRAME::FrameTrace::instance().attachGpu(makeGpuSample(
					GL_FRAME::FrameTrace::instance().runId(),
					queryIt->frameId,
					queryIt->viewId,
					queryIt->passName,
					elapsed,
					GL_FRAME::GpuStatus::Ready,
					"",
					readAtFrame));
			}

			if (queryIt->frameId != 0 && queryIt->frameId >= stats.rendererGpuSourceFrameId)
			{
				stats.rendererGpuSourceFrameId = queryIt->frameId;
				stats.rendererGpuSourceViewId = static_cast<std::uint32_t>(queryIt->viewId);
			}

			releaseQuery(queryIt->id);
			queryIt = queries.erase(queryIt);
		}

		if (queries.empty())
		{
			frameIt = mPendingFrames.erase(frameIt);
		}
		else
		{
			++frameIt;
		}
	}
}

void RendererGpuTimerQueryPool::releaseQuery(unsigned int queryId)
{
	if (queryId != 0)
	{
		mReusableQueries.push_back(queryId);
	}
}

void RendererGpuTimerQueryPool::releaseFrameQueries(std::vector<PendingQuery>& queries, const char* reason)
{
	for (const auto& query : queries)
	{
		if (reason != nullptr && traceGpuActive() && query.frameId != 0)
		{
			GL_FRAME::FrameTrace::instance().attachGpu(makeGpuSample(
				GL_FRAME::FrameTrace::instance().runId(),
				query.frameId,
				query.viewId,
				query.passName,
				0,
				GL_FRAME::GpuStatus::Missing,
				reason,
				std::max(mCurrentFrameId, query.frameId)));
		}
		releaseQuery(query.id);
	}
	queries.clear();
}

void RendererGpuTimerQueryPool::updatePendingStats(RendererFrameStats& stats) const
{
	int pendingQueries = static_cast<int>(mCurrentFrameQueries.size());
	for (const auto& frame : mPendingFrames)
	{
		pendingQueries += static_cast<int>(frame.size());
	}
	stats.rendererGpuTimingPendingQueries = pendingQueries;
}
