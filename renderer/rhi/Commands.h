#pragma once

// Multithreaded render phase 2 - M5a pure-CPU RHI command layer (contract C05
// "Commands / validate / encode / beginSubmission").
//
// The command list is an ordered value list plus owned byte blocks:
//   * every command payload is a plain value type - no raw pointers, no
//     GLuint/GLenum/GL sync objects, no callbacks/std::function, no borrowed
//     spans. Upload bytes live in Commands::blocks (owned std::vector<std::byte>)
//     and are referenced by (blockIndex, blockOffset, bytes).
//   * resources are referenced by (Handle{slot, generation}, Version) - never by
//     a driver object. The GL executor (later, renderer/rhi/gl) maps handles to
//     GL names, resolves Completion markers and performs the real calls; this
//     translation unit never includes a GL header.
//   * validate() is pure: it reads a RegistryView snapshot and returns a
//     Status, with zero side effects. "Invalid list = zero execution" holds
//     because beginSubmission() validates first and only then touches the
//     registry; it fails without acquiring any lease or page.
//
// Command ordering rules (T12):
//   * pass-scoped commands (BindPipeline/BindGeometry/BindMaterial/
//     BindConstants/Draw) require an open pass; BeginPass cannot nest;
//     EndPass must match the open pass; a list cannot end with an open pass.
//   * every implied texture access in a pass (attachment writes, resolve /
//     composite / capture reads and writes, capture reads) must be declared in
//     BeginPassCmd::access with the matching flag (UndeclaredAccess).
//   * reading and writing the same subresource in one pass is a feedback loop
//     (FeedbackLoop) unless the pass declares both Read and Write for it.
//   * a read must target a version that is Ready, or a version uploaded earlier
//     in the same list, and the subresource must be initialized: written
//     earlier in this list, uploaded earlier in this list, or created with
//     initial contents / written by a completed submission (ReadUninitialized).
//   * Resolve / Composite / UI state / Capture are explicit: source and target
//     are named, region and sample count are checked, UI state must come after
//     a Composite, Capture binds attachment + stage + target frame + region,
//     and Present appears at most once and only as the last command.
//   * a Draw with instanceCount == 0 is skipped (SkipReason::ZeroInstances) and
//     a Draw in a pass without a depth attachment is skipped
//     (SkipReason::NoSceneDepth, the existing VFX skip token). Skipped draws
//     are still range-checked; a valid list with skipped draws still passes.
//
// encode() is the pure-CPU bridge from a PreparedFrame to a Commands list. The
// PreparedFrame carries stable proxy ids, never registry handles, so the
// renderer-side adapter passes EncodeBindings (stable id -> registry handle /
// index range, view targets, pipeline/material, flags); BackendCaps describes
// what the backend supports. M5a only encodes the main view passes, resolve,
// composite, UI state, capture and present; the shadow atlas and instance data
// upload remain policy/executor work (see the M5a report).

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "ResourceRegistry.h"
#include "../scene/ViewPreparation.h"

namespace GL_RHI
{
	// Stable frame/view/proxy ids use the same 64-bit id space as GL_FRAME::Id.
	using Id = std::uint64_t;
	using PassId = std::uint32_t;
	using ByteBlock = std::vector<std::byte>;

	// Validation limit: a pass may bind at most this many color attachments
	// (matches the documented backend default, BackendCaps::maxColorAttachments).
	inline constexpr std::uint32_t kMaxColorAttachments = 8;

	// -----------------------------------------------------------------------
	// Small value types
	// -----------------------------------------------------------------------

	enum class AccessFlags : std::uint8_t
	{
		None = 0,
		Read = 1,
		Write = 2,
		ReadWrite = Read | Write,
	};
	inline AccessFlags operator|(AccessFlags a, AccessFlags b)
	{
		return static_cast<AccessFlags>(static_cast<std::uint8_t>(a) | static_cast<std::uint8_t>(b));
	}
	inline bool hasAccess(AccessFlags value, AccessFlags flag)
	{
		return (static_cast<std::uint8_t>(value) & static_cast<std::uint8_t>(flag)) != 0;
	}

	struct Viewport
	{
		std::int32_t x{ 0 };
		std::int32_t y{ 0 };
		std::uint32_t width{ 0 };
		std::uint32_t height{ 0 };
	};

	struct RectI
	{
		std::int32_t x{ 0 };
		std::int32_t y{ 0 };
		std::uint32_t width{ 0 };
		std::uint32_t height{ 0 };
	};

	enum class ClearFlags : std::uint8_t
	{
		None = 0,
		Color = 1,
		Depth = 2,
		Stencil = 4,
	};
	inline ClearFlags operator|(ClearFlags a, ClearFlags b)
	{
		return static_cast<ClearFlags>(static_cast<std::uint8_t>(a) | static_cast<std::uint8_t>(b));
	}
	inline bool hasClear(ClearFlags value, ClearFlags flag)
	{
		return (static_cast<std::uint8_t>(value) & static_cast<std::uint8_t>(flag)) != 0;
	}

	struct ClearDesc
	{
		ClearFlags flags{ ClearFlags::None };
		std::array<float, 4> color{ 0.0f, 0.0f, 0.0f, 1.0f };
		float depth{ 1.0f };
		std::uint32_t stencil{ 0 };
	};

	// Declared subresource access for a pass. mip/layer default to 0; attachment,
	// resolve, composite and capture accesses are always mip 0 / layer 0.
	struct AccessDecl
	{
		ResourceRef ref{};
		AccessFlags flags{ AccessFlags::None };
		std::uint32_t mip{ 0 };
		std::uint32_t layer{ 0 };
	};

	enum class IndexType : std::uint8_t
	{
		UInt16 = 0,
		UInt32 = 1,
	};

	enum class PrimitiveTopology : std::uint8_t
	{
		TriangleList = 0,
		TriangleStrip,
		LineList,
		PointList,
	};

	enum class CaptureStage : std::uint8_t
	{
		SceneColor = 0, // before composite (scene color / HDR result)
		Composite = 1,  // after composite, before UI
		AfterUi = 2,    // after the UI overlay
	};

	// -----------------------------------------------------------------------
	// Command payloads (all plain values; see static_asserts at the bottom)
	// -----------------------------------------------------------------------

	struct BeginPassCmd
	{
		PassId pass{ 0 };                // nonzero, unique among open passes
		Id viewId{ 0 };                  // nonzero view this pass renders for
		Viewport viewport{};
		std::vector<ResourceRef> colors; // color attachments (>= 1)
		ResourceRef depth{};             // handle.slot == 0 -> no depth attachment
		ClearDesc clear{};
		std::vector<AccessDecl> access;  // declared subresource accesses of this pass
	};

	struct EndPassCmd
	{
		PassId pass{ 0 }; // must equal the open pass id
	};

	struct BindPipelineCmd
	{
		ResourceRef pipeline{};
	};

	struct BindGeometryCmd
	{
		ResourceRef geometry{};
	};

	struct BindMaterialCmd
	{
		ResourceRef material{};
	};

	// Constant slice: [offset, offset+size) of a Buffer version bound at |slot|.
	struct BindConstantsCmd
	{
		ResourceRef buffer{};
		std::uint32_t slot{ 0 };
		std::uint64_t offset{ 0 };
		std::uint64_t size{ 0 };
	};

	struct DrawCmd
	{
		IndexType indexType{ IndexType::UInt32 };
		std::uint64_t indexOffset{ 0 };    // first index (elements)
		std::uint64_t indexCount{ 0 };     // number of indices (> 0)
		std::uint64_t instanceOffset{ 0 }; // first instance (instanced geometry)
		std::uint64_t instanceCount{ 1 };  // 0 -> skipped (ZeroInstances)
		PrimitiveTopology topology{ PrimitiveTopology::TriangleList };
	};

	// One upload slice; see UploadRecord in ResourceRegistry.h.
	using UploadCmd = UploadRecord;

	struct ResolveCmd
	{
		ResourceRef source{};
		ResourceRef target{};
		std::uint32_t samples{ 1 }; // 1/2/4/8
		RectI region{};
	};

	struct CompositeCmd
	{
		ResourceRef source{};
		ResourceRef target{};
		std::uint32_t samples{ 1 }; // 1/2/4/8
		RectI region{};
	};

	// UI overlay state; must appear after a CompositeCmd in the same list.
	struct UiStateCmd
	{
		Id viewId{ 0 };
		bool visible{ true };
		RectI region{};
	};

	struct CaptureCmd
	{
		Id frameId{ 0 }; // must equal Commands::frameId
		ResourceRef source{};
		CaptureStage stage{ CaptureStage::SceneColor };
		RectI region{};
	};

	struct PresentCmd
	{
		Id viewId{ 0 };
	};

	enum class CommandKind : std::uint8_t
	{
		Empty = 0,
		BeginPass,
		EndPass,
		BindPipeline,
		BindGeometry,
		BindMaterial,
		BindConstants,
		Draw,
		Upload,
		Resolve,
		Composite,
		UiState,
		Capture,
		Present,
	};

	using CommandPayload = std::variant<
		std::monostate, // Empty: invalid command (a default-constructed Command)
		BeginPassCmd,
		EndPassCmd,
		BindPipelineCmd,
		BindGeometryCmd,
		BindMaterialCmd,
		BindConstantsCmd,
		DrawCmd,
		UploadCmd,
		ResolveCmd,
		CompositeCmd,
		UiStateCmd,
		CaptureCmd,
		PresentCmd>;

	struct Command
	{
		CommandPayload payload{};

		Command() = default;
		template <typename T, std::enable_if_t<!std::is_same_v<std::decay_t<T>, Command>, int> = 0>
		Command(T&& value) : payload(std::forward<T>(value))
		{
		}
	};

	CommandKind commandKindOf(const Command& command);

	// Ordered command list + owned upload byte blocks.
	struct Commands
	{
		Id frameId{ 0 };
		Id sceneEpoch{ 0 };
		std::uint64_t frameDigest{ 0 }; // provenance: PreparedFrame::digest
		std::vector<Command> list;
		std::vector<ByteBlock> blocks;  // owned upload bytes; UploadCmd::blockIndex indexes this
	};

	// -----------------------------------------------------------------------
	// Validation report
	// -----------------------------------------------------------------------

	enum class SkipReason : std::uint8_t
	{
		ZeroInstances = 0, // DrawCmd::instanceCount == 0: not drawn
		NoSceneDepth,      // Draw in a pass without a depth attachment: not drawn
	};

	inline const char* skipReasonName(SkipReason reason)
	{
		switch (reason)
		{
		case SkipReason::ZeroInstances: return "ZeroInstances";
		case SkipReason::NoSceneDepth: return "NoSceneDepth";
		default: return "Unknown";
		}
	}

	struct SkipRecord
	{
		std::uint32_t commandIndex{ 0 };
		SkipReason reason{ SkipReason::ZeroInstances };
		PassId pass{ 0 };
		Id viewId{ 0 };
	};

	struct ValidationReport
	{
		bool ok{ false };
		std::uint32_t commandsAccepted{ 0 }; // commands validated (== list.size() when ok)
		std::uint32_t passCount{ 0 };        // BeginPass commands
		std::uint32_t drawCount{ 0 };        // draws that would execute
		std::uint32_t drawSkipped{ 0 };      // draws skipped (see skips)
		std::uint32_t instanceDrawCount{ 0 }; // executed draws with instanceCount > 1
		std::uint32_t uploadCount{ 0 };
		std::uint64_t uploadBytes{ 0 };
		std::uint32_t resolveCount{ 0 };
		std::uint32_t compositeCount{ 0 };
		std::uint32_t uiCount{ 0 };
		std::uint32_t captureCount{ 0 };
		std::uint32_t presentCount{ 0 };
		std::uint32_t constantsCount{ 0 };
		std::vector<SkipRecord> skips;
	};

	// Pure validation against a registry snapshot. No side effects. On failure
	// the Status carries the error code, the command index and a short detail;
	// |report| (when non-null) describes the commands accepted before the error.
	Status validate(const Commands& commands, const RegistryView& registry, ValidationReport* report = nullptr);

	// Validate, then reserve registry state for one submission:
	//   1. validate() must pass (nothing is touched otherwise);
	//   2. upload target versions move PendingUpload -> Uploading (bound to the
	//      new completion point);
	//   3. every referenced (handle, version) gets a lease (deduplicated);
	//   4. when there are uploads, one of the three upload pages is acquired
	//      (all uploads of the submission share it; total > 16 MiB -> rejected
	//      with no partial write, all pages busy -> PageBusy);
	//   5. the submission is registered so signalCompletion(point) releases its
	//      leases, frees its page and promotes its versions.
	// On any failure the registry is rolled back to its prior state. The caller
	// (GlExecutor) executes the commands, then signals the returned completion
	// point after the GPU fence covering the last command. This function is the
	// only place that turns a Commands value into registry mutations.
	Result<Submission> beginSubmission(const Commands& commands, ResourceRegistry& registry);

	// -----------------------------------------------------------------------
	// encode(): PreparedFrame -> Commands
	// -----------------------------------------------------------------------

	// Registry bindings used by encode (filled by the renderer-side adapter).
	struct EncodeBindings
	{
		ResourceRef sceneColor{};    // color attachment of every view pass
		ResourceRef sceneDepth{};    // optional depth attachment (slot 0 = none)
		ResourceRef resolveTarget{}; // optional resolve target (slot 0 = none)
		ResourceRef finalTarget{};   // composite target (slot 0 = no composite, no UI)
		ResourceRef pipeline{};      // pipeline bound for every draw
		ResourceRef material{};      // material bound for every draw
		ResourceRef constants{};     // optional constants buffer (slot 0 = none)
		std::uint64_t constantsOffset{ 0 };
		std::uint64_t constantsSize{ 0 }; // 0 = no constants slice bound

		struct GeometryBinding
		{
			Id stableId{ 0 };
			ResourceRef geometry{};
			std::uint64_t indexCount{ 0 };
			std::uint64_t indexOffset{ 0 };
			// Index element width of the geometry resource; must match the
			// geometry descriptor's indexElementSize (2 -> UInt16, 4 -> UInt32).
			IndexType indexType{ IndexType::UInt32 };
		};
		// One binding per stable id that may be drawn (opaque, transparent,
		// instanced proxy). Missing -> EncodeMissingGeometry.
		std::vector<GeometryBinding> geometries;
		// Geometry for packet-local extras (extraOpaqueIndices). indexCount == 0
		// means extras are not encoded.
		GeometryBinding extraGeometry{};

		ClearDesc clear{};
		bool present{ true };
		bool ui{ false };
		bool capture{ false };
	};

	// What the backend supports; encode() refuses requests it cannot honour.
	struct BackendCaps
	{
		std::uint32_t maxColorAttachments{ 8 };
		std::uint32_t defaultWidth{ 1920 };
		std::uint32_t defaultHeight{ 1080 };
		std::uint32_t samples{ 1 };
		bool supportsResolve{ true };
		bool supportsComposite{ true };
		bool supportsInstancing{ true };
		bool supportsCapture{ true };
		bool supportsUi{ true };
		bool supportsPresent{ true };
		bool supportsDepth{ true };
		std::uint32_t uploadPageCount{ 3 };
		std::uint64_t uploadPageBytes{ 16ull * 1024ull * 1024ull };
	};

	// Pure encoding of a PreparedFrame into a Commands list (no registry access,
	// no CPU-to-GPU asset instantiation; the adapter supplies the handles):
	//   per view:   BeginPass(viewId, viewport = caps.default size, colors =
	//               {sceneColor}, depth = sceneDepth when supported, clear,
	//               access = {Write sceneColor, Write sceneDepth})
	//               for each opaque id then each transparent id:
	//                 BindPipeline, BindMaterial, BindGeometry, [BindConstants],
	//                 Draw(indexType = UInt32, indexOffset/indexCount from the
	//                 geometry binding, instanceCount = 1)
	//               for each extraOpaqueIndices entry: same with extraGeometry
	//               for each instance batch with visibleMatrices non-empty:
	//                 BindPipeline, BindMaterial, BindGeometry(proxy),
	//                 [BindConstants], then one Draw per run of consecutive
	//                 visibleStableIndices: instanceOffset = run start,
	//                 instanceCount = run length (0 instances -> no Draw)
	//               EndPass
	//   then:       Resolve (if resolveTarget) -> Composite (if finalTarget) ->
	//               UiState (if ui) -> Capture (if capture) -> Present (if present)
	// Shadow candidates are not encoded as draws here: the shadow atlas pass is
	// policy work that needs per-light view-projection matrices the PreparedFrame
	// does not carry; it stays with the renderer adapter (documented M5a gap).
	Result<Commands> encode(const GL_RUNTIME::PreparedFrame& frame, const EncodeBindings& bindings, const BackendCaps& caps);

	// -----------------------------------------------------------------------
	// Value-model guarantees
	// -----------------------------------------------------------------------

	static_assert(std::is_copy_constructible_v<Commands> && std::is_move_constructible_v<Commands>, "Commands must be an owned value type");
	static_assert(std::is_copy_constructible_v<Command> && std::is_move_constructible_v<Command>, "Command must be an owned value type");
	static_assert(std::is_trivially_copyable_v<Handle>, "Handle is a plain value");
	static_assert(std::is_trivially_copyable_v<ResourceRef>, "ResourceRef is a plain value");
	static_assert(!std::is_pointer_v<decltype(Command{}.payload)>, "Command carries a value variant, not a pointer");
	static_assert(!std::is_pointer_v<decltype(Commands::blocks)>, "upload bytes are owned, not a borrowed span");
	static_assert(!std::is_pointer_v<decltype(DrawCmd::indexCount)>, "Draw payload holds no pointer");
	static_assert(!std::is_pointer_v<decltype(UploadCmd::target)>, "Upload payload holds no pointer");
	static_assert(std::is_same_v<decltype(DrawCmd::indexCount), std::uint64_t>, "RHI payloads use fixed-width integers, never GLuint");
	static_assert(std::is_same_v<decltype(ResourceRegistry::kUploadPageCount), const std::uint32_t>, "upload page bookkeeping is fixed-width");
}
