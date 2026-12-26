#pragma once

#include <cstdint>
#include <string>

namespace GLframework { struct AppRuntimeContext; }

namespace GL_RUNTIME
{
    struct FrameExtras;
    class RuntimeEditorLifecycleState;

    // M0 replay uses the existing document loader, World, edit writer and
    // VfxSession. Its data is fixture-only and never used for ordinary scenes.
    class RuntimeFrameBaselineReplay
    {
    public:
        static bool writeFixture(const std::string& fixture, const std::string& path);
        static bool prepare(GLframework::AppRuntimeContext& context,
            const std::string& fixture, RuntimeEditorLifecycleState* editorState);
        static bool active();
        static bool advance(GLframework::AppRuntimeContext& context, unsigned int frameId, bool pipelined = false);
        static const FrameExtras* extras(std::uint64_t renderFrameId);
        static bool report(GLframework::AppRuntimeContext& context, unsigned int frameId);
        static void reset();
   };
}
