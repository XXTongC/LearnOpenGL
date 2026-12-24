#pragma once

// Multithreaded render phase 4 - M8: GT/RT execution runtime for the dedicated
// runtime verification (T17 runtime/lifecycle, T21 runtime/resize, 07 C07/C08,
// 09 E/F).
//
// This module is the *test-runtime* side of the M8 handoff: it owns the hidden
// verification window's GL device handshake, runs the frame consumer either
// inline on the GT (Single, control) or on a dedicated render thread (Threaded,
// the real target), keeps the runtime surface (FBO target + size), executes
// frozen packets (clear + optional capture + swap), applies resize controls
// sent over the bounded control channel, and records serial-numbered evidence
// for the shutdown protocol:
//
//   GT thread:  RuntimeFrameExecution::start()  (window/context created by the
//               verification harness; for Threaded the GT releases the owner
//               binding and hands the context to the RT before the handshake)
//   RT thread:  consumer lifecycle (FrameExchange ConsumerLifecycle hooks)
//               threadStart -> make context current -> load GLAD -> claim
//               GL_RHI owner -> probe device -> prepare content -> ready
//               execute frames -> apply resize -> capture -> swap
//               threadExit -> release GL resources -> make context null ->
//               release owner binding -> device released
//   GT thread:  waitReady -> publish frames -> poll receipts -> shutdown
//               (request stop, join, collect receipts, destroy window)
//
// Ordering contract (09 F): every terminal receipt of an accepted frame exists
// before the RT unbinds; the last GL entry point is called before the unbind;
// the thread is joined before the window is destroyed. Facts below carry both
// event serials and GL_RHI gate counters so the evidence validators can prove
// the order instead of trusting it.
//
// Surface protocol (09 L52-53, T21): the RT surface is an offscreen FBO target
// owned by the device owner thread. Resize requests travel as
// ControlMessage::Kind::Resize (id = requested surface epoch, detail =
// "<width>x<height>"). Before executing a frame the consumer drains *all*
// pending resize controls and applies the last one:
//   * width <= 0 or height <= 0: the current target is released and the
//     surface becomes suspended; no zero-size GL resource is ever created; an
//     executing frame still applies its state delta but is reported as
//     SkippedSurface ("surface-suspended:zero-size") without a swap.
//   * allocation failure (injected through failAllocationAtResizeRequest, or
//     a GL failure): the previous target stays intact, the surface becomes
//     suspended with error "target-allocation-failed"; frames are
//     SkippedSurface ("surface-unavailable:target-allocation-failed"). A
//     later resize request retries allocation; a successful one makes the
//     surface ready again ("restore").
//   * success: a new FBO+RGBA8 texture of the requested size replaces the old
//     target; the surface epoch is updated to the request's edge; the surface
//     is ready. Allocation count and applied resize count are exposed in
//     surface()/facts() so zero-size or leaked targets are detectable.
//
// Frame state semantics (T21 lost-surface): the packet's
// blocks->timeTick is the runtime state version. A full delta (packet.scene.
// full) is a new-generation snapshot: the version is adopted. Otherwise the
// delta must be contiguous: version == applied (no change) or applied + 1.
// A gap means the frame cannot be applied: it is reported as Failed with
// status "needs-resync:state-gap", the applied version is left unchanged and
// the exchange stays usable (GT starts a new scene generation and publishes a
// full frame). A suspended frame still applies its state before reporting
// SkippedSurface.
//
// Rendering: the RT clears the current target to a color derived from the
// applied state version (red = version & 0xFF, green = (version >> 8) & 0xFF,
// blue = (version >> 16) & 0xFF, alpha 255 - exact pixel checks are stable
// across drivers), optionally captures it (blocks->capturePath: glReadPixels
// of the target's color attachment, top-down rows, written through
// RuntimeVerificationCapture::writePpm) and only then swaps the window
// (glfwSwapBuffers -> Swapped receipt with swapReturnedAtNs). Capture failure
// is reported in facts() (captureFailures / lastCaptureError) but does not
// cancel the swap: the receipt is still Swapped.
//
// Fault injection (dedicated verification only, never production defaults):
//   failDeviceStart            RT threadStart fails before touching the GL
//                              context ("device-start-failed").
//   failPrepareContent         after the context/owner/GLAD probe succeeded,
//                              content preparation fails; the RT releases the
//                              owner and context in reverse order
//                              ("content-prepare-failed").
//   failExecutionAtFrameId     the consumer throws for that frame id; the
//                              exchange reports it Failed and cancels queued
//                              tickets ("injected-execution-failure").
//   failAllocationAtResizeRequest
//                              the N-th (1-based) non-zero resize request fails
//                              its target allocation (surface suspended).
//
// Output contract for the verification modules: they print
//   FrameRuntimeSubcheck id=T17|T21 sub=<name> passed=yes|no observed=<token>
//   FrameRuntimeStats case=T17|T21 subchecks=N passed=N failed=0 ...
//   FrameCheck id=T17|T21 case=runtime/lifecycle|runtime/resize
//       execution=single|threaded passed=yes|no
// and this module prints no evidence lines itself.

#include "engine/frame/FrameExchange.h"
#include "engine/frame/FramePacket.h"

#include <cstdint>
#include <string>

struct GLFWwindow;

namespace GL_RUNTIME
{
	enum class ExecutionMode : std::uint8_t
	{
		Single = 0,   // consumer runs inline on the GT (control mode)
		Threaded = 1  // consumer runs on the dedicated render thread (target)
	};
	const char* executionModeName(ExecutionMode mode) noexcept;

	struct ExecutionConfig
	{
		ExecutionMode mode{ ExecutionMode::Threaded };
		GLFWwindow* window{ nullptr };     // verification-owned hidden window
		int width{ 640 };                  // initial runtime surface size
		int height{ 360 };
		std::size_t controlCapacity{ 8 };
		int handshakeTimeoutMs{ 5000 };
		bool failDeviceStart{ false };
		bool failPrepareContent{ false };
		GL_FRAME::Id failExecutionAtFrameId{ 0 };      // 0 = no injection
		int failAllocationAtResizeRequest{ 0 };        // 0 = no injection
	};

	// Device handshake facts and ordering serials. Serials come from a single
	// monotonic counter owned by the execution (0 = never reached):
	//   initBeginSerial -> handshakeReadySerial -> [run serials] ->
	//   releaseBeginSerial -> lastGlCallSerial -> unbindSerial -> releaseEndSerial.
	// The gate counters are samples of the real GL_RHI::GlOwnerGate totals on
	// the device thread at those milestones (proving no GL call happens after
	// the unbind and that the last call precedes the unbind).
	struct ExecutionDeviceFacts
	{
		std::string vendor;
		std::string renderer;
		std::string version;
		std::uint64_t gtThreadHash{ 0 };
		std::uint64_t deviceThreadHash{ 0 };
		std::uint64_t initOwnerThreadHash{ 0 };      // gate owner right after init
		std::uint64_t releaseOwnerThreadHash{ 0 };   // gate owner right before unbind
		bool deviceIsRtThread{ false };              // init+release ran on a non-GT thread
		bool contextBoundAtInit{ false };
		bool contextBoundAtRelease{ false };
		bool contextUnboundAtExit{ false };
		bool ownerBoundAtInit{ false };
		bool ownerBoundAtRelease{ false };
		bool contextBoundAfterJoin{ false };         // GT: glfwGetCurrentContext() == nullptr
		bool ownerBoundAfterJoin{ false };           // GT: glOwnerThreadBound() == false
		std::uint64_t initBeginSerial{ 0 };
		std::uint64_t handshakeReadySerial{ 0 };
		std::uint64_t releaseBeginSerial{ 0 };
		std::uint64_t lastGlCallSerial{ 0 };
		std::uint64_t unbindSerial{ 0 };
		std::uint64_t releaseEndSerial{ 0 };
		std::uint64_t gateAllowedAtStart{ 0 };
		std::uint64_t gateAllowedAtReady{ 0 };
		std::uint64_t gateAllowedAtReleaseBegin{ 0 };
		std::uint64_t gateAllowedAtUnbind{ 0 };
		std::uint64_t gateAllowedAtReleaseEnd{ 0 };
		std::uint64_t gateAllowedAfterJoin{ 0 };
		std::uint64_t gateRejectedDuringRun{ 0 };
		std::uint64_t glCallsInInit{ 0 };            // gateAllowedAtReady - gateAllowedAtStart
		std::uint64_t glCallsInRelease{ 0 };         // gateAllowedAtUnbind - gateAllowedAtReleaseBegin
		std::uint64_t glCallsAfterUnbind{ 0 };       // gateAllowedAfterJoin - gateAllowedAtUnbind
		int framesExecuted{ 0 };
		int swaps{ 0 };
		int capturesWritten{ 0 };
		int captureFailures{ 0 };
		std::uint64_t captureBytes{ 0 };
		int targetAllocations{ 0 };
		int targetAllocationFailures{ 0 };
		int zeroSizeRequests{ 0 };                   // zero-dimension resize requests seen
		int resizesApplied{ 0 };                     // resize requests processed (all kinds)
		int resizeControlsReceived{ 0 };             // controls received over the channel
		int suspendedReceipts{ 0 };
		int resyncRequests{ 0 };
		std::uint64_t appliedState{ 0 };
		std::string lastSurfaceError;
		std::string lastCapturePath;
		std::string lastCaptureError;
		std::string lastFailure;                     // device-start / prepare / execution
	};

	struct ExecutionSurfaceState
	{
		std::uint64_t epoch{ 0 };      // last edge applied from a Resize control
		int width{ 0 };
		int height{ 0 };
		bool suspended{ true };
		bool ready{ false };
		std::uint64_t appliedSeq{ 0 }; // number of resize requests processed
		int targetAllocations{ 0 };
		int allocationFailures{ 0 };
		std::string error;
	};

	class RuntimeFrameExecution
	{
	public:
		explicit RuntimeFrameExecution(const ExecutionConfig& config) noexcept;
		~RuntimeFrameExecution();
		RuntimeFrameExecution(const RuntimeFrameExecution&) = delete;
		RuntimeFrameExecution& operator=(const RuntimeFrameExecution&) = delete;

		// Starts the execution.
		//   Single:   performs the device init inline on the calling (GT) thread.
		//   Threaded: releases the GT owner binding if the GT owns it, detaches
		//             the GT context if it is current, and starts the RT thread;
		//             the RT performs init and signals the handshake.
		// Returns false with |error| set when the execution cannot start at all
		// (window not bound, owner held by another thread, already started,
		// start failure injected). A Threaded start failure may also surface
		// asynchronously: waitReady() then returns false and failed() is true.
		bool start(std::string& error);

		// GT waits for the device handshake. Returns true only when Ready.
		// Returns false on timeout or when the RT reported a start failure.
		bool waitReady(std::string& error);

		bool started() const noexcept;
		bool ready() const noexcept;
		bool failed() const noexcept;
		bool finished() const noexcept;   // shutdown completed
		std::string lastError() const;

		ExecutionMode mode() const noexcept;
		GL_FRAME::FrameExchange& exchange() noexcept;
		const GL_FRAME::FrameExchange& exchange() const noexcept;
		ExecutionSurfaceState surface() const;
		ExecutionDeviceFacts facts() const;
		std::uint64_t gtThreadHash() const noexcept;

		// GT: posts a Resize control (surface epoch + "<width>x<height>") on the
		// bounded control channel. Returns false (and records the failure in
		// lastError) when the channel is full or the execution is closing.
		bool requestResize(int width, int height, std::uint64_t surfaceEpoch);

		// GT: builds a frozen packet for |lease| carrying |stateVersion| and an
		// optional capture path (empty = no capture). Pure CPU, no GL. A full
		// packet (scene.full = true, no changes) is used for a new generation.
		static GL_FRAME::FramePacket makePacket(
			const GL_FRAME::Lease& lease,
			std::uint64_t stateVersion,
			bool full,
			const std::string& capturePath = {});

		// GT: stops the execution and releases the device in protocol order.
		//   * Threaded: request stop -> join the RT (which cancels queued
		//     tickets, produces terminal receipts, releases GL resources,
		//     unbinds the context and the owner, then exits) -> collect the
		//     known receipts is left to the caller (drain/poll after shutdown).
		//   * Single:   request stop + device release inline on the GT.
		// Idempotent; safe before start(). Returns false with |error| when a
		// step failed; facts() still records what was observed.
		// The verification harness destroys the window only after shutdown()
		// returned.
		bool shutdown(std::string& error);

		// GT: records the post-join device observations into facts()
		// (glfwGetCurrentContext() == nullptr, owner unbound, gate counter).
		// Must be called after shutdown() and before facts() is read for
		// evidence. Also asserts (records) that the GL owner is unbound.
		void finishObservations();

	private:
		struct Impl;
		std::unique_ptr<Impl> impl_;
	};
}
