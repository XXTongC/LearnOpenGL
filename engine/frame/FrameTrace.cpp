#include "FrameTrace.h"

#include <algorithm>
#include <chrono>
#include <string_view>
#include <utility>

namespace GL_FRAME
{
    namespace
    {
        constexpr auto CsvHeader =
            "runId,frameId,viewId,stage,thread,beginNs,endNs,waitReason,"
            "gpuDurationNs,readAtFrame,displayTimeNs,pass,gpuStatus,reason\n";

        const char* stageName(TraceStage stage)
        {
            switch (stage)
            {
            case TraceStage::Poll: return "Poll";
            case TraceStage::AcquireWait: return "AcquireWait";
            case TraceStage::InputBatch: return "InputBatch";
            case TraceStage::World: return "World";
            case TraceStage::Extract: return "Extract";
            case TraceStage::Publish: return "Publish";
            case TraceStage::ConsumeWait: return "ConsumeWait";
            case TraceStage::Prepare: return "Prepare";
            case TraceStage::Encode: return "Encode";
            case TraceStage::Execute: return "Execute";
            case TraceStage::PageWait: return "PageWait";
            case TraceStage::UI: return "UI";
            case TraceStage::Capture: return "Capture";
            case TraceStage::Swap: return "Swap";
            case TraceStage::Receipt: return "Receipt";
            }
            return nullptr;
        }

        const char* statusName(GpuStatus status)
        {
            switch (status)
            {
            case GpuStatus::Pending: return "Pending";
            case GpuStatus::Ready: return "Ready";
            case GpuStatus::Missing: return "Missing";
            }
            return "Invalid";
        }

        void csvText(std::ostream& output, std::string_view text)
        {
            if (text.find_first_of(",\"\r\n") == std::string_view::npos)
            {
                output << text;
                return;
            }
            output << '"';
            for (char ch : text)
            {
                if (ch == '"')
                    output << '"';
                output << ch;
            }
            output << '"';
        }

        auto matchingSample(TraceFrame& frame, const GpuSample& key)
        {
            return std::find_if(frame.gpu.begin(), frame.gpu.end(),
                [&key](const GpuSample& candidate)
                {
                    return candidate.viewId == key.viewId && candidate.pass == key.pass;
                });
        }
    }

    FrameTrace& FrameTrace::instance()
    {
        static FrameTrace trace;
        return trace;
    }

    Ns FrameTrace::nowNs()
    {
        const auto elapsed = std::chrono::steady_clock::now().time_since_epoch();
        return std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count();
    }

    void FrameTrace::reset(std::string runId, TraceMode mode)
    {
        std::lock_guard lock(mMutex);
        closeCsvLocked();
        mRunId = std::move(runId);
        mFrames.clear();
        mCounters = {};
        mCsvFailed = false;
        mCurrentFrameId.store(0, std::memory_order_relaxed);
        mMode.store(mode, std::memory_order_relaxed);
    }

    TraceMode FrameTrace::mode() const noexcept
    {
        return mMode.load(std::memory_order_relaxed);
    }

    std::string FrameTrace::runId() const
    {
        std::lock_guard lock(mMutex);
        return mRunId;
    }

    Id FrameTrace::currentFrameId() const noexcept
    {
        return mCurrentFrameId.load(std::memory_order_relaxed);
    }

    bool FrameTrace::beginFrame(Id frameId)
    {
        if (mode() == TraceMode::Off)
            return false;
        std::lock_guard lock(mMutex);
        if (mode() == TraceMode::Off)
            return false;
        if (frameId == 0 || (!mFrames.empty() && frameId <= mFrames.back().frameId))
        {
            ++mCounters.invalid;
            return false;
        }
        if (mFrames.size() == MaxFrames)
        {
            // Export the final missing state before dropping the CPU record.
            markMissing(mFrames.front(), "frame-expired");
            if (mCsv.is_open())
            {
                if (!writeFrame(mCsv, mFrames.front()))
                {
                    ++mCounters.exportErrors;
                    mCsvFailed = true;
                }
            }
            else
                ++mCounters.unarchivedEvictions;
            mFrames.pop_front();
            ++mCounters.frameEvictions;
        }
        mFrames.push_back(TraceFrame{ frameId, {}, {} });
        mCurrentFrameId.store(frameId, std::memory_order_relaxed);
        return true;
    }

    bool FrameTrace::validateIdentity(const std::string& runId, Id frameId)
    {
        if (runId != mRunId)
        {
            ++mCounters.runMismatch;
            return false;
        }
        if (frameId == 0)
        {
            ++mCounters.invalid;
            return false;
        }
        return true;
    }

    TraceFrame* FrameTrace::locate(Id frameId)
    {
        const auto it = std::lower_bound(mFrames.begin(), mFrames.end(), frameId,
            [](const TraceFrame& frame, Id id) { return frame.frameId < id; });
        return it != mFrames.end() && it->frameId == frameId ? &*it : nullptr;
    }

    TraceFrame* FrameTrace::requireFrame(Id frameId)
    {
        auto* frame = locate(frameId);
        if (!frame)
        {
            if (!mFrames.empty() && frameId < mFrames.front().frameId && mCounters.frameEvictions != 0)
                ++mCounters.expired;
            else
                ++mCounters.unknown;
        }
        return frame;
    }

    bool FrameTrace::recordSpan(const TraceSpan& span)
    {
        if (mode() == TraceMode::Off)
            return false;
        std::lock_guard lock(mMutex);
        if (mode() == TraceMode::Off || !validateIdentity(span.runId, span.frameId))
            return false;
        if (span.beginNs < 0 || span.endNs < span.beginNs || !stageName(span.stage)
            || (span.displayTimeNs && *span.displayTimeNs < 0))
        {
            ++mCounters.invalid;
            return false;
        }
        auto* frame = requireFrame(span.frameId);
        if (!frame)
            return false;
        if (frame->spans.size() >= MaxSpansPerFrame)
        {
            ++mCounters.spanLimit;
            return false;
        }
        frame->spans.push_back(span);
        return true;
    }

    bool FrameTrace::hasPendingGroup(const TraceFrame& frame, Id viewId) const
    {
        return std::any_of(frame.gpu.begin(), frame.gpu.end(), [viewId](const GpuSample& sample)
        {
            return sample.viewId == viewId && sample.status == GpuStatus::Pending;
        });
    }

    bool FrameTrace::expectGpu(const GpuSample& pending)
    {
        if (mode() != TraceMode::Gpu)
            return false;
        std::lock_guard lock(mMutex);
        if (mode() != TraceMode::Gpu || !validateIdentity(pending.runId, pending.frameId))
            return false;
        if (pending.pass.empty() || pending.status != GpuStatus::Pending || pending.durationNs != 0
            || pending.readAtFrame != 0)
        {
            ++mCounters.invalid;
            return false;
        }
        auto* frame = requireFrame(pending.frameId);
        if (!frame)
            return false;
        if (matchingSample(*frame, pending) != frame->gpu.end())
        {
            ++mCounters.duplicate;
            return false;
        }
        if (frame->gpu.size() >= MaxGpuSamplesPerFrame)
        {
            ++mCounters.gpuLimit;
            ++mCounters.missingGpu;
            return false;
        }
        const bool newGroup = !hasPendingGroup(*frame, pending.viewId);
        if (newGroup && mCounters.pendingGroups >= MaxPendingGroups)
        {
            auto missing = pending;
            missing.status = GpuStatus::Missing;
            missing.reason = "pending-limit";
            frame->gpu.push_back(std::move(missing));
            ++mCounters.pendingLimit;
            ++mCounters.missingGpu;
            return false;
        }
        frame->gpu.push_back(pending);
        if (newGroup)
            ++mCounters.pendingGroups;
        return true;
    }

    bool FrameTrace::attachGpu(const GpuSample& sample)
    {
        if (mode() != TraceMode::Gpu)
            return false;
        std::lock_guard lock(mMutex);
        if (mode() != TraceMode::Gpu || !validateIdentity(sample.runId, sample.frameId))
            return false;
        if (sample.pass.empty() || (sample.status != GpuStatus::Ready && sample.status != GpuStatus::Missing)
            || (sample.status == GpuStatus::Missing && sample.durationNs != 0)
            || (sample.readAtFrame != 0 && sample.readAtFrame < sample.frameId))
        {
            ++mCounters.invalid;
            return false;
        }
        auto* frame = requireFrame(sample.frameId);
        if (!frame)
            return false;
        auto stored = matchingSample(*frame, sample);
        if (stored == frame->gpu.end())
        {
            ++mCounters.unknown;
            return false;
        }
        if (stored->status != GpuStatus::Pending)
        {
            ++mCounters.duplicate;
            return false;
        }
        stored->reason = sample.reason;
        stored->durationNs = sample.durationNs;
        stored->status = sample.status;
        stored->readAtFrame = sample.readAtFrame;
        if (sample.status == GpuStatus::Ready)
            ++mCounters.readyGpu;
        else
            ++mCounters.missingGpu;
        if (!hasPendingGroup(*frame, sample.viewId))
            --mCounters.pendingGroups;
        return true;
    }

    void FrameTrace::markMissing(TraceFrame& frame, const std::string& reason)
    {
        for (auto& sample : frame.gpu)
        {
            if (sample.status != GpuStatus::Pending)
                continue;
            sample.reason = reason;
            sample.status = GpuStatus::Missing;
            ++mCounters.missingGpu;
            if (!hasPendingGroup(frame, sample.viewId))
                --mCounters.pendingGroups;
        }
    }

    void FrameTrace::closePendingGpu(std::string reason)
    {
        std::lock_guard lock(mMutex);
        for (auto& frame : mFrames)
            markMissing(frame, reason.empty() ? "shutdown" : reason);
    }

    std::optional<TraceFrame> FrameTrace::find(Id frameId) const
    {
        std::lock_guard lock(mMutex);
        const auto it = std::lower_bound(mFrames.begin(), mFrames.end(), frameId,
            [](const TraceFrame& frame, Id id) { return frame.frameId < id; });
        if (it == mFrames.end() || it->frameId != frameId)
            return std::nullopt;
        return *it;
    }

    TraceCounters FrameTrace::counters() const
    {
        std::lock_guard lock(mMutex);
        return mCounters;
    }

    bool FrameTrace::writeFrame(std::ostream& output, const TraceFrame& frame) const
    {
        auto identity = [&](Id viewId)
        {
            csvText(output, mRunId);
            output << ',' << frame.frameId << ',' << viewId << ',';
        };
        for (const auto& span : frame.spans)
        {
            identity(span.viewId);
            output << stageName(span.stage) << ',';
            csvText(output, span.thread);
            output << ',' << span.beginNs << ',' << span.endNs << ',';
            csvText(output, span.waitReason);
            output << ",,,";
            if (span.displayTimeNs)
                output << *span.displayTimeNs;
            output << ",,,\n";
        }
        for (const auto& gpu : frame.gpu)
        {
            identity(gpu.viewId);
            output << "GpuPass,GPU,,,,";
            if (gpu.status == GpuStatus::Ready)
                output << gpu.durationNs;
            output << ',';
            if (gpu.readAtFrame != 0)
                output << gpu.readAtFrame;
            output << ",,";
            csvText(output, gpu.pass);
            output << ',' << statusName(gpu.status) << ',';
            csvText(output, gpu.reason);
            output << '\n';
        }
        if (frame.spans.empty() && frame.gpu.empty())
        {
            identity(0);
            output << "Frame,,,,,,,,,,\n";
        }
        return static_cast<bool>(output);
    }

    bool FrameTrace::writeCsv(std::ostream& output) const
    {
        std::lock_guard lock(mMutex);
        output << CsvHeader;
        for (const auto& frame : mFrames)
            if (!writeFrame(output, frame))
                return false;
        return static_cast<bool>(output);
    }

    bool FrameTrace::openCsv(const std::filesystem::path& path)
    {
        std::lock_guard lock(mMutex);
        if (!mFrames.empty() || mCsv.is_open() || mode() == TraceMode::Off)
            return false;
        mCsv.clear();
        mCsv.open(path, std::ios::out | std::ios::trunc | std::ios::binary);
        mCsv << CsvHeader;
        mCsvFailed = !mCsv;
        if (mCsvFailed)
        {
            ++mCounters.exportErrors;
            if (mCsv.is_open())
                mCsv.close();
        }
        return !mCsvFailed;
    }

    bool FrameTrace::closeCsvLocked()
    {
        for (auto& frame : mFrames)
            markMissing(frame, "shutdown");
        if (!mCsv.is_open())
            return !mCsvFailed;
        for (const auto& frame : mFrames)
            if (!writeFrame(mCsv, frame))
            {
                mCsvFailed = true;
                ++mCounters.exportErrors;
                break;
            }
        mCsv.flush();
        mCsv.close();
        if (!mCsv)
        {
            ++mCounters.exportErrors;
            mCsvFailed = true;
        }
        return !mCsvFailed;
    }

    bool FrameTrace::closeCsv()
    {
        std::lock_guard lock(mMutex);
        return closeCsvLocked();
    }
}
