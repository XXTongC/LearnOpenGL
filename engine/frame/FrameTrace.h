#pragma once

#include "FrameTypes.h"

#include <atomic>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace GL_FRAME
{
    // M1 has a single camera view; multi-view frames arrive in M4 and use
    // viewId 2, 3, ... while sharing the frame's runtime frameId.
    inline constexpr Id kMainViewId = 1;

    enum class TraceMode { Off, Cpu, Gpu };
    enum class TraceStage
    {
        Poll, AcquireWait, InputBatch, World, Extract, Publish, ConsumeWait,
        Prepare, Encode, Execute, PageWait, UI, Capture, Swap, Receipt
    };
    enum class GpuStatus { Pending, Ready, Missing };

    struct TraceSpan
    {
        std::string runId;
        Id frameId{ 0 };
        Id viewId{ 0 };
        TraceStage stage{ TraceStage::Poll };
        std::string thread;
        Ns beginNs{ 0 };
        Ns endNs{ 0 };
        std::string waitReason;
        std::optional<Ns> displayTimeNs{};
    };

    struct GpuSample
    {
        std::string runId;
        Id frameId{ 0 };
        Id viewId{ 0 };
        std::string pass;
        std::uint64_t durationNs{ 0 };
        GpuStatus status{ GpuStatus::Pending };
        std::string reason;
        Id readAtFrame{ 0 };
    };

    struct TraceFrame
    {
        Id frameId{ 0 };
        std::vector<TraceSpan> spans;
        std::vector<GpuSample> gpu;
    };

    struct TraceCounters
    {
        std::uint64_t unknown{ 0 };
        std::uint64_t duplicate{ 0 };
        std::uint64_t expired{ 0 };
        std::uint64_t invalid{ 0 };
        std::uint64_t runMismatch{ 0 };
        std::uint64_t pendingLimit{ 0 };
        std::uint64_t spanLimit{ 0 };
        std::uint64_t gpuLimit{ 0 };
        std::uint64_t frameEvictions{ 0 };
        std::uint64_t missingGpu{ 0 };
        std::uint64_t readyGpu{ 0 };
        std::uint64_t pendingGroups{ 0 };
        std::uint64_t exportErrors{ 0 };
        std::uint64_t unarchivedEvictions{ 0 };
    };

    // Capture records are bounded and all mutating calls synchronize internally.
    // Only the mode read takes a lock-free path when tracing is disabled.
    class FrameTrace
    {
    public:
        static constexpr std::size_t MaxFrames = 512;
        static constexpr std::size_t MaxPendingGroups = 8;
        static constexpr std::size_t MaxSpansPerFrame = 256;
        static constexpr std::size_t MaxGpuSamplesPerFrame = 128;

        static FrameTrace& instance();
        static Ns nowNs();

        void reset(std::string runId, TraceMode mode);
        TraceMode mode() const noexcept;
        std::string runId() const;
        // Runtime frame id of the frame currently being produced (0 when none).
        // Producers (GPU query pools) stamp their samples with this identity.
        Id currentFrameId() const noexcept;
        bool beginFrame(Id frameId);
        bool recordSpan(const TraceSpan& span);

        // Expect one query result before its producer submits the query.
        // Groups are (run, frame, view). A new group is limited to 8 pending groups.
        // Rejected capacity requests are explicitly marked missing if space permits.
        bool expectGpu(const GpuSample& pending);
        bool attachGpu(const GpuSample& sample);
        void closePendingGpu(std::string reason);

        std::optional<TraceFrame> find(Id frameId) const;
        TraceCounters counters() const;
        bool writeCsv(std::ostream& output) const;
        // Open before the first frame. Evictions are written out to the owned
        // archive. Close writes the remaining retained frames.
        bool openCsv(const std::filesystem::path& path);
        bool closeCsv();

    private:
        TraceFrame* locate(Id frameId);
        bool validateIdentity(const std::string& runId, Id frameId);
        TraceFrame* requireFrame(Id frameId);
        bool hasPendingGroup(const TraceFrame& frame, Id viewId) const;
        void markMissing(TraceFrame& frame, const std::string& reason);
        bool writeFrame(std::ostream& output, const TraceFrame& frame) const;
        bool closeCsvLocked();

        mutable std::mutex mMutex;
        std::atomic<TraceMode> mMode{ TraceMode::Off };
        std::atomic<Id> mCurrentFrameId{ 0 };
        std::string mRunId;
        std::deque<TraceFrame> mFrames;
        TraceCounters mCounters{};
        std::ofstream mCsv;
        bool mCsvFailed{ false };
    };
}
