#include "RuntimeFramePipelineVerification.h"

#include "RuntimeFrameTimeVerification.h"
#include "RuntimeSolarSystemVerification.h"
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
        bool firstCaptureOk = false;
        bool firstCaptureExpected = false;
        bool finished = false;
        bool result = true;
        bool timeCaseOk = true;
        bool timeCaseReported = false;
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
        unsigned int timeCases = 0, outcomes = 0, sceneCases = 0, viewCases = 0, rhiCases = 0;
        unsigned int uiCases = 0, queueCases = 0, runtimeCases = 0, editorCases = 0;
        bool otherVerification = false;
        bool traceVerification = false;
        bool timeVerification = false;
        bool sceneVerification = false;
        bool viewVerification = false;
        bool rhiVerification = false;
        bool uiVerification = false;
        bool queueVerification = false;
        bool runtimeVerification = false;
        bool editorVerification = false;
        for (int index = 1; index < argc; ++index)
        {
            const std::string_view arg(argv[index]);
            if (arg == "--verify-frame-pipeline" || arg == "--frame-run-id"
                || arg == "--frame-baseline-fixture" || arg == "--render-execution"
                || arg == "--render-sampling" || arg == "--frame-trace"
                || arg == "--frame-time-case" || arg == "--frame-time-outcome"
                || arg == "--frame-scene-case" || arg == "--frame-view-case"
                || arg == "--frame-rhi-case" || arg == "--frame-ui-case"
                || arg == "--frame-queue-case"
                || arg == "--frame-runtime-case"
                || arg == "--frame-editor-case")
            {
                result.error = "Frame option requires a value";
                continue;
            }
            if (arg.starts_with("--verify-frame-pipeline="))
            {
                result.active = true;
                ++modes;
                if (arg == "--verify-frame-pipeline=baseline" || arg == "--verify-frame-pipeline=production")
                {
                    traceVerification = false;
                    timeVerification = false;
                    sceneVerification = false;
                    viewVerification = false;
                    rhiVerification = false;
                    uiVerification = false;
                    queueVerification = false;
                    runtimeVerification = false;
                    editorVerification = false;
                    result.mode = arg == "--verify-frame-pipeline=production" ? "production" : "baseline";
                }
                else if (arg == "--verify-frame-pipeline=trace")
                {
                    traceVerification = true;
                    timeVerification = false;
                    sceneVerification = false;
                    viewVerification = false;
                    rhiVerification = false;
                    uiVerification = false;
                    queueVerification = false;
                    runtimeVerification = false;
                    editorVerification = false;
                    result.mode = "trace";
                }
                else if (arg == "--verify-frame-pipeline=time")
                {
                    traceVerification = false;
                    timeVerification = true;
                    sceneVerification = false;
                    viewVerification = false;
                    rhiVerification = false;
                    uiVerification = false;
                    queueVerification = false;
                    runtimeVerification = false;
                    editorVerification = false;
                    result.mode = "time";
                }
                else if (arg == "--verify-frame-pipeline=scene")
                {
                    traceVerification = false;
                    timeVerification = false;
                    sceneVerification = true;
                    viewVerification = false;
                    rhiVerification = false;
                    uiVerification = false;
                    queueVerification = false;
                    runtimeVerification = false;
                    editorVerification = false;
                    result.mode = "scene";
                }
                else if (arg == "--verify-frame-pipeline=view")
                {
                    traceVerification = false;
                    timeVerification = false;
                    sceneVerification = false;
                    viewVerification = true;
                    rhiVerification = false;
                    uiVerification = false;
                    queueVerification = false;
                    runtimeVerification = false;
                    editorVerification = false;
                    result.mode = "view";
                }
                else if (arg == "--verify-frame-pipeline=rhi")
                {
                    traceVerification = false;
                    timeVerification = false;
                    sceneVerification = false;
                    viewVerification = false;
                    rhiVerification = true;
                    uiVerification = false;
                    queueVerification = false;
                    runtimeVerification = false;
                    editorVerification = false;
                    result.mode = "rhi";
                }
                else if (arg == "--verify-frame-pipeline=ui")
                {
                    traceVerification = false;
                    timeVerification = false;
                    sceneVerification = false;
                    viewVerification = false;
                    rhiVerification = false;
                    uiVerification = true;
                    queueVerification = false;
                    runtimeVerification = false;
                    editorVerification = false;
                    result.mode = "ui";
                }
                else if (arg == "--verify-frame-pipeline=queue")
                {
                    traceVerification = false;
                    timeVerification = false;
                    sceneVerification = false;
                    viewVerification = false;
                    rhiVerification = false;
                    uiVerification = false;
                    queueVerification = true;
                    runtimeVerification = false;
                    editorVerification = false;
                    result.mode = "queue";
                }
                else if (arg == "--verify-frame-pipeline=runtime")
                {
                    traceVerification = false;
                    timeVerification = false;
                    sceneVerification = false;
                    viewVerification = false;
                    rhiVerification = false;
                    uiVerification = false;
                    queueVerification = false;
                    runtimeVerification = true;
                    editorVerification = false;
                    result.mode = "runtime";
                }
                else if (arg == "--verify-frame-pipeline=editor")
                {
                    traceVerification = false;
                    timeVerification = false;
                    sceneVerification = false;
                    viewVerification = false;
                    rhiVerification = false;
                    uiVerification = false;
                    queueVerification = false;
                    runtimeVerification = false;
                    editorVerification = true;
                    result.mode = "editor";
                }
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
                const std::string_view execution = arg.substr(19);
                if (execution == "single" || execution == "threaded")
                    result.execution = std::string(execution);
                else
                    result.error = "Unsupported render execution mode";
            }
            else if (arg.starts_with("--render-sampling="))
            {
                ++samplings;
                const std::string_view sampling = arg.substr(18);
                if (sampling == "exact" || sampling == "smooth")
                    result.sampling = std::string(sampling);
                else
                    result.error = "Unsupported render sampling mode";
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
            else if (arg.starts_with("--frame-time-case="))
            {
                ++timeCases;
                result.timeCase = std::string(arg.substr(18));
            }
            else if (arg.starts_with("--frame-time-outcome="))
            {
                ++outcomes;
                result.frameTimeOutcome = std::string(arg.substr(21));
            }
            else if (arg.starts_with("--frame-scene-case="))
            {
                ++sceneCases;
                result.sceneCase = std::string(arg.substr(19));
            }
            else if (arg.starts_with("--frame-view-case="))
            {
                ++viewCases;
                result.viewCase = std::string(arg.substr(18));
            }
            else if (arg.starts_with("--frame-rhi-case="))
            {
                ++rhiCases;
                result.rhiCase = std::string(arg.substr(17));
            }
            else if (arg.starts_with("--frame-ui-case="))
            {
                ++uiCases;
                result.uiCase = std::string(arg.substr(16));
            }
            else if (arg.starts_with("--frame-queue-case="))
            {
                ++queueCases;
                result.queueCase = std::string(arg.substr(19));
            }
            else if (arg.starts_with("--frame-runtime-case="))
            {
                ++runtimeCases;
                result.runtimeCase = std::string(arg.substr(21));
            }
            else if (arg.starts_with("--frame-editor-case="))
            {
                ++editorCases;
                result.editorCase = std::string(arg.substr(20));
            }
            else if (arg.starts_with("--verify-") && !arg.starts_with("--verify-frame-limit="))
            {
                otherVerification = true;
            }
        }
        if (modes > 1 || ids > 1 || fixtures > 1 || executions > 1 || samplings > 1 || traces > 1
            || timeCases > 1 || outcomes > 1 || sceneCases > 1 || viewCases > 1 || rhiCases > 1 || uiCases > 1
            || queueCases > 1 || runtimeCases > 1 || editorCases > 1)
            result.error = "Duplicate frame option";
        if (!result.active && result.execution == "threaded" && otherVerification)
            result.error = "Unsupported: legacy verification requires --render-execution=single";
        if (!result.active && (ids || fixtures || (traces && result.traceMode != "off") || timeCases || outcomes || sceneCases || viewCases || rhiCases || uiCases || queueCases || runtimeCases || editorCases))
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
            if (runtimeCases != 0 && !runtimeVerification)
                result.error = "Frame runtime case requires --verify-frame-pipeline=runtime";
            if (editorCases != 0 && !editorVerification)
                result.error = "Frame editor case requires --verify-frame-pipeline=editor";
            if (result.execution == "threaded" && !runtimeVerification && !editorVerification && result.mode != "production")
                result.error = "Threaded execution is only supported by --verify-frame-pipeline=runtime, editor or production";
            if (timeVerification)
            {
                if (result.traceMode != "off")
                    result.error = "Frame trace requires --verify-frame-pipeline=trace";
                if (viewCases != 0)
                    result.error = "Frame view case requires --verify-frame-pipeline=view";
                if (rhiCases != 0)
                    result.error = "Frame RHI case requires --verify-frame-pipeline=rhi";
                if (uiCases != 0)
                    result.error = "Frame UI case requires --verify-frame-pipeline=ui";
                if (queueCases != 0)
                    result.error = "Frame queue case requires --verify-frame-pipeline=queue";
                if (timeCases != 1 || (result.timeCase != "T04" && result.timeCase != "T05" && result.timeCase != "T06"))
                    result.error = "Time verification requires --frame-time-case=T04, T05 or T06";
                if (result.timeCase == "T06")
                {
                    if (result.fixture != "solar")
                        result.error = "T06 requires the solar fixture";
                    if (result.frameTimeOutcome != "impact" && result.frameTimeOutcome != "escape")
                        result.error = "Unsupported frame time outcome";
                }
                else if (outcomes != 0)
                {
                    result.error = "Frame time outcome requires --frame-time-case=T06";
                }
            }
            else if (sceneVerification)
            {
                if (result.traceMode != "off")
                    result.error = "Frame trace requires --verify-frame-pipeline=trace";
                if (timeCases != 0 || outcomes != 0)
                    result.error = "Frame time case requires --verify-frame-pipeline=time";
                if (viewCases != 0)
                    result.error = "Frame view case requires --verify-frame-pipeline=view";
                if (rhiCases != 0)
                    result.error = "Frame RHI case requires --verify-frame-pipeline=rhi";
                if (uiCases != 0)
                    result.error = "Frame UI case requires --verify-frame-pipeline=ui";
                if (queueCases != 0)
                    result.error = "Frame queue case requires --verify-frame-pipeline=queue";
                if (sceneCases != 1 || (result.sceneCase != "T07" && result.sceneCase != "T08" && result.sceneCase != "T09"))
                    result.error = "Scene verification requires --frame-scene-case=T07, T08 or T09";
            }
            else if (viewVerification)
            {
                if (result.traceMode != "off")
                    result.error = "Frame trace requires --verify-frame-pipeline=trace";
                if (timeCases != 0 || outcomes != 0)
                    result.error = "Frame time case requires --verify-frame-pipeline=time";
                if (sceneCases != 0)
                    result.error = "Frame scene case requires --verify-frame-pipeline=scene";
                if (rhiCases != 0)
                    result.error = "Frame RHI case requires --verify-frame-pipeline=rhi";
                if (uiCases != 0)
                    result.error = "Frame UI case requires --verify-frame-pipeline=ui";
                if (queueCases != 0)
                    result.error = "Frame queue case requires --verify-frame-pipeline=queue";
                if (viewCases != 1 || (result.viewCase != "T10" && result.viewCase != "T11"))
                    result.error = "View verification requires --frame-view-case=T10 or T11";
            }
            else if (rhiVerification)
            {
                if (result.traceMode != "off")
                    result.error = "Frame trace requires --verify-frame-pipeline=trace";
                if (timeCases != 0 || outcomes != 0)
                    result.error = "Frame time case requires --verify-frame-pipeline=time";
                if (sceneCases != 0)
                    result.error = "Frame scene case requires --verify-frame-pipeline=scene";
                if (viewCases != 0)
                    result.error = "Frame view case requires --verify-frame-pipeline=view";
		if (rhiCases != 1 || (result.rhiCase != "T12" && result.rhiCase != "T13" && result.rhiCase != "T14"))
			result.error = "RHI verification requires --frame-rhi-case=T12, T13 or T14";
                if (uiCases != 0)
                    result.error = "Frame UI case requires --verify-frame-pipeline=ui";
                if (queueCases != 0)
                    result.error = "Frame queue case requires --verify-frame-pipeline=queue";
            }
            else if (uiVerification)
            {
                if (result.traceMode != "off")
                    result.error = "Frame trace requires --verify-frame-pipeline=trace";
                if (timeCases != 0 || outcomes != 0)
                    result.error = "Frame time case requires --verify-frame-pipeline=time";
                if (sceneCases != 0)
                    result.error = "Frame scene case requires --verify-frame-pipeline=scene";
                if (viewCases != 0)
                    result.error = "Frame view case requires --verify-frame-pipeline=view";
                if (rhiCases != 0)
                    result.error = "Frame RHI case requires --verify-frame-pipeline=rhi";
                // M6: T22 (UI packet freeze/draw) and T24 (capture/write-fail).
                if (uiCases != 1 || (result.uiCase != "T22" && result.uiCase != "T24"))
                    result.error = "UI verification requires --frame-ui-case=T22 or T24";
            }
            else if (queueVerification)
            {
                if (result.traceMode != "off")
                    result.error = "Frame trace requires --verify-frame-pipeline=trace";
                if (timeCases != 0 || outcomes != 0)
                    result.error = "Frame time case requires --verify-frame-pipeline=time";
                if (sceneCases != 0)
                    result.error = "Frame scene case requires --verify-frame-pipeline=scene";
                if (viewCases != 0)
                    result.error = "Frame view case requires --verify-frame-pipeline=view";
                if (rhiCases != 0)
                    result.error = "Frame RHI case requires --verify-frame-pipeline=rhi";
                if (uiCases != 0)
                    result.error = "Frame UI case requires --verify-frame-pipeline=ui";
                // M7: T15 (bounded exchange: capacity, lease, control, stop,
                // consumer failure) and T16 (fifo ordering and receipt gap),
                // pure CPU scenarios driven before the engine starts.
                if (queueCases != 1 || (result.queueCase != "T15" && result.queueCase != "T16"))
                    result.error = "Queue verification requires --frame-queue-case=T15 or T16";
            }
            else if (runtimeVerification)
            {
                if (result.traceMode != "off")
                    result.error = "Frame trace requires --verify-frame-pipeline=trace";
                if (timeCases != 0 || outcomes != 0)
                    result.error = "Frame time case requires --verify-frame-pipeline=time";
                if (sceneCases != 0)
                    result.error = "Frame scene case requires --verify-frame-pipeline=scene";
                if (viewCases != 0)
                    result.error = "Frame view case requires --verify-frame-pipeline=view";
                if (rhiCases != 0)
                    result.error = "Frame RHI case requires --verify-frame-pipeline=rhi";
                if (uiCases != 0)
                    result.error = "Frame UI case requires --verify-frame-pipeline=ui";
                if (queueCases != 0)
                    result.error = "Frame queue case requires --verify-frame-pipeline=queue";
                // M8: T17 (device handshake, lifecycle, shutdown) and T21
                // (resize, lost surface, capture chain); dedicated runtime only.
                if (runtimeCases != 1 || (result.runtimeCase != "T17" && result.runtimeCase != "T21"))
                    result.error = "Runtime verification requires --frame-runtime-case=T17 or T21";
            }
            else if (editorVerification)
            {
                if (result.traceMode != "off")
                    result.error = "Frame trace requires --verify-frame-pipeline=trace";
                if (timeCases != 0 || outcomes != 0)
                    result.error = "Frame time case requires --verify-frame-pipeline=time";
                if (sceneCases != 0)
                    result.error = "Frame scene case requires --verify-frame-pipeline=scene";
                if (viewCases != 0)
                    result.error = "Frame view case requires --verify-frame-pipeline=view";
                if (rhiCases != 0)
                    result.error = "Frame RHI case requires --verify-frame-pipeline=rhi";
                if (uiCases != 0)
                    result.error = "Frame UI case requires --verify-frame-pipeline=ui";
                if (queueCases != 0)
                    result.error = "Frame queue case requires --verify-frame-pipeline=queue";
                if (runtimeCases != 0)
                    result.error = "Frame runtime case requires --verify-frame-pipeline=runtime";
                // M9: T18 (frozen pick and gesture ticket), T19 (reload
                // transaction and generation gates), T20 (preview and
                // rollback); pure CPU scenarios driven before the engine starts.
                if (editorCases != 1 || (result.editorCase != "T18" && result.editorCase != "T19" && result.editorCase != "T20"))
                    result.error = "Editor verification requires --frame-editor-case=T18, T19 or T20";
            }
            else
            {
                if (timeCases != 0 || outcomes != 0)
                    result.error = "Frame time case requires --verify-frame-pipeline=time";
                if (sceneCases != 0)
                    result.error = "Frame scene case requires --verify-frame-pipeline=scene";
                if (viewCases != 0)
                    result.error = "Frame view case requires --verify-frame-pipeline=view";
                if (rhiCases != 0)
                    result.error = "Frame RHI case requires --verify-frame-pipeline=rhi";
                if (uiCases != 0)
                    result.error = "Frame UI case requires --verify-frame-pipeline=ui";
                if (queueCases != 0)
                    result.error = "Frame queue case requires --verify-frame-pipeline=queue";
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
        }
        result.valid = result.error.empty();
        return result;
    }

    const char* RuntimeFramePipelineVerification::legacyMode(const FrameVerificationRequest& request)
    {
        if (!request.active || !request.valid || request.mode == "time" || request.mode == "scene" || request.mode == "view" || request.mode == "rhi" || request.mode == "ui" || request.mode == "queue" || request.mode == "runtime" || request.mode == "editor")
            return nullptr;
        return !traceModeActive(request.traceMode)
            && (request.fixture == "solar" || request.fixture == "solar-follow")
            ? "--verify-solar-system-belt-timing" : nullptr;
    }

    void RuntimeFramePipelineVerification::begin(const FrameVerificationRequest& request)
    {
        current = request;
        boundaries.clear();
        workloadOk = true;
        capturedOk = false;
        firstCaptureOk = false;
        finished = false;
        result = true;
        timeCaseOk = true;
        timeCaseReported = false;
        pendingPoll = {};
        hasPendingPoll = false;
        // M6: only baseline (T01) and cpu trace (T02) capture the first
        // produced frame; gpu trace (T03) and time cases never do.
        firstCaptureExpected = request.mode == "baseline"
            || (request.mode == "trace" && request.traceMode == "cpu");
        if (traceModeActive(request.traceMode))
        {
            GL_FRAME::FrameTrace& trace = GL_FRAME::FrameTrace::instance();
            trace.reset(request.runId, request.traceMode == "cpu"
                ? GL_FRAME::TraceMode::Cpu : GL_FRAME::TraceMode::Gpu);
            if (!trace.openCsv("out/frame-trace.csv"))
                workloadOk = false;
        }
        const char* execution = request.execution == "threaded" ? "threaded" : "single";
        const char* contextOwner = request.execution == "threaded" ? "render-thread" : "main";
        std::cout << "FrameRun runId=" << request.runId << " execution=" << execution << "\n";
        std::cout << "FrameConfig requested=" << execution << " effective=" << execution << " sampling=" << request.sampling
                  << " trace=" << request.traceMode
                  << " backend=OpenGL contextOwner=" << contextOwner << " fixture=" << request.fixture << '\n';
        if (request.mode == "time")
            RuntimeFrameTimeVerification::begin(request);
    }

    void RuntimeFramePipelineVerification::reportCapture(bool passed)
    {
        capturedOk = passed;
    }

    void RuntimeFramePipelineVerification::reportFirstCapture(bool passed)
    {
        firstCaptureOk = passed;
    }

    bool RuntimeFramePipelineVerification::smoothSampling()
    {
        return current.sampling == "smooth";
    }

    const std::string& RuntimeFramePipelineVerification::timeCase()
    {
        return current.timeCase;
    }

    const std::string& RuntimeFramePipelineVerification::timeOutcome()
    {
        return current.frameTimeOutcome;
    }

    const FrameVerificationRequest& RuntimeFramePipelineVerification::request()
    {
        return current;
    }

    void RuntimeFramePipelineVerification::reportTimeCaseResult(bool passed)
    {
        timeCaseOk = passed;
        timeCaseReported = true;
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
        if (finished) return result;
        finished = true;
        if (current.mode == "time")
        {
            // T04/T05 are pure CPU checks; T06 drives the solar scenario and
            // reports its own FrameCheck through reportTimeCaseResult().
            bool timeOk = RuntimeFrameTimeVerification::finish(expectedFrames);
            if (current.timeCase == "T06")
            {
                const bool scenarioOk = RuntimeSolarSystemVerification::finishFrameTimeScenario();
                timeOk = timeOk && scenarioOk && timeCaseOk;
            }
            result = timeOk && workloadOk;
            return result;
        }
        workloadOk &= capturedOk && (firstCaptureOk || !firstCaptureExpected)
            && boundaries.size() == expectedFrames;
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
            result = workloadOk;
            return result;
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
            // T02/first-back (M6): the first produced frame is captured from
            // the back buffer before the swap that presents that same frame.
            bool firstBackOk = false;
            if (const auto first = trace.find(1))
            {
                bool hasCapture = false, hasSwap = false;
                Ns captureEnd = 0, swapBegin = 0;
                std::string swapReason;
                for (const auto& span : first->spans)
                {
                    if (span.stage == GL_FRAME::TraceStage::Capture) { hasCapture = true; captureEnd = span.endNs; }
                    if (span.stage == GL_FRAME::TraceStage::Swap) { hasSwap = true; swapBegin = span.beginNs; swapReason = span.waitReason; }
                }
                firstBackOk = hasCapture && hasSwap && swapReason == "presents-first-frame"
                    && captureEnd <= swapBegin && firstCaptureOk;
            }
            std::cout << "FrameSubcheck id=T02 sub=first-back passed=" << (firstBackOk ? "yes" : "no") << '\n';
            std::cout << "FrameSubcheck id=T02 sub=last-back passed=" << (lastBackOk ? "yes" : "no") << '\n';
            subOk = firstBackOk && lastBackOk;
        }
        const bool passed = workloadOk && traceOk && subOk;
        std::cout << "FrameCheck id=" << (current.traceMode == "gpu" ? "T03" : "T02")
                  << " case=trace execution=single passed=" << (passed ? "yes" : "no") << '\n';
        result = passed;
        return result;
    }
}
