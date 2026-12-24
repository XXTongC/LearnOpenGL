#pragma once

// Multithreaded render phase 2 - M5a pure-CPU RHI bookkeeping (contract C05
// "ResourceRegistry" / "RegistryView" / "Submission" / "Completion").
//
// This header is device-free: no GL call, no GL header, no driver handle. It
// owns the logical resource identity (slot + generation), per-version leases,
// the three streaming upload pages (3 x 16 MiB, one page per submission) and
// the completion-marker state machine that the real GlExecutor (renderer/rhi/gl)
// will drive:
//
//   create()            -> Handle{slot, generation}; version 1 is Ready.
//   newVersion()        -> version N+1 in PendingUpload (old versions stay Ready).
//   acquireLease()      -> per-version CPU lease held by a submission until the
//                          submission's completion marker is signaled.
//   acquireUploadPage() -> reserves one of three 16 MiB pages for a submission's
//                          uploads (all uploads of one submission share one page;
//                          the total is checked before any state changes).
//   allocateCompletion()/signalCompletion(point)
//                       -> Completion is a monotonic logical clock point. The
//                          executor allocates a point per submission and signals
//                          it when the GPU fence covering the last command has
//                          been reached. Signaling releases leases, frees upload
//                          pages, promotes uploading versions to Ready and
//                          reclaims retired resources. Completion is independent
//                          of CPU consumption: consuming a Submission does not
//                          free its page or its leases.
//   retire(handle, lastUse)
//                       -> Retiring; no new leases. Reclaimed (slot freed and
//                          generation bumped) once all leases are released and
//                          isComplete(lastUse). Retiring never needs a bounded
//                          queue slot: the last lease release reclaims in place.
//
// Resource lifecycle: Free -> Live -> Retiring -> Free (generation grows on
// reclaim; a handle from an older generation is always stale).
// Version lifecycle:  PendingUpload -> Uploading -> Ready -> Retired.
//
// "上传页未完成不得复用/覆盖": a page is only reusable after its completion
// marker is signaled; a version whose upload page is still in flight cannot be
// uploaded again, cannot be leased by another submission and blocks newVersion().

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace GL_RHI
{
	using Version = std::uint64_t;
	using Completion = std::uint64_t;

	inline constexpr std::uint32_t kNoCommandIndex = 0xFFFFFFFFu;
	inline constexpr Completion kImmediateCompletion = 0;

	enum class ErrorCode : std::uint16_t
	{
		None = 0,
		// ---- generic / registry ----
		InvalidArgument,
		OutOfSlots,
		StaleHandle,            // empty slot or generation mismatch
		StaleVersion,           // version does not exist / retired
		ResourceRetiring,       // retired resource: new leases/refs refused
		AlreadyRetired,         // duplicate retire
		VersionNotReady,        // version has no completed content yet
		VersionNotWritable,     // upload target is not PendingUpload
		VersionUploadInFlight,  // upload page for this version is not complete
		PageBusy,               // all three upload pages are in use
		PageCapacityExceeded,   // uploads exceed one page (16 MiB)
		PageNotInUse,
		CompletionNotAdvancing, // signalCompletion point <= completed point
		// ---- validate: stream structure ----
		InvalidCommand,
		NotInPass,
		NotTopLevel,
		PassNested,
		PassNotOpen,
		PassMismatch,
		PassUnclosed,
		PassTargetInvalid,
		AttachmentConflict,
		AttachmentMismatch,
		UndeclaredAccess,
		FeedbackLoop,
		ReadUninitialized,
		WrongResourceKind,
		// ---- validate: command payloads ----
		UploadOutOfBounds,
		DrawWithoutPipeline,
		DrawWithoutGeometry,
		DrawWithoutMaterial,
		DrawInvalidIndexRange,
		DrawIndexTypeMismatch,
		DrawInvalidInstanceRange,
		ResolveInvalid,
		CompositeInvalid,
		UiBeforeComposite,
		CaptureInvalid,
		PresentNotLast,
		InvalidSlice,
		// ---- encode ----
		EncodeMissingGeometry,
		NotSupported,
		// ---- executor (M5b real device owner) ----
		WrongThread,        // device call from a thread other than the owner
		OwnerShutdown,      // device call after shutdown()
		NoContext,          // GlExecutor::create without a current GL context
		InvalidConfig,      // GlExecutor::create configuration rejected
		ExecutionFailed,    // owner command execution failed (injected or GL error)
		DeviceIsolated,     // executor isolated after a failed submission; rollback required
		GLError,            // OpenGL reported an error during an owner operation
		AbortInvalid,       // abortSubmission/rollback target is not a live submission
	};

	const char* errorCodeName(ErrorCode code);

	struct Status
	{
		bool ok{ true };
		ErrorCode code{ ErrorCode::None };
		std::uint32_t commandIndex{ kNoCommandIndex };
		std::string detail;

		static Status success() { return Status{}; }
		static Status failure(ErrorCode c, std::string d = {}, std::uint32_t index = kNoCommandIndex)
		{
			Status s;
			s.ok = false;
			s.code = c;
			s.commandIndex = index;
			s.detail = std::move(d);
			return s;
		}
	};

	template <typename T>
	struct Result
	{
		bool ok{ false };
		T value{};
		ErrorCode code{ ErrorCode::None };
		std::uint32_t commandIndex{ kNoCommandIndex };
		std::string detail;

		static Result success(T v)
		{
			Result r;
			r.ok = true;
			r.value = std::move(v);
			return r;
		}
		static Result failure(ErrorCode c, std::string d = {}, std::uint32_t index = kNoCommandIndex)
		{
			Result r;
			r.ok = false;
			r.code = c;
			r.commandIndex = index;
			r.detail = std::move(d);
			return r;
		}
	};

	// -----------------------------------------------------------------------
	// Resource identity and descriptions
	// -----------------------------------------------------------------------

	enum class ResourceKind : std::uint8_t
	{
		Buffer = 0,
		Texture,
		Pipeline,
		Geometry,
		Material,
	};

	// Pure value formats; the GL executor maps these to GL enums. No GL type
	// leaks into the command/resource value model.
	enum class PixelFormat : std::uint8_t
	{
		Unknown = 0,
		RGBA8,
		RGBA8_sRGB,
		RGBA16F,
		RGBA32F,
		R8,
		R16F,
		R11G11B10F,
		Depth24,
		Depth32F,
	};

	inline bool isDepthFormat(PixelFormat f)
	{
		return f == PixelFormat::Depth24 || f == PixelFormat::Depth32F;
	}
	inline bool isColorFormat(PixelFormat f)
	{
		return f != PixelFormat::Unknown && !isDepthFormat(f);
	}
	inline std::uint32_t bytesPerPixel(PixelFormat f)
	{
		switch (f)
		{
		case PixelFormat::RGBA8:
		case PixelFormat::RGBA8_sRGB:
		case PixelFormat::Depth24:
		case PixelFormat::Depth32F:
			return 4;
		case PixelFormat::RGBA16F:
			return 8;
		case PixelFormat::RGBA32F:
			return 16;
		case PixelFormat::R8:
			return 1;
		case PixelFormat::R16F:
			return 2;
		case PixelFormat::R11G11B10F:
			return 4;
		default:
			return 0;
		}
	}

	// Logical handle: slot (1-based, 0 = invalid) + generation (>= 1). The
	// generation grows every time a slot is reclaimed, so a handle captured
	// before the reclaim is stale even if its slot is reused.
	struct Handle
	{
		std::uint32_t slot{ 0 };
		std::uint32_t generation{ 0 };
		bool valid() const { return slot != 0 && generation != 0; }
		bool operator==(const Handle&) const = default;
	};

	// A versioned resource reference carried by commands.
	struct ResourceRef
	{
		Handle handle{};
		Version version{ 0 };
		bool valid() const { return handle.valid() && version != 0; }
		bool operator==(const ResourceRef&) const = default;
	};

	struct ResourceDesc
	{
		ResourceKind kind{ ResourceKind::Buffer };
		PixelFormat format{ PixelFormat::Unknown };
		std::uint32_t width{ 0 };
		std::uint32_t height{ 0 };
		std::uint32_t mips{ 1 };
		std::uint32_t layers{ 1 };
		// Buffer / Geometry byte size. Texture: derived from format and
		// width*height when 0 (see resourceByteSize()).
		std::uint64_t sizeBytes{ 0 };
		// Geometry only: index range and instancing capacity.
		std::uint64_t indexCount{ 0 };
		std::uint8_t indexElementSize{ 0 };   // 2 (UInt16) or 4 (UInt32)
		std::uint64_t instanceCapacity{ 0 };  // 0 = non-instanced geometry
		// Texture usage flags.
		bool colorAttachment{ false };
		bool depthAttachment{ false };
		bool sampled{ false };
	};

	// Byte size used for upload bounds: Buffer/Geometry -> sizeBytes; Texture ->
	// sizeBytes if set, else width*height*bytesPerPixel(format) (mip 0).
	inline std::uint64_t resourceByteSize(const ResourceDesc& desc)
	{
		if (desc.kind == ResourceKind::Texture)
		{
			if (desc.sizeBytes != 0) return desc.sizeBytes;
			const std::uint64_t bpp = bytesPerPixel(desc.format);
			return static_cast<std::uint64_t>(desc.width) * static_cast<std::uint64_t>(desc.height) * bpp;
		}
		return desc.sizeBytes;
	}

	// -----------------------------------------------------------------------
	// Upload records / pages / submissions
	// -----------------------------------------------------------------------

	// One upload slice: bytes [blockOffset, blockOffset+bytes) of Commands::blocks
	// [blockIndex] are copied to [targetOffset, targetOffset+bytes) of the target
	// resource version.
	struct UploadRecord
	{
		ResourceRef target{};
		std::uint64_t targetOffset{ 0 };
		std::uint64_t bytes{ 0 };
		std::uint32_t blockIndex{ 0 };
		std::uint64_t blockOffset{ 0 };
	};

	// One page of the three-page streaming upload pool. All uploads of a single
	// submission share one page; the page stays InUse until the completion
	// marker bound to it is signaled.
	struct PageInfo
	{
		std::uint32_t index{ 0 };
		bool inUse{ false };
		Completion completion{ 0 };
		std::uint64_t bytesUsed{ 0 };
		std::uint64_t sequence{ 0 };
		std::vector<UploadRecord> uploads;
	};

	struct PageTicket
	{
		std::uint32_t page{ 0 };
		std::uint64_t sequence{ 0 };
		Completion completion{ 0 };
	};

	struct VersionLease
	{
		Handle handle{};
		Version version{ 0 };
		bool operator==(const VersionLease&) const = default;
	};

	// What the executor receives for one validated command list. The GL signal
	// (Completion) must cover the last command that uses any of these leases.
	struct Submission
	{
		std::uint64_t sequence{ 0 };
		bool hasPage{ false };
		std::uint32_t page{ 0 };
		std::uint64_t uploadBytes{ 0 };
		std::vector<UploadRecord> uploads;
		std::vector<VersionLease> leases;
		Completion completion{ 0 };
	};

	// Executor-facing record registered by beginSubmission() (Commands.h).
	struct SubmissionRecord
	{
		std::uint64_t sequence{ 0 };
		Completion completion{ 0 };
		bool hasPage{ false };
		std::uint32_t page{ 0 };
		std::vector<VersionLease> leases;
		std::vector<VersionLease> uploadVersions;
		std::vector<ResourceRef> writes;
	};

	// -----------------------------------------------------------------------
	// Read-only metadata view handed to validate()
	// -----------------------------------------------------------------------

	enum class VersionState : std::uint8_t
	{
		PendingUpload = 0, // created by newVersion(); waiting for an upload
		Uploading,         // upload page in flight (completion not yet signaled)
		Ready,             // usable by draws / reads
		Retired,
	};

	struct VersionInfo
	{
		Version version{ 0 };
		VersionState state{ VersionState::Ready };
		bool initialized{ false };       // contents defined (initial bytes / upload / pass write)
		Completion uploadCompletion{ 0 };
		std::uint32_t leases{ 0 };
		bool retired{ false };
		Completion retiredLastUse{ 0 };
	};

	struct ResourceInfo
	{
		Handle handle{};
		ResourceKind kind{ ResourceKind::Buffer };
		ResourceDesc desc{};
		Version currentVersion{ 0 };
		bool retiring{ false };
		Completion retireLastUse{ 0 };
		std::vector<VersionInfo> versions;
	};

	struct RegistryView
	{
		// resources[slot-1]; empty slots are represented by a ResourceInfo with
		// handle.slot == 0. The storage is shared with the registry's view cache:
		// consecutive view() calls made without an intervening registry change
		// return the same storage, so pointers produced by find()/findVersion()
		// stay valid until the registry mutates (or is destroyed), even after the
		// RegistryView temporary that produced them has been destroyed.
		std::shared_ptr<const std::vector<ResourceInfo>> resources;
		std::uint64_t stateDigest{ 0 };

		const ResourceInfo* find(Handle handle) const;
		const VersionInfo* findVersion(Handle handle, Version version) const;
	};

	struct RegistryStats
	{
		std::uint32_t liveResources{ 0 };
		std::uint32_t retiringResources{ 0 };
		std::uint32_t freeSlots{ 0 };
		std::uint32_t pagesInUse{ 0 };
		std::uint64_t pagesAcquiredTotal{ 0 };
		std::uint64_t pagesReleasedTotal{ 0 };
		std::uint64_t reclaimedTotal{ 0 };
		std::uint64_t submissionsStarted{ 0 };
		std::uint64_t submissionsCompleted{ 0 };
		std::uint64_t leasesAcquired{ 0 };
		std::uint64_t leasesReleased{ 0 };
		std::uint32_t liveSubmissions{ 0 };
	};

	// -----------------------------------------------------------------------
	// ResourceRegistry
	// -----------------------------------------------------------------------

	class ResourceRegistry
	{
	public:
		static constexpr std::uint32_t kUploadPageCount = 3;
		static constexpr std::uint64_t kUploadPageBytes = 16ull * 1024ull * 1024ull;
		static constexpr std::uint32_t kMaxSlots = 4096;

		ResourceRegistry() = default;

		// ---- resources ----
		// Create a resource; version 1 is Ready. |initialBytes| > 0 marks the
		// version initialized (initial contents). Textures created with 0 initial
		// bytes stay uninitialized until a pass writes them or an upload completes.
		Result<Handle> create(const ResourceDesc& desc, std::uint64_t initialBytes = 0);
		// Start version currentVersion+1 in PendingUpload. Refused while the
		// current version still has an upload in flight (page not complete).
		Result<Version> newVersion(Handle handle);
		// Retire a resource: no new leases/refs. Frees once all leases are released
		// and |lastUse| is complete; the slot's generation grows when reclaimed.
		Status retire(Handle handle, Completion lastUse);
		// Idempotent sweep for retired resources that became reclaimable. Normally
		// reclaim happens in place (releaseLease / signalCompletion / retire), so
		// this returns 0 unless something was left behind.
		std::uint32_t collectRetired();

		// ---- version leases ----
		Status acquireLease(Handle handle, Version version);
		Status releaseLease(Handle handle, Version version);

		// ---- completion (injected logical clock / fence points) ----
		// Allocate the next monotonic completion point (not yet complete).
		Completion allocateCompletion();
		// Signal that every point <= |point| is complete. Releases the leases of
		// completed submissions, promotes their uploading versions to Ready,
		// releases every upload page whose bound completion point is covered
		// (also pages acquired directly through acquireUploadPage) and reclaims
		// retired resources. Returns CompletionNotAdvancing for point == 0 or
		// point <= completedPoint() (no state change).
		Status signalCompletion(Completion point);
		// 0 (kImmediateCompletion) is always complete.
		bool isComplete(Completion point) const;
		Completion completedPoint() const { return completedPoint_; }

		// ---- upload pages ----
		// Reserve one of the three pages for |uploads| (all uploads of one
		// submission share one page). The total byte count is checked with
		// overflow-safe addition before any state changes: exactly 16 MiB is
		// accepted, 16 MiB + 1 is rejected with PageCapacityExceeded and no
		// partial write. When all three pages are in use -> PageBusy. On success
		// the page is InUse with |completion| bound and the uploads recorded.
		// Passing completion == 0 (kImmediateCompletion) binds the page to the
		// next allocated completion point instead (allocated only after every
		// check passed, so a refused page changes nothing); the bound point is
		// reported back in PageTicket::completion.
		Result<PageTicket> acquireUploadPage(const std::vector<UploadRecord>& uploads, Completion completion);
		// Roll back a page reserved by a submission that failed before it was
		// registered (page returns to Free, uploads dropped).
		void abortUploadPage(PageTicket ticket);
		std::uint32_t pageCount() const { return kUploadPageCount; }
		PageInfo pageInfo(std::uint32_t page) const;

		// ---- executor bookkeeping ----
		// PendingUpload -> Uploading with the page's completion point.
		Status beginVersionUpload(Handle handle, Version version, Completion completion);
		// Roll back beginVersionUpload (Uploading -> PendingUpload).
		Status abortVersionUpload(Handle handle, Version version);
		// Mark a version's contents as defined (e.g. a pass wrote the target).
		Status markInitialized(ResourceRef ref);
		// Register a live submission so signalCompletion() can release its leases,
		// free its page and promote its upload versions. Returns the assigned
		// submission sequence (record.sequence == 0 -> allocated here).
		Result<std::uint64_t> registerSubmission(SubmissionRecord record);
		// Abort a registered submission that failed on the device (the executor's
		// rollback path). Releases its leases, frees its upload page, moves its
		// Uploading versions back to PendingUpload (no promotion to Ready, no
		// initialized flag change) and removes the live submission. Returns
		// AbortInvalid when |sequence| is not a live submission.
		Status abortSubmission(std::uint64_t sequence);

		// ---- read-only views ----
		RegistryView view() const;
		std::uint64_t stateDigest() const;
		RegistryStats stats() const;

	private:
		struct Slot
		{
			bool live{ false };
			std::uint32_t generation{ 0 };   // generation of the live resource / next generation when free
			ResourceInfo info{};
		};

		struct Page
		{
			bool inUse{ false };
			Completion completion{ 0 };
			std::uint64_t bytesUsed{ 0 };
			std::uint64_t sequence{ 0 };
			std::vector<UploadRecord> uploads;
		};

		struct LiveSubmission
		{
			std::uint64_t sequence{ 0 };
			Completion completion{ 0 };
			bool hasPage{ false };
			std::uint32_t page{ 0 };
			std::vector<VersionLease> leases;
			std::vector<VersionLease> uploadVersions;
			std::vector<ResourceRef> writes;
		};

		Slot* findLive(Handle handle);
		const Slot* findLive(Handle handle) const;
		VersionInfo* findVersion(Slot& slot, Version version);
		const VersionInfo* findVersion(const Slot& slot, Version version) const;
		void reclaimSlot(std::uint32_t slotIndex);
		void releaseLeaseInternal(Slot& slot, VersionInfo& version);
		void collectRetiredInternal();
		std::uint64_t computeStateDigest() const;

		std::vector<Slot> slots_;
		std::vector<Page> pages_{ std::vector<Page>(kUploadPageCount) };
		std::vector<LiveSubmission> liveSubmissions_;
		Completion completedPoint_{ 0 };
		Completion nextCompletion_{ 0 };
		std::uint64_t nextSubmissionSequence_{ 0 };
		std::uint64_t nextPageSequence_{ 0 };
		std::uint64_t pagesAcquiredTotal_{ 0 };
		std::uint64_t pagesReleasedTotal_{ 0 };
		std::uint64_t reclaimedTotal_{ 0 };
		std::uint64_t submissionsStarted_{ 0 };
		std::uint64_t submissionsCompleted_{ 0 };
		std::uint64_t leasesAcquired_{ 0 };
		std::uint64_t leasesReleased_{ 0 };

		// Snapshot storage handed out by view(). Rebuilt only when the serialized
		// state digest changes, so pointers returned by find()/findVersion() remain
		// valid across separate view() calls until the next registry mutation.
		mutable std::shared_ptr<const std::vector<ResourceInfo>> viewStorage_;
		mutable std::uint64_t viewDigest_{ 0 };
		mutable bool viewValid_{ false };
	};
}
