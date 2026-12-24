#pragma once

// Multithreaded render phase 3 - M6 owner-side UI data (contract C08
// "UI 值提取和所有者绘制 / freezeUi").
//
// The platform/UI thread owns ImGui and turns one ImGui frame into a frozen
// UiPacket. A packet is a self-contained value: it owns every vertex, index,
// draw command and (when the atlas changed) the RGBA font atlas pixels. After
// freezeUi() returns, the source draw lists / font pixels may be overwritten or
// freed; drawing the packet must not read them.
//
// This header and RuntimeUiPacket.cpp are pure CPU: no GL, no ImGui and no
// platform headers.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace GL_RUNTIME
{
	namespace UI
	{
		// Texture slots understood by the owner-side UI drawer. 0 = vertex colour
		// only, 1 = the packet's font atlas. Any other value is an unknown
		// texture and is rejected before anything is drawn.
		inline constexpr std::uint32_t kNoTexture = 0;
		inline constexpr std::uint32_t kFontAtlasTexture = 1;

		// One UI vertex. Layout matches ImDrawVert (pos.xy, uv, RGBA8 colour), but
		// the packet copies values field by field and never depends on ImGui.
		struct UiVertex
		{
			float x{ 0.0f };
			float y{ 0.0f };
			float u{ 0.0f };
			float v{ 0.0f };
			std::uint32_t color{ 0 }; // R | G<<8 | B<<16 | A<<24
		};

		struct UiDrawCommand
		{
			std::uint32_t texture{ kNoTexture };
			std::uint32_t indexOffset{ 0 }; // into UiPacket::indices
			std::uint32_t indexCount{ 0 };
			float clipX{ 0.0f };
			float clipY{ 0.0f };
			float clipWidth{ 0.0f };
			float clipHeight{ 0.0f };
		};

		struct UiFontAtlas
		{
			std::uint32_t width{ 0 };
			std::uint32_t height{ 0 };
			std::vector<std::uint8_t> rgba; // width*height*4, row 0 = top
			std::uint64_t digest{ 0 };

			bool valid() const
			{
				return width != 0 && height != 0
					&& rgba.size() == static_cast<std::size_t>(width) * height * 4
					&& digest != 0;
			}
		};

		struct UiPacket
		{
			std::uint64_t frameId{ 0 };
			float displayWidth{ 0.0f };
			float displayHeight{ 0.0f };
			std::vector<UiVertex> vertices;
			std::vector<std::uint32_t> indices; // global vertex indices, one block per command
			std::vector<UiDrawCommand> commands;
			// The atlas is included only when its digest differs from the known
			// device digest (UiFreezeOptions::knownFontDigest). fontDigest is the
			// digest the commands' UVs were authored for; the owner side must draw
			// with the texture of this digest.
			bool hasFontAtlas{ false };
			UiFontAtlas fontAtlas;
			std::uint64_t fontDigest{ 0 };
			std::uint64_t digest{ 0 };
		};

		// Borrowed description of one platform UI frame. The adapter (ImGui side)
		// fills it from ImDrawData; freezeUi copies out of it.
		struct UiSourceCommand
		{
			std::uint32_t texture{ kNoTexture };  // kNoTexture | kFontAtlasTexture
			std::uint32_t vertexOffset{ 0 };      // added to indices in [indexOffset, indexOffset+indexCount)
			std::uint32_t indexOffset{ 0 };       // into UiSourceView::indices
			std::uint32_t indexCount{ 0 };
			float clipX{ 0.0f };
			float clipY{ 0.0f };
			float clipWidth{ 0.0f };
			float clipHeight{ 0.0f };
		};

		struct UiSourceView
		{
			std::uint64_t frameId{ 0 };
			float displayWidth{ 0.0f };
			float displayHeight{ 0.0f };
			const UiVertex* vertices{ nullptr };
			std::size_t vertexCount{ 0 };
			const std::uint32_t* indices{ nullptr };
			std::size_t indexCount{ 0 };
			const UiSourceCommand* commands{ nullptr };
			std::size_t commandCount{ 0 };
			const std::uint8_t* fontPixels{ nullptr }; // borrowed RGBA32 atlas, row 0 = top
			std::uint32_t fontWidth{ 0 };
			std::uint32_t fontHeight{ 0 };
			// Precheck results computed by the platform adapter from backend
			// configuration. Any of these is a hard freeze rejection.
			bool multiViewport{ false };
			bool unsupportedCallback{ false };
			bool unknownTexture{ false };
			std::string unsupportedReason;
		};

		struct UiFreezeOptions
		{
			// Font atlas content the device already holds. When the source atlas
			// digest equals this value the pixels are not copied again; 0 means
			// "always include the atlas".
			std::uint64_t knownFontDigest{ 0 };
		};

		struct UiFreezeResult
		{
			bool ok{ false };
			std::string error; // stable token, empty on success
			UiPacket packet;
			std::uint64_t fontDigest{ 0 }; // digest of the source atlas (0 when missing)
		};

		// Stable error tokens returned by freezeUi / validateUiPacket.
		//   freezeUi: "unsupported-callback", "unsupported-viewport",
		//             "unknown-texture", "invalid-display", "invalid-command",
		//             "invalid-clip", "invalid-index", "invalid-font",
		//             "missing-font", "too-large"
		//   validate: "invalid-display", "invalid-command", "invalid-clip",
		//             "invalid-index", "missing-font-digest"
		std::uint64_t uiFontAtlasDigest(const std::uint8_t* rgba, std::uint32_t width, std::uint32_t height);
		std::uint64_t uiPacketDigest(const UiPacket& packet);

		// Deep-copies the source into a frozen packet. Rejects unsupported
		// callbacks / multi-viewport / unknown textures / malformed input before
		// allocating the packet; on failure the result packet is left empty.
		UiFreezeResult freezeUi(const UiSourceView& source, const UiFreezeOptions& options = {});

		// Structural check of a packet. Returns "" when valid, otherwise a stable
		// error token. Used by the owner-side drawer and by verification.
		std::string validateUiPacket(const UiPacket& packet);
	}
}
