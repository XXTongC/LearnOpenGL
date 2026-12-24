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
// scissor-test enable state, unpack alignment, and the enable state /
// parameters of blend, scissor and depth tests.
//
// Per-command clipping: the owner gate does not wrap glScissor, so the clip
// rectangle is enforced with four GL_CLIP_DISTANCE planes evaluated in pixel
// space by the vertex shader (the same pixels a scissor box would keep; the
// caller's scissor box is never changed and scissor test is off while we draw).
//
// Font textures are cached by font digest in a small LRU (kMaxFontTextures).

#include "GlUiDraw.h"

#include "GlOwnerGate.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#if defined(_WIN32)
extern "C" __declspec(dllimport) void* __stdcall wglGetCurrentContext(void);
#endif

namespace GL_RHI
{
	namespace
	{
		constexpr char kVertexShaderSource[] =
			"#version 460 core\n"
			"layout(location = 0) in vec2 aPosition;\n"
			"layout(location = 1) in vec2 aUv;\n"
			"layout(location = 2) in vec4 aColor;\n"
			"uniform float uViewportWidth;\n"
			"uniform float uViewportHeight;\n"
			"uniform float uClipLeft;\n"
			"uniform float uClipTop;\n"
			"uniform float uClipRight;\n"
			"uniform float uClipBottom;\n"
			"out vec2 vUv;\n"
			"out vec4 vColor;\n"
			"void main()\n"
			"{\n"
			"\tvec2 pixel = aPosition;\n"
			"\tgl_Position = vec4(pixel.x / uViewportWidth * 2.0 - 1.0, 1.0 - pixel.y / uViewportHeight * 2.0, 0.0, 1.0);\n"
			"\tgl_ClipDistance[0] = pixel.x - uClipLeft;\n"
			"\tgl_ClipDistance[1] = uClipRight - pixel.x;\n"
			"\tgl_ClipDistance[2] = pixel.y - uClipTop;\n"
			"\tgl_ClipDistance[3] = uClipBottom - pixel.y;\n"
			"\tvUv = aUv;\n"
			"\tvColor = aColor;\n"
			"}\n";

		constexpr char kFragmentShaderSource[] =
			"#version 460 core\n"
			"in vec2 vUv;\n"
			"in vec4 vColor;\n"
			"uniform sampler2D uFont;\n"
			"out vec4 oColor;\n"
			"void main()\n"
			"{\n"
			"\toColor = vColor * texture(uFont, vUv);\n"
			"}\n";

		constexpr int kClipPlaneCount = 4;

		bool hasCurrentGlContext() noexcept
		{
#if defined(_WIN32)
			return wglGetCurrentContext() != nullptr;
#else
			return true;
#endif
		}

		bool ownerThreadReady() noexcept
		{
			return glOwnerThreadBound() && glOnOwnerThread();
		}

		// Zero-argument entry points are spelled through GateInvoke directly: the
		// generated variadic wrappers in GlOwnerGate.h cannot take an empty
		// __VA_ARGS__ under a strict preprocessor.
		GLuint gatedCreateProgram() noexcept
		{
			return ::GL_RHI::GateInvoke<decltype(glad_glCreateProgram)>::call("glCreateProgram", glad_glCreateProgram);
		}

		GLenum gatedGetError() noexcept
		{
			return ::GL_RHI::GateInvoke<decltype(glad_glGetError)>::call("glGetError", glad_glGetError);
		}

		// Drains pending GL errors; returns true when at least one was pending.
		bool drainGlErrors() noexcept
		{
			bool hadError = false;
			for (int i = 0; i < 64; ++i)
			{
				if (gatedGetError() == GL_NO_ERROR)
				{
					break;
				}
				hadError = true;
			}
			return hadError;
		}

		// The GL state snapshot the drawer restores after every draw / init.
		struct GlStateSnapshot
		{
			GLint program{ 0 };
			GLint vao{ 0 };
			GLint arrayBuffer{ 0 };
			GLint activeTexture{ GL_TEXTURE0 };
			GLint texture2DUnit0{ 0 };
			GLint viewport[4]{ 0, 0, 0, 0 };
			GLboolean blend{ GL_FALSE };
			GLboolean depthTest{ GL_FALSE };
			GLboolean cullFace{ GL_FALSE };
			GLboolean scissorTest{ GL_FALSE };
			GLboolean clipDistance[kClipPlaneCount]{ GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE };
			GLint blendEquationRgb{ GL_FUNC_ADD };
			GLint blendEquationAlpha{ GL_FUNC_ADD };
			GLint blendSrcRgb{ GL_ONE };
			GLint blendDstRgb{ GL_ZERO };
			GLint blendSrcAlpha{ GL_ONE };
			GLint blendDstAlpha{ GL_ZERO };
			GLint unpackAlignment{ 4 };
		};

		void captureGlState(GlStateSnapshot& state)
		{
			glGetIntegerv(GL_CURRENT_PROGRAM, &state.program);
			glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &state.vao);
			glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &state.arrayBuffer);
			glGetIntegerv(GL_ACTIVE_TEXTURE, &state.activeTexture);
			glActiveTexture(GL_TEXTURE0);
			glGetIntegerv(GL_TEXTURE_BINDING_2D, &state.texture2DUnit0);
			glGetIntegerv(GL_VIEWPORT, state.viewport);
			glGetIntegerv(GL_BLEND_EQUATION_RGB, &state.blendEquationRgb);
			glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &state.blendEquationAlpha);
			glGetIntegerv(GL_BLEND_SRC_RGB, &state.blendSrcRgb);
			glGetIntegerv(GL_BLEND_DST_RGB, &state.blendDstRgb);
			glGetIntegerv(GL_BLEND_SRC_ALPHA, &state.blendSrcAlpha);
			glGetIntegerv(GL_BLEND_DST_ALPHA, &state.blendDstAlpha);
			glGetIntegerv(GL_UNPACK_ALIGNMENT, &state.unpackAlignment);
			state.blend = glIsEnabled(GL_BLEND);
			state.depthTest = glIsEnabled(GL_DEPTH_TEST);
			state.cullFace = glIsEnabled(GL_CULL_FACE);
			state.scissorTest = glIsEnabled(GL_SCISSOR_TEST);
			for (int i = 0; i < kClipPlaneCount; ++i)
			{
				state.clipDistance[i] = glIsEnabled(static_cast<GLenum>(GL_CLIP_DISTANCE0 + i));
			}
		}

		void restoreGlState(const GlStateSnapshot& state)
		{
			glUseProgram(static_cast<GLuint>(state.program));
			glBindVertexArray(static_cast<GLuint>(state.vao));
			glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(state.arrayBuffer));
			glActiveTexture(GL_TEXTURE0);
			glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(state.texture2DUnit0));
			glActiveTexture(static_cast<GLenum>(state.activeTexture));
			glViewport(state.viewport[0], state.viewport[1], state.viewport[2], state.viewport[3]);
			if (state.blend != GL_FALSE)
			{
				glEnable(GL_BLEND);
			}
			else
			{
				glDisable(GL_BLEND);
			}
			if (state.depthTest != GL_FALSE)
			{
				glEnable(GL_DEPTH_TEST);
			}
			else
			{
				glDisable(GL_DEPTH_TEST);
			}
			if (state.cullFace != GL_FALSE)
			{
				glEnable(GL_CULL_FACE);
			}
			else
			{
				glDisable(GL_CULL_FACE);
			}
			if (state.scissorTest != GL_FALSE)
			{
				glEnable(GL_SCISSOR_TEST);
			}
			else
			{
				glDisable(GL_SCISSOR_TEST);
			}
			for (int i = 0; i < kClipPlaneCount; ++i)
			{
				if (state.clipDistance[i] != GL_FALSE)
				{
					glEnable(static_cast<GLenum>(GL_CLIP_DISTANCE0 + i));
				}
				else
				{
					glDisable(static_cast<GLenum>(GL_CLIP_DISTANCE0 + i));
				}
			}
			glBlendEquationSeparate(static_cast<GLenum>(state.blendEquationRgb), static_cast<GLenum>(state.blendEquationAlpha));
			glBlendFuncSeparate(static_cast<GLenum>(state.blendSrcRgb), static_cast<GLenum>(state.blendDstRgb), static_cast<GLenum>(state.blendSrcAlpha), static_cast<GLenum>(state.blendDstAlpha));
			glPixelStorei(GL_UNPACK_ALIGNMENT, state.unpackAlignment);
		}

		GLuint compileShader(GLenum type, const char* source)
		{
			const GLuint shader = glCreateShader(type);
			if (shader == 0)
			{
				return 0;
			}
			glShaderSource(shader, 1, &source, nullptr);
			glCompileShader(shader);
			GLint compiled = GL_FALSE;
			glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
			if (compiled == GL_TRUE)
			{
				return shader;
			}
			glDeleteShader(shader);
			return 0;
		}

		// Integer pixel row/column bounds for a clip rectangle expressed in
		// top-left pixel coordinates: left/top round down, right/bottom round down
		// to the last pixel row (the caller uses an exclusive bound), clamped to
		// [0, limit].
		int clipFloor(double value, int limit)
		{
			if (!(value > 0.0))
			{
				return 0;
			}
			if (value >= static_cast<double>(limit))
			{
				return limit;
			}
			return static_cast<int>(std::floor(value));
		}

		int clipCeil(double value, int limit)
		{
			if (!(value > 0.0))
			{
				return 0;
			}
			if (value >= static_cast<double>(limit))
			{
				return limit;
			}
			return static_cast<int>(std::ceil(value));
		}

		const void* vertexAttributeOffset(std::size_t offset)
		{
			return reinterpret_cast<const void*>(static_cast<std::uintptr_t>(offset));
		}
	} // namespace

	struct GlUiDraw::Impl
	{
		struct FontEntry
		{
			std::uint64_t digest{ 0 };
			GLuint texture{ 0 };
			std::uint64_t lastUse{ 0 };
		};

		GLuint program{ 0 };
		GLuint vao{ 0 };
		GLuint vbo{ 0 };
		GLuint ibo{ 0 };
		GLuint whiteTexture{ 0 };
		GLint viewportWidthLocation{ -1 };
		GLint viewportHeightLocation{ -1 };
		GLint clipLeftLocation{ -1 };
		GLint clipTopLocation{ -1 };
		GLint clipRightLocation{ -1 };
		GLint clipBottomLocation{ -1 };
		GLint fontLocation{ -1 };
		std::vector<FontEntry> fonts;
		std::uint64_t useClock{ 0 };

		bool hasObjects() const
		{
			return program != 0 || vao != 0 || vbo != 0 || ibo != 0 || whiteTexture != 0 || !fonts.empty();
		}

		std::size_t findFontIndex(std::uint64_t digest) const
		{
			for (std::size_t i = 0; i < fonts.size(); ++i)
			{
				if (fonts[i].digest == digest)
				{
					return i;
				}
			}
			return fonts.size();
		}

		GLuint touchFont(std::size_t index)
		{
			useClock += 1;
			fonts[index].lastUse = useClock;
			return fonts[index].texture;
		}

		// Removes every GL object owned by the drawer. The caller guarantees the
		// owner thread and a current context.
		void destroyObjects()
		{
			for (FontEntry& font : fonts)
			{
				if (font.texture != 0)
				{
					glDeleteTextures(1, &font.texture);
				}
			}
			fonts.clear();
			if (whiteTexture != 0)
			{
				glDeleteTextures(1, &whiteTexture);
				whiteTexture = 0;
			}
			if (ibo != 0)
			{
				glDeleteBuffers(1, &ibo);
				ibo = 0;
			}
			if (vbo != 0)
			{
				glDeleteBuffers(1, &vbo);
				vbo = 0;
			}
			if (vao != 0)
			{
				glDeleteVertexArrays(1, &vao);
				vao = 0;
			}
			if (program != 0)
			{
				glDeleteProgram(program);
				program = 0;
			}
			viewportWidthLocation = -1;
			viewportHeightLocation = -1;
			clipLeftLocation = -1;
			clipTopLocation = -1;
			clipRightLocation = -1;
			clipBottomLocation = -1;
			fontLocation = -1;
			useClock = 0;
		}

		// Creates the program, buffers and white texture. On failure everything
		// created so far is deleted and the member names stay zero.
		bool createObjects()
		{
			destroyObjects();

			GLuint vertexShader = compileShader(GL_VERTEX_SHADER, kVertexShaderSource);
			GLuint fragmentShader = compileShader(GL_FRAGMENT_SHADER, kFragmentShaderSource);
			GLuint newProgram = 0;
			if (vertexShader != 0 && fragmentShader != 0)
			{
				newProgram = gatedCreateProgram();
				if (newProgram != 0)
				{
					glAttachShader(newProgram, vertexShader);
					glAttachShader(newProgram, fragmentShader);
					glLinkProgram(newProgram);
					GLint linked = GL_FALSE;
					glGetProgramiv(newProgram, GL_LINK_STATUS, &linked);
					if (linked != GL_TRUE)
					{
						glDeleteProgram(newProgram);
						newProgram = 0;
					}
				}
			}
			if (vertexShader != 0)
			{
				glDeleteShader(vertexShader);
			}
			if (fragmentShader != 0)
			{
				glDeleteShader(fragmentShader);
			}
			if (newProgram == 0 || drainGlErrors())
			{
				if (newProgram != 0)
				{
					glDeleteProgram(newProgram);
				}
				drainGlErrors();
				return false;
			}

			const GLint viewportWidthLocation = glGetUniformLocation(newProgram, "uViewportWidth");
			const GLint viewportHeightLocation = glGetUniformLocation(newProgram, "uViewportHeight");
			const GLint clipLeftLocation = glGetUniformLocation(newProgram, "uClipLeft");
			const GLint clipTopLocation = glGetUniformLocation(newProgram, "uClipTop");
			const GLint clipRightLocation = glGetUniformLocation(newProgram, "uClipRight");
			const GLint clipBottomLocation = glGetUniformLocation(newProgram, "uClipBottom");
			const GLint fontLocation = glGetUniformLocation(newProgram, "uFont");
			if (viewportWidthLocation < 0 || viewportHeightLocation < 0 || clipLeftLocation < 0 || clipTopLocation < 0 || clipRightLocation < 0 || clipBottomLocation < 0 || fontLocation < 0)
			{
				glDeleteProgram(newProgram);
				drainGlErrors();
				return false;
			}

			GLuint newVao = 0;
			GLuint newVbo = 0;
			GLuint newIbo = 0;
			GLuint newWhiteTexture = 0;
			glGenVertexArrays(1, &newVao);
			glGenBuffers(1, &newVbo);
			glGenBuffers(1, &newIbo);
			glGenTextures(1, &newWhiteTexture);

			const GLsizei stride = static_cast<GLsizei>(sizeof(GL_RUNTIME::UI::UiVertex));
			if (newVao != 0 && newVbo != 0 && newIbo != 0)
			{
				glBindVertexArray(newVao);
				glBindBuffer(GL_ARRAY_BUFFER, newVbo);
				glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, newIbo);
				glEnableVertexAttribArray(0);
				glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, stride, vertexAttributeOffset(offsetof(GL_RUNTIME::UI::UiVertex, x)));
				glEnableVertexAttribArray(1);
				glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, stride, vertexAttributeOffset(offsetof(GL_RUNTIME::UI::UiVertex, u)));
				glEnableVertexAttribArray(2);
				glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, stride, vertexAttributeOffset(offsetof(GL_RUNTIME::UI::UiVertex, color)));
			}

			if (newWhiteTexture != 0)
			{
				static const std::uint8_t kWhitePixel[4] = { 255, 255, 255, 255 };
				glActiveTexture(GL_TEXTURE0);
				glBindTexture(GL_TEXTURE_2D, newWhiteTexture);
				glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
				glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
				glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
				glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
				glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
				glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, kWhitePixel);
			}

			const bool failed = drainGlErrors() || newVao == 0 || newVbo == 0 || newIbo == 0 || newWhiteTexture == 0;
			if (failed)
			{
				if (newWhiteTexture != 0)
				{
					glDeleteTextures(1, &newWhiteTexture);
				}
				if (newIbo != 0)
				{
					glDeleteBuffers(1, &newIbo);
				}
				if (newVbo != 0)
				{
					glDeleteBuffers(1, &newVbo);
				}
				if (newVao != 0)
				{
					glDeleteVertexArrays(1, &newVao);
				}
				glDeleteProgram(newProgram);
				drainGlErrors();
				return false;
			}

			program = newProgram;
			vao = newVao;
			vbo = newVbo;
			ibo = newIbo;
			whiteTexture = newWhiteTexture;
			this->viewportWidthLocation = viewportWidthLocation;
			this->viewportHeightLocation = viewportHeightLocation;
			this->clipLeftLocation = clipLeftLocation;
			this->clipTopLocation = clipTopLocation;
			this->clipRightLocation = clipRightLocation;
			this->clipBottomLocation = clipBottomLocation;
			this->fontLocation = fontLocation;
			return true;
		}
	};

	GlUiDraw::GlUiDraw()
		: impl_(std::make_unique<Impl>())
	{
	}

	GlUiDraw::~GlUiDraw()
	{
		// Only the owner thread with a current context may touch GL. A wrong-thread
		// or context-less destruction leaves the objects to the context teardown.
		if (impl_ && initialized_ && !released_ && ownerThreadReady() && hasCurrentGlContext())
		{
			release();
		}
	}

	bool GlUiDraw::ensureInitialized(std::string* error)
	{
		const auto fail = [&](const char* token)
		{
			lastError_ = token;
			if (error != nullptr)
			{
				*error = token;
			}
			return false;
		};
		if (!ownerThreadReady())
		{
			++stats_.wrongThreadRejects;
			return fail("wrong-thread");
		}
		if (initialized_)
		{
			lastError_.clear();
			if (error != nullptr)
			{
				error->clear();
			}
			return true;
		}
		if (!hasCurrentGlContext())
		{
			return fail("no-context");
		}

		drainGlErrors();
		GlStateSnapshot saved;
		captureGlState(saved);

		const bool created = impl_->createObjects();
		restoreGlState(saved);
		drainGlErrors();
		if (!created)
		{
			impl_->destroyObjects();
			return fail("gl-init-failed");
		}

		initialized_ = true;
		released_ = false;
		lastError_.clear();
		if (error != nullptr)
		{
			error->clear();
		}
		return true;
	}

	GlUiDrawResult GlUiDraw::draw(const GL_RUNTIME::UI::UiPacket& packet, int framebufferWidth, int framebufferHeight)
	{
		const auto fail = [&](const char* token)
		{
			lastError_ = token;
			return GlUiDrawResult{ false, token };
		};
		if (!ownerThreadReady())
		{
			++stats_.wrongThreadRejects;
			return fail("wrong-thread");
		}
		std::string initError;
		if (!ensureInitialized(&initError))
		{
			return GlUiDrawResult{ false, initError.empty() ? std::string("gl-init-failed") : initError };
		}
		if (!hasCurrentGlContext())
		{
			return fail("no-context");
		}

		const std::string invalid = GL_RUNTIME::UI::validateUiPacket(packet);
		if (!invalid.empty())
		{
			return fail("invalid-packet");
		}
		if (packet.commands.empty() || packet.vertices.empty() || packet.indices.empty())
		{
			// Nothing to submit: no GL call, no state change.
			lastError_.clear();
			return GlUiDrawResult{ true, {} };
		}

		// A framebuffer with no pixels keeps nothing; every command is clipped
		// away and no GL call is issued.
		if (framebufferWidth <= 0 || framebufferHeight <= 0)
		{
			stats_.skippedDraws += static_cast<std::uint64_t>(packet.commands.size());
			lastError_.clear();
			return GlUiDrawResult{ true, {} };
		}

		// Resolve font requirements before touching GL state.
		bool needsFont = false;
		for (const GL_RUNTIME::UI::UiDrawCommand& command : packet.commands)
		{
			if (command.texture == GL_RUNTIME::UI::kFontAtlasTexture)
			{
				needsFont = true;
				break;
			}
		}
		const std::uint64_t fontDigest = needsFont ? packet.fontDigest : 0;
		bool fontCached = false;
		if (needsFont)
		{
			if (fontDigest == 0)
			{
				return fail("font-missing");
			}
			fontCached = impl_->findFontIndex(fontDigest) < impl_->fonts.size();
			const bool atlasReady = packet.hasFontAtlas && packet.fontAtlas.valid() && packet.fontAtlas.digest == fontDigest;
			if (!fontCached && !atlasReady)
			{
				return fail("font-missing");
			}
		}

		drainGlErrors();
		GlStateSnapshot saved;
		captureGlState(saved);

		// ---- draw state -------------------------------------------------
		glViewport(0, 0, framebufferWidth, framebufferHeight);
		glDisable(GL_DEPTH_TEST);
		glDisable(GL_CULL_FACE);
		glDisable(GL_SCISSOR_TEST);
		glEnable(GL_BLEND);
		glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
		glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
		for (int i = 0; i < kClipPlaneCount; ++i)
		{
			glEnable(static_cast<GLenum>(GL_CLIP_DISTANCE0 + i));
		}

		glUseProgram(impl_->program);
		glActiveTexture(GL_TEXTURE0);
		glBindVertexArray(impl_->vao);
		glBindBuffer(GL_ARRAY_BUFFER, impl_->vbo);
		glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(packet.vertices.size() * sizeof(GL_RUNTIME::UI::UiVertex)), packet.vertices.data(), GL_STREAM_DRAW);
		glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, impl_->ibo);
		glBufferData(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr>(packet.indices.size() * sizeof(std::uint32_t)), packet.indices.data(), GL_STREAM_DRAW);
		glUniform1f(impl_->viewportWidthLocation, static_cast<GLfloat>(framebufferWidth));
		glUniform1f(impl_->viewportHeightLocation, static_cast<GLfloat>(framebufferHeight));
		glUniform1i(impl_->fontLocation, 0);

		if (drainGlErrors())
		{
			restoreGlState(saved);
			return fail("gl-error");
		}

		// ---- font atlas upload (LRU keyed by font digest) ----------------
		GLuint fontTexture = 0;
		if (needsFont)
		{
			if (fontCached)
			{
				fontTexture = impl_->touchFont(impl_->findFontIndex(fontDigest));
			}
			else
			{
				while (impl_->fonts.size() >= kMaxFontTextures)
				{
					std::size_t oldest = 0;
					for (std::size_t i = 1; i < impl_->fonts.size(); ++i)
					{
						if (impl_->fonts[i].lastUse < impl_->fonts[oldest].lastUse)
						{
							oldest = i;
						}
					}
					GLuint evicted = impl_->fonts[oldest].texture;
					impl_->fonts.erase(impl_->fonts.begin() + static_cast<std::ptrdiff_t>(oldest));
					if (evicted != 0)
					{
						glDeleteTextures(1, &evicted);
					}
					++stats_.fontEvictions;
				}

				GLuint uploaded = 0;
				glGenTextures(1, &uploaded);
				if (uploaded != 0)
				{
					glActiveTexture(GL_TEXTURE0);
					glBindTexture(GL_TEXTURE_2D, uploaded);
					glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
					glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
					glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
					glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
					glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
					glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, static_cast<GLint>(packet.fontAtlas.width), static_cast<GLint>(packet.fontAtlas.height), 0, GL_RGBA, GL_UNSIGNED_BYTE, packet.fontAtlas.rgba.data());
				}
				if (drainGlErrors() || uploaded == 0)
				{
					if (uploaded != 0)
					{
						glDeleteTextures(1, &uploaded);
					}
					restoreGlState(saved);
					return fail("gl-error");
				}
				++stats_.fontUploads;
				impl_->useClock += 1;
				impl_->fonts.push_back(Impl::FontEntry{ fontDigest, uploaded, impl_->useClock });
				fontTexture = uploaded;
			}
		}

		// ---- per-command draws -------------------------------------------
		for (const GL_RUNTIME::UI::UiDrawCommand& command : packet.commands)
		{
			if (command.indexCount == 0)
			{
				continue;
			}
			if (!(command.clipWidth > 0.0f) || !(command.clipHeight > 0.0f))
			{
				++stats_.skippedDraws;
				continue;
			}
			const double clipRight = static_cast<double>(command.clipX) + static_cast<double>(command.clipWidth);
			const double clipBottom = static_cast<double>(command.clipY) + static_cast<double>(command.clipHeight);
			const int left = clipFloor(static_cast<double>(command.clipX), framebufferWidth);
			const int top = clipFloor(static_cast<double>(command.clipY), framebufferHeight);
			const int right = clipCeil(clipRight, framebufferWidth);
			const int bottom = clipCeil(clipBottom, framebufferHeight);
			if (right <= left || bottom <= top)
			{
				++stats_.skippedDraws;
				continue;
			}

			GLuint texture = impl_->whiteTexture;
			if (command.texture == GL_RUNTIME::UI::kFontAtlasTexture)
			{
				texture = fontTexture;
			}
			glBindTexture(GL_TEXTURE_2D, texture);
			glUniform1f(impl_->clipLeftLocation, static_cast<GLfloat>(left));
			glUniform1f(impl_->clipTopLocation, static_cast<GLfloat>(top));
			glUniform1f(impl_->clipRightLocation, static_cast<GLfloat>(right));
			glUniform1f(impl_->clipBottomLocation, static_cast<GLfloat>(bottom));

			const std::uintptr_t indexByteOffset = static_cast<std::uintptr_t>(command.indexOffset) * sizeof(std::uint32_t);
			glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(command.indexCount), GL_UNSIGNED_INT, reinterpret_cast<const void*>(indexByteOffset));
			++stats_.draws;
			stats_.vertices += static_cast<std::uint64_t>(command.indexCount);
			stats_.indices += static_cast<std::uint64_t>(command.indexCount);

			if (drainGlErrors())
			{
				restoreGlState(saved);
				return fail("gl-error");
			}
		}

		restoreGlState(saved);
		++stats_.stateRestores;
		lastError_.clear();
		return GlUiDrawResult{ true, {} };
	}

	bool GlUiDraw::release()
	{
		if (!ownerThreadReady())
		{
			lastError_ = "wrong-thread";
			return false;
		}
		if (released_)
		{
			lastError_.clear();
			return true;
		}
		if (impl_->hasObjects() && !hasCurrentGlContext())
		{
			lastError_ = "no-context";
			return false;
		}
		if (impl_)
		{
			impl_->destroyObjects();
		}
		initialized_ = false;
		released_ = true;
		lastError_.clear();
		return true;
	}

	std::size_t GlUiDraw::cachedFontTextures() const
	{
		return impl_ ? impl_->fonts.size() : 0;
	}
}
