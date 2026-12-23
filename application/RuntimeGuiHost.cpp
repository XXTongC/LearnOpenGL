#include "RuntimeGuiHost.h"

#include <cstdio>

#include "../third_party/GLFW/glfw3.h"
#include "../third_party/imgui/imgui.h"
#include "../third_party/imgui/imgui_impl_glfw.h"
#include "../third_party/imgui/imgui_impl_opengl3.h"
#include "../tools/Logger/LogManager.h"
#include "RuntimeGuiHostTypes.h"
#include "RuntimeViewport.h"
#include "RuntimeFramePipelineVerification.h"
#include "../engine/frame/FrameTrace.h"

namespace GL_RUNTIME
{
	void RuntimeGuiHost::initialize(const RuntimeGuiInitContext& context)
	{
		LogInfo("GUI Initializing...");
		ImGui::CreateContext();
		ImGui::StyleColorsDark();
		if (RuntimeFramePipelineVerification::active())
			ImGui::GetIO().IniFilename = nullptr;

		ImGui_ImplGlfw_InitForOpenGL(context.window, true);
		ImGui_ImplOpenGL3_Init(context.glslVersion);
		LogInfo("GUI Initialized");
	}

	void RuntimeGuiHost::renderFrame(const RuntimeGuiFrameContext& context)
	{
		ImGui_ImplOpenGL3_NewFrame();
		ImGui_ImplGlfw_NewFrame();
		if (RuntimeFramePipelineVerification::active())
		{
			// The replay drives editor operations explicitly. The FPS overlay and
			// animation of the replay's UI follow its fixed simulation clock.
			ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
		}
		ImGui::NewFrame();

		if (context.drawPanels)
		{
			context.drawPanels();
		}

		// Use the GUI's rolling frame rate. Drawing directly creates no input target.
		const auto* viewport = ImGui::GetMainViewport();
		char fps[32];
		std::snprintf(fps, sizeof(fps), "%.1f FPS", ImGui::GetIO().Framerate);
		const auto size = ImGui::CalcTextSize(fps);
		const ImVec2 corner(viewport->Pos.x + viewport->Size.x - 5.0f, viewport->Pos.y + 2.0f);
		const ImVec2 start(corner.x - size.x - 14.0f, corner.y);
		auto* draw = ImGui::GetForegroundDrawList();
		draw->AddRectFilled(start, ImVec2(corner.x, corner.y + size.y + 3.0f), IM_COL32(14, 22, 30, 230), 3.0f);
		draw->AddText(ImVec2(start.x + 7.0f, start.y + 1.0f), IM_COL32(151, 234, 200, 255), fps);

		if (RuntimeFramePipelineVerification::traceEnabled())
		{
			// M1 debug badge: the CPU frame being produced and, in gpu trace
			// mode, the source frame of the GPU results shown in this frame's
			// stats. The two ids are shown side by side and never merged.
			const unsigned int frameId = static_cast<unsigned int>(GL_FRAME::FrameTrace::instance().currentFrameId());
			char badge[64];
			if (RuntimeFramePipelineVerification::traceGpu() && context.gpuSourceFrameId != 0)
				std::snprintf(badge, sizeof(badge), "frame %u | GPU src %u", frameId, context.gpuSourceFrameId);
			else
				std::snprintf(badge, sizeof(badge), "frame %u", frameId);
			const auto badgeSize = ImGui::CalcTextSize(badge);
			const ImVec2 badgeStart(viewport->Pos.x + 8.0f, viewport->Pos.y + 6.0f);
			draw->AddRectFilled(
				badgeStart,
				ImVec2(badgeStart.x + badgeSize.x + 14.0f, badgeStart.y + badgeSize.y + 4.0f),
				IM_COL32(14, 22, 30, 230),
				3.0f);
			draw->AddText(ImVec2(badgeStart.x + 7.0f, badgeStart.y + 2.0f), IM_COL32(255, 214, 120, 255), badge);
		}

		ImGui::Render();

		int displayWidth = 0;
		int displayHeight = 0;
		glfwGetFramebufferSize(context.window, &displayWidth, &displayHeight);
		RuntimeViewport::applyViewport(displayWidth, displayHeight);
		ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
	}
}
