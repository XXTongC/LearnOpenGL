#pragma once

#include "RuntimeGuiHostTypes.h"
#include "../renderer/rhi/gl/GlUiDraw.h"

// M6: UI split. The platform half (ImGui context, GLFW backend input, panel
// callbacks, ImGui::Render) and the owner half (GlUiDraw) are separate
// calls now so a later milestone can move the platform half to another
// thread without touching the produced data. In the synchronous mode both
// halves run on the owner thread.
namespace GL_RUNTIME
{
	class RuntimeGuiHost
	{
	public:
		// Platform thread. Creates the ImGui context, loads IniFilename=nullptr
		// when verification is active, installs the GLFW + OpenGL3 backends.
		static void initialize(const RuntimeGuiInitContext& context);

		// Platform thread. One UI frame without any GL call: NewFrame, panel
		// callbacks, trace badge, Render, then freezes ImGui's draw lists into
		// a self-contained UiPacket (application/RuntimeUiPacket.h).
		static RuntimeGuiFrameResult freezeFrame(const RuntimeGuiFrameContext& context);
		// The panel stage may edit the world. Finalizing ImGui draw data is
		// platform-only work that can overlap the owner's scene passes.
		static RuntimeGuiFrameResult buildPanels(const RuntimeGuiFrameContext& context);
		static RuntimeGuiFrameResult finishFrame(std::uint64_t frameId);

		// Owner thread. Draws one frozen packet through GlUiDraw into the
		// current framebuffer (uses packet.displayWidth/displayHeight).
		static GL_RHI::GlUiDrawResult drawFrozen(const UI::UiPacket& packet);

		// M6 synchronous convenience (owner thread == platform thread):
		// freezeFrame + drawFrozen with the current framebuffer size.
		static RuntimeGuiFrameResult renderFrame(const RuntimeGuiFrameContext& context);

		// Releases the cached GlUiDraw and the ImGui GLFW/OpenGL3 backends and
		// context. Safe to call twice.
		static void shutdown();

		static bool initialized();
		// Last error of the synchronous renderFrame path, empty when ok.
		static const std::string& lastFrameError();
	};
}
