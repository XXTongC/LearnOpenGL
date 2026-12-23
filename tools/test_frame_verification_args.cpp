#include "application/RuntimeFramePipelineVerification.h"

#include <initializer_list>
#include <iostream>
#include <string>
#include <vector>

namespace
{
    GL_RUNTIME::FrameVerificationRequest parse(std::initializer_list<std::string> arguments)
    {
        std::vector<std::string> values{ "text2" };
        values.insert(values.end(), arguments);
        std::vector<char*> argv;
        for (auto& value : values)
            argv.push_back(value.data());
        return GL_RUNTIME::RuntimeFramePipelineVerification::parse(
            static_cast<int>(argv.size()), argv.data());
    }
}

int main()
{
    using GL_RUNTIME::RuntimeFramePipelineVerification;
    const auto valid = parse({ "--verify-frame-pipeline=baseline", "--frame-run-id=oracle-1",
        "--frame-baseline-fixture=solar", "--render-execution=single" });
    if (!valid.valid || !valid.active || valid.runId != "oracle-1"
        || std::string(RuntimeFramePipelineVerification::legacyMode(valid)) != "--verify-solar-system-belt-timing")
        return 1;
    const auto legacy = parse({ "--verify-vfx-core", "--project=." });
    if (!legacy.valid || legacy.active || RuntimeFramePipelineVerification::legacyMode(legacy))
        return 2;
    const auto defaults = parse({ "--verify-frame-pipeline=baseline", "--frame-run-id=x" });
    if (!defaults.valid || defaults.fixture != "solar")
        return 3;
    for (const char* fixture : { "editor", "pressure" })
    {
        const auto request = parse({ "--verify-frame-pipeline=baseline", "--frame-run-id=generic",
            std::string("--frame-baseline-fixture=") + fixture });
        if (!request.valid || request.fixture != fixture || RuntimeFramePipelineVerification::legacyMode(request))
            return 5;
    }
    for (const auto& arguments : {
        std::initializer_list<std::string>{ "--verify-frame-pipeline=baseline" },
        { "--verify-frame-pipeline=baseline", "--frame-run-id=x", "--frame-run-id=y" },
        { "--verify-frame-pipeline=baseline", "--frame-run-id=../x" },
        { "--verify-frame-pipeline=baseline", "--frame-run-id=x", "--verify-vfx-core" },
        { "--verify-frame-pipeline=baseline", "--frame-run-id=x", "--frame-baseline-fixture=other" },
        { "--verify-frame-pipeline=baseline", "--frame-run-id=x", "--verify-frame-pipeline=baseline" },
        { "--verify-frame-pipeline=trace", "--frame-run-id=x" },
        { "--verify-frame-pipeline" },
        { "--frame-run-id=x" },
        { "--render-execution=threaded" },
        { "--render-sampling=smooth" },
        { "--frame-trace=gpu" },
        { "--render-execution=single", "--render-execution=single" }
    })
    {
        if (parse(arguments).valid)
            return 4;
    }
    std::cout << "Frame argument tests passed (5 valid, 13 rejected)\n";
    return 0;
}
