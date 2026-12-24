#pragma once

// Multithreaded render phase 3 - M6 owner-side UI draw (contract C08
// "所有者绘制": GlUiDraw draws a frozen UiPacket with its own GL program,
// vertex/index buffers and font-atlas textures).
//
// Every GL call goes through the GlOwnerGate wrappers (GlOwnerGate.h) on the
// GL owner thread. The drawer never reads ImGui globals, the ImGui OpenGL3
// backend or the platform draw lists: its only input is the frozen packet.
//
// The draw call saves and restores every GL state it touches: program, VAO,
// array buffer binding, active texture and 2D texture binding, viewport,
// scissor box, and the enable state / parameters of blend, scissor and depth
// tests. A failed draw still restores the state it changed.
//
// Font textures are cached by font digest in a small LRU (kMaxFontTextures).
// The packet carries new atlas pixels only when its digest differs from what
// the platform thread knew the device had; an older packet can still be drawn
// while its digest is in the cache. A packet whose digest is unknown and which
// carries no atlas is rejected with "font-missing".

#include <cstdint>
#include <memory>
#include <string>

#include "application/RuntimeUiPacket.h"

namespace GL_RHI
{
	inline constexpr std::size_t kMaxFontTextures = 4;

	struct UiDrawStats
	{
		std::uint64_t draws{ 0 };       // GL draw calls issued
		std::uint64_t skippedDraws{ 0 }; // commands with an empty/invalid clip
		std::uint64_t vertices{ 0 };    // vertices submitted
		std::uint64_t indices{ 0 };     // indices submitted
		std::uint64_t fontUploads{ 0 }; // atlas textures created
		std::uint64_t fontEvictions{ 0 };
		std::uint64_t stateRestores{ 0 }; // successful draws that restored GL state
		std::uint64_t wrongThreadRejects{ 0 };
	};

	struct GlUiDrawResult
	{
		bool ok{ false };
		std::string error; // stable token, empty on success
	};

	class GlUiDraw
	{
	public:
		GlUiDraw();
		~GlUiDraw();
		GlUiDraw(const GlUiDraw&) = delete;
		GlUiDraw& operator=(const GlUiDraw&) = delete;

		// Initializes the drawer lazily on the owner thread. Returns false plus a
		// stable error token ("wrong-thread", "no-context" or "gl-init-failed")
		// without leaking GL objects when initialization fails.
		bool ensureInitialized(std::string* error = nullptr);

		// Draws one frozen packet into the currently bound framebuffer. The
		// framebuffer size is used for the orthographic projection, viewport and
		// scissor clamping. Error tokens: "wrong-thread", "invalid-packet",
		// "font-missing", "gl-init-failed", "gl-error".
		GlUiDrawResult draw(const GL_RUNTIME::UI::UiPacket& packet, int framebufferWidth, int framebufferHeight);

		// Deletes the program, buffers and cached textures. Must be called on the
		// owner thread while the context is current; a wrong-thread call does not
		// touch GL and returns false. Idempotent.
		bool release();

		bool released() const { return released_; }
		bool initialized() const { return initialized_; }
		const UiDrawStats& stats() const { return stats_; }
		const std::string& lastError() const { return lastError_; }
		std::size_t cachedFontTextures() const;

	private:
		struct Impl;
		std::unique_ptr<Impl> impl_;
		bool initialized_{ false };
		bool released_{ false };
		UiDrawStats stats_{};
		std::string lastError_{};
	};
}
