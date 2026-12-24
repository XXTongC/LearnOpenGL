// Multithreaded render phase 3 - M6 owner-side UI data (contract C08
// "UI 值提取和所有者绘制 / freezeUi").
//
// Pure CPU implementation: standard library only. freezeUi() validates the
// borrowed source before it allocates anything and then deep-copies the vertex,
// index, command and font-atlas data into a self-contained UiPacket value.
// The packet is hashed with FNV-1a 64 (little-endian field bytes) so the same
// values always produce the same digest on the same platform.

#include "RuntimeUiPacket.h"

#include <cmath>
#include <cstring>
#include <limits>

namespace GL_RUNTIME
{
	namespace UI
	{
		namespace
		{
			constexpr std::uint64_t kFnvOffsetBasis = 0xcbf29ce484222325ULL;
			constexpr std::uint64_t kFnvPrime = 0x100000001b3ULL;
			constexpr std::uint64_t kMaxCount = 0xffffffffULL;

			void hashBytes(std::uint64_t& hash, const void* data, std::size_t size)
			{
				const auto* bytes = static_cast<const std::uint8_t*>(data);
				for (std::size_t i = 0; i < size; ++i)
				{
					hash ^= static_cast<std::uint64_t>(bytes[i]);
					hash *= kFnvPrime;
				}
			}

			void hashU32(std::uint64_t& hash, std::uint32_t value)
			{
				hashBytes(hash, &value, sizeof value);
			}

			void hashU64(std::uint64_t& hash, std::uint64_t value)
			{
				hashBytes(hash, &value, sizeof value);
			}

			void hashFloat(std::uint64_t& hash, float value)
			{
				std::uint32_t bits = 0;
				std::memcpy(&bits, &value, sizeof bits);
				hashU32(hash, bits);
			}

			bool finitePositive(float value)
			{
				return std::isfinite(value) && value > 0.0f;
			}

			bool finiteClip(float x, float y, float width, float height)
			{
				return std::isfinite(x) && std::isfinite(y) && std::isfinite(width) && std::isfinite(height);
			}

			UiFreezeResult freezeFailed(const char* token)
			{
				UiFreezeResult result;
				result.ok = false;
				result.error = token;
				return result;
			}
		} // namespace

		std::uint64_t uiFontAtlasDigest(const std::uint8_t* rgba, std::uint32_t width, std::uint32_t height)
		{
			if (rgba == nullptr || width == 0 || height == 0)
			{
				return 0;
			}
			const std::uint64_t pixels = static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height);
			if (pixels > (kMaxCount / 4u))
			{
				return 0;
			}
			const std::size_t bytes = static_cast<std::size_t>(pixels * 4u);

			// FNV-1a 64 over: width (u32 LE), height (u32 LE), RGBA32 pixels.
			std::uint64_t hash = kFnvOffsetBasis;
			hashU32(hash, width);
			hashU32(hash, height);
			hashBytes(hash, rgba, bytes);
			return hash;
		}

		std::uint64_t uiPacketDigest(const UiPacket& packet)
		{
			std::uint64_t hash = kFnvOffsetBasis;
			hashU64(hash, packet.frameId);
			hashFloat(hash, packet.displayWidth);
			hashFloat(hash, packet.displayHeight);

			hashU64(hash, static_cast<std::uint64_t>(packet.vertices.size()));
			for (const UiVertex& vertex : packet.vertices)
			{
				hashFloat(hash, vertex.x);
				hashFloat(hash, vertex.y);
				hashFloat(hash, vertex.u);
				hashFloat(hash, vertex.v);
				hashU32(hash, vertex.color);
			}

			hashU64(hash, static_cast<std::uint64_t>(packet.indices.size()));
			for (std::uint32_t index : packet.indices)
			{
				hashU32(hash, index);
			}

			hashU64(hash, static_cast<std::uint64_t>(packet.commands.size()));
			for (const UiDrawCommand& command : packet.commands)
			{
				hashU32(hash, command.texture);
				hashU32(hash, command.indexOffset);
				hashU32(hash, command.indexCount);
				hashFloat(hash, command.clipX);
				hashFloat(hash, command.clipY);
				hashFloat(hash, command.clipWidth);
				hashFloat(hash, command.clipHeight);
			}

			hashU32(hash, packet.hasFontAtlas ? 1u : 0u);
			hashU64(hash, packet.fontDigest);
			hashU64(hash, static_cast<std::uint64_t>(packet.fontAtlas.width));
			hashU64(hash, static_cast<std::uint64_t>(packet.fontAtlas.height));
			hashU64(hash, packet.fontAtlas.digest);
			hashU64(hash, static_cast<std::uint64_t>(packet.fontAtlas.rgba.size()));
			if (!packet.fontAtlas.rgba.empty())
			{
				hashBytes(hash, packet.fontAtlas.rgba.data(), packet.fontAtlas.rgba.size());
			}
			return hash;
		}

		std::string validateUiPacket(const UiPacket& packet)
		{
			// A packet without draw commands has nothing to submit; it is valid
			// even as a default-constructed value (display 0, no font digest).
			if (packet.commands.empty())
			{
				return {};
			}
			if (!finitePositive(packet.displayWidth) || !finitePositive(packet.displayHeight))
			{
				return "invalid-display";
			}

			const std::uint64_t vertexCount = static_cast<std::uint64_t>(packet.vertices.size());
			const std::uint64_t indexCount = static_cast<std::uint64_t>(packet.indices.size());
			bool usesFontAtlas = false;
			for (const UiDrawCommand& command : packet.commands)
			{
				if (command.texture != kNoTexture && command.texture != kFontAtlasTexture)
				{
					return "invalid-command";
				}
				if (command.texture == kFontAtlasTexture)
				{
					usesFontAtlas = true;
				}
				const std::uint64_t begin = static_cast<std::uint64_t>(command.indexOffset);
				const std::uint64_t end = begin + static_cast<std::uint64_t>(command.indexCount);
				if (end > indexCount)
				{
					return "invalid-command";
				}
				if (!finiteClip(command.clipX, command.clipY, command.clipWidth, command.clipHeight))
				{
					return "invalid-clip";
				}
				for (std::uint64_t i = begin; i < end; ++i)
				{
					if (static_cast<std::uint64_t>(packet.indices[static_cast<std::size_t>(i)]) >= vertexCount)
					{
						return "invalid-index";
					}
				}
			}
			if (usesFontAtlas && packet.fontDigest == 0)
			{
				return "missing-font-digest";
			}
			// An embedded atlas must be structurally complete and must belong to
			// the digest the commands were authored for. freezeUi always
			// maintains this; manually assembled packets are checked here so the
			// owner-side uploader never sees a malformed atlas.
			if (packet.hasFontAtlas
				&& (!packet.fontAtlas.valid() || packet.fontAtlas.digest != packet.fontDigest))
			{
				return "invalid-command";
			}
			return {};
		}

		UiFreezeResult freezeUi(const UiSourceView& source, const UiFreezeOptions& options)
		{
			// 1. Platform prechecks. These win over every data error and happen
			//    before any allocation or copy.
			if (source.unsupportedCallback)
			{
				return freezeFailed("unsupported-callback");
			}
			if (source.multiViewport)
			{
				return freezeFailed("unsupported-viewport");
			}
			if (source.unknownTexture)
			{
				return freezeFailed("unknown-texture");
			}

			// 2. Counts that the packet stores as uint32, checked before the
			//    arrays are touched.
			if (source.vertexCount > kMaxCount || source.indexCount > kMaxCount || source.commandCount > kMaxCount)
			{
				return freezeFailed("too-large");
			}
			if (source.commandCount > 0 && source.commands == nullptr)
			{
				return freezeFailed("invalid-command");
			}
			// Unknown texture slots are rejected even when the adapter did not
			// set the unknownTexture precheck flag.
			for (std::size_t i = 0; i < source.commandCount; ++i)
			{
				const std::uint32_t texture = source.commands[i].texture;
				if (texture != kNoTexture && texture != kFontAtlasTexture)
				{
					return freezeFailed("unknown-texture");
				}
			}

			// 3. Display size. Only frames that carry draw commands depend on
			//    it; an empty frame is accepted with any display size, matching
			//    validateUiPacket's tolerance for command-less packets.
			if (source.commandCount > 0 && (!finitePositive(source.displayWidth) || !finitePositive(source.displayHeight)))
			{
				return freezeFailed("invalid-display");
			}

			// 4. Vertex array pointer (the indices pointer is checked per command).
			if (source.vertexCount > 0 && source.vertices == nullptr)
			{
				return freezeFailed("invalid-command");
			}

			// 5. Font atlas validity. Any font field being present means a
			//    complete RGBA32 atlas must be supplied; a completely empty font
			//    description is allowed only when knownFontDigest (or an empty
			//    frame) makes it unnecessary.
			const bool fontInfoPresent = source.fontPixels != nullptr || source.fontWidth != 0 || source.fontHeight != 0;
			bool sourceFontValid = false;
			std::uint64_t sourceFontDigest = 0;
			std::uint64_t fontBytes = 0;
			if (fontInfoPresent)
			{
				if (source.fontPixels == nullptr || source.fontWidth == 0 || source.fontHeight == 0)
				{
					return freezeFailed("invalid-font");
				}
				const std::uint64_t pixels = static_cast<std::uint64_t>(source.fontWidth) * static_cast<std::uint64_t>(source.fontHeight);
				if (pixels > (kMaxCount / 4u))
				{
					// The atlas byte count no longer fits the uint32 contract
					// and must be rejected before the allocation below.
					return freezeFailed("invalid-font");
				}
				fontBytes = pixels * 4u;
				sourceFontDigest = uiFontAtlasDigest(source.fontPixels, source.fontWidth, source.fontHeight);
				if (sourceFontDigest == 0)
				{
					return freezeFailed("invalid-font");
				}
				sourceFontValid = true;
			}

			// 6. Command and index validation. Nothing is copied yet; the packet
			//    index layout is recomputed from scratch.
			std::uint64_t totalIndices = 0;
			for (std::size_t i = 0; i < source.commandCount; ++i)
			{
				const UiSourceCommand& command = source.commands[i];
				if (static_cast<std::uint64_t>(command.vertexOffset) > static_cast<std::uint64_t>(source.vertexCount))
				{
					return freezeFailed("invalid-command");
				}
				if (command.indexCount > 0 && (source.indices == nullptr || source.indexCount == 0))
				{
					return freezeFailed("invalid-index");
				}
				const std::uint64_t begin = static_cast<std::uint64_t>(command.indexOffset);
				const std::uint64_t end = begin + static_cast<std::uint64_t>(command.indexCount);
				if (end > static_cast<std::uint64_t>(source.indexCount))
				{
					return freezeFailed("invalid-command");
				}
				totalIndices += static_cast<std::uint64_t>(command.indexCount);
				if (totalIndices > kMaxCount)
				{
					return freezeFailed("too-large");
				}
				if (!finiteClip(command.clipX, command.clipY, command.clipWidth, command.clipHeight))
				{
					return freezeFailed("invalid-clip");
				}
				for (std::uint64_t k = 0; k < static_cast<std::uint64_t>(command.indexCount); ++k)
				{
					const std::uint64_t local = static_cast<std::uint64_t>(source.indices[static_cast<std::size_t>(begin + k)]);
					const std::uint64_t global = static_cast<std::uint64_t>(command.vertexOffset) + local;
					if (global >= static_cast<std::uint64_t>(source.vertexCount))
					{
						return freezeFailed("invalid-index");
					}
				}
			}

			// 7. Font requirement. Any non-empty frame needs a known font digest:
			//    either the source provides a valid atlas (its pixels are copied
			//    below unless the device already reports the same digest), or the
			//    caller names the digest of the atlas the device already holds.
			//    Only a frame with zero commands may travel without a font, in
			//    which case fontDigest stays 0 and there is nothing to draw.
			const std::uint64_t effectiveFontDigest = sourceFontValid ? sourceFontDigest : options.knownFontDigest;
			if (source.commandCount > 0 && effectiveFontDigest == 0)
			{
				return freezeFailed("missing-font");
			}

			// 8. Deep copy into a self-contained packet.
			UiFreezeResult result;
			result.ok = true;
			UiPacket& packet = result.packet;
			packet.frameId = source.frameId;
			packet.displayWidth = source.displayWidth;
			packet.displayHeight = source.displayHeight;
			if (source.vertexCount > 0)
			{
				packet.vertices.assign(source.vertices, source.vertices + source.vertexCount);
			}
			packet.indices.reserve(static_cast<std::size_t>(totalIndices));
			packet.commands.reserve(source.commandCount);
			for (std::size_t i = 0; i < source.commandCount; ++i)
			{
				const UiSourceCommand& command = source.commands[i];
				UiDrawCommand frozen;
				frozen.texture = command.texture;
				frozen.indexOffset = static_cast<std::uint32_t>(packet.indices.size());
				frozen.indexCount = command.indexCount;
				frozen.clipX = command.clipX;
				frozen.clipY = command.clipY;
				frozen.clipWidth = command.clipWidth;
				frozen.clipHeight = command.clipHeight;
				for (std::uint32_t k = 0; k < command.indexCount; ++k)
				{
					const std::uint64_t local = static_cast<std::uint64_t>(source.indices[static_cast<std::size_t>(command.indexOffset) + k]);
					packet.indices.push_back(static_cast<std::uint32_t>(static_cast<std::uint64_t>(command.vertexOffset) + local));
				}
				packet.commands.push_back(frozen);
			}

			packet.fontDigest = effectiveFontDigest;
			packet.hasFontAtlas = false;
			if (sourceFontValid && sourceFontDigest != options.knownFontDigest)
			{
				packet.hasFontAtlas = true;
				packet.fontAtlas.width = source.fontWidth;
				packet.fontAtlas.height = source.fontHeight;
				packet.fontAtlas.rgba.assign(source.fontPixels, source.fontPixels + static_cast<std::size_t>(fontBytes));
				packet.fontAtlas.digest = sourceFontDigest;
			}
			packet.digest = uiPacketDigest(packet);
			result.fontDigest = effectiveFontDigest;
			return result;
		}
	}
}
