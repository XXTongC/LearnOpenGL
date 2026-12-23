#include "RuntimeFramePipelineVerification.h"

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
        FrameVerificationRequest current;
        std::vector<FrameBoundary> boundaries;
        bool workloadOk = true;
        bool capturedOk = false;
        bool finished = false;

        Ns nowNs()
        {
            return std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
        }
    }

    FrameVerificationRequest RuntimeFramePipelineVerification::parse(int argc, char** argv)
    {
        FrameVerificationRequest result;
        unsigned int modes = 0, ids = 0, fixtures = 0, executions = 0, samplings = 0, traces = 0;
        bool otherVerification = false;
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
                if (arg != "--verify-frame-pipeline=baseline")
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
                if (arg != "--frame-trace=off")
                    result.error = "Frame tracing is not implemented";
            }
            else if (arg.starts_with("--verify-") && !arg.starts_with("--verify-frame-limit="))
            {
                otherVerification = true;
            }
        }
        if (modes > 1 || ids > 1 || fixtures > 1 || executions > 1 || samplings > 1 || traces > 1)
            result.error = "Duplicate frame option";
        if (!result.active && (ids || fixtures))
            result.error = "Frame identity and fixture require a frame verification mode";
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
        }
        result.valid = result.error.empty();
        return result;
    }

    const char* RuntimeFramePipelineVerification::legacyMode(const FrameVerificationRequest& request)
    {
        return request.active && request.valid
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
        std::cout << "FrameRun runId=" << request.runId << " execution=single\n";
        std::cout << "FrameConfig requested=single effective=single sampling=exact trace=off"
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

    void RuntimeFramePipelineVerification::onFrameBegin(unsigned int frameId)
    {
        if (!active()) return;
        if (frameId != boundaries.size() + 1)
            workloadOk = false;
        boundaries.push_back({ frameId, nowNs() });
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
        boundaries.back().drawDoneNs = nowNs();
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
        std::cout << "FrameCheck id=T01 case=manifest execution=single passed="
                  << (workloadOk ? "yes" : "no") << '\n';
        return workloadOk;
    }
}
