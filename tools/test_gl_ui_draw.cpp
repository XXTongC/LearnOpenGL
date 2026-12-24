// M6 standalone GL self-test for GL_RHI::GlUiDraw (task-66).
//
// Builds with MSVC cl (needs third_party/lib/glfw3.lib + third_party/src/glad.c);
// tools/test_gl_ui_draw.ps1 drives it. The harness owns a hidden GLFW 4.6 core
// window, binds the GL owner thread (GlOwnerGate), draws frozen UiPackets into
// offscreen RGBA8 FBOs and asserts pixels, stats, clipping and state restore.
//
// The harness reaches GL through the raw glad_* pointers so that the owner-gate
// counters only observe calls made by GlUiDraw itself.

#include "application/RuntimeUiPacket.h"
#include "renderer/rhi/gl/GlOwnerGate.h"
#include "renderer/rhi/gl/GlUiDraw.h"

#define GLFW_INCLUDE_NONE
#include "third_party/GLFW/glfw3.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace
{
	int gChecks = 0;
	int gFailures = 0;

	void check(const std::string& name, bool ok, const std::string& detail = {})
	{
		++gChecks;
		if (!ok)
		{
			++gFailures;
		}
		std::cout << "GL_UI_DRAW check=" << name << " passed=" << (ok ? "yes" : "no");
		if (!detail.empty())
		{
			std::cout << " " << detail;
		}
		std::cout << "\n";
	}

	std::string num(double value)
	{
		char buffer[64] = {};
		std::snprintf(buffer, sizeof buffer, "%.3f", value);
		return buffer;
	}

	int toInt(double value)
	{
		return static_cast<int>(std::lround(value));
	}

	// ---- GL harness state --------------------------------------------------

	struct Target
	{
		GLuint fbo{ 0 };
		GLuint color{ 0 };
		int width{ 0 };
		int height{ 0 };
	};

	Target createTarget(int width, int height)
	{
		Target target;
		target.width = width;
		target.height = height;
		glad_glGenFramebuffers(1, &target.fbo);
		glad_glBindFramebuffer(GL_FRAMEBUFFER, target.fbo);
		glad_glGenTextures(1, &target.color);
		glad_glBindTexture(GL_TEXTURE_2D, target.color);
		glad_glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
		glad_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		glad_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		glad_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glad_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		glad_glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target.color, 0);
		glad_glBindFramebuffer(GL_FRAMEBUFFER, 0);
		return target;
	}

	void clearTarget(const Target& target, float r, float g, float b, float a)
	{
		glad_glBindFramebuffer(GL_FRAMEBUFFER, target.fbo);
		glad_glDisable(GL_SCISSOR_TEST);
		glad_glViewport(0, 0, target.width, target.height);
		glad_glClearColor(r, g, b, a);
		glad_glClear(GL_COLOR_BUFFER_BIT);
	}

	std::vector<std::uint8_t> readTarget(const Target& target)
	{
		std::vector<std::uint8_t> pixels(static_cast<std::size_t>(target.width) * static_cast<std::size_t>(target.height) * 4u, 0);
		glad_glBindFramebuffer(GL_READ_FRAMEBUFFER, target.fbo);
		glad_glPixelStorei(GL_PACK_ALIGNMENT, 1);
		glad_glReadPixels(0, 0, target.width, target.height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
		glad_glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
		return pixels;
	}

	// Pixels are addressed in top-left coordinates, like the packet clips.
	std::uint8_t channel(const std::vector<std::uint8_t>& pixels, const Target& target, int x, int yTop, int component)
	{
		const std::size_t row = static_cast<std::size_t>(target.height - 1 - yTop);
		return pixels[(row * static_cast<std::size_t>(target.width) + static_cast<std::size_t>(x)) * 4u + static_cast<std::size_t>(component)];
	}

	bool pixelNear(const std::vector<std::uint8_t>& pixels, const Target& target, int x, int yTop, double r, double g, double b, double a, double tolerance = 3.0)
	{
		const double got[4] = { static_cast<double>(channel(pixels, target, x, yTop, 0)), static_cast<double>(channel(pixels, target, x, yTop, 1)),
			static_cast<double>(channel(pixels, target, x, yTop, 2)), static_cast<double>(channel(pixels, target, x, yTop, 3)) };
		const double want[4] = { r, g, b, a };
		for (int i = 0; i < 4; ++i)
		{
			if (std::fabs(got[i] - want[i]) > tolerance)
			{
				return false;
			}
		}
		return true;
	}

	std::string pixelText(const std::vector<std::uint8_t>& pixels, const Target& target, int x, int yTop)
	{
		return "(" + std::to_string(channel(pixels, target, x, yTop, 0)) + "," + std::to_string(channel(pixels, target, x, yTop, 1)) + "," +
			std::to_string(channel(pixels, target, x, yTop, 2)) + "," + std::to_string(channel(pixels, target, x, yTop, 3)) + ")";
	}

	bool targetEmpty(const std::vector<std::uint8_t>& pixels, double r, double g, double b, double a, double tolerance = 1.0)
	{
		for (std::size_t i = 0; i + 3 < pixels.size(); i += 4)
		{
			if (std::fabs(static_cast<double>(pixels[i]) - r) > tolerance || std::fabs(static_cast<double>(pixels[i + 1]) - g) > tolerance ||
				std::fabs(static_cast<double>(pixels[i + 2]) - b) > tolerance || std::fabs(static_cast<double>(pixels[i + 3]) - a) > tolerance)
			{
				return false;
			}
		}
		return true;
	}

	GLuint compileDummyShader(GLenum type, const char* source)
	{
		const GLuint shader = glad_glCreateShader(type);
		glad_glShaderSource(shader, 1, &source, nullptr);
		glad_glCompileShader(shader);
		GLint ok = GL_FALSE;
		glad_glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
		return ok == GL_TRUE ? shader : 0;
	}

	GLuint createDummyProgram()
	{
		const char* vsSource = "#version 460 core\nvoid main() { gl_Position = vec4(0.0, 0.0, 0.0, 1.0); }\n";
		const char* fsSource = "#version 460 core\nout vec4 o;\nvoid main() { o = vec4(1.0); }\n";
		const GLuint vs = compileDummyShader(GL_VERTEX_SHADER, vsSource);
		const GLuint fs = compileDummyShader(GL_FRAGMENT_SHADER, fsSource);
		const GLuint program = glad_glCreateProgram();
		if (program != 0)
		{
			if (vs != 0)
			{
				glad_glAttachShader(program, vs);
			}
			if (fs != 0)
			{
				glad_glAttachShader(program, fs);
			}
			glad_glLinkProgram(program);
			GLint ok = GL_FALSE;
			glad_glGetProgramiv(program, GL_LINK_STATUS, &ok);
			if (ok != GL_TRUE)
			{
				glad_glDeleteProgram(program);
				return 0;
			}
		}
		if (vs != 0)
		{
			glad_glDeleteShader(vs);
		}
		if (fs != 0)
		{
			glad_glDeleteShader(fs);
		}
		return program;
	}

	// ---- packet builders ---------------------------------------------------

	constexpr std::uint32_t kRed = 0xff0000ffu;   // R=255 G=0 B=0 A=255
	constexpr std::uint32_t kGreen = 0xff00ff00u; // R=0 G=255 B=0 A=255
	constexpr std::uint32_t kBlue = 0xffff0000u;  // R=0 G=0 B=255 A=255
	constexpr std::uint32_t kWhite = 0xffffffffu;
	constexpr std::uint32_t kYellow = 0xff00ffffu; // R=255 G=255 B=0 A=255

	std::uint32_t packColor(int r, int g, int b, int a = 255)
	{
		return static_cast<std::uint32_t>(r & 0xff) | (static_cast<std::uint32_t>(g & 0xff) << 8) | (static_cast<std::uint32_t>(b & 0xff) << 16) |
			(static_cast<std::uint32_t>(a & 0xff) << 24);
	}

	void addQuad(GL_RUNTIME::UI::UiPacket& packet, float x0, float y0, float x1, float y1, std::uint32_t color, float clipX, float clipY, float clipWidth,
		float clipHeight, std::uint32_t texture = GL_RUNTIME::UI::kNoTexture, float u0 = 0.0f, float v0 = 0.0f, float u1 = 1.0f, float v1 = 1.0f)
	{
		const std::uint32_t base = static_cast<std::uint32_t>(packet.vertices.size());
		packet.vertices.push_back(GL_RUNTIME::UI::UiVertex{ x0, y0, u0, v0, color });
		packet.vertices.push_back(GL_RUNTIME::UI::UiVertex{ x1, y0, u1, v0, color });
		packet.vertices.push_back(GL_RUNTIME::UI::UiVertex{ x1, y1, u1, v1, color });
		packet.vertices.push_back(GL_RUNTIME::UI::UiVertex{ x0, y1, u0, v1, color });
		GL_RUNTIME::UI::UiDrawCommand command;
		command.texture = texture;
		command.indexOffset = static_cast<std::uint32_t>(packet.indices.size());
		command.indexCount = 6;
		command.clipX = clipX;
		command.clipY = clipY;
		command.clipWidth = clipWidth;
		command.clipHeight = clipHeight;
		packet.indices.push_back(base + 0);
		packet.indices.push_back(base + 1);
		packet.indices.push_back(base + 2);
		packet.indices.push_back(base + 0);
		packet.indices.push_back(base + 2);
		packet.indices.push_back(base + 3);
		packet.commands.push_back(command);
	}

	GL_RUNTIME::UI::UiPacket makeSolidPacket()
	{
		GL_RUNTIME::UI::UiPacket packet;
		packet.displayWidth = 64.0f;
		packet.displayHeight = 64.0f;
		addQuad(packet, 10.0f, 10.0f, 30.0f, 30.0f, kRed, 0.0f, 0.0f, 64.0f, 64.0f);
		return packet;
	}

	struct Atlas
	{
		std::uint64_t digest{ 0 };
		GL_RUNTIME::UI::UiFontAtlas value;
	};

	Atlas makeAtlas(int width, int height, int kind)
	{
		Atlas atlas;
		atlas.value.width = static_cast<std::uint32_t>(width);
		atlas.value.height = static_cast<std::uint32_t>(height);
		atlas.value.rgba.assign(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4u, 0);
		for (int y = 0; y < height; ++y)
		{
			for (int x = 0; x < width; ++x)
			{
				std::uint8_t* texel = &atlas.value.rgba[(static_cast<std::size_t>(y) * static_cast<std::size_t>(width) + static_cast<std::size_t>(x)) * 4u];
				switch (kind)
				{
				case 0: // "split": left half opaque white, right half white with alpha 128
					texel[0] = 255;
					texel[1] = 255;
					texel[2] = 255;
					texel[3] = x < width / 2 ? 255 : 128;
					break;
				case 1: // opaque green
					texel[0] = 0;
					texel[1] = 255;
					texel[2] = 0;
					texel[3] = 255;
					break;
				case 2: // opaque blue
					texel[0] = 0;
					texel[1] = 0;
					texel[2] = 255;
					texel[3] = 255;
					break;
				case 3: // opaque red
					texel[0] = 255;
					texel[1] = 0;
					texel[2] = 0;
					texel[3] = 255;
					break;
				default: // opaque yellow
					texel[0] = 255;
					texel[1] = 255;
					texel[2] = 0;
					texel[3] = 255;
					break;
				}
			}
		}
		atlas.value.digest = GL_RUNTIME::UI::uiFontAtlasDigest(atlas.value.rgba.data(), atlas.value.width, atlas.value.height);
		atlas.digest = atlas.value.digest;
		return atlas;
	}

	GL_RUNTIME::UI::UiPacket makeFontPacket(const Atlas& atlas, bool withPixels, std::uint32_t vertexColor = kWhite)
	{
		GL_RUNTIME::UI::UiPacket packet;
		packet.displayWidth = 64.0f;
		packet.displayHeight = 64.0f;
		addQuad(packet, 0.0f, 0.0f, 64.0f, 64.0f, vertexColor, 0.0f, 0.0f, 64.0f, 64.0f, GL_RUNTIME::UI::kFontAtlasTexture);
		packet.fontDigest = atlas.digest;
		if (withPixels)
		{
			packet.hasFontAtlas = true;
			packet.fontAtlas = atlas.value;
		}
		return packet;
	}

	GL_RUNTIME::UI::UiPacket makeOldFontPacket(std::uint64_t digest)
	{
		GL_RUNTIME::UI::UiPacket packet;
		packet.displayWidth = 64.0f;
		packet.displayHeight = 64.0f;
		addQuad(packet, 0.0f, 0.0f, 64.0f, 64.0f, kWhite, 0.0f, 0.0f, 64.0f, 64.0f, GL_RUNTIME::UI::kFontAtlasTexture);
		packet.fontDigest = digest;
		return packet;
	}

	struct GateCounters
	{
		std::uint64_t allowed{ 0 };
		std::uint64_t rejected{ 0 };
	};

	GateCounters gateNow()
	{
		return GateCounters{ GL_RHI::glOwnerGateAllowedCalls(), GL_RHI::glOwnerGateRejectedCalls() };
	}

	GLenum takeGlError()
	{
		return glad_glGetError();
	}
} // namespace

int main()
{
	// ---- GLFW + OpenGL 4.6 core context (hidden window) -------------------
	if (glfwInit() != GLFW_TRUE)
	{
		std::cout << "GL_UI_DRAW setup=glfwInit-failed\n";
		return 2;
	}
	glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
	glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 4);
	glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 6);
	glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
	GLFWwindow* window = glfwCreateWindow(64, 64, "gl-ui-draw-test", nullptr, nullptr);
	if (window == nullptr)
	{
		std::cout << "GL_UI_DRAW setup=glfwCreateWindow-failed\n";
		glfwTerminate();
		return 2;
	}
	glfwMakeContextCurrent(window);
	if (gladLoadGLLoader(reinterpret_cast<GLADloadproc>(glfwGetProcAddress)) == 0)
	{
		std::cout << "GL_UI_DRAW setup=gladLoadGLLoader-failed\n";
		glfwDestroyWindow(window);
		glfwTerminate();
		return 2;
	}
	GL_RHI::bindGlOwnerThread();
	{
		const char* version = reinterpret_cast<const char*>(glad_glGetString(GL_VERSION));
		const char* renderer = reinterpret_cast<const char*>(glad_glGetString(GL_RENDERER));
		std::cout << "GL_UI_DRAW info version=" << (version ? version : "?") << " renderer=" << (renderer ? renderer : "?") << "\n";
	}

	const Target target64 = createTarget(64, 64);
	const Target target32 = createTarget(32, 16);

	GL_RHI::GlUiDraw drawer;
	std::string initError;

	// ---- 1. fresh initialization ------------------------------------------
	{
		const GateCounters before = gateNow();
		const bool ok = drawer.ensureInitialized(&initError);
		const GateCounters after = gateNow();
		check("init-fresh", ok && initError.empty() && drawer.initialized() && !drawer.released() && drawer.cachedFontTextures() == 0 && drawer.lastError().empty() &&
			after.allowed > before.allowed && after.rejected == before.rejected && takeGlError() == GL_NO_ERROR,
			"ok=" + std::to_string(ok ? 1 : 0) + " err=" + initError + " initialized=" + std::to_string(drawer.initialized() ? 1 : 0) + " cached=" +
				std::to_string(drawer.cachedFontTextures()) + " gateAllowedDelta=" + std::to_string(after.allowed - before.allowed));
		std::string secondError;
		const bool again = drawer.ensureInitialized(&secondError);
		check("init-idempotent", again && secondError.empty() && drawer.initialized(),
			"ok=" + std::to_string(again ? 1 : 0) + " err=" + secondError);
	}

	// ---- 2. empty packet: ok, no GL calls, state untouched -----------------
	{
		GL_RUNTIME::UI::UiPacket empty;
		const GateCounters before = gateNow();
		const GL_RHI::UiDrawStats statsBefore = drawer.stats();
		const GL_RHI::GlUiDrawResult result = drawer.draw(empty, 64, 64);
		const GateCounters after = gateNow();
		const GL_RHI::UiDrawStats statsAfter = drawer.stats();
		check("empty-packet", result.ok && result.error.empty() && statsAfter.draws == statsBefore.draws && statsAfter.skippedDraws == statsBefore.skippedDraws &&
			statsAfter.stateRestores == statsBefore.stateRestores && after.allowed == before.allowed && after.rejected == before.rejected && takeGlError() == GL_NO_ERROR,
			"ok=" + std::to_string(result.ok ? 1 : 0) + " err=" + result.error + " gateAllowedDelta=" + std::to_string(after.allowed - before.allowed));
	}

	// ---- 3. invalid packets: rejected before any GL call -------------------
	{
		bool allGood = true;
		std::string detail;
		{
			// Command references the font atlas but has no digest.
			GL_RUNTIME::UI::UiPacket packet = makeOldFontPacket(0);
			const GateCounters before = gateNow();
			const GL_RHI::GlUiDrawResult result = drawer.draw(packet, 64, 64);
			const GateCounters after = gateNow();
			const bool ok = !result.ok && result.error == "invalid-packet" && drawer.lastError() == "invalid-packet" && after.allowed == before.allowed;
			allGood = allGood && ok;
			detail += "missingDigest=" + std::to_string(ok ? 1 : 0);
		}
		{
			// Index out of range.
			GL_RUNTIME::UI::UiPacket packet = makeSolidPacket();
			packet.indices[2] = 99;
			const GL_RHI::GlUiDrawResult result = drawer.draw(packet, 64, 64);
			const bool ok = !result.ok && result.error == "invalid-packet";
			allGood = allGood && ok;
			detail += ",badIndex=" + std::to_string(ok ? 1 : 0);
		}
		{
			// Non-finite clip rectangle (NaN).
			GL_RUNTIME::UI::UiPacket packet = makeSolidPacket();
			packet.commands[0].clipX = std::nanf("");
			const GL_RHI::GlUiDrawResult result = drawer.draw(packet, 64, 64);
			const bool ok = !result.ok && result.error == "invalid-packet";
			allGood = allGood && ok;
			detail += ",badClip=" + std::to_string(ok ? 1 : 0);
		}
		check("invalid-packet", allGood && takeGlError() == GL_NO_ERROR, detail);
	}

	// ---- 4. solid quad, no clip: pixel and stats assertions ----------------
	{
		clearTarget(target64, 0.0f, 0.0f, 0.0f, 1.0f);
		const GL_RHI::UiDrawStats before = drawer.stats();
		const GL_RHI::GlUiDrawResult result = drawer.draw(makeSolidPacket(), 64, 64);
		const GL_RHI::UiDrawStats after = drawer.stats();
		const std::vector<std::uint8_t> pixels = readTarget(target64);
		const bool statsOk = result.ok && after.draws == before.draws + 1 && after.vertices == before.vertices + 6 && after.indices == before.indices + 6 &&
			after.skippedDraws == before.skippedDraws && after.stateRestores == before.stateRestores + 1;
		const bool pixelsOk = pixelNear(pixels, target64, 20, 20, 255, 0, 0, 255) && pixelNear(pixels, target64, 10, 10, 255, 0, 0, 255) &&
			pixelNear(pixels, target64, 29, 29, 255, 0, 0, 255) && pixelNear(pixels, target64, 9, 9, 0, 0, 0, 255) &&
			pixelNear(pixels, target64, 30, 30, 0, 0, 0, 255) && pixelNear(pixels, target64, 5, 50, 0, 0, 0, 255);
		check("solid-quad-pixels-and-stats", statsOk && pixelsOk && takeGlError() == GL_NO_ERROR,
			"statsOk=" + std::to_string(statsOk ? 1 : 0) + " pixelsOk=" + std::to_string(pixelsOk ? 1 : 0) + " center=" + pixelText(pixels, target64, 20, 20) +
				" corner=" + pixelText(pixels, target64, 9, 9));
	}

	// ---- 5. alpha blend over a coloured background --------------------------
	{
		clearTarget(target64, 0.1f, 0.2f, 0.3f, 1.0f);
		GL_RUNTIME::UI::UiPacket packet;
		packet.displayWidth = 64.0f;
		packet.displayHeight = 64.0f;
		addQuad(packet, 0.0f, 0.0f, 64.0f, 64.0f, packColor(255, 0, 0, 128), 0.0f, 0.0f, 64.0f, 64.0f);
		const GL_RHI::GlUiDrawResult result = drawer.draw(packet, 64, 64);
		const std::vector<std::uint8_t> pixels = readTarget(target64);
		const double srcAlpha = 128.0 / 255.0;
		// SRC_ALPHA / ONE_MINUS_SRC_ALPHA for RGB, ONE / ONE_MINUS_SRC_ALPHA for alpha.
		const double expectR = 255.0 * srcAlpha + 0.1 * 255.0 * (1.0 - srcAlpha);
		const double expectG = 0.0 * srcAlpha + 0.2 * 255.0 * (1.0 - srcAlpha);
		const double expectB = 0.0 * srcAlpha + 0.3 * 255.0 * (1.0 - srcAlpha);
		const double expectA = 255.0 * srcAlpha + 1.0 * 255.0 * (1.0 - srcAlpha);
		const bool pixelsOk = pixelNear(pixels, target64, 32, 32, expectR, expectG, expectB, expectA, 3.0) && pixelNear(pixels, target64, 5, 5, expectR, expectG, expectB, expectA, 3.0);
		check("alpha-blend-over-background", result.ok && pixelsOk && takeGlError() == GL_NO_ERROR,
			"expect=(" + num(expectR) + "," + num(expectG) + "," + num(expectB) + "," + num(expectA) + ") got=" + pixelText(pixels, target64, 32, 32));
	}

	// ---- 6. partial clip: only clipped pixels change -------------------------
	{
		clearTarget(target64, 0.0f, 0.0f, 0.0f, 1.0f);
		GL_RUNTIME::UI::UiPacket packet;
		packet.displayWidth = 64.0f;
		packet.displayHeight = 64.0f;
		addQuad(packet, 0.0f, 0.0f, 64.0f, 64.0f, kBlue, 40.0f, 40.0f, 10.0f, 10.0f);
		const GL_RHI::UiDrawStats before = drawer.stats();
		const GL_RHI::GlUiDrawResult result = drawer.draw(packet, 64, 64);
		const GL_RHI::UiDrawStats after = drawer.stats();
		const std::vector<std::uint8_t> pixels = readTarget(target64);
		const bool pixelsOk = pixelNear(pixels, target64, 40, 40, 0, 0, 255, 255) && pixelNear(pixels, target64, 49, 49, 0, 0, 255, 255) &&
			pixelNear(pixels, target64, 39, 40, 0, 0, 0, 255) && pixelNear(pixels, target64, 50, 40, 0, 0, 0, 255) &&
			pixelNear(pixels, target64, 40, 39, 0, 0, 0, 255) && pixelNear(pixels, target64, 40, 50, 0, 0, 0, 255);
		check("clip-partial-pixels", result.ok && after.draws == before.draws + 1 && after.skippedDraws == before.skippedDraws && pixelsOk && takeGlError() == GL_NO_ERROR,
			"pixelsOk=" + std::to_string(pixelsOk ? 1 : 0) + " inside=" + pixelText(pixels, target64, 45, 45) + " outside=" + pixelText(pixels, target64, 39, 40));
	}

	// ---- 7. fractional clip rounding + negative geometry + clamped clips -----
	{
		clearTarget(target64, 0.0f, 0.0f, 0.0f, 1.0f);
		GL_RUNTIME::UI::UiPacket packet;
		packet.displayWidth = 64.0f;
		packet.displayHeight = 64.0f;
		// (a) fractional clip: floor(10.3)=10, ceil(15.3)=16, floor(20.2)=20, ceil(24.2)=25.
		addQuad(packet, 0.0f, 0.0f, 64.0f, 64.0f, kYellow, 10.3f, 20.2f, 5.0f, 4.0f);
		const GL_RHI::GlUiDrawResult resultA = drawer.draw(packet, 64, 64);
		const std::vector<std::uint8_t> pixelsA = readTarget(target64);
		const bool fractionalOk = pixelNear(pixelsA, target64, 10, 20, 255, 255, 0, 255) && pixelNear(pixelsA, target64, 15, 24, 255, 255, 0, 255) &&
			pixelNear(pixelsA, target64, 9, 20, 0, 0, 0, 255) && pixelNear(pixelsA, target64, 16, 20, 0, 0, 0, 255) &&
			pixelNear(pixelsA, target64, 10, 19, 0, 0, 0, 255) && pixelNear(pixelsA, target64, 10, 25, 0, 0, 0, 255) &&
			pixelNear(pixelsA, target64, 15, 20, 255, 255, 0, 255) && pixelNear(pixelsA, target64, 10, 24, 255, 255, 0, 255);

		// (b) geometry with negative coordinates, clip clamped to [0,64).
		clearTarget(target64, 0.0f, 0.0f, 0.0f, 1.0f);
		GL_RUNTIME::UI::UiPacket negative;
		negative.displayWidth = 64.0f;
		negative.displayHeight = 64.0f;
		addQuad(negative, -5.0f, -5.0f, 10.0f, 10.0f, kRed, -20.0f, -20.0f, 40.0f, 40.0f);
		const GL_RHI::GlUiDrawResult resultB = drawer.draw(negative, 64, 64);
		const std::vector<std::uint8_t> pixelsB = readTarget(target64);
		const bool negativeOk = pixelNear(pixelsB, target64, 0, 0, 255, 0, 0, 255) && pixelNear(pixelsB, target64, 9, 9, 255, 0, 0, 255) &&
			pixelNear(pixelsB, target64, 10, 10, 0, 0, 0, 255) && pixelNear(pixelsB, target64, 12, 2, 0, 0, 0, 255);

		// (c) clip exceeding the framebuffer on the right/bottom: clamped to 64.
		clearTarget(target64, 0.0f, 0.0f, 0.0f, 1.0f);
		GL_RUNTIME::UI::UiPacket clamped;
		clamped.displayWidth = 64.0f;
		clamped.displayHeight = 64.0f;
		addQuad(clamped, 0.0f, 0.0f, 64.0f, 64.0f, kGreen, 60.0f, 60.0f, 100.0f, 100.0f);
		const GL_RHI::GlUiDrawResult resultC = drawer.draw(clamped, 64, 64);
		const std::vector<std::uint8_t> pixelsC = readTarget(target64);
		const bool clampedOk = pixelNear(pixelsC, target64, 60, 60, 0, 255, 0, 255) && pixelNear(pixelsC, target64, 63, 63, 0, 255, 0, 255) &&
			pixelNear(pixelsC, target64, 59, 62, 0, 0, 0, 255) && pixelNear(pixelsC, target64, 62, 59, 0, 0, 0, 255);

		check("clip-rounding-and-bounds", resultA.ok && resultB.ok && resultC.ok && fractionalOk && negativeOk && clampedOk && takeGlError() == GL_NO_ERROR,
			"fractional=" + std::to_string(fractionalOk ? 1 : 0) + ",negative=" + std::to_string(negativeOk ? 1 : 0) + ",clamped=" + std::to_string(clampedOk ? 1 : 0));
	}

	// ---- 8. fully clipped / empty clips are skipped, no draw ----------------
	{
		clearTarget(target64, 0.0f, 0.0f, 0.0f, 1.0f);
		GL_RUNTIME::UI::UiPacket packet;
		packet.displayWidth = 64.0f;
		packet.displayHeight = 64.0f;
		addQuad(packet, 0.0f, 0.0f, 64.0f, 64.0f, kBlue, 100.0f, 100.0f, 10.0f, 10.0f);   // outside right/bottom
		addQuad(packet, 0.0f, 0.0f, 64.0f, 64.0f, kBlue, -10.0f, 0.0f, 5.0f, 10.0f);       // outside left
		addQuad(packet, 0.0f, 0.0f, 64.0f, 64.0f, kBlue, 0.0f, 0.0f, 0.0f, 10.0f);          // zero width
		addQuad(packet, 0.0f, 0.0f, 64.0f, 64.0f, kBlue, 0.0f, 0.0f, 10.0f, -4.0f);         // negative height
		const GL_RHI::UiDrawStats before = drawer.stats();
		const GL_RHI::GlUiDrawResult result = drawer.draw(packet, 64, 64);
		const GL_RHI::UiDrawStats after = drawer.stats();
		const std::vector<std::uint8_t> pixels = readTarget(target64);
		check("clip-skipped-commands", result.ok && after.draws == before.draws && after.skippedDraws == before.skippedDraws + 4 && after.vertices == before.vertices &&
			after.indices == before.indices && targetEmpty(pixels, 0, 0, 0, 255) && takeGlError() == GL_NO_ERROR,
			"drawsDelta=" + std::to_string(after.draws - before.draws) + " skippedDelta=" + std::to_string(after.skippedDraws - before.skippedDraws));
	}

	// ---- 9. multi-command stats + zero pixel framebuffer ----------------------
	{
		clearTarget(target64, 0.0f, 0.0f, 0.0f, 1.0f);
		GL_RUNTIME::UI::UiPacket packet;
		packet.displayWidth = 64.0f;
		packet.displayHeight = 64.0f;
		addQuad(packet, 0.0f, 0.0f, 30.0f, 30.0f, kRed, 0.0f, 0.0f, 64.0f, 64.0f);
		addQuad(packet, 0.0f, 0.0f, 64.0f, 64.0f, kBlue, 100.0f, 0.0f, 10.0f, 10.0f);
		addQuad(packet, 0.0f, 0.0f, 64.0f, 64.0f, kBlue, 0.0f, 0.0f, 0.0f, 10.0f);
		addQuad(packet, 32.0f, 0.0f, 64.0f, 30.0f, kGreen, 32.0f, 0.0f, 32.0f, 30.0f);
		const GL_RHI::UiDrawStats before = drawer.stats();
		const GL_RHI::GlUiDrawResult result = drawer.draw(packet, 64, 64);
		const GL_RHI::UiDrawStats after = drawer.stats();
		const std::vector<std::uint8_t> pixels = readTarget(target64);
		const bool pixelsOk = pixelNear(pixels, target64, 20, 20, 255, 0, 0, 255) && pixelNear(pixels, target64, 50, 20, 0, 255, 0, 255) &&
			pixelNear(pixels, target64, 20, 50, 0, 0, 0, 255) && pixelNear(pixels, target64, 5, 5, 255, 0, 0, 255) &&
			pixelNear(pixels, target64, 40, 5, 0, 255, 0, 255);
		check("multi-command-and-stats", result.ok && after.draws == before.draws + 2 && after.skippedDraws == before.skippedDraws + 2 &&
			after.vertices == before.vertices + 12 && after.indices == before.indices + 12 && pixelsOk && takeGlError() == GL_NO_ERROR,
			"drawsDelta=" + std::to_string(after.draws - before.draws) + " skippedDelta=" + std::to_string(after.skippedDraws - before.skippedDraws) +
				" verticesDelta=" + std::to_string(after.vertices - before.vertices));

		// Zero-sized framebuffer: every command is skipped and no GL call is made.
		const GateCounters gateBefore = gateNow();
		const GL_RHI::UiDrawStats zeroBefore = drawer.stats();
		const GL_RHI::GlUiDrawResult zeroResult = drawer.draw(makeSolidPacket(), 0, 64);
		const GL_RHI::UiDrawStats zeroAfter = drawer.stats();
		const GateCounters gateAfter = gateNow();
		check("zero-framebuffer-skipped", zeroResult.ok && zeroAfter.draws == zeroBefore.draws && zeroAfter.skippedDraws == zeroBefore.skippedDraws + 1 &&
			gateAfter.allowed == gateBefore.allowed && takeGlError() == GL_NO_ERROR,
			"ok=" + std::to_string(zeroResult.ok ? 1 : 0) + " skippedDelta=" + std::to_string(zeroAfter.skippedDraws - zeroBefore.skippedDraws) +
				" gateAllowedDelta=" + std::to_string(gateAfter.allowed - gateBefore.allowed));
	}

	// ---- 10. projection follows the requested framebuffer size --------------
	{
		clearTarget(target32, 0.0f, 0.0f, 0.0f, 1.0f);
		GL_RUNTIME::UI::UiPacket packet;
		packet.displayWidth = 32.0f;
		packet.displayHeight = 16.0f;
		addQuad(packet, 8.0f, 4.0f, 24.0f, 12.0f, kRed, 0.0f, 0.0f, 32.0f, 16.0f);
		const GL_RHI::GlUiDrawResult result = drawer.draw(packet, 32, 16);
		const std::vector<std::uint8_t> pixels = readTarget(target32);
		const bool pixelsOk = pixelNear(pixels, target32, 16, 8, 255, 0, 0, 255) && pixelNear(pixels, target32, 8, 4, 255, 0, 0, 255) &&
			pixelNear(pixels, target32, 7, 8, 0, 0, 0, 255) && pixelNear(pixels, target32, 24, 8, 0, 0, 0, 255) &&
			pixelNear(pixels, target32, 16, 3, 0, 0, 0, 255) && pixelNear(pixels, target32, 16, 12, 0, 0, 0, 255);

		clearTarget(target32, 0.0f, 0.0f, 0.0f, 1.0f);
		GL_RUNTIME::UI::UiPacket full;
		full.displayWidth = 32.0f;
		full.displayHeight = 16.0f;
		addQuad(full, 0.0f, 0.0f, 32.0f, 16.0f, kGreen, 0.0f, 0.0f, 32.0f, 16.0f);
		const GL_RHI::GlUiDrawResult fullResult = drawer.draw(full, 32, 16);
		const std::vector<std::uint8_t> fullPixels = readTarget(target32);
		const bool fullOk = pixelNear(fullPixels, target32, 0, 0, 0, 255, 0, 255) && pixelNear(fullPixels, target32, 31, 15, 0, 255, 0, 255) &&
			pixelNear(fullPixels, target32, 16, 8, 0, 255, 0, 255);
		check("framebuffer-size-projection", result.ok && fullResult.ok && pixelsOk && fullOk && takeGlError() == GL_NO_ERROR,
			"quad=" + std::to_string(pixelsOk ? 1 : 0) + ",full=" + std::to_string(fullOk ? 1 : 0));
	}

	// ---- 11. GL state save / restore around a successful draw ----------------
	{
		clearTarget(target64, 0.0f, 0.0f, 0.0f, 1.0f);
		const GLuint dummyProgram = createDummyProgram();
		GLuint dummyVao = 0;
		GLuint dummyVbo = 0;
		GLuint dummyTex0 = 0;
		GLuint dummyTex1 = 0;
		glad_glGenVertexArrays(1, &dummyVao);
		glad_glGenBuffers(1, &dummyVbo);
		glad_glGenTextures(1, &dummyTex0);
		glad_glGenTextures(1, &dummyTex1);
		glad_glBindTexture(GL_TEXTURE_2D, dummyTex0);

		// Deliberately non-default state in every category the drawer touches.
		glad_glUseProgram(dummyProgram);
		glad_glBindVertexArray(dummyVao);
		glad_glBindBuffer(GL_ARRAY_BUFFER, dummyVbo);
		glad_glActiveTexture(GL_TEXTURE1);
		glad_glBindTexture(GL_TEXTURE_2D, dummyTex1);
		glad_glDisable(GL_BLEND);
		glad_glEnable(GL_DEPTH_TEST);
		glad_glEnable(GL_SCISSOR_TEST);
		glad_glScissor(3, 4, 5, 6);
		glad_glDisable(GL_CULL_FACE);
		glad_glViewport(2, 3, 20, 10);
		glad_glBlendEquationSeparate(GL_FUNC_SUBTRACT, GL_FUNC_ADD);
		glad_glBlendFuncSeparate(GL_ONE, GL_ZERO, GL_ONE, GL_ZERO);
		glad_glPixelStorei(GL_UNPACK_ALIGNMENT, 8);
		glad_glEnable(GL_CLIP_DISTANCE2);
		glad_glDisable(GL_CLIP_DISTANCE0);
		glad_glDisable(GL_CLIP_DISTANCE1);
		glad_glDisable(GL_CLIP_DISTANCE3);

		const GateCounters gateBefore = gateNow();
		const GL_RHI::UiDrawStats before = drawer.stats();
		const GL_RHI::GlUiDrawResult result = drawer.draw(makeSolidPacket(), 64, 64);
		const GateCounters gateAfter = gateNow();
		const GL_RHI::UiDrawStats after = drawer.stats();
		const std::vector<std::uint8_t> pixels = readTarget(target64);
		// Scissor test was active with a tiny box for the caller; the drawer must
		// not be affected by it, so the quad is fully drawn.
		const bool pixelOk = pixelNear(pixels, target64, 20, 20, 255, 0, 0, 255);

		auto query = [](GLenum name)
		{
			GLint value = -1;
			glad_glGetIntegerv(name, &value);
			return static_cast<int>(value);
		};
		bool restored = true;
		std::string failed;
		auto expect = [&](const char* label, bool ok)
		{
			if (!ok)
			{
				restored = false;
				failed += std::string(failed.empty() ? "" : ",") + label;
			}
		};
		expect("program", query(GL_CURRENT_PROGRAM) == static_cast<int>(dummyProgram));
		expect("vao", query(GL_VERTEX_ARRAY_BINDING) == static_cast<int>(dummyVao));
		expect("arrayBuffer", query(GL_ARRAY_BUFFER_BINDING) == static_cast<int>(dummyVbo));
		expect("activeTexture", query(GL_ACTIVE_TEXTURE) == static_cast<int>(GL_TEXTURE1));
		GLint textureOnUnit1 = 0;
		glad_glGetIntegerv(GL_TEXTURE_BINDING_2D, &textureOnUnit1);
		expect("textureUnit1", textureOnUnit1 == static_cast<int>(dummyTex1));
		glad_glActiveTexture(GL_TEXTURE0);
		const int textureOnUnit0 = query(GL_TEXTURE_BINDING_2D);
		glad_glActiveTexture(GL_TEXTURE1);
		expect("textureUnit0", textureOnUnit0 == static_cast<int>(dummyTex0));
		GLint viewport[4] = { 0, 0, 0, 0 };
		glad_glGetIntegerv(GL_VIEWPORT, viewport);
		expect("viewport", viewport[0] == 2 && viewport[1] == 3 && viewport[2] == 20 && viewport[3] == 10);
		expect("blendDisabled", glad_glIsEnabled(GL_BLEND) == GL_FALSE);
		expect("depthEnabled", glad_glIsEnabled(GL_DEPTH_TEST) == GL_TRUE);
		expect("scissorEnabled", glad_glIsEnabled(GL_SCISSOR_TEST) == GL_TRUE);
		expect("cullDisabled", glad_glIsEnabled(GL_CULL_FACE) == GL_FALSE);
		GLint scissorBox[4] = { 0, 0, 0, 0 };
		glad_glGetIntegerv(GL_SCISSOR_BOX, scissorBox);
		expect("scissorBox", scissorBox[0] == 3 && scissorBox[1] == 4 && scissorBox[2] == 5 && scissorBox[3] == 6);
		expect("blendSrcRgb", query(GL_BLEND_SRC_RGB) == static_cast<int>(GL_ONE));
		expect("blendDstRgb", query(GL_BLEND_DST_RGB) == static_cast<int>(GL_ZERO));
		expect("blendSrcAlpha", query(GL_BLEND_SRC_ALPHA) == static_cast<int>(GL_ONE));
		expect("blendDstAlpha", query(GL_BLEND_DST_ALPHA) == static_cast<int>(GL_ZERO));
		expect("blendEqRgb", query(GL_BLEND_EQUATION_RGB) == static_cast<int>(GL_FUNC_SUBTRACT));
		expect("blendEqAlpha", query(GL_BLEND_EQUATION_ALPHA) == static_cast<int>(GL_FUNC_ADD));
		expect("clip2Enabled", glad_glIsEnabled(GL_CLIP_DISTANCE2) == GL_TRUE);
		expect("clip0Disabled", glad_glIsEnabled(GL_CLIP_DISTANCE0) == GL_FALSE);
		expect("clip1Disabled", glad_glIsEnabled(GL_CLIP_DISTANCE1) == GL_FALSE);
		expect("clip3Disabled", glad_glIsEnabled(GL_CLIP_DISTANCE3) == GL_FALSE);
		expect("unpackAlignment", query(GL_UNPACK_ALIGNMENT) == 8);
		expect("stateRestores", after.stateRestores == before.stateRestores + 1);
		expect("pixel", pixelOk);
		expect("gateAllowed", gateAfter.allowed > gateBefore.allowed && gateAfter.rejected == gateBefore.rejected);
		expect("glError", takeGlError() == GL_NO_ERROR);

		check("state-save-restore", result.ok && restored, "restored=" + std::to_string(restored ? 1 : 0) + " failed=" + failed + " center=" + pixelText(pixels, target64, 20, 20));

		// Back to harness defaults.
		glad_glUseProgram(0);
		glad_glBindVertexArray(0);
		glad_glBindBuffer(GL_ARRAY_BUFFER, 0);
		glad_glActiveTexture(GL_TEXTURE0);
		glad_glBindTexture(GL_TEXTURE_2D, 0);
		glad_glActiveTexture(GL_TEXTURE1);
		glad_glBindTexture(GL_TEXTURE_2D, 0);
		glad_glActiveTexture(GL_TEXTURE0);
		glad_glDisable(GL_SCISSOR_TEST);
		glad_glDisable(GL_DEPTH_TEST);
		glad_glDisable(GL_CULL_FACE);
		glad_glEnable(GL_BLEND);
		glad_glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
		glad_glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
		glad_glDisable(GL_CLIP_DISTANCE0);
		glad_glDisable(GL_CLIP_DISTANCE1);
		glad_glDisable(GL_CLIP_DISTANCE2);
		glad_glDisable(GL_CLIP_DISTANCE3);
		glad_glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
		glad_glScissor(0, 0, 64, 64);
		glad_glDeleteTextures(1, &dummyTex0);
		glad_glDeleteTextures(1, &dummyTex1);
		glad_glDeleteBuffers(1, &dummyVbo);
		glad_glDeleteVertexArrays(1, &dummyVao);
		glad_glDeleteProgram(dummyProgram);
	}

	// ---- 12. font atlas upload, cache reuse, old packets, LRU ----------------
	{
		const Atlas atlasA = makeAtlas(4, 4, 0);
		const Atlas atlasB = makeAtlas(4, 4, 1);
		const Atlas atlasC = makeAtlas(4, 4, 2);
		const Atlas atlasD = makeAtlas(4, 4, 3);
		const Atlas atlasE = makeAtlas(4, 4, 4);

		// (a) first upload + pixel assertions (texture alpha * vertex colour).
		clearTarget(target64, 0.0f, 0.0f, 0.0f, 1.0f);
		GL_RHI::UiDrawStats before = drawer.stats();
		const GL_RHI::GlUiDrawResult first = drawer.draw(makeFontPacket(atlasA, true), 64, 64);
		GL_RHI::UiDrawStats after = drawer.stats();
		std::vector<std::uint8_t> pixels = readTarget(target64);
		// Right half texel alpha 128 over black -> RGB 128; output alpha follows
		// SRC_ALPHA-independent (ONE, ONE_MINUS_SRC_ALPHA) so it stays 255.
		const bool firstOk = first.ok && after.fontUploads == before.fontUploads + 1 && drawer.cachedFontTextures() == 1 && after.draws == before.draws + 1 &&
			pixelNear(pixels, target64, 8, 8, 255, 255, 255, 255) && pixelNear(pixels, target64, 56, 8, 128, 128, 128, 255, 4.0);
		check("font-first-upload-and-sample", firstOk && takeGlError() == GL_NO_ERROR,
			"uploadsDelta=" + std::to_string(after.fontUploads - before.fontUploads) + " cached=" + std::to_string(drawer.cachedFontTextures()) +
				" left=" + pixelText(pixels, target64, 8, 8) + " right=" + pixelText(pixels, target64, 56, 8));

		// (b) same digest sent again with pixels: cached, no re-upload.
		before = drawer.stats();
		const GL_RHI::GlUiDrawResult second = drawer.draw(makeFontPacket(atlasA, true), 64, 64);
		after = drawer.stats();
		pixels = readTarget(target64);
		const bool secondOk = second.ok && after.fontUploads == before.fontUploads && drawer.cachedFontTextures() == 1 &&
			pixelNear(pixels, target64, 8, 8, 255, 255, 255, 255);
		check("font-same-digest-reuses-cache", secondOk, "uploadsDelta=" + std::to_string(after.fontUploads - before.fontUploads));

		// (c) older packet without pixels still draws while the digest is cached.
		clearTarget(target64, 0.0f, 0.0f, 0.0f, 1.0f);
		before = drawer.stats();
		const GL_RHI::GlUiDrawResult old = drawer.draw(makeOldFontPacket(atlasA.digest), 64, 64);
		after = drawer.stats();
		pixels = readTarget(target64);
		const bool oldOk = old.ok && after.fontUploads == before.fontUploads && pixelNear(pixels, target64, 8, 8, 255, 255, 255, 255);
		check("font-old-packet-from-cache", oldOk, "ok=" + std::to_string(old.ok ? 1 : 0) + " err=" + old.error);

		// (d) unknown digest without pixels: rejected before touching GL/state.
		const Atlas unknown = makeAtlas(4, 4, 3);
		const GL_RUNTIME::UI::UiPacket unknownDigest = makeOldFontPacket(unknown.digest ^ 0x1234567ULL);
		const GateCounters gateBefore = gateNow();
		const GL_RHI::UiDrawStats unknownBefore = drawer.stats();
		const GL_RHI::GlUiDrawResult missing = drawer.draw(unknownDigest, 64, 64);
		const GateCounters gateAfter = gateNow();
		const GL_RHI::UiDrawStats unknownAfter = drawer.stats();
		check("font-missing-unknown-digest", !missing.ok && missing.error == "font-missing" && drawer.lastError() == "font-missing" &&
			gateAfter.allowed == gateBefore.allowed && unknownAfter.draws == unknownBefore.draws && unknownAfter.stateRestores == unknownBefore.stateRestores &&
			drawer.cachedFontTextures() == 1 && takeGlError() == GL_NO_ERROR,
			"ok=" + std::to_string(missing.ok ? 1 : 0) + " err=" + missing.error + " gateAllowedDelta=" + std::to_string(gateAfter.allowed - gateBefore.allowed));

		// (e) replace + LRU: touch A via an old packet, then add B/C/D/E.
		clearTarget(target64, 0.0f, 0.0f, 0.0f, 1.0f);
		before = drawer.stats();
		const GL_RHI::GlUiDrawResult green = drawer.draw(makeFontPacket(atlasB, true), 64, 64);
		after = drawer.stats();
		pixels = readTarget(target64);
		const bool greenOk = green.ok && after.fontUploads == before.fontUploads + 1 && drawer.cachedFontTextures() == 2 && pixelNear(pixels, target64, 8, 8, 0, 255, 0, 255);
		// Touch A (least recently used becomes B).
		const GL_RHI::GlUiDrawResult touchA = drawer.draw(makeOldFontPacket(atlasA.digest), 64, 64);
		const GL_RHI::GlUiDrawResult addC = drawer.draw(makeFontPacket(atlasC, true), 64, 64);
		const GL_RHI::GlUiDrawResult addD = drawer.draw(makeFontPacket(atlasD, true), 64, 64);
		const bool fullCache = addC.ok && addD.ok && drawer.cachedFontTextures() == 4;
		before = drawer.stats();
		const GL_RHI::GlUiDrawResult addE = drawer.draw(makeFontPacket(atlasE, true), 64, 64);
		after = drawer.stats();
		const bool evictedB = after.fontEvictions == before.fontEvictions + 1 && after.fontUploads == before.fontUploads + 1 && drawer.cachedFontTextures() == 4;
		// B was least recently used and is now gone; A survived because it was touched.
		const GL_RHI::GlUiDrawResult lostB = drawer.draw(makeOldFontPacket(atlasB.digest), 64, 64);
		clearTarget(target64, 0.0f, 0.0f, 0.0f, 1.0f);
		const GL_RHI::GlUiDrawResult keptA = drawer.draw(makeOldFontPacket(atlasA.digest), 64, 64);
		pixels = readTarget(target64);
		const bool keptAOk = keptA.ok && pixelNear(pixels, target64, 8, 8, 255, 255, 255, 255);
		// Re-uploading B evicts C (now the oldest, since A was touched), proving the LRU order.
		before = drawer.stats();
		const GL_RHI::GlUiDrawResult reB = drawer.draw(makeFontPacket(atlasB, true), 64, 64);
		after = drawer.stats();
		const bool reBOk = reB.ok && after.fontUploads == before.fontUploads + 1 && after.fontEvictions == before.fontEvictions + 1 && drawer.cachedFontTextures() == 4;
		const GL_RHI::GlUiDrawResult lostC = drawer.draw(makeOldFontPacket(atlasC.digest), 64, 64);
		clearTarget(target64, 0.0f, 0.0f, 0.0f, 1.0f);
		const GL_RHI::GlUiDrawResult keptA2 = drawer.draw(makeOldFontPacket(atlasA.digest), 64, 64);
		pixels = readTarget(target64);
		const bool keptA2Ok = keptA2.ok && pixelNear(pixels, target64, 8, 8, 255, 255, 255, 255);
		check("font-lru-eviction-order", greenOk && touchA.ok && fullCache && addE.ok && evictedB && !lostB.ok && lostB.error == "font-missing" && keptAOk && reBOk &&
			!lostC.ok && lostC.error == "font-missing" && keptA2Ok && takeGlError() == GL_NO_ERROR,
			"green=" + std::to_string(greenOk ? 1 : 0) + ",full=" + std::to_string(fullCache ? 1 : 0) + ",evictedB=" + std::to_string(evictedB ? 1 : 0) +
				",lostB=" + std::to_string(lostB.error == "font-missing" ? 1 : 0) + ",keptA=" + std::to_string(keptAOk ? 1 : 0) + ",reB=" + std::to_string(reBOk ? 1 : 0) +
				",lostC=" + std::to_string(lostC.error == "font-missing" ? 1 : 0) + ",keptA2=" + std::to_string(keptA2Ok ? 1 : 0) + " cached=" +
				std::to_string(drawer.cachedFontTextures()));

		// (f) texture * vertex colour modulation and vertex alpha blending.
		// atlasB is opaque green (0,255,0); vertex colour (255,128,64,128) gives
		// RGB (0,128,0), blended over black with alpha 128/255 -> (0,64,0,255).
		clearTarget(target64, 0.0f, 0.0f, 0.0f, 1.0f);
		const GL_RHI::GlUiDrawResult tinted = drawer.draw(makeFontPacket(atlasB, true, packColor(255, 128, 64, 128)), 64, 64);
		pixels = readTarget(target64);
		const bool tintedOk = tinted.ok && pixelNear(pixels, target64, 8, 8, 0, 64, 0, 255, 4.0) &&
			pixelNear(pixels, target64, 56, 56, 0, 64, 0, 255, 4.0);
		check("font-texture-times-vertex-colour", tintedOk && takeGlError() == GL_NO_ERROR,
			"ok=" + std::to_string(tinted.ok ? 1 : 0) + " got=" + pixelText(pixels, target64, 8, 8));
	}

	// ---- 13. wrong-thread rejection: no GL calls at all -----------------------
	{
		GL_RHI::GlUiDraw* fresh = new GL_RHI::GlUiDraw();
		clearTarget(target64, 0.0f, 0.0f, 0.0f, 1.0f);
		const GateCounters gateBefore = gateNow();
		const GL_RHI::UiDrawStats statsBefore = drawer.stats();
		const std::size_t cachedBefore = drawer.cachedFontTextures();

		bool drawOk = true;
		std::string drawError;
		bool releaseResult = true;
		bool freshInitOk = true;
		std::string freshError;
		std::thread worker([&]()
		{
			const GL_RHI::GlUiDrawResult result = drawer.draw(makeSolidPacket(), 64, 64);
			drawOk = result.ok;
			drawError = result.error;
			releaseResult = drawer.release();
			freshInitOk = fresh->ensureInitialized(&freshError);
		});
		worker.join();

		const GateCounters gateAfter = gateNow();
		const GL_RHI::UiDrawStats statsAfter = drawer.stats();
		const bool mainSideOk = !drawOk && drawError == "wrong-thread" && drawer.lastError() == "wrong-thread" && !releaseResult &&
			!freshInitOk && freshError == "wrong-thread" && fresh->lastError() == "wrong-thread" && !fresh->initialized() && !fresh->released() &&
			statsAfter.wrongThreadRejects == statsBefore.wrongThreadRejects + 1 && fresh->stats().wrongThreadRejects == 1 && !fresh->stats().draws &&
			drawer.initialized() && !drawer.released() && drawer.cachedFontTextures() == cachedBefore &&
			gateAfter.allowed == gateBefore.allowed && gateAfter.rejected == gateBefore.rejected && takeGlError() == GL_NO_ERROR;
		check("wrong-thread-draw-no-gl", mainSideOk,
			"drawError=" + drawError + " releaseResult=" + std::to_string(releaseResult ? 1 : 0) + " freshError=" + freshError + " gateAllowedDelta=" +
				std::to_string(gateAfter.allowed - gateBefore.allowed) + " gateRejectedDelta=" + std::to_string(gateAfter.rejected - gateBefore.rejected) +
				" wrongThreadRejectsDelta=" + std::to_string(statsAfter.wrongThreadRejects - statsBefore.wrongThreadRejects));

		// Owner thread still works after the rejected attempt; the fresh drawer
		// initializes now that it is called from the owner thread.
		clearTarget(target64, 0.0f, 0.0f, 0.0f, 1.0f);
		const GL_RHI::GlUiDrawResult mainDraw = drawer.draw(makeSolidPacket(), 64, 64);
		const std::vector<std::uint8_t> pixels = readTarget(target64);
		std::string freshError2;
		const bool freshOwnerInit = fresh->ensureInitialized(&freshError2);
		check("owner-draw-after-wrong-thread", mainDraw.ok && pixelNear(pixels, target64, 20, 20, 255, 0, 0, 255) && freshOwnerInit && fresh->initialized(),
			"mainOk=" + std::to_string(mainDraw.ok ? 1 : 0) + " freshInit=" + std::to_string(freshOwnerInit ? 1 : 0));
		delete fresh;
	}

	// ---- 14. no context: stable "no-context" error, no GL calls ---------------
	{
		glfwMakeContextCurrent(nullptr);
		GL_RHI::GlUiDraw noContext;
		std::string error;
		const GateCounters gateBefore = gateNow();
		const bool initOk = noContext.ensureInitialized(&error);
		const GL_RHI::GlUiDrawResult result = noContext.draw(makeSolidPacket(), 64, 64);
		const GateCounters gateAfter = gateNow();
		check("no-context-error", !initOk && error == "no-context" && noContext.lastError() == "no-context" && !noContext.initialized() && !noContext.released() &&
			!result.ok && result.error == "no-context" && gateAfter.allowed == gateBefore.allowed && gateAfter.rejected == gateBefore.rejected,
			"initOk=" + std::to_string(initOk ? 1 : 0) + " error=" + error + " drawError=" + result.error + " gateAllowedDelta=" + std::to_string(gateAfter.allowed - gateBefore.allowed));
		glfwMakeContextCurrent(window);
		std::string error2;
		const bool reOk = noContext.ensureInitialized(&error2);
		check("no-context-recovers-with-context", reOk && noContext.initialized() && noContext.release(), "ok=" + std::to_string(reOk ? 1 : 0) + " err=" + error2);
	}

	// ---- 15. release: deletes cache, idempotent, re-init works -----------------
	{
		const Atlas atlasA = makeAtlas(4, 4, 0);
		clearTarget(target64, 0.0f, 0.0f, 0.0f, 1.0f);
		const bool drewFont = drawer.draw(makeFontPacket(atlasA, true), 64, 64).ok;
		const std::size_t cachedBefore = drawer.cachedFontTextures();
		const bool releasedOnce = drawer.release();
		const bool flagsOk = releasedOnce && drawer.released() && !drawer.initialized() && drawer.cachedFontTextures() == 0;
		const GateCounters gateBefore = gateNow();
		const bool releasedTwice = drawer.release();
		const GateCounters gateAfter = gateNow();
		const bool idleReleaseOk = releasedTwice && gateAfter.allowed == gateBefore.allowed;
		// Drawing again re-creates the program/buffers; the font is uploaded again.
		clearTarget(target64, 0.0f, 0.0f, 0.0f, 1.0f);
		const GL_RHI::UiDrawStats before = drawer.stats();
		const GL_RHI::GlUiDrawResult redraw = drawer.draw(makeFontPacket(atlasA, true), 64, 64);
		const GL_RHI::UiDrawStats after = drawer.stats();
		const std::vector<std::uint8_t> pixels = readTarget(target64);
		const bool reinitOk = redraw.ok && drawer.initialized() && !drawer.released() && drawer.cachedFontTextures() == 1 &&
			after.fontUploads == before.fontUploads + 1 && pixelNear(pixels, target64, 8, 8, 255, 255, 255, 255);
		check("release-idempotent-and-reinit", drewFont && cachedBefore >= 1 && flagsOk && idleReleaseOk && reinitOk && takeGlError() == GL_NO_ERROR,
			"flagsOk=" + std::to_string(flagsOk ? 1 : 0) + " idleReleaseOk=" + std::to_string(idleReleaseOk ? 1 : 0) + " reinitOk=" + std::to_string(reinitOk ? 1 : 0) +
				" cachedAfterReinit=" + std::to_string(drawer.cachedFontTextures()));
	}

	// ---- 16. destructor: owner thread releases, wrong thread touches no GL -----
	{
		// Owner-thread destructor of an initialized drawer must clean up.
		{
			GL_RHI::GlUiDraw scoped;
			const bool ok = scoped.ensureInitialized();
			const GateCounters gateBefore = gateNow();
			(void)ok;
			if (ok)
			{
				clearTarget(target64, 0.0f, 0.0f, 0.0f, 1.0f);
				scoped.draw(makeSolidPacket(), 64, 64);
			}
			const GateCounters gateAfter = gateNow();
			check("owner-destructor-draws", ok && gateAfter.allowed > gateBefore.allowed, "initialized=" + std::to_string(ok ? 1 : 0));
		}

		// Wrong-thread destructor must not call GL.
		GL_RHI::GlUiDraw* leaked = new GL_RHI::GlUiDraw();
		const bool initOk = leaked->ensureInitialized();
		const GateCounters gateBefore = gateNow();
		std::thread worker([&]()
		{
			delete leaked;
		});
		worker.join();
		const GateCounters gateAfter = gateNow();
		check("wrong-thread-destructor-no-gl", initOk && gateAfter.allowed == gateBefore.allowed && gateAfter.rejected == gateBefore.rejected && takeGlError() == GL_NO_ERROR,
			"gateAllowedDelta=" + std::to_string(gateAfter.allowed - gateBefore.allowed) + " gateRejectedDelta=" + std::to_string(gateAfter.rejected - gateBefore.rejected));
	}

	// ---- 17. final release on the owner thread ---------------------------------
	{
		if (!drawer.released())
		{
			drawer.release();
		}
		check("final-release", drawer.released() && !drawer.initialized() && drawer.cachedFontTextures() == 0, "released=" + std::to_string(drawer.released() ? 1 : 0));

		glad_glBindFramebuffer(GL_FRAMEBUFFER, 0);
		glad_glDeleteFramebuffers(1, &target64.fbo);
		glad_glDeleteTextures(1, &target64.color);
		glad_glDeleteFramebuffers(1, &target32.fbo);
		glad_glDeleteTextures(1, &target32.color);
		glfwDestroyWindow(window);
		glfwTerminate();
	}

	const int passed = gChecks - gFailures;
	std::cout << "GL_UI_DRAW summary: checks=" << gChecks << " passed=" << passed << " failed=" << gFailures << " result=" << (gFailures == 0 ? "PASS" : "FAIL") << "\n";
	return gFailures == 0 ? 0 : 1;
}
