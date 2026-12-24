// M6a - application/RuntimeUiPacket.{h,cpp} unit tests (pure CPU: no GL, no ImGui).
//
// Build + run (from the repository root):
//   C:\msys64\mingw64\bin\g++.exe -std=c++20 -O2 -Wall -Wextra -I. -Ithird_party ^
//       application/RuntimeUiPacket.cpp tools/test_ui_packet.cpp -o audit\run\m6\test_ui_packet.exe
//   audit\run\m6\test_ui_packet.exe
// or: powershell -NoProfile -ExecutionPolicy Bypass -File tools\test_ui_packet.ps1
//
// Coverage:
//   font-atlas digest : independent FNV-1a 64 golden vectors, determinism,
//                       single-byte / size sensitivity, null / zero-size /
//                       overflow rejection.
//   packet digest     : golden vectors for the empty and a populated packet,
//                       per-field sensitivity (every vertex / index / command /
//                       font-atlas field, list lengths and order), the cached
//                       digest field excluded, deterministic rebuild.
//   freezeUi          : deep copy (source overwritten and freed afterwards),
//                       index re-basing (vertexOffset / indexOffset), clip copy,
//                       font atlas include / knownFontDigest skip / missing font
//                       / empty frame / no-font-command frames. Every non-empty
//                       frame needs a known font digest (source atlas or
//                       knownFontDigest); only a frame with zero commands may
//                       freeze without a font (fontDigest == 0).
//   freeze rejections : every error token, precedence (adapter prechecks first)
//                       and "failed result leaves an empty packet".
//   validateUiPacket  : valid variants (empty packet, no-font commands,
//                       out-of-screen clip, zero-count command) and every error
//                       token + precedence.
// Output: "UiPacket test: checks=N passed=yes" (exit 0) or "... passed=no" (exit 1).

#include "application/RuntimeUiPacket.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

using namespace GL_RUNTIME::UI;

namespace
{
	int g_checks = 0;
	int g_failures = 0;
	const char* g_test = "";

	void beginTest(const char* name)
	{
		g_test = name;
	}

	void checkImpl(bool ok, const char* expr, const char* file, int line)
	{
		++g_checks;
		if (!ok)
		{
			++g_failures;
			std::printf("FAIL [%s] %s (%s:%d)\n", g_test, expr, file, line);
		}
	}

#define CHECK(expr) checkImpl(static_cast<bool>(expr), #expr, __FILE__, __LINE__)

	void expectFreezeErrorImpl(const UiFreezeResult& result, const char* expected, const char* file, int line)
	{
		++g_checks;
		if (result.ok || result.error != std::string(expected))
		{
			++g_failures;
			std::printf("FAIL [%s] freeze error expected '%s', got ok=%d error='%s' (%s:%d)\n",
				g_test, expected, result.ok ? 1 : 0, result.error.c_str(), file, line);
		}
	}

#define EXPECT_FREEZE_ERROR(result, token) expectFreezeErrorImpl((result), (token), __FILE__, __LINE__)

	void expectValidationImpl(const UiPacket& packet, const char* expected, const char* file, int line)
	{
		const std::string actual = validateUiPacket(packet);
		++g_checks;
		if (actual != expected)
		{
			++g_failures;
			std::printf("FAIL [%s] validate expected '%s', got '%s' (%s:%d)\n",
				g_test, expected, actual.c_str(), file, line);
		}
	}

#define EXPECT_VALIDATION(packet, expected) expectValidationImpl((packet), (expected), __FILE__, __LINE__)

	// Independent FNV-1a 64 (flat bytes, little-endian) used for golden vectors.
	constexpr std::uint64_t kFnvOffset = 0xcbf29ce484222325ULL;
	constexpr std::uint64_t kFnvPrime = 0x100000001b3ULL;

	void fnvBytes(std::uint64_t& hash, const void* data, std::size_t size)
	{
		const auto* bytes = static_cast<const std::uint8_t*>(data);
		for (std::size_t i = 0; i < size; ++i)
		{
			hash ^= static_cast<std::uint64_t>(bytes[i]);
			hash *= kFnvPrime;
		}
	}

	void fnvU32(std::uint64_t& hash, std::uint32_t value)
	{
		fnvBytes(hash, &value, sizeof value);
	}

	void fnvU64(std::uint64_t& hash, std::uint64_t value)
	{
		fnvBytes(hash, &value, sizeof value);
	}

	void fnvFloat(std::uint64_t& hash, float value)
	{
		std::uint32_t bits = 0;
		std::memcpy(&bits, &value, sizeof bits);
		fnvU32(hash, bits);
	}

	// The golden numbers below were computed by an independent Python
	// implementation of the layout documented in RuntimeUiPacket.cpp.
	constexpr std::uint64_t kGoldenEmptyDigest = 0x6975f1271857fe35ULL;
	constexpr std::uint64_t kGoldenPacketDigest = 0xbf170fc7e0f9baa5ULL;
	constexpr std::uint64_t kGoldenFontDigest = 0x414363f7b92f4fc3ULL;   // 4x2 atlas, byte i = (i*37+11)&0xff
	constexpr std::uint64_t kGoldenZeroFontDigest = 0x4198e19554259b52ULL; // 4x3 atlas of zero bytes

	std::uint64_t expectedFontDigest(const std::vector<std::uint8_t>& rgba, std::uint32_t width, std::uint32_t height)
	{
		std::uint64_t hash = kFnvOffset;
		fnvU32(hash, width);
		fnvU32(hash, height);
		fnvBytes(hash, rgba.data(), rgba.size());
		return hash;
	}

	std::vector<std::uint8_t> patternFont(std::uint32_t width, std::uint32_t height)
	{
		std::vector<std::uint8_t> bytes(static_cast<std::size_t>(width) * height * 4u);
		for (std::size_t i = 0; i < bytes.size(); ++i)
		{
			bytes[i] = static_cast<std::uint8_t>((i * 37u + 11u) & 0xffu);
		}
		return bytes;
	}

	UiDrawCommand makeDraw(std::uint32_t texture, std::uint32_t indexOffset, std::uint32_t indexCount,
		float clipX, float clipY, float clipWidth, float clipHeight)
	{
		UiDrawCommand command;
		command.texture = texture;
		command.indexOffset = indexOffset;
		command.indexCount = indexCount;
		command.clipX = clipX;
		command.clipY = clipY;
		command.clipWidth = clipWidth;
		command.clipHeight = clipHeight;
		return command;
	}

	UiSourceCommand makeSourceCommand(std::uint32_t texture, std::uint32_t vertexOffset, std::uint32_t indexOffset,
		std::uint32_t indexCount, float clipX, float clipY, float clipWidth, float clipHeight)
	{
		UiSourceCommand command;
		command.texture = texture;
		command.vertexOffset = vertexOffset;
		command.indexOffset = indexOffset;
		command.indexCount = indexCount;
		command.clipX = clipX;
		command.clipY = clipY;
		command.clipWidth = clipWidth;
		command.clipHeight = clipHeight;
		return command;
	}

	// Independent re-implementation of the documented packet hash layout, used
	// to cross-check the golden values and the production implementation.
	std::uint64_t expectedPacketDigest(const UiPacket& packet)
	{
		std::uint64_t hash = kFnvOffset;
		fnvU64(hash, packet.frameId);
		fnvFloat(hash, packet.displayWidth);
		fnvFloat(hash, packet.displayHeight);
		fnvU64(hash, static_cast<std::uint64_t>(packet.vertices.size()));
		for (const UiVertex& vertex : packet.vertices)
		{
			fnvFloat(hash, vertex.x);
			fnvFloat(hash, vertex.y);
			fnvFloat(hash, vertex.u);
			fnvFloat(hash, vertex.v);
			fnvU32(hash, vertex.color);
		}
		fnvU64(hash, static_cast<std::uint64_t>(packet.indices.size()));
		for (std::uint32_t index : packet.indices)
		{
			fnvU32(hash, index);
		}
		fnvU64(hash, static_cast<std::uint64_t>(packet.commands.size()));
		for (const UiDrawCommand& command : packet.commands)
		{
			fnvU32(hash, command.texture);
			fnvU32(hash, command.indexOffset);
			fnvU32(hash, command.indexCount);
			fnvFloat(hash, command.clipX);
			fnvFloat(hash, command.clipY);
			fnvFloat(hash, command.clipWidth);
			fnvFloat(hash, command.clipHeight);
		}
		fnvU32(hash, packet.hasFontAtlas ? 1u : 0u);
		fnvU64(hash, packet.fontDigest);
		fnvU64(hash, static_cast<std::uint64_t>(packet.fontAtlas.width));
		fnvU64(hash, static_cast<std::uint64_t>(packet.fontAtlas.height));
		fnvU64(hash, packet.fontAtlas.digest);
		fnvU64(hash, static_cast<std::uint64_t>(packet.fontAtlas.rgba.size()));
		fnvBytes(hash, packet.fontAtlas.rgba.data(), packet.fontAtlas.rgba.size());
		return hash;
	}

	UiPacket goldenPacket()
	{
		UiPacket packet;
		packet.frameId = 0x1122334455667788ULL;
		packet.displayWidth = 1280.0f;
		packet.displayHeight = 720.0f;
		packet.vertices = {
			UiVertex{ 1.5f, 2.25f, 0.5f, 0.75f, 0xaa00ff00u },
			UiVertex{ -3.0f, 4.0f, 0.0f, 1.0f, 0x11223344u },
			UiVertex{ 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu },
		};
		packet.indices = { 0u, 1u, 2u, 0u, 2u, 0u };
		packet.commands = {
			makeDraw(kFontAtlasTexture, 0, 3, 0.5f, 0.25f, 100.0f, 50.0f),
			makeDraw(kNoTexture, 3, 3, 0.0f, 0.0f, 1280.0f, 720.0f),
		};
		packet.hasFontAtlas = true;
		packet.fontDigest = 0x0123456789abcdefULL;
		packet.fontAtlas.width = 2;
		packet.fontAtlas.height = 1;
		packet.fontAtlas.digest = 0xdeadbeefcafebabeULL;
		packet.fontAtlas.rgba = { 1, 2, 3, 4, 5, 6, 7, 8 };
		packet.digest = 0;
		return packet;
	}

	// Platform-style source fixture: 6 vertices, 9 raw indices, 3 commands.
	//   command 0: texture 0, vertexOffset 0, raw indices [0,6) = {0,1,2,0,2,3} -> {0,1,2,0,2,3}
	//   command 1: texture 0, vertexOffset 0, raw indices [2,6) = {2,0,2,3}     -> {2,0,2,3}
	//   command 2: texture 1, vertexOffset 4, raw indices [6,9) = {0,0,1}       -> {4,4,5}
	struct UiFixture
	{
		std::vector<UiVertex> vertices;
		std::vector<std::uint32_t> indices;
		std::vector<UiSourceCommand> commands;
		std::vector<std::uint8_t> font;
		UiSourceView view{};

		UiFixture()
		{
			vertices = {
				UiVertex{ 10.0f, 20.0f, 0.0f, 0.0f, 0xff0000ffu },
				UiVertex{ 30.0f, 20.0f, 1.0f, 0.0f, 0xff00ff00u },
				UiVertex{ 30.0f, 40.0f, 1.0f, 1.0f, 0xff00ff00u },
				UiVertex{ 10.0f, 40.0f, 0.0f, 1.0f, 0xffff0000u },
				UiVertex{ 100.0f, 100.0f, 0.5f, 0.5f, 0xffffffffu },
				UiVertex{ 200.0f, 200.0f, 0.25f, 0.75f, 0x11223344u },
			};
			indices = { 0u, 1u, 2u, 0u, 2u, 3u, 0u, 0u, 1u };
			commands = {
				makeSourceCommand(kNoTexture, 0, 0, 6, 0.0f, 0.0f, 1280.0f, 720.0f),
				makeSourceCommand(kNoTexture, 0, 2, 4, 1.0f, 2.0f, 100.0f, 50.0f),
				makeSourceCommand(kFontAtlasTexture, 4, 6, 3, 0.5f, 0.25f, 300.0f, 200.0f),
			};
			font = patternFont(4, 2);
			sync(1280.0f, 720.0f);
		}

		void sync(float width, float height)
		{
			view = UiSourceView{};
			view.frameId = 9001;
			view.displayWidth = width;
			view.displayHeight = height;
			view.vertices = vertices.data();
			view.vertexCount = vertices.size();
			view.indices = indices.data();
			view.indexCount = indices.size();
			view.commands = commands.data();
			view.commandCount = commands.size();
			view.fontPixels = font.data();
			view.fontWidth = 4;
			view.fontHeight = 2;
		}
	};

	UiPacket makeValidPacket()
	{
		UiPacket packet;
		packet.frameId = 7;
		packet.displayWidth = 640.0f;
		packet.displayHeight = 480.0f;
		packet.vertices = {
			UiVertex{ 0.0f, 0.0f, 0.0f, 0.0f, 0xffffffffu },
			UiVertex{ 1.0f, 0.0f, 1.0f, 0.0f, 0xffffffffu },
			UiVertex{ 0.0f, 1.0f, 0.0f, 1.0f, 0xffffffffu },
		};
		packet.indices = { 0u, 1u, 2u };
		packet.commands = { makeDraw(kNoTexture, 0, 3, 0.0f, 0.0f, 640.0f, 480.0f) };
		return packet;
	}

	UiFontAtlas makeValidAtlas(std::uint64_t digest)
	{
		UiFontAtlas atlas;
		atlas.width = 2;
		atlas.height = 1;
		atlas.rgba = { 1, 2, 3, 4, 5, 6, 7, 8 };
		atlas.digest = digest;
		return atlas;
	}

	void testFontAtlasDigest()
	{
		beginTest("font-atlas-digest");
		const std::vector<std::uint8_t> atlas = patternFont(4, 2);
		CHECK(atlas.size() == 32);
		const std::uint64_t digest = uiFontAtlasDigest(atlas.data(), 4, 2);
		CHECK(digest == kGoldenFontDigest);
		CHECK(digest == expectedFontDigest(atlas, 4, 2));
		CHECK(digest != 0);
		CHECK(uiFontAtlasDigest(atlas.data(), 4, 2) == digest); // deterministic

		// One changed pixel byte changes the digest.
		std::vector<std::uint8_t> changed = atlas;
		changed[17] ^= 0x01u;
		CHECK(uiFontAtlasDigest(changed.data(), 4, 2) != digest);

		// The same bytes interpreted as a different size change the digest.
		CHECK(uiFontAtlasDigest(atlas.data(), 2, 4) != digest);

		// An all-zero atlas still hashes; it is not treated as "no font".
		std::vector<std::uint8_t> zeros(4u * 3u * 4u, 0);
		CHECK(uiFontAtlasDigest(zeros.data(), 4, 3) == kGoldenZeroFontDigest);
		CHECK(uiFontAtlasDigest(zeros.data(), 4, 3) != digest);

		// Invalid inputs return 0.
		CHECK(uiFontAtlasDigest(nullptr, 4, 2) == 0);
		CHECK(uiFontAtlasDigest(atlas.data(), 0, 2) == 0);
		CHECK(uiFontAtlasDigest(atlas.data(), 4, 0) == 0);
		CHECK(uiFontAtlasDigest(nullptr, 0, 0) == 0);
		// The width*height*4 byte count must stay representable in uint32.
		CHECK(uiFontAtlasDigest(atlas.data(), 0xffffffffu, 0xffffffffu) == 0);
		CHECK(uiFontAtlasDigest(atlas.data(), 0x40000000u, 1) == 0);
		// (The largest accepted size, 0x3fffffff pixels, is not exercised: it
		// would read ~4 GiB through the borrowed pointer.)
	}

	void testPacketDigest()
	{
		beginTest("packet-digest");
		UiPacket empty;
		CHECK(uiPacketDigest(empty) == kGoldenEmptyDigest);
		CHECK(expectedPacketDigest(empty) == kGoldenEmptyDigest);

		const UiPacket golden = goldenPacket();
		const std::uint64_t digest = uiPacketDigest(golden);
		CHECK(digest == kGoldenPacketDigest);
		CHECK(expectedPacketDigest(golden) == digest);
		CHECK(digest == uiPacketDigest(goldenPacket())); // deterministic rebuild
		CHECK(digest != kGoldenEmptyDigest);

		// The cached packet.digest field itself is not part of the hash.
		UiPacket stamped = golden;
		stamped.digest = 0x1234ULL;
		CHECK(uiPacketDigest(stamped) == digest);

		// Every field is covered by the digest.
		{
			UiPacket p = golden;
			p.frameId += 1;
			CHECK(uiPacketDigest(p) != digest);
			p = golden;
			p.displayWidth += 0.5f;
			CHECK(uiPacketDigest(p) != digest);
			p = golden;
			p.displayHeight += 0.5f;
			CHECK(uiPacketDigest(p) != digest);
			p = golden;
			p.vertices[0].x += 0.5f;
			CHECK(uiPacketDigest(p) != digest);
			p = golden;
			p.vertices[0].y += 0.5f;
			CHECK(uiPacketDigest(p) != digest);
			p = golden;
			p.vertices[0].u += 0.5f;
			CHECK(uiPacketDigest(p) != digest);
			p = golden;
			p.vertices[0].v += 0.5f;
			CHECK(uiPacketDigest(p) != digest);
			p = golden;
			p.vertices[0].color ^= 1u;
			CHECK(uiPacketDigest(p) != digest);
			p = golden;
			p.vertices[1] = p.vertices[0];
			CHECK(uiPacketDigest(p) != digest);
			p = golden;
			p.vertices.push_back(UiVertex{});
			CHECK(uiPacketDigest(p) != digest);
			p = golden;
			p.indices[0] = 1u;
			CHECK(uiPacketDigest(p) != digest);
			p = golden;
			p.indices[2] = 0u;
			CHECK(uiPacketDigest(p) != digest);
			p = golden;
			p.indices.push_back(0u);
			CHECK(uiPacketDigest(p) != digest);
			p = golden;
			p.commands[0].texture = kNoTexture;
			CHECK(uiPacketDigest(p) != digest);
			p = golden;
			p.commands[0].indexOffset += 1u;
			CHECK(uiPacketDigest(p) != digest);
			p = golden;
			p.commands[0].indexCount += 1u;
			CHECK(uiPacketDigest(p) != digest);
			p = golden;
			p.commands[0].clipX += 0.5f;
			CHECK(uiPacketDigest(p) != digest);
			p = golden;
			p.commands[0].clipY += 0.5f;
			CHECK(uiPacketDigest(p) != digest);
			p = golden;
			p.commands[0].clipWidth += 0.5f;
			CHECK(uiPacketDigest(p) != digest);
			p = golden;
			p.commands[0].clipHeight += 0.5f;
			CHECK(uiPacketDigest(p) != digest);
			p = golden;
			std::swap(p.commands[0], p.commands[1]);
			CHECK(uiPacketDigest(p) != digest);
			p = golden;
			p.commands.push_back(p.commands[1]);
			CHECK(uiPacketDigest(p) != digest);
			p = golden;
			p.hasFontAtlas = false;
			CHECK(uiPacketDigest(p) != digest);
			p = golden;
			p.fontDigest ^= 1ULL;
			CHECK(uiPacketDigest(p) != digest);
			p = golden;
			p.fontAtlas.width += 1u;
			CHECK(uiPacketDigest(p) != digest);
			p = golden;
			p.fontAtlas.height += 1u;
			CHECK(uiPacketDigest(p) != digest);
			p = golden;
			p.fontAtlas.digest ^= 1ULL;
			CHECK(uiPacketDigest(p) != digest);
			p = golden;
			p.fontAtlas.rgba[3] ^= 0x80u;
			CHECK(uiPacketDigest(p) != digest);
			p = golden;
			p.fontAtlas.rgba.push_back(9);
			CHECK(uiPacketDigest(p) != digest);
			p = golden;
			p.fontAtlas.rgba.pop_back();
			CHECK(uiPacketDigest(p) != digest);
		}
	}

	void testFreezeBasic()
	{
		beginTest("freeze-basic");
		UiFixture f;
		const UiFreezeResult result = freezeUi(f.view);
		CHECK(result.ok);
		CHECK(result.error.empty());
		CHECK(result.packet.frameId == 9001);
		CHECK(result.packet.displayWidth == 1280.0f);
		CHECK(result.packet.displayHeight == 720.0f);
		CHECK(result.packet.vertices.size() == 6);

		bool verticesEqual = result.packet.vertices.size() == f.vertices.size();
		for (std::size_t i = 0; verticesEqual && i < f.vertices.size(); ++i)
		{
			const UiVertex& a = result.packet.vertices[i];
			const UiVertex& b = f.vertices[i];
			verticesEqual = a.x == b.x && a.y == b.y && a.u == b.u && a.v == b.v && a.color == b.color;
		}
		CHECK(verticesEqual);

		// Commands are re-based into one contiguous global index array:
		//   [0, 6)   raw {0,1,2,0,2,3} + 0 -> {0,1,2,0,2,3}
		//   [6, 10)  raw {2,0,2,3}     + 0 -> {2,0,2,3}
		//   [10, 13) raw {0,0,1}       + 4 -> {4,4,5}
		const std::vector<std::uint32_t> expectedIndices = { 0u, 1u, 2u, 0u, 2u, 3u, 2u, 0u, 2u, 3u, 4u, 4u, 5u };
		CHECK(result.packet.indices == expectedIndices);
		CHECK(result.packet.commands.size() == 3);

		CHECK(result.packet.commands[0].texture == kNoTexture);
		CHECK(result.packet.commands[0].indexOffset == 0);
		CHECK(result.packet.commands[0].indexCount == 6);
		CHECK(result.packet.commands[0].clipX == 0.0f && result.packet.commands[0].clipY == 0.0f);
		CHECK(result.packet.commands[0].clipWidth == 1280.0f && result.packet.commands[0].clipHeight == 720.0f);

		CHECK(result.packet.commands[1].texture == kNoTexture);
		CHECK(result.packet.commands[1].indexOffset == 6);
		CHECK(result.packet.commands[1].indexCount == 4);
		CHECK(result.packet.commands[1].clipX == 1.0f && result.packet.commands[1].clipY == 2.0f);
		CHECK(result.packet.commands[1].clipWidth == 100.0f && result.packet.commands[1].clipHeight == 50.0f);

		CHECK(result.packet.commands[2].texture == kFontAtlasTexture);
		CHECK(result.packet.commands[2].indexOffset == 10);
		CHECK(result.packet.commands[2].indexCount == 3);
		CHECK(result.packet.commands[2].clipX == 0.5f && result.packet.commands[2].clipY == 0.25f);
		CHECK(result.packet.commands[2].clipWidth == 300.0f && result.packet.commands[2].clipHeight == 200.0f);

		// Font atlas: copied because knownFontDigest is 0 by default.
		const std::uint64_t expectedFont = expectedFontDigest(f.font, 4, 2);
		CHECK(expectedFont == kGoldenFontDigest);
		CHECK(result.fontDigest == expectedFont);
		CHECK(result.packet.fontDigest == expectedFont);
		CHECK(result.packet.hasFontAtlas);
		CHECK(result.packet.fontAtlas.valid());
		CHECK(result.packet.fontAtlas.width == 4);
		CHECK(result.packet.fontAtlas.height == 2);
		CHECK(result.packet.fontAtlas.digest == expectedFont);
		CHECK(result.packet.fontAtlas.rgba == f.font);
		CHECK(result.packet.digest == uiPacketDigest(result.packet));
		CHECK(expectedPacketDigest(result.packet) == result.packet.digest);
		CHECK(result.packet.digest != 0);
		EXPECT_VALIDATION(result.packet, "");

		// Deep copy: clobber and free the platform-owned source after freezing.
		UiPacket snapshot = result.packet;
		const std::uint64_t snapshotDigest = snapshot.digest;
		for (UiVertex& vertex : f.vertices)
		{
			vertex.x = -999.0f;
			vertex.y = -999.0f;
			vertex.u = 0.0f;
			vertex.v = 0.0f;
			vertex.color = 0;
		}
		for (std::uint32_t& index : f.indices)
		{
			index = 0xdeadbeefu;
		}
		for (std::uint8_t& byte : f.font)
		{
			byte = 0;
		}
		f.vertices.clear();
		f.vertices.shrink_to_fit();
		f.indices.clear();
		f.indices.shrink_to_fit();
		f.font.clear();
		f.font.shrink_to_fit();
		f.commands.clear();
		f.commands.shrink_to_fit();

		CHECK(snapshot.vertices[0].x == 10.0f);
		CHECK(snapshot.vertices[4].color == 0xffffffffu);
		CHECK(snapshot.indices == expectedIndices);
		CHECK(snapshot.commands.size() == 3);
		CHECK(snapshot.commands[2].texture == kFontAtlasTexture);
		CHECK(snapshot.fontAtlas.rgba == patternFont(4, 2));
		CHECK(snapshot.fontDigest == expectedFont);
		CHECK(uiPacketDigest(snapshot) == snapshotDigest);
		EXPECT_VALIDATION(snapshot, "");
	}

	void testFreezeFontOptions()
	{
		beginTest("freeze-font-options");
		const std::uint64_t expectedFont = expectedFontDigest(patternFont(4, 2), 4, 2);

		// 1. The device already holds this atlas -> pixels are not copied again.
		{
			UiFixture f;
			UiFreezeOptions options;
			options.knownFontDigest = expectedFont;
			const UiFreezeResult result = freezeUi(f.view, options);
			CHECK(result.ok);
			CHECK(result.packet.hasFontAtlas == false);
			CHECK(result.packet.fontAtlas.rgba.empty());
			CHECK(result.packet.fontAtlas.valid() == false);
			CHECK(result.packet.fontDigest == expectedFont);
			CHECK(result.fontDigest == expectedFont);
			CHECK(result.packet.digest == uiPacketDigest(result.packet));
			EXPECT_VALIDATION(result.packet, "");
		}
		// 2. The device holds a different atlas -> the source atlas is copied.
		{
			UiFixture f;
			UiFreezeOptions options;
			options.knownFontDigest = expectedFont ^ 1ULL;
			const UiFreezeResult result = freezeUi(f.view, options);
			CHECK(result.ok);
			CHECK(result.packet.hasFontAtlas);
			CHECK(result.packet.fontAtlas.rgba == f.font);
			CHECK(result.packet.fontAtlas.digest == expectedFont);
			CHECK(result.packet.fontDigest == expectedFont);
			EXPECT_VALIDATION(result.packet, "");
		}
		// 3. A known-digest hit and a packet carrying the atlas do not share a digest.
		{
			UiFixture f;
			UiFreezeOptions hit;
			hit.knownFontDigest = expectedFont;
			const UiFreezeResult withAtlas = freezeUi(f.view);
			const UiFreezeResult withoutAtlas = freezeUi(f.view, hit);
			CHECK(withAtlas.ok && withoutAtlas.ok);
			CHECK(withAtlas.packet.digest != withoutAtlas.packet.digest);
		}
		// 4. No source font, known digest -> font commands are allowed, no pixels.
		{
			UiFixture f;
			f.view.fontPixels = nullptr;
			f.view.fontWidth = 0;
			f.view.fontHeight = 0;
			UiFreezeOptions options;
			options.knownFontDigest = expectedFont;
			const UiFreezeResult result = freezeUi(f.view, options);
			CHECK(result.ok);
			CHECK(result.packet.hasFontAtlas == false);
			CHECK(result.packet.fontAtlas.rgba.empty());
			CHECK(result.packet.fontDigest == expectedFont);
			CHECK(result.fontDigest == expectedFont);
			EXPECT_VALIDATION(result.packet, "");
		}
		// 5. No source font and no known digest while a font command is present.
		{
			UiFixture f;
			f.view.fontPixels = nullptr;
			f.view.fontWidth = 0;
			f.view.fontHeight = 0;
			const UiFreezeResult result = freezeUi(f.view);
			EXPECT_FREEZE_ERROR(result, "missing-font");
			CHECK(result.packet.commands.empty());
			CHECK(result.packet.vertices.empty());
			CHECK(result.packet.indices.empty());
			CHECK(result.packet.hasFontAtlas == false);
			CHECK(result.packet.digest == 0);
			CHECK(result.fontDigest == 0);
		}
		// 6. Any non-empty frame needs a known font digest, even when no
		//    command samples kFontAtlasTexture. A known digest makes the same
		//    fontless frame freeze without copying atlas pixels.
		{
			UiFixture f;
			f.commands = { makeSourceCommand(kNoTexture, 0, 0, 3, 0.0f, 0.0f, 100.0f, 50.0f) };
			f.font.clear();
			f.sync(1280.0f, 720.0f);
			f.view.fontPixels = nullptr;
			f.view.fontWidth = 0;
			f.view.fontHeight = 0;
			const UiFreezeResult result = freezeUi(f.view);
			EXPECT_FREEZE_ERROR(result, "missing-font");

			UiFreezeOptions options;
			options.knownFontDigest = expectedFont;
			const UiFreezeResult known = freezeUi(f.view, options);
			CHECK(known.ok);
			CHECK(known.error.empty());
			CHECK(known.fontDigest == expectedFont);
			CHECK(known.packet.fontDigest == expectedFont);
			CHECK(known.packet.hasFontAtlas == false);
			CHECK(known.packet.commands.size() == 1);
			CHECK(known.packet.indices.size() == 3);
			CHECK(known.packet.digest == uiPacketDigest(known.packet));
			EXPECT_VALIDATION(known.packet, "");
		}
		// 7. Empty frame: no vertices, indices, commands or font; display size 0.
		{
			UiFixture f;
			f.vertices.clear();
			f.indices.clear();
			f.commands.clear();
			f.font.clear();
			f.sync(0.0f, 0.0f);
			f.view.frameId = 0;
			f.view.fontPixels = nullptr;
			f.view.fontWidth = 0;
			f.view.fontHeight = 0;
			const UiFreezeResult result = freezeUi(f.view);
			CHECK(result.ok);
			CHECK(result.packet.frameId == 0);
			CHECK(result.packet.vertices.empty());
			CHECK(result.packet.indices.empty());
			CHECK(result.packet.commands.empty());
			CHECK(result.packet.hasFontAtlas == false);
			CHECK(result.packet.fontDigest == 0);
			CHECK(result.fontDigest == 0);
			CHECK(result.packet.digest != 0); // still a hash of its (empty) contents
			EXPECT_VALIDATION(result.packet, "");

			// With a known digest the empty frame reports it back.
			UiFreezeOptions options;
			options.knownFontDigest = expectedFont;
			const UiFreezeResult known = freezeUi(f.view, options);
			CHECK(known.ok);
			CHECK(known.packet.fontDigest == expectedFont);
			CHECK(known.fontDigest == expectedFont);
			CHECK(known.packet.hasFontAtlas == false);
			CHECK(known.packet.digest != result.packet.digest);
		}
		// 8. Empty frame with an invalid display size is accepted (matches validate).
		{
			UiFixture f;
			f.commands.clear();
			f.sync(-1.0f, std::numeric_limits<float>::quiet_NaN());
			const UiFreezeResult result = freezeUi(f.view);
			CHECK(result.ok);
			CHECK(result.packet.commands.empty());
			EXPECT_VALIDATION(result.packet, "");
		}
	}

	void testFreezeRejections()
	{
		beginTest("freeze-rejections");
		const float nan = std::numeric_limits<float>::quiet_NaN();
		const float inf = std::numeric_limits<float>::infinity();
		const std::uint64_t expectedFont = expectedFontDigest(patternFont(4, 2), 4, 2);

		// Adapter prechecks come first, in the order callback / viewport / texture.
		{
			UiFixture f;
			f.view.unsupportedCallback = true;
			f.view.displayWidth = -1.0f; // data error loses to the precheck
			const UiFreezeResult result = freezeUi(f.view);
			EXPECT_FREEZE_ERROR(result, "unsupported-callback");
			CHECK(result.packet.commands.empty());
			CHECK(result.packet.vertices.empty());
		}
		{
			UiFixture f;
			f.view.unsupportedCallback = true;
			f.view.multiViewport = true;
			f.view.unknownTexture = true;
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "unsupported-callback");
		}
		{
			UiFixture f;
			f.view.multiViewport = true;
			f.view.unknownTexture = true;
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "unsupported-viewport");
		}
		{
			UiFixture f;
			f.view.unknownTexture = true;
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "unknown-texture");
		}
		// Unknown texture slot detected without the adapter precheck flag.
		{
			UiFixture f;
			f.commands[1].texture = 2;
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "unknown-texture");
		}
		{
			UiFixture f;
			f.commands[0].texture = 0xffffffffu;
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "unknown-texture");
		}
		// unknown-texture wins over an invalid display size.
		{
			UiFixture f;
			f.commands[2].texture = 99;
			f.view.displayWidth = -5.0f;
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "unknown-texture");
		}
		// unsupportedReason is informational only; it does not reject.
		{
			UiFixture f;
			f.view.unsupportedReason = "some platform note";
			CHECK(freezeUi(f.view).ok);
		}

		// Invalid display size (only matters while there are commands).
		{
			UiFixture f;
			f.sync(0.0f, 720.0f);
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "invalid-display");
			f.sync(1280.0f, 0.0f);
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "invalid-display");
			f.sync(-1280.0f, 720.0f);
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "invalid-display");
			f.sync(1280.0f, -720.0f);
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "invalid-display");
			f.sync(nan, 720.0f);
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "invalid-display");
			f.sync(inf, 720.0f);
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "invalid-display");
			f.sync(-inf, 720.0f);
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "invalid-display");
			f.sync(1280.0f, inf);
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "invalid-display");
			// invalid-display wins over malformed command data.
			f.sync(0.0f, 720.0f);
			f.commands[0].indexOffset = 1000;
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "invalid-display");
		}

		// Null arrays.
		{
			UiFixture f;
			f.view.commands = nullptr;
			f.view.commandCount = 1;
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "invalid-command");
		}
		{
			UiFixture f;
			f.view.vertices = nullptr; // vertexCount stays 6
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "invalid-command");
		}
		{
			UiFixture f;
			f.view.indices = nullptr; // indexCount stays 9
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "invalid-index");
		}
		{
			UiFixture f;
			f.view.indices = nullptr;
			f.view.indexCount = 0;
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "invalid-index");
		}
		// A null vertex array is fine when vertexCount is 0 (see allowed cases below).

		// Command index ranges (source index array space).
		{
			UiFixture f;
			f.commands[0].indexOffset = 5;
			f.commands[0].indexCount = 5; // 5 + 5 > 9
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "invalid-command");
		}
		{
			UiFixture f;
			f.commands[0].indexOffset = 9; // one past the end
			f.commands[0].indexCount = 1;
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "invalid-command");
		}
		{
			UiFixture f;
			f.commands[0].indexOffset = 0xffffffffu; // begin + count overflows uint32
			f.commands[0].indexCount = 2;
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "invalid-command");
		}
		{
			UiFixture f;
			f.commands[0].indexOffset = 0;
			f.commands[0].indexCount = 0xffffffffu;
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "invalid-command");
		}

		// Command vertex ranges.
		{
			UiFixture f;
			f.commands[0].vertexOffset = 7; // beyond vertexCount 6
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "invalid-command");
		}
		{
			UiFixture f;
			f.commands[2].vertexOffset = 6; // == vertexCount: 6 + 0 is out of range
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "invalid-index");
		}
		{
			UiFixture f;
			f.commands[2].vertexOffset = 0xffffffffu; // overflow attempt: out of range
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "invalid-command");
		}
		// indexCount == 0 permits vertexOffset == vertexCount (nothing is read).
		{
			UiFixture f;
			f.commands[2].vertexOffset = 6;
			f.commands[2].indexCount = 0;
			const UiFreezeResult result = freezeUi(f.view);
			CHECK(result.ok);
			CHECK(result.packet.commands[2].indexCount == 0);
			EXPECT_VALIDATION(result.packet, "");
		}

		// Local index values produce out-of-range global indices.
		{
			UiFixture f;
			f.indices[1] = 6; // == vertexCount 6
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "invalid-index");
		}
		{
			UiFixture f;
			f.indices[6] = 2; // command 2: 2 + vertexOffset 4 = 6
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "invalid-index");
		}
		{
			UiFixture f;
			f.indices[8] = 0xffffffffu; // 4 + 0xffffffff must not wrap in 32 bits
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "invalid-index");
		}

		// Non-finite clip rectangles.
		{
			UiFixture f;
			f.commands[0].clipX = nan;
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "invalid-clip");
		}
		{
			UiFixture f;
			f.commands[1].clipY = inf;
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "invalid-clip");
		}
		{
			UiFixture f;
			f.commands[2].clipWidth = nan;
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "invalid-clip");
		}
		{
			UiFixture f;
			f.commands[2].clipHeight = -inf;
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "invalid-clip");
		}

		// Counts beyond the uint32 packet contract.
		{
			UiFixture f;
			f.view.vertexCount = 0x100000000ULL;
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "too-large");
		}
		{
			UiFixture f;
			f.view.indexCount = 0x100000000ULL;
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "too-large");
		}
		{
			UiFixture f;
			f.view.commandCount = 0x100000000ULL;
			f.view.commands = nullptr; // too-large is checked before the null pointer
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "too-large");
		}

		// Font atlas validation.
		{
			UiFixture f;
			f.view.fontWidth = 0; // pixels present, size incomplete
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "invalid-font");
		}
		{
			UiFixture f;
			f.view.fontHeight = 0;
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "invalid-font");
		}
		{
			UiFixture f;
			f.view.fontPixels = nullptr; // width/height still 4x2
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "invalid-font");
		}
		{
			UiFixture f;
			f.view.fontPixels = nullptr;
			f.view.fontWidth = 0;
			f.view.fontHeight = 2;
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "invalid-font");
		}
		{
			UiFixture f;
			f.view.fontWidth = 0x40000000u; // 4 GiB bytes do not fit the uint32 contract
			f.view.fontHeight = 1;
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "invalid-font");
		}
		{
			UiFixture f;
			f.view.fontWidth = 0xffffffffu;
			f.view.fontHeight = 0xffffffffu;
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "invalid-font");
		}

		// Precedence inside the data checks: vertex pointer, then font, then commands.
		{
			UiFixture f;
			f.view.vertices = nullptr;
			f.view.fontHeight = 0;
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "invalid-command");
		}
		{
			UiFixture f;
			f.view.fontHeight = 0;
			f.indices[0] = 1000;
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "invalid-font");
		}

		// Zero-count arrays may be null; a zero-count command is still frozen and
		// re-based to indexOffset 0.
		{
			UiFixture f;
			f.vertices.clear();
			f.indices.clear();
			f.commands = { makeSourceCommand(kNoTexture, 0, 0, 0, 0.0f, 0.0f, 64.0f, 64.0f) };
			f.font.clear();
			f.sync(64.0f, 64.0f);
			f.view.fontPixels = nullptr;
			f.view.fontWidth = 0;
			f.view.fontHeight = 0;
			// The frame still has one command, so it needs a known digest.
			EXPECT_FREEZE_ERROR(freezeUi(f.view), "missing-font");
			UiFreezeOptions options;
			options.knownFontDigest = expectedFont;
			const UiFreezeResult result = freezeUi(f.view, options);
			CHECK(result.ok);
			CHECK(result.packet.vertices.empty());
			CHECK(result.packet.indices.empty());
			CHECK(result.packet.commands.size() == 1);
			CHECK(result.packet.commands[0].indexOffset == 0);
			CHECK(result.packet.commands[0].indexCount == 0);
			CHECK(result.packet.hasFontAtlas == false);
			CHECK(result.packet.fontDigest == expectedFont);
			EXPECT_VALIDATION(result.packet, "");
		}

		// A failed freeze leaves an empty packet (no partial copy).
		{
			UiFixture f;
			f.indices[0] = 1000;
			const UiFreezeResult result = freezeUi(f.view);
			EXPECT_FREEZE_ERROR(result, "invalid-index");
			CHECK(result.packet.frameId == 0);
			CHECK(result.packet.displayWidth == 0.0f);
			CHECK(result.packet.displayHeight == 0.0f);
			CHECK(result.packet.vertices.empty());
			CHECK(result.packet.indices.empty());
			CHECK(result.packet.commands.empty());
			CHECK(result.packet.hasFontAtlas == false);
			CHECK(result.packet.fontAtlas.rgba.empty());
			CHECK(result.packet.fontDigest == 0);
			CHECK(result.packet.digest == 0);
			CHECK(result.fontDigest == 0);
		}
	}

	void testValidate()
	{
		beginTest("validate");
		const float nan = std::numeric_limits<float>::quiet_NaN();
		const float inf = std::numeric_limits<float>::infinity();

		// Valid packets.
		EXPECT_VALIDATION(makeValidPacket(), "");
		{
			UiPacket empty;
			EXPECT_VALIDATION(empty, "");
		}
		{
			UiPacket p = makeValidPacket();
			p.commands.clear();
			EXPECT_VALIDATION(p, "");
			p.displayWidth = nan; // display size is irrelevant without commands
			p.displayHeight = -1.0f;
			EXPECT_VALIDATION(p, "");
		}
		{
			// Out-of-screen / negative-extent clips are legal; only finite values matter.
			UiPacket p = makeValidPacket();
			p.commands[0].clipX = -1000.0f;
			p.commands[0].clipY = 5000.0f;
			p.commands[0].clipWidth = 100000.0f;
			p.commands[0].clipHeight = -10.0f;
			EXPECT_VALIDATION(p, "");
		}
		{
			// A zero-count font command at the very end of the index array.
			UiPacket p = makeValidPacket();
			p.fontDigest = 0xabcULL;
			p.commands.push_back(makeDraw(kFontAtlasTexture, 3, 0, 0.0f, 0.0f, 640.0f, 480.0f));
			EXPECT_VALIDATION(p, "");
		}
		{
			// Font command with a digest but no embedded atlas: valid structure;
			// the owner side decides whether it can fetch that digest.
			UiPacket p = makeValidPacket();
			p.fontDigest = 0xabcULL;
			p.commands = { makeDraw(kFontAtlasTexture, 0, 3, 0.0f, 0.0f, 640.0f, 480.0f) };
			EXPECT_VALIDATION(p, "");
		}
		{
			// Embedded atlas consistent with the font digest.
			UiPacket p = makeValidPacket();
			p.fontDigest = 0xabcULL;
			p.hasFontAtlas = true;
			p.fontAtlas = makeValidAtlas(0xabcULL);
			p.commands = { makeDraw(kFontAtlasTexture, 0, 3, 0.0f, 0.0f, 640.0f, 480.0f) };
			EXPECT_VALIDATION(p, "");
		}
		{
			// Two commands sharing one index array.
			UiPacket p = makeValidPacket();
			p.indices = { 0u, 1u, 2u, 0u, 2u, 1u };
			p.commands.push_back(makeDraw(kNoTexture, 3, 3, 0.0f, 0.0f, 640.0f, 480.0f));
			EXPECT_VALIDATION(p, "");
		}

		// Invalid display size.
		{
			UiPacket p = makeValidPacket();
			p.displayWidth = 0.0f;
			EXPECT_VALIDATION(p, "invalid-display");
			p = makeValidPacket();
			p.displayHeight = -1.0f;
			EXPECT_VALIDATION(p, "invalid-display");
			p = makeValidPacket();
			p.displayWidth = nan;
			EXPECT_VALIDATION(p, "invalid-display");
			p = makeValidPacket();
			p.displayHeight = inf;
			EXPECT_VALIDATION(p, "invalid-display");
			p = makeValidPacket();
			p.displayWidth = -inf;
			EXPECT_VALIDATION(p, "invalid-display");
			// invalid-display wins over a bad command texture.
			p = makeValidPacket();
			p.displayWidth = 0.0f;
			p.commands[0].texture = 2;
			EXPECT_VALIDATION(p, "invalid-display");
		}

		// Unknown texture slots.
		{
			UiPacket p = makeValidPacket();
			p.commands[0].texture = 2;
			EXPECT_VALIDATION(p, "invalid-command");
			p = makeValidPacket();
			p.commands[0].texture = 0xffffffffu;
			EXPECT_VALIDATION(p, "invalid-command");
			// texture is checked before the range/index rules.
			p = makeValidPacket();
			p.commands[0].texture = 5;
			p.commands[0].indexCount = 100;
			EXPECT_VALIDATION(p, "invalid-command");
		}

		// Command index ranges.
		{
			UiPacket p = makeValidPacket();
			p.commands[0].indexOffset = 1;
			p.commands[0].indexCount = 3; // 1 + 3 > 3
			EXPECT_VALIDATION(p, "invalid-command");
			p = makeValidPacket();
			p.commands[0].indexOffset = 0xffffffffu; // begin + count overflows uint32
			p.commands[0].indexCount = 2;
			EXPECT_VALIDATION(p, "invalid-command");
			p = makeValidPacket();
			p.commands[0].indexOffset = 3;
			p.commands[0].indexCount = 1;
			EXPECT_VALIDATION(p, "invalid-command");
			p = makeValidPacket();
			p.commands.push_back(makeDraw(kNoTexture, 2, 2, 0.0f, 0.0f, 640.0f, 480.0f)); // 2 + 2 > 3
			EXPECT_VALIDATION(p, "invalid-command");
		}

		// Out-of-range index values.
		{
			UiPacket p = makeValidPacket();
			p.indices[2] = 3; // == vertex count
			EXPECT_VALIDATION(p, "invalid-index");
			p = makeValidPacket();
			p.indices[0] = 0xffffffffu;
			EXPECT_VALIDATION(p, "invalid-index");
			p = makeValidPacket();
			p.indices = { 0u, 1u, 2u, 0u, 2u, 5u };
			p.commands.push_back(makeDraw(kNoTexture, 3, 3, 0.0f, 0.0f, 640.0f, 480.0f));
			EXPECT_VALIDATION(p, "invalid-index");
		}

		// Non-finite clips.
		{
			UiPacket p = makeValidPacket();
			p.commands[0].clipX = nan;
			EXPECT_VALIDATION(p, "invalid-clip");
			p = makeValidPacket();
			p.commands[0].clipY = inf;
			EXPECT_VALIDATION(p, "invalid-clip");
			p = makeValidPacket();
			p.commands[0].clipWidth = nan;
			EXPECT_VALIDATION(p, "invalid-clip");
			p = makeValidPacket();
			p.commands[0].clipHeight = -inf;
			EXPECT_VALIDATION(p, "invalid-clip");
			p = makeValidPacket();
			p.commands.push_back(makeDraw(kNoTexture, 0, 3, nan, 0.0f, 640.0f, 480.0f));
			EXPECT_VALIDATION(p, "invalid-clip");
			// clip is checked before the index values of the same command.
			p = makeValidPacket();
			p.commands[0].clipX = nan;
			p.indices[0] = 99;
			EXPECT_VALIDATION(p, "invalid-clip");
		}

		// Font digest requirement.
		{
			UiPacket p = makeValidPacket();
			p.commands = { makeDraw(kFontAtlasTexture, 0, 3, 0.0f, 0.0f, 640.0f, 480.0f) };
			p.fontDigest = 0;
			EXPECT_VALIDATION(p, "missing-font-digest");
			// Even with a consistent atlas, fontDigest 0 is reported as missing.
			p.hasFontAtlas = true;
			p.fontAtlas = makeValidAtlas(0xabcULL);
			EXPECT_VALIDATION(p, "missing-font-digest");
			// kNoTexture commands do not need a font digest.
			p = makeValidPacket();
			p.fontDigest = 0;
			p.commands[0].texture = kNoTexture;
			EXPECT_VALIDATION(p, "");
		}

		// Malformed embedded atlas (defensive checks beyond freezeUi output).
		{
			UiPacket p = makeValidPacket();
			p.fontDigest = 0xabcULL;
			p.hasFontAtlas = true;
			p.fontAtlas = makeValidAtlas(0xabcULL);
			p.fontAtlas.width = 0;
			EXPECT_VALIDATION(p, "invalid-command");
			p = makeValidPacket();
			p.fontDigest = 0xabcULL;
			p.hasFontAtlas = true;
			p.fontAtlas = makeValidAtlas(0xdefULL); // digest does not match fontDigest
			EXPECT_VALIDATION(p, "invalid-command");
			p = makeValidPacket();
			p.fontDigest = 0xabcULL;
			p.hasFontAtlas = true;
			p.fontAtlas = makeValidAtlas(0xabcULL);
			p.fontAtlas.rgba.pop_back(); // wrong byte count
			EXPECT_VALIDATION(p, "invalid-command");
		}

		// Loop order: the first bad command wins.
		{
			UiPacket p = makeValidPacket();
			p.indices[1] = 9;
			p.commands[0].indexCount = 3;
			p.commands.push_back(makeDraw(7, 0, 3, 0.0f, 0.0f, 640.0f, 480.0f));
			EXPECT_VALIDATION(p, "invalid-index");
		}
	}

	void testFreezeDigest()
	{
		beginTest("freeze-digest");
		UiFixture f;
		const UiFreezeResult base = freezeUi(f.view);
		CHECK(base.ok);
		const std::uint64_t baseDigest = base.packet.digest;
		CHECK(baseDigest == uiPacketDigest(base.packet));
		CHECK(baseDigest != 0);

		{
			UiFixture g;
			g.view.frameId = 9002;
			const UiFreezeResult r = freezeUi(g.view);
			CHECK(r.ok && r.packet.digest != baseDigest);
		}
		{
			UiFixture g;
			g.vertices[0].color ^= 1u;
			const UiFreezeResult r = freezeUi(g.view);
			CHECK(r.ok && r.packet.digest != baseDigest);
		}
		{
			UiFixture g;
			g.indices[0] = 1u;
			const UiFreezeResult r = freezeUi(g.view);
			CHECK(r.ok && r.packet.digest != baseDigest);
		}
		{
			UiFixture g;
			g.commands[1].clipHeight += 1.0f;
			const UiFreezeResult r = freezeUi(g.view);
			CHECK(r.ok && r.packet.digest != baseDigest);
		}
		{
			UiFixture g;
			g.view.displayWidth = 1281.0f;
			const UiFreezeResult r = freezeUi(g.view);
			CHECK(r.ok && r.packet.digest != baseDigest);
		}
		{
			UiFixture g;
			g.commands[2].texture = kNoTexture;
			const UiFreezeResult r = freezeUi(g.view);
			CHECK(r.ok && r.packet.digest != baseDigest);
		}
		{
			// A changed atlas changes both the font digest and the packet digest.
			UiFixture g;
			g.font[0] ^= 0xffu;
			const UiFreezeResult r = freezeUi(g.view);
			CHECK(r.ok);
			CHECK(r.packet.fontAtlas.digest != base.packet.fontAtlas.digest);
			CHECK(r.packet.fontDigest != base.packet.fontDigest);
			CHECK(r.packet.digest != baseDigest);
			CHECK(r.packet.digest == uiPacketDigest(r.packet));
			EXPECT_VALIDATION(r.packet, "");
		}
		{
			// An identical rebuild yields the same digest.
			UiFixture g;
			const UiFreezeResult r = freezeUi(g.view);
			CHECK(r.ok);
			CHECK(r.packet.digest == baseDigest);
		}
	}
} // namespace

int main()
{
	testFontAtlasDigest();
	testPacketDigest();
	testFreezeBasic();
	testFreezeFontOptions();
	testFreezeRejections();
	testValidate();
	testFreezeDigest();

	const bool passed = g_failures == 0;
	std::printf("UiPacket test: checks=%d passed=%s\n", g_checks, passed ? "yes" : "no");
	return passed ? 0 : 1;
}
