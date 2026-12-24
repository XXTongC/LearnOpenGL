#include "RuntimeRhiVerification.h"

#include "renderer/rhi/Commands.h"
#include "renderer/rhi/ResourceRegistry.h"

#include <cstdint>
#include <exception>
#include <iostream>
#include <limits>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

// M5 / T12-T13: pure-CPU RHI verification.
//
// Every sub-assertion drives the real GL_RHI::validate / GL_RHI::beginSubmission
// / GL_RHI::ResourceRegistry contract on synthetic command tables. No GL, no
// window, no GPU: the module can run before any engine startup. The output is
// machine-readable evidence consumed by tools/rhi_evidence.psm1:
//
//   FrameRhiSubcheck id=T12 sub=<name> passed=yes|no observed=<...>
//   FrameCheck id=T12 case=rhi/invalid execution=single passed=yes|no
//
// T12 (case=rhi/invalid) is the command-table validation contract: the valid
// table's exact counts, a valid beginSubmission with leases/pages, and every
// rejection path (uninitialized read, pending version, attachment conflict and
// mismatch, stale handle/version, upload bounds/slice/state, index/instance
// overflow, missing bindings, pass rules, top-level ordering, capture rules)
// with zero side effects on the registry. T13 (case=rhi/retire) is the resource
// registry's injected completion clock: three busy upload pages, page reuse
// only after completion, the exact 16 MiB page limit and +1 rejection without
// partial writes, retirement delayed until the last lease and the last-use
// marker, single reclaim, generation growth and the retire-full scenario.
namespace
{
	using namespace GL_RHI;

	// ---- reporting ----

	template <typename... Args>
	std::string text(Args&&... args)
	{
		std::ostringstream out;
		(out << ... << args);
		return out.str();
	}

	std::string sanitizeObserved(const std::string& raw)
	{
		std::string clean;
		clean.reserve(raw.size());
		for (const char ch : raw)
		{
			const unsigned char value = static_cast<unsigned char>(ch);
			clean.push_back(value <= 0x20 || value == 0x7F ? '_' : ch);
		}
		if (clean.empty()) return "-";
		if (clean.size() > 360) return clean.substr(0, 360) + "...";
		return clean;
	}

	struct SubcheckLog
	{
		std::string caseId;
		bool allPassed{ true };
		int count{ 0 };

		bool add(const char* name, bool passed, const std::string& observed)
		{
			std::cout << "FrameRhiSubcheck id=" << caseId << " sub=" << name << " passed=" << (passed ? "yes" : "no")
				<< " observed=" << sanitizeObserved(observed) << std::endl;
			++count;
			allPassed = allPassed && passed;
			return passed;
		}
	};

	void emitFrameCheck(const SubcheckLog& log, const char* checkCase)
	{
		const bool passed = log.count > 0 && log.allPassed;
		std::cout << "FrameCheck id=" << log.caseId << " case=" << checkCase << " execution=single passed="
			<< (passed ? "yes" : "no") << std::endl;
	}

	// ---- shared helpers ----

	constexpr Id kFrameId = 0x1001;
	constexpr Id kViewA = 0x2001;
	constexpr Id kViewB = 0x2002;
	constexpr RectI kFullRegion{ 0, 0, 64, 64 };

	template <typename T>
	std::uint32_t push(Commands& commands, T&& payload)
	{
		commands.list.emplace_back(std::forward<T>(payload));
		return static_cast<std::uint32_t>(commands.list.size() - 1);
	}

	ResourceRef makeRef(const Handle& handle, Version version = 1)
	{
		return ResourceRef{ handle, version };
	}

	ResourceRef createTexture(ResourceRegistry& registry, PixelFormat format, std::uint32_t width, std::uint32_t height,
		bool colorAttachment, bool depthAttachment, bool sampled, std::uint64_t initialBytes = 0)
	{
		ResourceDesc desc;
		desc.kind = ResourceKind::Texture;
		desc.format = format;
		desc.width = width;
		desc.height = height;
		desc.colorAttachment = colorAttachment;
		desc.depthAttachment = depthAttachment;
		desc.sampled = sampled;
		const Result<Handle> handle = registry.create(desc, initialBytes);
		return handle.ok ? ResourceRef{ handle.value, 1 } : ResourceRef{};
	}

	ResourceRef createBuffer(ResourceRegistry& registry, std::uint64_t sizeBytes)
	{
		ResourceDesc desc;
		desc.kind = ResourceKind::Buffer;
		desc.sizeBytes = sizeBytes;
		const Result<Handle> handle = registry.create(desc);
		return handle.ok ? ResourceRef{ handle.value, 1 } : ResourceRef{};
	}

	ResourceRef createSimple(ResourceRegistry& registry, ResourceKind kind)
	{
		ResourceDesc desc;
		desc.kind = kind;
		const Result<Handle> handle = registry.create(desc);
		return handle.ok ? ResourceRef{ handle.value, 1 } : ResourceRef{};
	}

	ResourceRef createGeometry(ResourceRegistry& registry, std::uint64_t indexCount, std::uint8_t indexElementSize, std::uint64_t instanceCapacity)
	{
		ResourceDesc desc;
		desc.kind = ResourceKind::Geometry;
		desc.indexCount = indexCount;
		desc.indexElementSize = indexElementSize;
		desc.instanceCapacity = instanceCapacity;
		const Result<Handle> handle = registry.create(desc);
		return handle.ok ? ResourceRef{ handle.value, 1 } : ResourceRef{};
	}

	BeginPassCmd makePass(PassId pass, Id viewId, std::vector<ResourceRef> colors, ResourceRef depth)
	{
		BeginPassCmd cmd;
		cmd.pass = pass;
		cmd.viewId = viewId;
		cmd.viewport = Viewport{ 0, 0, 64, 64 };
		cmd.colors = std::move(colors);
		cmd.depth = depth;
		cmd.clear.flags = ClearFlags::Color | ClearFlags::Depth;
		cmd.clear.color = { 0.1f, 0.2f, 0.3f, 1.0f };
		cmd.clear.depth = 1.0f;
		return cmd;
	}

	bool sameStats(const RegistryStats& a, const RegistryStats& b)
	{
		return a.liveResources == b.liveResources && a.retiringResources == b.retiringResources
			&& a.freeSlots == b.freeSlots && a.pagesInUse == b.pagesInUse
			&& a.pagesAcquiredTotal == b.pagesAcquiredTotal && a.pagesReleasedTotal == b.pagesReleasedTotal
			&& a.reclaimedTotal == b.reclaimedTotal && a.submissionsStarted == b.submissionsStarted
			&& a.submissionsCompleted == b.submissionsCompleted && a.leasesAcquired == b.leasesAcquired
			&& a.leasesReleased == b.leasesReleased && a.liveSubmissions == b.liveSubmissions;
	}

	bool sameReport(const ValidationReport& a, const ValidationReport& b)
	{
		if (a.ok != b.ok || a.commandsAccepted != b.commandsAccepted || a.passCount != b.passCount
			|| a.drawCount != b.drawCount || a.drawSkipped != b.drawSkipped || a.instanceDrawCount != b.instanceDrawCount
			|| a.uploadCount != b.uploadCount || a.uploadBytes != b.uploadBytes || a.resolveCount != b.resolveCount
			|| a.compositeCount != b.compositeCount || a.uiCount != b.uiCount || a.captureCount != b.captureCount
			|| a.presentCount != b.presentCount || a.constantsCount != b.constantsCount || a.skips.size() != b.skips.size())
		{
			return false;
		}
		for (std::size_t i = 0; i < a.skips.size(); ++i)
		{
			if (a.skips[i].commandIndex != b.skips[i].commandIndex || a.skips[i].reason != b.skips[i].reason
				|| a.skips[i].pass != b.skips[i].pass || a.skips[i].viewId != b.skips[i].viewId)
			{
				return false;
			}
		}
		return true;
	}

	bool samePageInfo(const PageInfo& a, const PageInfo& b)
	{
		if (a.index != b.index || a.inUse != b.inUse || a.completion != b.completion || a.bytesUsed != b.bytesUsed
			|| a.sequence != b.sequence || a.uploads.size() != b.uploads.size())
		{
			return false;
		}
		for (std::size_t i = 0; i < a.uploads.size(); ++i)
		{
			const UploadRecord& x = a.uploads[i];
			const UploadRecord& y = b.uploads[i];
			if (x.target != y.target || x.targetOffset != y.targetOffset || x.bytes != y.bytes
				|| x.blockIndex != y.blockIndex || x.blockOffset != y.blockOffset)
			{
				return false;
			}
		}
		return true;
	}

	std::vector<PageInfo> snapshotPages(const ResourceRegistry& registry)
	{
		std::vector<PageInfo> pages;
		for (std::uint32_t i = 0; i < registry.pageCount(); ++i)
		{
			pages.push_back(registry.pageInfo(i));
		}
		return pages;
	}

	bool samePages(const std::vector<PageInfo>& a, const std::vector<PageInfo>& b)
	{
		if (a.size() != b.size()) return false;
		for (std::size_t i = 0; i < a.size(); ++i)
		{
			if (!samePageInfo(a[i], b[i])) return false;
		}
		return true;
	}

	// ---- T12: command validation ----

	struct T12Fixture
	{
		ResourceRegistry registry;
		ResourceRef sceneColor;
		ResourceRef sceneColorMs;
		ResourceRef depth;
		ResourceRef resolveTarget;
		ResourceRef compositeTarget;
		ResourceRef pipeline;
		ResourceRef material;
		ResourceRef geometry;
		ResourceRef geometryInstanced;
		ResourceRef constants;
		ResourceRef uploadBuffer;
		ResourceRef uninitTexture;
		ResourceRef pendingTexture;
		bool ok{ false };
	};

	T12Fixture makeT12Fixture()
	{
		T12Fixture f;
		f.sceneColor = createTexture(f.registry, PixelFormat::RGBA16F, 64, 64, true, false, true);
		f.sceneColorMs = createTexture(f.registry, PixelFormat::RGBA16F, 64, 64, true, false, true);
		f.depth = createTexture(f.registry, PixelFormat::Depth24, 64, 64, false, true, false);
		f.resolveTarget = createTexture(f.registry, PixelFormat::RGBA16F, 64, 64, true, false, true);
		f.compositeTarget = createTexture(f.registry, PixelFormat::RGBA8, 64, 64, true, false, true);
		f.pipeline = createSimple(f.registry, ResourceKind::Pipeline);
		f.material = createSimple(f.registry, ResourceKind::Material);
		f.geometry = createGeometry(f.registry, 12, 4, 0);
		f.geometryInstanced = createGeometry(f.registry, 12, 4, 8);
		f.constants = createBuffer(f.registry, 64);
		f.uploadBuffer = createBuffer(f.registry, 64);
		f.uninitTexture = createTexture(f.registry, PixelFormat::RGBA16F, 64, 64, true, false, true);
		f.pendingTexture = createTexture(f.registry, PixelFormat::RGBA16F, 64, 64, true, false, true);
		bool ok = f.sceneColor.valid() && f.sceneColorMs.valid() && f.depth.valid() && f.resolveTarget.valid()
			&& f.compositeTarget.valid() && f.pipeline.valid() && f.material.valid() && f.geometry.valid()
			&& f.geometryInstanced.valid() && f.constants.valid() && f.uploadBuffer.valid() && f.uninitTexture.valid()
			&& f.pendingTexture.valid();
		if (ok)
		{
			const Result<Version> uploadVersion = f.registry.newVersion(f.uploadBuffer.handle);
			if (uploadVersion.ok) f.uploadBuffer.version = uploadVersion.value; else ok = false;
			const Result<Version> pendingVersion = f.registry.newVersion(f.pendingTexture.handle);
			if (pendingVersion.ok) f.pendingTexture.version = pendingVersion.value; else ok = false;
		}
		f.ok = ok;
		return f;
	}

	// A valid two-view table: pass 1 (MSAA color + depth, instanced draw plus a
	// zero-instance draw that is skipped), pass 2 (single-sample color + depth),
	// one upload, resolve, composite, two UI states, an AfterUi capture and the
	// final present. 21 commands, 2 passes, 2 draws, 1 skipped.
	Commands makeValidPrefix(const T12Fixture& f)
	{
		Commands commands;
		commands.frameId = kFrameId;
		commands.sceneEpoch = 1;
		commands.frameDigest = 0x5EED;
		commands.blocks.push_back(ByteBlock(64, std::byte{ 0x5A }));

		push(commands, makePass(1, kViewA, { f.sceneColorMs }, f.depth));
		push(commands, BindPipelineCmd{ f.pipeline });
		push(commands, BindGeometryCmd{ f.geometryInstanced });
		push(commands, BindMaterialCmd{ f.material });
		push(commands, BindConstantsCmd{ f.constants, 0, 0, 64 });
		push(commands, DrawCmd{ IndexType::UInt32, 0, 12, 0, 4, PrimitiveTopology::TriangleList });
		push(commands, DrawCmd{ IndexType::UInt32, 0, 12, 0, 0, PrimitiveTopology::TriangleList });
		push(commands, EndPassCmd{ 1 });

		push(commands, makePass(2, kViewB, { f.sceneColor }, f.depth));
		push(commands, BindPipelineCmd{ f.pipeline });
		push(commands, BindGeometryCmd{ f.geometry });
		push(commands, BindMaterialCmd{ f.material });
		push(commands, DrawCmd{ IndexType::UInt32, 0, 12, 0, 1, PrimitiveTopology::TriangleList });
		push(commands, EndPassCmd{ 2 });

		UploadCmd upload;
		upload.target = f.uploadBuffer;
		upload.targetOffset = 0;
		upload.bytes = 64;
		upload.blockIndex = 0;
		upload.blockOffset = 0;
		push(commands, upload);

		push(commands, ResolveCmd{ f.sceneColorMs, f.resolveTarget, 4, kFullRegion });
		push(commands, CompositeCmd{ f.resolveTarget, f.compositeTarget, 1, kFullRegion });
		push(commands, UiStateCmd{ kViewA, true, kFullRegion });
		push(commands, UiStateCmd{ kViewB, false, kFullRegion });
		push(commands, CaptureCmd{ kFrameId, f.compositeTarget, CaptureStage::AfterUi, kFullRegion });
		return commands;
	}

	Commands makeValidTable(const T12Fixture& f)
	{
		Commands commands = makeValidPrefix(f);
		push(commands, PresentCmd{ kViewA });
		return commands;
	}

	Commands makePassOnlyTable(const T12Fixture& f)
	{
		Commands c;
		c.frameId = kFrameId;
		push(c, makePass(1, kViewA, { f.sceneColorMs }, f.depth));
		push(c, EndPassCmd{ 1 });
		return c;
	}

	Commands makeDrawTable(const T12Fixture& f, const ResourceRef& geometry, const DrawCmd& draw)
	{
		Commands c;
		c.frameId = kFrameId;
		push(c, makePass(1, kViewA, { f.sceneColorMs }, f.depth));
		push(c, BindPipelineCmd{ f.pipeline });
		push(c, BindGeometryCmd{ geometry });
		push(c, BindMaterialCmd{ f.material });
		push(c, draw);
		push(c, EndPassCmd{ 1 });
		return c;
	}

	struct InvalidOutcome
	{
		bool validateFailed{ false };
		bool codeMatched{ false };
		bool indexMatched{ false };
		bool beginFailed{ false };
		bool beginCodeMatched{ false };
		bool beginIndexMatched{ false };
		bool validatePure{ false };
		bool beginNoStateChange{ false };
		std::string observed;

		bool allOk() const
		{
			return validateFailed && codeMatched && indexMatched && beginFailed && beginCodeMatched
				&& beginIndexMatched && validatePure && beginNoStateChange;
		}
	};

	// An invalid table must be rejected by validate() at the expected command
	// index with the expected code, rejected identically by beginSubmission(),
	// and must leave the registry digest and every stat untouched.
	InvalidOutcome expectInvalid(ResourceRegistry& registry, const Commands& commands, ErrorCode expectedCode, std::uint32_t expectedIndex)
	{
		InvalidOutcome outcome;
		const std::uint64_t digestBefore = registry.stateDigest();
		const RegistryStats statsBefore = registry.stats();
		ValidationReport report;
		const Status valid = validate(commands, registry.view(), &report);
		outcome.validateFailed = !valid.ok;
		outcome.codeMatched = valid.code == expectedCode;
		outcome.indexMatched = valid.commandIndex == expectedIndex;
		outcome.validatePure = registry.stateDigest() == digestBefore && sameStats(registry.stats(), statsBefore);
		const Result<Submission> submission = beginSubmission(commands, registry);
		outcome.beginFailed = !submission.ok;
		outcome.beginCodeMatched = submission.code == expectedCode;
		outcome.beginIndexMatched = submission.commandIndex == expectedIndex;
		outcome.beginNoStateChange = registry.stateDigest() == digestBefore && sameStats(registry.stats(), statsBefore);
		outcome.observed = text("code=", errorCodeName(valid.code), ",index=", valid.commandIndex, ",begin=",
			errorCodeName(submission.code), "@", submission.commandIndex, ",pure=", outcome.validatePure ? 1 : 0,
			",state=", outcome.beginNoStateChange ? 1 : 0);
		return outcome;
	}

	void runT12(SubcheckLog& log)
	{
		// ---- valid table: exact counts, deterministic, pure ----
		{
			T12Fixture f = makeT12Fixture();
			const Commands commands = makeValidTable(f);
			const RegistryView view = f.registry.view();
			const std::uint64_t digestBefore = f.registry.stateDigest();
			const RegistryStats statsBefore = f.registry.stats();
			ValidationReport first;
			ValidationReport second;
			const Status s1 = validate(commands, view, &first);
			const Status s2 = validate(commands, view, &second);
			const bool pure = f.registry.stateDigest() == digestBefore && sameStats(f.registry.stats(), statsBefore);
			const bool counts = first.ok && first.commandsAccepted == 21 && first.passCount == 2 && first.drawCount == 2
				&& first.drawSkipped == 1 && first.instanceDrawCount == 1 && first.uploadCount == 1 && first.uploadBytes == 64
				&& first.resolveCount == 1 && first.compositeCount == 1 && first.uiCount == 2 && first.captureCount == 1
				&& first.presentCount == 1 && first.constantsCount == 1 && first.skips.size() == 1
				&& first.skips[0].commandIndex == 6 && first.skips[0].reason == SkipReason::ZeroInstances
				&& first.skips[0].pass == 1 && first.skips[0].viewId == kViewA;
			const bool ok = f.ok && s1.ok && s2.ok && pure && counts && sameReport(first, second);
			log.add("valid-table", ok, text("ok=", s1.ok ? 1 : 0, ",commands=", first.commandsAccepted, ",passes=", first.passCount,
				",draws=", first.drawCount, ",skipped=", first.drawSkipped, ",instanced=", first.instanceDrawCount,
				",uploads=", first.uploadCount, ",uploadBytes=", first.uploadBytes, ",resolves=", first.resolveCount,
				",composites=", first.compositeCount, ",ui=", first.uiCount, ",captures=", first.captureCount,
				",presents=", first.presentCount, ",constants=", first.constantsCount, ",skips=", first.skips.size(),
				",pure=", pure ? 1 : 0, ",deterministic=", sameReport(first, second) ? 1 : 0));
		}

		// ---- valid beginSubmission: page, leases, completion, signal ----
		{
			T12Fixture f = makeT12Fixture();
			const Commands commands = makeValidTable(f);
			const Result<Submission> started = beginSubmission(commands, f.registry);
			bool ok = f.ok && started.ok;
			std::string detail;
			if (started.ok)
			{
				const Submission& sub = started.value;
				const RegistryStats afterStart = f.registry.stats();
				const RegistryView view = f.registry.view();
				const VersionInfo* uploadInfo = view.findVersion(f.uploadBuffer.handle, f.uploadBuffer.version);
				const VersionInfo* colorMsInfo = view.findVersion(f.sceneColorMs.handle, 1);
				const VersionInfo* resolveInfo = view.findVersion(f.resolveTarget.handle, 1);
				const VersionInfo* compositeInfo = view.findVersion(f.compositeTarget.handle, 1);
				const PageInfo page = f.registry.pageInfo(0);
				const bool startOk = sub.sequence == 1 && sub.hasPage && sub.page == 0 && sub.uploadBytes == 64
					&& sub.completion == 1 && sub.leases.size() == 11 && sub.uploads.size() == 1
					&& afterStart.pagesInUse == 1 && afterStart.pagesAcquiredTotal == 1 && afterStart.submissionsStarted == 1
					&& afterStart.liveSubmissions == 1 && afterStart.leasesAcquired == 11
					&& page.inUse && page.completion == 1 && page.bytesUsed == 64 && page.sequence == 1 && page.uploads.size() == 1
					&& page.uploads[0].bytes == 64 && page.uploads[0].target == f.uploadBuffer
					&& uploadInfo != nullptr && uploadInfo->state == VersionState::Uploading && uploadInfo->uploadCompletion == 1
					&& colorMsInfo != nullptr && !colorMsInfo->initialized && resolveInfo != nullptr && !resolveInfo->initialized
					&& compositeInfo != nullptr && !compositeInfo->initialized;
				const Status signaled = f.registry.signalCompletion(1);
				const RegistryStats afterComplete = f.registry.stats();
				const RegistryView doneView = f.registry.view();
				const VersionInfo* doneUpload = doneView.findVersion(f.uploadBuffer.handle, f.uploadBuffer.version);
				const VersionInfo* doneColorMs = doneView.findVersion(f.sceneColorMs.handle, 1);
				const VersionInfo* doneResolve = doneView.findVersion(f.resolveTarget.handle, 1);
				const VersionInfo* doneComposite = doneView.findVersion(f.compositeTarget.handle, 1);
				const PageInfo donePage = f.registry.pageInfo(0);
				const bool completeOk = signaled.ok && afterComplete.pagesInUse == 0 && afterComplete.pagesReleasedTotal == 1
					&& afterComplete.submissionsCompleted == 1 && afterComplete.liveSubmissions == 0
					&& afterComplete.leasesReleased == 11 && doneUpload != nullptr && doneUpload->state == VersionState::Ready
					&& doneUpload->initialized && !donePage.inUse && donePage.bytesUsed == 0 && donePage.uploads.empty()
					&& doneColorMs != nullptr && doneColorMs->initialized && doneResolve != nullptr && doneResolve->initialized
					&& doneComposite != nullptr && doneComposite->initialized;
				const RegistryStats beforeRepeat = f.registry.stats();
				const Status repeated = f.registry.signalCompletion(1);
				const bool repeatOk = !repeated.ok && repeated.code == ErrorCode::CompletionNotAdvancing
					&& sameStats(f.registry.stats(), beforeRepeat);
				ok = ok && startOk && completeOk && repeatOk;
				detail = text("ok=", startOk ? 1 : 0, ",sequence=", sub.sequence, ",page=", sub.page, ",completion=", sub.completion,
					",uploadBytes=", sub.uploadBytes, ",leases=", sub.leases.size(), ",pagesInUse=", afterStart.pagesInUse,
					",complete=", completeOk ? 1 : 0, ",repeat=", repeatOk ? 1 : 0, ",released=", afterComplete.pagesReleasedTotal,
					",reclaimed=", afterComplete.reclaimedTotal);
			}
			else
			{
				detail = text("begin=", errorCodeName(started.code), "@", started.commandIndex);
			}
			log.add("valid-begin-submission", ok, detail);
		}

		// ---- reject-uninitialized-read: resolve, capture, pass access ----
		{
			bool ok = true;
			std::string detail;
			{
				T12Fixture f = makeT12Fixture();
				Commands c = makePassOnlyTable(f);
				const std::uint32_t index = push(c, ResolveCmd{ f.uninitTexture, f.resolveTarget, 4, kFullRegion });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::ReadUninitialized, index);
				ok = ok && o.allOk();
				detail += text("resolve[", o.observed, "];");
			}
			{
				T12Fixture f = makeT12Fixture();
				Commands c = makePassOnlyTable(f);
				push(c, CompositeCmd{ f.sceneColorMs, f.compositeTarget, 1, kFullRegion });
				const std::uint32_t index = push(c, CaptureCmd{ kFrameId, f.uninitTexture, CaptureStage::Composite, kFullRegion });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::ReadUninitialized, index);
				ok = ok && o.allOk();
				detail += text("capture[", o.observed, "];");
			}
			{
				// Inside a pass: the access declarations cover the in-pass Resolve,
				// so the declared read of the uninitialized source is what fails.
				T12Fixture f = makeT12Fixture();
				Commands c;
				c.frameId = kFrameId;
				BeginPassCmd p = makePass(1, kViewA, { f.sceneColorMs }, f.depth);
				p.access.push_back(AccessDecl{ f.uninitTexture, AccessFlags::Read, 0, 0 });
				p.access.push_back(AccessDecl{ f.resolveTarget, AccessFlags::Write, 0, 0 });
				push(c, p);
				const std::uint32_t index = push(c, ResolveCmd{ f.uninitTexture, f.resolveTarget, 4, kFullRegion });
				push(c, EndPassCmd{ 1 });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::ReadUninitialized, index);
				ok = ok && o.allOk();
				detail += text("access[", o.observed, "]");
			}
			log.add("reject-uninitialized-read", ok, detail);
		}

		// ---- reject-pending-version: a v2 PendingUpload version is not readable ----
		{
			bool ok = true;
			std::string detail;
			{
				T12Fixture f = makeT12Fixture();
				Commands c = makePassOnlyTable(f);
				const std::uint32_t index = push(c, ResolveCmd{ f.pendingTexture, f.resolveTarget, 4, kFullRegion });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::VersionNotReady, index);
				ok = ok && o.allOk();
				detail += text("resolve[", o.observed, "];");
			}
			{
				T12Fixture f = makeT12Fixture();
				Commands c;
				c.frameId = kFrameId;
				const std::uint32_t index = push(c, makePass(1, kViewA, { f.pendingTexture }, f.depth));
				push(c, EndPassCmd{ 1 });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::VersionNotReady, index);
				ok = ok && o.allOk();
				detail += text("attach[", o.observed, "];");
			}
			{
				T12Fixture f = makeT12Fixture();
				Commands c;
				c.frameId = kFrameId;
				push(c, makePass(1, kViewA, { f.sceneColorMs }, f.depth));
				const std::uint32_t index = push(c, BindConstantsCmd{ f.uploadBuffer, 0, 0, 64 });
				push(c, EndPassCmd{ 1 });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::VersionNotReady, index);
				ok = ok && o.allOk();
				detail += text("bind[", o.observed, "]");
			}
			log.add("reject-pending-version", ok, detail);
		}

		// ---- reject-attachment-conflict: the same color target twice ----
		{
			bool ok = true;
			std::string detail;
			{
				T12Fixture f = makeT12Fixture();
				Commands c;
				c.frameId = kFrameId;
				const std::uint32_t index = push(c, makePass(1, kViewA, { f.sceneColor, f.sceneColor }, f.depth));
				push(c, EndPassCmd{ 1 });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::AttachmentConflict, index);
				ok = ok && o.allOk();
				detail += text("dupColor[", o.observed, "];");
			}
			{
				T12Fixture f = makeT12Fixture();
				Commands c;
				c.frameId = kFrameId;
				const std::uint32_t index = push(c, makePass(1, kViewA, { f.sceneColor, f.sceneColorMs, f.sceneColor }, f.depth));
				push(c, EndPassCmd{ 1 });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::AttachmentConflict, index);
				ok = ok && o.allOk();
				detail += text("thirdColor[", o.observed, "]");
			}
			log.add("reject-attachment-conflict", ok, detail);
		}

		// ---- reject-attachment-mismatch: wrong format or wrong kind ----
		{
			bool ok = true;
			std::string detail;
			{
				T12Fixture f = makeT12Fixture();
				Commands c;
				c.frameId = kFrameId;
				const std::uint32_t index = push(c, makePass(1, kViewA, { f.depth }, f.depth));
				push(c, EndPassCmd{ 1 });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::AttachmentMismatch, index);
				ok = ok && o.allOk();
				detail += text("depthAsColor[", o.observed, "];");
			}
			{
				T12Fixture f = makeT12Fixture();
				Commands c;
				c.frameId = kFrameId;
				const std::uint32_t index = push(c, makePass(1, kViewA, { f.sceneColorMs }, f.sceneColor));
				push(c, EndPassCmd{ 1 });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::AttachmentMismatch, index);
				ok = ok && o.allOk();
				detail += text("colorAsDepth[", o.observed, "];");
			}
			{
				T12Fixture f = makeT12Fixture();
				Commands c;
				c.frameId = kFrameId;
				const std::uint32_t index = push(c, makePass(1, kViewA, { f.sceneColorMs }, f.constants));
				push(c, EndPassCmd{ 1 });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::WrongResourceKind, index);
				ok = ok && o.allOk();
				detail += text("bufferAsDepth[", o.observed, "]");
			}
			log.add("reject-attachment-mismatch", ok, detail);
		}

		// ---- reject-stale-handle: unknown slot, reclaimed slot, missing version ----
		{
			bool ok = true;
			std::string detail;
			{
				T12Fixture f = makeT12Fixture();
				Commands c;
				c.frameId = kFrameId;
				push(c, makePass(1, kViewA, { f.sceneColorMs }, f.depth));
				const std::uint32_t index = push(c, BindPipelineCmd{ makeRef(Handle{ 4000, 1 }) });
				push(c, EndPassCmd{ 1 });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::StaleHandle, index);
				ok = ok && o.allOk();
				detail += text("unknown[", o.observed, "];");
			}
			{
				T12Fixture f = makeT12Fixture();
				ResourceRef temp = createBuffer(f.registry, 64);
				const Status retired = f.registry.retire(temp.handle, 0);
				Commands c;
				c.frameId = kFrameId;
				push(c, makePass(1, kViewA, { f.sceneColorMs }, f.depth));
				const std::uint32_t index = push(c, BindConstantsCmd{ temp, 0, 0, 64 });
				push(c, EndPassCmd{ 1 });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::StaleHandle, index);
				ok = ok && retired.ok && o.allOk();
				detail += text("reclaimed[", o.observed, "];");
			}
			{
				T12Fixture f = makeT12Fixture();
				Commands c;
				c.frameId = kFrameId;
				push(c, makePass(1, kViewA, { f.sceneColorMs }, f.depth));
				const std::uint32_t index = push(c, BindConstantsCmd{ makeRef(f.constants.handle, 99), 0, 0, 64 });
				push(c, EndPassCmd{ 1 });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::StaleVersion, index);
				ok = ok && o.allOk();
				detail += text("version[", o.observed, "]");
			}
			log.add("reject-stale-handle", ok, detail);
		}

		// ---- reject-upload-out-of-bounds: slice exceeds the target buffer ----
		{
			bool ok = true;
			std::string detail;
			{
				T12Fixture f = makeT12Fixture();
				Commands c;
				c.frameId = kFrameId;
				c.blocks.push_back(ByteBlock(128, std::byte{ 0x5A }));
				UploadCmd upload;
				upload.target = f.uploadBuffer;
				upload.targetOffset = 0;
				upload.bytes = 128;
				upload.blockIndex = 0;
				upload.blockOffset = 0;
				const std::uint32_t index = push(c, upload);
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::UploadOutOfBounds, index);
				ok = ok && o.allOk();
				detail += text("size[", o.observed, "];");
			}
			{
				T12Fixture f = makeT12Fixture();
				Commands c;
				c.frameId = kFrameId;
				c.blocks.push_back(ByteBlock(64, std::byte{ 0x5A }));
				UploadCmd upload;
				upload.target = f.uploadBuffer;
				upload.targetOffset = 32;
				upload.bytes = 64;
				upload.blockIndex = 0;
				upload.blockOffset = 0;
				const std::uint32_t index = push(c, upload);
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::UploadOutOfBounds, index);
				ok = ok && o.allOk();
				detail += text("offset[", o.observed, "]");
			}
			log.add("reject-upload-out-of-bounds", ok, detail);
		}

		// ---- reject-upload-slice: block index, block slice, zero bytes, inside pass ----
		{
			bool ok = true;
			std::string detail;
			{
				T12Fixture f = makeT12Fixture();
				Commands c;
				c.frameId = kFrameId;
				UploadCmd upload;
				upload.target = f.uploadBuffer;
				upload.bytes = 64;
				upload.blockIndex = 1;
				const std::uint32_t index = push(c, upload);
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::InvalidSlice, index);
				ok = ok && o.allOk();
				detail += text("block[", o.observed, "];");
			}
			{
				T12Fixture f = makeT12Fixture();
				Commands c;
				c.frameId = kFrameId;
				c.blocks.push_back(ByteBlock(32, std::byte{ 0x5A }));
				UploadCmd upload;
				upload.target = f.uploadBuffer;
				upload.bytes = 64;
				upload.blockIndex = 0;
				upload.blockOffset = 0;
				const std::uint32_t index = push(c, upload);
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::InvalidSlice, index);
				ok = ok && o.allOk();
				detail += text("blockSize[", o.observed, "];");
			}
			{
				T12Fixture f = makeT12Fixture();
				Commands c;
				c.frameId = kFrameId;
				c.blocks.push_back(ByteBlock(64, std::byte{ 0x5A }));
				UploadCmd upload;
				upload.target = f.uploadBuffer;
				upload.bytes = 0;
				upload.blockIndex = 0;
				const std::uint32_t index = push(c, upload);
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::InvalidSlice, index);
				ok = ok && o.allOk();
				detail += text("zero[", o.observed, "];");
			}
			{
				T12Fixture f = makeT12Fixture();
				Commands c;
				c.frameId = kFrameId;
				push(c, makePass(1, kViewA, { f.sceneColorMs }, f.depth));
				c.blocks.push_back(ByteBlock(64, std::byte{ 0x5A }));
				UploadCmd upload;
				upload.target = f.uploadBuffer;
				upload.bytes = 64;
				upload.blockIndex = 0;
				const std::uint32_t index = push(c, upload);
				push(c, EndPassCmd{ 1 });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::NotTopLevel, index);
				ok = ok && o.allOk();
				detail += text("inPass[", o.observed, "]");
			}
			log.add("reject-upload-slice", ok, detail);
		}

		// ---- reject-upload-state: target version Ready or already Uploading ----
		{
			bool ok = true;
			std::string detail;
			{
				T12Fixture f = makeT12Fixture();
				Commands c;
				c.frameId = kFrameId;
				c.blocks.push_back(ByteBlock(64, std::byte{ 0x5A }));
				UploadCmd upload;
				upload.target = makeRef(f.constants.handle, 1);
				upload.bytes = 64;
				upload.blockIndex = 0;
				const std::uint32_t index = push(c, upload);
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::VersionNotWritable, index);
				ok = ok && o.allOk();
				detail += text("ready[", o.observed, "];");
			}
			{
				T12Fixture f = makeT12Fixture();
				Commands first;
				first.frameId = kFrameId;
				first.blocks.push_back(ByteBlock(64, std::byte{ 0x5A }));
				UploadCmd upload;
				upload.target = f.uploadBuffer;
				upload.bytes = 64;
				upload.blockIndex = 0;
				push(first, upload);
				const Result<Submission> started = beginSubmission(first, f.registry);
				Commands second;
				second.frameId = kFrameId;
				second.blocks.push_back(ByteBlock(64, std::byte{ 0x5A }));
				UploadCmd again;
				again.target = f.uploadBuffer;
				again.bytes = 64;
				again.blockIndex = 0;
				const std::uint32_t index = push(second, again);
				const InvalidOutcome o = expectInvalid(f.registry, second, ErrorCode::VersionUploadInFlight, index);
				ok = ok && started.ok && o.allOk();
				detail += text("uploading[", o.observed, "]");
			}
			log.add("reject-upload-state", ok, detail);
		}

		// ---- reject-index-overflow: index range, topology and index type ----
		{
			bool ok = true;
			std::string detail;
			struct IndexCase
			{
				const char* name;
				DrawCmd draw;
				bool twoByteGeometry;
				ErrorCode expected;
			};
			const IndexCase cases[] = {
				{ "offset", DrawCmd{ IndexType::UInt32, 8, 8, 0, 1, PrimitiveTopology::TriangleList }, false, ErrorCode::DrawInvalidIndexRange },
				{ "count", DrawCmd{ IndexType::UInt32, 4, 12, 0, 1, PrimitiveTopology::TriangleList }, false, ErrorCode::DrawInvalidIndexRange },
				{ "triangles", DrawCmd{ IndexType::UInt32, 0, 10, 0, 1, PrimitiveTopology::TriangleList }, false, ErrorCode::DrawInvalidIndexRange },
				{ "strip", DrawCmd{ IndexType::UInt32, 0, 2, 0, 1, PrimitiveTopology::TriangleStrip }, false, ErrorCode::DrawInvalidIndexRange },
				{ "lines", DrawCmd{ IndexType::UInt32, 0, 3, 0, 1, PrimitiveTopology::LineList }, false, ErrorCode::DrawInvalidIndexRange },
				{ "zero", DrawCmd{ IndexType::UInt32, 0, 0, 0, 1, PrimitiveTopology::TriangleList }, false, ErrorCode::DrawInvalidIndexRange },
				{ "type16", DrawCmd{ IndexType::UInt16, 0, 12, 0, 1, PrimitiveTopology::TriangleList }, false, ErrorCode::DrawIndexTypeMismatch },
				{ "type32", DrawCmd{ IndexType::UInt32, 0, 12, 0, 1, PrimitiveTopology::TriangleList }, true, ErrorCode::DrawIndexTypeMismatch },
			};
			for (const IndexCase& item : cases)
			{
				T12Fixture f = makeT12Fixture();
				const ResourceRef geometry = item.twoByteGeometry ? createGeometry(f.registry, 12, 2, 0) : f.geometry;
				Commands c = makeDrawTable(f, geometry, item.draw);
				const InvalidOutcome o = expectInvalid(f.registry, c, item.expected, 4);
				ok = ok && o.allOk();
				detail += text(item.name, "[", o.observed, "];");
			}
			{
				T12Fixture f = makeT12Fixture();
				const ResourceRef geometry2 = createGeometry(f.registry, 12, 2, 0);
				Commands c = makeDrawTable(f, geometry2, DrawCmd{ IndexType::UInt16, 0, 12, 0, 1, PrimitiveTopology::TriangleList });
				ValidationReport report;
				const Status valid = validate(c, f.registry.view(), &report);
				ok = ok && valid.ok && report.drawCount == 1 && report.instanceDrawCount == 0;
				detail += text("valid16[ok=", valid.ok ? 1 : 0, ",draws=", report.drawCount, "]");
			}
			log.add("reject-index-overflow", ok, detail);
		}

		// ---- reject-instance-overflow: instanced draw ranges ----
		{
			bool ok = true;
			std::string detail;
			{
				T12Fixture f = makeT12Fixture();
				Commands c = makeDrawTable(f, f.geometryInstanced, DrawCmd{ IndexType::UInt32, 0, 12, 4, 8, PrimitiveTopology::TriangleList });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::DrawInvalidInstanceRange, 4);
				ok = ok && o.allOk();
				detail += text("range[", o.observed, "];");
			}
			{
				T12Fixture f = makeT12Fixture();
				Commands c = makeDrawTable(f, f.geometry, DrawCmd{ IndexType::UInt32, 0, 12, 1, 1, PrimitiveTopology::TriangleList });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::DrawInvalidInstanceRange, 4);
				ok = ok && o.allOk();
				detail += text("offset[", o.observed, "];");
			}
			{
				T12Fixture f = makeT12Fixture();
				Commands c = makeDrawTable(f, f.geometry, DrawCmd{ IndexType::UInt32, 0, 12, 0, 2, PrimitiveTopology::TriangleList });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::DrawInvalidInstanceRange, 4);
				ok = ok && o.allOk();
				detail += text("count[", o.observed, "]");
			}
			log.add("reject-instance-overflow", ok, detail);
		}

		// ---- reject-draw-bindings: missing pipeline/geometry/material, outside pass ----
		{
			bool ok = true;
			std::string detail;
			{
				T12Fixture f = makeT12Fixture();
				Commands c;
				c.frameId = kFrameId;
				push(c, makePass(1, kViewA, { f.sceneColorMs }, f.depth));
				push(c, BindGeometryCmd{ f.geometry });
				push(c, BindMaterialCmd{ f.material });
				const std::uint32_t index = push(c, DrawCmd{ IndexType::UInt32, 0, 12, 0, 1, PrimitiveTopology::TriangleList });
				push(c, EndPassCmd{ 1 });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::DrawWithoutPipeline, index);
				ok = ok && o.allOk();
				detail += text("pipeline[", o.observed, "];");
			}
			{
				T12Fixture f = makeT12Fixture();
				Commands c;
				c.frameId = kFrameId;
				push(c, makePass(1, kViewA, { f.sceneColorMs }, f.depth));
				push(c, BindPipelineCmd{ f.pipeline });
				push(c, BindMaterialCmd{ f.material });
				const std::uint32_t index = push(c, DrawCmd{ IndexType::UInt32, 0, 12, 0, 1, PrimitiveTopology::TriangleList });
				push(c, EndPassCmd{ 1 });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::DrawWithoutGeometry, index);
				ok = ok && o.allOk();
				detail += text("geometry[", o.observed, "];");
			}
			{
				T12Fixture f = makeT12Fixture();
				Commands c;
				c.frameId = kFrameId;
				push(c, makePass(1, kViewA, { f.sceneColorMs }, f.depth));
				push(c, BindPipelineCmd{ f.pipeline });
				push(c, BindGeometryCmd{ f.geometry });
				const std::uint32_t index = push(c, DrawCmd{ IndexType::UInt32, 0, 12, 0, 1, PrimitiveTopology::TriangleList });
				push(c, EndPassCmd{ 1 });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::DrawWithoutMaterial, index);
				ok = ok && o.allOk();
				detail += text("material[", o.observed, "];");
			}
			{
				T12Fixture f = makeT12Fixture();
				Commands c;
				c.frameId = kFrameId;
				const std::uint32_t index = push(c, DrawCmd{ IndexType::UInt32, 0, 12, 0, 1, PrimitiveTopology::TriangleList });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::NotInPass, index);
				ok = ok && o.allOk();
				detail += text("drawOutside[", o.observed, "];");
			}
			{
				T12Fixture f = makeT12Fixture();
				Commands c;
				c.frameId = kFrameId;
				const std::uint32_t index = push(c, BindPipelineCmd{ f.pipeline });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::NotInPass, index);
				ok = ok && o.allOk();
				detail += text("bindOutside[", o.observed, "]");
			}
			log.add("reject-draw-bindings", ok, detail);
		}

		// ---- reject-pass-rules: end/begin nesting and unclosed pass ----
		{
			bool ok = true;
			std::string detail;
			{
				T12Fixture f = makeT12Fixture();
				Commands c;
				c.frameId = kFrameId;
				const std::uint32_t index = push(c, EndPassCmd{ 1 });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::PassNotOpen, index);
				ok = ok && o.allOk();
				detail += text("endNoBegin[", o.observed, "];");
			}
			{
				T12Fixture f = makeT12Fixture();
				Commands c;
				c.frameId = kFrameId;
				push(c, makePass(1, kViewA, { f.sceneColorMs }, f.depth));
				const std::uint32_t index = push(c, EndPassCmd{ 2 });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::PassMismatch, index);
				ok = ok && o.allOk();
				detail += text("mismatch[", o.observed, "];");
			}
			{
				T12Fixture f = makeT12Fixture();
				Commands c;
				c.frameId = kFrameId;
				push(c, makePass(1, kViewA, { f.sceneColorMs }, f.depth));
				const std::uint32_t index = push(c, makePass(2, kViewB, { f.sceneColor }, f.depth));
				push(c, EndPassCmd{ 2 });
				push(c, EndPassCmd{ 1 });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::PassNested, index);
				ok = ok && o.allOk();
				detail += text("nested[", o.observed, "];");
			}
			{
				T12Fixture f = makeT12Fixture();
				Commands c;
				c.frameId = kFrameId;
				push(c, makePass(1, kViewA, { f.sceneColorMs }, f.depth));
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::PassUnclosed, 0);
				ok = ok && o.allOk();
				detail += text("unclosed[", o.observed, "];");
			}
			{
				T12Fixture f = makeT12Fixture();
				Commands c;
				c.frameId = kFrameId;
				push(c, makePass(1, kViewA, { f.sceneColorMs }, f.depth));
				push(c, EndPassCmd{ 1 });
				const std::uint32_t index = push(c, BindPipelineCmd{ f.pipeline });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::NotInPass, index);
				ok = ok && o.allOk();
				detail += text("bindAfterEnd[", o.observed, "]");
			}
			log.add("reject-pass-rules", ok, detail);
		}

		// ---- reject-pass-header: pass/view/viewport/color/clear sanity ----
		{
			bool ok = true;
			std::string detail;
			{
				T12Fixture f = makeT12Fixture();
				Commands c;
				c.frameId = kFrameId;
				const std::uint32_t index = push(c, makePass(0, kViewA, { f.sceneColorMs }, f.depth));
				push(c, EndPassCmd{ 0 });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::InvalidCommand, index);
				ok = ok && o.allOk();
				detail += text("pass0[", o.observed, "];");
			}
			{
				T12Fixture f = makeT12Fixture();
				Commands c;
				c.frameId = kFrameId;
				const std::uint32_t index = push(c, makePass(1, 0, { f.sceneColorMs }, f.depth));
				push(c, EndPassCmd{ 1 });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::InvalidCommand, index);
				ok = ok && o.allOk();
				detail += text("view0[", o.observed, "];");
			}
			{
				T12Fixture f = makeT12Fixture();
				Commands c;
				c.frameId = kFrameId;
				BeginPassCmd p = makePass(1, kViewA, { f.sceneColorMs }, f.depth);
				p.viewport = Viewport{ 0, 0, 0, 64 };
				const std::uint32_t index = push(c, p);
				push(c, EndPassCmd{ 1 });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::InvalidCommand, index);
				ok = ok && o.allOk();
				detail += text("viewport[", o.observed, "];");
			}
			{
				T12Fixture f = makeT12Fixture();
				Commands c;
				c.frameId = kFrameId;
				const std::uint32_t index = push(c, makePass(1, kViewA, {}, f.depth));
				push(c, EndPassCmd{ 1 });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::InvalidCommand, index);
				ok = ok && o.allOk();
				detail += text("noColor[", o.observed, "];");
			}
			{
				T12Fixture f = makeT12Fixture();
				Commands c;
				c.frameId = kFrameId;
				const std::uint32_t index = push(c, makePass(1, kViewA, { f.sceneColorMs }, ResourceRef{}));
				push(c, EndPassCmd{ 1 });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::AttachmentMismatch, index);
				ok = ok && o.allOk();
				detail += text("clearDepth[", o.observed, "]");
			}
			log.add("reject-pass-header", ok, detail);
		}

		// ---- reject-top-level-rules: resolve/composite/ui/present ----
		{
			bool ok = true;
			std::string detail;
			{
				T12Fixture f = makeT12Fixture();
				Commands c = makePassOnlyTable(f);
				const std::uint32_t index = push(c, ResolveCmd{ f.sceneColorMs, f.resolveTarget, 3, kFullRegion });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::ResolveInvalid, index);
				ok = ok && o.allOk();
				detail += text("samples[", o.observed, "];");
			}
			{
				T12Fixture f = makeT12Fixture();
				Commands c = makePassOnlyTable(f);
				const std::uint32_t index = push(c, ResolveCmd{ f.depth, f.resolveTarget, 4, kFullRegion });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::ResolveInvalid, index);
				ok = ok && o.allOk();
				detail += text("depthSource[", o.observed, "];");
			}
			{
				T12Fixture f = makeT12Fixture();
				Commands c = makePassOnlyTable(f);
				const std::uint32_t index = push(c, ResolveCmd{ f.sceneColorMs, f.compositeTarget, 4, kFullRegion });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::ResolveInvalid, index);
				ok = ok && o.allOk();
				detail += text("format[", o.observed, "];");
			}
			{
				T12Fixture f = makeT12Fixture();
				Commands c = makePassOnlyTable(f);
				const std::uint32_t index = push(c, ResolveCmd{ f.sceneColorMs, f.resolveTarget, 4, RectI{ 0, 0, 65, 64 } });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::ResolveInvalid, index);
				ok = ok && o.allOk();
				detail += text("region[", o.observed, "];");
			}
			{
				T12Fixture f = makeT12Fixture();
				Commands c = makePassOnlyTable(f);
				push(c, ResolveCmd{ f.sceneColorMs, f.resolveTarget, 4, kFullRegion });
				const std::uint32_t index = push(c, CompositeCmd{ f.resolveTarget, f.resolveTarget, 1, kFullRegion });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::CompositeInvalid, index);
				ok = ok && o.allOk();
				detail += text("same[", o.observed, "];");
			}
			{
				T12Fixture f = makeT12Fixture();
				Commands c = makePassOnlyTable(f);
				push(c, ResolveCmd{ f.sceneColorMs, f.resolveTarget, 4, kFullRegion });
				const std::uint32_t index = push(c, CompositeCmd{ f.resolveTarget, f.compositeTarget, 0, kFullRegion });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::CompositeInvalid, index);
				ok = ok && o.allOk();
				detail += text("samples0[", o.observed, "];");
			}
			{
				T12Fixture f = makeT12Fixture();
				Commands c = makePassOnlyTable(f);
				const std::uint32_t index = push(c, UiStateCmd{ kViewA, true, kFullRegion });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::UiBeforeComposite, index);
				ok = ok && o.allOk();
				detail += text("uiOrder[", o.observed, "];");
			}
			{
				T12Fixture f = makeT12Fixture();
				Commands c;
				c.frameId = kFrameId;
				push(c, makePass(1, kViewA, { f.sceneColorMs }, f.depth));
				const std::uint32_t index = push(c, UiStateCmd{ kViewA, true, kFullRegion });
				push(c, EndPassCmd{ 1 });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::NotTopLevel, index);
				ok = ok && o.allOk();
				detail += text("uiInPass[", o.observed, "];");
			}
			{
				T12Fixture f = makeT12Fixture();
				Commands c;
				c.frameId = kFrameId;
				push(c, makePass(1, kViewA, { f.sceneColorMs }, f.depth));
				const std::uint32_t index = push(c, PresentCmd{ kViewA });
				push(c, EndPassCmd{ 1 });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::NotTopLevel, index);
				ok = ok && o.allOk();
				detail += text("presentInPass[", o.observed, "];");
			}
			{
				T12Fixture f = makeT12Fixture();
				Commands c = makePassOnlyTable(f);
				const std::uint32_t index = push(c, PresentCmd{ 0 });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::InvalidCommand, index);
				ok = ok && o.allOk();
				detail += text("presentView0[", o.observed, "]");
			}
			log.add("reject-top-level-rules", ok, detail);
		}

		// ---- reject-capture-source: frame id, depth source, stage, region ----
		{
			bool ok = true;
			std::string detail;
			{
				T12Fixture f = makeT12Fixture();
				Commands c = makePassOnlyTable(f);
				push(c, CompositeCmd{ f.sceneColorMs, f.compositeTarget, 1, kFullRegion });
				const std::uint32_t index = push(c, CaptureCmd{ kFrameId + 1, f.compositeTarget, CaptureStage::Composite, kFullRegion });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::CaptureInvalid, index);
				ok = ok && o.allOk();
				detail += text("frameId[", o.observed, "];");
			}
			{
				T12Fixture f = makeT12Fixture();
				Commands c = makePassOnlyTable(f);
				push(c, CompositeCmd{ f.sceneColorMs, f.compositeTarget, 1, kFullRegion });
				const std::uint32_t index = push(c, CaptureCmd{ kFrameId, f.depth, CaptureStage::Composite, kFullRegion });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::CaptureInvalid, index);
				ok = ok && o.allOk();
				detail += text("depth[", o.observed, "];");
			}
			{
				T12Fixture f = makeT12Fixture();
				Commands c = makePassOnlyTable(f);
				push(c, CompositeCmd{ f.sceneColorMs, f.compositeTarget, 1, kFullRegion });
				const std::uint32_t index = push(c, CaptureCmd{ kFrameId, f.compositeTarget, CaptureStage::AfterUi, kFullRegion });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::CaptureInvalid, index);
				ok = ok && o.allOk();
				detail += text("afterUi[", o.observed, "];");
			}
			{
				T12Fixture f = makeT12Fixture();
				Commands c = makePassOnlyTable(f);
				push(c, CompositeCmd{ f.sceneColorMs, f.compositeTarget, 1, kFullRegion });
				const std::uint32_t index = push(c, CaptureCmd{ kFrameId, f.compositeTarget, CaptureStage::Composite, RectI{ 0, 0, 65, 64 } });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::CaptureInvalid, index);
				ok = ok && o.allOk();
				detail += text("region[", o.observed, "]");
			}
			log.add("reject-capture-source", ok, detail);
		}

		// ---- missing-depth-skip: NoSceneDepth and ZeroInstances are skips, not errors ----
		{
			bool ok = true;
			std::string detail;
			{
				T12Fixture f = makeT12Fixture();
				Commands c;
				c.frameId = kFrameId;
				BeginPassCmd noDepthPass = makePass(1, kViewA, { f.sceneColorMs }, ResourceRef{});
				noDepthPass.clear.flags = ClearFlags::Color;
				push(c, noDepthPass);
				push(c, BindPipelineCmd{ f.pipeline });
				push(c, BindGeometryCmd{ f.geometry });
				push(c, BindMaterialCmd{ f.material });
				push(c, DrawCmd{ IndexType::UInt32, 0, 12, 0, 1, PrimitiveTopology::TriangleList });
				push(c, EndPassCmd{ 1 });
				ValidationReport report;
				const Status valid = validate(c, f.registry.view(), &report);
				const bool skipped = valid.ok && report.ok && report.drawCount == 0 && report.drawSkipped == 1
					&& report.skips.size() == 1 && report.skips[0].commandIndex == 4 && report.skips[0].reason == SkipReason::NoSceneDepth
					&& report.skips[0].pass == 1 && report.skips[0].viewId == kViewA;
				ok = ok && skipped;
				detail += text("noDepth[ok=", valid.ok ? 1 : 0, ",draws=", report.drawCount, ",skipped=", report.drawSkipped,
					",reason=", report.skips.empty() ? "-" : skipReasonName(report.skips[0].reason), "];");
			}
			{
				T12Fixture f = makeT12Fixture();
				Commands c = makeDrawTable(f, f.geometry, DrawCmd{ IndexType::UInt32, 0, 12, 0, 0, PrimitiveTopology::TriangleList });
				ValidationReport report;
				const Status valid = validate(c, f.registry.view(), &report);
				const bool skipped = valid.ok && report.ok && report.drawCount == 0 && report.drawSkipped == 1
					&& report.skips.size() == 1 && report.skips[0].commandIndex == 4 && report.skips[0].reason == SkipReason::ZeroInstances;
				ok = ok && skipped;
				detail += text("zeroInstance[ok=", valid.ok ? 1 : 0, ",draws=", report.drawCount, ",skipped=", report.drawSkipped,
					",reason=", report.skips.empty() ? "-" : skipReasonName(report.skips[0].reason), "]");
			}
			log.add("missing-depth-skip", ok, detail);
		}

		// ---- order-present-last: present must be the single final command ----
		{
			bool ok = true;
			std::string detail;
			{
				T12Fixture f = makeT12Fixture();
				Commands c = makePassOnlyTable(f);
				push(c, PresentCmd{ kViewA });
				push(c, CompositeCmd{ f.sceneColorMs, f.compositeTarget, 1, kFullRegion });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::PresentNotLast, 2);
				ok = ok && o.allOk();
				detail += text("notLast[", o.observed, "];");
			}
			{
				T12Fixture f = makeT12Fixture();
				Commands c = makePassOnlyTable(f);
				push(c, PresentCmd{ kViewA });
				const std::uint32_t index = push(c, PresentCmd{ kViewB });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::PresentNotLast, index);
				ok = ok && o.allOk();
				detail += text("duplicate[", o.observed, "]");
			}
			log.add("order-present-last", ok, detail);
		}

		// ---- ui-state-restore: both views' UI states are explicit and restored ----
		{
			bool ok = true;
			std::string detail;
			{
				T12Fixture f = makeT12Fixture();
				Commands c = makeValidTable(f);
				ValidationReport report;
				const Status valid = validate(c, f.registry.view(), &report);
				ok = ok && valid.ok && report.ok && report.uiCount == 2 && report.captureCount == 1 && report.presentCount == 1;
				detail += text("twoViews[ok=", valid.ok ? 1 : 0, ",ui=", report.uiCount, ",captures=", report.captureCount,
					",presents=", report.presentCount, "];");
			}
			{
				T12Fixture f = makeT12Fixture();
				Commands c = makePassOnlyTable(f);
				push(c, CompositeCmd{ f.sceneColorMs, f.compositeTarget, 1, kFullRegion });
				push(c, UiStateCmd{ kViewB, true, kFullRegion });
				push(c, UiStateCmd{ kViewB, false, kFullRegion });
				push(c, PresentCmd{ kViewB });
				ValidationReport report;
				const Status valid = validate(c, f.registry.view(), &report);
				ok = ok && valid.ok && report.ok && report.uiCount == 2 && report.presentCount == 1;
				detail += text("noPassView[ok=", valid.ok ? 1 : 0, ",ui=", report.uiCount, "]");
			}
			log.add("ui-state-restore", ok, detail);
		}

		// ---- invalid-zero-side-effects: invalid tables never touch the registry ----
		{
			bool ok = true;
			std::string detail;
			{
				T12Fixture f = makeT12Fixture();
				Commands c;
				c.frameId = kFrameId;
				c.blocks.push_back(ByteBlock(64, std::byte{ 0x5A }));
				UploadCmd upload;
				upload.target = f.uploadBuffer;
				upload.bytes = 64;
				upload.blockIndex = 0;
				push(c, upload);
				push(c, makePass(1, kViewA, { f.sceneColorMs }, f.depth));
				push(c, BindPipelineCmd{ f.pipeline });
				push(c, BindGeometryCmd{ f.geometry });
				push(c, BindMaterialCmd{ f.material });
				push(c, DrawCmd{ IndexType::UInt32, 0, 12, 0, 1, PrimitiveTopology::TriangleList });
				const std::uint32_t index = push(c, DrawCmd{ IndexType::UInt32, 0, 13, 0, 1, PrimitiveTopology::TriangleList });
				push(c, EndPassCmd{ 1 });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::DrawInvalidIndexRange, index);
				ok = ok && o.allOk();
				detail += text("prefix[", o.observed, "];");
			}
			{
				T12Fixture f = makeT12Fixture();
				Commands c;
				c.frameId = kFrameId;
				push(c, makePass(1, kViewA, { f.sceneColorMs }, f.depth));
				const std::uint32_t index = push(c, BindPipelineCmd{ makeRef(Handle{ 4000, 1 }) });
				push(c, EndPassCmd{ 1 });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::StaleHandle, index);
				ok = ok && o.allOk();
				detail += text("unknown[", o.observed, "]");
			}
			log.add("invalid-zero-side-effects", ok, detail);
		}

		// ---- invalid-tail-no-partial: an earlier valid upload is not applied ----
		{
			bool ok = true;
			std::string detail;
			{
				T12Fixture f = makeT12Fixture();
				Commands c;
				c.frameId = kFrameId;
				c.blocks.push_back(ByteBlock(64, std::byte{ 0x5A }));
				UploadCmd upload;
				upload.target = f.uploadBuffer;
				upload.bytes = 64;
				upload.blockIndex = 0;
				push(c, upload);
				push(c, makePass(1, kViewA, { f.sceneColorMs }, f.depth));
				push(c, BindPipelineCmd{ f.pipeline });
				push(c, BindGeometryCmd{ f.geometry });
				push(c, BindMaterialCmd{ f.material });
				push(c, DrawCmd{ IndexType::UInt32, 0, 10, 0, 1, PrimitiveTopology::TriangleList });
				push(c, EndPassCmd{ 1 });
				const InvalidOutcome o = expectInvalid(f.registry, c, ErrorCode::DrawInvalidIndexRange, 5);
				ok = ok && o.allOk();
				detail += text("tail[", o.observed, "]");
			}
			log.add("invalid-tail-no-partial", ok, detail);
		}
	}

	// ---- T13: resource registry retirement with injected completion ----

	struct T13Base
	{
		ResourceRegistry registry;
		ResourceRef tex;
		ResourceRef depth;
		ResourceRef pipeline;
		ResourceRef geometry;
		ResourceRef material;
		bool ok{ false };
	};

	T13Base makeT13Base()
	{
		T13Base b;
		b.tex = createTexture(b.registry, PixelFormat::RGBA16F, 64, 64, true, false, true);
		b.depth = createTexture(b.registry, PixelFormat::Depth24, 64, 64, false, true, false);
		b.pipeline = createSimple(b.registry, ResourceKind::Pipeline);
		b.geometry = createGeometry(b.registry, 12, 4, 0);
		b.material = createSimple(b.registry, ResourceKind::Material);
		b.ok = b.tex.valid() && b.depth.valid() && b.pipeline.valid() && b.geometry.valid() && b.material.valid();
		return b;
	}

	struct UploadTable
	{
		Commands commands;
		Version version{ 0 };
		bool ok{ false };
	};

	// An upload-only table: newVersion(buffer) + one UploadCmd of `bytes` bytes.
	UploadTable makeUploadTable(ResourceRegistry& registry, const ResourceRef& buffer, std::uint64_t bytes)
	{
		UploadTable table;
		const Result<Version> version = registry.newVersion(buffer.handle);
		if (!version.ok) return table;
		table.version = version.value;
		table.commands.frameId = kFrameId;
		table.commands.blocks.push_back(ByteBlock(static_cast<std::size_t>(bytes), std::byte{ 0x5A }));
		UploadCmd upload;
		upload.target = ResourceRef{ buffer.handle, version.value };
		upload.targetOffset = 0;
		upload.bytes = bytes;
		upload.blockIndex = 0;
		upload.blockOffset = 0;
		push(table.commands, upload);
		table.ok = true;
		return table;
	}

	// A pass that binds `buffer` version `version` as constants: 6 leases
	// (tex, depth, pipeline, geometry, material, buffer).
	Commands makeUseTable(const T13Base& base, const ResourceRef& buffer, Version version)
	{
		Commands c;
		c.frameId = kFrameId;
		push(c, makePass(1, kViewA, { base.tex }, base.depth));
		push(c, BindPipelineCmd{ base.pipeline });
		push(c, BindGeometryCmd{ base.geometry });
		push(c, BindMaterialCmd{ base.material });
		push(c, BindConstantsCmd{ ResourceRef{ buffer.handle, version }, 0, 0, 64 });
		push(c, DrawCmd{ IndexType::UInt32, 0, 12, 0, 1, PrimitiveTopology::TriangleList });
		push(c, EndPassCmd{ 1 });
		return c;
	}

	// An upload of `uploadBuffer` v`uploadVersion` followed by a pass that
	// consumes `useBuffer` v`useVersion`: 7 leases.
	Commands makeUploadAndUseTable(const T13Base& base, const ResourceRef& uploadBuffer, Version uploadVersion, std::uint64_t bytes,
		const ResourceRef& useBuffer, Version useVersion)
	{
		Commands c;
		c.frameId = kFrameId;
		c.blocks.push_back(ByteBlock(static_cast<std::size_t>(bytes), std::byte{ 0x5A }));
		UploadCmd upload;
		upload.target = ResourceRef{ uploadBuffer.handle, uploadVersion };
		upload.bytes = bytes;
		upload.blockIndex = 0;
		push(c, upload);
		push(c, makePass(1, kViewA, { base.tex }, base.depth));
		push(c, BindPipelineCmd{ base.pipeline });
		push(c, BindGeometryCmd{ base.geometry });
		push(c, BindMaterialCmd{ base.material });
		push(c, BindConstantsCmd{ ResourceRef{ useBuffer.handle, useVersion }, 0, 0, 64 });
		push(c, DrawCmd{ IndexType::UInt32, 0, 12, 0, 1, PrimitiveTopology::TriangleList });
		push(c, EndPassCmd{ 1 });
		return c;
	}

	void runT13(SubcheckLog& log)
	{
		// ---- upload-pages-busy: three busy pages, a fourth upload waits ----
		{
			T13Base b = makeT13Base();
			ResourceRef bufA = createBuffer(b.registry, 64);
			ResourceRef bufB = createBuffer(b.registry, 64);
			ResourceRef bufC = createBuffer(b.registry, 64);
			ResourceRef bufD = createBuffer(b.registry, 64);
			UploadTable tA = makeUploadTable(b.registry, bufA, 64);
			UploadTable tB = makeUploadTable(b.registry, bufB, 64);
			UploadTable tC = makeUploadTable(b.registry, bufC, 64);
			UploadTable tD = makeUploadTable(b.registry, bufD, 64);
			bool ok = b.ok && tA.ok && tB.ok && tC.ok && tD.ok;
			const Result<Submission> sA = beginSubmission(tA.commands, b.registry);
			const Result<Submission> sB = beginSubmission(tB.commands, b.registry);
			const Result<Submission> sC = beginSubmission(tC.commands, b.registry);
			ok = ok && sA.ok && sB.ok && sC.ok;
			const RegistryStats busyStats = b.registry.stats();
			const std::vector<PageInfo> busyPages = snapshotPages(b.registry);
			const bool busyOk = busyStats.pagesInUse == 3 && busyStats.pagesAcquiredTotal == 3 && busyPages.size() == 3
				&& busyPages[0].inUse && busyPages[1].inUse && busyPages[2].inUse
				&& sA.value.page == 0 && sB.value.page == 1 && sC.value.page == 2
				&& sA.value.completion == 1 && sB.value.completion == 2 && sC.value.completion == 3;
			const std::uint64_t digestBefore = b.registry.stateDigest();
			const RegistryStats statsBefore = b.registry.stats();
			ValidationReport report;
			const Status valid = validate(tD.commands, b.registry.view(), &report);
			const Result<Submission> sD = beginSubmission(tD.commands, b.registry);
			const bool rejected = valid.ok && report.ok && !sD.ok && sD.code == ErrorCode::PageBusy
				&& b.registry.stateDigest() == digestBefore && sameStats(b.registry.stats(), statsBefore)
				&& samePages(snapshotPages(b.registry), busyPages);
			const VersionInfo* dInfo = b.registry.view().findVersion(bufD.handle, tD.version);
			const bool pending = dInfo != nullptr && dInfo->state == VersionState::PendingUpload;
			ok = ok && busyOk && rejected && pending;
			log.add("upload-pages-busy", ok, text("pages=", busyStats.pagesInUse, ",acquired=", busyStats.pagesAcquiredTotal,
				",pageA=", sA.value.page, ",pageB=", sB.value.page, ",pageC=", sC.value.page, ",pageD=", sD.ok ? sD.value.page : 99,
				",code=", errorCodeName(sD.code), ",stateUnchanged=", rejected ? 1 : 0, ",pending=", pending ? 1 : 0));
		}

	// ---- upload-page-reuse: a page is reused only after its completion ----
		{
			T13Base b = makeT13Base();
			ResourceRef bufA = createBuffer(b.registry, 64);
			ResourceRef bufB = createBuffer(b.registry, 64);
			ResourceRef bufC = createBuffer(b.registry, 64);
			ResourceRef bufE = createBuffer(b.registry, 64);
			UploadTable tA = makeUploadTable(b.registry, bufA, 64);
			UploadTable tB = makeUploadTable(b.registry, bufB, 64);
			UploadTable tC = makeUploadTable(b.registry, bufC, 64);
			bool ok = b.ok && tA.ok && tB.ok && tC.ok;
			const Result<Submission> sA = beginSubmission(tA.commands, b.registry);
			const Result<Submission> sB = beginSubmission(tB.commands, b.registry);
			const Result<Submission> sC = beginSubmission(tC.commands, b.registry);
			ok = ok && sA.ok && sB.ok && sC.ok;
			// Completion markers are cumulative points: 2 covers sA (1) and sB (2),
			// while sC (3) and its page 2 stay live and unchanged.
			const std::vector<PageInfo> pagesBefore = snapshotPages(b.registry);
			const Status signaled = b.registry.signalCompletion(2);
			const RegistryStats afterSignal = b.registry.stats();
			const std::vector<PageInfo> pagesAfterSignal = snapshotPages(b.registry);
			const VersionInfo* aInfo = b.registry.view().findVersion(bufA.handle, tA.version);
			const VersionInfo* bInfo = b.registry.view().findVersion(bufB.handle, tB.version);
			const VersionInfo* cInfo = b.registry.view().findVersion(bufC.handle, tC.version);
			const bool freed = signaled.ok && afterSignal.pagesInUse == 1 && afterSignal.pagesReleasedTotal == 2
				&& afterSignal.submissionsCompleted == 2 && afterSignal.liveSubmissions == 1 && afterSignal.leasesReleased == 2
				&& !pagesAfterSignal[0].inUse && pagesAfterSignal[0].bytesUsed == 0 && pagesAfterSignal[0].uploads.empty()
				&& !pagesAfterSignal[1].inUse && pagesAfterSignal[1].bytesUsed == 0 && pagesAfterSignal[1].uploads.empty()
				&& samePageInfo(pagesAfterSignal[2], pagesBefore[2]) && pagesAfterSignal[2].bytesUsed == 64
				&& aInfo != nullptr && aInfo->state == VersionState::Ready && aInfo->initialized
				&& bInfo != nullptr && bInfo->state == VersionState::Ready && bInfo->initialized
				&& cInfo != nullptr && cInfo->state == VersionState::Uploading;
			// the lowest free page (0) is reused with the next completion point
			UploadTable tE = makeUploadTable(b.registry, bufE, 64);
			const Result<Submission> sE = beginSubmission(tE.commands, b.registry);
			const PageInfo pageE = b.registry.pageInfo(0);
			const bool reused = tE.ok && sE.ok && sE.value.page == 0 && sE.value.completion == 4 && sE.value.uploadBytes == 64
				&& pageE.inUse && pageE.completion == 4 && pageE.bytesUsed == 64 && pageE.sequence == 4 && pageE.uploads.size() == 1;
			// a stale ticket from the previous page occupant must not free the new page
			b.registry.abortUploadPage(PageTicket{ 0, 1, 1 });
			const PageInfo afterStaleAbort = b.registry.pageInfo(0);
			const bool staleAbortIgnored = afterStaleAbort.inUse && afterStaleAbort.completion == 4 && afterStaleAbort.bytesUsed == 64
				&& afterStaleAbort.sequence == 4 && afterStaleAbort.uploads.size() == 1;
			// the current ticket frees the page without counting a release
			const RegistryStats beforeAbort = b.registry.stats();
			b.registry.abortUploadPage(PageTicket{ 0, 4, 4 });
			const PageInfo afterAbort = b.registry.pageInfo(0);
			const RegistryStats afterAbortStats = b.registry.stats();
			const bool aborted = !afterAbort.inUse && afterAbort.bytesUsed == 0 && afterAbort.uploads.empty()
				&& afterAbortStats.pagesInUse == beforeAbort.pagesInUse - 1 && afterAbortStats.pagesInUse == 1
				&& afterAbortStats.pagesReleasedTotal == beforeAbort.pagesReleasedTotal;
			const Status signaledE = b.registry.signalCompletion(4);
			const RegistryStats finalStats = b.registry.stats();
			const bool finalOk = signaledE.ok && finalStats.pagesInUse == 0 && finalStats.pagesReleasedTotal == 3
				&& finalStats.submissionsCompleted == 4 && finalStats.liveSubmissions == 0
				&& finalStats.leasesReleased == 4 && finalStats.leasesAcquired == 4;
			ok = ok && freed && reused && staleAbortIgnored && aborted && finalOk;
			log.add("upload-page-reuse", ok, text("freed=", freed ? 1 : 0, ",reusedPage=", sE.ok ? sE.value.page : 99,
				",completion=", sE.ok ? sE.value.completion : 0, ",staleAbortIgnored=", staleAbortIgnored ? 1 : 0,
				",aborted=", aborted ? 1 : 0, ",released=", finalStats.pagesReleasedTotal, ",completed=", finalStats.submissionsCompleted,
				",leasesReleased=", finalStats.leasesReleased));
		}

		// ---- upload-page-capacity: exact 16 MiB accepted, +1 rejected whole ----
		{
			T13Base b = makeT13Base();
			const std::uint64_t pageBytes = ResourceRegistry::kUploadPageBytes;
			ResourceRef exact = createBuffer(b.registry, pageBytes);
			UploadTable tExact = makeUploadTable(b.registry, exact, pageBytes);
			bool ok = b.ok && tExact.ok && pageBytes == 16ull * 1024ull * 1024ull && b.registry.pageCount() == 3;
			const Result<Submission> sExact = beginSubmission(tExact.commands, b.registry);
			const PageInfo pageExact = b.registry.pageInfo(0);
			const bool exactOk = sExact.ok && sExact.value.hasPage && sExact.value.page == 0 && sExact.value.uploadBytes == pageBytes
				&& sExact.value.completion == 1 && pageExact.inUse && pageExact.bytesUsed == pageBytes
				&& b.registry.stats().pagesAcquiredTotal == 1;
			const Status signaled = b.registry.signalCompletion(1);
			const bool freed = signaled.ok && b.registry.stats().pagesInUse == 0 && b.registry.stats().pagesReleasedTotal == 1;
			ResourceRef over = createBuffer(b.registry, pageBytes + 1);
			UploadTable tOver = makeUploadTable(b.registry, over, pageBytes + 1);
			ok = ok && tOver.ok;
			const std::uint64_t digestBefore = b.registry.stateDigest();
			const RegistryStats statsBefore = b.registry.stats();
			ValidationReport report;
			const Status valid = validate(tOver.commands, b.registry.view(), &report);
			const Result<Submission> sOver = beginSubmission(tOver.commands, b.registry);
			const VersionInfo* overInfo = b.registry.view().findVersion(over.handle, tOver.version);
			const bool rejected = valid.ok && report.ok && !sOver.ok && sOver.code == ErrorCode::PageCapacityExceeded
				&& b.registry.stateDigest() == digestBefore && sameStats(b.registry.stats(), statsBefore)
				&& b.registry.stats().pagesInUse == 0 && b.registry.stats().pagesAcquiredTotal == 1
				&& overInfo != nullptr && overInfo->state == VersionState::PendingUpload;
			ok = ok && exactOk && freed && rejected;
			log.add("upload-page-capacity", ok, text("pageBytes=", pageBytes, ",exact=", exactOk ? 1 : 0,
				",overCode=", errorCodeName(sOver.code), ",stateUnchanged=", rejected ? 1 : 0,
				",acquired=", b.registry.stats().pagesAcquiredTotal, ",inUse=", b.registry.stats().pagesInUse));
		}

		// ---- upload-page-overflow: overflow-safe sum and target bounds, no partial page ----
		{
			T13Base b = makeT13Base();
			ResourceRef buf = createBuffer(b.registry, 64);
			const Result<Version> version = b.registry.newVersion(buf.handle);
			bool ok = b.ok && version.ok;
			const ResourceRef target{ buf.handle, version.ok ? version.value : 0 };
			const std::uint64_t pageBytes = ResourceRegistry::kUploadPageBytes;
			const std::uint64_t huge = std::numeric_limits<std::uint64_t>::max();
			std::string detail;
			auto record = [&](std::uint64_t bytes, std::uint64_t targetOffset)
			{
				UploadRecord r;
				r.target = target;
				r.bytes = bytes;
				r.targetOffset = targetOffset;
				return r;
			};
			auto check = [&](const char* name, const std::vector<UploadRecord>& records, ErrorCode expected)
			{
				const std::uint64_t digestBefore = b.registry.stateDigest();
				const RegistryStats statsBefore = b.registry.stats();
				const Result<PageTicket> ticket = b.registry.acquireUploadPage(records, 1);
				const bool rejected = !ticket.ok && ticket.code == expected
					&& b.registry.stateDigest() == digestBefore && sameStats(b.registry.stats(), statsBefore)
					&& b.registry.stats().pagesInUse == 0 && b.registry.stats().pagesAcquiredTotal == 0;
				ok = ok && rejected;
				detail += text(name, "[", errorCodeName(ticket.code), ",", rejected ? 1 : 0, "];");
			};
			check("fullPlusOne", { record(pageBytes + 1, 0) }, ErrorCode::PageCapacityExceeded);
			check("fullAndOne", { record(pageBytes, 0), record(1, 0) }, ErrorCode::PageCapacityExceeded);
			check("huge", { record(huge, 0) }, ErrorCode::PageCapacityExceeded);
			check("overflowSum", { record(1, 0), record(huge - 1, 0) }, ErrorCode::PageCapacityExceeded);
			check("overflowSum2", { record(pageBytes, 0), record(huge, 0) }, ErrorCode::PageCapacityExceeded);
			check("offsetOverflow", { record(16, huge - 8) }, ErrorCode::UploadOutOfBounds);
			check("zeroBytes", { record(0, 0) }, ErrorCode::InvalidArgument);
			check("empty", {}, ErrorCode::InvalidArgument);
			log.add("upload-page-overflow", ok, detail);
		}

		// ---- uploading-version-blocked: Uploading blocks reads, new versions and re-upload ----
		{
			T13Base b = makeT13Base();
			ResourceRef buf = createBuffer(b.registry, 64);
			UploadTable t = makeUploadTable(b.registry, buf, 64);
			bool ok = b.ok && t.ok;
			const Result<Submission> s = beginSubmission(t.commands, b.registry);
			ok = ok && s.ok;
			const VersionInfo* info = b.registry.view().findVersion(buf.handle, t.version);
			const bool uploading = info != nullptr && info->state == VersionState::Uploading && info->uploadCompletion == 1;
			const Result<Version> next = b.registry.newVersion(buf.handle);
			const bool blockedNext = !next.ok && next.code == ErrorCode::VersionUploadInFlight;
			const Commands use = makeUseTable(b, buf, t.version);
			const std::uint64_t digestBefore = b.registry.stateDigest();
			const RegistryStats statsBefore = b.registry.stats();
			ValidationReport report;
			const Status valid = validate(use, b.registry.view(), &report);
			const Result<Submission> useStarted = beginSubmission(use, b.registry);
			const bool useBlocked = !valid.ok && valid.code == ErrorCode::VersionUploadInFlight && valid.commandIndex == 4
				&& !useStarted.ok && useStarted.code == ErrorCode::VersionUploadInFlight && useStarted.commandIndex == 4
				&& b.registry.stateDigest() == digestBefore && sameStats(b.registry.stats(), statsBefore);
			Commands again;
			again.frameId = kFrameId;
			again.blocks.push_back(ByteBlock(64, std::byte{ 0x5A }));
			UploadCmd upload;
			upload.target = ResourceRef{ buf.handle, t.version };
			upload.bytes = 64;
			upload.blockIndex = 0;
			push(again, upload);
			ValidationReport againReport;
			const Status againValid = validate(again, b.registry.view(), &againReport);
			const bool uploadBlocked = !againValid.ok && againValid.code == ErrorCode::VersionUploadInFlight && againValid.commandIndex == 0;
			const Status aborted = b.registry.abortVersionUpload(buf.handle, t.version);
			const VersionInfo* afterAbort = b.registry.view().findVersion(buf.handle, t.version);
			const bool abortOk = aborted.ok && afterAbort != nullptr && afterAbort->state == VersionState::PendingUpload
				&& afterAbort->uploadCompletion == 0;
			Commands retry;
			retry.frameId = kFrameId;
			retry.blocks.push_back(ByteBlock(64, std::byte{ 0x5A }));
			UploadCmd retryUpload;
			retryUpload.target = ResourceRef{ buf.handle, t.version };
			retryUpload.bytes = 64;
			retryUpload.blockIndex = 0;
			push(retry, retryUpload);
			const Result<Submission> retryStarted = beginSubmission(retry, b.registry);
			const bool retryOk = retryStarted.ok && retryStarted.value.page == 1 && retryStarted.value.completion == 2;
			const Status signaled = b.registry.signalCompletion(2);
			const RegistryStats finalStats = b.registry.stats();
			const VersionInfo* finalInfo = b.registry.view().findVersion(buf.handle, t.version);
			const bool finalOk = signaled.ok && finalInfo != nullptr && finalInfo->state == VersionState::Ready && finalInfo->initialized
				&& finalStats.pagesInUse == 0 && finalStats.pagesReleasedTotal == 2 && finalStats.submissionsCompleted == 2
				&& finalStats.liveSubmissions == 0 && finalStats.leasesReleased == finalStats.leasesAcquired;
			ok = ok && uploading && blockedNext && useBlocked && uploadBlocked && abortOk && retryOk && finalOk;
			log.add("uploading-version-blocked", ok, text("uploading=", uploading ? 1 : 0, ",newVersion=", errorCodeName(next.code),
				",use=", errorCodeName(valid.code), "@", valid.commandIndex, ",upload=", errorCodeName(againValid.code),
				",abort=", abortOk ? 1 : 0, ",retryPage=", retryStarted.ok ? retryStarted.value.page : 99,
				",retryCompletion=", retryStarted.ok ? retryStarted.value.completion : 0, ",final=", finalOk ? 1 : 0));
		}

		// ---- retire-delayed: retirement waits for the last lease and last-use marker ----
		{
			T13Base b = makeT13Base();
			ResourceRef old = createBuffer(b.registry, 64);
			const Commands use = makeUseTable(b, old, 1);
			bool ok = b.ok;
			const Result<Submission> s = beginSubmission(use, b.registry);
			ok = ok && s.ok;
			const RegistryStats before = b.registry.stats();
			const Status retired = b.registry.retire(old.handle, 1);
			const RegistryView view = b.registry.view();
			const ResourceInfo* info = view.find(old.handle);
			const bool marked = retired.ok && info != nullptr && info->retiring && info->retireLastUse == 1
				&& b.registry.stats().retiringResources == 1 && b.registry.stats().reclaimedTotal == 0
				&& b.registry.stats().liveResources == before.liveResources;
			bool pollsOk = b.registry.isComplete(1) == false;
			for (int i = 0; i < 3; ++i)
			{
				pollsOk = pollsOk && b.registry.collectRetired() == 0 && b.registry.view().find(old.handle) != nullptr
					&& b.registry.stats().reclaimedTotal == 0;
			}
			const std::uint64_t digestBefore = b.registry.stateDigest();
			const RegistryStats statsBefore = b.registry.stats();
			ValidationReport report;
			const Status valid = validate(use, b.registry.view(), &report);
			const Result<Submission> blocked = beginSubmission(use, b.registry);
			const bool blockedOk = !valid.ok && valid.code == ErrorCode::ResourceRetiring && valid.commandIndex == 4
				&& !blocked.ok && blocked.code == ErrorCode::ResourceRetiring
				&& b.registry.stateDigest() == digestBefore && sameStats(b.registry.stats(), statsBefore);
			const Status signaled = b.registry.signalCompletion(1);
			const RegistryStats after = b.registry.stats();
			const bool reclaimed = signaled.ok && after.reclaimedTotal == 1 && after.retiringResources == 0
				&& after.liveResources == before.liveResources - 1 && after.leasesReleased == 6
				&& after.submissionsCompleted == 1 && after.liveSubmissions == 0 && b.registry.view().find(old.handle) == nullptr;
			ValidationReport staleReport;
			const Status staleValid = validate(use, b.registry.view(), &staleReport);
			const bool staleOk = !staleValid.ok && staleValid.code == ErrorCode::StaleHandle && staleValid.commandIndex == 4;
			ResourceRef fresh = createBuffer(b.registry, 64);
			const bool reusedSlot = fresh.valid() && fresh.handle.slot == old.handle.slot && fresh.handle.generation == old.handle.generation + 1;
			Commands freshUse = makeUseTable(b, fresh, 1);
			const Result<Submission> freshStarted = beginSubmission(freshUse, b.registry);
			const bool freshOk = freshStarted.ok && freshStarted.value.completion == 2;
			const Status freshSignal = b.registry.signalCompletion(2);
			const bool freshDone = freshSignal.ok && b.registry.stats().liveSubmissions == 0;
			ok = ok && marked && pollsOk && blockedOk && reclaimed && staleOk && reusedSlot && freshOk && freshDone;
			log.add("retire-delayed", ok, text("marked=", marked ? 1 : 0, ",polls=", pollsOk ? 1 : 0, ",blocked=", blockedOk ? 1 : 0,
				",reclaimed=", reclaimed ? 1 : 0, ",reclaimedTotal=", after.reclaimedTotal, ",leasesReleased=", after.leasesReleased,
				",reusedSlot=", reusedSlot ? 1 : 0, ",freshCompletion=", freshStarted.ok ? freshStarted.value.completion : 0));
		}

		// ---- retire-double-reclaim: one reclaim, duplicate/stale retire refused, clock monotonic ----
		{
			T13Base b = makeT13Base();
			ResourceRef r = createBuffer(b.registry, 64);
			ResourceRef r2 = createBuffer(b.registry, 64);
			bool ok = b.ok;
			const Status first = b.registry.retire(r.handle, 0);
			const RegistryStats afterFirst = b.registry.stats();
			const Status second = b.registry.retire(r.handle, 0);
			const bool immediate = first.ok && afterFirst.reclaimedTotal == 1 && afterFirst.retiringResources == 0
				&& b.registry.view().find(r.handle) == nullptr && !second.ok && second.code == ErrorCode::StaleHandle;
			const Status pending = b.registry.retire(r2.handle, 5);
			const RegistryStats afterPending = b.registry.stats();
			const Status duplicate = b.registry.retire(r2.handle, 5);
			const bool duplicateOk = pending.ok && afterPending.retiringResources == 1 && afterPending.reclaimedTotal == 1
				&& !duplicate.ok && duplicate.code == ErrorCode::AlreadyRetired
				&& b.registry.collectRetired() == 0 && sameStats(b.registry.stats(), afterPending);
			const Status signaled = b.registry.signalCompletion(5);
			const RegistryStats afterSignal = b.registry.stats();
			const Status afterReclaim = b.registry.retire(r2.handle, 5);
			const bool reclaimedOnce = signaled.ok && afterSignal.reclaimedTotal == 2 && afterSignal.retiringResources == 0
				&& b.registry.view().find(r2.handle) == nullptr && !afterReclaim.ok && afterReclaim.code == ErrorCode::StaleHandle
				&& b.registry.collectRetired() == 0;
			const Status releaseStale = b.registry.releaseLease(r2.handle, 1);
			const Status releaseIdle = b.registry.releaseLease(b.tex.handle, 1);
			const bool leaseErrors = !releaseStale.ok && releaseStale.code == ErrorCode::StaleHandle
				&& !releaseIdle.ok && releaseIdle.code == ErrorCode::InvalidArgument;
			const RegistryStats beforeClock = b.registry.stats();
			const Status clock0 = b.registry.signalCompletion(0);
			const Status clockPast = b.registry.signalCompletion(4);
			const Status clockSame = b.registry.signalCompletion(5);
			const bool clockOk = !clock0.ok && clock0.code == ErrorCode::CompletionNotAdvancing
				&& !clockPast.ok && clockPast.code == ErrorCode::CompletionNotAdvancing
				&& !clockSame.ok && clockSame.code == ErrorCode::CompletionNotAdvancing
				&& sameStats(b.registry.stats(), beforeClock);
			ok = ok && immediate && duplicateOk && reclaimedOnce && leaseErrors && clockOk;
			log.add("retire-double-reclaim", ok, text("immediate=", immediate ? 1 : 0, ",duplicate=", duplicateOk ? 1 : 0,
				",reclaimedOnce=", reclaimedOnce ? 1 : 0, ",reclaimedTotal=", afterSignal.reclaimedTotal,
				",leaseErrors=", leaseErrors ? 1 : 0, ",clock=", clockOk ? 1 : 0));
		}

		// ---- generation-growth: slot reuse advances the generation and invalidates old handles ----
		{
			T13Base b = makeT13Base();
			ResourceRef g1 = createBuffer(b.registry, 64);
			bool ok = b.ok && g1.valid();
			const Handle h1 = g1.handle;
			const Status retired1 = b.registry.retire(g1.handle, 0);
			ResourceRef g2 = createBuffer(b.registry, 64);
			const bool reuse1 = retired1.ok && g2.valid() && g2.handle.slot == h1.slot && g2.handle.generation == h1.generation + 1;
			Commands oldUse = makeUseTable(b, g1, 1);
			ValidationReport oldReport;
			const Status oldValid = validate(oldUse, b.registry.view(), &oldReport);
			const bool oldRejected = !oldValid.ok && oldValid.code == ErrorCode::StaleHandle && oldValid.commandIndex == 4;
			Commands newUse = makeUseTable(b, g2, 1);
			ValidationReport newReport;
			const Status newValid = validate(newUse, b.registry.view(), &newReport);
			const bool newAccepted = newValid.ok && newReport.ok;
			const Status retired2 = b.registry.retire(g2.handle, 0);
			ResourceRef g3 = createBuffer(b.registry, 64);
			const bool reuse2 = retired2.ok && g3.valid() && g3.handle.slot == h1.slot && g3.handle.generation == h1.generation + 2;
			ValidationReport h1Report;
			ValidationReport h2Report;
			ValidationReport h3Report;
			const Status v1 = validate(makeUseTable(b, g1, 1), b.registry.view(), &h1Report);
			const Status v2 = validate(makeUseTable(b, g2, 1), b.registry.view(), &h2Report);
			const Status v3 = validate(makeUseTable(b, g3, 1), b.registry.view(), &h3Report);
			const bool generations = !v1.ok && v1.code == ErrorCode::StaleHandle && !v2.ok && v2.code == ErrorCode::StaleHandle
				&& v3.ok && h3Report.ok;
			ok = ok && reuse1 && oldRejected && newAccepted && reuse2 && generations;
			log.add("generation-growth", ok, text("slot=", h1.slot, ",gen1=", h1.generation, ",gen2=", g2.handle.generation,
				",gen3=", g3.handle.generation, ",oldRejected=", oldRejected ? 1 : 0, ",newAccepted=", newAccepted ? 1 : 0,
				",generations=", generations ? 1 : 0));
		}

		// ---- old-resource-not-used: a retiring resource is refused and its slot stays reserved ----
		{
			T13Base b = makeT13Base();
			ResourceRef old = createBuffer(b.registry, 64);
			const Commands use = makeUseTable(b, old, 1);
			bool ok = b.ok;
			const Result<Submission> s = beginSubmission(use, b.registry);
			ok = ok && s.ok;
			const Status retired = b.registry.retire(old.handle, 1);
			const std::uint64_t digestBefore = b.registry.stateDigest();
			const RegistryStats statsBefore = b.registry.stats();
			ValidationReport report;
			const Status valid = validate(use, b.registry.view(), &report);
			const Result<Submission> blocked = beginSubmission(use, b.registry);
			const bool blockedOk = retired.ok && !valid.ok && valid.code == ErrorCode::ResourceRetiring && valid.commandIndex == 4
				&& !blocked.ok && blocked.code == ErrorCode::ResourceRetiring
				&& b.registry.stateDigest() == digestBefore && sameStats(b.registry.stats(), statsBefore)
				&& statsBefore.leasesAcquired == 6;
			const Status signaled = b.registry.signalCompletion(1);
			ResourceRef fresh = createBuffer(b.registry, 64);
			const bool reused = fresh.valid() && fresh.handle.slot == old.handle.slot && fresh.handle.generation == old.handle.generation + 1;
			ValidationReport oldReport;
			const Status oldValid = validate(makeUseTable(b, old, 1), b.registry.view(), &oldReport);
			const bool oldStale = !oldValid.ok && oldValid.code == ErrorCode::StaleHandle;
			Commands freshUse = makeUseTable(b, fresh, 1);
			const Result<Submission> freshStarted = beginSubmission(freshUse, b.registry);
			const bool freshOk = freshStarted.ok && freshStarted.value.completion == 2;
			const Status freshSignal = b.registry.signalCompletion(2);
			ok = ok && blockedOk && signaled.ok && reused && oldStale && freshOk && freshSignal.ok;
			log.add("old-resource-not-used", ok, text("blocked=", blockedOk ? 1 : 0, ",leasesAcquired=", statsBefore.leasesAcquired,
				",reusedSlot=", reused ? 1 : 0, ",oldStale=", oldStale ? 1 : 0,
				",freshCompletion=", freshStarted.ok ? freshStarted.value.completion : 0));
		}

		// ---- retire-full: all pages busy, control queue full, marker arrives after reuse window ----
		{
			T13Base b = makeT13Base();
			ResourceRef old = createBuffer(b.registry, 64);
			ResourceRef bufA = createBuffer(b.registry, 64);
			ResourceRef bufB = createBuffer(b.registry, 64);
			ResourceRef bufC = createBuffer(b.registry, 64);
			bool ok = b.ok;
			UploadTable tA = makeUploadTable(b.registry, bufA, 64);
			UploadTable tB = makeUploadTable(b.registry, bufB, 64);
			UploadTable tC = makeUploadTable(b.registry, bufC, 64);
			ok = ok && tA.ok && tB.ok && tC.ok;
			const Result<Submission> sA = beginSubmission(tA.commands, b.registry);
			const Result<Submission> sB = beginSubmission(tB.commands, b.registry);
			Commands c3 = makeUploadAndUseTable(b, bufC, tC.version, 64, old, 1);
			const Result<Submission> sC = beginSubmission(c3, b.registry);
			ok = ok && sA.ok && sB.ok && sC.ok;
			const bool started = sA.ok && sB.ok && sC.ok && sA.value.completion == 1 && sB.value.completion == 2
				&& sC.value.completion == 3 && sA.value.page == 0 && sB.value.page == 1 && sC.value.page == 2;
			const RegistryStats beforeRetire = b.registry.stats();
			const Status retired = b.registry.retire(old.handle, 3);
			const RegistryStats afterRetire = b.registry.stats();
			const ResourceInfo* oldInfo = b.registry.view().find(old.handle);
			const bool marked = retired.ok && oldInfo != nullptr && oldInfo->retiring && oldInfo->retireLastUse == 3
				&& afterRetire.retiringResources == 1 && afterRetire.reclaimedTotal == 0
				&& afterRetire.liveResources == beforeRetire.liveResources
				&& afterRetire.pagesAcquiredTotal == 3 && afterRetire.submissionsStarted == 3
				&& afterRetire.leasesAcquired == 9 && afterRetire.pagesInUse == 3
				&& !b.registry.isComplete(3) && b.registry.collectRetired() == 0;
			// the slot is not reused while the marker is still pending
			ResourceRef fresh = createBuffer(b.registry, 64);
			const bool noReuseBefore = fresh.valid() && fresh.handle.slot != old.handle.slot;
			const std::uint64_t digestBefore = b.registry.stateDigest();
			const RegistryStats statsBefore = b.registry.stats();
			ValidationReport report;
			const Status valid = validate(makeUseTable(b, old, 1), b.registry.view(), &report);
			const Result<Submission> blocked = beginSubmission(makeUseTable(b, old, 1), b.registry);
			const bool blockedOk = !valid.ok && valid.code == ErrorCode::ResourceRetiring && valid.commandIndex == 4
				&& !blocked.ok && blocked.code == ErrorCode::ResourceRetiring
				&& b.registry.stateDigest() == digestBefore && sameStats(b.registry.stats(), statsBefore);
			// page 0 frees first; the marker is still pending
			const Status sig1 = b.registry.signalCompletion(1);
			const RegistryStats after1 = b.registry.stats();
			const bool firstPage = sig1.ok && after1.pagesInUse == 2 && after1.pagesReleasedTotal == 1
				&& after1.submissionsCompleted == 1 && after1.liveSubmissions == 2
				&& after1.retiringResources == 1 && after1.reclaimedTotal == 0
				&& b.registry.view().find(old.handle) != nullptr && !b.registry.isComplete(3) && b.registry.collectRetired() == 0;
			ResourceRef fresh2 = createBuffer(b.registry, 64);
			const bool noReuseAfter1 = fresh2.valid() && fresh2.handle.slot != old.handle.slot;
			// page 1 frees next; the marker is still pending
			const Status sig2 = b.registry.signalCompletion(2);
			const RegistryStats after2 = b.registry.stats();
			const bool secondPage = sig2.ok && after2.pagesInUse == 1 && after2.pagesReleasedTotal == 2
				&& after2.submissionsCompleted == 2 && after2.liveSubmissions == 1
				&& after2.retiringResources == 1 && after2.reclaimedTotal == 0
				&& b.registry.view().find(old.handle) != nullptr && !b.registry.isComplete(3) && b.registry.collectRetired() == 0;
			ValidationReport stillReport;
			const Status stillValid = validate(makeUseTable(b, old, 1), b.registry.view(), &stillReport);
			const bool stillBlocked = !stillValid.ok && stillValid.code == ErrorCode::ResourceRetiring;
			// the marker arrives: the last page frees and the resource is reclaimed once
			const Status sig3 = b.registry.signalCompletion(3);
			const RegistryStats after3 = b.registry.stats();
			const bool reclaimed = sig3.ok && after3.pagesInUse == 0 && after3.pagesReleasedTotal == 3
				&& after3.submissionsCompleted == 3 && after3.liveSubmissions == 0
				&& after3.retiringResources == 0 && after3.reclaimedTotal == 1
				// fresh and fresh2 added two live buffers; old is the one reclaimed
				&& after3.liveResources == beforeRetire.liveResources + 1 && after3.leasesReleased == 9
				&& b.registry.view().find(old.handle) == nullptr && b.registry.isComplete(3) && b.registry.collectRetired() == 0;
			ValidationReport staleReport;
			const Status staleValid = validate(makeUseTable(b, old, 1), b.registry.view(), &staleReport);
			const Status staleRetire = b.registry.retire(old.handle, 3);
			const bool staleOk = !staleValid.ok && staleValid.code == ErrorCode::StaleHandle
				&& !staleRetire.ok && staleRetire.code == ErrorCode::StaleHandle;
			// the slot is reused with the next generation; the retire did not consume a completion
			ResourceRef reused = createBuffer(b.registry, 64);
			const bool reusedOk = reused.valid() && reused.handle.slot == old.handle.slot
				&& reused.handle.generation == old.handle.generation + 1;
			ValidationReport reusedOldReport;
			const Status reusedOldValid = validate(makeUseTable(b, old, 1), b.registry.view(), &reusedOldReport);
			const bool reusedOldStale = !reusedOldValid.ok && reusedOldValid.code == ErrorCode::StaleHandle;
			Commands reusedUse = makeUseTable(b, reused, 1);
			const Result<Submission> reusedStarted = beginSubmission(reusedUse, b.registry);
			const bool reusedStartedOk = reusedStarted.ok && reusedStarted.value.completion == 4;
			const Status reusedSignal = b.registry.signalCompletion(4);
			// a marker that never arrives keeps the resource retiring and its slot reserved
			ResourceRef stuck = createBuffer(b.registry, 64);
			Commands stuckUse = makeUseTable(b, stuck, 1);
			const Result<Submission> stuckStarted = beginSubmission(stuckUse, b.registry);
			const Completion never = b.registry.allocateCompletion();
			const Status stuckRetired = b.registry.retire(stuck.handle, never);
			const std::uint64_t stuckDigest = b.registry.stateDigest();
			const RegistryStats stuckStats = b.registry.stats();
			bool stuckOk = stuckStarted.ok && stuckStarted.value.completion == 5 && never == stuckStarted.value.completion + 1 && stuckRetired.ok
				&& !b.registry.isComplete(never) && b.registry.view().find(stuck.handle) != nullptr;
			for (int i = 0; i < 4; ++i)
			{
				stuckOk = stuckOk && b.registry.collectRetired() == 0 && b.registry.stats().reclaimedTotal == 1
					&& b.registry.view().find(stuck.handle) != nullptr
					&& b.registry.view().find(stuck.handle)->retiring && b.registry.stateDigest() == stuckDigest
					&& sameStats(b.registry.stats(), stuckStats);
			}
			ResourceRef other = createBuffer(b.registry, 64);
			const bool stuckNoReuse = other.valid() && other.handle.slot != stuck.handle.slot;
			ValidationReport stuckReport;
			const Status stuckValid = validate(makeUseTable(b, stuck, 1), b.registry.view(), &stuckReport);
			const bool stuckBlocked = !stuckValid.ok && stuckValid.code == ErrorCode::ResourceRetiring;
			const Status stuckSignal = b.registry.signalCompletion(never);
			const RegistryStats finalStats = b.registry.stats();
			const bool stuckReclaimed = stuckSignal.ok && finalStats.reclaimedTotal == 2 && finalStats.retiringResources == 0
				&& finalStats.liveSubmissions == 0 && finalStats.leasesReleased == finalStats.leasesAcquired
				&& b.registry.view().find(stuck.handle) == nullptr;
			ok = ok && started && marked && noReuseBefore && blockedOk && firstPage && noReuseAfter1 && secondPage
				&& stillBlocked && reclaimed && staleOk && reusedOk && reusedOldStale && reusedStartedOk && reusedSignal.ok
				&& stuckOk && stuckNoReuse && stuckBlocked && stuckReclaimed;
			log.add("retire-full", ok, text("started=", started ? 1 : 0, ",marked=", marked ? 1 : 0, ",noReuse=", noReuseBefore ? 1 : 0,
				",blocked=", blockedOk ? 1 : 0, ",page1=", firstPage ? 1 : 0, ",page2=", secondPage ? 1 : 0,
				",stillBlocked=", stillBlocked ? 1 : 0, ",reclaimed=", reclaimed ? 1 : 0, ",reclaimedTotal=", after3.reclaimedTotal,
				",reused=", reusedOk ? 1 : 0, ",reusedCompletion=", reusedStarted.ok ? reusedStarted.value.completion : 0,
				",never=", never, ",stuck=", stuckOk ? 1 : 0, ",stuckReclaimed=", stuckReclaimed ? 1 : 0));
		}
	}
}

namespace GL_RUNTIME
{
	bool runFrameRhiVerification(const std::string& rhiCase, const std::string& runId)
	{
		(void)runId;
		std::string caseId;
		const char* checkCase = nullptr;
		if (rhiCase == "invalid")
		{
			caseId = "T12";
			checkCase = "rhi/invalid";
		}
		else if (rhiCase == "retire")
		{
			caseId = "T13";
			checkCase = "rhi/retire";
		}
		else
		{
			std::cout << "FrameCheck id=" << rhiCase << " case=unknown execution=single passed=no" << std::endl;
			return false;
		}
		SubcheckLog log;
		log.caseId = caseId;
		try
		{
			if (caseId == "T12") runT12(log);
			else runT13(log);
		}
		catch (const std::exception& error)
		{
			log.add("exception", false, error.what());
		}
		catch (...)
		{
			log.add("exception", false, "unknown");
		}
		emitFrameCheck(log, checkCase);
		return log.count > 0 && log.allPassed;
	}
}
