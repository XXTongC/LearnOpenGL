#include "renderer/vfx/VfxRenderer.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "core.h"
#include "engine/frame/FrameTrace.h"
#include "renderer/RenderState.h"

namespace GL_VFX
{
	namespace
	{
		constexpr int kTimerSlotCount = 3;
		const char* const kRibbonVertexPath = "shaders/vfx/ribbon.vert";
		const char* const kRibbonFragmentPath = "shaders/vfx/ribbon.frag";
		const char* const kSpriteVertexPath = "shaders/vfx/sprite.vert";
		const char* const kSpriteFragmentPath = "shaders/vfx/sprite.frag";

		bool traceGpuActive()
		{
			return GL_FRAME::FrameTrace::instance().mode() == GL_FRAME::TraceMode::Gpu;
		}

		GL_FRAME::GpuSample makeVfxGpuSample(
			const std::string& runId,
			std::uint64_t frameId,
			std::uint64_t durationNs,
			GL_FRAME::GpuStatus status,
			const char* reason,
			std::uint64_t readAtFrame
		)
		{
			GL_FRAME::GpuSample sample;
			sample.runId = runId;
			sample.frameId = frameId;
			sample.viewId = GL_FRAME::kMainViewId;
			sample.pass = "VFX";
			sample.durationNs = durationNs;
			sample.status = status;
			sample.reason = reason != nullptr ? reason : "";
			sample.readAtFrame = readAtFrame;
			return sample;
		}

		bool readTextFile(const char* path, std::string& out)
		{
			std::ifstream file(path, std::ios::in | std::ios::binary);
			if (!file.is_open())
			{
				return false;
			}
			std::ostringstream stream;
			stream << file.rdbuf();
			out = stream.str();
			return !out.empty();
		}

		GLuint compileShader(GLenum type, const std::string& source, std::string& errorOut)
		{
			GLuint shader = glCreateShader(type);
			if (shader == 0)
			{
				errorOut = "glCreateShader failed";
				return 0;
			}
			const char* text = source.c_str();
			glShaderSource(shader, 1, &text, nullptr);
			glCompileShader(shader);
			GLint status = GL_FALSE;
			glGetShaderiv(shader, GL_COMPILE_STATUS, &status);
			if (status != GL_TRUE)
			{
				GLint length = 0;
				glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &length);
				std::string log(static_cast<std::size_t>(std::max(1, length)), '\0');
				glGetShaderInfoLog(shader, length, nullptr, log.data());
				errorOut = log;
				glDeleteShader(shader);
				return 0;
			}
			return shader;
		}

		// Compiles and links one VFX program; returns 0 and a readable message on
		// any failure (missing file, compile error, link error).
		GLuint linkProgramFromFiles(const char* vertexPath, const char* fragmentPath, std::string& errorOut)
		{
			std::string vertexSource;
			std::string fragmentSource;
			if (!readTextFile(vertexPath, vertexSource))
			{
				errorOut = std::string("cannot read ") + vertexPath;
				return 0;
			}
			if (!readTextFile(fragmentPath, fragmentSource))
			{
				errorOut = std::string("cannot read ") + fragmentPath;
				return 0;
			}
			std::string compileError;
			GLuint vertexShader = compileShader(GL_VERTEX_SHADER, vertexSource, compileError);
			if (vertexShader == 0)
			{
				errorOut = std::string(vertexPath) + ": " + compileError;
				return 0;
			}
			GLuint fragmentShader = compileShader(GL_FRAGMENT_SHADER, fragmentSource, compileError);
			if (fragmentShader == 0)
			{
				glDeleteShader(vertexShader);
				errorOut = std::string(fragmentPath) + ": " + compileError;
				return 0;
			}
			GLuint program = glCreateProgram();
			glAttachShader(program, vertexShader);
			glAttachShader(program, fragmentShader);
			glLinkProgram(program);
			glDeleteShader(vertexShader);
			glDeleteShader(fragmentShader);
			GLint status = GL_FALSE;
			glGetProgramiv(program, GL_LINK_STATUS, &status);
			if (status != GL_TRUE)
			{
				GLint length = 0;
				glGetProgramiv(program, GL_INFO_LOG_LENGTH, &length);
				std::string log(static_cast<std::size_t>(std::max(1, length)), '\0');
				glGetProgramInfoLog(program, length, nullptr, log.data());
				errorOut = log;
				glDeleteProgram(program);
				return 0;
			}
			return program;
		}

		// Complete GL state the VFX pass may change. Every field is captured
		// before the pass and restored afterwards; the engine RenderState cache
		// is invalidated on restore so ordinary passes re-apply their own state.
		struct GlStateSnapshot
		{
			GLint framebuffer{ 0 };
			GLint viewport[4]{ 0, 0, 0, 0 };
			GLboolean colorMask[4]{ GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE };
			GLboolean blendEnabled{ GL_FALSE };
			GLint blendSrcRgb{ GL_ONE };
			GLint blendDstRgb{ GL_ZERO };
			GLint blendSrcAlpha{ GL_ONE };
			GLint blendDstAlpha{ GL_ZERO };
			GLint blendEquationRgb{ GL_FUNC_ADD };
			GLint blendEquationAlpha{ GL_FUNC_ADD };
			GLboolean depthTestEnabled{ GL_TRUE };
			GLint depthFunc{ GL_LESS };
			GLboolean depthMask{ GL_TRUE };
			GLboolean cullFaceEnabled{ GL_FALSE };
			GLint cullFaceMode{ GL_BACK };
			GLint frontFace{ GL_CCW };
			GLint program{ 0 };
			GLint vertexArray{ 0 };
			GLint arrayBuffer{ 0 };
			GLint elementArrayBuffer{ 0 };
			GLint activeTexture{ GL_TEXTURE0 };
		};

		void saveGlState(GlStateSnapshot& state)
		{
			glGetIntegerv(GL_FRAMEBUFFER_BINDING, &state.framebuffer);
			glGetIntegerv(GL_VIEWPORT, state.viewport);
			glGetBooleanv(GL_COLOR_WRITEMASK, state.colorMask);
			state.blendEnabled = glIsEnabled(GL_BLEND) ? GL_TRUE : GL_FALSE;
			glGetIntegerv(GL_BLEND_SRC_RGB, &state.blendSrcRgb);
			glGetIntegerv(GL_BLEND_DST_RGB, &state.blendDstRgb);
			glGetIntegerv(GL_BLEND_SRC_ALPHA, &state.blendSrcAlpha);
			glGetIntegerv(GL_BLEND_DST_ALPHA, &state.blendDstAlpha);
			glGetIntegerv(GL_BLEND_EQUATION_RGB, &state.blendEquationRgb);
			glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &state.blendEquationAlpha);
			state.depthTestEnabled = glIsEnabled(GL_DEPTH_TEST) ? GL_TRUE : GL_FALSE;
			glGetIntegerv(GL_DEPTH_FUNC, &state.depthFunc);
			glGetBooleanv(GL_DEPTH_WRITEMASK, &state.depthMask);
			state.cullFaceEnabled = glIsEnabled(GL_CULL_FACE) ? GL_TRUE : GL_FALSE;
			glGetIntegerv(GL_CULL_FACE_MODE, &state.cullFaceMode);
			glGetIntegerv(GL_FRONT_FACE, &state.frontFace);
			glGetIntegerv(GL_CURRENT_PROGRAM, &state.program);
			glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &state.vertexArray);
			glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &state.arrayBuffer);
			glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &state.elementArrayBuffer);
			glGetIntegerv(GL_ACTIVE_TEXTURE, &state.activeTexture);
		}

		void restoreGlState(const GlStateSnapshot& state)
		{
			glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(state.framebuffer));
			glViewport(state.viewport[0], state.viewport[1], state.viewport[2], state.viewport[3]);
			glColorMask(state.colorMask[0], state.colorMask[1], state.colorMask[2], state.colorMask[3]);
			if (state.blendEnabled == GL_TRUE)
			{
				glEnable(GL_BLEND);
			}
			else
			{
				glDisable(GL_BLEND);
			}
			glBlendFuncSeparate(static_cast<GLenum>(state.blendSrcRgb), static_cast<GLenum>(state.blendDstRgb), static_cast<GLenum>(state.blendSrcAlpha), static_cast<GLenum>(state.blendDstAlpha));
			glBlendEquationSeparate(static_cast<GLenum>(state.blendEquationRgb), static_cast<GLenum>(state.blendEquationAlpha));
			if (state.depthTestEnabled == GL_TRUE)
			{
				glEnable(GL_DEPTH_TEST);
			}
			else
			{
				glDisable(GL_DEPTH_TEST);
			}
			glDepthFunc(static_cast<GLenum>(state.depthFunc));
			glDepthMask(state.depthMask);
			if (state.cullFaceEnabled == GL_TRUE)
			{
				glEnable(GL_CULL_FACE);
			}
			else
			{
				glDisable(GL_CULL_FACE);
			}
			glCullFace(static_cast<GLenum>(state.cullFaceMode));
			glFrontFace(static_cast<GLenum>(state.frontFace));
			glUseProgram(static_cast<GLuint>(state.program));
			glBindVertexArray(static_cast<GLuint>(state.vertexArray));
			glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(state.arrayBuffer));
			glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLuint>(state.elementArrayBuffer));
			glActiveTexture(static_cast<GLenum>(state.activeTexture));
			GLframework::RenderState::invalidateCache();
		}

		// World-space camera axes from the view matrix rows (the matrix is
		// orthonormal; normalise defensively for non-unit inputs).
		void cameraAxesFromView(const glm::mat4& view, glm::vec3& right, glm::vec3& up)
		{
			right = glm::vec3(view[0][0], view[1][0], view[2][0]);
			up = glm::vec3(view[0][1], view[1][1], view[2][1]);
			const float rightLength = std::sqrt(right.x * right.x + right.y * right.y + right.z * right.z);
			const float upLength = std::sqrt(up.x * up.x + up.y * up.y + up.z * up.z);
			if (std::isfinite(rightLength) && rightLength > 1e-6f)
			{
				right = right / rightLength;
			}
			else
			{
				right = glm::vec3(1.0f, 0.0f, 0.0f);
			}
			if (std::isfinite(upLength) && upLength > 1e-6f)
			{
				up = up / upLength;
			}
			else
			{
				up = glm::vec3(0.0f, 1.0f, 0.0f);
			}
		}
	}

	const char* vfxDrawModeName(VfxDrawMode mode)
	{
		switch (mode)
		{
		case VfxDrawMode::Normal:
			return "Normal";
		case VfxDrawMode::DebugOverride:
			return "DebugOverride";
		case VfxDrawMode::Disabled:
			return "Disabled";
		default:
			return "Unknown";
		}
	}

	struct VfxRenderer::Impl
	{
		enum class BackendState
		{
			NotTried,
			Ready,
			Failed,
		};

		struct TimerSlot
		{
			GLuint query{ 0 };
			bool pending{ false };
			std::uint64_t frameId{ 0 };
		};

		BackendState backendState{ BackendState::NotTried };
		std::string backendError;

		GLuint ribbonProgram{ 0 };
		GLuint spriteProgram{ 0 };
		GLint ribbonView{ -1 };
		GLint ribbonProjection{ -1 };
		GLint spriteView{ -1 };
		GLint spriteProjection{ -1 };
		GLint spriteCameraRight{ -1 };
		GLint spriteCameraUp{ -1 };

		GLuint ribbonVao{ 0 };
		GLuint ribbonVbo{ 0 };
		GLuint ribbonEbo{ 0 };
		GLsizeiptr ribbonVboCapacity{ 0 };
		GLsizeiptr ribbonEboCapacity{ 0 };

		GLuint spriteVao{ 0 };
		GLuint spriteQuadVbo{ 0 };
		GLuint spriteInstanceVbo{ 0 };
		GLsizeiptr spriteInstanceCapacity{ 0 };

		bool gpuTimingEnabled{ true };
		TimerSlot timers[kTimerSlotCount]{};
		bool hasGpuTime{ false };
		double lastGpuTimeMs{ 0.0 };
		std::uint64_t lastGpuSourceFrameId{ 0 };

		bool ensureBackend();
		void pollGpuTimers();
		int findFreeTimerSlot() const;
		bool anyTimerPending() const;
		void destroyGlObjects();
	};

	bool VfxRenderer::Impl::ensureBackend()
	{
		if (backendState == BackendState::Ready)
		{
			return true;
		}
		if (backendState == BackendState::Failed)
		{
			return false;
		}
		backendState = BackendState::Failed;

		std::string error;
		GLuint ribbon = linkProgramFromFiles(kRibbonVertexPath, kRibbonFragmentPath, error);
		if (ribbon == 0)
		{
			backendError = error;
			return false;
		}
		GLuint sprite = linkProgramFromFiles(kSpriteVertexPath, kSpriteFragmentPath, error);
		if (sprite == 0)
		{
			backendError = error;
			glDeleteProgram(ribbon);
			return false;
		}
		ribbonProgram = ribbon;
		spriteProgram = sprite;
		ribbonView = glGetUniformLocation(ribbonProgram, "uView");
		ribbonProjection = glGetUniformLocation(ribbonProgram, "uProjection");
		spriteView = glGetUniformLocation(spriteProgram, "uView");
		spriteProjection = glGetUniformLocation(spriteProgram, "uProjection");
		spriteCameraRight = glGetUniformLocation(spriteProgram, "uCameraRight");
		spriteCameraUp = glGetUniformLocation(spriteProgram, "uCameraUp");

		// Ribbon VAO: world-space vertex buffer + index buffer.
		glGenVertexArrays(1, &ribbonVao);
		glGenBuffers(1, &ribbonVbo);
		glGenBuffers(1, &ribbonEbo);
		glBindVertexArray(ribbonVao);
		glBindBuffer(GL_ARRAY_BUFFER, ribbonVbo);
		glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ribbonEbo);
		{
			const GLsizei stride = static_cast<GLsizei>(sizeof(RibbonVertex));
			glEnableVertexAttribArray(0);
			glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(RibbonVertex, position)));
			glEnableVertexAttribArray(1);
			glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(RibbonVertex, uv)));
			glEnableVertexAttribArray(2);
			glVertexAttribPointer(2, 1, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(RibbonVertex, ageNormalized)));
			glEnableVertexAttribArray(3);
			glVertexAttribPointer(3, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(RibbonVertex, linearColor)));
			glEnableVertexAttribArray(4);
			glVertexAttribPointer(4, 1, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(RibbonVertex, coverage)));
			glEnableVertexAttribArray(5);
			glVertexAttribPointer(5, 2, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(RibbonVertex, endDistance)));
		}

		// Sprite VAO: a static unit quad on attribute 0 and per-instance data
		// on attributes 1..6 (their divisors are 1; the scene mesh VAOs are
		// never touched).
		static constexpr float kQuadCorners[8] = { -1.0f, -1.0f, 1.0f, -1.0f, -1.0f, 1.0f, 1.0f, 1.0f };
		glGenVertexArrays(1, &spriteVao);
		glGenBuffers(1, &spriteQuadVbo);
		glGenBuffers(1, &spriteInstanceVbo);
		glBindVertexArray(spriteVao);
		glBindBuffer(GL_ARRAY_BUFFER, spriteQuadVbo);
		glBufferData(GL_ARRAY_BUFFER, sizeof(kQuadCorners), kQuadCorners, GL_STATIC_DRAW);
		glEnableVertexAttribArray(0);
		glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), nullptr);
		glBindBuffer(GL_ARRAY_BUFFER, spriteInstanceVbo);
		glBufferData(GL_ARRAY_BUFFER, 0, nullptr, GL_DYNAMIC_DRAW);
		{
			const GLsizei stride = static_cast<GLsizei>(sizeof(SpriteInstance));
			glEnableVertexAttribArray(1);
			glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(SpriteInstance, center)));
			glVertexAttribDivisor(1, 1);
			glEnableVertexAttribArray(2);
			glVertexAttribPointer(2, 1, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(SpriteInstance, worldRadius)));
			glVertexAttribDivisor(2, 1);
			glEnableVertexAttribArray(3);
			glVertexAttribPointer(3, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(SpriteInstance, linearColor)));
			glVertexAttribDivisor(3, 1);
			glEnableVertexAttribArray(4);
			glVertexAttribPointer(4, 1, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(SpriteInstance, coverage)));
			glVertexAttribDivisor(4, 1);
			glEnableVertexAttribArray(5);
			glVertexAttribPointer(5, 1, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(SpriteInstance, rotationRadians)));
			glVertexAttribDivisor(5, 1);
			glEnableVertexAttribArray(6);
			glVertexAttribIPointer(6, 1, GL_UNSIGNED_INT, stride, reinterpret_cast<const void*>(offsetof(SpriteInstance, primitive)));
			glVertexAttribDivisor(6, 1);
		}

		// A small rotating query pool; results are read lazily, never stalled on.
		for (TimerSlot& slot : timers)
		{
			if (slot.query == 0)
			{
				glGenQueries(1, &slot.query);
			}
			slot.pending = false;
			slot.frameId = 0;
		}

		backendState = BackendState::Ready;
		return true;
	}

	void VfxRenderer::Impl::pollGpuTimers()
	{
		bool found = false;
		double bestTimeMs = 0.0;
		std::uint64_t bestFrameId = 0;
		for (TimerSlot& slot : timers)
		{
			if (!slot.pending || slot.query == 0)
			{
				continue;
			}
			GLint available = 0;
			glGetQueryObjectiv(slot.query, GL_QUERY_RESULT_AVAILABLE, &available);
			if (available == 0)
			{
				continue;
			}
			GLuint64 elapsed = 0;
			glGetQueryObjectui64v(slot.query, GL_QUERY_RESULT, &elapsed);
			slot.pending = false;
			if (traceGpuActive() && slot.frameId != 0)
			{
				const std::uint64_t readAtFrame = std::max<std::uint64_t>(
					GL_FRAME::FrameTrace::instance().currentFrameId(), slot.frameId);
				GL_FRAME::FrameTrace::instance().attachGpu(makeVfxGpuSample(
					GL_FRAME::FrameTrace::instance().runId(),
					slot.frameId,
					static_cast<std::uint64_t>(elapsed),
					GL_FRAME::GpuStatus::Ready,
					"",
					readAtFrame));
			}
			if (!found || slot.frameId >= bestFrameId)
			{
				found = true;
				bestTimeMs = static_cast<double>(elapsed) / 1000000.0;
				bestFrameId = slot.frameId;
			}
		}
		if (found)
		{
			hasGpuTime = true;
			lastGpuTimeMs = bestTimeMs;
			lastGpuSourceFrameId = bestFrameId;
		}
	}

	int VfxRenderer::Impl::findFreeTimerSlot() const
	{
		for (int index = 0; index < kTimerSlotCount; ++index)
		{
			if (!timers[index].pending)
			{
				return index;
			}
		}
		return -1;
	}

	bool VfxRenderer::Impl::anyTimerPending() const
	{
		for (const TimerSlot& slot : timers)
		{
			if (slot.pending)
			{
				return true;
			}
		}
		return false;
	}

	void VfxRenderer::Impl::destroyGlObjects()
	{
		for (TimerSlot& slot : timers)
		{
			if (slot.pending && traceGpuActive() && slot.frameId != 0)
			{
				const std::uint64_t readAtFrame = std::max<std::uint64_t>(
					GL_FRAME::FrameTrace::instance().currentFrameId(), slot.frameId);
				GL_FRAME::FrameTrace::instance().attachGpu(makeVfxGpuSample(
					GL_FRAME::FrameTrace::instance().runId(),
					slot.frameId,
					0,
					GL_FRAME::GpuStatus::Missing,
					"shutdown",
					readAtFrame));
			}
			if (slot.query != 0)
			{
				glDeleteQueries(1, &slot.query);
			}
			slot = TimerSlot{};
		}
		if (ribbonVbo != 0)
		{
			glDeleteBuffers(1, &ribbonVbo);
		}
		if (ribbonEbo != 0)
		{
			glDeleteBuffers(1, &ribbonEbo);
		}
		if (spriteQuadVbo != 0)
		{
			glDeleteBuffers(1, &spriteQuadVbo);
		}
		if (spriteInstanceVbo != 0)
		{
			glDeleteBuffers(1, &spriteInstanceVbo);
		}
		if (ribbonVao != 0)
		{
			glDeleteVertexArrays(1, &ribbonVao);
		}
		if (spriteVao != 0)
		{
			glDeleteVertexArrays(1, &spriteVao);
		}
		if (ribbonProgram != 0)
		{
			glDeleteProgram(ribbonProgram);
		}
		if (spriteProgram != 0)
		{
			glDeleteProgram(spriteProgram);
		}
		ribbonProgram = 0;
		spriteProgram = 0;
		ribbonView = -1;
		ribbonProjection = -1;
		spriteView = -1;
		spriteProjection = -1;
		spriteCameraRight = -1;
		spriteCameraUp = -1;
		ribbonVao = 0;
		ribbonVbo = 0;
		ribbonEbo = 0;
		ribbonVboCapacity = 0;
		ribbonEboCapacity = 0;
		spriteVao = 0;
		spriteQuadVbo = 0;
		spriteInstanceVbo = 0;
		spriteInstanceCapacity = 0;
		hasGpuTime = false;
		lastGpuTimeMs = 0.0;
		lastGpuSourceFrameId = 0;
	}

	VfxRenderer::VfxRenderer()
		: mImpl(std::make_unique<Impl>())
	{
	}

	VfxRenderer::~VfxRenderer() = default;

	void VfxRenderer::release()
	{
		Impl& impl = *mImpl;
		impl.destroyGlObjects();
		impl.backendState = Impl::BackendState::NotTried;
		impl.backendError.clear();
	}

	void VfxRenderer::setGpuTimingEnabled(bool enabled)
	{
		mImpl->gpuTimingEnabled = enabled;
	}

	bool VfxRenderer::backendReady() const
	{
		return mImpl->backendState == Impl::BackendState::Ready;
	}

	const std::string& VfxRenderer::backendError() const
	{
		return mImpl->backendError;
	}

	Result<DrawStats> VfxRenderer::draw(const ViewPacket& packet, const DrawTarget& target)
	{
		Impl& impl = *mImpl;
		DrawStats stats{};
		stats.sceneGeneration = packet.sceneGeneration;
		stats.frameId = packet.frameId;
		stats.viewId = packet.viewId;
		stats.sourceTick = packet.sourceTick;
		stats.activeEffects = packet.stats.activeEffects;
		stats.visibleEffects = packet.stats.visibleEffects;
		stats.historyPoints = packet.stats.historyPoints;
		stats.liveParticles = packet.stats.liveParticles;
		stats.dropped = packet.stats.dropped;

		const bool hasRibbon = !packet.ribbonVertices.empty() && !packet.ribbonIndices.empty();
		const bool hasSprites = !packet.sprites.empty();
		const bool hasContent = hasRibbon || hasSprites;
		if (hasContent)
		{
			stats.ribbonVertices = packet.stats.ribbonVertices;
			stats.ribbonTriangles = packet.stats.ribbonTriangles;
			stats.spriteInstances = packet.stats.spriteInstances;
		}

		// Benign skip states: no GL calls at all.
		if (target.mode == VfxDrawMode::Disabled)
		{
			stats.skipReason = "Disabled";
			return Result<DrawStats>::success(stats);
		}
		if (packet.viewportWidth <= 0 || packet.viewportHeight <= 0)
		{
			stats.skipReason = "EmptyViewport";
			return Result<DrawStats>::success(stats);
		}
		if (packet.sceneGeneration != target.sceneGeneration || packet.frameId != target.frameId || packet.viewId != target.viewId || packet.viewportWidth != target.width || packet.viewportHeight != target.height)
		{
			stats.skipReason = "StalePacket";
			stats.errorCode = ErrorCode::StalePacket;
			return Result<DrawStats>::failure(makeError(ErrorCode::StalePacket, "vfxRenderer", "packet", "packet identity does not match the draw target (scene generation / frame / view / viewport)"));
		}
		if (target.mode == VfxDrawMode::DebugOverride)
		{
			stats.skipReason = "DebugOverride";
			return Result<DrawStats>::success(stats);
		}
		if (!target.depthValid)
		{
			// Additive light must never be drawn without a proven same-view scene
			// depth buffer; this is a rejected draw, not a silent passthrough.
			stats.skipReason = "NoSceneDepth";
			stats.errorCode = ErrorCode::NoSceneDepth;
			return Result<DrawStats>::failure(makeError(ErrorCode::NoSceneDepth, "vfxRenderer", "target", "no proven same-view scene depth is available; additive VFX skipped"));
		}
		if (!hasContent)
		{
			stats.skipReason = "NoContent";
			return Result<DrawStats>::success(stats);
		}
		if (!impl.ensureBackend())
		{
			stats.skipReason = "BackendUnavailable";
			return Result<DrawStats>::success(stats);
		}

		GlStateSnapshot saved{};
		saveGlState(saved);

		if (impl.gpuTimingEnabled) impl.pollGpuTimers();
		const int timerSlot = impl.gpuTimingEnabled ? impl.findFreeTimerSlot() : -1;
		bool timerStarted = false;
		if (timerSlot >= 0 && impl.timers[timerSlot].query != 0)
		{
			if (traceGpuActive() && packet.frameId != 0)
			{
				GL_FRAME::FrameTrace::instance().expectGpu(makeVfxGpuSample(
					GL_FRAME::FrameTrace::instance().runId(),
					packet.frameId,
					0,
					GL_FRAME::GpuStatus::Pending,
					"",
					0));
			}
			glBeginQuery(GL_TIME_ELAPSED, impl.timers[timerSlot].query);
			impl.timers[timerSlot].pending = true;
			impl.timers[timerSlot].frameId = packet.frameId;
			timerStarted = true;
		}
		else if (impl.gpuTimingEnabled && traceGpuActive() && packet.frameId != 0)
		{
			const std::uint64_t readAtFrame = std::max<std::uint64_t>(
				GL_FRAME::FrameTrace::instance().currentFrameId(), packet.frameId);
			const char* reason = timerSlot < 0 ? "timer-pool-full" : "query-unavailable";
			GL_FRAME::FrameTrace::instance().expectGpu(makeVfxGpuSample(
				GL_FRAME::FrameTrace::instance().runId(),
				packet.frameId,
				0,
				GL_FRAME::GpuStatus::Pending,
				"",
				0));
			GL_FRAME::FrameTrace::instance().attachGpu(makeVfxGpuSample(
				GL_FRAME::FrameTrace::instance().runId(),
				packet.frameId,
				0,
				GL_FRAME::GpuStatus::Missing,
				reason,
				readAtFrame));
		}

		std::uint64_t uploadedBytes = 0;
		bool uploaded = false;
		const auto uploadStart = std::chrono::steady_clock::now();
		if (hasRibbon)
		{
			glBindVertexArray(impl.ribbonVao);
			glBindBuffer(GL_ARRAY_BUFFER, impl.ribbonVbo);
			const GLsizeiptr vboBytes = static_cast<GLsizeiptr>(packet.ribbonVertices.size() * sizeof(RibbonVertex));
			if (vboBytes > impl.ribbonVboCapacity)
			{
				glBufferData(GL_ARRAY_BUFFER, vboBytes, packet.ribbonVertices.data(), GL_DYNAMIC_DRAW);
				impl.ribbonVboCapacity = vboBytes;
			}
			else
			{
				glBufferSubData(GL_ARRAY_BUFFER, 0, vboBytes, packet.ribbonVertices.data());
			}
			uploadedBytes += static_cast<std::uint64_t>(vboBytes);
			glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, impl.ribbonEbo);
			const GLsizeiptr eboBytes = static_cast<GLsizeiptr>(packet.ribbonIndices.size() * sizeof(std::uint32_t));
			if (eboBytes > impl.ribbonEboCapacity)
			{
				glBufferData(GL_ELEMENT_ARRAY_BUFFER, eboBytes, packet.ribbonIndices.data(), GL_DYNAMIC_DRAW);
				impl.ribbonEboCapacity = eboBytes;
			}
			else
			{
				glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, 0, eboBytes, packet.ribbonIndices.data());
			}
			uploadedBytes += static_cast<std::uint64_t>(eboBytes);
			uploaded = true;
		}
		if (hasSprites)
		{
			glBindVertexArray(impl.spriteVao);
			glBindBuffer(GL_ARRAY_BUFFER, impl.spriteInstanceVbo);
			const GLsizeiptr instanceBytes = static_cast<GLsizeiptr>(packet.sprites.size() * sizeof(SpriteInstance));
			if (instanceBytes > impl.spriteInstanceCapacity)
			{
				glBufferData(GL_ARRAY_BUFFER, instanceBytes, packet.sprites.data(), GL_DYNAMIC_DRAW);
				impl.spriteInstanceCapacity = instanceBytes;
			}
			else
			{
				glBufferSubData(GL_ARRAY_BUFFER, 0, instanceBytes, packet.sprites.data());
			}
			uploadedBytes += static_cast<std::uint64_t>(instanceBytes);
			uploaded = true;
		}
		const auto uploadEnd = std::chrono::steady_clock::now();

		// Additive scene-colour pass: linear HDR ONE+ONE, depth test against the
		// scene depth (LEQUAL, same convention as materials), depth writes off,
		// no culling so both faces of a ribbon are lit, destination alpha kept.
		glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(target.hdrFbo));
		glViewport(0, 0, target.width, target.height);
		glEnable(GL_BLEND);
		glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
		glBlendFuncSeparate(GL_ONE, GL_ONE, GL_ZERO, GL_ONE);
		glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
		glEnable(GL_DEPTH_TEST);
		glDepthFunc(GL_LEQUAL);
		glDepthMask(GL_FALSE);
		glDisable(GL_CULL_FACE);

		const auto drawStart = std::chrono::steady_clock::now();
		if (hasRibbon)
		{
			glUseProgram(impl.ribbonProgram);
			glUniformMatrix4fv(impl.ribbonView, 1, GL_FALSE, &packet.view[0][0]);
			glUniformMatrix4fv(impl.ribbonProjection, 1, GL_FALSE, &packet.projection[0][0]);
			glBindVertexArray(impl.ribbonVao);
			for (const DrawRange& range : packet.ribbonRanges)
			{
				if (range.indexCount == 0)
				{
					continue;
				}
				if (static_cast<std::uint64_t>(range.firstIndex) + static_cast<std::uint64_t>(range.indexCount) > packet.ribbonIndices.size())
				{
					continue;
				}
				glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(range.indexCount), GL_UNSIGNED_INT, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(range.firstIndex) * sizeof(std::uint32_t)));
				++stats.ribbonDrawCalls;
			}
		}
		if (hasSprites)
		{
			glm::vec3 cameraRight{ 1.0f, 0.0f, 0.0f };
			glm::vec3 cameraUp{ 0.0f, 1.0f, 0.0f };
			cameraAxesFromView(packet.view, cameraRight, cameraUp);
			glUseProgram(impl.spriteProgram);
			glUniformMatrix4fv(impl.spriteView, 1, GL_FALSE, &packet.view[0][0]);
			glUniformMatrix4fv(impl.spriteProjection, 1, GL_FALSE, &packet.projection[0][0]);
			glUniform3f(impl.spriteCameraRight, cameraRight.x, cameraRight.y, cameraRight.z);
			glUniform3f(impl.spriteCameraUp, cameraUp.x, cameraUp.y, cameraUp.z);
			glBindVertexArray(impl.spriteVao);
			glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, static_cast<GLsizei>(packet.sprites.size()));
			++stats.spriteDrawCalls;
		}
		const auto drawEnd = std::chrono::steady_clock::now();

		if (timerStarted)
		{
			glEndQuery(GL_TIME_ELAPSED);
		}
		restoreGlState(saved);

		stats.uploaded = uploaded;
		stats.uploadedBytes = uploadedBytes;
		stats.cpuUploadMs = std::chrono::duration<double, std::milli>(uploadEnd - uploadStart).count();
		stats.cpuDrawMs = std::chrono::duration<double, std::milli>(drawEnd - drawStart).count();
		stats.executed = stats.drawCalls() > 0;
		if (!stats.executed)
		{
			stats.skipReason = "NoDrawableRanges";
		}
		stats.gpuTimingAvailable = impl.gpuTimingEnabled && impl.hasGpuTime;
		stats.gpuTimingPending = impl.gpuTimingEnabled && impl.anyTimerPending();
		stats.gpuTimeMs = stats.gpuTimingAvailable ? impl.lastGpuTimeMs : 0.0;
		stats.gpuSourceFrameId = stats.gpuTimingAvailable ? impl.lastGpuSourceFrameId : 0;
		return Result<DrawStats>::success(stats);
	}
}
