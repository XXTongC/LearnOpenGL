#pragma once

// VFX effect system — additive renderer (task book 07 C5/C7, F5).
//
// VfxRenderer owns the VFX-only GL objects (two shader programs, two VAO sets
// and a small rotating pool of GPU timer queries). draw() is the only entry
// point that touches GL: it validates the packet against the draw target,
// uploads the packet's world-space vertices / sprite instances, draws the
// ribbons and sprites into the scene colour target with additive blending
// (ONE + ONE, no depth write) and restores every GL state it changed.
//
// It is deliberately independent of the regular scene material state cache;
// after restoring the saved state it invalidates the engine RenderState cache
// so the next scene pass re-applies its own state. release() must be called
// while the GL context is still alive; the destructor never touches GL.

#include <cstdint>
#include <memory>
#include <string>

#include "engine/vfx/VfxTypes.h"
#include "renderer/vfx/VfxViewBuilder.h"

namespace GL_VFX
{
	enum class VfxDrawMode : std::uint32_t
	{
		Normal = 0,        // normal additive pass
		DebugOverride = 1, // a global debug / override view is active: draw nothing
		Disabled = 2,      // VFX additive pass disabled for this frame
	};

	const char* vfxDrawModeName(VfxDrawMode mode);

	// What the additive pass is allowed to touch (07 C5 DrawTarget). Borrowed
	// read-only for the duration of draw().
	struct DrawTarget
	{
		std::uint64_t sceneGeneration{ 0 };
		std::uint64_t frameId{ 0 };
		std::uint32_t viewId{ 0 };
		unsigned int hdrFbo{ 0 };
		int width{ 0 };
		int height{ 0 };
		unsigned int samples{ 1 };
		bool depthValid{ false };         // caller proved same-view scene depth exists
		VfxDrawMode mode{ VfxDrawMode::Normal };
	};

	// Result of one draw() call (07 C5 DrawStats). Geometry counts describe the
	// packet that was presented; ribbonDrawCalls / spriteDrawCalls are only
	// non-zero when commands were actually issued. A skipped call never
	// reports a GPU time of zero: gpuTimingAvailable is false until a
	// measurement has actually completed.
	struct DrawStats
	{
		bool executed{ false };           // draw commands were issued
		bool uploaded{ false };           // at least one buffer was uploaded
		std::uint64_t sceneGeneration{ 0 };
		std::uint64_t frameId{ 0 };
		std::uint32_t viewId{ 0 };
		Tick sourceTick{ 0 };
		int activeEffects{ 0 };
		int visibleEffects{ 0 };
		int historyPoints{ 0 };
		int liveParticles{ 0 };
		int dropped{ 0 };
		int ribbonVertices{ 0 };
		int ribbonTriangles{ 0 };
		int ribbonDrawCalls{ 0 };
		int spriteInstances{ 0 };
		int spriteDrawCalls{ 0 };
		std::uint64_t uploadedBytes{ 0 };
		const char* skipReason{ "" };     // "" when executed, otherwise a static reason
		ErrorCode errorCode{ ErrorCode::None };
		double cpuUploadMs{ 0.0 };
		double cpuDrawMs{ 0.0 };
		bool gpuTimingAvailable{ false }; // a completed GPU measurement is available
		bool gpuTimingPending{ false };   // at least one timer query is still in flight
		double gpuTimeMs{ 0.0 };          // last completed VFX GPU time (not this frame)
		std::uint64_t gpuSourceFrameId{ 0 }; // frameId that produced gpuTimeMs

		int drawCalls() const { return ribbonDrawCalls + spriteDrawCalls; }
		bool skipped() const { return !executed; }
	};

	class VfxRenderer
	{
	public:
		VfxRenderer();
		~VfxRenderer(); // never touches GL; call release() while the context lives
		VfxRenderer(const VfxRenderer&) = delete;
		VfxRenderer& operator=(const VfxRenderer&) = delete;

		// Draws one packet into one target. Never throws. Validation failures
		// (stale packet, missing scene depth) return a failure Result; benign
		// skip states (disabled, debug override, empty viewport, no content,
		// unavailable backend) return success with stats.skipReason set and
		// executed == false. Zero GL calls are made for skipped states.
		Result<DrawStats> draw(const ViewPacket& packet, const DrawTarget& target);

		// Releases every GL object owned by the renderer. Idempotent; safe to
		// call when nothing was created.
		void release();
		void setGpuTimingEnabled(bool enabled);

		bool backendReady() const;
		const std::string& backendError() const;

	private:
		struct Impl;
		std::unique_ptr<Impl> mImpl;
	};
}
