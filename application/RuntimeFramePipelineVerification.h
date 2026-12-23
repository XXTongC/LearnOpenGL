#pragma once

#include <string>

namespace GL_RUNTIME
{
    struct FrameVerificationRequest
    {
        bool active{ false };
        bool valid{ true };
        std::string runId;
        std::string fixture;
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
        static void onFrameBegin(unsigned int frameId);
        static void onFrameRendered(unsigned int frameId, bool workloadValid);
        static void onSwap(unsigned int frameId);
        static bool finish(unsigned int expectedFrames);
        static void reportCapture(bool passed);
    };
}
