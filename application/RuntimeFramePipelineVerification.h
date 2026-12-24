#pragma once

#include <cstdint>
#include <string>

namespace GL_RUNTIME
{
    struct FrameVerificationRequest
    {
        bool active{ false };
        bool valid{ true };
        std::string runId;
        std::string fixture;
        // C01: --verify-frame-pipeline=baseline|trace|time (M3 scene, M4 view).
        std::string mode{ "baseline" };
        // C01: --render-sampling=exact|smooth (default exact).
        std::string sampling{ "exact" };
        // C02 time verification: T04 | T05 | T06.
        std::string timeCase;
        // M3 scene verification: T07 | T08 | T09 (--frame-scene-case=).
        std::string sceneCase;
        // M4 view verification: T10 | T11 (--frame-view-case=).
        std::string viewCase;
// M5 RHI verification: T12 | T13 | T14 (--frame-rhi-case=).
std::string rhiCase;
        // M6 UI verification: T22 | T24 (--frame-ui-case=).
        std::string uiCase;
        // M7 queue verification: T15 | T16 (--frame-queue-case=).
        std::string queueCase;
        // M8 runtime verification: T17 | T21 (--frame-runtime-case=).
        std::string runtimeCase;
        // M9 editor verification: T18 | T19 | T20 (--frame-editor-case=).
        std::string editorCase;
        // M8/M9: --render-execution=single|threaded (default single; threaded is
        // only accepted by the dedicated runtime and editor verification modes).
        std::string execution{ "single" };
        // T06 outcome: impact | escape.
        std::string frameTimeOutcome{ "impact" };
        // C01: --frame-trace=off|cpu|gpu. "off" is the default; trace
        // verification (--verify-frame-pipeline=trace) requires cpu or gpu.
        std::string traceMode{ "off" };
        std::string error;
    };

    class RuntimeFramePipelineVerification
    {
    public:
        static FrameVerificationRequest parse(int argc, char** argv);
        static const char* legacyMode(const FrameVerificationRequest& request);
        static void begin(const FrameVerificationRequest& request);
        static bool active();
        static const std::string& fixture();
        // C01: trace state. traceEnabled() is true only while a trace
        // verification run is active; traceGpu() additionally requires gpu mode.
        static bool traceEnabled();
        static bool traceGpu();
        static const std::string& traceMode();
        // M2: sampling / time verification state.
        static bool smoothSampling();
        static const std::string& timeCase();
        static const std::string& timeOutcome();
        // T06: the scenario module reads the active verification request
        // (run id, sampling, outcome) through this accessor instead of
        // re-parsing the command line.
        static const FrameVerificationRequest& request();
        // M2: a time-case module reports its own FrameCheck result so finish()
        // can fold it into the run outcome without printing a duplicate line.
        static void reportTimeCaseResult(bool passed);
        // Poll/Swap are measured by the lifecycle loop (Application::pollEvents
        // and Application::swapBuffers are separate steps). onPoll stores the
        // poll interval until onFrameBegin opens the frame; onSwapSpan records
        // the swap interval of the frame whose swap just returned.
        static void onPoll(unsigned int frameId, std::int64_t beginNs, std::int64_t endNs);
        static void onSwapSpan(unsigned int frameId, std::int64_t beginNs, std::int64_t endNs, const char* waitReason);
        static void onFrameBegin(unsigned int frameId);
        static void onFrameRendered(unsigned int frameId, bool workloadValid);
        static void onSwap(unsigned int frameId);
        static bool finish(unsigned int expectedFrames);
        static void reportCapture(bool passed);
        // M6: result of the first-frame capture slot (T01/T02 first-back).
        static void reportFirstCapture(bool passed);
    };
}
