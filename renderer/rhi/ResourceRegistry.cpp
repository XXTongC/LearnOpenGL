#include "ResourceRegistry.h"

#include <algorithm>

namespace GL_RHI
{
	namespace
	{
		struct Hasher
		{
			std::uint64_t h{ 0xcbf29ce484222325ull };
			void u64(std::uint64_t v)
			{
				for (int i = 0; i < 8; ++i)
				{
					h ^= (v >> (8 * i)) & 0xFFull;
					h *= 0x100000001b3ull;
				}
			}
			void u32(std::uint32_t v) { u64(v); }
			void flag(bool v) { u64(v ? 1ull : 0ull); }
		};

	}

	const char* errorCodeName(ErrorCode code)
	{
		switch (code)
		{
		case ErrorCode::None: return "None";
		case ErrorCode::InvalidArgument: return "InvalidArgument";
		case ErrorCode::OutOfSlots: return "OutOfSlots";
		case ErrorCode::StaleHandle: return "StaleHandle";
		case ErrorCode::StaleVersion: return "StaleVersion";
		case ErrorCode::ResourceRetiring: return "ResourceRetiring";
		case ErrorCode::AlreadyRetired: return "AlreadyRetired";
		case ErrorCode::VersionNotReady: return "VersionNotReady";
		case ErrorCode::VersionNotWritable: return "VersionNotWritable";
		case ErrorCode::VersionUploadInFlight: return "VersionUploadInFlight";
		case ErrorCode::PageBusy: return "PageBusy";
		case ErrorCode::PageCapacityExceeded: return "PageCapacityExceeded";
		case ErrorCode::PageNotInUse: return "PageNotInUse";
		case ErrorCode::CompletionNotAdvancing: return "CompletionNotAdvancing";
		case ErrorCode::InvalidCommand: return "InvalidCommand";
		case ErrorCode::NotInPass: return "NotInPass";
		case ErrorCode::NotTopLevel: return "NotTopLevel";
		case ErrorCode::PassNested: return "PassNested";
		case ErrorCode::PassNotOpen: return "PassNotOpen";
		case ErrorCode::PassMismatch: return "PassMismatch";
		case ErrorCode::PassUnclosed: return "PassUnclosed";
		case ErrorCode::PassTargetInvalid: return "PassTargetInvalid";
		case ErrorCode::AttachmentConflict: return "AttachmentConflict";
		case ErrorCode::AttachmentMismatch: return "AttachmentMismatch";
		case ErrorCode::UndeclaredAccess: return "UndeclaredAccess";
		case ErrorCode::FeedbackLoop: return "FeedbackLoop";
		case ErrorCode::ReadUninitialized: return "ReadUninitialized";
		case ErrorCode::WrongResourceKind: return "WrongResourceKind";
		case ErrorCode::UploadOutOfBounds: return "UploadOutOfBounds";
		case ErrorCode::DrawWithoutPipeline: return "DrawWithoutPipeline";
		case ErrorCode::DrawWithoutGeometry: return "DrawWithoutGeometry";
		case ErrorCode::DrawWithoutMaterial: return "DrawWithoutMaterial";
		case ErrorCode::DrawInvalidIndexRange: return "DrawInvalidIndexRange";
		case ErrorCode::DrawIndexTypeMismatch: return "DrawIndexTypeMismatch";
		case ErrorCode::DrawInvalidInstanceRange: return "DrawInvalidInstanceRange";
		case ErrorCode::ResolveInvalid: return "ResolveInvalid";
		case ErrorCode::CompositeInvalid: return "CompositeInvalid";
		case ErrorCode::UiBeforeComposite: return "UiBeforeComposite";
		case ErrorCode::CaptureInvalid: return "CaptureInvalid";
		case ErrorCode::PresentNotLast: return "PresentNotLast";
		case ErrorCode::InvalidSlice: return "InvalidSlice";
		case ErrorCode::EncodeMissingGeometry: return "EncodeMissingGeometry";
		case ErrorCode::NotSupported: return "NotSupported";
		case ErrorCode::WrongThread: return "WrongThread";
		case ErrorCode::OwnerShutdown: return "OwnerShutdown";
		case ErrorCode::NoContext: return "NoContext";
		case ErrorCode::InvalidConfig: return "InvalidConfig";
		case ErrorCode::ExecutionFailed: return "ExecutionFailed";
		case ErrorCode::DeviceIsolated: return "DeviceIsolated";
		case ErrorCode::GLError: return "GLError";
		case ErrorCode::AbortInvalid: return "AbortInvalid";
		default: return "Unknown";
		}
	}

	// -----------------------------------------------------------------------
	// RegistryView
	// -----------------------------------------------------------------------

	const ResourceInfo* RegistryView::find(Handle handle) const
	{
		if (!resources || !handle.valid() || handle.slot > resources->size()) return nullptr;
		const ResourceInfo& info = (*resources)[handle.slot - 1];
		if (info.handle.slot != handle.slot || info.handle.generation != handle.generation) return nullptr;
		return &info;
	}

	const VersionInfo* RegistryView::findVersion(Handle handle, Version version) const
	{
		const ResourceInfo* info = find(handle);
		if (info == nullptr) return nullptr;
		for (const VersionInfo& v : info->versions)
		{
			if (v.version == version) return &v;
		}
		return nullptr;
	}

	// -----------------------------------------------------------------------
	// ResourceRegistry internals
	// -----------------------------------------------------------------------

	ResourceRegistry::Slot* ResourceRegistry::findLive(Handle handle)
	{
		if (!handle.valid() || handle.slot > slots_.size()) return nullptr;
		Slot& slot = slots_[handle.slot - 1];
		if (!slot.live || slot.info.handle.generation != handle.generation) return nullptr;
		return &slot;
	}

	const ResourceRegistry::Slot* ResourceRegistry::findLive(Handle handle) const
	{
		if (!handle.valid() || handle.slot > slots_.size()) return nullptr;
		const Slot& slot = slots_[handle.slot - 1];
		if (!slot.live || slot.info.handle.generation != handle.generation) return nullptr;
		return &slot;
	}

	VersionInfo* ResourceRegistry::findVersion(Slot& slot, Version version)
	{
		for (VersionInfo& v : slot.info.versions)
		{
			if (v.version == version) return &v;
		}
		return nullptr;
	}

	const VersionInfo* ResourceRegistry::findVersion(const Slot& slot, Version version) const
	{
		for (const VersionInfo& v : slot.info.versions)
		{
			if (v.version == version) return &v;
		}
		return nullptr;
	}

	void ResourceRegistry::reclaimSlot(std::uint32_t slotIndex)
	{
		if (slotIndex >= slots_.size()) return;
		Slot& slot = slots_[slotIndex];
		if (!slot.live) return;
		slot.live = false;
		slot.generation = slot.info.handle.generation + 1; // next generation for this slot
		slot.info = ResourceInfo{};
		++reclaimedTotal_;
	}

	void ResourceRegistry::releaseLeaseInternal(Slot&, VersionInfo& version)
	{
		if (version.leases > 0) --version.leases;
		++leasesReleased_;
	}

	void ResourceRegistry::collectRetiredInternal()
	{
		for (std::uint32_t i = 0; i < slots_.size(); ++i)
		{
			Slot& slot = slots_[i];
			if (!slot.live || !slot.info.retiring) continue;
			bool anyLease = false;
			for (const VersionInfo& v : slot.info.versions)
			{
				if (v.leases != 0) { anyLease = true; break; }
			}
			if (anyLease || !isComplete(slot.info.retireLastUse)) continue;
			reclaimSlot(i);
		}
	}

	std::uint64_t ResourceRegistry::computeStateDigest() const
	{
		Hasher h;
		h.u64(slots_.size());
		for (const Slot& slot : slots_)
		{
			h.flag(slot.live);
			h.u32(slot.generation);
			h.u32(slot.info.handle.slot);
			h.u32(slot.info.handle.generation);
			h.u32(static_cast<std::uint32_t>(slot.info.kind));
			h.u32(static_cast<std::uint32_t>(slot.info.desc.format));
			h.u32(slot.info.desc.width);
			h.u32(slot.info.desc.height);
			h.u32(slot.info.desc.mips);
			h.u32(slot.info.desc.layers);
			h.u64(slot.info.desc.sizeBytes);
			h.u64(slot.info.desc.indexCount);
			h.u32(slot.info.desc.indexElementSize);
			h.u64(slot.info.desc.instanceCapacity);
			h.flag(slot.info.desc.colorAttachment);
			h.flag(slot.info.desc.depthAttachment);
			h.flag(slot.info.desc.sampled);
			h.u64(slot.info.currentVersion);
			h.flag(slot.info.retiring);
			h.u64(slot.info.retireLastUse);
			h.u64(slot.info.versions.size());
			for (const VersionInfo& v : slot.info.versions)
			{
				h.u64(v.version);
				h.u32(static_cast<std::uint32_t>(v.state));
				h.flag(v.initialized);
				h.u64(v.uploadCompletion);
				h.u32(v.leases);
				h.flag(v.retired);
				h.u64(v.retiredLastUse);
			}
		}
		h.u64(pages_.size());
		for (const Page& p : pages_)
		{
			h.flag(p.inUse);
			h.u64(p.completion);
			h.u64(p.bytesUsed);
			h.u64(p.sequence);
			h.u64(p.uploads.size());
			for (const UploadRecord& u : p.uploads)
			{
				h.u32(u.target.handle.slot);
				h.u32(u.target.handle.generation);
				h.u64(u.target.version);
				h.u64(u.targetOffset);
				h.u64(u.bytes);
				h.u32(u.blockIndex);
				h.u64(u.blockOffset);
			}
		}
		h.u64(liveSubmissions_.size());
		for (const LiveSubmission& s : liveSubmissions_)
		{
			h.u64(s.sequence);
			h.u64(s.completion);
			h.flag(s.hasPage);
			h.u32(s.page);
			h.u64(s.leases.size());
			for (const VersionLease& l : s.leases)
			{
				h.u32(l.handle.slot);
				h.u32(l.handle.generation);
				h.u64(l.version);
			}
			h.u64(s.uploadVersions.size());
			for (const VersionLease& l : s.uploadVersions)
			{
				h.u32(l.handle.slot);
				h.u32(l.handle.generation);
				h.u64(l.version);
			}
			h.u64(s.writes.size());
			for (const ResourceRef& w : s.writes)
			{
				h.u32(w.handle.slot);
				h.u32(w.handle.generation);
				h.u64(w.version);
			}
		}
		h.u64(completedPoint_);
		h.u64(nextCompletion_);
		h.u64(nextSubmissionSequence_);
		h.u64(nextPageSequence_);
		h.u64(pagesAcquiredTotal_);
		h.u64(pagesReleasedTotal_);
		h.u64(reclaimedTotal_);
		h.u64(submissionsStarted_);
		h.u64(submissionsCompleted_);
		h.u64(leasesAcquired_);
		h.u64(leasesReleased_);
		return h.h;
	}

	// -----------------------------------------------------------------------
	// Resources
	// -----------------------------------------------------------------------

	Result<Handle> ResourceRegistry::create(const ResourceDesc& desc, std::uint64_t initialBytes)
	{
		const std::uint32_t kindValue = static_cast<std::uint32_t>(desc.kind);
		if (kindValue > static_cast<std::uint32_t>(ResourceKind::Material))
		{
			return Result<Handle>::failure(ErrorCode::InvalidArgument, "resource kind");
		}
		if (desc.kind == ResourceKind::Buffer)
		{
			if (desc.sizeBytes == 0) return Result<Handle>::failure(ErrorCode::InvalidArgument, "buffer sizeBytes");
		}
		else if (desc.kind == ResourceKind::Texture)
		{
			if (desc.width == 0 || desc.height == 0) return Result<Handle>::failure(ErrorCode::InvalidArgument, "texture dimensions");
			if (desc.format == PixelFormat::Unknown) return Result<Handle>::failure(ErrorCode::InvalidArgument, "texture format");
			if (desc.mips == 0 || desc.layers == 0) return Result<Handle>::failure(ErrorCode::InvalidArgument, "texture mips/layers");
		}
		else if (desc.kind == ResourceKind::Geometry)
		{
			if (desc.indexElementSize != 2 && desc.indexElementSize != 4)
			{
				return Result<Handle>::failure(ErrorCode::InvalidArgument, "geometry indexElementSize");
			}
			if (desc.indexCount == 0) return Result<Handle>::failure(ErrorCode::InvalidArgument, "geometry indexCount");
		}
		if (initialBytes != 0 && initialBytes > resourceByteSize(desc))
		{
			return Result<Handle>::failure(ErrorCode::InvalidArgument, "initialBytes exceeds resource size");
		}

		std::uint32_t slotIndex = static_cast<std::uint32_t>(slots_.size());
		for (std::uint32_t i = 0; i < slots_.size(); ++i)
		{
			if (!slots_[i].live) { slotIndex = i; break; }
		}
		if (slotIndex == slots_.size())
		{
			if (slots_.size() >= kMaxSlots) return Result<Handle>::failure(ErrorCode::OutOfSlots, "resource slots exhausted");
			Slot fresh;
			fresh.live = false;
			fresh.generation = 1;
			slots_.push_back(fresh);
		}
		Slot& slot = slots_[slotIndex];
		if (slot.generation == 0) slot.generation = 1;
		slot.live = true;

		ResourceInfo info;
		info.handle = Handle{ slotIndex + 1, slot.generation };
		info.kind = desc.kind;
		info.desc = desc;
		info.currentVersion = 1;
		info.retiring = false;
		info.retireLastUse = 0;
		VersionInfo v;
		v.version = 1;
		v.state = VersionState::Ready;
		v.initialized = (initialBytes > 0) || (desc.kind != ResourceKind::Texture);
		info.versions.push_back(v);
		slot.info = info;
		return Result<Handle>::success(info.handle);
	}

	Result<Version> ResourceRegistry::newVersion(Handle handle)
	{
		Slot* slot = findLive(handle);
		if (slot == nullptr) return Result<Version>::failure(ErrorCode::StaleHandle, "unknown or stale handle");
		if (slot->info.retiring) return Result<Version>::failure(ErrorCode::ResourceRetiring, "resource is retiring");
		const VersionInfo* current = findVersion(*slot, slot->info.currentVersion);
		if (current == nullptr) return Result<Version>::failure(ErrorCode::StaleVersion, "current version missing");
		if (current->state == VersionState::PendingUpload || current->state == VersionState::Uploading)
		{
			return Result<Version>::failure(ErrorCode::VersionUploadInFlight, "current version still awaits its upload");
		}
		VersionInfo next;
		next.version = slot->info.currentVersion + 1;
		next.state = VersionState::PendingUpload;
		next.initialized = false;
		slot->info.versions.push_back(next);
		slot->info.currentVersion = next.version;
		return Result<Version>::success(next.version);
	}

	Status ResourceRegistry::retire(Handle handle, Completion lastUse)
	{
		Slot* slot = findLive(handle);
		if (slot == nullptr) return Status::failure(ErrorCode::StaleHandle, "unknown or stale handle");
		if (slot->info.retiring) return Status::failure(ErrorCode::AlreadyRetired, "resource already retiring");
		slot->info.retiring = true;
		slot->info.retireLastUse = lastUse;
		collectRetiredInternal();
		return Status::success();
	}

	std::uint32_t ResourceRegistry::collectRetired()
	{
		const std::uint64_t before = reclaimedTotal_;
		collectRetiredInternal();
		return static_cast<std::uint32_t>(reclaimedTotal_ - before);
	}

	// -----------------------------------------------------------------------
	// Leases
	// -----------------------------------------------------------------------

	Status ResourceRegistry::acquireLease(Handle handle, Version version)
	{
		Slot* slot = findLive(handle);
		if (slot == nullptr) return Status::failure(ErrorCode::StaleHandle, "unknown or stale handle");
		if (slot->info.retiring) return Status::failure(ErrorCode::ResourceRetiring, "resource is retiring");
		VersionInfo* v = findVersion(*slot, version);
		if (v == nullptr || v->retired || v->state == VersionState::Retired)
		{
			return Status::failure(ErrorCode::StaleVersion, "version does not exist or is retired");
		}
		if (v->state == VersionState::PendingUpload)
		{
			return Status::failure(ErrorCode::VersionNotReady, "version awaits its upload");
		}
		// Ready, or Uploading: the latter is leased only by the submitting frame
		// that owns the in-flight upload page (validate() enforces that rule).
		++v->leases;
		++leasesAcquired_;
		return Status::success();
	}

	Status ResourceRegistry::releaseLease(Handle handle, Version version)
	{
		Slot* slot = findLive(handle);
		if (slot == nullptr) return Status::failure(ErrorCode::StaleHandle, "unknown or stale handle");
		VersionInfo* v = findVersion(*slot, version);
		if (v == nullptr) return Status::failure(ErrorCode::StaleVersion, "version does not exist");
		if (v->leases == 0) return Status::failure(ErrorCode::InvalidArgument, "lease underflow");
		releaseLeaseInternal(*slot, *v);
		collectRetiredInternal();
		return Status::success();
	}

	// -----------------------------------------------------------------------
	// Completion
	// -----------------------------------------------------------------------

	Completion ResourceRegistry::allocateCompletion()
	{
		return ++nextCompletion_;
	}

	bool ResourceRegistry::isComplete(Completion point) const
	{
		return point == kImmediateCompletion || point <= completedPoint_;
	}

	Status ResourceRegistry::signalCompletion(Completion point)
	{
		if (point == 0 || point <= completedPoint_)
		{
			return Status::failure(ErrorCode::CompletionNotAdvancing, "completion point is not after the last signaled point");
		}
		completedPoint_ = point;

		// Complete every live submission whose point is now covered. Completion
		// markers are independent of CPU consumption: a Submission returned by
		// beginSubmission keeps its leases and page until its marker is signaled.
		for (std::size_t i = 0; i < liveSubmissions_.size();)
		{
			LiveSubmission& sub = liveSubmissions_[i];
			if (sub.completion > point) { ++i; continue; }

			for (const ResourceRef& w : sub.writes)
			{
				if (Slot* slot = findLive(w.handle))
				{
					if (VersionInfo* v = findVersion(*slot, w.version)) v->initialized = true;
				}
			}
			for (const VersionLease& l : sub.uploadVersions)
			{
				if (Slot* slot = findLive(l.handle))
				{
					if (VersionInfo* v = findVersion(*slot, l.version))
					{
						if (v->state == VersionState::Uploading && v->uploadCompletion <= point)
						{
							v->state = VersionState::Ready;
							v->initialized = true;
						}
					}
				}
			}
			for (const VersionLease& l : sub.leases)
			{
				if (Slot* slot = findLive(l.handle))
				{
					if (VersionInfo* v = findVersion(*slot, l.version)) releaseLeaseInternal(*slot, *v);
				}
			}
			++submissionsCompleted_;
			liveSubmissions_.erase(liveSubmissions_.begin() + static_cast<std::ptrdiff_t>(i));
		}

		// Upload pages are bound to completion points, not to submission
		// records: a page is released as soon as the marker bound to it is
		// covered, whether it came from beginSubmission() or from a direct
		// acquireUploadPage() call.
		for (Page& page : pages_)
		{
			if (page.inUse && page.completion <= point)
			{
				page.inUse = false;
				page.completion = 0;
				page.bytesUsed = 0;
				page.sequence = 0;
				page.uploads.clear();
				++pagesReleasedTotal_;
			}
		}

		collectRetiredInternal();
		return Status::success();
	}

	// -----------------------------------------------------------------------
	// Upload pages
	// -----------------------------------------------------------------------

	Result<PageTicket> ResourceRegistry::acquireUploadPage(const std::vector<UploadRecord>& uploads, Completion completion)
	{
		if (uploads.empty()) return Result<PageTicket>::failure(ErrorCode::InvalidArgument, "no uploads");
		std::uint64_t total = 0;
		for (const UploadRecord& u : uploads)
		{
			if (u.bytes == 0) return Result<PageTicket>::failure(ErrorCode::InvalidArgument, "zero-byte upload");
			// Overflow-safe: |total| is always <= kUploadPageBytes here, so
			// comparing against the remaining capacity rejects any single slice
			// larger than the page as well (16 MiB exactly is accepted, 16 MiB + 1
			// is rejected with no state change).
			if (u.bytes > kUploadPageBytes - total)
			{
				return Result<PageTicket>::failure(ErrorCode::PageCapacityExceeded, "uploads exceed one 16 MiB page");
			}
			total += u.bytes;
		}
		std::uint32_t pageIndex = kUploadPageCount;
		for (std::uint32_t i = 0; i < kUploadPageCount; ++i)
		{
			if (!pages_[i].inUse) { pageIndex = i; break; }
		}
		if (pageIndex == kUploadPageCount)
		{
			return Result<PageTicket>::failure(ErrorCode::PageBusy, "all 3 upload pages are in use");
		}

		// Re-check every upload target before touching any state: the registry
		// refuses a page (with no partial write) if any slice is invalid.
		for (const UploadRecord& u : uploads)
		{
			Slot* slot = findLive(u.target.handle);
			if (slot == nullptr) return Result<PageTicket>::failure(ErrorCode::StaleHandle, "upload target handle");
			if (slot->info.retiring) return Result<PageTicket>::failure(ErrorCode::ResourceRetiring, "upload target is retiring");
			VersionInfo* v = findVersion(*slot, u.target.version);
			if (v == nullptr || v->state == VersionState::Retired) return Result<PageTicket>::failure(ErrorCode::StaleVersion, "upload target version");
			if (v->state == VersionState::Uploading) return Result<PageTicket>::failure(ErrorCode::VersionUploadInFlight, "upload target version has an upload in flight");
			if (v->state != VersionState::PendingUpload) return Result<PageTicket>::failure(ErrorCode::VersionNotWritable, "upload target version is not pending upload");
			const std::uint64_t size = resourceByteSize(slot->info.desc);
			if (u.bytes > size || u.targetOffset > size - u.bytes)
			{
				return Result<PageTicket>::failure(ErrorCode::UploadOutOfBounds, "upload slice exceeds target size");
			}
		}

		// completion == 0 (kImmediateCompletion): bind the page to the next
		// allocated completion point. Allocation happens only after every check
		// above passed, so a refused page leaves the registry state untouched.
		if (completion == 0) completion = allocateCompletion();
		Page& page = pages_[pageIndex];
		page.inUse = true;
		page.completion = completion;
		page.bytesUsed = total;
		page.sequence = ++nextPageSequence_;
		page.uploads = uploads;
		++pagesAcquiredTotal_;
		return Result<PageTicket>::success(PageTicket{ pageIndex, page.sequence, completion });
	}

	void ResourceRegistry::abortUploadPage(PageTicket ticket)
	{
		if (ticket.page >= pages_.size()) return;
		Page& page = pages_[ticket.page];
		if (!page.inUse || page.sequence != ticket.sequence) return;
		page = Page{};
	}

	PageInfo ResourceRegistry::pageInfo(std::uint32_t page) const
	{
		PageInfo info;
		info.index = page;
		if (page >= pages_.size()) return info;
		const Page& p = pages_[page];
		info.inUse = p.inUse;
		info.completion = p.completion;
		info.bytesUsed = p.bytesUsed;
		info.sequence = p.sequence;
		info.uploads = p.uploads;
		return info;
	}

	// -----------------------------------------------------------------------
	// Executor bookkeeping
	// -----------------------------------------------------------------------

	Status ResourceRegistry::beginVersionUpload(Handle handle, Version version, Completion completion)
	{
		Slot* slot = findLive(handle);
		if (slot == nullptr) return Status::failure(ErrorCode::StaleHandle, "unknown or stale handle");
		if (slot->info.retiring) return Status::failure(ErrorCode::ResourceRetiring, "resource is retiring");
		VersionInfo* v = findVersion(*slot, version);
		if (v == nullptr || v->state == VersionState::Retired) return Status::failure(ErrorCode::StaleVersion, "version does not exist or is retired");
		if (v->state == VersionState::Uploading) return Status::failure(ErrorCode::VersionUploadInFlight, "version already has an upload in flight");
		if (v->state != VersionState::PendingUpload) return Status::failure(ErrorCode::VersionNotWritable, "version is not pending upload");
		v->state = VersionState::Uploading;
		v->uploadCompletion = completion;
		return Status::success();
	}

	Status ResourceRegistry::abortVersionUpload(Handle handle, Version version)
	{
		Slot* slot = findLive(handle);
		if (slot == nullptr) return Status::failure(ErrorCode::StaleHandle, "unknown or stale handle");
		VersionInfo* v = findVersion(*slot, version);
		if (v == nullptr) return Status::failure(ErrorCode::StaleVersion, "version does not exist");
		if (v->state == VersionState::PendingUpload) return Status::success();
		if (v->state != VersionState::Uploading) return Status::failure(ErrorCode::InvalidArgument, "version is not uploading");
		v->state = VersionState::PendingUpload;
		v->uploadCompletion = 0;
		return Status::success();
	}

	Status ResourceRegistry::markInitialized(ResourceRef ref)
	{
		Slot* slot = findLive(ref.handle);
		if (slot == nullptr) return Status::failure(ErrorCode::StaleHandle, "unknown or stale handle");
		if (slot->info.retiring) return Status::failure(ErrorCode::ResourceRetiring, "resource is retiring");
		VersionInfo* v = findVersion(*slot, ref.version);
		if (v == nullptr || v->state == VersionState::Retired) return Status::failure(ErrorCode::StaleVersion, "version does not exist or is retired");
		v->initialized = true;
		return Status::success();
	}

	Result<std::uint64_t> ResourceRegistry::registerSubmission(SubmissionRecord record)
	{
		if (record.completion == 0) return Result<std::uint64_t>::failure(ErrorCode::InvalidArgument, "submission completion");
		if (record.hasPage)
		{
			if (record.page >= pages_.size()) return Result<std::uint64_t>::failure(ErrorCode::InvalidArgument, "submission page");
			if (!pages_[record.page].inUse || pages_[record.page].completion != record.completion)
			{
				return Result<std::uint64_t>::failure(ErrorCode::InvalidArgument, "submission page is not bound to its completion");
			}
		}
		LiveSubmission live;
		live.sequence = record.sequence == 0 ? ++nextSubmissionSequence_ : record.sequence;
		live.completion = record.completion;
		live.hasPage = record.hasPage;
		live.page = record.page;
		live.leases = std::move(record.leases);
		live.uploadVersions = std::move(record.uploadVersions);
		live.writes = std::move(record.writes);
		const std::uint64_t sequence = live.sequence;
		liveSubmissions_.push_back(std::move(live));
		++submissionsStarted_;
		return Result<std::uint64_t>::success(sequence);
	}

	Status ResourceRegistry::abortSubmission(std::uint64_t sequence)
	{
		for (std::size_t i = 0; i < liveSubmissions_.size(); ++i)
		{
			if (liveSubmissions_[i].sequence != sequence) continue;
			LiveSubmission& live = liveSubmissions_[i];

			// Uploading versions go back to PendingUpload. Never promoted to
			// Ready and never marked initialized (the bytes may be partial).
			for (const VersionLease& lease : live.uploadVersions)
			{
				Slot* slot = findLive(lease.handle);
				if (slot == nullptr) continue;
				VersionInfo* v = findVersion(*slot, lease.version);
				if (v == nullptr || v->state != VersionState::Uploading) continue;
				v->state = VersionState::PendingUpload;
				v->uploadCompletion = 0;
			}

			// Leases are released exactly like a completed submission.
			for (const VersionLease& lease : live.leases)
			{
				Slot* slot = findLive(lease.handle);
				if (slot == nullptr) continue;
				if (VersionInfo* v = findVersion(*slot, lease.version)) releaseLeaseInternal(*slot, *v);
			}

			// Free the upload page this submission reserved, if any.
			if (live.hasPage && live.page < pages_.size())
			{
				Page& page = pages_[live.page];
				if (page.inUse && page.completion == live.completion)
				{
					page.inUse = false;
					page.completion = 0;
					page.bytesUsed = 0;
					page.sequence = 0;
					page.uploads.clear();
					++pagesReleasedTotal_;
				}
			}

			liveSubmissions_.erase(liveSubmissions_.begin() + static_cast<std::ptrdiff_t>(i));
			++submissionsCompleted_;
			collectRetiredInternal();
			return Status::success();
		}
		return Status::failure(ErrorCode::AbortInvalid, "submission is not live");
	}

	// -----------------------------------------------------------------------
	// Views
	// -----------------------------------------------------------------------

	RegistryView ResourceRegistry::view() const
	{
		const std::uint64_t digest = stateDigest();
		if (!viewValid_ || viewDigest_ != digest || !viewStorage_ || viewStorage_->size() != slots_.size())
		{
			auto storage = std::make_shared<std::vector<ResourceInfo>>(slots_.size());
			for (std::size_t i = 0; i < slots_.size(); ++i)
			{
				if (slots_[i].live) (*storage)[i] = slots_[i].info;
				else (*storage)[i] = ResourceInfo{};
			}
			viewStorage_ = std::move(storage);
			viewDigest_ = digest;
			viewValid_ = true;
		}
		RegistryView v;
		v.resources = viewStorage_;
		v.stateDigest = digest;
		return v;
	}

	std::uint64_t ResourceRegistry::stateDigest() const
	{
		return computeStateDigest();
	}

	RegistryStats ResourceRegistry::stats() const
	{
		RegistryStats s;
		for (const Slot& slot : slots_)
		{
			if (slot.live)
			{
				++s.liveResources;
				if (slot.info.retiring) ++s.retiringResources;
			}
			else
			{
				++s.freeSlots;
			}
		}
		for (const Page& p : pages_) if (p.inUse) ++s.pagesInUse;
		s.pagesAcquiredTotal = pagesAcquiredTotal_;
		s.pagesReleasedTotal = pagesReleasedTotal_;
		s.reclaimedTotal = reclaimedTotal_;
		s.submissionsStarted = submissionsStarted_;
		s.submissionsCompleted = submissionsCompleted_;
		s.leasesAcquired = leasesAcquired_;
		s.leasesReleased = leasesReleased_;
		s.liveSubmissions = static_cast<std::uint32_t>(liveSubmissions_.size());
		return s;
	}
}
