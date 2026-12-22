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
        static void reportCapture(bool passed);
    };
}
