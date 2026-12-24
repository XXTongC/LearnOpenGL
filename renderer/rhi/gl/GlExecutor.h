#pragma once

// Multithreaded render phase 2 - M5b real device owner (contract C06
// "GlExecutor / 真实所有者串行回放 / 失败回滚 / 静态缓存退出").
//
// GlExecutor is the single owner of one real OpenGL device (the current GL
// context). It is created on the owner thread and every public operation
// checks the caller thread *before* it touches GL, the registry or any GL
// object:
//
//   * wrong thread  -> Status/Result failure with ErrorCode::WrongThread, the
//                      device state is unchanged, stats.wrongThreadRejections
//                      grows and no GL call is issued;
//   * after shutdown -> ErrorCode::OwnerShutdown (stats.afterShutdownRejections);
//                      a static cache destructor (e.g. framework Texture cache)
//                      calling the device at exit is rejected without a crash;
//   * non-owner destructor -> the destructor never calls GL: it records
//                      stats.destructorWrongThread and leaves the objects to the
//                      still-alive executor/owner (no deletion on a wrong thread).
//
// Creation:
//   * config is validated first (width/height in [1, 16384] -> else
//     InvalidConfig);
//   * the calling thread must own a current OpenGL context (else NoContext);
//     neither failure issues a GL call or leaks an object;
//   * on success the calling thread becomes the owner thread and the executor
//     holds a ResourceRegistry (opaque to callers).
//
// Real GL work performed on the owner (serially, in call order):
//   * query(): vendor / renderer / version / GLSL / limits (read-only);
//   * create()/newVersion()/upload()/retire(): real GL textures, buffers,
//     pipeline programs, geometry VAOs and materials, mapped from handles;
//   * uploadFontAtlas(): ImGui font atlas pixels -> RGBA8 sampled texture;
//   * clear(): clear a color/depth texture through a scratch FBO;
//   * present(): present callback (e.g. glfwSwapBuffers) + glFinish;
//   * execute(): validate + beginSubmission on the registry, issue the
//     supported commands against the real GL context, glFinish() and signal the
//     completion point. Supported command kinds:
//       BeginPass (FBO attach + draw buffers + viewport + clear),
//       EndPass (unbind FBO),
//       Upload (buffer glBufferSubData / RGBA8 texture glTexSubImage2D),
//       Capture (glReadPixels RGBA8 of a color texture, top-left origin),
//       UiState (recorded; the UI overlay itself belongs to the renderer),
//       Present (present callback + glFinish).
//     Draw / Resolve / Composite / Bind* are not executed by M5b's executor:
//     a valid list containing them fails with ErrorCode::NotSupported (use the
//     rollback path). This is an honest, documented M5b scope boundary.
//   * readback(): glReadPixels of a color texture, top-left origin, FNV-1a
//     64-bit digest over the RGBA8 pixels;
//   * rollback(): owner-only cleanup after a failed execute(): the registry
//     submission is aborted (leases released, upload page freed, Uploading
//     versions back to PendingUpload - never promoted to Ready), the FBO binding
//     is reset, the device isolation is cleared. Wrong-thread rollback is
//     rejected before touching GL.
//
// Failure isolation: if execute() fails (injected failure via
// injectFailureAfter(), an unsupported command, or a GL error), execution stops
// at the failing command, the submission is NOT signaled, the device is marked
// isolated (further execute() returns DeviceIsolated) and the failure Result's
// `value` carries the started Submission (value.completion != 0) for
// rollback().
//
// Release order: GL objects are deleted in reverse creation order. retire() of
// an immediately reclaimable resource deletes it right away; shutdown() deletes
// everything still live, last-created first, then releases the GL objects of
// the executor. releaseOrder()/createdOrder() expose the recorded handle order
// for T14. A releaseOrderViolations count must stay 0.

#include "../Commands.h"
#include "../ResourceRegistry.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace GL_RHI
{
	struct GlExecutorConfig
	{
		std::uint32_t width{ 64 };
		std::uint32_t height{ 64 };
		// Platform present (e.g. glfwSwapBuffers). Empty: present is a finish only.
		std::function<void()> presentCallback{};
	};

	struct DeviceQuery
	{
		bool valid{ false };
		std::string vendor{};
		std::string renderer{};
		std::string version{};
		std::string glslVersion{};
		std::int32_t maxTextureSize{ 0 };
		std::int32_t maxColorAttachments{ 0 };
		std::int32_t maxDrawBuffers{ 0 };
		std::int32_t maxSamples{ 0 };
		std::int32_t maxUniformBlockSize{ 0 };
		std::uint32_t glError{ 0 };
	};

	struct CaptureRequest
	{
		Id frameId{ 0 };
		ResourceRef source{}; // color texture (RGBA8 for a byte readback)
		RectI region{};       // width == 0 -> full source; otherwise must fit
	};

	struct CaptureResult
	{
		Id frameId{ 0 };
		RectI region{};
		std::uint32_t width{ 0 };
		std::uint32_t height{ 0 };
		std::vector<std::uint8_t> pixels{}; // RGBA8, top-left origin
		std::uint64_t digest{ 0 };
		bool valid{ false };
	};

	// Instrumentation record of one executor (shared with the verification
	// module; not a production API). Written only on the owner thread, except
	// the wrong-thread rejection / destructor counters which are atomic-equivalent
	// fixed-width counters.
	struct GlExecutorStats
	{
		std::uint64_t glCalls{ 0 };                 // GL entries issued on the owner
		std::uint64_t wrongThreadRejections{ 0 };
		std::uint64_t wrongThreadRollbacks{ 0 };
		std::uint64_t afterShutdownRejections{ 0 };
		std::uint64_t objectsCreated{ 0 };
		std::uint64_t objectsDeleted{ 0 };
		std::uint64_t objectsLive{ 0 };
		std::uint64_t uploads{ 0 };
		std::uint64_t uploadBytes{ 0 };
		std::uint64_t clears{ 0 };
		std::uint64_t captures{ 0 };
		std::uint64_t queries{ 0 };
		std::uint64_t fonts{ 0 };
		std::uint64_t presents{ 0 };
		std::uint64_t submits{ 0 };
		std::uint64_t commandsIssued{ 0 };
		std::uint64_t failedSubmissions{ 0 };
		std::uint64_t rollbacks{ 0 };
		std::uint64_t destructorWrongThread{ 0 };
		std::uint64_t shutdowns{ 0 };
		std::uint64_t releaseOrderViolations{ 0 };
	};

	class GlExecutor
	{
	public:
		// Create the executor on the calling thread (which becomes the owner).
		static Result<std::unique_ptr<GlExecutor>> create(const GlExecutorConfig& config);

		~GlExecutor();
		GlExecutor(const GlExecutor&) = delete;
		GlExecutor& operator=(const GlExecutor&) = delete;

		// ---- instrumentation ----
		std::shared_ptr<GlExecutorStats> stats() const { return stats_; }
		std::thread::id ownerThread() const { return ownerThread_; }
		bool onOwnerThread() const { return std::this_thread::get_id() == ownerThread_; }
		bool alive() const { return alive_; }
		std::uint64_t ownerThreadHash() const;
		std::vector<Handle> createdOrder() const;
		std::vector<Handle> releaseOrder() const;
		// Registry snapshot of the executor's ResourceRegistry (owner guard).
		// Called on the owner thread it returns the real snapshot even after
		// shutdown() (so T14 can assert the registry state is unchanged when a
		// static cache calls the device at exit); called from a wrong thread it
		// returns a default-constructed RegistryStats without touching the
		// registry.
		RegistryStats registryStats() const;

		// ---- resources (owner only) ----
		// Create a resource in the registry and its real GL object.
		//   Buffer:   byte size = desc.sizeBytes (> 0); optional initial bytes.
		//   Texture:  width/height > 0, known format; optional initial bytes of
		//             resourceByteSize(desc) (texture uploads are RGBA8 only).
		//   Pipeline: tiny built-in GLSL program (no draws in M5b).
		//   Geometry: VAO + vertex buffer (desc.sizeBytes) + index buffer
		//             (indexCount * indexElementSize).
		//   Material: registry slot only.
		Result<Handle> create(const ResourceDesc& desc, const std::byte* initialBytes = nullptr, std::size_t byteCount = 0);
		// Start a new PendingUpload version for |handle| (registry newVersion).
		Result<Version> newVersion(Handle handle);
		// Upload bytes to [targetOffset, targetOffset+byteCount) of a Buffer
		// (version 1); for an RGBA8 Texture the slice must cover the full mip 0
		// image at offset 0. Copies the bytes to GL immediately (glBufferSubData /
		// glTexSubImage2D) and marks the version contents initialized.
		Status upload(ResourceRef target, const std::byte* bytes, std::size_t byteCount, std::uint64_t targetOffset = 0);
		// Retire a resource; deletes the GL object when the registry reclaims it
		// (immediately for kImmediateCompletion / no leases).
		Status retire(Handle handle, Completion lastUse = kImmediateCompletion);

		// ---- device operations (owner only) ----
		Status clear(ResourceRef target, const ClearDesc& desc);
		// Read an existing, initialized RGBA8 texture (any RGBA8 texture, no
		// colorAttachment/sampled flag required: plain upload targets and font
		// atlas textures are readable). |source.version| must be the live version.
		Result<CaptureResult> readback(const CaptureRequest& request);
		Result<DeviceQuery> query();
		// Create an RGBA8 sampled texture from ImGui font atlas pixels (width*
		// height*4 bytes) and upload it; returns its registry handle.
		Result<Handle> uploadFontAtlas(const std::uint8_t* rgba, std::uint32_t width, std::uint32_t height);
		Status present(Id viewId);

		// ---- owner serial command replay ----
		// Validate + beginSubmission, then execute the supported commands on the
		// real GL device, glFinish() and signal the completion point. On failure
		// the returned Result is not ok, `value` carries the started Submission
		// when value.completion != 0 (pass it to rollback()), and the device is
		// isolated.
		Result<Submission> execute(const Commands& commands);
		// Owner-only rollback of a failed submission (see header comment).
		Status rollback(const Submission& submission);
		// One-shot verification hook: the next execute() fails after
		// |commandIssuedCount| commands have been issued (0 = before the first
		// command).
		Status injectFailureAfter(std::uint32_t commandIssuedCount);

		// ---- shutdown (owner only) ----
		// Abort any pending failed submission, delete all remaining GL objects in
		// reverse creation order, mark the executor dead. Idempotent. After it all
		// operations fail with OwnerShutdown. The destructor calls shutdown() only
		// when the owner thread destroys a still-alive executor.
		Status shutdown();

	private:
		struct Impl;
		GlExecutor();
		std::unique_ptr<Impl> impl_;
		std::shared_ptr<GlExecutorStats> stats_;
		std::thread::id ownerThread_{};
		bool alive_{ false };
	};
}
