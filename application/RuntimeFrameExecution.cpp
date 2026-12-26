#include "RuntimeFrameExecution.h"

#include "RuntimeVerificationCapture.h"

#include "../third_party/glad/glad.h"
#include "renderer/rhi/gl/GlOwnerGate.h"
#include "../third_party/GLFW/glfw3.h"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// M8 (T17 runtime/lifecycle, T21 runtime/resize): GT/RT execution runtime for
// the dedicated runtime verification. See RuntimeFrameExecution.h for the full
// contract; this file is the implementation only and prints no evidence lines.

namespace GL_RUNTIME
{
	namespace
	{
		using Clock = std::chrono::steady_clock;

		std::uint64_t hashThread(std::thread::id id) noexcept
		{
			return static_cast<std::uint64_t>(std::hash<std::thread::id>{}(id));
		}

		const char* glString(GLenum name) noexcept
		{
			const GLubyte* value = glGetString(name);
			return value == nullptr ? "" : reinterpret_cast<const char*>(value);
		}

		GL_FRAME::Ns nowNs() noexcept
		{
			return static_cast<GL_FRAME::Ns>(
				std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count());
		}

		// "WxH" -> width/height. Returns false for a malformed token (the
		// caller treats it as a zero-size request).
		bool parseSize(const std::string& text, int& width, int& height) noexcept
		{
			const std::size_t pos = text.find('x');
			if (pos == std::string::npos || pos == 0 || pos + 1 >= text.size())
			{
				width = 0;
				height = 0;
				return false;
			}
			try
			{
				width = std::stoi(text.substr(0, pos));
				height = std::stoi(text.substr(pos + 1));
			}
			catch (...)
			{
				width = 0;
				height = 0;
				return false;
			}
			return true;
		}
	}

	const char* executionModeName(ExecutionMode mode) noexcept
	{
		return mode == ExecutionMode::Threaded ? "threaded" : "single";
	}

	struct RuntimeFrameExecution::Impl
	{
		ExecutionConfig config{};
		mutable std::mutex mutex{};
		std::condition_variable cv{};
		bool started{ false };
		bool ready{ false };
		bool failed{ false };
		bool finished{ false };
		bool postJoinRecorded{ false };
		std::string lastError{};
		ExecutionDeviceFacts facts{};
		ExecutionSurfaceState surface{};
		std::uint64_t gtThreadHash{ 0 };
		std::unique_ptr<GL_FRAME::FrameExchange> exchange{};

		// Device-owner-thread state (never touched by the GT).
		unsigned int fbo{ 0 };
		unsigned int texture{ 0 };
		bool deviceTouched{ false };
		bool deviceReleased{ false };
		bool surfaceReady{ false };
		int targetWidth{ 0 };
		int targetHeight{ 0 };
		std::uint64_t appliedState{ 0 };
		std::uint64_t serial{ 0 };
		std::uint64_t rejectedAtStart{ 0 };
		int nonZeroResizeRequests{ 0 };

		std::uint64_t nextSerialLocked() noexcept
		{
			return ++serial;
		}

		GL_FRAME::ExchangeConfig exchangeConfig() const
		{
			GL_FRAME::ExchangeConfig cfg;
			cfg.mode = config.mode == ExecutionMode::Threaded ? GL_FRAME::ExchangeMode::Threaded : GL_FRAME::ExchangeMode::Single;
			cfg.sceneEpoch = 1;
			cfg.surfaceEpoch = 0;
			cfg.controlCapacity = config.controlCapacity;
			cfg.firstFrameId = 0;
			cfg.firstPublicationSeq = 0;
			return cfg;
		}

		bool failDevice(std::string& why, const char* token)
		{
			why = token;
			std::lock_guard<std::mutex> lock(mutex);
			facts.lastFailure = token;
			lastError = token;
			failed = true;
			cv.notify_all();
			return false;
		}

		// ---------------------------------------------------------------
		// Device handshake (device-owner thread only).
		// ---------------------------------------------------------------

		// Allocates a fresh FBO + RGBA8 texture of |width|x|height|. On failure
		// no partially created object is left behind and fbo/texture are
		// unchanged.
		bool createTarget(int width, int height)
		{
			GLuint newFbo = 0;
			GLuint newTexture = 0;
			glGenFramebuffers(1, &newFbo);
			if (newFbo == 0)
			{
				return false;
			}
			glBindFramebuffer(GL_FRAMEBUFFER, newFbo);
			glGenTextures(1, &newTexture);
			bool complete = false;
			if (newTexture != 0)
			{
				glBindTexture(GL_TEXTURE_2D, newTexture);
				glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
				glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
				glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
				glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, newTexture, 0);
				complete = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
			}
			const GLenum glError = glGetError();
			glBindFramebuffer(GL_FRAMEBUFFER, 0);
			glBindTexture(GL_TEXTURE_2D, 0);
			if (!complete || glError != GL_NO_ERROR)
			{
				if (newFbo != 0)
				{
					glDeleteFramebuffers(1, &newFbo);
				}
				if (newTexture != 0)
				{
					glDeleteTextures(1, &newTexture);
				}
				return false;
			}
			fbo = newFbo;
			texture = newTexture;
			return true;
		}

		void deleteTarget()
		{
			glBindFramebuffer(GL_FRAMEBUFFER, 0);
			if (fbo != 0)
			{
				glDeleteFramebuffers(1, &fbo);
				fbo = 0;
			}
			if (texture != 0)
			{
				glDeleteTextures(1, &texture);
				texture = 0;
			}
		}

		bool initDevice(std::string& why)
		{
			const std::uint64_t threadHash = hashThread(std::this_thread::get_id());
			const bool isRt = threadHash != gtThreadHash;
			{
				std::lock_guard<std::mutex> lock(mutex);
				facts.gtThreadHash = gtThreadHash;
				facts.deviceThreadHash = threadHash;
				facts.deviceIsRtThread = isRt;
				facts.initBeginSerial = nextSerialLocked();
				facts.gateAllowedAtStart = GL_RHI::glOwnerGateAllowedCalls();
				rejectedAtStart = GL_RHI::glOwnerGateRejectedCalls();
				facts.gateRejectedDuringRun = 0;
				facts.targetAllocations = 0;
				facts.targetAllocationFailures = 0;
				facts.zeroSizeRequests = 0;
				facts.resizesApplied = 0;
				facts.resizeControlsReceived = 0;
				facts.suspendedReceipts = 0;
				facts.resyncRequests = 0;
				facts.framesExecuted = 0;
				facts.swaps = 0;
				facts.capturesWritten = 0;
				facts.captureFailures = 0;
				facts.captureBytes = 0;
			}
			if (config.failDeviceStart)
			{
				return failDevice(why, "device-start-failed");
			}
			deviceTouched = true;
			if (config.window == nullptr)
			{
				return failDevice(why, "device-init-failed:no-window");
			}
			if (glfwGetCurrentContext() != config.window)
			{
				glfwMakeContextCurrent(config.window);
			}
			const bool contextBound = glfwGetCurrentContext() == config.window;
			{
				std::lock_guard<std::mutex> lock(mutex);
				facts.contextBoundAtInit = contextBound;
			}
			if (!contextBound)
			{
				return failDevice(why, "device-init-failed:make-context");
			}
			if (gladLoadGLLoader(reinterpret_cast<GLADloadproc>(glfwGetProcAddress)) == 0)
			{
				return failDevice(why, "device-init-failed:glad-load");
			}
			if (GL_RHI::glOwnerThreadBound())
			{
				if (!GL_RHI::glOnOwnerThread())
				{
					return failDevice(why, "device-init-failed:owner-held-by-another-thread");
				}
			}
			else
			{
				GL_RHI::bindGlOwnerThread();
			}
			const bool ownerOk = GL_RHI::glOwnerThreadBound() && GL_RHI::glOnOwnerThread();
			{
				std::lock_guard<std::mutex> lock(mutex);
				facts.ownerBoundAtInit = ownerOk;
				if (ownerOk)
				{
					facts.initOwnerThreadHash = GL_RHI::glOwnerGateOwnerThreadHash();
				}
			}
			if (!ownerOk)
			{
				return failDevice(why, "device-init-failed:owner-bind-failed");
			}
			{
				std::lock_guard<std::mutex> lock(mutex);
				facts.vendor = glString(GL_VENDOR);
				facts.renderer = glString(GL_RENDERER);
				facts.version = glString(GL_VERSION);
			}
			if (config.failPrepareContent)
			{
				return failDevice(why, "content-prepare-failed");
			}
			const bool allocated = createTarget(config.width, config.height);
			if (!allocated)
			{
				return failDevice(why, "content-prepare-failed:target-allocation");
			}
			targetWidth = config.width;
			targetHeight = config.height;
			appliedState = 0;
			surfaceReady = true;
			{
				std::lock_guard<std::mutex> lock(mutex);
				facts.targetAllocations = 1;
				surface.epoch = 0;
				surface.width = config.width;
				surface.height = config.height;
				surface.suspended = false;
				surface.ready = true;
				surface.appliedSeq = 0;
				surface.targetAllocations = 1;
				surface.allocationFailures = 0;
				surface.error.clear();
				facts.appliedState = 0;
				facts.gateAllowedAtReady = GL_RHI::glOwnerGateAllowedCalls();
				facts.gateRejectedDuringRun = GL_RHI::glOwnerGateRejectedCalls() - rejectedAtStart;
				facts.handshakeReadySerial = nextSerialLocked();
				ready = true;
				cv.notify_all();
			}
			return true;
		}

		// Releases GL resources, unbinds the context and the GL_RHI owner on
		// the device-owner thread. Idempotent.
		void releaseDevice()
		{
			{
				std::lock_guard<std::mutex> lock(mutex);
				if (deviceReleased)
				{
					return;
				}
				deviceReleased = true;
				facts.releaseBeginSerial = nextSerialLocked();
				facts.gateAllowedAtReleaseBegin = GL_RHI::glOwnerGateAllowedCalls();
				facts.contextBoundAtRelease = config.window != nullptr && glfwGetCurrentContext() == config.window;
				facts.ownerBoundAtRelease = GL_RHI::glOwnerThreadBound() && GL_RHI::glOnOwnerThread();
				facts.releaseOwnerThreadHash = GL_RHI::glOwnerGateOwnerThreadHash();
			}
			if (facts.contextBoundAtRelease)
			{
				glBindFramebuffer(GL_FRAMEBUFFER, 0);
				if (fbo != 0)
				{
					glDeleteFramebuffers(1, &fbo);
					fbo = 0;
				}
				if (texture != 0)
				{
					glDeleteTextures(1, &texture);
					texture = 0;
				}
				// Zero-argument entry point: call the gate body directly (the
				// variadic glFinish(...) macro does not expand portably when the
				// argument list is empty under GNU-style preprocessors).
				::GL_RHI::GateInvoke<decltype(glad_glFinish)>::call("glFinish", glad_glFinish);
			}
			{
				std::lock_guard<std::mutex> lock(mutex);
				facts.lastGlCallSerial = nextSerialLocked();
				facts.gateAllowedAtUnbind = GL_RHI::glOwnerGateAllowedCalls();
				surfaceReady = false;
			}
			if (config.window != nullptr && glfwGetCurrentContext() == config.window)
			{
				glfwMakeContextCurrent(nullptr);
			}
			const bool contextDetached = glfwGetCurrentContext() == nullptr;
			if (GL_RHI::glOwnerThreadBound() && GL_RHI::glOnOwnerThread())
			{
				GL_RHI::unbindGlOwnerThread();
			}
			{
				std::lock_guard<std::mutex> lock(mutex);
				facts.contextUnboundAtExit = contextDetached;
				facts.unbindSerial = nextSerialLocked();
				facts.gateAllowedAtReleaseEnd = GL_RHI::glOwnerGateAllowedCalls();
				facts.gateRejectedDuringRun = GL_RHI::glOwnerGateRejectedCalls() - rejectedAtStart;
				facts.releaseEndSerial = nextSerialLocked();
			}
		}

		// ---------------------------------------------------------------
		// Surface protocol (device-owner thread only).
		// ---------------------------------------------------------------

		void applyZeroSizeResize(std::uint64_t epoch, int count)
		{
			deleteTarget();
			targetWidth = 0;
			targetHeight = 0;
			surfaceReady = false;
			std::lock_guard<std::mutex> lock(mutex);
			facts.resizesApplied += count;
			surface.appliedSeq += static_cast<std::uint64_t>(count);
			++facts.zeroSizeRequests;
			facts.lastSurfaceError = "zero-size-surface";
			surface.epoch = epoch;
			surface.width = 0;
			surface.height = 0;
			surface.suspended = true;
			surface.ready = false;
			surface.error = "zero-size-surface";
		}

		void applyResize(int width, int height, std::uint64_t epoch, int count)
		{
			if (width <= 0 || height <= 0)
			{
				applyZeroSizeResize(epoch, count);
				return;
			}
			++nonZeroResizeRequests;
			const bool injected = config.failAllocationAtResizeRequest > 0 && nonZeroResizeRequests == config.failAllocationAtResizeRequest;
			bool allocated = false;
			if (!injected)
			{
				deleteTarget();
				while (glGetError() != GL_NO_ERROR)
				{
				}
				allocated = createTarget(width, height);
			}
			if (injected || !allocated)
			{
				// The old target is left intact (injected path); the surface is
				// suspended until a later resize succeeds.
				surfaceReady = false;
				std::lock_guard<std::mutex> lock(mutex);
				facts.resizesApplied += count;
				surface.appliedSeq += static_cast<std::uint64_t>(count);
				++facts.targetAllocationFailures;
				++surface.allocationFailures;
				surface.suspended = true;
				surface.ready = false;
				surface.error = "target-allocation-failed";
				facts.lastSurfaceError = surface.error;
				return;
			}
			targetWidth = width;
			targetHeight = height;
			surfaceReady = true;
			std::lock_guard<std::mutex> lock(mutex);
			facts.resizesApplied += count;
			surface.appliedSeq += static_cast<std::uint64_t>(count);
			++facts.targetAllocations;
			++surface.targetAllocations;
			surface.epoch = epoch;
			surface.width = width;
			surface.height = height;
			surface.suspended = false;
			surface.ready = true;
			surface.error.clear();
			facts.lastSurfaceError.clear();
		}

		// ---------------------------------------------------------------
		// Frame execution (consumer thread / inline GT in Single mode).
		// ---------------------------------------------------------------

		CaptureWriteResult captureFrame(const std::string& path, int width, int height)
		{
			while (glGetError() != GL_NO_ERROR)
			{
			}
			glReadBuffer(GL_COLOR_ATTACHMENT0);
			glPixelStorei(GL_PACK_ALIGNMENT, 1);
			const std::size_t pixelCount = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
			std::vector<unsigned char> rgba(pixelCount * 4u, 0);
			glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
			const GLenum glError = glGetError();
			bool ok = false;
			CaptureWriteResult written{};
			if (glError != GL_NO_ERROR)
			{
				written.ok = false;
				written.error = "gl-error";
			}
			else
			{
				std::vector<unsigned char> rgb(pixelCount * 3u, 0);
				for (int y = 0; y < height; ++y)
				{
					const unsigned char* src = rgba.data() + static_cast<std::size_t>(height - 1 - y) * static_cast<std::size_t>(width) * 4u;
					unsigned char* dst = rgb.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(width) * 3u;
					for (int x = 0; x < width; ++x)
					{
						dst[x * 3 + 0] = src[x * 4 + 0];
						dst[x * 3 + 1] = src[x * 4 + 1];
						dst[x * 3 + 2] = src[x * 4 + 2];
					}
				}
				written = RuntimeVerificationCapture::writePpm(
					path,
					static_cast<unsigned int>(width),
					static_cast<unsigned int>(height),
					rgb,
					false);
				ok = written.ok;
			}
			std::lock_guard<std::mutex> lock(mutex);
			facts.lastCapturePath = path;
			if (ok)
			{
				++facts.capturesWritten;
				facts.captureBytes += written.bytes;
				facts.lastCaptureError.clear();
			}
			else
			{
				++facts.captureFailures;
				facts.lastCaptureError = written.error.empty() ? "capture-failed" : written.error;
			}
			return written;
		}

		GL_FRAME::ConsumerResult consume(const GL_FRAME::FramePacket& packet, const GL_FRAME::Ticket& ticket, std::stop_token stop)
		{
			(void)stop;
			const bool injectFailure = config.failExecutionAtFrameId != 0 && ticket.frameId == config.failExecutionAtFrameId;
			{
				std::lock_guard<std::mutex> lock(mutex);
				++facts.framesExecuted;
				if (injectFailure)
				{
					facts.lastFailure = "injected-execution-failure";
				}
			}
			if (injectFailure)
			{
				throw std::runtime_error("injected-execution-failure");
			}

			// Drain all pending resize controls; the last one wins.
			GL_FRAME::FrameExchange* ex = exchange.get();
			int pendingWidth = 0;
			int pendingHeight = 0;
			std::uint64_t pendingEpoch = 0;
			int resizeSeen = 0;
			if (ex != nullptr)
			{
				for (;;)
				{
					std::optional<GL_FRAME::ControlMessage> control = ex->pollControl();
					if (!control.has_value())
					{
						break;
					}
					if (control->kind != GL_FRAME::ControlMessage::Kind::Resize)
					{
						continue;
					}
					++resizeSeen;
					parseSize(control->detail, pendingWidth, pendingHeight);
					pendingEpoch = control->id;
				}
			}
			if (resizeSeen > 0)
			{
				{
					std::lock_guard<std::mutex> lock(mutex);
					facts.resizeControlsReceived += resizeSeen;
				}
				applyResize(pendingWidth, pendingHeight, pendingEpoch, resizeSeen);
			}

			// State semantics: full snapshots adopt the version, deltas must be
			// contiguous; a gap is a Failed receipt that leaves the exchange
			// usable (the GT starts a new scene generation).
			const std::uint64_t stateVersion = packet.blocks ? packet.blocks->timeTick : 0;
			const bool full = packet.scene.full;
			if (full)
			{
				appliedState = stateVersion;
			}
			else if (stateVersion == appliedState || stateVersion == appliedState + 1)
			{
				appliedState = stateVersion;
			}
			else
			{
				std::lock_guard<std::mutex> lock(mutex);
				++facts.resyncRequests;
				return GL_FRAME::ConsumerResult{ GL_FRAME::FrameEnd::Failed, false, "needs-resync:state-gap", false, 0 };
			}
			{
				std::lock_guard<std::mutex> lock(mutex);
				facts.appliedState = appliedState;
				if (surfaceReady && surface.epoch != ticket.surfaceEpoch)
				{
					++facts.suspendedReceipts;
					return { GL_FRAME::FrameEnd::SkippedSurface, false, "surface-superseded", false, 0 };
				}
				if (!surfaceReady)
				{
					++facts.suspendedReceipts;
					const std::string error = surface.error;
					const std::string status = error == "target-allocation-failed"
						? "surface-unavailable:target-allocation-failed"
						: "surface-suspended:zero-size";
					return GL_FRAME::ConsumerResult{ GL_FRAME::FrameEnd::SkippedSurface, false, status, false, 0 };
				}
			}

			const int width = targetWidth;
			const int height = targetHeight;
			const float red = static_cast<float>(appliedState & 0xFFu) / 255.0f;
			const float green = static_cast<float>((appliedState >> 8) & 0xFFu) / 255.0f;
			const float blue = static_cast<float>((appliedState >> 16) & 0xFFu) / 255.0f;
			glBindFramebuffer(GL_FRAMEBUFFER, fbo);
			glViewport(0, 0, width, height);
			glClearColor(red, green, blue, 1.0f);
			glClear(GL_COLOR_BUFFER_BIT);
			const std::string capturePath = packet.blocks ? packet.blocks->capturePath : std::string();
			CaptureWriteResult capture{};
			if (!capturePath.empty())
			{
				capture = captureFrame(capturePath, width, height);
			}
			glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
			glBlitFramebuffer(0, 0, width, height, 0, 0, config.width, config.height,
				GL_COLOR_BUFFER_BIT, GL_NEAREST);
			glBindFramebuffer(GL_FRAMEBUFFER, 0);
			// Present only after the optional capture completed inside the frame.
			glfwSwapBuffers(config.window);
			const GL_FRAME::Ns swapAt = nowNs();
			{
				std::lock_guard<std::mutex> lock(mutex);
				++facts.swaps;
			}
			return GL_FRAME::ConsumerResult{ GL_FRAME::FrameEnd::Swapped, true, "swapped", true, swapAt, capture.ok, capture.error };
		}

		// ---------------------------------------------------------------
		// GT-side helpers.
		// ---------------------------------------------------------------

		void recordPostJoinObservations()
		{
			std::lock_guard<std::mutex> lock(mutex);
			if (postJoinRecorded)
			{
				return;
			}
			postJoinRecorded = true;
			facts.contextBoundAfterJoin = glfwGetCurrentContext() == nullptr;
			facts.ownerBoundAfterJoin = GL_RHI::glOwnerThreadBound();
			facts.gateAllowedAfterJoin = GL_RHI::glOwnerGateAllowedCalls();
		}

		ExecutionDeviceFacts snapshotFacts() const
		{
			ExecutionDeviceFacts snapshot{};
			{
				std::lock_guard<std::mutex> lock(mutex);
				snapshot = facts;
				if (!postJoinRecorded)
				{
					snapshot.contextBoundAfterJoin = glfwGetCurrentContext() == nullptr;
					snapshot.ownerBoundAfterJoin = GL_RHI::glOwnerThreadBound();
					snapshot.gateAllowedAfterJoin = GL_RHI::glOwnerGateAllowedCalls();
				}
			}
			const std::uint64_t readyMark = snapshot.handshakeReadySerial != 0
				? snapshot.gateAllowedAtReady
				: snapshot.gateAllowedAtReleaseBegin;
			snapshot.glCallsInInit = readyMark > snapshot.gateAllowedAtStart ? readyMark - snapshot.gateAllowedAtStart : 0;
			snapshot.glCallsInRelease = snapshot.gateAllowedAtUnbind > snapshot.gateAllowedAtReleaseBegin
				? snapshot.gateAllowedAtUnbind - snapshot.gateAllowedAtReleaseBegin
				: 0;
			snapshot.glCallsAfterUnbind = snapshot.gateAllowedAfterJoin > snapshot.gateAllowedAtUnbind
				? snapshot.gateAllowedAfterJoin - snapshot.gateAllowedAtUnbind
				: 0;
			return snapshot;
		}
	};

	RuntimeFrameExecution::RuntimeFrameExecution(const ExecutionConfig& config) noexcept
		: impl_(new Impl())
	{
		impl_->config = config;
		// Placeholder exchange so exchange() is always valid (used before start
		// and after a failed start). It carries no frames.
		GL_FRAME::ExchangeConfig placeholder{};
		placeholder.mode = GL_FRAME::ExchangeMode::Single;
		placeholder.controlCapacity = 1;
		impl_->exchange.reset(new GL_FRAME::FrameExchange(
			placeholder,
			[](const GL_FRAME::FramePacket&, const GL_FRAME::Ticket&, std::stop_token) -> GL_FRAME::ConsumerResult
			{
				return GL_FRAME::ConsumerResult{ GL_FRAME::FrameEnd::Failed, false, "placeholder", false, 0 };
			}));
	}

	RuntimeFrameExecution::~RuntimeFrameExecution()
	{
		std::string error;
		shutdown(error);
	}

	bool RuntimeFrameExecution::start(std::string& error)
	{
		{
			std::lock_guard<std::mutex> lock(impl_->mutex);
			if (impl_->started || impl_->finished)
			{
				error = "execution-already-started";
				impl_->lastError = error;
				return false;
			}
			if (impl_->config.window == nullptr)
			{
				error = "window-not-bound";
				impl_->lastError = error;
				impl_->failed = true;
				return false;
			}
			impl_->gtThreadHash = hashThread(std::this_thread::get_id());
			impl_->facts.gtThreadHash = impl_->gtThreadHash;
			impl_->started = true;
			impl_->lastError.clear();
		}
		if (impl_->config.mode == ExecutionMode::Threaded)
		{
			if (GL_RHI::glOwnerThreadBound())
			{
				if (!GL_RHI::glOnOwnerThread())
				{
					error = "owner-held-by-another-thread";
					std::lock_guard<std::mutex> lock(impl_->mutex);
					impl_->lastError = error;
					impl_->failed = true;
					impl_->started = false;
					return false;
				}
				GL_RHI::unbindGlOwnerThread();
			}
			if (glfwGetCurrentContext() != nullptr)
			{
				glfwMakeContextCurrent(nullptr);
			}
			GL_FRAME::ConsumerLifecycle lifecycle;
			lifecycle.threadStart = [this](std::string& why) -> bool
			{
				return impl_->initDevice(why);
			};
			lifecycle.threadExit = [this]()
			{
				impl_->releaseDevice();
			};
			GL_FRAME::FrameConsumer consumer = [this](const GL_FRAME::FramePacket& packet, const GL_FRAME::Ticket& ticket, std::stop_token stop) -> GL_FRAME::ConsumerResult
			{
				return impl_->consume(packet, ticket, stop);
			};
			std::unique_ptr<GL_FRAME::FrameExchange> created(new GL_FRAME::FrameExchange(impl_->exchangeConfig(), consumer, lifecycle));
			{
				std::lock_guard<std::mutex> lock(impl_->mutex);
				impl_->exchange = std::move(created);
			}
			error.clear();
			return true;
		}

		// Single: the device handshake runs inline on the calling (GT) thread.
		std::string why;
		if (!impl_->initDevice(why))
		{
			if (impl_->deviceTouched && !impl_->deviceReleased)
			{
				impl_->releaseDevice();
			}
			{
				std::lock_guard<std::mutex> lock(impl_->mutex);
				impl_->lastError = why;
				impl_->failed = true;
				impl_->ready = false;
				impl_->started = false;
			}
			error = why;
			return false;
		}
		GL_FRAME::FrameConsumer consumer = [this](const GL_FRAME::FramePacket& packet, const GL_FRAME::Ticket& ticket, std::stop_token stop) -> GL_FRAME::ConsumerResult
		{
			return impl_->consume(packet, ticket, stop);
		};
		std::unique_ptr<GL_FRAME::FrameExchange> created(new GL_FRAME::FrameExchange(impl_->exchangeConfig(), consumer));
		{
			std::lock_guard<std::mutex> lock(impl_->mutex);
			impl_->exchange = std::move(created);
		}
		error.clear();
		return true;
	}

	bool RuntimeFrameExecution::waitReady(std::string& error)
	{
		std::unique_lock<std::mutex> lock(impl_->mutex);
		const int timeoutMs = impl_->config.handshakeTimeoutMs > 0 ? impl_->config.handshakeTimeoutMs : 5000;
		const auto deadline = Clock::now() + std::chrono::milliseconds(timeoutMs);
		impl_->cv.wait_until(lock, deadline, [this]() { return impl_->ready || impl_->failed || impl_->finished; });
		if (impl_->ready)
		{
			error.clear();
			return true;
		}
		if (impl_->failed)
		{
			error = impl_->lastError.empty() ? "device-start-failed" : impl_->lastError;
			return false;
		}
		if (impl_->finished)
		{
			error = "execution-finished";
			return false;
		}
		error = "handshake-timeout";
		return false;
	}

	bool RuntimeFrameExecution::started() const noexcept
	{
		std::lock_guard<std::mutex> lock(impl_->mutex);
		return impl_->started;
	}

	bool RuntimeFrameExecution::ready() const noexcept
	{
		std::lock_guard<std::mutex> lock(impl_->mutex);
		return impl_->ready;
	}

	bool RuntimeFrameExecution::failed() const noexcept
	{
		{
			std::lock_guard<std::mutex> lock(impl_->mutex);
			if (impl_->failed)
			{
				return true;
			}
		}
		return impl_->exchange != nullptr && impl_->exchange->failed();
	}

	bool RuntimeFrameExecution::finished() const noexcept
	{
		std::lock_guard<std::mutex> lock(impl_->mutex);
		return impl_->finished;
	}

	std::string RuntimeFrameExecution::lastError() const
	{
		std::lock_guard<std::mutex> lock(impl_->mutex);
		return impl_->lastError;
	}

	ExecutionMode RuntimeFrameExecution::mode() const noexcept
	{
		return impl_->config.mode;
	}

	GL_FRAME::FrameExchange& RuntimeFrameExecution::exchange() noexcept
	{
		return *impl_->exchange;
	}

	const GL_FRAME::FrameExchange& RuntimeFrameExecution::exchange() const noexcept
	{
		return *impl_->exchange;
	}

	ExecutionSurfaceState RuntimeFrameExecution::surface() const
	{
		std::lock_guard<std::mutex> lock(impl_->mutex);
		return impl_->surface;
	}

	ExecutionDeviceFacts RuntimeFrameExecution::facts() const
	{
		return impl_->snapshotFacts();
	}

	std::uint64_t RuntimeFrameExecution::gtThreadHash() const noexcept
	{
		return impl_->gtThreadHash;
	}

	bool RuntimeFrameExecution::requestResize(int width, int height, std::uint64_t surfaceEpoch)
	{
		GL_FRAME::FrameExchange* ex = nullptr;
		{
			std::lock_guard<std::mutex> lock(impl_->mutex);
			if (!impl_->started || impl_->finished)
			{
				impl_->lastError = "not-started";
				return false;
			}
			ex = impl_->exchange.get();
		}
		if (ex == nullptr || ex->closing())
		{
			std::lock_guard<std::mutex> lock(impl_->mutex);
			impl_->lastError = "exchange-closing";
			return false;
		}
		GL_FRAME::ControlMessage message;
		message.kind = GL_FRAME::ControlMessage::Kind::Resize;
		message.id = surfaceEpoch;
		message.detail = std::to_string(width) + "x" + std::to_string(height);
		const GL_FRAME::QueueResult posted = ex->postControl(message);
		if (!posted.ok)
		{
			std::lock_guard<std::mutex> lock(impl_->mutex);
			impl_->lastError = std::string("control-post-failed:") + GL_FRAME::queueCodeName(posted.code);
			return false;
		}
		return true;
	}

	GL_FRAME::FramePacket RuntimeFrameExecution::makePacket(
		const GL_FRAME::Lease& lease,
		std::uint64_t stateVersion,
		bool full,
		const std::string& capturePath)
	{
		GL_FRAME::FramePacket packet;
		packet.header.ticket = lease.ticket();
		packet.scene.full = full;
		packet.scene.changes.clear();
		std::shared_ptr<GL_FRAME::FrameBlocks> blocks = std::make_shared<GL_FRAME::FrameBlocks>();
		blocks->timeTick = stateVersion;
		blocks->capturePath = capturePath;
		packet.blocks = blocks;
		return packet;
	}

	bool RuntimeFrameExecution::shutdown(std::string& error)
	{
		{
			std::lock_guard<std::mutex> lock(impl_->mutex);
			if (impl_->finished)
			{
				error.clear();
				return true;
			}
		}
		if (impl_->config.mode == ExecutionMode::Threaded)
		{
			if (impl_->exchange != nullptr)
			{
				impl_->exchange->requestStop(GL_FRAME::StopReason::Shutdown);
				impl_->exchange->join();
			}
		}
		else
		{
			if (impl_->exchange != nullptr)
			{
				impl_->exchange->requestStop(GL_FRAME::StopReason::Shutdown);
			}
			if (impl_->deviceTouched && !impl_->deviceReleased)
			{
				impl_->releaseDevice();
			}
		}
		impl_->recordPostJoinObservations();
		{
			std::lock_guard<std::mutex> lock(impl_->mutex);
			impl_->finished = true;
			impl_->cv.notify_all();
		}
		error.clear();
		return true;
	}

	void RuntimeFrameExecution::finishObservations()
	{
		impl_->recordPostJoinObservations();
	}
}
