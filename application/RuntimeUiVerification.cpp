#include "RuntimeUiVerification.h"

#include "RuntimeGuiHost.h"
#include "RuntimeUiPacket.h"
#include "../renderer/rhi/gl/GlUiDraw.h"

#include "../third_party/glad/glad.h"
#include "../renderer/rhi/gl/GlOwnerGate.h"
#include "../third_party/GLFW/glfw3.h"
#include "../third_party/imgui/imgui.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <limits>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

// M6 / T22: real UI pipeline verification (case ui/T22).
//
// Real ImGui frame -> RuntimeGuiHost::freezeFrame -> UiPacket, pure CPU
// freeze/validate edge cases, then GL_RHI::GlUiDraw on the owner thread draws
// hand-built and host-frozen packets into a hidden 4.6 core window and reads
// the framebuffer back. Evidence goes to stdout only; PPM captures are written
// relative to the current working directory. See RuntimeUiVerification.h for
// the 30 sub-assertions and tools/ui_evidence.psm1 for the parser.

namespace GL_RUNTIME
{
	namespace
	{
		constexpr int kWindowWidth = 320;
		constexpr int kWindowHeight = 180;
		constexpr int kPlaneCount = 4;

		template <typename... Args>
		std::string text(const Args&... args)
		{
			std::ostringstream out;
			((out << args), ...);
			return out.str();
		}

		// The owner-gate macros for zero-argument GL entry points expand to a
		// trailing comma, so call them through GateInvoke explicitly.
		void gatedFinish()
		{
			::GL_RHI::GateInvoke<decltype(glad_glFinish)>::call("glFinish", glad_glFinish);
		}

		GLuint gatedCreateProgram()
		{
			return ::GL_RHI::GateInvoke<decltype(glad_glCreateProgram)>::call("glCreateProgram", glad_glCreateProgram);
		}

		std::string tokenOr(const std::string& value)
		{
			return value.empty() ? std::string("-") : value;
		}

		std::string hex64(std::uint64_t value)
		{
			char buffer[24];
			std::snprintf(buffer, sizeof(buffer), "%016llx", static_cast<unsigned long long>(value));
			return std::string(buffer);
		}

		std::string sanitizeObserved(const std::string& value)
		{
			std::string out;
			for (char c : value)
			{
				if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
				{
					out += '_';
				}
				else if (static_cast<unsigned char>(c) >= 32)
				{
					out += c;
				}
			}
			if (out.empty())
			{
				out = "-";
			}
			return out;
		}

		struct SubcheckLog
		{
			const char* id{ "T22" };
			int passed{ 0 };
			int failed{ 0 };

			void add(const std::string& name, bool ok, const std::string& observed)
			{
				if (ok)
				{
					++passed;
				}
				else
				{
					++failed;
				}
				std::cout << "FrameUiSubcheck id=" << id << " sub=" << name << " passed=" << (ok ? "yes" : "no")
					<< " observed=" << sanitizeObserved(observed) << "\n";
			}
		};

		std::uint32_t colorRgba(int r, int g, int b, int a = 255)
		{
			return static_cast<std::uint32_t>(r) | (static_cast<std::uint32_t>(g) << 8)
				| (static_cast<std::uint32_t>(b) << 16) | (static_cast<std::uint32_t>(a) << 24);
		}

		// ---------------------------------------------------------------
		// CPU packets (no GL, no ImGui)
		// ---------------------------------------------------------------

		UI::UiPacket makePacket(float width, float height, std::uint64_t frameId)
		{
			UI::UiPacket packet;
			packet.frameId = frameId;
			packet.displayWidth = width;
			packet.displayHeight = height;
			return packet;
		}

		void addQuad(UI::UiPacket& packet, float x0, float y0, float x1, float y1, std::uint32_t color,
			float clipX, float clipY, float clipWidth, float clipHeight,
			std::uint32_t texture = UI::kNoTexture, float u0 = 0.0f, float v0 = 0.0f, float u1 = 1.0f, float v1 = 1.0f)
		{
			const std::uint32_t vertexBase = static_cast<std::uint32_t>(packet.vertices.size());
			const std::uint32_t indexBase = static_cast<std::uint32_t>(packet.indices.size());
			UI::UiVertex topLeft{};
			topLeft.x = x0; topLeft.y = y0; topLeft.u = u0; topLeft.v = v0; topLeft.color = color;
			UI::UiVertex topRight{};
			topRight.x = x1; topRight.y = y0; topRight.u = u1; topRight.v = v0; topRight.color = color;
			UI::UiVertex bottomRight{};
			bottomRight.x = x1; bottomRight.y = y1; bottomRight.u = u1; bottomRight.v = v1; bottomRight.color = color;
			UI::UiVertex bottomLeft{};
			bottomLeft.x = x0; bottomLeft.y = y1; bottomLeft.u = u0; bottomLeft.v = v1; bottomLeft.color = color;
			packet.vertices.push_back(topLeft);
			packet.vertices.push_back(topRight);
			packet.vertices.push_back(bottomRight);
			packet.vertices.push_back(bottomLeft);
			packet.indices.push_back(vertexBase + 0);
			packet.indices.push_back(vertexBase + 1);
			packet.indices.push_back(vertexBase + 2);
			packet.indices.push_back(vertexBase + 0);
			packet.indices.push_back(vertexBase + 2);
			packet.indices.push_back(vertexBase + 3);
			UI::UiDrawCommand command{};
			command.texture = texture;
			command.indexOffset = indexBase;
			command.indexCount = 6;
			command.clipX = clipX;
			command.clipY = clipY;
			command.clipWidth = clipWidth;
			command.clipHeight = clipHeight;
			packet.commands.push_back(command);
		}

		UI::UiFontAtlas makeUniformAtlas(std::uint32_t width, std::uint32_t height, int r, int g, int b, int a = 255)
		{
			UI::UiFontAtlas atlas;
			atlas.width = width;
			atlas.height = height;
			const std::size_t bytes = static_cast<std::size_t>(width) * height * 4;
			atlas.rgba.resize(bytes);
			for (std::size_t i = 0; i + 3 < bytes; i += 4)
			{
				atlas.rgba[i + 0] = static_cast<std::uint8_t>(r);
				atlas.rgba[i + 1] = static_cast<std::uint8_t>(g);
				atlas.rgba[i + 2] = static_cast<std::uint8_t>(b);
				atlas.rgba[i + 3] = static_cast<std::uint8_t>(a);
			}
			atlas.digest = UI::uiFontAtlasDigest(atlas.rgba.data(), width, height);
			return atlas;
		}

		// Fullscreen font-textured quad sampling a uniform atlas. includeAtlas
		// mirrors freezeUi(): the pixels travel only when the device is not
		// known to hold them already.
		UI::UiPacket makeFontPacket(const UI::UiFontAtlas& atlas, bool includeAtlas, int width, int height)
		{
			UI::UiPacket packet = makePacket(static_cast<float>(width), static_cast<float>(height), 0);
			packet.fontDigest = atlas.digest;
			packet.hasFontAtlas = includeAtlas;
			if (includeAtlas)
			{
				packet.fontAtlas = atlas;
			}
			addQuad(packet, 0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height),
				colorRgba(255, 255, 255, 255), 0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height),
				UI::kFontAtlasTexture, 0.0f, 0.0f, 1.0f, 1.0f);
			packet.digest = UI::uiPacketDigest(packet);
			return packet;
		}

		// Hand-built UiSourceView for the pure CPU freezeUi tests.
		struct CpuSource
		{
			std::vector<UI::UiVertex> vertices;
			std::vector<std::uint32_t> indices;
			std::vector<UI::UiSourceCommand> commands;
			std::vector<std::uint8_t> atlas;
			std::uint32_t atlasWidth{ 4 };
			std::uint32_t atlasHeight{ 4 };
			std::uint64_t frameId{ 77 };
			float displayWidth{ 64.0f };
			float displayHeight{ 48.0f };
			bool multiViewport{ false };
			bool unsupportedCallback{ false };
			bool unknownTexture{ false };
			std::string unsupportedReason;

			UI::UiSourceView view() const
			{
				UI::UiSourceView source{};
				source.frameId = frameId;
				source.displayWidth = displayWidth;
				source.displayHeight = displayHeight;
				source.vertices = vertices.empty() ? nullptr : vertices.data();
				source.vertexCount = vertices.size();
				source.indices = indices.empty() ? nullptr : indices.data();
				source.indexCount = indices.size();
				source.commands = commands.empty() ? nullptr : commands.data();
				source.commandCount = commands.size();
				source.fontPixels = atlas.empty() ? nullptr : atlas.data();
				source.fontWidth = atlas.empty() ? 0u : atlasWidth;
				source.fontHeight = atlas.empty() ? 0u : atlasHeight;
				source.multiViewport = multiViewport;
				source.unsupportedCallback = unsupportedCallback;
				source.unknownTexture = unknownTexture;
				source.unsupportedReason = unsupportedReason;
				return source;
			}
		};

		CpuSource makeCpuSource()
		{
			CpuSource source;
			source.atlasWidth = 4;
			source.atlasHeight = 4;
			source.atlas.assign(64, 255);
			UI::UiVertex topLeft{};
			topLeft.x = 0.0f; topLeft.y = 0.0f; topLeft.u = 0.0f; topLeft.v = 0.0f; topLeft.color = colorRgba(255, 255, 255, 255);
			UI::UiVertex topRight{};
			topRight.x = 64.0f; topRight.y = 0.0f; topRight.u = 1.0f; topRight.v = 0.0f; topRight.color = colorRgba(255, 255, 255, 255);
			UI::UiVertex bottomRight{};
			bottomRight.x = 64.0f; bottomRight.y = 48.0f; bottomRight.u = 1.0f; bottomRight.v = 1.0f; bottomRight.color = colorRgba(255, 255, 255, 255);
			UI::UiVertex bottomLeft{};
			bottomLeft.x = 0.0f; bottomLeft.y = 48.0f; bottomLeft.u = 0.0f; bottomLeft.v = 1.0f; bottomLeft.color = colorRgba(255, 255, 255, 255);
			source.vertices = { topLeft, topRight, bottomRight, bottomLeft };
			source.indices = { 0, 1, 2, 0, 2, 3 };
			UI::UiSourceCommand command{};
			command.texture = UI::kFontAtlasTexture;
			command.vertexOffset = 0;
			command.indexOffset = 0;
			command.indexCount = 6;
			command.clipX = 0.0f;
			command.clipY = 0.0f;
			command.clipWidth = 64.0f;
			command.clipHeight = 48.0f;
			source.commands = { command };
			return source;
		}

		bool freezeRejected(const CpuSource& source, const std::string& expectedError)
		{
			const UI::UiFreezeResult result = UI::freezeUi(source.view());
			return !result.ok && result.error == expectedError && result.packet.commands.empty() && result.packet.vertices.empty()
				&& result.packet.indices.empty() && result.packet.digest == 0 && !result.packet.hasFontAtlas && result.packet.fontAtlas.rgba.empty();
		}

		// ---------------------------------------------------------------
		// Framebuffer readback
		// ---------------------------------------------------------------

		struct Rgb
		{
			int r{ 0 };
			int g{ 0 };
			int b{ 0 };
		};

		struct Capture
		{
			int width{ 0 };
			int height{ 0 };
			std::vector<std::uint8_t> rgb;
		};

		Capture grabFramebuffer(int width, int height)
		{
			Capture capture;
			capture.width = width;
			capture.height = height;
			const std::size_t rowBytes = static_cast<std::size_t>(width) * 3;
			capture.rgb.assign(rowBytes * static_cast<std::size_t>(height), 0);
			std::vector<std::uint8_t> raw(rowBytes * static_cast<std::size_t>(height), 0);
			gatedFinish();
			glPixelStorei(GL_PACK_ALIGNMENT, 1);
			glReadBuffer(GL_BACK);
			glReadPixels(0, 0, width, height, GL_RGB, GL_UNSIGNED_BYTE, raw.data());
			glPixelStorei(GL_PACK_ALIGNMENT, 4);
			for (int y = 0; y < height; ++y)
			{
				std::memcpy(&capture.rgb[static_cast<std::size_t>(y) * rowBytes],
					&raw[static_cast<std::size_t>(height - 1 - y) * rowBytes], rowBytes);
			}
			return capture;
		}

		Rgb pixelAt(const Capture& capture, int x, int y)
		{
			Rgb rgb{};
			if (x < 0 || y < 0 || x >= capture.width || y >= capture.height)
			{
				return rgb;
			}
			const std::size_t i = (static_cast<std::size_t>(y) * capture.width + x) * 3;
			rgb.r = capture.rgb[i + 0];
			rgb.g = capture.rgb[i + 1];
			rgb.b = capture.rgb[i + 2];
			return rgb;
		}

		bool nearRgb(const Rgb& got, int r, int g, int b, int tolerance = 3)
		{
			return std::abs(got.r - r) <= tolerance && std::abs(got.g - g) <= tolerance && std::abs(got.b - b) <= tolerance;
		}

		std::string rgbText(const Rgb& rgb)
		{
			return text(rgb.r, "/", rgb.g, "/", rgb.b);
		}

		bool writePpm(const std::string& path, const Capture& capture)
		{
			std::ofstream out(path, std::ios::binary);
			if (!out)
			{
				return false;
			}
			out << "P6\n" << capture.width << " " << capture.height << "\n255\n";
			out.write(reinterpret_cast<const char*>(capture.rgb.data()), static_cast<std::streamsize>(capture.rgb.size()));
			return static_cast<bool>(out);
		}

		// ---------------------------------------------------------------
		// GL state snapshot (superset of what GlUiDraw captures/restores)
		// ---------------------------------------------------------------

		struct GlStateSnapshot
		{
			GLint program{ 0 };
			GLint vao{ 0 };
			GLint arrayBuffer{ 0 };
			GLint elementBuffer{ 0 };
			GLint activeTexture{ 0 };
			GLint texture0{ 0 };
			GLint activeUnitTexture{ 0 };
			GLint viewport[4]{ 0, 0, 0, 0 };
			GLint scissorBox[4]{ 0, 0, 0, 0 };
			GLboolean blend{ GL_FALSE };
			GLboolean depthTest{ GL_FALSE };
			GLboolean cullFace{ GL_FALSE };
			GLboolean scissorTest{ GL_FALSE };
			GLboolean clipDistance[kPlaneCount]{ GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE };
			GLint blendEquationRgb{ 0 };
			GLint blendEquationAlpha{ 0 };
			GLint blendSrcRgb{ 0 };
			GLint blendDstRgb{ 0 };
			GLint blendSrcAlpha{ 0 };
			GLint blendDstAlpha{ 0 };
			GLint depthFunc{ 0 };
			GLboolean depthMask{ GL_FALSE };
			GLint cullMode{ 0 };
			GLint unpackAlignment{ 0 };
			GLint unpackRowLength{ 0 };
			GLint packAlignment{ 0 };
		};

		void captureGlState(GlStateSnapshot& state)
		{
			glGetIntegerv(GL_CURRENT_PROGRAM, &state.program);
			glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &state.vao);
			glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &state.arrayBuffer);
			glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &state.elementBuffer);
			glGetIntegerv(GL_ACTIVE_TEXTURE, &state.activeTexture);
			glGetIntegerv(GL_TEXTURE_BINDING_2D, &state.activeUnitTexture);
			glActiveTexture(GL_TEXTURE0);
			glGetIntegerv(GL_TEXTURE_BINDING_2D, &state.texture0);
			glActiveTexture(static_cast<GLenum>(state.activeTexture));
			glGetIntegerv(GL_VIEWPORT, state.viewport);
			glGetIntegerv(GL_SCISSOR_BOX, state.scissorBox);
			state.blend = glIsEnabled(GL_BLEND) != GL_FALSE ? GL_TRUE : GL_FALSE;
			state.depthTest = glIsEnabled(GL_DEPTH_TEST) != GL_FALSE ? GL_TRUE : GL_FALSE;
			state.cullFace = glIsEnabled(GL_CULL_FACE) != GL_FALSE ? GL_TRUE : GL_FALSE;
			state.scissorTest = glIsEnabled(GL_SCISSOR_TEST) != GL_FALSE ? GL_TRUE : GL_FALSE;
			for (int i = 0; i < kPlaneCount; ++i)
			{
				state.clipDistance[i] = glIsEnabled(static_cast<GLenum>(GL_CLIP_DISTANCE0 + i)) != GL_FALSE ? GL_TRUE : GL_FALSE;
			}
			glGetIntegerv(GL_BLEND_EQUATION_RGB, &state.blendEquationRgb);
			glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &state.blendEquationAlpha);
			glGetIntegerv(GL_BLEND_SRC_RGB, &state.blendSrcRgb);
			glGetIntegerv(GL_BLEND_DST_RGB, &state.blendDstRgb);
			glGetIntegerv(GL_BLEND_SRC_ALPHA, &state.blendSrcAlpha);
			glGetIntegerv(GL_BLEND_DST_ALPHA, &state.blendDstAlpha);
			glGetIntegerv(GL_DEPTH_FUNC, &state.depthFunc);
			GLboolean depthMaskValue = GL_FALSE;
			glGetBooleanv(GL_DEPTH_WRITEMASK, &depthMaskValue);
			state.depthMask = depthMaskValue != GL_FALSE ? GL_TRUE : GL_FALSE;
			glGetIntegerv(GL_CULL_FACE_MODE, &state.cullMode);
			glGetIntegerv(GL_UNPACK_ALIGNMENT, &state.unpackAlignment);
			glGetIntegerv(GL_UNPACK_ROW_LENGTH, &state.unpackRowLength);
			glGetIntegerv(GL_PACK_ALIGNMENT, &state.packAlignment);
		}

		std::string snapshotDiff(const GlStateSnapshot& before, const GlStateSnapshot& after)
		{
			std::string diff;
			auto check = [&diff](const char* name, long long a, long long b)
			{
				if (a == b)
				{
					return;
				}
				if (!diff.empty())
				{
					diff += ';';
				}
				diff += name;
				diff += ':';
				diff += std::to_string(a);
				diff += "->";
				diff += std::to_string(b);
			};
			check("program", before.program, after.program);
			check("vao", before.vao, after.vao);
			check("arrayBuffer", before.arrayBuffer, after.arrayBuffer);
			check("elementBuffer", before.elementBuffer, after.elementBuffer);
			check("activeTexture", before.activeTexture, after.activeTexture);
			check("texture0", before.texture0, after.texture0);
			check("activeUnitTexture", before.activeUnitTexture, after.activeUnitTexture);
			for (int i = 0; i < 4; ++i)
			{
				check(text("viewport[", i, "]").c_str(), before.viewport[i], after.viewport[i]);
				check(text("scissorBox[", i, "]").c_str(), before.scissorBox[i], after.scissorBox[i]);
			}
			check("blend", before.blend, after.blend);
			check("depthTest", before.depthTest, after.depthTest);
			check("cullFace", before.cullFace, after.cullFace);
			check("scissorTest", before.scissorTest, after.scissorTest);
			for (int i = 0; i < kPlaneCount; ++i)
			{
				check(text("clipDistance[", i, "]").c_str(), before.clipDistance[i], after.clipDistance[i]);
			}
			check("blendEquationRgb", before.blendEquationRgb, after.blendEquationRgb);
			check("blendEquationAlpha", before.blendEquationAlpha, after.blendEquationAlpha);
			check("blendSrcRgb", before.blendSrcRgb, after.blendSrcRgb);
			check("blendDstRgb", before.blendDstRgb, after.blendDstRgb);
			check("blendSrcAlpha", before.blendSrcAlpha, after.blendSrcAlpha);
			check("blendDstAlpha", before.blendDstAlpha, after.blendDstAlpha);
			check("depthFunc", before.depthFunc, after.depthFunc);
			check("depthMask", before.depthMask, after.depthMask);
			check("cullMode", before.cullMode, after.cullMode);
			check("unpackAlignment", before.unpackAlignment, after.unpackAlignment);
			check("unpackRowLength", before.unpackRowLength, after.unpackRowLength);
			check("packAlignment", before.packAlignment, after.packAlignment);
			return diff;
		}

		// ---------------------------------------------------------------
		// Foreign GL state + minimal geometry ready pass
		// ---------------------------------------------------------------

		void resetForeignState(int fbWidth, int fbHeight)
		{
			glUseProgram(0);
			glBindVertexArray(0);
			glBindBuffer(GL_ARRAY_BUFFER, 0);
			glActiveTexture(GL_TEXTURE0);
			glBindTexture(GL_TEXTURE_2D, 0);
			glViewport(0, 0, fbWidth, fbHeight);
			glDisable(GL_SCISSOR_TEST);
			glDisable(GL_BLEND);
			glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
			glBlendFuncSeparate(GL_ONE, GL_ZERO, GL_ONE, GL_ZERO);
			glDisable(GL_DEPTH_TEST);
			glDepthFunc(GL_LESS);
			glDepthMask(GL_TRUE);
			glDisable(GL_CULL_FACE);
			glCullFace(GL_BACK);
			for (int i = 0; i < kPlaneCount; ++i)
			{
				glDisable(static_cast<GLenum>(GL_CLIP_DISTANCE0 + i));
			}
			glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
			glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
			glPixelStorei(GL_PACK_ALIGNMENT, 4);
		}

		void clearFramebuffer(int fbWidth, int fbHeight, int r, int g, int b)
		{
			glViewport(0, 0, fbWidth, fbHeight);
			glDisable(GL_SCISSOR_TEST);
			glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
			glDepthMask(GL_TRUE);
			glClearColor(static_cast<GLfloat>(r) / 255.0f, static_cast<GLfloat>(g) / 255.0f, static_cast<GLfloat>(b) / 255.0f, 1.0f);
			glClearDepth(1.0);
			glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
			gatedFinish();
		}

		GLuint createSolidTexture(int r, int g, int b)
		{
			GLuint id = 0;
			glGenTextures(1, &id);
			glBindTexture(GL_TEXTURE_2D, id);
			const GLubyte pixel[4] = { static_cast<GLubyte>(r), static_cast<GLubyte>(g), static_cast<GLubyte>(b), 255 };
			glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
			return id;
		}

		GLuint compileShader(GLenum type, const char* source, std::string& error)
		{
			const GLuint shader = glCreateShader(type);
			glShaderSource(shader, 1, &source, nullptr);
			glCompileShader(shader);
			GLint status = GL_FALSE;
			glGetShaderiv(shader, GL_COMPILE_STATUS, &status);
			if (status != GL_TRUE)
			{
				char log[512];
				GLsizei length = 0;
				log[0] = '\0';
				glGetShaderInfoLog(shader, static_cast<GLsizei>(sizeof(log) - 1), &length, log);
				error = text("shader-failed:", log);
				glDeleteShader(shader);
				return 0;
			}
			return shader;
		}

		struct GeoRig
		{
			GLuint program{ 0 };
			GLuint vao{ 0 };
			GLuint vbo{ 0 };
			GLuint ebo{ 0 };
			GLint uViewport{ -1 };
			GLint uDepth{ -1 };
			GLint uColor{ -1 };
			bool ok{ false };
			std::string error;

			void release()
			{
				if (ebo != 0) { glDeleteBuffers(1, &ebo); ebo = 0; }
				if (vbo != 0) { glDeleteBuffers(1, &vbo); vbo = 0; }
				if (vao != 0) { glDeleteVertexArrays(1, &vao); vao = 0; }
				if (program != 0) { glDeleteProgram(program); program = 0; }
				ok = false;
			}
		};

		GeoRig buildGeoRig()
		{
			GeoRig geo;
			const char* vertexSource = R"(#version 460 core
layout(location = 0) in vec2 aPixel;
uniform vec2 uViewport;
uniform float uDepth;
void main()
{
	gl_Position = vec4(aPixel.x / uViewport.x * 2.0 - 1.0, 1.0 - aPixel.y / uViewport.y * 2.0, uDepth, 1.0);
}
)";
			const char* fragmentSource = R"(#version 460 core
uniform vec4 uColor;
out vec4 oColor;
void main()
{
	oColor = uColor;
}
)";
			std::string shaderError;
			const GLuint vs = compileShader(GL_VERTEX_SHADER, vertexSource, shaderError);
			if (vs == 0)
			{
				geo.error = shaderError;
				return geo;
			}
			const GLuint fs = compileShader(GL_FRAGMENT_SHADER, fragmentSource, shaderError);
			if (fs == 0)
			{
				glDeleteShader(vs);
				geo.error = shaderError;
				return geo;
			}
			geo.program = gatedCreateProgram();
			glAttachShader(geo.program, vs);
			glAttachShader(geo.program, fs);
			glLinkProgram(geo.program);
			glDeleteShader(vs);
			glDeleteShader(fs);
			GLint linked = GL_FALSE;
			glGetProgramiv(geo.program, GL_LINK_STATUS, &linked);
			if (linked != GL_TRUE)
			{
				char log[512];
				GLsizei length = 0;
				log[0] = '\0';
				glGetProgramInfoLog(geo.program, static_cast<GLsizei>(sizeof(log) - 1), &length, log);
				geo.error = text("link-failed:", log);
				glDeleteProgram(geo.program);
				geo.program = 0;
				return geo;
			}
			geo.uViewport = glGetUniformLocation(geo.program, "uViewport");
			geo.uDepth = glGetUniformLocation(geo.program, "uDepth");
			geo.uColor = glGetUniformLocation(geo.program, "uColor");
			glGenVertexArrays(1, &geo.vao);
			glGenBuffers(1, &geo.vbo);
			glGenBuffers(1, &geo.ebo);
			glBindVertexArray(geo.vao);
			glBindBuffer(GL_ARRAY_BUFFER, geo.vbo);
			glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(sizeof(GLfloat) * 12), nullptr, GL_DYNAMIC_DRAW);
			glEnableVertexAttribArray(0);
			glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * static_cast<GLsizei>(sizeof(GLfloat)), reinterpret_cast<const void*>(0));
			const GLuint indices[6] = { 0, 1, 2, 0, 2, 3 };
			glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, geo.ebo);
			glBufferData(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr>(sizeof(indices)), indices, GL_STATIC_DRAW);
			glBindVertexArray(0);
			glBindBuffer(GL_ARRAY_BUFFER, 0);
			geo.ok = true;
			return geo;
		}

		void drawGeoQuad(const GeoRig& geo, int fbWidth, int fbHeight, float x0, float y0, float x1, float y1,
			float depth, float r, float g, float b, float a)
		{
			const GLfloat vertices[8] = { x0, y0, x1, y0, x1, y1, x0, y1 };
			glUseProgram(geo.program);
			glBindVertexArray(geo.vao);
			glBindBuffer(GL_ARRAY_BUFFER, geo.vbo);
			glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(sizeof(vertices)), vertices, GL_DYNAMIC_DRAW);
			glUniform2f(geo.uViewport, static_cast<GLfloat>(fbWidth), static_cast<GLfloat>(fbHeight));
			glUniform1f(geo.uDepth, depth);
			glUniform4f(geo.uColor, r, g, b, a);
			glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_INT, nullptr);
		}

		// Puts every state the drawer is expected to capture/restore into a
		// distinctive non-default value (plus a few it must not touch at all).
		void applyForeignState(const GeoRig& geo, GLuint otherTexture)
		{
			glUseProgram(geo.program);
			glBindVertexArray(geo.vao);
			glBindBuffer(GL_ARRAY_BUFFER, geo.vbo);
			glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, geo.ebo);
			glActiveTexture(GL_TEXTURE2);
			glBindTexture(GL_TEXTURE_2D, otherTexture);
			glViewport(10, 20, 100, 50);
			glEnable(GL_SCISSOR_TEST);
			glScissor(5, 6, 100, 50);
			glDisable(GL_BLEND);
			glBlendEquationSeparate(GL_FUNC_SUBTRACT, GL_MAX);
			glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE, GL_ONE, GL_ZERO);
			glEnable(GL_DEPTH_TEST);
			glDepthFunc(GL_NEVER);
			glDepthMask(GL_FALSE);
			glEnable(GL_CULL_FACE);
			glCullFace(GL_FRONT);
			glEnable(GL_CLIP_DISTANCE0);
			glDisable(GL_CLIP_DISTANCE1);
			glEnable(GL_CLIP_DISTANCE2);
			glDisable(GL_CLIP_DISTANCE3);
			glPixelStorei(GL_UNPACK_ALIGNMENT, 2);
		}

		bool foreignStateApplied(const GlStateSnapshot& state, const GeoRig& geo, GLuint otherTexture)
		{
			return state.program == static_cast<GLint>(geo.program) && state.vao == static_cast<GLint>(geo.vao)
				&& state.arrayBuffer == static_cast<GLint>(geo.vbo) && state.elementBuffer == static_cast<GLint>(geo.ebo)
				&& state.activeTexture == GL_TEXTURE2 && state.activeUnitTexture == static_cast<GLint>(otherTexture)
				&& state.viewport[0] == 10 && state.viewport[1] == 20 && state.viewport[2] == 100 && state.viewport[3] == 50
				&& state.scissorBox[0] == 5 && state.scissorBox[1] == 6 && state.scissorBox[2] == 100 && state.scissorBox[3] == 50
				&& state.blend == GL_FALSE && state.depthTest == GL_TRUE && state.cullFace == GL_TRUE && state.scissorTest == GL_TRUE
				&& state.clipDistance[0] == GL_TRUE && state.clipDistance[1] == GL_FALSE
				&& state.clipDistance[2] == GL_TRUE && state.clipDistance[3] == GL_FALSE
				&& state.blendEquationRgb == GL_FUNC_SUBTRACT && state.blendEquationAlpha == GL_MAX
				&& state.blendSrcRgb == GL_SRC_ALPHA && state.blendDstRgb == GL_ONE
				&& state.blendSrcAlpha == GL_ONE && state.blendDstAlpha == GL_ZERO
				&& state.depthFunc == GL_NEVER && state.depthMask == GL_FALSE && state.cullMode == GL_FRONT
				&& state.unpackAlignment == 2;
		}

		const char* const kSubcheckNames[] = {
			"not-initialized-reject",
			"freeze-basic",
			"freeze-deepcopy-source-mutated",
			"freeze-overwrite-next-frame",
			"freeze-font-included",
			"freeze-known-digest",
			"freeze-unsupported-callback",
			"freeze-unsupported-viewport",
			"freeze-unknown-texture",
			"freeze-reject-malformed",
			"validate-rejects-malformed",
			"pixel-opaque-and-blend",
			"clip-fully-outside-skipped",
			"clip-partial-inside-only",
			"empty-packet-draw-ok",
			"reject-malformed-draw",
			"font-first-upload-and-pixels",
			"font-same-digest-no-reupload",
			"font-new-digest-reupload-old-still-draws",
			"font-lru-evict-and-missing",
			"drawer-state-restore",
			"host-drawfrozen",
			"host-state-restore",
			"wrong-thread-freeze",
			"wrong-thread-draw",
			"wrong-thread-shutdown-safe",
			"render-frame-sync",
			"next-frame-no-pollution",
			"empty-panels-frame",
			"post-shutdown-reject",
		};
		constexpr std::size_t kSubcheckCount = sizeof(kSubcheckNames) / sizeof(kSubcheckNames[0]);
	}

	bool runFrameUiVerification(const std::string& uiCase, const std::string& runId)
	{
		(void)runId;
		if (uiCase != "T22")
		{
			std::cout << "FrameCheck id=" << sanitizeObserved(uiCase) << " case=unknown execution=single passed=no\n";
			return false;
		}

		SubcheckLog log;
		log.id = "T22";
		std::vector<std::string> emitted;
		auto emit = [&log, &emitted](const char* name, bool ok, const std::string& observed)
		{
			emitted.push_back(name);
			log.add(name, ok, observed);
		};

		auto fillMissing = [&log, &emitted]()
		{
			for (const char* name : kSubcheckNames)
			{
				if (std::find(emitted.begin(), emitted.end(), name) == emitted.end())
				{
					log.add(name, false, "not-reached");
				}
			}
		};
		auto finish = [&log, &fillMissing](const GL_RHI::UiDrawStats& localStats, const GL_RHI::UiDrawStats& fontStats,
			std::size_t cachedTextures, int captures) -> bool
		{
			fillMissing();
			std::cout << "FrameUiStats case=T22 subchecks=" << (log.passed + log.failed) << " passed=" << log.passed
				<< " failed=" << log.failed << " draws=" << (localStats.draws + fontStats.draws)
				<< " skippedDraws=" << (localStats.skippedDraws + fontStats.skippedDraws)
				<< " fontUploads=" << (localStats.fontUploads + fontStats.fontUploads)
				<< " fontEvictions=" << (localStats.fontEvictions + fontStats.fontEvictions)
				<< " stateRestores=" << (localStats.stateRestores + fontStats.stateRestores)
				<< " wrongThreadRejects=" << (localStats.wrongThreadRejects + fontStats.wrongThreadRejects)
				<< " cachedTextures=" << cachedTextures << " captures=" << captures << "\n";
			const bool passed = log.failed == 0 && log.passed == static_cast<int>(kSubcheckCount);
			std::cout << "FrameCheck id=T22 case=ui/T22 execution=single passed=" << (passed ? "yes" : "no") << "\n";
			std::cout.flush();
			return passed;
		};

		// ---- 1. not-initialized-reject (host has not been initialized yet) ----
		{
			const RuntimeGuiFrameResult result = RuntimeGuiHost::freezeFrame({ nullptr, []() {}, 0u, 0u });
			const bool ok = !result.ok && result.error == "not-initialized" && result.packet.commands.empty()
				&& result.packet.digest == 0;
			emit("not-initialized-reject", ok, text("ok=", result.ok ? 1 : 0, ",error=", tokenOr(result.error),
				",commands=", result.packet.commands.size(), ",digest=", hex64(result.packet.digest)));
		}

		// ---- environment: hidden GLFW window + GL 4.6 core + host ----
		GLFWwindow* window = nullptr;
		GL_RHI::GlUiDraw localDrawer;
		GL_RHI::GlUiDraw fontDrawer;
		GeoRig geo;
		GLuint otherTexture = 0;
		std::string setupError;

		const auto setup = [&]() -> bool
		{
			if (glfwInit() != GLFW_TRUE)
			{
				setupError = "glfwInit";
				return false;
			}
			glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
			glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 4);
			glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 6);
			glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
			window = glfwCreateWindow(kWindowWidth, kWindowHeight, "text2-ui-t22", nullptr, nullptr);
			if (window == nullptr)
			{
				setupError = "glfwCreateWindow";
				return false;
			}
			glfwMakeContextCurrent(window);
			if (gladLoadGLLoader(reinterpret_cast<GLADloadproc>(glfwGetProcAddress)) == 0)
			{
				setupError = "gladLoadGLLoader";
				return false;
			}
			GL_RHI::bindGlOwnerThread();
			// The host owns ImGui context creation and the default font atlas
			// (registered and built inside RuntimeGuiHost::initialize), so T22
			// exercises exactly the font setup the production editor uses.
			RuntimeGuiHost::initialize({ window });
			geo = buildGeoRig();
			if (!geo.ok)
			{
				setupError = text("geo:", geo.error);
				return false;
			}
			glActiveTexture(GL_TEXTURE0);
			otherTexture = createSolidTexture(40, 80, 120);
			if (otherTexture == 0)
			{
				setupError = "foreign-texture";
				return false;
			}
			return true;
		};

		if (!setup())
		{
			const GL_RHI::UiDrawStats zeroStats;
			finish(zeroStats, zeroStats, 0, 0);
			if (window != nullptr)
			{
				glfwMakeContextCurrent(nullptr);
				glfwDestroyWindow(window);
			}
			RuntimeGuiHost::shutdown();
			glfwTerminate();
			return false;
		}

		int fbWidth = 0;
		int fbHeight = 0;
		glfwGetFramebufferSize(window, &fbWidth, &fbHeight);
		if (fbWidth < 160 || fbHeight < 120)
		{
			const GL_RHI::UiDrawStats zeroStats;
			finish(zeroStats, zeroStats, 0, 0);
			glfwMakeContextCurrent(nullptr);
			glfwDestroyWindow(window);
			RuntimeGuiHost::shutdown();
			glfwTerminate();
			return false;
		}

		int captures = 0;
		auto savePpm = [&captures](const std::string& name, const Capture& capture)
		{
			if (writePpm(name, capture))
			{
				++captures;
			}
		};
		auto clearTo = [fbWidth, fbHeight](int r, int g, int b)
		{
			clearFramebuffer(fbWidth, fbHeight, r, g, b);
		};
		auto resetState = [fbWidth, fbHeight]()
		{
			resetForeignState(fbWidth, fbHeight);
		};
		auto captureFrame = [fbWidth, fbHeight]()
		{
			return grabFramebuffer(fbWidth, fbHeight);
		};

		// Host-frozen frames kept for the later pixel / isolation checks.
		UI::UiPacket packetA;
		UI::UiPacket savedA;
		bool rAOk = false;
		std::string rAError;

		// ---- 2, 3, 4, 5. real ImGui frame freeze, deep copy, overwrite, font ----
		{
			RuntimeGuiFrameResult rA = RuntimeGuiHost::freezeFrame({ window,
				[]()
				{
					ImDrawList* bg = ImGui::GetBackgroundDrawList();
					bg->AddRectFilled(ImVec2(8.0f, 8.0f), ImVec2(80.0f, 60.0f), IM_COL32(255, 0, 0, 255));
					bg->AddText(ImVec2(12.0f, 12.0f), IM_COL32(255, 255, 255, 255), "T22 frame 101");
				}, 0u, 101u });
			rAOk = rA.ok;
			rAError = rA.error;
			packetA = rA.packet;
			savedA = packetA;
			const std::string basicValidate = UI::validateUiPacket(packetA);
			const bool basicOk = rA.ok && rA.error.empty() && packetA.frameId == 101
				&& std::fabs(packetA.displayWidth - static_cast<float>(fbWidth)) < 0.5f
				&& std::fabs(packetA.displayHeight - static_cast<float>(fbHeight)) < 0.5f
				&& !packetA.vertices.empty() && !packetA.indices.empty() && !packetA.commands.empty()
				&& packetA.hasFontAtlas && packetA.fontAtlas.valid() && packetA.fontAtlas.digest == packetA.fontDigest
				&& packetA.fontDigest != 0 && packetA.digest != 0 && packetA.digest == UI::uiPacketDigest(packetA)
				&& basicValidate.empty();
			emit("freeze-basic", basicOk, text("ok=", rA.ok ? 1 : 0, ",error=", tokenOr(rA.error), ",frameId=", packetA.frameId,
				",display=", static_cast<int>(std::lround(packetA.displayWidth)), "x", static_cast<int>(std::lround(packetA.displayHeight)),
				",fb=", fbWidth, "x", fbHeight, ",commands=", packetA.commands.size(), ",vertices=", packetA.vertices.size(),
				",indices=", packetA.indices.size(), ",hasAtlas=", packetA.hasFontAtlas ? 1 : 0, ",fontDigest=", hex64(packetA.fontDigest),
				",digest=", hex64(packetA.digest), ",validate=", basicValidate.empty() ? std::string("ok") : basicValidate));
		}
		{
			bool ok = false;
			std::string detail = "freeze-failed";
			if (rAOk)
			{
				ImDrawList* bg = ImGui::GetBackgroundDrawList();
				bool touched = false;
				if (bg->VtxBuffer.Size > 0)
				{
					bg->VtxBuffer[0].pos.x += 13.0f;
					bg->VtxBuffer[0].col = IM_COL32(0, 255, 0, 255);
					touched = true;
				}
				if (bg->CmdBuffer.Size > 0)
				{
					bg->CmdBuffer[0].ClipRect.z -= 5.0f;
					bg->CmdBuffer[0].ClipRect.w -= 3.0f;
				}
				// Also scribble over a second vertex/colour pair via the draw
				// list's own arrays; packetA must not observe any of this.
				if (bg->VtxBuffer.Size > 1)
				{
					bg->VtxBuffer[1].uv.x = 0.123f;
				}
				const UI::UiPacket& frozen = packetA;
				bool same = frozen.frameId == savedA.frameId && frozen.displayWidth == savedA.displayWidth
					&& frozen.displayHeight == savedA.displayHeight && frozen.fontDigest == savedA.fontDigest
					&& frozen.digest == savedA.digest && frozen.vertices.size() == savedA.vertices.size()
					&& frozen.indices.size() == savedA.indices.size() && frozen.commands.size() == savedA.commands.size()
					&& frozen.fontAtlas.rgba == savedA.fontAtlas.rgba;
				if (same && !savedA.vertices.empty())
				{
					same = std::memcmp(savedA.vertices.data(), frozen.vertices.data(), savedA.vertices.size() * sizeof(UI::UiVertex)) == 0;
				}
				if (same && !savedA.indices.empty())
				{
					same = std::memcmp(savedA.indices.data(), frozen.indices.data(), savedA.indices.size() * sizeof(std::uint32_t)) == 0;
				}
				if (same && !savedA.commands.empty())
				{
					same = std::memcmp(savedA.commands.data(), frozen.commands.data(), savedA.commands.size() * sizeof(UI::UiDrawCommand)) == 0;
				}
				same = same && savedA.digest == UI::uiPacketDigest(savedA) && UI::validateUiPacket(frozen).empty();
				ok = touched && same;
				detail = text("touched=", touched ? 1 : 0, ",unchanged=", same ? 1 : 0, ",digest=", hex64(frozen.digest));
			}
			emit("freeze-deepcopy-source-mutated", ok, detail);
		}
		{
			RuntimeGuiFrameResult rB = RuntimeGuiHost::freezeFrame({ window,
				[]()
				{
					ImDrawList* bg = ImGui::GetBackgroundDrawList();
					bg->AddRectFilled(ImVec2(100.0f, 20.0f), ImVec2(200.0f, 90.0f), IM_COL32(0, 0, 255, 255));
					bg->AddText(ImVec2(110.0f, 24.0f), IM_COL32(255, 255, 0, 255), "second frame");
				}, 0u, 102u });
			const bool firstStillIntact = packetA.digest == savedA.digest && packetA.digest == UI::uiPacketDigest(packetA)
				&& packetA.vertices.size() == savedA.vertices.size()
				&& (savedA.vertices.empty() || std::memcmp(savedA.vertices.data(), packetA.vertices.data(), savedA.vertices.size() * sizeof(UI::UiVertex)) == 0)
				&& UI::validateUiPacket(packetA).empty();
			const bool ok = rAOk && rB.ok && rB.error.empty() && rB.packet.frameId == 102
				&& rB.packet.digest != savedA.digest && rB.packet.digest != 0 && rB.packet.digest == UI::uiPacketDigest(rB.packet)
				&& UI::validateUiPacket(rB.packet).empty() && firstStillIntact;
			emit("freeze-overwrite-next-frame", ok, text("secondOk=", rB.ok ? 1 : 0, ",error=", tokenOr(rB.error),
				",frameId=", rB.packet.frameId, ",digestA=", hex64(savedA.digest), ",digestB=", hex64(rB.packet.digest),
				",differ=", (rB.packet.digest != savedA.digest) ? 1 : 0, ",firstIntact=", firstStillIntact ? 1 : 0));
		}
		{
			bool ok = false;
			std::string detail = "freeze-failed";
			if (rAOk)
			{
				ImGuiIO& io = ImGui::GetIO();
				unsigned char* pixels = nullptr;
				int atlasWidth = 0;
				int atlasHeight = 0;
				io.Fonts->GetTexDataAsRGBA32(&pixels, &atlasWidth, &atlasHeight);
				const std::uint64_t atlasDigest = (pixels != nullptr && atlasWidth > 0 && atlasHeight > 0)
					? UI::uiFontAtlasDigest(pixels, static_cast<std::uint32_t>(atlasWidth), static_cast<std::uint32_t>(atlasHeight)) : 0;
				const bool atlasMatch = pixels != nullptr && atlasWidth > 0 && atlasHeight > 0
					&& savedA.fontAtlas.width == static_cast<std::uint32_t>(atlasWidth) && savedA.fontAtlas.height == static_cast<std::uint32_t>(atlasHeight)
					&& savedA.fontAtlas.rgba.size() == static_cast<std::size_t>(atlasWidth) * atlasHeight * 4
					&& std::memcmp(savedA.fontAtlas.rgba.data(), pixels, savedA.fontAtlas.rgba.size()) == 0;
				ok = atlasMatch && atlasDigest != 0 && savedA.hasFontAtlas && savedA.fontAtlas.valid()
					&& savedA.fontAtlas.digest == atlasDigest && savedA.fontDigest == atlasDigest;
				detail = text("atlas=", atlasWidth, "x", atlasHeight, ",bytes=", savedA.fontAtlas.rgba.size(), ",pixelsMatch=", atlasMatch ? 1 : 0,
					",atlasDigest=", hex64(atlasDigest), ",fontDigest=", hex64(savedA.fontDigest),
					",packetAtlasDigest=", hex64(savedA.fontAtlas.digest));
			}
			emit("freeze-font-included", ok, detail);
		}

		// ---- 6. freeze-known-digest (CPU) ----
		{
			const CpuSource source = makeCpuSource();
			const UI::UiFreezeResult withAtlas = UI::freezeUi(source.view());
			UI::UiFreezeOptions options{};
			options.knownFontDigest = withAtlas.fontDigest;
			const UI::UiFreezeResult withoutAtlas = UI::freezeUi(source.view(), options);
			const bool ok = withAtlas.ok && withoutAtlas.ok && withAtlas.packet.hasFontAtlas && withAtlas.fontDigest != 0
				&& withoutAtlas.fontDigest == withAtlas.fontDigest && withoutAtlas.packet.fontDigest == withAtlas.fontDigest
				&& !withoutAtlas.packet.hasFontAtlas && withoutAtlas.packet.fontAtlas.rgba.empty()
				&& UI::validateUiPacket(withoutAtlas.packet).empty() && withoutAtlas.packet.digest == UI::uiPacketDigest(withoutAtlas.packet)
				&& withAtlas.packet.digest == UI::uiPacketDigest(withAtlas.packet) && withoutAtlas.packet.digest != withAtlas.packet.digest;
			emit("freeze-known-digest", ok, text("firstOk=", withAtlas.ok ? 1 : 0, ",secondOk=", withoutAtlas.ok ? 1 : 0,
				",fontDigestFirst=", hex64(withAtlas.fontDigest), ",fontDigestSecond=", hex64(withoutAtlas.fontDigest),
				",atlasSecond=", withoutAtlas.packet.hasFontAtlas ? 1 : 0, ",rgbaSecond=", withoutAtlas.packet.fontAtlas.rgba.size(),
				",validate=", UI::validateUiPacket(withoutAtlas.packet).empty() ? std::string("ok") : UI::validateUiPacket(withoutAtlas.packet),
				",digestFirst=", hex64(withAtlas.packet.digest), ",digestSecond=", hex64(withoutAtlas.packet.digest)));
		}

		// ---- 7. freeze-unsupported-callback (real ImGui draw callback) ----
		{
			RuntimeGuiFrameResult result = RuntimeGuiHost::freezeFrame({ window,
				[]()
				{
					ImGui::GetBackgroundDrawList()->AddCallback([](const ImDrawList*, const ImDrawCmd*) {}, nullptr);
				}, 0u, 103u });
			const bool ok = !result.ok && result.error == "unsupported-callback" && result.packet.commands.empty()
				&& result.packet.vertices.empty() && result.packet.indices.empty() && result.packet.digest == 0;
			emit("freeze-unsupported-callback", ok, text("ok=", result.ok ? 1 : 0, ",error=", tokenOr(result.error),
				",commands=", result.packet.commands.size(), ",vertices=", result.packet.vertices.size(), ",digest=", hex64(result.packet.digest)));
		}

		// ---- 8. freeze-unsupported-viewport (CPU precheck) ----
		{
			CpuSource source = makeCpuSource();
			source.multiViewport = true;
			const UI::UiFreezeResult result = UI::freezeUi(source.view());
			const bool ok = !result.ok && result.error == "unsupported-viewport" && result.packet.commands.empty() && result.packet.digest == 0;
			emit("freeze-unsupported-viewport", ok, text("ok=", result.ok ? 1 : 0, ",error=", tokenOr(result.error), ",commands=", result.packet.commands.size()));
		}

		// ---- 9. freeze-unknown-texture (real ImGui AddImage with foreign id) ----
		{
			RuntimeGuiFrameResult result = RuntimeGuiHost::freezeFrame({ window,
				[]()
				{
					ImDrawList* bg = ImGui::GetBackgroundDrawList();
					bg->AddImage(reinterpret_cast<ImTextureID>(static_cast<std::uintptr_t>(12345)), ImVec2(8.0f, 8.0f), ImVec2(28.0f, 28.0f));
					bg->AddRectFilled(ImVec2(30.0f, 8.0f), ImVec2(50.0f, 28.0f), IM_COL32(255, 255, 255, 255));
				}, 0u, 104u });
			const bool ok = !result.ok && result.error == "unknown-texture" && result.packet.commands.empty()
				&& result.packet.vertices.empty() && result.packet.digest == 0;
			emit("freeze-unknown-texture", ok, text("ok=", result.ok ? 1 : 0, ",error=", tokenOr(result.error),
				",commands=", result.packet.commands.size(), ",vertices=", result.packet.vertices.size(), ",digest=", hex64(result.packet.digest)));
		}

		// ---- 10. freeze-reject-malformed (CPU source variants) ----
		{
			const CpuSource base = makeCpuSource();
			const UI::UiFreezeResult baseResult = UI::freezeUi(base.view());
			int matched = 0;
			int total = 0;
			std::string detail;
			auto runVariant = [&](const char* tag, const CpuSource& source, const char* expected)
			{
				++total;
				const bool rejected = freezeRejected(source, expected);
				if (rejected)
				{
					++matched;
				}
				detail += text(tag, "=", rejected ? std::string("ok") : std::string("BAD"), ";");
			};
			{
				CpuSource mutated = base;
				mutated.displayWidth = 0.0f;
				runVariant("display", mutated, "invalid-display");
			}
			{
				CpuSource mutated = base;
				mutated.commands[0].indexCount = 7;
				runVariant("command", mutated, "invalid-command");
			}
			{
				CpuSource mutated = base;
				mutated.commands[0].clipX = std::numeric_limits<float>::quiet_NaN();
				runVariant("clip", mutated, "invalid-clip");
			}
			{
				CpuSource mutated = base;
				mutated.indices[0] = 9;
				runVariant("index", mutated, "invalid-index");
			}
			{
				CpuSource mutated = base;
				mutated.atlasWidth = 0;
				runVariant("font", mutated, "invalid-font");
			}
			{
				CpuSource mutated = base;
				mutated.atlas.clear();
				mutated.atlasWidth = 0;
				mutated.atlasHeight = 0;
				runVariant("missing-font", mutated, "missing-font");
			}
			const bool ok = baseResult.ok && matched == total && total == 6;
			emit("freeze-reject-malformed", ok, text("baseOk=", baseResult.ok ? 1 : 0, ",matched=", matched, ",total=", total, ",", detail));
		}

		// ---- 11. validate-rejects-malformed (hand-built UiPacket variants) ----
		{
			int matched = 0;
			int total = 0;
			std::string detail;
			auto checkPacket = [&](const char* tag, const UI::UiPacket& packet, const char* expected)
			{
				++total;
				const std::string actual = UI::validateUiPacket(packet);
				const bool good = actual == expected;
				if (good)
				{
					++matched;
				}
				detail += text(tag, "=", good ? std::string("ok") : actual, ";");
			};
			auto basePacket = [fbWidth, fbHeight]()
			{
				UI::UiPacket packet = makePacket(static_cast<float>(fbWidth), static_cast<float>(fbHeight), 9);
				addQuad(packet, 0.0f, 0.0f, 64.0f, 48.0f, colorRgba(255, 255, 255, 255), 0.0f, 0.0f, 64.0f, 48.0f);
				return packet;
			};
			checkPacket("empty", UI::UiPacket{}, "");
			{
				UI::UiPacket malformed = basePacket();
				malformed.displayWidth = 0.0f;
				checkPacket("display", malformed, "invalid-display");
			}
			{
				UI::UiPacket malformed = basePacket();
				malformed.commands[0].texture = 7;
				checkPacket("command", malformed, "invalid-command");
			}
			{
				UI::UiPacket malformed = basePacket();
				malformed.commands[0].clipX = std::numeric_limits<float>::quiet_NaN();
				checkPacket("clip", malformed, "invalid-clip");
			}
			{
				UI::UiPacket malformed = basePacket();
				malformed.indices[0] = 99;
				checkPacket("index", malformed, "invalid-index");
			}
			{
				UI::UiPacket malformed = basePacket();
				malformed.commands[0].texture = UI::kFontAtlasTexture;
				malformed.fontDigest = 0;
				checkPacket("font-digest", malformed, "missing-font-digest");
			}
			const bool ok = matched == total && total == 6;
			emit("validate-rejects-malformed", ok, text("matched=", matched, ",total=", total, ",", detail));
		}

		// ===============================================================
		// GL stages: the framebuffer is the hidden window's back buffer.
		// ===============================================================

		// ---- 12. pixel-opaque-and-blend ----
		{
			resetState();
			clearTo(10, 20, 30);
			UI::UiPacket packet = makePacket(static_cast<float>(fbWidth), static_cast<float>(fbHeight), 0);
			addQuad(packet, 0.0f, 0.0f, static_cast<float>(fbWidth), static_cast<float>(fbHeight), colorRgba(255, 0, 0, 255),
				0.0f, 0.0f, static_cast<float>(fbWidth), static_cast<float>(fbHeight));
			addQuad(packet, 0.0f, 0.0f, static_cast<float>(fbWidth), static_cast<float>(fbHeight), colorRgba(0, 0, 255, 128),
				0.0f, 0.0f, static_cast<float>(fbWidth), static_cast<float>(fbHeight));
			packet.digest = UI::uiPacketDigest(packet);
			const std::string validate = UI::validateUiPacket(packet);
			const std::uint64_t drawsBefore = localDrawer.stats().draws;
			const GL_RHI::GlUiDrawResult drawn = localDrawer.draw(packet, fbWidth, fbHeight);
			const Capture capture = captureFrame();
			savePpm("ui-t22-pixel-opaque-and-blend.ppm", capture);
			const Rgb center = pixelAt(capture, fbWidth / 2, fbHeight / 2);
			const Rgb edge = pixelAt(capture, 6, fbHeight - 6);
			const bool ok = validate.empty() && drawn.ok && drawn.error.empty() && nearRgb(center, 127, 0, 128, 3) && nearRgb(edge, 127, 0, 128, 3)
				&& localDrawer.stats().draws == drawsBefore + 2;
			emit("pixel-opaque-and-blend", ok, text("validate=", validate.empty() ? std::string("ok") : validate, ",drawOk=", drawn.ok ? 1 : 0,
				",error=", tokenOr(drawn.error), ",center=", rgbText(center), ",corner=", rgbText(edge), ",expect=127/0/128,drawsDelta=",
				localDrawer.stats().draws - drawsBefore));
		}

		// ---- 13. clip-fully-outside-skipped ----
		{
			clearTo(10, 20, 30);
			UI::UiPacket packet = makePacket(static_cast<float>(fbWidth), static_cast<float>(fbHeight), 0);
			addQuad(packet, 0.0f, 0.0f, static_cast<float>(fbWidth), static_cast<float>(fbHeight), colorRgba(255, 0, 0, 255),
				-100.0f, -100.0f, 10.0f, 10.0f);
			packet.digest = UI::uiPacketDigest(packet);
			const std::string validate = UI::validateUiPacket(packet);
			const std::uint64_t drawsBefore = localDrawer.stats().draws;
			const std::uint64_t skippedBefore = localDrawer.stats().skippedDraws;
			const GL_RHI::GlUiDrawResult drawn = localDrawer.draw(packet, fbWidth, fbHeight);
			const Capture capture = captureFrame();
			savePpm("ui-t22-clip-fully-outside-skipped.ppm", capture);
			const Rgb center = pixelAt(capture, fbWidth / 2, fbHeight / 2);
			const bool ok = validate.empty() && drawn.ok && localDrawer.stats().skippedDraws == skippedBefore + 1
				&& localDrawer.stats().draws == drawsBefore && nearRgb(center, 10, 20, 30, 1);
			emit("clip-fully-outside-skipped", ok, text("validate=", validate.empty() ? std::string("ok") : validate, ",drawOk=", drawn.ok ? 1 : 0,
				",skippedDelta=", localDrawer.stats().skippedDraws - skippedBefore, ",drawsDelta=", localDrawer.stats().draws - drawsBefore,
				",center=", rgbText(center), ",bg=10/20/30"));
		}

		// ---- 14. clip-partial-inside-only ----
		{
			clearTo(10, 20, 30);
			// Clip rectangle starts outside the top-left corner; the visible part
			// is [0, fbWidth/2) x [0, fbHeight/2).
			const float clipX = -static_cast<float>(fbWidth) / 8.0f;
			const float clipY = -static_cast<float>(fbHeight) / 6.0f;
			const float clipW = static_cast<float>(fbWidth) * 5.0f / 8.0f;   // right edge at fbWidth/2
			const float clipH = static_cast<float>(fbHeight) * 2.0f / 3.0f; // bottom edge at fbHeight/2
			UI::UiPacket packet = makePacket(static_cast<float>(fbWidth), static_cast<float>(fbHeight), 0);
			addQuad(packet, 0.0f, 0.0f, static_cast<float>(fbWidth), static_cast<float>(fbHeight), colorRgba(255, 0, 0, 255),
				clipX, clipY, clipW, clipH);
			packet.digest = UI::uiPacketDigest(packet);
			const std::string validate = UI::validateUiPacket(packet);
			const std::uint64_t drawsBefore = localDrawer.stats().draws;
			const std::uint64_t skippedBefore = localDrawer.stats().skippedDraws;
			const GL_RHI::GlUiDrawResult drawn = localDrawer.draw(packet, fbWidth, fbHeight);
			const Capture capture = captureFrame();
			savePpm("ui-t22-clip-partial-inside-only.ppm", capture);
			const Rgb inside = pixelAt(capture, fbWidth / 4, fbHeight / 4);
			const Rgb insideEdge = pixelAt(capture, fbWidth / 2 - 8, fbHeight / 2 - 8);
			const Rgb outside = pixelAt(capture, (fbWidth * 3) / 4, (fbHeight * 3) / 4);
			const Rgb outsideEdge = pixelAt(capture, fbWidth / 2 + 8, fbHeight / 4);
			const bool ok = validate.empty() && drawn.ok && localDrawer.stats().draws == drawsBefore + 1
				&& localDrawer.stats().skippedDraws == skippedBefore && nearRgb(inside, 255, 0, 0, 1) && nearRgb(insideEdge, 255, 0, 0, 1)
				&& nearRgb(outside, 10, 20, 30, 1) && nearRgb(outsideEdge, 10, 20, 30, 1);
			emit("clip-partial-inside-only", ok, text("validate=", validate.empty() ? std::string("ok") : validate, ",drawOk=", drawn.ok ? 1 : 0,
				",clip=", clipX, ",", clipY, ",", clipW, ",", clipH, ",inside=", rgbText(inside), ",insideEdge=", rgbText(insideEdge),
				",outside=", rgbText(outside), ",outsideEdge=", rgbText(outsideEdge)));
		}

		// ---- 15. empty-packet-draw-ok ----
		{
			UI::UiPacket emptyDefault{};
			const UI::UiPacket emptyDisplay = makePacket(static_cast<float>(fbWidth), static_cast<float>(fbHeight), 0);
			const bool validDefault = UI::validateUiPacket(emptyDefault).empty();
			const bool validDisplay = UI::validateUiPacket(emptyDisplay).empty();
			const std::uint64_t drawsBefore = localDrawer.stats().draws;
			const std::uint64_t skippedBefore = localDrawer.stats().skippedDraws;
			const std::uint64_t restoresBefore = localDrawer.stats().stateRestores;
			const GL_RHI::GlUiDrawResult first = localDrawer.draw(emptyDefault, fbWidth, fbHeight);
			const GL_RHI::GlUiDrawResult second = localDrawer.draw(emptyDisplay, fbWidth, fbHeight);
			const bool ok = validDefault && validDisplay && first.ok && second.ok && first.error.empty() && second.error.empty()
				&& localDrawer.stats().draws == drawsBefore && localDrawer.stats().skippedDraws == skippedBefore
				&& localDrawer.stats().stateRestores == restoresBefore;
			emit("empty-packet-draw-ok", ok, text("validateDefault=", validDefault ? 1 : 0, ",validateDisplay=", validDisplay ? 1 : 0,
				",firstOk=", first.ok ? 1 : 0, ",secondOk=", second.ok ? 1 : 0, ",drawsDelta=", localDrawer.stats().draws - drawsBefore,
				",skippedDelta=", localDrawer.stats().skippedDraws - skippedBefore));
		}

		// ---- 16. reject-malformed-draw ----
		{
			clearTo(10, 20, 30);
			UI::UiPacket badIndex = makePacket(static_cast<float>(fbWidth), static_cast<float>(fbHeight), 0);
			addQuad(badIndex, 0.0f, 0.0f, static_cast<float>(fbWidth), static_cast<float>(fbHeight), colorRgba(255, 0, 0, 255),
				0.0f, 0.0f, static_cast<float>(fbWidth), static_cast<float>(fbHeight));
			badIndex.indices[0] = 999;
			badIndex.digest = UI::uiPacketDigest(badIndex);
			UI::UiPacket badFontDigest = makePacket(static_cast<float>(fbWidth), static_cast<float>(fbHeight), 0);
			addQuad(badFontDigest, 0.0f, 0.0f, static_cast<float>(fbWidth), static_cast<float>(fbHeight), colorRgba(255, 0, 0, 255),
				0.0f, 0.0f, static_cast<float>(fbWidth), static_cast<float>(fbHeight), UI::kFontAtlasTexture);
			badFontDigest.fontDigest = 0;
			badFontDigest.digest = UI::uiPacketDigest(badFontDigest);
			const std::uint64_t drawsBefore = localDrawer.stats().draws;
			const GL_RHI::GlUiDrawResult first = localDrawer.draw(badIndex, fbWidth, fbHeight);
			const GL_RHI::GlUiDrawResult second = localDrawer.draw(badFontDigest, fbWidth, fbHeight);
			const Capture capture = captureFrame();
			const Rgb center = pixelAt(capture, fbWidth / 2, fbHeight / 2);
			const bool ok = !first.ok && first.error == "invalid-packet" && !second.ok && second.error == "invalid-packet"
				&& localDrawer.stats().draws == drawsBefore && nearRgb(center, 10, 20, 30, 1);
			emit("reject-malformed-draw", ok, text("badIndex=", tokenOr(first.error), ",badFontDigest=", tokenOr(second.error),
				",drawsDelta=", localDrawer.stats().draws - drawsBefore, ",center=", rgbText(center), ",bg=10/20/30"));
		}

		// ---- 17..20. font atlas upload / cache / LRU ----
		const UI::UiFontAtlas redAtlas = makeUniformAtlas(4, 4, 255, 0, 0);
		const UI::UiFontAtlas blueAtlas = makeUniformAtlas(4, 4, 0, 0, 255);
		{
			resetState();
			clearTo(10, 20, 30);
			const UI::UiPacket redPacket = makeFontPacket(redAtlas, true, fbWidth, fbHeight);
			const std::string validate = UI::validateUiPacket(redPacket);
			const GL_RHI::GlUiDrawResult drawn = fontDrawer.draw(redPacket, fbWidth, fbHeight);
			const Capture capture = captureFrame();
			savePpm("ui-t22-font-first-upload-and-pixels.ppm", capture);
			const Rgb center = pixelAt(capture, fbWidth / 2, fbHeight / 2);
			const bool ok = validate.empty() && drawn.ok && drawn.error.empty() && fontDrawer.stats().fontUploads == 1
				&& fontDrawer.cachedFontTextures() == 1 && fontDrawer.stats().draws == 1 && nearRgb(center, 255, 0, 0, 2);
			emit("font-first-upload-and-pixels", ok, text("validate=", validate.empty() ? std::string("ok") : validate, ",drawOk=", drawn.ok ? 1 : 0,
				",error=", tokenOr(drawn.error), ",uploads=", fontDrawer.stats().fontUploads, ",cached=", fontDrawer.cachedFontTextures(),
				",draws=", fontDrawer.stats().draws, ",pixel=", rgbText(center), ",expect=255/0/0"));
		}
		{
			UI::UiPacket redNoAtlas = makeFontPacket(redAtlas, false, fbWidth, fbHeight);
			const UI::UiPacket redWithAtlas = makeFontPacket(redAtlas, true, fbWidth, fbHeight);
			const std::string noAtlasValidate = UI::validateUiPacket(redNoAtlas);
			const std::uint64_t uploadsBefore = fontDrawer.stats().fontUploads;
			clearTo(10, 20, 30);
			const GL_RHI::GlUiDrawResult first = fontDrawer.draw(redWithAtlas, fbWidth, fbHeight);
			clearTo(10, 20, 30);
			const GL_RHI::GlUiDrawResult second = fontDrawer.draw(redNoAtlas, fbWidth, fbHeight);
			const Capture capture = captureFrame();
			savePpm("ui-t22-font-same-digest-no-reupload.ppm", capture);
			const Rgb center = pixelAt(capture, fbWidth / 2, fbHeight / 2);
			const bool ok = noAtlasValidate.empty() && first.ok && second.ok && second.error.empty()
				&& fontDrawer.stats().fontUploads == uploadsBefore && fontDrawer.cachedFontTextures() == 1
				&& nearRgb(center, 255, 0, 0, 2);
			emit("font-same-digest-no-reupload", ok, text("validateNoAtlas=", noAtlasValidate.empty() ? std::string("ok") : noAtlasValidate,
				",firstOk=", first.ok ? 1 : 0, ",secondOk=", second.ok ? 1 : 0, ",error=", tokenOr(second.error),
				",uploadsBefore=", uploadsBefore, ",uploadsAfter=", fontDrawer.stats().fontUploads, ",cached=", fontDrawer.cachedFontTextures(),
				",pixel=", rgbText(center)));
		}
		{
			const UI::UiPacket bluePacket = makeFontPacket(blueAtlas, true, fbWidth, fbHeight);
			const UI::UiPacket redNoAtlas = makeFontPacket(redAtlas, false, fbWidth, fbHeight);
			clearTo(10, 20, 30);
			const GL_RHI::GlUiDrawResult blueDrawn = fontDrawer.draw(bluePacket, fbWidth, fbHeight);
			const Capture blueCapture = captureFrame();
			savePpm("ui-t22-font-new-digest-reupload.ppm", blueCapture);
			const Rgb bluePixel = pixelAt(blueCapture, fbWidth / 2, fbHeight / 2);
			const std::uint64_t uploadsAfterBlue = fontDrawer.stats().fontUploads;
			const std::size_t cachedAfterBlue = fontDrawer.cachedFontTextures();
			clearTo(10, 20, 30);
			const GL_RHI::GlUiDrawResult oldDrawn = fontDrawer.draw(redNoAtlas, fbWidth, fbHeight);
			const Capture redCapture = captureFrame();
			savePpm("ui-t22-font-old-digest-still-draws.ppm", redCapture);
			const Rgb redPixel = pixelAt(redCapture, fbWidth / 2, fbHeight / 2);
			const bool ok = blueDrawn.ok && oldDrawn.ok && oldDrawn.error.empty() && uploadsAfterBlue == 2
				&& fontDrawer.stats().fontUploads == 2 && cachedAfterBlue == 2 && fontDrawer.cachedFontTextures() == 2
				&& nearRgb(bluePixel, 0, 0, 255, 2) && nearRgb(redPixel, 255, 0, 0, 2);
			emit("font-new-digest-reupload-old-still-draws", ok, text("blueOk=", blueDrawn.ok ? 1 : 0, ",blue=", rgbText(bluePixel),
				",oldOk=", oldDrawn.ok ? 1 : 0, ",old=", rgbText(redPixel), ",uploads=", uploadsAfterBlue, ",cached=", cachedAfterBlue));
		}
		{
			const UI::UiFontAtlas yellowAtlas = makeUniformAtlas(4, 4, 255, 255, 0);
			const UI::UiFontAtlas cyanAtlas = makeUniformAtlas(4, 4, 0, 255, 255);
			const UI::UiFontAtlas magentaAtlas = makeUniformAtlas(4, 4, 255, 0, 255);
			bool uploadsOk = true;
			auto uploadOne = [&](const UI::UiFontAtlas& atlas)
			{
				const UI::UiPacket packet = makeFontPacket(atlas, true, fbWidth, fbHeight);
				clearTo(10, 20, 30);
				uploadsOk = fontDrawer.draw(packet, fbWidth, fbHeight).ok && uploadsOk;
			};
			uploadOne(yellowAtlas);
			uploadOne(cyanAtlas);
			uploadOne(magentaAtlas);
			const std::uint64_t uploads = fontDrawer.stats().fontUploads;
			const std::uint64_t evictions = fontDrawer.stats().fontEvictions;
			const std::size_t cached = fontDrawer.cachedFontTextures();
			// LRU order after the steps above: blue is the least recently used.
			const UI::UiPacket blueNoAtlas = makeFontPacket(blueAtlas, false, fbWidth, fbHeight);
			const std::uint64_t drawsBeforeMissing = fontDrawer.stats().draws;
			clearTo(10, 20, 30);
			const GL_RHI::GlUiDrawResult missing = fontDrawer.draw(blueNoAtlas, fbWidth, fbHeight);
			const std::uint64_t missingDrawsAfter = fontDrawer.stats().draws;
			const Capture missingCapture = captureFrame();
			const Rgb missingPixel = pixelAt(missingCapture, fbWidth / 2, fbHeight / 2);
			const UI::UiPacket magentaPacket = makeFontPacket(magentaAtlas, true, fbWidth, fbHeight);
			clearTo(10, 20, 30);
			const GL_RHI::GlUiDrawResult recent = fontDrawer.draw(magentaPacket, fbWidth, fbHeight);
			const Capture recentCapture = captureFrame();
			savePpm("ui-t22-font-lru-evict-and-missing.ppm", recentCapture);
			const Rgb recentPixel = pixelAt(recentCapture, fbWidth / 2, fbHeight / 2);
			const bool ok = uploadsOk && uploads == 5 && evictions >= 1 && cached == 4 && fontDrawer.cachedFontTextures() == 4
				&& !missing.ok && missing.error == "font-missing" && missingDrawsAfter == drawsBeforeMissing
				&& nearRgb(missingPixel, 10, 20, 30, 1) && recent.ok && nearRgb(recentPixel, 255, 0, 255, 2);
			emit("font-lru-evict-and-missing", ok, text("uploads=", uploads, ",evictions=", evictions, ",cached=", cached,
				",missingError=", tokenOr(missing.error), ",missingDrawsDelta=", missingDrawsAfter - drawsBeforeMissing,
				",missingPixel=", rgbText(missingPixel), ",recentOk=", recent.ok ? 1 : 0, ",recentPixel=", rgbText(recentPixel)));
		}

		// ---- 21. drawer-state-restore (drawer uploads a font under foreign state) ----
		{
			resetState();
			applyForeignState(geo, otherTexture);
			GlStateSnapshot before{};
			captureGlState(before);
			const bool foreignBefore = foreignStateApplied(before, geo, otherTexture);
			const UI::UiFontAtlas orangeAtlas = makeUniformAtlas(4, 4, 255, 128, 0);
			const UI::UiPacket orangePacket = makeFontPacket(orangeAtlas, true, fbWidth, fbHeight);
			const std::uint64_t uploadsBefore = localDrawer.stats().fontUploads;
			const GL_RHI::GlUiDrawResult drawn = localDrawer.draw(orangePacket, fbWidth, fbHeight);
			GlStateSnapshot after{};
			captureGlState(after);
			const bool foreignAfter = foreignStateApplied(after, geo, otherTexture);
			const std::string diff = snapshotDiff(before, after);
			resetState();
			clearTo(10, 20, 30);
			const bool ok = drawn.ok && drawn.error.empty() && foreignBefore && foreignAfter && diff.empty()
				&& localDrawer.stats().fontUploads == uploadsBefore + 1;
			emit("drawer-state-restore", ok, text("drawOk=", drawn.ok ? 1 : 0, ",error=", tokenOr(drawn.error),
				",foreignApplied=", foreignBefore ? 1 : 0, ",foreignAfter=", foreignAfter ? 1 : 0, ",stateDiff=", diff.empty() ? std::string("-") : diff,
				",uploadsDelta=", localDrawer.stats().fontUploads - uploadsBefore));
		}

		// ---- 22. host-drawfrozen ----
		{
			resetState();
			clearTo(10, 20, 30);
			const GL_RHI::GlUiDrawResult first = RuntimeGuiHost::drawFrozen(packetA);
			const GL_RHI::GlUiDrawResult second = RuntimeGuiHost::drawFrozen(packetA);
			const Capture capture = captureFrame();
			savePpm("ui-t22-host-drawfrozen.ppm", capture);
			const Rgb rect = pixelAt(capture, 44, 52);
			const Rgb background = pixelAt(capture, fbWidth - 20, fbHeight - 20);
			const bool ok = rAOk && first.ok && second.ok && first.error.empty() && second.error.empty()
				&& nearRgb(rect, 255, 0, 0, 2) && nearRgb(background, 10, 20, 30, 1);
			emit("host-drawfrozen", ok, text("firstOk=", first.ok ? 1 : 0, ",secondOk=", second.ok ? 1 : 0, ",error=", tokenOr(second.error),
				",rect=", rgbText(rect), ",bg=", rgbText(background)));
		}

		// ---- 23. host-state-restore ----
		{
			resetState();
			applyForeignState(geo, otherTexture);
			GlStateSnapshot before{};
			captureGlState(before);
			const bool foreignBefore = foreignStateApplied(before, geo, otherTexture);
			const GL_RHI::GlUiDrawResult drawn = RuntimeGuiHost::drawFrozen(packetA);
			GlStateSnapshot after{};
			captureGlState(after);
			const bool foreignAfter = foreignStateApplied(after, geo, otherTexture);
			const std::string diff = snapshotDiff(before, after);
			const Capture capture = captureFrame();
			savePpm("ui-t22-host-state-restore.ppm", capture);
			const Rgb rect = pixelAt(capture, 44, 52);
			resetState();
			const bool ok = drawn.ok && drawn.error.empty() && foreignBefore && foreignAfter && diff.empty() && nearRgb(rect, 255, 0, 0, 2);
			emit("host-state-restore", ok, text("drawOk=", drawn.ok ? 1 : 0, ",error=", tokenOr(drawn.error), ",foreignApplied=", foreignBefore ? 1 : 0,
				",foreignAfter=", foreignAfter ? 1 : 0, ",stateDiff=", diff.empty() ? std::string("-") : diff, ",rect=", rgbText(rect)));
		}

		// ---- 24. wrong-thread-freeze ----
		{
			const std::uint64_t gateBefore = GL_RHI::glOwnerGateRejectedCalls();
			bool workerFreezeOk = true;
			std::string workerFreezeError = "unset";
			std::size_t workerFreezeCommands = 99;
			std::string workerRenderError = "unset";
			bool workerRenderOk = true;
			std::thread worker([&]()
			{
				const RuntimeGuiFrameResult frozen = RuntimeGuiHost::freezeFrame({ window, []() {}, 0u, 77u });
				workerFreezeOk = frozen.ok;
				workerFreezeError = frozen.error;
				workerFreezeCommands = frozen.packet.commands.size();
				const RuntimeGuiFrameResult rendered = RuntimeGuiHost::renderFrame({ window, []() {}, 0u, 78u });
				workerRenderOk = rendered.ok;
				workerRenderError = rendered.error;
			});
			worker.join();
			const std::uint64_t gateAfter = GL_RHI::glOwnerGateRejectedCalls();
			resetState();
			clearTo(10, 20, 30);
			const RuntimeGuiFrameResult mainFrame = RuntimeGuiHost::freezeFrame({ window,
				[]()
				{
					ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(100.0f, 110.0f), ImVec2(140.0f, 150.0f), IM_COL32(0, 255, 0, 255));
				}, 0u, 79u });
			const bool ok = !workerFreezeOk && workerFreezeError == "wrong-thread" && workerFreezeCommands == 0
				&& !workerRenderOk && workerRenderError == "wrong-thread" && gateAfter == gateBefore
				&& mainFrame.ok && mainFrame.packet.frameId == 79 && UI::validateUiPacket(mainFrame.packet).empty();
			emit("wrong-thread-freeze", ok, text("workerFreeze=", tokenOr(workerFreezeError), ",workerRender=", tokenOr(workerRenderError),
				",workerCommands=", workerFreezeCommands, ",gateDelta=", static_cast<long long>(gateAfter - gateBefore),
				",mainOk=", mainFrame.ok ? 1 : 0, ",mainFrameId=", mainFrame.packet.frameId));
		}

		// ---- 25. wrong-thread-draw ----
		{
			const std::uint64_t gateBefore = GL_RHI::glOwnerGateRejectedCalls();
			std::string hostDrawError = "unset";
			bool ownInitOk = true;
			std::string ownInitError = "unset";
			std::string ownDraw1 = "unset";
			std::string ownDraw2 = "unset";
			bool ownReleaseOk = true;
			std::string ownReleaseError = "unset";
			std::uint64_t ownRejects = 0;
			std::string localWrongError = "unset";
			std::thread worker([&]()
			{
				const GL_RHI::GlUiDrawResult hostDraw = RuntimeGuiHost::drawFrozen(packetA);
				hostDrawError = hostDraw.error;
				GL_RHI::GlUiDraw own;
				ownInitOk = own.ensureInitialized(&ownInitError);
				const GL_RHI::GlUiDrawResult d1 = own.draw(packetA, fbWidth, fbHeight);
				const GL_RHI::GlUiDrawResult d2 = own.draw(packetA, fbWidth, fbHeight);
				ownDraw1 = d1.error;
				ownDraw2 = d2.error;
				ownReleaseOk = own.release();
				ownReleaseError = own.lastError();
				ownRejects = own.stats().wrongThreadRejects;
				const GL_RHI::GlUiDrawResult localWrong = localDrawer.draw(packetA, fbWidth, fbHeight);
				localWrongError = localWrong.error;
			});
			worker.join();
			const std::uint64_t gateAfter = GL_RHI::glOwnerGateRejectedCalls();
			resetState();
			clearTo(10, 20, 30);
			const GL_RHI::GlUiDrawResult mainDraw = RuntimeGuiHost::drawFrozen(packetA);
			const Capture capture = captureFrame();
			const Rgb rect = pixelAt(capture, 44, 52);
			const bool ok = hostDrawError == "wrong-thread" && !ownInitOk && ownInitError == "wrong-thread"
				&& ownDraw1 == "wrong-thread" && ownDraw2 == "wrong-thread" && !ownReleaseOk && ownReleaseError == "wrong-thread"
				&& ownRejects == 3 && localWrongError == "wrong-thread" && localDrawer.stats().wrongThreadRejects == 1
				&& gateAfter == gateBefore && mainDraw.ok && nearRgb(rect, 255, 0, 0, 2);
			emit("wrong-thread-draw", ok, text("hostDraw=", tokenOr(hostDrawError), ",ownInit=", tokenOr(ownInitError),
				",ownDraw1=", tokenOr(ownDraw1), ",ownDraw2=", tokenOr(ownDraw2), ",ownRelease=", tokenOr(ownReleaseError),
				",ownRejects=", ownRejects, ",localWrong=", tokenOr(localWrongError), ",localRejects=", localDrawer.stats().wrongThreadRejects,
				",gateDelta=", static_cast<long long>(gateAfter - gateBefore), ",mainOk=", mainDraw.ok ? 1 : 0, ",rect=", rgbText(rect)));
		}

		// ---- 26. wrong-thread-shutdown-safe ----
		{
			std::thread worker([&]()
			{
				RuntimeGuiHost::shutdown();
			});
			worker.join();
			const std::string shutdownError = RuntimeGuiHost::lastFrameError();
			const bool stillInitialized = RuntimeGuiHost::initialized();
			resetState();
			clearTo(10, 20, 30);
			const RuntimeGuiFrameResult frame = RuntimeGuiHost::renderFrame({ window,
				[]()
				{
					ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(8.0f, 8.0f), ImVec2(80.0f, 60.0f), IM_COL32(255, 0, 0, 255));
				}, 0u, 105u });
			const bool cleared = RuntimeGuiHost::lastFrameError().empty();
			const bool ok = shutdownError == "wrong-thread" && stillInitialized && frame.ok && cleared && frame.packet.frameId == 105;
			emit("wrong-thread-shutdown-safe", ok, text("error=", tokenOr(shutdownError), ",stillInitialized=", stillInitialized ? 1 : 0,
				",renderOk=", frame.ok ? 1 : 0, ",frameId=", frame.packet.frameId, ",cleared=", cleared ? 1 : 0));
		}

		// ---- 27. render-frame-sync ----
		{
			resetState();
			clearTo(10, 20, 30);
			const RuntimeGuiFrameResult frame = RuntimeGuiHost::renderFrame({ window,
				[]()
				{
					ImDrawList* bg = ImGui::GetBackgroundDrawList();
					bg->AddRectFilled(ImVec2(8.0f, 8.0f), ImVec2(80.0f, 60.0f), IM_COL32(255, 0, 0, 255));
					bg->AddText(ImVec2(12.0f, 12.0f), IM_COL32(255, 255, 255, 255), "sync frame");
				}, 7u, 106u });
			const Capture capture = captureFrame();
			savePpm("ui-t22-render-frame-sync.ppm", capture);
			const Rgb rect = pixelAt(capture, 44, 52);
			const Rgb background = pixelAt(capture, fbWidth - 20, fbHeight - 20);
			const std::string validate = UI::validateUiPacket(frame.packet);
			const bool ok = frame.ok && frame.error.empty() && frame.packet.frameId == 106 && validate.empty()
				&& !frame.packet.commands.empty() && frame.packet.digest == UI::uiPacketDigest(frame.packet)
				&& RuntimeGuiHost::lastFrameError().empty() && nearRgb(rect, 255, 0, 0, 2) && nearRgb(background, 10, 20, 30, 1);
			emit("render-frame-sync", ok, text("ok=", frame.ok ? 1 : 0, ",error=", tokenOr(frame.error), ",frameId=", frame.packet.frameId,
				",commands=", frame.packet.commands.size(), ",validate=", validate.empty() ? std::string("ok") : validate,
				",digest=", hex64(frame.packet.digest), ",rect=", rgbText(rect), ",bg=", rgbText(background),
				",lastError=", tokenOr(RuntimeGuiHost::lastFrameError())));
		}

		// ---- 28. next-frame-no-pollution ----
		// A depth-tested geometry pass, then a translucent fullscreen UI frame,
		// then a new geometry pass that clears only colour. If the UI draw leaked
		// depth writes, depth test/mask, blending or the viewport, the second
		// pass would show it.
		{
			resetState();
			glUseProgram(geo.program);
			glBindVertexArray(geo.vao);
			glViewport(0, 0, fbWidth, fbHeight);
			glDisable(GL_SCISSOR_TEST);
			glEnable(GL_DEPTH_TEST);
			glDepthFunc(GL_LESS);
			glDepthMask(GL_TRUE);
			glDisable(GL_BLEND);
			glDisable(GL_CULL_FACE);
			for (int i = 0; i < kPlaneCount; ++i)
			{
				glDisable(static_cast<GLenum>(GL_CLIP_DISTANCE0 + i));
			}
			glClearColor(0.1f, 0.2f, 0.3f, 1.0f);
			glClearDepth(1.0);
			glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
			gatedFinish();
			// Frame A: left half at depth 0.5, background elsewhere (depth 1.0).
			drawGeoQuad(geo, fbWidth, fbHeight, 0.0f, 0.0f, static_cast<float>(fbWidth) / 2.0f, static_cast<float>(fbHeight),
				0.5f, 0.2f, 0.4f, 0.6f, 1.0f);
			gatedFinish();
			UI::UiPacket overlay = makePacket(static_cast<float>(fbWidth), static_cast<float>(fbHeight), 0);
			addQuad(overlay, 0.0f, 0.0f, static_cast<float>(fbWidth), static_cast<float>(fbHeight), colorRgba(0, 255, 0, 128),
				0.0f, 0.0f, static_cast<float>(fbWidth), static_cast<float>(fbHeight));
			overlay.digest = UI::uiPacketDigest(overlay);
			const GL_RHI::GlUiDrawResult uiDrawn = RuntimeGuiHost::drawFrozen(overlay);
			const Capture frameA = captureFrame();
			savePpm("ui-t22-next-frame-a.ppm", frameA);
			const Rgb leftA = pixelAt(frameA, fbWidth / 4, (fbHeight * 3) / 4);
			const Rgb rightA = pixelAt(frameA, (fbWidth * 3) / 4, (fbHeight * 3) / 4);
			// Frame B: clear colour only, then draw a fullscreen quad at depth 0.75.
			glClearColor(0.1f, 0.2f, 0.3f, 1.0f);
			glClear(GL_COLOR_BUFFER_BIT);
			gatedFinish();
			drawGeoQuad(geo, fbWidth, fbHeight, 0.0f, 0.0f, static_cast<float>(fbWidth), static_cast<float>(fbHeight),
				0.75f, 0.8f, 0.6f, 0.4f, 1.0f);
			gatedFinish();
			const Capture frameB = captureFrame();
			savePpm("ui-t22-next-frame-b.ppm", frameB);
			const Rgb leftB = pixelAt(frameB, fbWidth / 4, (fbHeight * 3) / 4);
			const Rgb rightB = pixelAt(frameB, (fbWidth * 3) / 4, (fbHeight * 3) / 4);
			resetState();
			const bool frameAOk = nearRgb(leftA, 25, 179, 76, 4) && nearRgb(rightA, 13, 153, 38, 4);
			// Left was written at depth 0.5 -> 0.75 fails -> background only.
			// Right was never written -> depth 0.75 passes -> geo colour.
			const bool frameBOk = nearRgb(leftB, 26, 51, 77, 2) && nearRgb(rightB, 204, 153, 102, 2);
			const bool ok = uiDrawn.ok && frameAOk && frameBOk;
			emit("next-frame-no-pollution", ok, text("uiOk=", uiDrawn.ok ? 1 : 0, ",frameA=", frameAOk ? 1 : 0, ",frameB=", frameBOk ? 1 : 0,
				",aLeft=", rgbText(leftA), ",aRight=", rgbText(rightA), ",bLeft=", rgbText(leftB), ",bRight=", rgbText(rightB),
				",expectA=25/179/76|13/153/38,expectB=26/51/77|204/153/102"));
		}

		// ---- 29. empty-panels-frame ----
		{
			resetState();
			clearTo(10, 20, 30);
			const RuntimeGuiFrameResult frame = RuntimeGuiHost::renderFrame({ window, std::function<void()>{}, 0u, 107u });
			const Capture capture = captureFrame();
			savePpm("ui-t22-empty-panels-frame.ppm", capture);
			const Rgb background = pixelAt(capture, fbWidth - 20, fbHeight - 20);
			const std::string validate = UI::validateUiPacket(frame.packet);
			const bool ok = frame.ok && frame.error.empty() && frame.packet.frameId == 107 && !frame.packet.commands.empty()
				&& validate.empty() && frame.packet.digest == UI::uiPacketDigest(frame.packet)
				&& nearRgb(background, 10, 20, 30, 1) && RuntimeGuiHost::lastFrameError().empty();
			emit("empty-panels-frame", ok, text("ok=", frame.ok ? 1 : 0, ",error=", tokenOr(frame.error), ",frameId=", frame.packet.frameId,
				",commands=", frame.packet.commands.size(), ",validate=", validate.empty() ? std::string("ok") : validate,
				",bg=", rgbText(background), ",lastError=", tokenOr(RuntimeGuiHost::lastFrameError())));
		}

		// ---- 30. post-shutdown-reject ----
		const std::size_t cachedBeforeRelease = localDrawer.cachedFontTextures() + fontDrawer.cachedFontTextures();
		{
			RuntimeGuiHost::shutdown();
			RuntimeGuiHost::shutdown();
			const bool initializedAfter = RuntimeGuiHost::initialized();
			const RuntimeGuiFrameResult result = RuntimeGuiHost::freezeFrame({ window, []() {}, 0u, 108u });
			const bool emptyPacket = result.packet.commands.empty() && result.packet.vertices.empty() && result.packet.indices.empty()
				&& result.packet.digest == 0;
			const bool localReleased = localDrawer.release();
			const bool fontReleased = fontDrawer.release();
			const bool ok = !initializedAfter && !result.ok && result.error == "not-initialized" && emptyPacket && localReleased && fontReleased;
			emit("post-shutdown-reject", ok, text("initialized=", initializedAfter ? 1 : 0, ",ok=", result.ok ? 1 : 0,
				",error=", tokenOr(result.error), ",emptyPacket=", emptyPacket ? 1 : 0, ",localReleased=", localReleased ? 1 : 0,
				",fontReleased=", fontReleased ? 1 : 0));
		}

		const GL_RHI::UiDrawStats localStats = localDrawer.stats();
		const GL_RHI::UiDrawStats fontStats = fontDrawer.stats();
		bool passed = false;
		{
			// Finish first so the stats line reflects the full subcheck count,
			// then clean up the GL context.
			geo.release();
			if (otherTexture != 0)
			{
				glActiveTexture(GL_TEXTURE0);
				glDeleteTextures(1, &otherTexture);
				otherTexture = 0;
			}
			glfwMakeContextCurrent(nullptr);
			glfwDestroyWindow(window);
			window = nullptr;
		}
		passed = finish(localStats, fontStats, cachedBeforeRelease, captures);
		glfwTerminate();
		return passed;
	}
}
