#include "RuntimeFramePipelineVerification.h"

#include "../engine/frame/FrameTrace.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <string_view>
#include <vector>

namespace GL_RUNTIME
{
    namespace
    {
        using Ns = std::int64_t;
        struct FrameBoundary
        {
            unsigned int frameId;
            Ns beginNs;
            Ns drawDoneNs{ 0 };
            Ns swapReturnedNs{ 0 };
        };
        struct PendingPoll
        {
            unsigned int frameId{ 0 };
            Ns beginNs{ 0 };
            Ns endNs{ 0 };
        };
        FrameVerificationRequest current;
        std::vector<FrameBoundary> boundaries;
        bool workloadOk = true;
        bool capturedOk = false;
        bool finished = false;
        PendingPoll pendingPoll{};
        bool hasPendingPoll = false;

        Ns nowNs()
        {
            return std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
        }

        bool traceModeActive(const std::string& mode)
        {
            return mode == "cpu" || mode == "gpu";
        }
    }

    FrameVerificationRequest RuntimeFramePipelineVerification::parse(int argc, char** argv)
    {
        FrameVerificationRequest result;
        unsigned int modes = 0, ids = 0, fixtures = 0, executions = 0, samplings = 0, traces = 0;
        bool otherVerification = false;
        bool traceVerification = false;
        for (int index = 1; index < argc; ++index)
        {
            const std::string_view arg(argv[index]);
            if (arg == "--verify-frame-pipeline" || arg == "--frame-run-id"
                || arg == "--frame-baseline-fixture" || arg == "--render-execution"
                || arg == "--render-sampling" || arg == "--frame-trace")
            {
                result.error = "Frame option requires a value";
                continue;
            }
            if (arg.starts_with("--verify-frame-pipeline="))
            {
                result.active = true;
                ++modes;
                if (arg == "--verify-frame-pipeline=baseline")
                    traceVerification = false;
                else if (arg == "--verify-frame-pipeline=trace")
                    traceVerification = true;
                else
                    result.error = "Unsupported frame verification mode";
            }
            else if (arg.starts_with("--frame-run-id="))
            {
                ++ids;
                result.runId = arg.substr(15);
            }
            else if (arg.starts_with("--frame-baseline-fixture="))
            {
                ++fixtures;
                result.fixture = arg.substr(25);
            }
            else if (arg.starts_with("--render-execution="))
            {
                ++executions;
                if (arg != "--render-execution=single")
                    result.error = "Only single execution is currently supported";
            }
            else if (arg.starts_with("--render-sampling="))
            {
                ++samplings;
                if (arg != "--render-sampling=exact")
                    result.error = "Only exact sampling is currently supported";
            }
            else if (arg.starts_with("--frame-trace="))
            {
                ++traces;
                const std::string_view mode = arg.substr(14);
                if (mode == "off" || mode == "cpu" || mode == "gpu")
                    result.traceMode = std::string(mode);
                else
                    result.error = "Unsupported frame trace mode";
            }
            else if (arg.starts_with("--verify-") && !arg.starts_with("--verify-frame-limit="))
            {
                otherVerification = true;
            }
        }
        if (modes > 1 || ids > 1 || fixtures > 1 || executions > 1 || samplings > 1 || traces > 1)
            result.error = "Duplicate frame option";
        if (!result.active && (ids || fixtures || (traces && result.traceMode != "off")))
            result.error = "Frame identity, fixture and trace require a frame verification mode";
        if (result.active)
        {
            const auto safeId = [](char ch) {
                return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z')
                    || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_';
            };
            if (ids != 1 || result.runId.empty() || result.runId.size() > 64
                || !std::all_of(result.runId.begin(), result.runId.end(), safeId))
                result.error = "Invalid or missing frame run ID";
            if (otherVerification)
                result.error = "Frame verification conflicts with an existing verification mode";
            if (fixtures == 0)
                result.fixture = "solar";
            if (result.fixture != "solar" && result.fixture != "solar-follow"
                && result.fixture != "editor" && result.fixture != "pressure")
                result.error = "Unsupported baseline fixture";
            if (traceVerification)
            {
                if (!traceModeActive(result.traceMode))
                    result.error = "Trace verification requires --frame-trace=cpu or gpu";
                if (result.fixture != "editor" && result.fixture != "pressure")
                    result.error = "Trace verification requires the editor or pressure fixture";
            }
            else if (result.traceMode != "off")
            {
                result.error = "Frame trace requires --verify-frame-pipeline=trace";
            }
        }
        result.valid = result.error.empty();
        return result;
    }

    const char* RuntimeFramePipelineVerification::legacyMode(const FrameVerificationRequest& request)
    {
        return request.active && request.valid && !traceModeActive(request.traceMode)
            && (request.fixture == "solar" || request.fixture == "solar-follow")
            ? "--verify-solar-system-belt-timing" : nullptr;
    }

    void RuntimeFramePipelineVerification::begin(const FrameVerificationRequest& request)
    {
        current = request;
        boundaries.clear();
        workloadOk = true;
        capturedOk = false;
        finished = false;
        pendingPoll = {};
        hasPendingPoll = false;
        if (traceModeActive(request.traceMode))
        {
            GL_FRAME::FrameTrace& trace = GL_FRAME::FrameTrace::instance();
            trace.reset(request.runId, request.traceMode == "cpu"
                ? GL_FRAME::TraceMode::Cpu : GL_FRAME::TraceMode::Gpu);
            if (!trace.openCsv("out/frame-trace.csv"))
                workloadOk = false;
        }
        std::cout << "FrameRun runId=" << request.runId << " execution=single\n";
        std::cout << "FrameConfig requested=single effective=single sampling=exact trace=" << request.traceMode
                  << " backend=OpenGL contextOwner=main fixture=" << request.fixture << '\n';
    }

    void RuntimeFramePipelineVerification::reportCapture(bool passed)
    {
        capturedOk = passed;
    }

    bool RuntimeFramePipelineVerification::active()
    {
        return current.active && current.valid;
    }

    const std::string& RuntimeFramePipelineVerification::fixture()
    {
        return current.fixture;
    }

    bool RuntimeFramePipelineVerification::traceEnabled()
    {
        return active() && traceModeActive(current.traceMode);
    }

    bool RuntimeFramePipelineVerification::traceGpu()
    {
        return active() && current.traceMode == "gpu";
    }

    const std::string& RuntimeFramePipelineVerification::traceMode()
    {
        return current.traceMode;
    }

    void RuntimeFramePipelineVerification::onPoll(unsigned int frameId, std::int64_t beginNs, std::int64_t endNs)
    {
        if (!traceEnabled() || frameId == 0)
            return;
        pendingPoll = { frameId, beginNs, endNs };
        hasPendingPoll = true;
    }

    void RuntimeFramePipelineVerification::onSwapSpan(
        unsigned int frameId,
        std::int64_t beginNs,
        std::int64_t endNs,
        const char* waitReason
    )
    {
        if (!traceEnabled() || frameId == 0)
            return;
        GL_FRAME::FrameTrace& trace = GL_FRAME::FrameTrace::instance();
        GL_FRAME::TraceSpan span;
        span.runId = trace.runId();
        span.frameId = frameId;
        span.viewId = GL_FRAME::kMainViewId;
        span.stage = GL_FRAME::TraceStage::Swap;
        span.thread = "main";
        span.beginNs = beginNs;
        span.endNs = endNs;
        span.waitReason = waitReason != nullptr ? waitReason : "";
        // Without a flip-token proof the swap interval only says the swap call
        // returned; the displayed frame is the frame that was just drawn.
        span.displayTimeNs = endNs;
        if (!trace.recordSpan(span))
            workloadOk = false;
    }

    void RuntimeFramePipelineVerification::onFrameBegin(unsigned int frameId)
    {
        if (!active()) return;
        if (frameId != boundaries.size() + 1)
            workloadOk = false;
        boundaries.push_back({ frameId, nowNs() });
        if (traceEnabled())
        {
            GL_FRAME::FrameTrace& trace = GL_FRAME::FrameTrace::instance();
            if (!trace.beginFrame(frameId))
                workloadOk = false;
            if (hasPendingPoll && pendingPoll.frameId == frameId)
            {
                GL_FRAME::TraceSpan span;
                span.runId = trace.runId();
                span.frameId = frameId;
                span.viewId = GL_FRAME::kMainViewId;
                span.stage = GL_FRAME::TraceStage::Poll;
                span.thread = "main";
                span.beginNs = pendingPoll.beginNs;
                span.endNs = pendingPoll.endNs;
                if (!trace.recordSpan(span))
                    workloadOk = false;
                hasPendingPoll = false;
            }
        }
    }

    void RuntimeFramePipelineVerification::onFrameRendered(unsigned int frameId, bool valid)
    {
        if (!active()) return;
        if (boundaries.empty() || boundaries.back().frameId != frameId)
        {
            workloadOk = false;
            return;
        }
        workloadOk &= valid;
        const Ns drawDone = nowNs();
        boundaries.back().drawDoneNs = drawDone;
        if (traceEnabled())
        {
            GL_FRAME::FrameTrace& trace = GL_FRAME::FrameTrace::instance();
            GL_FRAME::TraceSpan span;
            span.runId = trace.runId();
            span.frameId = frameId;
            span.viewId = GL_FRAME::kMainViewId;
            span.stage = GL_FRAME::TraceStage::Receipt;
            span.thread = "main";
            span.beginNs = drawDone;
            span.endNs = nowNs();
            if (!trace.recordSpan(span))
                workloadOk = false;
        }
    }

    void RuntimeFramePipelineVerification::onSwap(unsigned int frameId)
    {
        if (!active() || frameId == 0) return;
        if (boundaries.empty() || boundaries.back().frameId != frameId
            || boundaries.back().swapReturnedNs != 0)
        {
            workloadOk = false;
            return;
        }
        boundaries.back().swapReturnedNs = nowNs();
    }

    bool RuntimeFramePipelineVerification::finish(unsigned int expectedFrames)
    {
        if (finished) return workloadOk;
        finished = true;
        workloadOk &= capturedOk && boundaries.size() == expectedFrames;
        std::ofstream csv("out/frame-boundaries.csv", std::ios::trunc);
        csv << "frameId,beginNs,drawDoneNs,swapReturnedNs,intervalNs\n";
        Ns previousSwap = 0;
        for (const auto& frame : boundaries)
        {
            workloadOk &= frame.drawDoneNs >= frame.beginNs && frame.swapReturnedNs >= frame.drawDoneNs
                && (previousSwap == 0 || frame.swapReturnedNs > previousSwap);
            csv << frame.frameId << ',' << frame.beginNs << ',' << frame.drawDoneNs << ','
                << frame.swapReturnedNs << ',';
            if (previousSwap != 0) csv << frame.swapReturnedNs - previousSwap;
            csv << '\n';
            previousSwap = frame.swapReturnedNs;
        }
        csv.close();
        workloadOk &= !csv.fail();

        if (!traceEnabled())
        {
            std::cout << "FrameCheck id=T01 case=manifest execution=single passed="
                      << (workloadOk ? "yes" : "no") << '\n';
            return workloadOk;
        }

        GL_FRAME::FrameTrace& trace = GL_FRAME::FrameTrace::instance();
        const bool closed = trace.closeCsv();
        const GL_FRAME::TraceCounters counters = trace.counters();
        std::uint64_t spans = 0, gpu = 0, ready = 0, missing = 0, lateGpu = 0;
        bool gpuClockOk = true;
        for (unsigned int frameId = 1; frameId <= expectedFrames; ++frameId)
        {
            const auto frame = trace.find(frameId);
            if (!frame) continue;
            spans += frame->spans.size();
            for (const auto& sample : frame->gpu)
            {
                ++gpu;
                if (sample.status == GL_FRAME::GpuStatus::Ready)
                {
                    ++ready;
                    if (sample.readAtFrame > frameId) ++lateGpu;
                    if (sample.durationNs == 0 || sample.readAtFrame < frameId) gpuClockOk = false;
                }
                else if (sample.status == GL_FRAME::GpuStatus::Missing)
                {
                    ++missing;
                    if (sample.durationNs != 0) gpuClockOk = false;
                }
                else
                {
                    gpuClockOk = false;
                }
            }
        }
        std::uint64_t rows = 0;
        {
            std::ifstream input("out/frame-trace.csv");
            std::string line;
            bool header = true;
            while (std::getline(input, line))
            {
                if (header) { header = false; continue; }
                if (!line.empty()) ++rows;
            }
        }
        const bool traceOk = closed && trace.mode() != GL_FRAME::TraceMode::Off
            && counters.pendingGroups == 0 && counters.duplicate == 0 && counters.unknown == 0
            && counters.expired == 0 && counters.invalid == 0 && counters.runMismatch == 0
            && counters.pendingLimit == 0 && counters.spanLimit == 0 && counters.gpuLimit == 0
            && counters.frameEvictions == 0 && counters.exportErrors == 0 && counters.unarchivedEvictions == 0;
        std::cout << "FrameTrace runId=" << current.runId << " mode=" << current.traceMode
                  << " frames=" << expectedFrames << " spans=" << spans << " gpu=" << gpu
                  << " ready=" << ready << " missing=" << missing << " pending=" << counters.pendingGroups
                  << " duplicate=" << counters.duplicate << " unknown=" << counters.unknown
                  << " expired=" << counters.expired << " invalid=" << counters.invalid
                  << " runMismatch=" << counters.runMismatch << " pendingLimit=" << counters.pendingLimit
                  << " spanLimit=" << counters.spanLimit << " gpuLimit=" << counters.gpuLimit
                  << " frameEvictions=" << counters.frameEvictions << " exportErrors=" << counters.exportErrors << '\n';
        std::cout << "FrameTraceExport path=out/frame-trace.csv ok=" << (closed ? "yes" : "no")
                  << " rows=" << rows << '\n';

        bool subOk = true;
        if (current.traceMode == "gpu")
        {
            // T03/mixed-clock: a Ready GPU sample read back on a later CPU frame
            // keeps its source frame id; Missing samples carry no duration.
            const bool mixedClockOk = lateGpu > 0 && gpuClockOk;
            std::cout << "FrameSubcheck id=T03 sub=mixed-clock passed=" << (mixedClockOk ? "yes" : "no") << '\n';
            subOk = mixedClockOk;
        }
        else
        {
            // T02/last-back: the last frame is captured from the back buffer
            // before the swap that presents it; the swap carries the final frame.
            bool lastBackOk = false;
            if (const auto last = trace.find(expectedFrames))
            {
                bool hasCapture = false, hasSwap = false;
                Ns captureEnd = 0, swapBegin = 0;
                std::string swapReason;
                for (const auto& span : last->spans)
                {
                    if (span.stage == GL_FRAME::TraceStage::Capture) { hasCapture = true; captureEnd = span.endNs; }
                    if (span.stage == GL_FRAME::TraceStage::Swap) { hasSwap = true; swapBegin = span.beginNs; swapReason = span.waitReason; }
                }
                lastBackOk = hasCapture && hasSwap && swapReason == "presents-final-frame"
                    && captureEnd <= swapBegin && capturedOk;
            }
            std::cout << "FrameSubcheck id=T02 sub=last-back passed=" << (lastBackOk ? "yes" : "no") << '\n';
            subOk = lastBackOk;
        }
        const bool passed = workloadOk && traceOk && subOk;
        std::cout << "FrameCheck id=" << (current.traceMode == "gpu" ? "T03" : "T02")
                  << " case=trace execution=single passed=" << (passed ? "yes" : "no") << '\n';
        return passed;
    }
}
