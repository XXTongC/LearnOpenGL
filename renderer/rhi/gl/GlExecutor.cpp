// GlExecutor.cpp — M5b real OpenGL device owner for the RHI value model.
//
// One GlExecutor owns a GL_RHI::ResourceRegistry plus the real GL objects that
// mirror it. Every public method is owner-thread only: calls from any other
// thread are rejected without touching GL or the registry and are counted in
// GlExecutorStats. A failed execute() isolates the device until the caller
// rolls the started submission back.
//
// The command replay implemented here covers the M5b subset
// (BeginPass / EndPass / Upload / Capture / UiState / Present). Bind*, Draw,
// Resolve and Composite are accepted by the pure model/validator but rejected
// by this executor with NotSupported until the GL backend lands.

#include "GlExecutor.h"

#include "core.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace GL_RHI
{
	namespace
	{
		// FNV-1a 64-bit, identical to the packet/digest hashing used by the
		// frame tests (offset basis 14695981039346656037, prime 1099511628211).
		inline constexpr std::uint64_t kFnvOffsetBasis = 14695981039346656037ull;
		inline constexpr std::uint64_t kFnvPrime = 1099511628211ull;

		std::uint64_t fnv1a64(const std::uint8_t* data, std::size_t size)
		{
			std::uint64_t hash = kFnvOffsetBasis;
			for (std::size_t i = 0; i < size; ++i)
			{
				hash ^= static_cast<std::uint64_t>(data[i]);
				hash *= kFnvPrime;
			}
			return hash;
		}

		// Instrumentation counters that may be written from a non-owner thread
		// (wrong-thread rejection / destructor counters) are plain fixed-width
		// integers; bump them atomically so a rejected cross-thread call is still
		// observed by the owner.
		void atomicIncrement(std::uint64_t& value)
		{
			std::atomic_ref<std::uint64_t> ref(value);
			ref.fetch_add(1, std::memory_order_relaxed);
		}

		void noteWrongThread(GlExecutorStats* stats, bool rollback)
		{
			if (stats == nullptr) return;
			atomicIncrement(stats->wrongThreadRejections);
			if (rollback) atomicIncrement(stats->wrongThreadRollbacks);
		}

		void noteAfterShutdown(GlExecutorStats* stats)
		{
			if (stats == nullptr) return;
			atomicIncrement(stats->afterShutdownRejections);
		}

		struct PixelTransfer
		{
			GLint internalFormat{ 0 };
			GLenum format{ 0 };
			GLenum type{ 0 };
		};

		bool pixelTransferOf(PixelFormat pixelFormat, PixelTransfer& out)
		{
			switch (pixelFormat)
			{
			case PixelFormat::RGBA8: out = { GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE }; return true;
			case PixelFormat::RGBA8_sRGB: out = { GL_SRGB8_ALPHA8, GL_RGBA, GL_UNSIGNED_BYTE }; return true;
			case PixelFormat::RGBA16F: out = { GL_RGBA16F, GL_RGBA, GL_FLOAT }; return true;
			case PixelFormat::RGBA32F: out = { GL_RGBA32F, GL_RGBA, GL_FLOAT }; return true;
			case PixelFormat::R8: out = { GL_R8, GL_RED, GL_UNSIGNED_BYTE }; return true;
			case PixelFormat::R16F: out = { GL_R16F, GL_RED, GL_FLOAT }; return true;
			case PixelFormat::Depth24: out = { GL_DEPTH_COMPONENT24, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT }; return true;
			case PixelFormat::Depth32F: out = { GL_DEPTH_COMPONENT32F, GL_DEPTH_COMPONENT, GL_FLOAT }; return true;
			default: return false;
			}
		}

		std::string hex32(std::uint32_t value)
		{
			static const char* digits = "0123456789abcdef";
			std::string text = "0x";
			for (int shift = 28; shift >= 0; shift -= 4)
			{
				text.push_back(digits[(value >> shift) & 0xFu]);
			}
			return text;
		}

		bool regionFits(const RectI& region, std::uint32_t textureWidth, std::uint32_t textureHeight)
		{
			if (region.width == 0 || region.height == 0 || region.x < 0 || region.y < 0) return false;
			return static_cast<std::uint64_t>(region.x) + region.width <= textureWidth
				&& static_cast<std::uint64_t>(region.y) + region.height <= textureHeight;
		}
	}

	// -----------------------------------------------------------------------
	// Impl: the registry + GL object table owned by one executor.
	// -----------------------------------------------------------------------
	struct GlExecutor::Impl
	{
		struct GlObject
		{
			Handle handle{};
			ResourceKind kind{ ResourceKind::Buffer };
			GLuint name{ 0 };          // buffer / texture / program / VAO
			GLuint vertexBuffer{ 0 };  // Geometry: vertex buffer
			GLuint indexBuffer{ 0 };   // Geometry: index buffer
			PixelFormat format{ PixelFormat::Unknown };
			std::uint32_t width{ 0 };
			std::uint32_t height{ 0 };
			std::uint64_t sizeBytes{ 0 };
			bool deleted{ false };
		};

		ResourceRegistry registry{};
		GlExecutorStats* stats{ nullptr };
		std::function<void()> presentCallback{};
		std::vector<GlObject> objects{};
		std::vector<Handle> createdOrder{};
		std::vector<Handle> releaseOrder{};

		bool isolated{ false };
		bool hasInjection{ false };
		std::uint32_t injectAfter{ 0 };
		bool hasPendingSubmission{ false };
		Submission pendingSubmission{};

		GLuint passFbo{ 0 };
		bool passOpen{ false };
		Id passViewId{ 0 };
		std::uint64_t lastUiViewId{ 0 };
		bool lastUiVisible{ false };
		std::uint64_t uiStates{ 0 };

		void noteGl()
		{
			if (stats != nullptr) ++stats->glCalls;
		}

		GlObject* findObject(Handle handle)
		{
			for (GlObject& object : objects)
			{
				if (!object.deleted && object.handle == handle) return &object;
			}
			return nullptr;
		}

		// Delete one GL object (if still alive in GL) and record the release.
		void deleteObject(GlObject& object)
		{
			switch (object.kind)
			{
			case ResourceKind::Buffer:
				if (object.name != 0) { noteGl(); glDeleteBuffers(1, &object.name); object.name = 0; }
				break;
			case ResourceKind::Texture:
				if (object.name != 0) { noteGl(); glDeleteTextures(1, &object.name); object.name = 0; }
				break;
			case ResourceKind::Pipeline:
				if (object.name != 0) { noteGl(); glDeleteProgram(object.name); object.name = 0; }
				break;
			case ResourceKind::Geometry:
				if (object.name != 0) { noteGl(); glDeleteVertexArrays(1, &object.name); object.name = 0; }
				if (object.vertexBuffer != 0) { noteGl(); glDeleteBuffers(1, &object.vertexBuffer); object.vertexBuffer = 0; }
				if (object.indexBuffer != 0) { noteGl(); glDeleteBuffers(1, &object.indexBuffer); object.indexBuffer = 0; }
				break;
			case ResourceKind::Material:
			default:
				break;
			}
			releaseOrder.push_back(object.handle);
			object.deleted = true;
			if (stats != nullptr)
			{
				++stats->objectsDeleted;
				if (stats->objectsLive > 0) --stats->objectsLive;
			}
		}

		// Delete GL objects whose registry slots were reclaimed (retire / lease
		// release / signalCompletion). The release order contract is "exact
		// reverse of creation order": deleting an object while a later-created
		// one is still live is recorded as a releaseOrderViolations.
		void sweepReclaimed()
		{
			const RegistryView view = registry.view();
			bool removed = true;
			while (removed)
			{
				removed = false;
				for (std::size_t i = 0; i < objects.size(); ++i)
				{
					GlObject& object = objects[i];
					if (object.deleted) continue;
					if (view.find(object.handle) != nullptr) continue;
					bool laterLive = false;
					for (std::size_t j = i + 1; j < objects.size(); ++j)
					{
						if (!objects[j].deleted) { laterLive = true; break; }
					}
					if (laterLive && stats != nullptr) ++stats->releaseOrderViolations;
					deleteObject(object);
					removed = true;
					break;
				}
			}
		}

		GLuint buildPipelineProgram(std::string& log)
		{
			static const char* kVertexSource =
				"#version 330 core\n"
				"layout(location = 0) in vec3 aPosition;\n"
				"void main()\n"
				"{\n"
				"    gl_Position = vec4(aPosition, 1.0);\n"
				"}\n";
			static const char* kFragmentSource =
				"#version 330 core\n"
				"out vec4 fragColor;\n"
				"void main()\n"
				"{\n"
				"    fragColor = vec4(1.0, 1.0, 1.0, 1.0);\n"
				"}\n";

			auto compile = [this, &log](GLenum type, const char* source) -> GLuint
			{
				noteGl();
				GLuint shader = glCreateShader(type);
				if (shader == 0)
				{
					log = "glCreateShader failed";
					return 0;
				}
				noteGl();
				glShaderSource(shader, 1, &source, nullptr);
				noteGl();
				glCompileShader(shader);
				GLint compiled = GL_FALSE;
				noteGl();
				glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
				if (compiled != GL_TRUE)
				{
					GLint length = 0;
					noteGl();
					glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &length);
					std::string info(static_cast<std::size_t>(length > 1 ? length : 1), '\0');
					if (length > 1)
					{
						noteGl();
						glGetShaderInfoLog(shader, length, nullptr, info.data());
					}
					log = "shader compile failed: " + info;
					noteGl();
					glDeleteShader(shader);
					return 0;
				}
				return shader;
			};

			GLuint vertexShader = compile(GL_VERTEX_SHADER, kVertexSource);
			if (vertexShader == 0) return 0;
			GLuint fragmentShader = compile(GL_FRAGMENT_SHADER, kFragmentSource);
			if (fragmentShader == 0)
			{
				noteGl();
				glDeleteShader(vertexShader);
				return 0;
			}
			noteGl();
			GLuint program = glCreateProgram();
			if (program == 0)
			{
				noteGl();
				glDeleteShader(vertexShader);
				noteGl();
				glDeleteShader(fragmentShader);
				log = "glCreateProgram failed";
				return 0;
			}
			noteGl();
			glAttachShader(program, vertexShader);
			noteGl();
			glAttachShader(program, fragmentShader);
			noteGl();
			glLinkProgram(program);
			GLint linked = GL_FALSE;
			noteGl();
			glGetProgramiv(program, GL_LINK_STATUS, &linked);
			noteGl();
			glDeleteShader(vertexShader);
			noteGl();
			glDeleteShader(fragmentShader);
			if (linked != GL_TRUE)
			{
				GLint length = 0;
				noteGl();
				glGetProgramiv(program, GL_INFO_LOG_LENGTH, &length);
				std::string info(static_cast<std::size_t>(length > 1 ? length : 1), '\0');
				if (length > 1)
				{
					noteGl();
					glGetProgramInfoLog(program, length, nullptr, info.data());
				}
				log = "program link failed: " + info;
				noteGl();
				glDeleteProgram(program);
				return 0;
			}
			return program;
		}

		// Create the GL object(s) for a validated resource description. On
		// failure nothing is left behind in GL and the out object is reset.
		bool createGlObject(const ResourceDesc& desc, const std::byte* initialBytes, std::size_t byteCount, GlObject& out, ErrorCode& errorCode, std::string& error)
		{
			out = GlObject{};
			out.kind = desc.kind;
			out.format = desc.format;
			out.width = desc.width;
			out.height = desc.height;
			out.sizeBytes = resourceByteSize(desc);
			const bool hasInitial = initialBytes != nullptr && byteCount > 0;

			auto cleanup = [this, &out]()
			{
				if (out.name != 0)
				{
					switch (out.kind)
					{
					case ResourceKind::Buffer: noteGl(); glDeleteBuffers(1, &out.name); break;
					case ResourceKind::Texture: noteGl(); glDeleteTextures(1, &out.name); break;
					case ResourceKind::Pipeline: noteGl(); glDeleteProgram(out.name); break;
					case ResourceKind::Geometry: noteGl(); glDeleteVertexArrays(1, &out.name); break;
					default: break;
					}
					out.name = 0;
				}
				if (out.vertexBuffer != 0) { noteGl(); glDeleteBuffers(1, &out.vertexBuffer); out.vertexBuffer = 0; }
				if (out.indexBuffer != 0) { noteGl(); glDeleteBuffers(1, &out.indexBuffer); out.indexBuffer = 0; }
			};

			switch (desc.kind)
			{
			case ResourceKind::Buffer:
			{
				noteGl();
				glGenBuffers(1, &out.name);
				if (out.name == 0) { errorCode = ErrorCode::GLError; error = "glGenBuffers failed"; return false; }
				noteGl();
				glBindBuffer(GL_ARRAY_BUFFER, out.name);
				noteGl();
				glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(desc.sizeBytes), hasInitial ? static_cast<const void*>(initialBytes) : nullptr, GL_DYNAMIC_DRAW);
				noteGl();
				glBindBuffer(GL_ARRAY_BUFFER, 0);
				break;
			}
			case ResourceKind::Texture:
			{
				PixelTransfer transfer{};
				if (!pixelTransferOf(desc.format, transfer)) { errorCode = ErrorCode::NotSupported; error = "unsupported texture format"; return false; }
				noteGl();
				glGenTextures(1, &out.name);
				if (out.name == 0) { errorCode = ErrorCode::GLError; error = "glGenTextures failed"; return false; }
				noteGl();
				glBindTexture(GL_TEXTURE_2D, out.name);
				noteGl();
				glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
				noteGl();
				glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
				noteGl();
				glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
				noteGl();
				glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
				noteGl();
				glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
				noteGl();
				glTexImage2D(GL_TEXTURE_2D, 0, transfer.internalFormat, static_cast<GLsizei>(desc.width), static_cast<GLsizei>(desc.height), 0, transfer.format, transfer.type, hasInitial ? static_cast<const void*>(initialBytes) : nullptr);
				noteGl();
				glBindTexture(GL_TEXTURE_2D, 0);
				break;
			}
			case ResourceKind::Pipeline:
			{
				std::string log;
				out.name = buildPipelineProgram(log);
				if (out.name == 0) { errorCode = ErrorCode::GLError; error = "pipeline program failed: " + log; return false; }
				break;
			}
			case ResourceKind::Geometry:
			{
				noteGl();
				glGenVertexArrays(1, &out.name);
				noteGl();
				glGenBuffers(1, &out.vertexBuffer);
				noteGl();
				glGenBuffers(1, &out.indexBuffer);
				if (out.name == 0 || out.vertexBuffer == 0 || out.indexBuffer == 0)
				{
					cleanup();
					errorCode = ErrorCode::GLError;
					error = "glGen* failed for geometry";
					return false;
				}
				noteGl();
				glBindVertexArray(out.name);
				noteGl();
				glBindBuffer(GL_ARRAY_BUFFER, out.vertexBuffer);
				noteGl();
				glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(desc.sizeBytes), hasInitial ? static_cast<const void*>(initialBytes) : nullptr, GL_DYNAMIC_DRAW);
				noteGl();
				glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, out.indexBuffer);
				noteGl();
				glBufferData(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr>(desc.indexCount * desc.indexElementSize), nullptr, GL_DYNAMIC_DRAW);
				noteGl();
				glBindVertexArray(0);
				noteGl();
				glBindBuffer(GL_ARRAY_BUFFER, 0);
				noteGl();
				glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
				break;
			}
			case ResourceKind::Material:
			default:
				break;
			}

			noteGl();
			const GLenum glError = glGetError();
			if (glError != GL_NO_ERROR)
			{
				cleanup();
				errorCode = ErrorCode::GLError;
				error = "OpenGL error " + hex32(static_cast<std::uint32_t>(glError)) + " while creating a resource";
				return false;
			}
			return true;
		}
	};

	// -----------------------------------------------------------------------
	// Construction / lifetime
	// -----------------------------------------------------------------------

	GlExecutor::GlExecutor()
		: impl_(std::make_unique<Impl>())
		, stats_(std::make_shared<GlExecutorStats>())
	{
		impl_->stats = stats_.get();
	}

	GlExecutor::~GlExecutor()
	{
		if (!impl_) return;
		if (!alive_) return; // shutdown() already released every GL object
		if (std::this_thread::get_id() == ownerThread_)
		{
			// Owner-thread destruction of a still-alive executor behaves like an
			// explicit shutdown().
			(void)shutdown();
			return;
		}
		// Never touch GL or the registry from a foreign thread: only record the
		// violation. Remaining GL objects stay with the owner's context.
		if (stats_ != nullptr) atomicIncrement(stats_->destructorWrongThread);
	}

	Result<std::unique_ptr<GlExecutor>> GlExecutor::create(const GlExecutorConfig& config)
	{
		using R = Result<std::unique_ptr<GlExecutor>>;
		if (config.width == 0 || config.width > 16384 || config.height == 0 || config.height > 16384)
		{
			return R::failure(ErrorCode::InvalidConfig, "GlExecutorConfig width/height must be within [1, 16384]");
		}
		if (glfwGetCurrentContext() == nullptr)
		{
			return R::failure(ErrorCode::NoContext, "GlExecutor::create requires a current OpenGL context on the calling thread");
		}
		std::unique_ptr<GlExecutor> executor(new GlExecutor());
		executor->ownerThread_ = std::this_thread::get_id();
		executor->alive_ = true;
		executor->impl_->stats = executor->stats_.get();
		executor->impl_->presentCallback = config.presentCallback;
		return R::success(std::move(executor));
	}

	// -----------------------------------------------------------------------
	// Instrumentation
	// -----------------------------------------------------------------------

	std::uint64_t GlExecutor::ownerThreadHash() const
	{
		return static_cast<std::uint64_t>(std::hash<std::thread::id>{}(ownerThread_));
	}

	std::vector<Handle> GlExecutor::createdOrder() const
	{
		return impl_ ? impl_->createdOrder : std::vector<Handle>{};
	}

	std::vector<Handle> GlExecutor::releaseOrder() const
	{
		return impl_ ? impl_->releaseOrder : std::vector<Handle>{};
	}

	RegistryStats GlExecutor::registryStats() const
	{
		// Only a wrong-thread call is a rejection; the owner may read the real
		// snapshot even after shutdown() (verification asserts "unchanged").
		if (!onOwnerThread())
		{
			noteWrongThread(stats_.get(), false);
			return RegistryStats{};
		}
		if (!impl_) return RegistryStats{};
		return impl_->registry.stats();
	}

	// -----------------------------------------------------------------------
	// Resources
	// -----------------------------------------------------------------------

	Result<Handle> GlExecutor::create(const ResourceDesc& desc, const std::byte* initialBytes, std::size_t byteCount)
	{
		using R = Result<Handle>;
		if (!onOwnerThread())
		{
			noteWrongThread(stats_.get(), false);
			return R::failure(ErrorCode::WrongThread, "GlExecutor::create called from a non-owner thread");
		}
		if (!alive_)
		{
			noteAfterShutdown(stats_.get());
			return R::failure(ErrorCode::OwnerShutdown, "GlExecutor has been shut down");
		}

		// ---- description validation (nothing touches the registry or GL) ----
		switch (desc.kind)
		{
		case ResourceKind::Buffer:
			if (desc.sizeBytes == 0) return R::failure(ErrorCode::InvalidArgument, "Buffer requires sizeBytes > 0");
			break;
		case ResourceKind::Texture:
		{
			if (desc.width == 0 || desc.height == 0) return R::failure(ErrorCode::InvalidArgument, "Texture requires width/height > 0");
			if (desc.width > 16384 || desc.height > 16384) return R::failure(ErrorCode::InvalidArgument, "Texture dimensions exceed 16384");
			PixelTransfer transfer{};
			if (!pixelTransferOf(desc.format, transfer)) return R::failure(ErrorCode::NotSupported, "Texture format is not supported by the GL executor");
			const std::uint64_t computed = static_cast<std::uint64_t>(desc.width) * static_cast<std::uint64_t>(desc.height) * bytesPerPixel(desc.format);
			if (desc.sizeBytes != 0 && desc.sizeBytes != computed)
			{
				return R::failure(ErrorCode::InvalidArgument, "Texture sizeBytes must be 0 or width*height*bytesPerPixel(format)");
			}
			break;
		}
		case ResourceKind::Pipeline:
		case ResourceKind::Material:
			break;
		case ResourceKind::Geometry:
			if (desc.sizeBytes == 0) return R::failure(ErrorCode::InvalidArgument, "Geometry requires sizeBytes > 0 (vertex buffer)");
			if (desc.indexCount == 0) return R::failure(ErrorCode::InvalidArgument, "Geometry requires indexCount > 0");
			if (desc.indexElementSize != 2 && desc.indexElementSize != 4) return R::failure(ErrorCode::InvalidArgument, "Geometry indexElementSize must be 2 or 4");
			break;
		default:
			return R::failure(ErrorCode::InvalidArgument, "unknown resource kind");
		}
		if (byteCount > 0 && initialBytes == nullptr) return R::failure(ErrorCode::InvalidArgument, "initial bytes pointer is null");
		if (initialBytes != nullptr && byteCount == 0) return R::failure(ErrorCode::InvalidArgument, "initial byte count is zero");
		if (byteCount > 0)
		{
			if (desc.kind != ResourceKind::Buffer && desc.kind != ResourceKind::Texture)
			{
				return R::failure(ErrorCode::InvalidArgument, "initial bytes are only supported for Buffer and Texture resources");
			}
			if (desc.kind == ResourceKind::Texture && desc.format != PixelFormat::RGBA8)
			{
				return R::failure(ErrorCode::NotSupported, "texture initial uploads are RGBA8 only");
			}
			if (static_cast<std::uint64_t>(byteCount) != resourceByteSize(desc))
			{
				return R::failure(ErrorCode::InvalidArgument, "initial byte count must equal resourceByteSize(desc)");
			}
		}

		Result<Handle> registered = impl_->registry.create(desc, byteCount > 0 ? static_cast<std::uint64_t>(byteCount) : 0ull);
		if (!registered.ok) return R::failure(registered.code, registered.detail);

		Impl::GlObject object;
		ErrorCode errorCode = ErrorCode::None;
		std::string error;
		if (!impl_->createGlObject(desc, initialBytes, byteCount, object, errorCode, error))
		{
			// Roll the registry slot back: the fresh resource is freed at once.
			impl_->registry.retire(registered.value, kImmediateCompletion);
			impl_->sweepReclaimed();
			return R::failure(errorCode, error);
		}
		object.handle = registered.value;
		impl_->objects.push_back(object);
		impl_->createdOrder.push_back(registered.value);
		++stats_->objectsCreated;
		++stats_->objectsLive;
		return R::success(registered.value);
	}

	Result<Version> GlExecutor::newVersion(Handle handle)
	{
		using R = Result<Version>;
		if (!onOwnerThread())
		{
			noteWrongThread(stats_.get(), false);
			return R::failure(ErrorCode::WrongThread, "GlExecutor::newVersion called from a non-owner thread");
		}
		if (!alive_)
		{
			noteAfterShutdown(stats_.get());
			return R::failure(ErrorCode::OwnerShutdown, "GlExecutor has been shut down");
		}
		return impl_->registry.newVersion(handle);
	}

	Status GlExecutor::upload(ResourceRef target, const std::byte* bytes, std::size_t byteCount, std::uint64_t targetOffset)
	{
		if (!onOwnerThread())
		{
			noteWrongThread(stats_.get(), false);
			return Status::failure(ErrorCode::WrongThread, "GlExecutor::upload called from a non-owner thread");
		}
		if (!alive_)
		{
			noteAfterShutdown(stats_.get());
			return Status::failure(ErrorCode::OwnerShutdown, "GlExecutor has been shut down");
		}
		if (!target.valid()) return Status::failure(ErrorCode::InvalidArgument, "upload target reference is empty");
		if (bytes == nullptr || byteCount == 0) return Status::failure(ErrorCode::InvalidArgument, "upload bytes are empty");

		const RegistryView view = impl_->registry.view();
		const ResourceInfo* info = view.find(target.handle);
		if (info == nullptr) return Status::failure(ErrorCode::StaleHandle, "upload target handle is stale");
		if (info->retiring) return Status::failure(ErrorCode::ResourceRetiring, "upload target is retiring");
		const VersionInfo* versionInfo = view.findVersion(target.handle, target.version);
		if (versionInfo == nullptr || versionInfo->retired || versionInfo->state == VersionState::Retired)
		{
			return Status::failure(ErrorCode::StaleVersion, "upload target version is stale");
		}
		if (target.version != info->currentVersion) return Status::failure(ErrorCode::StaleVersion, "upload target version is not the current version");
		if (versionInfo->state == VersionState::Uploading) return Status::failure(ErrorCode::VersionUploadInFlight, "upload target version already has an upload in flight");
		const ResourceDesc desc = info->desc;
		Impl::GlObject* object = impl_->findObject(target.handle);
		if (object == nullptr) return Status::failure(ErrorCode::StaleHandle, "upload target has no GL object");

		if (desc.kind == ResourceKind::Buffer)
		{
			if (targetOffset > desc.sizeBytes || static_cast<std::uint64_t>(byteCount) > desc.sizeBytes - targetOffset)
			{
				return Status::failure(ErrorCode::UploadOutOfBounds, "buffer upload exceeds the target size");
			}
			impl_->noteGl();
			glBindBuffer(GL_ARRAY_BUFFER, object->name);
			impl_->noteGl();
			glBufferSubData(GL_ARRAY_BUFFER, static_cast<GLintptr>(targetOffset), static_cast<GLsizeiptr>(byteCount), bytes);
			impl_->noteGl();
			glBindBuffer(GL_ARRAY_BUFFER, 0);
		}
		else if (desc.kind == ResourceKind::Texture)
		{
			if (desc.format != PixelFormat::RGBA8) return Status::failure(ErrorCode::NotSupported, "texture uploads are RGBA8 only");
			const std::uint64_t full = resourceByteSize(desc);
			if (targetOffset != 0 || static_cast<std::uint64_t>(byteCount) != full)
			{
				return Status::failure(ErrorCode::InvalidArgument, "texture upload must cover the full mip 0 image at offset 0");
			}
			impl_->noteGl();
			glBindTexture(GL_TEXTURE_2D, object->name);
			impl_->noteGl();
			glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
			impl_->noteGl();
			glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, static_cast<GLsizei>(desc.width), static_cast<GLsizei>(desc.height), GL_RGBA, GL_UNSIGNED_BYTE, bytes);
			impl_->noteGl();
			glBindTexture(GL_TEXTURE_2D, 0);
		}
		else
		{
			return Status::failure(ErrorCode::NotSupported, "upload target kind does not accept uploads");
		}

		impl_->noteGl();
		const GLenum glError = glGetError();
		if (glError != GL_NO_ERROR)
		{
			return Status::failure(ErrorCode::GLError, "OpenGL error " + hex32(static_cast<std::uint32_t>(glError)) + " during upload");
		}
		const Status marked = impl_->registry.markInitialized(target);
		if (!marked.ok) return marked;
		++stats_->uploads;
		stats_->uploadBytes += byteCount;
		return Status::success();
	}

	Status GlExecutor::retire(Handle handle, Completion lastUse)
	{
		if (!onOwnerThread())
		{
			noteWrongThread(stats_.get(), false);
			return Status::failure(ErrorCode::WrongThread, "GlExecutor::retire called from a non-owner thread");
		}
		if (!alive_)
		{
			noteAfterShutdown(stats_.get());
			return Status::failure(ErrorCode::OwnerShutdown, "GlExecutor has been shut down");
		}
		const Status status = impl_->registry.retire(handle, lastUse);
		if (!status.ok) return status;
		impl_->sweepReclaimed();
		return Status::success();
	}

	// -----------------------------------------------------------------------
	// Device operations
	// -----------------------------------------------------------------------

	Status GlExecutor::clear(ResourceRef target, const ClearDesc& desc)
	{
		if (!onOwnerThread())
		{
			noteWrongThread(stats_.get(), false);
			return Status::failure(ErrorCode::WrongThread, "GlExecutor::clear called from a non-owner thread");
		}
		if (!alive_)
		{
			noteAfterShutdown(stats_.get());
			return Status::failure(ErrorCode::OwnerShutdown, "GlExecutor has been shut down");
		}
		if (!target.valid()) return Status::failure(ErrorCode::InvalidArgument, "clear target reference is empty");
		if (desc.flags == ClearFlags::None) return Status::failure(ErrorCode::InvalidArgument, "clear requires at least one clear flag");

		const RegistryView view = impl_->registry.view();
		const ResourceInfo* info = view.find(target.handle);
		if (info == nullptr) return Status::failure(ErrorCode::StaleHandle, "clear target handle is stale");
		if (info->retiring) return Status::failure(ErrorCode::ResourceRetiring, "clear target is retiring");
		if (info->kind != ResourceKind::Texture) return Status::failure(ErrorCode::WrongResourceKind, "clear target must be a texture");
		const VersionInfo* versionInfo = view.findVersion(target.handle, target.version);
		if (versionInfo == nullptr || versionInfo->retired || versionInfo->state == VersionState::Retired)
		{
			return Status::failure(ErrorCode::StaleVersion, "clear target version is stale");
		}
		if (target.version != info->currentVersion) return Status::failure(ErrorCode::StaleVersion, "clear target version is not the current version");
		if (versionInfo->state == VersionState::Uploading) return Status::failure(ErrorCode::VersionUploadInFlight, "clear target version has an upload in flight");
		if (versionInfo->state != VersionState::Ready) return Status::failure(ErrorCode::VersionNotReady, "clear target version is not ready");

		const PixelFormat format = info->desc.format;
		const bool colorTarget = isColorFormat(format);
		const bool depthTarget = isDepthFormat(format);
		if (hasClear(desc.flags, ClearFlags::Color) && !colorTarget) return Status::failure(ErrorCode::InvalidArgument, "color clear requires a color texture");
		if (hasClear(desc.flags, ClearFlags::Depth) && !depthTarget) return Status::failure(ErrorCode::InvalidArgument, "depth clear requires a depth texture");
		if (hasClear(desc.flags, ClearFlags::Stencil)) return Status::failure(ErrorCode::NotSupported, "stencil clear is not supported");

		Impl::GlObject* object = impl_->findObject(target.handle);
		if (object == nullptr) return Status::failure(ErrorCode::StaleHandle, "clear target has no GL object");

		impl_->noteGl();
		GLuint fbo = 0;
		glGenFramebuffers(1, &fbo);
		if (fbo == 0) return Status::failure(ErrorCode::GLError, "glGenFramebuffers failed");
		impl_->noteGl();
		glBindFramebuffer(GL_FRAMEBUFFER, fbo);
		impl_->noteGl();
		glFramebufferTexture2D(GL_FRAMEBUFFER, colorTarget ? GL_COLOR_ATTACHMENT0 : GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, object->name, 0);
		GLenum drawTarget = GL_NONE;
		if (colorTarget)
		{
			drawTarget = GL_COLOR_ATTACHMENT0;
			impl_->noteGl();
			glDrawBuffers(1, &drawTarget);
			impl_->noteGl();
			glReadBuffer(GL_COLOR_ATTACHMENT0);
		}
		else
		{
			impl_->noteGl();
			glDrawBuffers(1, &drawTarget);
			impl_->noteGl();
			glReadBuffer(GL_NONE);
		}
		impl_->noteGl();
		const GLenum fbStatus = glCheckFramebufferStatus(GL_FRAMEBUFFER);
		if (fbStatus != GL_FRAMEBUFFER_COMPLETE)
		{
			impl_->noteGl();
			glBindFramebuffer(GL_FRAMEBUFFER, 0);
			impl_->noteGl();
			glDeleteFramebuffers(1, &fbo);
			return Status::failure(ErrorCode::GLError, "clear framebuffer is not complete (" + hex32(static_cast<std::uint32_t>(fbStatus)) + ")");
		}
		impl_->noteGl();
		glDisable(GL_SCISSOR_TEST);
		impl_->noteGl();
		glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
		impl_->noteGl();
		glDepthMask(GL_TRUE);
		GLbitfield mask = 0;
		if (hasClear(desc.flags, ClearFlags::Color))
		{
			impl_->noteGl();
			glClearColor(desc.color[0], desc.color[1], desc.color[2], desc.color[3]);
			mask |= GL_COLOR_BUFFER_BIT;
		}
		if (hasClear(desc.flags, ClearFlags::Depth))
		{
			impl_->noteGl();
			glClearDepth(static_cast<GLdouble>(desc.depth));
			mask |= GL_DEPTH_BUFFER_BIT;
		}
		if (mask != 0)
		{
			impl_->noteGl();
			glClear(mask);
		}
		impl_->noteGl();
		glBindFramebuffer(GL_FRAMEBUFFER, 0);
		impl_->noteGl();
		glDeleteFramebuffers(1, &fbo);
		impl_->noteGl();
		const GLenum glError = glGetError();
		if (glError != GL_NO_ERROR)
		{
			return Status::failure(ErrorCode::GLError, "OpenGL error " + hex32(static_cast<std::uint32_t>(glError)) + " during clear");
		}
		const Status marked = impl_->registry.markInitialized(target);
		if (!marked.ok) return marked;
		++stats_->clears;
		return Status::success();
	}

	Result<CaptureResult> GlExecutor::readback(const CaptureRequest& request)
	{
		using R = Result<CaptureResult>;
		if (!onOwnerThread())
		{
			noteWrongThread(stats_.get(), false);
			return R::failure(ErrorCode::WrongThread, "GlExecutor::readback called from a non-owner thread");
		}
		if (!alive_)
		{
			noteAfterShutdown(stats_.get());
			return R::failure(ErrorCode::OwnerShutdown, "GlExecutor has been shut down");
		}
		if (!request.source.valid()) return R::failure(ErrorCode::InvalidArgument, "readback source reference is empty");

		const RegistryView view = impl_->registry.view();
		const ResourceInfo* info = view.find(request.source.handle);
		if (info == nullptr) return R::failure(ErrorCode::StaleHandle, "readback source handle is stale");
		if (info->retiring) return R::failure(ErrorCode::ResourceRetiring, "readback source is retiring");
		if (info->kind != ResourceKind::Texture) return R::failure(ErrorCode::WrongResourceKind, "readback source must be a texture");
		const VersionInfo* versionInfo = view.findVersion(request.source.handle, request.source.version);
		if (versionInfo == nullptr || versionInfo->retired || versionInfo->state == VersionState::Retired)
		{
			return R::failure(ErrorCode::StaleVersion, "readback source version is stale");
		}
		if (request.source.version != info->currentVersion) return R::failure(ErrorCode::StaleVersion, "readback source version is not the current version");
		if (versionInfo->state == VersionState::Uploading) return R::failure(ErrorCode::VersionUploadInFlight, "readback source version has an upload in flight");
		if (versionInfo->state != VersionState::Ready) return R::failure(ErrorCode::VersionNotReady, "readback source version is not ready");
		if (!versionInfo->initialized) return R::failure(ErrorCode::VersionNotReady, "readback source version is not initialized");
		if (info->desc.format != PixelFormat::RGBA8) return R::failure(ErrorCode::NotSupported, "readback supports RGBA8 textures only");

		const std::uint32_t textureWidth = info->desc.width;
		const std::uint32_t textureHeight = info->desc.height;
		RectI region = request.region;
		if (region.width == 0) region = RectI{ 0, 0, textureWidth, textureHeight };
		if (!regionFits(region, textureWidth, textureHeight))
		{
			return R::failure(ErrorCode::InvalidArgument, "readback region is empty, negative or exceeds the source texture");
		}

		Impl::GlObject* object = impl_->findObject(request.source.handle);
		if (object == nullptr) return R::failure(ErrorCode::StaleHandle, "readback source has no GL object");

		// The GL execututor keeps row 0 = x row of the uploaded bytes (no flip),
		// so the readback pixels are byte-identical to the uploaded pattern.
		impl_->noteGl();
		GLuint fbo = 0;
		glGenFramebuffers(1, &fbo);
		if (fbo == 0) return R::failure(ErrorCode::GLError, "glGenFramebuffers failed");
		impl_->noteGl();
		glBindFramebuffer(GL_FRAMEBUFFER, fbo);
		impl_->noteGl();
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, object->name, 0);
		GLenum drawTarget = GL_COLOR_ATTACHMENT0;
		impl_->noteGl();
		glDrawBuffers(1, &drawTarget);
		impl_->noteGl();
		glReadBuffer(GL_COLOR_ATTACHMENT0);
		impl_->noteGl();
		GLenum fbStatus = GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT;
		fbStatus = glCheckFramebufferStatus(GL_FRAMEBUFFER);
		bool readOk = fbStatus == GL_FRAMEBUFFER_COMPLETE;
		std::vector<std::uint8_t> pixels;
		if (readOk)
		{
			pixels.resize(static_cast<std::size_t>(region.width) * static_cast<std::size_t>(region.height) * 4u);
			impl_->noteGl();
			glPixelStorei(GL_PACK_ALIGNMENT, 1);
			impl_->noteGl();
			glReadPixels(region.x, region.y, static_cast<GLsizei>(region.width), static_cast<GLsizei>(region.height), GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
			impl_->noteGl();
			const GLenum glError = glGetError();
			if (glError != GL_NO_ERROR) readOk = false;
		}
		impl_->noteGl();
		glBindFramebuffer(GL_FRAMEBUFFER, 0);
		impl_->noteGl();
		glDeleteFramebuffers(1, &fbo);
		if (!readOk)
		{
			return R::failure(ErrorCode::GLError, "readback framebuffer is not complete or glReadPixels failed (" + hex32(static_cast<std::uint32_t>(fbStatus)) + ")");
		}

		CaptureResult result;
		result.frameId = request.frameId;
		result.region = region;
		result.width = region.width;
		result.height = region.height;
		result.pixels = std::move(pixels);
		result.digest = fnv1a64(result.pixels.data(), result.pixels.size());
		result.valid = true;
		++stats_->captures;
		return R::success(std::move(result));
	}

	Result<DeviceQuery> GlExecutor::query()
	{
		using R = Result<DeviceQuery>;
		if (!onOwnerThread())
		{
			noteWrongThread(stats_.get(), false);
			return R::failure(ErrorCode::WrongThread, "GlExecutor::query called from a non-owner thread");
		}
		if (!alive_)
		{
			noteAfterShutdown(stats_.get());
			return R::failure(ErrorCode::OwnerShutdown, "GlExecutor has been shut down");
		}
		DeviceQuery result;
		impl_->noteGl();
		const GLubyte* vendor = glGetString(GL_VENDOR);
		impl_->noteGl();
		const GLubyte* renderer = glGetString(GL_RENDERER);
		impl_->noteGl();
		const GLubyte* version = glGetString(GL_VERSION);
		impl_->noteGl();
		const GLubyte* glslVersion = glGetString(GL_SHADING_LANGUAGE_VERSION);
		result.vendor = vendor != nullptr ? reinterpret_cast<const char*>(vendor) : "";
		result.renderer = renderer != nullptr ? reinterpret_cast<const char*>(renderer) : "";
		result.version = version != nullptr ? reinterpret_cast<const char*>(version) : "";
		result.glslVersion = glslVersion != nullptr ? reinterpret_cast<const char*>(glslVersion) : "";
		impl_->noteGl();
		glGetIntegerv(GL_MAX_TEXTURE_SIZE, &result.maxTextureSize);
		impl_->noteGl();
		glGetIntegerv(GL_MAX_COLOR_ATTACHMENTS, &result.maxColorAttachments);
		impl_->noteGl();
		glGetIntegerv(GL_MAX_DRAW_BUFFERS, &result.maxDrawBuffers);
		impl_->noteGl();
		glGetIntegerv(GL_MAX_SAMPLES, &result.maxSamples);
		impl_->noteGl();
		glGetIntegerv(GL_MAX_UNIFORM_BLOCK_SIZE, &result.maxUniformBlockSize);
		impl_->noteGl();
		result.glError = static_cast<std::uint32_t>(glGetError());
		result.valid = true;
		++stats_->queries;
		return R::success(std::move(result));
	}

	Result<Handle> GlExecutor::uploadFontAtlas(const std::uint8_t* rgba, std::uint32_t width, std::uint32_t height)
	{
		using R = Result<Handle>;
		if (!onOwnerThread())
		{
			noteWrongThread(stats_.get(), false);
			return R::failure(ErrorCode::WrongThread, "GlExecutor::uploadFontAtlas called from a non-owner thread");
		}
		if (!alive_)
		{
			noteAfterShutdown(stats_.get());
			return R::failure(ErrorCode::OwnerShutdown, "GlExecutor has been shut down");
		}
		if (rgba == nullptr || width == 0 || height == 0) return R::failure(ErrorCode::InvalidArgument, "font atlas pixels/size invalid");
		if (width > 16384 || height > 16384) return R::failure(ErrorCode::InvalidArgument, "font atlas dimensions exceed 16384");

		ResourceDesc desc;
		desc.kind = ResourceKind::Texture;
		desc.format = PixelFormat::RGBA8;
		desc.width = width;
		desc.height = height;
		desc.sampled = true;
		const std::size_t bytes = static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4u;
		Result<Handle> created = create(desc, reinterpret_cast<const std::byte*>(rgba), bytes);
		if (!created.ok) return created;
		++stats_->fonts;
		return created;
	}

	Status GlExecutor::present(Id viewId)
	{
		(void)viewId;
		if (!onOwnerThread())
		{
			noteWrongThread(stats_.get(), false);
			return Status::failure(ErrorCode::WrongThread, "GlExecutor::present called from a non-owner thread");
		}
		if (!alive_)
		{
			noteAfterShutdown(stats_.get());
			return Status::failure(ErrorCode::OwnerShutdown, "GlExecutor has been shut down");
		}
		if (impl_->presentCallback) impl_->presentCallback();
		impl_->noteGl();
		glFinish();
		++stats_->presents;
		return Status::success();
	}

	// -----------------------------------------------------------------------
	// Owner serial command replay
	// -----------------------------------------------------------------------

	Result<Submission> GlExecutor::execute(const Commands& commands)
	{
		using R = Result<Submission>;
		if (!onOwnerThread())
		{
			noteWrongThread(stats_.get(), false);
			return R::failure(ErrorCode::WrongThread, "GlExecutor::execute called from a non-owner thread");
		}
		if (!alive_)
		{
			noteAfterShutdown(stats_.get());
			return R::failure(ErrorCode::OwnerShutdown, "GlExecutor has been shut down");
		}
		if (impl_->isolated)
		{
			return R::failure(ErrorCode::DeviceIsolated, "executor is isolated after a failed submission; rollback() is required before the next execute()");
		}

		// One-shot fault injection (consumed whether or not it fires this call).
		const bool injectPending = impl_->hasInjection;
		const std::uint32_t injectAt = impl_->injectAfter;
		impl_->hasInjection = false;
		impl_->injectAfter = 0;

		Result<Submission> started = beginSubmission(commands, impl_->registry);
		if (!started.ok)
		{
			// Validation refused the list: nothing was registered and the device
			// stays usable (no submission was started).
			return R::failure(started.code, started.detail, started.commandIndex);
		}
		const Submission submission = started.value;

		auto fail = [this, &submission](ErrorCode code, std::string detail, std::uint32_t index) -> R
		{
			if (impl_->passFbo != 0)
			{
				impl_->noteGl();
				glBindFramebuffer(GL_FRAMEBUFFER, 0);
				impl_->noteGl();
				glDeleteFramebuffers(1, &impl_->passFbo);
				impl_->passFbo = 0;
			}
			impl_->passOpen = false;
			impl_->isolated = true;
			impl_->hasPendingSubmission = true;
			impl_->pendingSubmission = submission;
			++stats_->failedSubmissions;
			R result = R::failure(code, std::move(detail), index);
			result.value = submission;
			return result;
		};

		const std::uint32_t commandCount = static_cast<std::uint32_t>(commands.list.size());
		for (std::uint32_t index = 0; index < commandCount; ++index)
		{
			if (injectPending && index >= injectAt)
			{
				return fail(ErrorCode::ExecutionFailed, "injected failure before command " + std::to_string(index), index);
			}
			const Command& command = commands.list[index];
			const CommandKind kind = commandKindOf(command);
			switch (kind)
			{
			case CommandKind::BeginPass:
			{
				const BeginPassCmd& cmd = std::get<BeginPassCmd>(command.payload);
				impl_->noteGl();
				GLuint fbo = 0;
				glGenFramebuffers(1, &fbo);
				if (fbo == 0) return fail(ErrorCode::GLError, "BeginPass: glGenFramebuffers failed", index);
				impl_->noteGl();
				glBindFramebuffer(GL_FRAMEBUFFER, fbo);
				std::vector<GLenum> drawBuffers;
				drawBuffers.reserve(cmd.colors.size());
				bool attachmentsOk = true;
				for (std::size_t attachment = 0; attachment < cmd.colors.size(); ++attachment)
				{
					Impl::GlObject* object = impl_->findObject(cmd.colors[attachment].handle);
					if (object == nullptr)
					{
						attachmentsOk = false;
						break;
					}
					const GLenum colorAttachment = static_cast<GLenum>(GL_COLOR_ATTACHMENT0 + static_cast<GLenum>(attachment));
					impl_->noteGl();
					glFramebufferTexture2D(GL_FRAMEBUFFER, colorAttachment, GL_TEXTURE_2D, object->name, 0);
					drawBuffers.push_back(colorAttachment);
				}
				if (attachmentsOk && cmd.depth.valid())
				{
					Impl::GlObject* object = impl_->findObject(cmd.depth.handle);
					if (object == nullptr)
					{
						attachmentsOk = false;
					}
					else
					{
						impl_->noteGl();
						glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, object->name, 0);
					}
				}
				GLenum framebufferStatus = GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT;
				if (attachmentsOk)
				{
					impl_->noteGl();
					glDrawBuffers(static_cast<GLsizei>(drawBuffers.size()), drawBuffers.data());
					impl_->noteGl();
					glViewport(cmd.viewport.x, cmd.viewport.y, static_cast<GLsizei>(cmd.viewport.width), static_cast<GLsizei>(cmd.viewport.height));
					impl_->noteGl();
					framebufferStatus = glCheckFramebufferStatus(GL_FRAMEBUFFER);
				}
				if (!attachmentsOk || framebufferStatus != GL_FRAMEBUFFER_COMPLETE)
				{
					impl_->noteGl();
					glBindFramebuffer(GL_FRAMEBUFFER, 0);
					impl_->noteGl();
					glDeleteFramebuffers(1, &fbo);
					return fail(ErrorCode::GLError, "BeginPass: framebuffer is not complete (" + hex32(static_cast<std::uint32_t>(framebufferStatus)) + ")", index);
				}
				impl_->noteGl();
				glDisable(GL_SCISSOR_TEST);
				impl_->noteGl();
				glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
				impl_->noteGl();
				glDepthMask(GL_TRUE);
				if (hasClear(cmd.clear.flags, ClearFlags::Color))
				{
					impl_->noteGl();
					glClearColor(cmd.clear.color[0], cmd.clear.color[1], cmd.clear.color[2], cmd.clear.color[3]);
				}
				if (hasClear(cmd.clear.flags, ClearFlags::Depth))
				{
					impl_->noteGl();
					glClearDepth(static_cast<GLdouble>(cmd.clear.depth));
				}
				GLbitfield clearMask = 0;
				if (hasClear(cmd.clear.flags, ClearFlags::Color)) clearMask |= GL_COLOR_BUFFER_BIT;
				if (hasClear(cmd.clear.flags, ClearFlags::Depth)) clearMask |= GL_DEPTH_BUFFER_BIT;
				if (clearMask != 0)
				{
					impl_->noteGl();
					glClear(clearMask);
				}
				for (const ResourceRef& color : cmd.colors)
				{
					const Status marked = impl_->registry.markInitialized(color);
					if (!marked.ok) return fail(marked.code, marked.detail, index);
				}
				if (cmd.depth.valid())
				{
					const Status marked = impl_->registry.markInitialized(cmd.depth);
					if (!marked.ok) return fail(marked.code, marked.detail, index);
				}
				impl_->passFbo = fbo;
				impl_->passOpen = true;
				impl_->passViewId = cmd.viewId;
				break;
			}
			case CommandKind::EndPass:
			{
				impl_->noteGl();
				glBindFramebuffer(GL_FRAMEBUFFER, 0);
				if (impl_->passFbo != 0)
				{
					impl_->noteGl();
					glDeleteFramebuffers(1, &impl_->passFbo);
					impl_->passFbo = 0;
				}
				impl_->passOpen = false;
				break;
			}
			case CommandKind::Upload:
			{
				const UploadCmd& cmd = std::get<UploadCmd>(command.payload);
				if (cmd.blockIndex >= commands.blocks.size()) return fail(ErrorCode::InvalidSlice, "Upload: block index out of range", index);
				const ByteBlock& block = commands.blocks[cmd.blockIndex];
				if (cmd.blockOffset > block.size() || cmd.bytes > block.size() - cmd.blockOffset) return fail(ErrorCode::InvalidSlice, "Upload: slice exceeds block", index);
				const std::byte* source = block.data() + cmd.blockOffset;
				const RegistryView view = impl_->registry.view();
				const ResourceInfo* info = view.find(cmd.target.handle);
				if (info == nullptr) return fail(ErrorCode::StaleHandle, "Upload: target handle is stale", index);
				if (info->retiring) return fail(ErrorCode::ResourceRetiring, "Upload: target is retiring", index);
				const VersionInfo* versionInfo = view.findVersion(cmd.target.handle, cmd.target.version);
				if (versionInfo == nullptr || versionInfo->retired || versionInfo->state == VersionState::Retired) return fail(ErrorCode::StaleVersion, "Upload: target version is stale", index);
				if (cmd.target.version != info->currentVersion) return fail(ErrorCode::StaleVersion, "Upload: target version is not the current version", index);
				if (versionInfo->state == VersionState::Uploading) return fail(ErrorCode::VersionUploadInFlight, "Upload: version has an upload in flight", index);
				const ResourceDesc desc = info->desc;
				Impl::GlObject* object = impl_->findObject(cmd.target.handle);
				if (object == nullptr) return fail(ErrorCode::StaleHandle, "Upload: target has no GL object", index);
				if (desc.kind == ResourceKind::Buffer)
				{
					if (cmd.targetOffset > desc.sizeBytes || static_cast<std::uint64_t>(cmd.bytes) > desc.sizeBytes - cmd.targetOffset)
					{
						return fail(ErrorCode::UploadOutOfBounds, "Upload: slice exceeds the buffer", index);
					}
					impl_->noteGl();
					glBindBuffer(GL_ARRAY_BUFFER, object->name);
					impl_->noteGl();
					glBufferSubData(GL_ARRAY_BUFFER, static_cast<GLintptr>(cmd.targetOffset), static_cast<GLsizeiptr>(cmd.bytes), source);
					impl_->noteGl();
					glBindBuffer(GL_ARRAY_BUFFER, 0);
				}
				else if (desc.kind == ResourceKind::Texture)
				{
					if (desc.format != PixelFormat::RGBA8) return fail(ErrorCode::NotSupported, "Upload: texture uploads are RGBA8 only", index);
					const std::uint64_t full = resourceByteSize(desc);
					if (cmd.targetOffset != 0 || static_cast<std::uint64_t>(cmd.bytes) != full)
					{
						return fail(ErrorCode::UploadOutOfBounds, "Upload: texture slice must cover the full mip 0 image at offset 0", index);
					}
					impl_->noteGl();
					glBindTexture(GL_TEXTURE_2D, object->name);
					impl_->noteGl();
					glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
					impl_->noteGl();
					glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, static_cast<GLsizei>(desc.width), static_cast<GLsizei>(desc.height), GL_RGBA, GL_UNSIGNED_BYTE, source);
					impl_->noteGl();
					glBindTexture(GL_TEXTURE_2D, 0);
				}
				else
				{
					return fail(ErrorCode::NotSupported, "Upload: target kind does not accept uploads", index);
				}
				impl_->noteGl();
				const GLenum glError = glGetError();
				if (glError != GL_NO_ERROR) return fail(ErrorCode::GLError, "Upload: OpenGL error " + hex32(static_cast<std::uint32_t>(glError)), index);
				const Status marked = impl_->registry.markInitialized(cmd.target);
				if (!marked.ok) return fail(marked.code, marked.detail, index);
				++stats_->uploads;
				stats_->uploadBytes += cmd.bytes;
				break;
			}
			case CommandKind::Capture:
			{
				const CaptureCmd& cmd = std::get<CaptureCmd>(command.payload);
				const RegistryView view = impl_->registry.view();
				const ResourceInfo* info = view.find(cmd.source.handle);
				if (info == nullptr) return fail(ErrorCode::StaleHandle, "Capture: source handle is stale", index);
				if (info->kind != ResourceKind::Texture || info->desc.format != PixelFormat::RGBA8)
				{
					return fail(ErrorCode::NotSupported, "Capture: source must be an RGBA8 texture", index);
				}
				const VersionInfo* versionInfo = view.findVersion(cmd.source.handle, cmd.source.version);
				if (versionInfo == nullptr || versionInfo->retired || versionInfo->state == VersionState::Retired || cmd.source.version != info->currentVersion)
				{
					return fail(ErrorCode::StaleVersion, "Capture: source version is stale", index);
				}
				if (versionInfo->state == VersionState::Uploading) return fail(ErrorCode::VersionUploadInFlight, "Capture: source version has an upload in flight", index);
				if (versionInfo->state != VersionState::Ready) return fail(ErrorCode::VersionNotReady, "Capture: source version is not ready", index);
				if (!versionInfo->initialized) return fail(ErrorCode::VersionNotReady, "Capture: source version is not initialized", index);
				const std::uint32_t textureWidth = info->desc.width;
				const std::uint32_t textureHeight = info->desc.height;
				RectI region = cmd.region;
				if (region.width == 0) region = RectI{ 0, 0, textureWidth, textureHeight };
				if (!regionFits(region, textureWidth, textureHeight)) return fail(ErrorCode::CaptureInvalid, "Capture: region does not fit the source texture", index);
				Impl::GlObject* object = impl_->findObject(cmd.source.handle);
				if (object == nullptr) return fail(ErrorCode::StaleHandle, "Capture: source has no GL object", index);

				GLint previousFbo = 0;
				impl_->noteGl();
				glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &previousFbo);
				impl_->noteGl();
				GLuint fbo = 0;
				glGenFramebuffers(1, &fbo);
				if (fbo == 0) return fail(ErrorCode::GLError, "Capture: glGenFramebuffers failed", index);
				impl_->noteGl();
				glBindFramebuffer(GL_FRAMEBUFFER, fbo);
				impl_->noteGl();
				glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, object->name, 0);
				GLenum drawTarget = GL_COLOR_ATTACHMENT0;
				impl_->noteGl();
				glDrawBuffers(1, &drawTarget);
				impl_->noteGl();
				glReadBuffer(GL_COLOR_ATTACHMENT0);
				impl_->noteGl();
				const GLenum fbStatus = glCheckFramebufferStatus(GL_FRAMEBUFFER);
				bool readOk = fbStatus == GL_FRAMEBUFFER_COMPLETE;
				std::vector<std::uint8_t> scratch;
				if (readOk)
				{
					scratch.resize(static_cast<std::size_t>(region.width) * static_cast<std::size_t>(region.height) * 4u);
					impl_->noteGl();
					glPixelStorei(GL_PACK_ALIGNMENT, 1);
					impl_->noteGl();
					glReadPixels(region.x, region.y, static_cast<GLsizei>(region.width), static_cast<GLsizei>(region.height), GL_RGBA, GL_UNSIGNED_BYTE, scratch.data());
					impl_->noteGl();
					const GLenum glError = glGetError();
					if (glError != GL_NO_ERROR) readOk = false;
				}
				impl_->noteGl();
				glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(previousFbo));
				impl_->noteGl();
				glDeleteFramebuffers(1, &fbo);
				if (!readOk) return fail(ErrorCode::GLError, "Capture: framebuffer readback failed", index);
				++stats_->captures;
				break;
			}
			case CommandKind::UiState:
			{
				const UiStateCmd& cmd = std::get<UiStateCmd>(command.payload);
				impl_->lastUiViewId = cmd.viewId;
				impl_->lastUiVisible = cmd.visible;
				++impl_->uiStates;
				break;
			}
			case CommandKind::Present:
			{
				if (impl_->presentCallback) impl_->presentCallback();
				impl_->noteGl();
				glFinish();
				++stats_->presents;
				break;
			}
			default:
				return fail(ErrorCode::NotSupported, "command kind is not supported by the M5b GL executor", index);
			}
			// The command was executed; a failure at index i leaves exactly the
			// first i commands counted as issued.
			++stats_->commandsIssued;
		}

		impl_->noteGl();
		glFinish();
		impl_->noteGl();
		const GLenum glError = glGetError();
		if (glError != GL_NO_ERROR)
		{
			return fail(ErrorCode::GLError, "OpenGL error " + hex32(static_cast<std::uint32_t>(glError)) + " after command replay", commandCount == 0 ? 0 : commandCount - 1);
		}
		const Status signaled = impl_->registry.signalCompletion(submission.completion);
		if (!signaled.ok) return fail(signaled.code, signaled.detail, kNoCommandIndex);
		++stats_->submits;
		impl_->sweepReclaimed();
		return R::success(submission);
	}

	Status GlExecutor::rollback(const Submission& submission)
	{
		if (!onOwnerThread())
		{
			noteWrongThread(stats_.get(), true);
			return Status::failure(ErrorCode::WrongThread, "GlExecutor::rollback called from a non-owner thread");
		}
		if (!alive_)
		{
			noteAfterShutdown(stats_.get());
			return Status::failure(ErrorCode::OwnerShutdown, "GlExecutor has been shut down");
		}
		if (submission.completion == 0 || submission.sequence == 0)
		{
			return Status::failure(ErrorCode::AbortInvalid, "submission has no live completion point to roll back");
		}
		const Status aborted = impl_->registry.abortSubmission(submission.sequence);
		if (!aborted.ok) return aborted;
		impl_->noteGl();
		glBindFramebuffer(GL_FRAMEBUFFER, 0);
		if (impl_->passFbo != 0)
		{
			impl_->noteGl();
			glDeleteFramebuffers(1, &impl_->passFbo);
			impl_->passFbo = 0;
		}
		impl_->passOpen = false;
		impl_->isolated = false;
		impl_->hasPendingSubmission = false;
		impl_->pendingSubmission = Submission{};
		++stats_->rollbacks;
		impl_->sweepReclaimed();
		return Status::success();
	}

	Status GlExecutor::injectFailureAfter(std::uint32_t commandIssuedCount)
	{
		if (!onOwnerThread())
		{
			noteWrongThread(stats_.get(), false);
			return Status::failure(ErrorCode::WrongThread, "GlExecutor::injectFailureAfter called from a non-owner thread");
		}
		if (!alive_)
		{
			noteAfterShutdown(stats_.get());
			return Status::failure(ErrorCode::OwnerShutdown, "GlExecutor has been shut down");
		}
		impl_->hasInjection = true;
		impl_->injectAfter = commandIssuedCount;
		return Status::success();
	}

	Status GlExecutor::shutdown()
	{
		if (!onOwnerThread())
		{
			noteWrongThread(stats_.get(), false);
			return Status::failure(ErrorCode::WrongThread, "GlExecutor::shutdown called from a non-owner thread");
		}
		if (!alive_)
		{
			noteAfterShutdown(stats_.get());
			return Status::failure(ErrorCode::OwnerShutdown, "GlExecutor has already been shut down");
		}
		// Abort a submission that failed on the device but was never rolled back.
		if (impl_->isolated && impl_->hasPendingSubmission)
		{
			impl_->registry.abortSubmission(impl_->pendingSubmission.sequence);
			impl_->isolated = false;
			impl_->hasPendingSubmission = false;
			impl_->pendingSubmission = Submission{};
		}
		if (impl_->passFbo != 0)
		{
			impl_->noteGl();
			glBindFramebuffer(GL_FRAMEBUFFER, 0);
			impl_->noteGl();
			glDeleteFramebuffers(1, &impl_->passFbo);
			impl_->passFbo = 0;
		}
		impl_->passOpen = false;
		// Delete every remaining GL object in reverse creation order.
		for (std::size_t i = impl_->objects.size(); i > 0; --i)
		{
			Impl::GlObject& object = impl_->objects[i - 1];
			if (object.deleted) continue;
			impl_->deleteObject(object);
		}
		impl_->noteGl();
		glBindFramebuffer(GL_FRAMEBUFFER, 0);
		impl_->noteGl();
		while (glGetError() != GL_NO_ERROR)
		{
			impl_->noteGl();
		}
		alive_ = false;
		++stats_->shutdowns;
		return Status::success();
	}
}
