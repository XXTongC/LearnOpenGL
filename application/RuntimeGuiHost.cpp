#include "RuntimeGuiHost.h"

#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "../third_party/GLFW/glfw3.h"
#include "../third_party/imgui/imgui.h"
#include "../third_party/imgui/imgui_impl_glfw.h"
#include "../third_party/imgui/imgui_impl_opengl3.h"
#include "../tools/Logger/LogManager.h"
#include "RuntimeFramePipelineVerification.h"
#include "RuntimeUiPacket.h"
#include "../engine/frame/FrameTrace.h"

namespace GL_RUNTIME
{
	namespace
	{
		bool gInitialized = false;
		bool gBackendsInitialized = false;
		std::thread::id gUiThread{};
		std::unique_ptr<GL_RHI::GlUiDraw> gDrawer;
		std::string gLastFrameError;

		// M6: freezes the ImGui draw data of the frame just rendered into a
		// self-contained UiPacket. All ImGui / ImDrawData pointers end here.
		RuntimeGuiFrameResult freezeFrameImpl(const RuntimeGuiFrameContext& context)
		{
			RuntimeGuiFrameResult result;
			ImGui::GetIO(); // context must exist; initialize() created it.
			ImFontAtlas* atlas = ImGui::GetIO().Fonts;
			unsigned char* atlasPixels = nullptr;
			int atlasWidth = 0;
			int atlasHeight = 0;
			if (atlas == nullptr)
			{
				result.error = "missing-font";
				return result;
			}
			// Build / fetch the atlas (RGBA32, row 0 = top) and publish the
			// single texture slot the owner side understands for fonts.
			atlas->GetTexDataAsRGBA32(&atlasPixels, &atlasWidth, &atlasHeight);
			atlas->SetTexID(reinterpret_cast<ImTextureID>(static_cast<std::uintptr_t>(UI::kFontAtlasTexture)));
			ImGui::Render();

			ImDrawData* drawData = ImGui::GetDrawData();
			if (drawData == nullptr || !drawData->Valid || drawData->DisplaySize.x <= 0.0f || drawData->DisplaySize.y <= 0.0f)
			{
				result.error = "invalid-display";
				return result;
			}

			const float displayPosX = drawData->DisplayPos.x;
			const float displayPosY = drawData->DisplayPos.y;
			const float scaleX = drawData->FramebufferScale.x > 0.0f ? drawData->FramebufferScale.x : 1.0f;
			const float scaleY = drawData->FramebufferScale.y > 0.0f ? drawData->FramebufferScale.y : 1.0f;

			std::vector<UI::UiVertex> vertices;
			std::vector<std::uint32_t> indices;
			std::vector<UI::UiSourceCommand> commands;
			if (drawData->TotalVtxCount > 0)
				vertices.reserve(static_cast<std::size_t>(drawData->TotalVtxCount));
			if (drawData->TotalIdxCount > 0)
				indices.reserve(static_cast<std::size_t>(drawData->TotalIdxCount));

			bool unsupportedCallback = false;
			bool unknownTexture = false;
			for (int listIndex = 0; listIndex < drawData->CmdListsCount; ++listIndex)
			{
				const ImDrawList* list = drawData->CmdLists[listIndex];
				if (list == nullptr)
					continue;
				const std::uint32_t vertexBase = static_cast<std::uint32_t>(vertices.size());
				const std::uint32_t indexBase = static_cast<std::uint32_t>(indices.size());
				for (int v = 0; v < list->VtxBuffer.Size; ++v)
				{
					const ImDrawVert& in = list->VtxBuffer[v];
					UI::UiVertex out{};
					out.x = (in.pos.x - displayPosX) * scaleX;
					out.y = (in.pos.y - displayPosY) * scaleY;
					out.u = in.uv.x;
					out.v = in.uv.y;
					out.color = static_cast<std::uint32_t>(in.col);
					vertices.push_back(out);
				}
				for (int k = 0; k < list->IdxBuffer.Size; ++k)
					indices.push_back(vertexBase + static_cast<std::uint32_t>(list->IdxBuffer[k]));
				for (int c = 0; c < list->CmdBuffer.Size; ++c)
				{
					const ImDrawCmd& cmd = list->CmdBuffer[c];
					if (cmd.UserCallback != nullptr)
						unsupportedCallback = true;
					UI::UiSourceCommand out{};
					if (cmd.TextureId == nullptr)
					{
						out.texture = UI::kFontAtlasTexture;
					}
					else if (reinterpret_cast<std::uintptr_t>(cmd.TextureId) == static_cast<std::uintptr_t>(UI::kFontAtlasTexture))
					{
						out.texture = UI::kFontAtlasTexture;
					}
					else
					{
						// Any other texture id is an unsupported slot; the freeze
						// precheck rejects the frame before any copy.
						out.texture = UI::kFontAtlasTexture + 1;
						unknownTexture = true;
					}
					out.vertexOffset = cmd.VtxOffset;
					out.indexOffset = indexBase + cmd.IdxOffset;
					out.indexCount = cmd.ElemCount;
					out.clipX = (cmd.ClipRect.x - displayPosX) * scaleX;
					out.clipY = (cmd.ClipRect.y - displayPosY) * scaleY;
					out.clipWidth = (cmd.ClipRect.z - cmd.ClipRect.x) * scaleX;
					out.clipHeight = (cmd.ClipRect.w - cmd.ClipRect.y) * scaleY;
					commands.push_back(out);
				}
			}

			UI::UiSourceView source{};
			source.frameId = context.frameId != 0
				? context.frameId
				: static_cast<std::uint64_t>(GL_FRAME::FrameTrace::instance().currentFrameId());
			source.displayWidth = drawData->DisplaySize.x * scaleX;
			source.displayHeight = drawData->DisplaySize.y * scaleY;
			source.vertices = vertices.empty() ? nullptr : vertices.data();
			source.vertexCount = vertices.size();
			source.indices = indices.empty() ? nullptr : indices.data();
			source.indexCount = indices.size();
			source.commands = commands.empty() ? nullptr : commands.data();
			source.commandCount = commands.size();
			source.fontPixels = atlasPixels;
			source.fontWidth = static_cast<std::uint32_t>(atlasWidth > 0 ? atlasWidth : 0);
			source.fontHeight = static_cast<std::uint32_t>(atlasHeight > 0 ? atlasHeight : 0);
			// This ImGui build has no multi-viewport support: the adapter can
			// never produce more than one main viewport.
			source.multiViewport = false;
			source.unsupportedCallback = unsupportedCallback;
			source.unknownTexture = unknownTexture;

			// The packet always carries the atlas: the owner side keys its
			// cached GL texture by fontDigest and skips the upload when the
			// digest is already resident.
			UI::UiFreezeOptions options{};
			UI::UiFreezeResult frozen = UI::freezeUi(source, options);
			if (!frozen.ok)
			{
				result.error = frozen.error;
				return result;
			}
			result.ok = true;
			result.packet = std::move(frozen.packet);
			return result;
		}
	}

	void RuntimeGuiHost::initialize(const RuntimeGuiInitContext& context)
	{
		LogInfo("GUI Initializing...");
		gUiThread = std::this_thread::get_id();
		ImGui::CreateContext();
		ImGui::StyleColorsDark();
		ImGuiIO& io = ImGui::GetIO();
		if (RuntimeFramePipelineVerification::active())
			io.IniFilename = nullptr;
		// M6: the OpenGL3 backend's NewFrame()/RenderDrawData path never runs on the
		// platform half (the owner side draws frozen packets through GlUiDraw), so the
		// default font is registered and the atlas is built here before the first
		// freezeFrame()/NewFrame().
		if (io.Fonts->Fonts.Size == 0)
			io.Fonts->AddFontDefault();
		io.Fonts->Build();

		ImGui_ImplGlfw_InitForOpenGL(context.window, true);
		ImGui_ImplOpenGL3_Init(context.glslVersion);
		gBackendsInitialized = true;
		gInitialized = true;
		gLastFrameError.clear();
		LogInfo("GUI Initialized");
	}

	RuntimeGuiFrameResult RuntimeGuiHost::freezeFrame(const RuntimeGuiFrameContext& context)
	{
		auto started = buildPanels(context);
		if (!started.ok) return started;
		return finishFrame(context.frameId);
	}

	RuntimeGuiFrameResult RuntimeGuiHost::buildPanels(const RuntimeGuiFrameContext& context)
	{
		RuntimeGuiFrameResult result;
		if (!gInitialized)
		{
			result.error = "not-initialized";
			return result;
		}
		if (std::this_thread::get_id() != gUiThread)
		{
			// M6: ImGui state and the platform backend belong to the UI thread.
			// A foreign thread is rejected before touching any ImGui data.
			result.error = "wrong-thread";
			return result;
		}

		// Platform half only: ImGui_ImplOpenGL3_NewFrame() is deliberately not
		// called (it creates shaders/font textures on the UI thread). The owner
		// side (GlUiDraw) owns every GL object.
		ImGui_ImplGlfw_NewFrame();
		if (context.fixedDelta || RuntimeFramePipelineVerification::active())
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
			const unsigned int frameId = context.frameId != 0
				? static_cast<unsigned int>(context.frameId)
				: static_cast<unsigned int>(GL_FRAME::FrameTrace::instance().currentFrameId());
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

		result.ok = true;
		return result;
	}

	RuntimeGuiFrameResult RuntimeGuiHost::finishFrame(std::uint64_t frameId)
	{
		if (!gInitialized || std::this_thread::get_id() != gUiThread)
			return { false, "invalid-ui-owner" };
		RuntimeGuiFrameContext context{};
		context.frameId = frameId;
		return freezeFrameImpl(context);
	}

	GL_RHI::GlUiDrawResult RuntimeGuiHost::drawFrozen(const UI::UiPacket& packet)
	{
		if (!gDrawer)
			gDrawer = std::make_unique<GL_RHI::GlUiDraw>();
		std::string initError;
		if (!gDrawer->ensureInitialized(&initError))
			return { false, initError.empty() ? std::string("gl-init-failed") : initError };
		const int fbWidth = static_cast<int>(packet.displayWidth + 0.5f);
		const int fbHeight = static_cast<int>(packet.displayHeight + 0.5f);
		return gDrawer->draw(packet, fbWidth, fbHeight);
	}

	RuntimeGuiFrameResult RuntimeGuiHost::renderFrame(const RuntimeGuiFrameContext& context)
	{
		RuntimeGuiFrameResult result = freezeFrame(context);
		if (!result.ok)
		{
			gLastFrameError = result.error;
			return result;
		}
		const GL_RHI::GlUiDrawResult drawn = drawFrozen(result.packet);
		if (!drawn.ok)
		{
			gLastFrameError = drawn.error;
			result.ok = false;
			result.error = drawn.error;
			return result;
		}
		gLastFrameError.clear();
		return result;
	}

	void RuntimeGuiHost::shutdown()
	{
		if (!gInitialized && !gBackendsInitialized && !gDrawer)
			return;
		if (std::this_thread::get_id() != gUiThread)
		{
			gLastFrameError = "wrong-thread";
			return;
		}
		if (gDrawer)
		{
			gDrawer->release();
			gDrawer.reset();
		}
		if (gBackendsInitialized)
		{
			ImGui_ImplOpenGL3_Shutdown();
			ImGui_ImplGlfw_Shutdown();
			ImGui::DestroyContext();
			gBackendsInitialized = false;
		}
		gInitialized = false;
		gUiThread = std::thread::id{};
		gLastFrameError.clear();
	}

	bool RuntimeGuiHost::initialized()
	{
		return gInitialized;
	}

	const std::string& RuntimeGuiHost::lastFrameError()
	{
		return gLastFrameError;
	}
}
