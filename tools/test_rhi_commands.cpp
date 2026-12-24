// tools/test_rhi_commands.cpp
//
// Pure-CPU unit test for the M5a RHI layer:
//   renderer/rhi/Commands.{h,cpp}          command value model + validate() + beginSubmission() + encode()
//   renderer/rhi/ResourceRegistry.{h,cpp}  handles / versions / leases / upload pages / completion clock
//
// No GL context, no window, no engine linkage: the whole file only needs the two RHI
// translation units and the header-only PreparedFrame data model (ViewPreparation.h).
//
// Output contract: a single summary line
//   RHI commands test: checks=<N> passed=yes
// and exit code 0 on success; any failed check prints a FAIL line and exits 1.

#include "renderer/rhi/Commands.h"
#include "renderer/rhi/ResourceRegistry.h"
#include "renderer/scene/ViewPreparation.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

using namespace GL_RHI;

// ---------------------------------------------------------------------------
// Test harness
// ---------------------------------------------------------------------------

static int g_checks = 0;
static int g_failures = 0;
static const char* g_test = "";

static void checkImpl(bool cond, const char* what, int line)
{
	++g_checks;
	if (!cond)
	{
		++g_failures;
		std::printf("FAIL [%s] %s (line %d)\n", g_test, what, line);
	}
}
#define CHECK(cond) checkImpl((cond), #cond, __LINE__)

[[noreturn]] static void fatal(const char* what)
{
	std::printf("FATAL: %s\n", what);
	std::exit(2);
}

static Handle mustCreate(Result<Handle> r, const char* what)
{
	if (!r.ok) fatal(what);
	return r.value;
}

// ---------------------------------------------------------------------------
// Shared descriptors / fixture
// ---------------------------------------------------------------------------

static ResourceRef ref(Handle h, Version v = 1) { return ResourceRef{ h, v }; }

static ResourceDesc bufferDesc(std::uint64_t bytes)
{
	ResourceDesc d;
	d.kind = ResourceKind::Buffer;
	d.sizeBytes = bytes;
	return d;
}

static ResourceDesc textureDesc(std::uint32_t w, std::uint32_t h, PixelFormat format, bool color, bool depth)
{
	ResourceDesc d;
	d.kind = ResourceKind::Texture;
	d.format = format;
	d.width = w;
	d.height = h;
	d.mips = 1;
	d.layers = 1;
	d.colorAttachment = color;
	d.depthAttachment = depth;
	d.sampled = true;
	return d;
}

static ResourceDesc geometryDesc(std::uint64_t indexCount, std::uint8_t elementSize, std::uint64_t instanceCapacity)
{
	ResourceDesc d;
	d.kind = ResourceKind::Geometry;
	d.indexCount = indexCount;
	d.indexElementSize = elementSize;
	d.instanceCapacity = instanceCapacity;
	d.sizeBytes = indexCount * elementSize;
	return d;
}

static ResourceDesc kindDesc(ResourceKind kind)
{
	ResourceDesc d;
	d.kind = kind;
	return d;
}

static constexpr std::uint64_t kTexW = 64;
static constexpr std::uint64_t kTexH = 64;
static constexpr std::uint64_t kRgba16fBytes = kTexW * kTexH * 8;
static constexpr std::uint64_t kRgba8Bytes = kTexW * kTexH * 4;

struct Fixture
{
	ResourceRegistry reg;

	Handle color;         // 64x64 RGBA16F, color attachment, initialized
	Handle depth;         // 64x64 Depth24, depth attachment, uninitialized (rendered)
	Handle resolveTarget; // 64x64 RGBA16F, color, uninitialized
	Handle finalTarget;   // 64x64 RGBA8, color, uninitialized
	Handle pipeline;
	Handle material;
	Handle geometryInst;   // 36 indices x 4 bytes, instance capacity 8
	Handle geometry16;     // 6 indices x 2 bytes, non-instanced
	Handle geometryNoInst; // 3 indices x 4 bytes, non-instanced
	Handle constants;      // 256-byte buffer
	Handle uploadBuf;      // 64-byte buffer, ready v1
	Handle uploadTex;      // 64x64 RGBA16F, color, ready v1
	Handle uploadGeo;      // geometry 36x4 cap 8, ready v1
	Handle captureTex;     // 64x64 RGBA8, color, initialized
	Handle uninitColor;    // 64x64 RGBA16F, color, uninitialized
	Handle smallColor;     // 32x32 RGBA16F, color, initialized
	Handle depthAsColor;   // 64x64 Depth24, depth attachment (not color)
	Handle colorAsDepth;   // 64x64 RGBA16F, color attachment (not depth)

	Fixture()
	{
		color = mustCreate(reg.create(textureDesc(64, 64, PixelFormat::RGBA16F, true, false), kRgba16fBytes), "create color");
		depth = mustCreate(reg.create(textureDesc(64, 64, PixelFormat::Depth24, false, true), 0), "create depth");
		resolveTarget = mustCreate(reg.create(textureDesc(64, 64, PixelFormat::RGBA16F, true, false), 0), "create resolveTarget");
		finalTarget = mustCreate(reg.create(textureDesc(64, 64, PixelFormat::RGBA8, true, false), 0), "create finalTarget");
		pipeline = mustCreate(reg.create(kindDesc(ResourceKind::Pipeline)), "create pipeline");
		material = mustCreate(reg.create(kindDesc(ResourceKind::Material)), "create material");
		geometryInst = mustCreate(reg.create(geometryDesc(36, 4, 8), 144), "create geometryInst");
		geometry16 = mustCreate(reg.create(geometryDesc(6, 2, 0), 12), "create geometry16");
		geometryNoInst = mustCreate(reg.create(geometryDesc(3, 4, 0), 12), "create geometryNoInst");
		constants = mustCreate(reg.create(bufferDesc(256), 256), "create constants");
		uploadBuf = mustCreate(reg.create(bufferDesc(64), 64), "create uploadBuf");
		uploadTex = mustCreate(reg.create(textureDesc(64, 64, PixelFormat::RGBA16F, true, false), kRgba16fBytes), "create uploadTex");
		uploadGeo = mustCreate(reg.create(geometryDesc(36, 4, 8), 144), "create uploadGeo");
		captureTex = mustCreate(reg.create(textureDesc(64, 64, PixelFormat::RGBA8, true, false), kRgba8Bytes), "create captureTex");
		uninitColor = mustCreate(reg.create(textureDesc(64, 64, PixelFormat::RGBA16F, true, false), 0), "create uninitColor");
		smallColor = mustCreate(reg.create(textureDesc(32, 32, PixelFormat::RGBA16F, true, false), 32ull * 32ull * 8ull), "create smallColor");
		depthAsColor = mustCreate(reg.create(textureDesc(64, 64, PixelFormat::Depth24, false, true), 0), "create depthAsColor");
		colorAsDepth = mustCreate(reg.create(textureDesc(64, 64, PixelFormat::RGBA16F, true, false), kRgba16fBytes), "create colorAsDepth");
	}
};

static BeginPassCmd makeBegin(PassId pass, Id viewId, std::vector<ResourceRef> colors, ResourceRef depth = {}, ClearDesc clear = {}, std::vector<AccessDecl> access = {})
{
	BeginPassCmd b;
	b.pass = pass;
	b.viewId = viewId;
	b.viewport = Viewport{ 0, 0, 64, 64 };
	b.colors = std::move(colors);
	b.depth = depth;
	b.clear = clear;
	b.access = std::move(access);
	return b;
}

static ClearDesc fullClear()
{
	ClearDesc c;
	c.flags = ClearFlags::Color | ClearFlags::Depth;
	c.color = { 0.1f, 0.2f, 0.3f, 1.0f };
	c.depth = 1.0f;
	return c;
}

static DrawCmd plainDraw(std::uint64_t indexCount)
{
	DrawCmd d;
	d.indexType = IndexType::UInt32;
	d.indexOffset = 0;
	d.indexCount = indexCount;
	d.instanceOffset = 0;
	d.instanceCount = 1;
	d.topology = PrimitiveTopology::TriangleList;
	return d;
}

static void armUploadBuf(Fixture& f)
{
	Result<Version> nv = f.reg.newVersion(f.uploadBuf);
	if (!nv.ok || nv.value != 2) fatal("arm uploadBuf v2");
}

// Canonical 15-command list: upload -> pass (opaque, transparent, instanced, zero-instance
// skip) -> resolve -> composite -> ui -> capture -> present.
// Requires armUploadBuf(f) first; every other referenced resource is ready at v1.
//
//  index  command
//    0    Upload uploadBuf v2 (8 bytes of block 0)
//    1    BeginPass pass 1 / view 7 / colors {color} / depth {depth} / clear Color|Depth
//    2    BindPipeline pipeline
//    3    BindMaterial material
//    4    BindGeometry geometryInst
//    5    BindConstants constants slot 0 offset 0 size 64
//    6    Draw indexCount 36 instanceCount 1
//    7    Draw indexCount 36 instanceCount 3
//    8    Draw indexCount 36 instanceCount 0   (skipped: ZeroInstances)
//    9    EndPass 1
//   10    Resolve color -> resolveTarget, samples 4
//   11    Composite resolveTarget -> finalTarget
//   12    UiState view 7
//   13    Capture frame 42 from finalTarget, AfterUi
//   14    Present view 7
static Commands baseList(const Fixture& f)
{
	Commands c;
	c.frameId = 42;
	c.sceneEpoch = 7;
	c.blocks.push_back(ByteBlock(16, std::byte{ 0xAB }));

	UploadRecord u;
	u.target = ref(f.uploadBuf, 2);
	u.targetOffset = 0;
	u.bytes = 8;
	u.blockIndex = 0;
	u.blockOffset = 0;
	c.list.emplace_back(u);

	c.list.emplace_back(makeBegin(1, 7, { ref(f.color) }, ref(f.depth), fullClear()));
	c.list.emplace_back(BindPipelineCmd{ ref(f.pipeline) });
	c.list.emplace_back(BindMaterialCmd{ ref(f.material) });
	c.list.emplace_back(BindGeometryCmd{ ref(f.geometryInst) });
	c.list.emplace_back(BindConstantsCmd{ ref(f.constants), 0, 0, 64 });
	c.list.emplace_back(plainDraw(36));

	DrawCmd inst = plainDraw(36);
	inst.instanceCount = 3;
	c.list.emplace_back(inst);

	DrawCmd zero = plainDraw(36);
	zero.instanceCount = 0;
	c.list.emplace_back(zero);

	c.list.emplace_back(EndPassCmd{ 1 });

	ResolveCmd r;
	r.source = ref(f.color);
	r.target = ref(f.resolveTarget);
	r.samples = 4;
	r.region = RectI{ 0, 0, 64, 64 };
	c.list.emplace_back(r);

	CompositeCmd comp;
	comp.source = ref(f.resolveTarget);
	comp.target = ref(f.finalTarget);
	comp.samples = 1;
	comp.region = RectI{ 0, 0, 64, 64 };
	c.list.emplace_back(comp);

	UiStateCmd ui;
	ui.viewId = 7;
	ui.visible = true;
	ui.region = RectI{ 0, 0, 64, 64 };
	c.list.emplace_back(ui);

	CaptureCmd cap;
	cap.frameId = 42;
	cap.source = ref(f.finalTarget);
	cap.stage = CaptureStage::AfterUi;
	cap.region = RectI{ 0, 0, 64, 64 };
	c.list.emplace_back(cap);

	c.list.emplace_back(PresentCmd{ 7 });
	return c;
}

static Commands uploadList(const ResourceRef& target, std::uint64_t bytes, std::uint32_t blockIndex = 0, std::uint64_t blockOffset = 0, std::uint64_t targetOffset = 0, std::size_t blockSize = 64)
{
	Commands c;
	c.frameId = 1;
	c.blocks.push_back(ByteBlock(blockSize, std::byte{ 0x33 }));
	UploadRecord u;
	u.target = target;
	u.targetOffset = targetOffset;
	u.bytes = bytes;
	u.blockIndex = blockIndex;
	u.blockOffset = blockOffset;
	c.list.emplace_back(u);
	return c;
}

static Commands resolveOnlyList(const Fixture& f, Id frameId)
{
	Commands c;
	c.frameId = frameId;
	ResolveCmd r;
	r.source = ref(f.color);
	r.target = ref(f.resolveTarget);
	r.samples = 4;
	r.region = RectI{ 0, 0, 64, 64 };
	c.list.emplace_back(r);
	return c;
}

static bool sameStats(const RegistryStats& a, const RegistryStats& b)
{
	return a.liveResources == b.liveResources && a.retiringResources == b.retiringResources && a.freeSlots == b.freeSlots
		&& a.pagesInUse == b.pagesInUse && a.pagesAcquiredTotal == b.pagesAcquiredTotal && a.pagesReleasedTotal == b.pagesReleasedTotal
		&& a.reclaimedTotal == b.reclaimedTotal && a.submissionsStarted == b.submissionsStarted && a.submissionsCompleted == b.submissionsCompleted
		&& a.leasesAcquired == b.leasesAcquired && a.leasesReleased == b.leasesReleased && a.liveSubmissions == b.liveSubmissions;
}

// ---------------------------------------------------------------------------
// validate() helpers
// ---------------------------------------------------------------------------

static void expectError(const Fixture& f, const Commands& c, ErrorCode code, int index, const char* what)
{
	ValidationReport rep;
	rep.ok = true;
	rep.commandsAccepted = 0xFFFFu;
	rep.passCount = 0xFFFFu;
	Status st = validate(c, f.reg.view(), &rep);
	++g_checks;
	if (st.ok || st.code != code || (index >= 0 && static_cast<int>(st.commandIndex) != index))
	{
		++g_failures;
		std::printf("FAIL [%s] %s: expected %s@%d, got ok=%d %s@%u (%s)\n", g_test, what, errorCodeName(code), index, static_cast<int>(st.ok), errorCodeName(st.code), st.commandIndex, st.detail.c_str());
		return;
	}
	if (rep.ok || rep.commandsAccepted != 0xFFFFu)
	{
		// Once a command is rejected the report must not claim success or a full accept count.
		// (The validator stops at the offending command: commandsAccepted < list.size().)
		++g_checks;
		if (rep.ok)
		{
			++g_failures;
			std::printf("FAIL [%s] %s: failure report still has ok=true\n", g_test, what);
		}
	}
}

// ---------------------------------------------------------------------------
// 1. Command value model
// ---------------------------------------------------------------------------

static void testCommandModel()
{
	g_test = "command-model";

	// The variant is the single source of truth: default Command is Empty.
	CHECK(commandKindOf(Command{}) == CommandKind::Empty);
	CHECK(std::holds_alternative<std::monostate>(Command{}.payload));

	BeginPassCmd begin;
	begin.pass = 3;
	begin.viewId = 9;
	Command cBegin(begin);
	CHECK(commandKindOf(cBegin) == CommandKind::BeginPass);
	CHECK(std::get<BeginPassCmd>(cBegin.payload).pass == 3);
	CHECK(std::get<BeginPassCmd>(cBegin.payload).viewId == 9);

	CHECK(commandKindOf(Command{ EndPassCmd{ 3 } }) == CommandKind::EndPass);
	CHECK(commandKindOf(Command{ BindPipelineCmd{} }) == CommandKind::BindPipeline);
	CHECK(commandKindOf(Command{ BindGeometryCmd{} }) == CommandKind::BindGeometry);
	CHECK(commandKindOf(Command{ BindMaterialCmd{} }) == CommandKind::BindMaterial);
	CHECK(commandKindOf(Command{ BindConstantsCmd{} }) == CommandKind::BindConstants);
	CHECK(commandKindOf(Command{ DrawCmd{} }) == CommandKind::Draw);
	CHECK(commandKindOf(Command{ UploadRecord{} }) == CommandKind::Upload);
	CHECK(commandKindOf(Command{ ResolveCmd{} }) == CommandKind::Resolve);
	CHECK(commandKindOf(Command{ CompositeCmd{} }) == CommandKind::Composite);
	CHECK(commandKindOf(Command{ UiStateCmd{} }) == CommandKind::UiState);
	CHECK(commandKindOf(Command{ CaptureCmd{} }) == CommandKind::Capture);
	CHECK(commandKindOf(Command{ PresentCmd{} }) == CommandKind::Present);

	// Commands owns all of its storage: copies are deep and independent (no surviving
	// pointers into another list, no GL names, no callbacks).
	Fixture f;
	armUploadBuf(f);
	Commands original = baseList(f);
	Commands copy = original;
	std::get<DrawCmd>(copy.list[6].payload).indexCount = 3;
	copy.blocks[0][0] = std::byte{ 0x11 };
	copy.list.pop_back();
	CHECK(std::get<DrawCmd>(original.list[6].payload).indexCount == 36);
	CHECK(original.blocks[0][0] == std::byte{ 0xAB });
	CHECK(original.list.size() == 15);
	CHECK(copy.list.size() == 14);

	// Moves transfer ownership without changing the data.
	Commands moved = std::move(copy);
	CHECK(moved.list.size() == 14);
	CHECK(std::get<DrawCmd>(moved.list[6].payload).indexCount == 3);

	static_assert(std::is_copy_constructible_v<Commands>);
	static_assert(std::is_move_constructible_v<Commands>);
	static_assert(std::is_trivially_copyable_v<Handle>);
	static_assert(std::is_trivially_copyable_v<ResourceRef>);
	static_assert(std::is_trivially_copyable_v<UploadRecord>);
	static_assert(std::is_trivially_copyable_v<VersionLease>);
	static_assert(!std::is_pointer_v<std::variant_alternative_t<0, CommandPayload>>);
	static_assert(sizeof(Handle) == 8);

	// Defaults.
	CHECK(Command{}.payload.index() == 0);
	Commands empty;
	CHECK(empty.frameId == 0 && empty.sceneEpoch == 0 && empty.frameDigest == 0);
	CHECK(empty.list.empty() && empty.blocks.empty());
	DrawCmd d;
	CHECK(d.indexType == IndexType::UInt32 && d.topology == PrimitiveTopology::TriangleList);
	CHECK(d.instanceCount == 1 && d.indexCount == 0);
	ClearDesc cl;
	CHECK(cl.flags == ClearFlags::None && cl.depth == 1.0f && cl.stencil == 0);

	CHECK(std::string(skipReasonName(SkipReason::ZeroInstances)) == "ZeroInstances");
	CHECK(std::string(skipReasonName(SkipReason::NoSceneDepth)) == "NoSceneDepth");
	CHECK(hasAccess(AccessFlags::ReadWrite, AccessFlags::Read));
	CHECK(hasAccess(AccessFlags::ReadWrite, AccessFlags::Write));
	CHECK(!hasAccess(AccessFlags::Read, AccessFlags::Write));
	CHECK(hasClear(ClearFlags::Color | ClearFlags::Depth, ClearFlags::Depth));
	CHECK(!hasClear(ClearFlags::Color, ClearFlags::Depth));
}

// ---------------------------------------------------------------------------
// 2. ResourceRegistry: handles, versions, leases
// ---------------------------------------------------------------------------

static void testRegistryBasics()
{
	g_test = "registry-basics";
	ResourceRegistry reg;
	RegistryStats s0 = reg.stats();
	CHECK(s0.liveResources == 0 && s0.freeSlots == 0 && s0.pagesInUse == 0 && s0.liveSubmissions == 0);
	CHECK(reg.completedPoint() == 0);
	CHECK(reg.isComplete(0));
	CHECK(!reg.isComplete(1));
	CHECK(reg.pageCount() == 3);
	for (std::uint32_t i = 0; i < reg.pageCount(); ++i) CHECK(!reg.pageInfo(i).inUse);

	// Buffer: non-texture resources are initialized by definition.
	Result<Handle> rb = reg.create(bufferDesc(64));
	CHECK(rb.ok);
	Handle buf = rb.value;
	CHECK(buf.slot == 1 && buf.generation == 1);
	{
		RegistryView v = reg.view();
		const ResourceInfo* info = v.find(buf);
		CHECK(info != nullptr);
		if (info != nullptr)
		{
			CHECK(info->kind == ResourceKind::Buffer);
			CHECK(info->currentVersion == 1);
			CHECK(info->versions.size() == 1);
			CHECK(info->versions[0].state == VersionState::Ready);
			CHECK(info->versions[0].initialized);
			CHECK(!info->retiring);
		}
		CHECK(v.findVersion(buf, 1) != nullptr);
		CHECK(v.findVersion(buf, 2) == nullptr);
		CHECK(v.find(Handle{ 1, 2 }) == nullptr);
		CHECK(v.find(Handle{}) == nullptr);
	}

	// Texture: initialized only when initial bytes were supplied.
	Handle tex0 = mustCreate(reg.create(textureDesc(4, 4, PixelFormat::RGBA8, true, false), 0), "create tex0");
	Handle tex1 = mustCreate(reg.create(textureDesc(4, 4, PixelFormat::RGBA8, true, false), 64), "create tex1");
	CHECK(tex0.slot == 2 && tex1.slot == 3);
	{
		RegistryView v = reg.view();
		CHECK(!v.findVersion(tex0, 1)->initialized);
		CHECK(v.findVersion(tex1, 1)->initialized);
	}

	// Invalid descriptors are rejected and consume no slot.
	CHECK(reg.create(bufferDesc(0)).code == ErrorCode::InvalidArgument);
	CHECK(reg.create(textureDesc(0, 4, PixelFormat::RGBA8, true, false)).code == ErrorCode::InvalidArgument);
	CHECK(reg.create(textureDesc(4, 4, PixelFormat::Unknown, true, false)).code == ErrorCode::InvalidArgument);
	CHECK(reg.create(textureDesc(4, 4, PixelFormat::RGBA8, true, false), 65).code == ErrorCode::InvalidArgument);
	CHECK(reg.create(geometryDesc(3, 3, 0)).code == ErrorCode::InvalidArgument);
	CHECK(reg.create(geometryDesc(0, 4, 0)).code == ErrorCode::InvalidArgument);
	CHECK(reg.create(kindDesc(static_cast<ResourceKind>(99))).code == ErrorCode::InvalidArgument);
	CHECK(reg.stats().liveResources == 3);
	CHECK(reg.stats().freeSlots == 0);

	// newVersion: Ready -> PendingUpload; a pending current version blocks another newVersion.
	Result<Version> nv = reg.newVersion(tex0);
	CHECK(nv.ok && nv.value == 2);
	{
		RegistryView v = reg.view();
		const VersionInfo* v2 = v.findVersion(tex0, 2);
		CHECK(v2 != nullptr && v2->state == VersionState::PendingUpload && !v2->initialized);
		CHECK(v.findVersion(tex0, 1)->state == VersionState::Ready);
		CHECK(v.find(tex0)->currentVersion == 2);
	}
	CHECK(reg.newVersion(tex0).code == ErrorCode::VersionUploadInFlight);
	CHECK(reg.newVersion(Handle{ 1, 9 }).code == ErrorCode::StaleHandle);
	CHECK(reg.newVersion(Handle{}).code == ErrorCode::StaleHandle);

	// Leases: pending versions cannot be leased; ready ones can, and double release underflows.
	CHECK(reg.acquireLease(tex0, 2).code == ErrorCode::VersionNotReady);
	CHECK(reg.acquireLease(tex0, 9).code == ErrorCode::StaleVersion);
	CHECK(reg.acquireLease(Handle{ 1, 9 }, 1).code == ErrorCode::StaleHandle);
	CHECK(reg.acquireLease(tex0, 1).ok);
	CHECK(reg.view().findVersion(tex0, 1)->leases == 1);
	CHECK(reg.acquireLease(tex0, 1).ok);
	CHECK(reg.view().findVersion(tex0, 1)->leases == 2);
	CHECK(reg.releaseLease(tex0, 1).ok);
	CHECK(reg.releaseLease(tex0, 1).ok);
	CHECK(reg.releaseLease(tex0, 1).code == ErrorCode::InvalidArgument);
	CHECK(reg.releaseLease(tex0, 9).code == ErrorCode::StaleVersion);
	CHECK(reg.releaseLease(Handle{ 1, 9 }, 1).code == ErrorCode::StaleHandle);
	CHECK(reg.stats().leasesAcquired == 2);
	CHECK(reg.stats().leasesReleased == 2);

	// markInitialized defines a ready version's contents; stale refs are rejected.
	CHECK(!reg.view().findVersion(tex0, 1)->initialized);
	CHECK(reg.markInitialized(ResourceRef{ tex0, 1 }).ok);
	CHECK(reg.view().findVersion(tex0, 1)->initialized);
	CHECK(reg.markInitialized(ResourceRef{ tex0, 9 }).code == ErrorCode::StaleVersion);
	CHECK(reg.markInitialized(ResourceRef{ Handle{ 1, 9 }, 1 }).code == ErrorCode::StaleHandle);
	CHECK(reg.markInitialized(ResourceRef{}).code == ErrorCode::StaleHandle);
}

// ---------------------------------------------------------------------------
// 3. ResourceRegistry: retire, generation growth, completion-gated reclaim
// ---------------------------------------------------------------------------

static void testRegistryRetire()
{
	g_test = "registry-retire";
	ResourceRegistry reg;
	Handle a = mustCreate(reg.create(bufferDesc(64)), "create a");
	Handle b = mustCreate(reg.create(bufferDesc(64)), "create b");
	Handle c = mustCreate(reg.create(bufferDesc(64)), "create c");
	Handle d = mustCreate(reg.create(bufferDesc(64)), "create d");
	CHECK(a.slot == 1 && b.slot == 2 && c.slot == 3 && d.slot == 4);
	CHECK(reg.stats().liveResources == 4);

	// No leases, lastUse 0 (immediate): retire reclaims in place.
	CHECK(reg.retire(a, 0).ok);
	CHECK(reg.view().find(a) == nullptr);
	CHECK(reg.stats().liveResources == 3);
	CHECK(reg.stats().reclaimedTotal == 1);
	CHECK(reg.stats().freeSlots == 1);
	CHECK(reg.acquireLease(a, 1).code == ErrorCode::StaleHandle);
	CHECK(reg.retire(a, 0).code == ErrorCode::StaleHandle);
	CHECK(reg.collectRetired() == 0);

	// The freed slot is reused with a bumped generation; old handles stay stale.
	Handle e = mustCreate(reg.create(bufferDesc(64)), "create e");
	CHECK(e.slot == 1 && e.generation == 2);
	CHECK(reg.stats().liveResources == 4);
	CHECK(reg.stats().freeSlots == 0);
	CHECK(reg.acquireLease(a, 1).code == ErrorCode::StaleHandle);
	CHECK(reg.acquireLease(e, 1).ok);
	CHECK(reg.releaseLease(e, 1).ok);

	// Generation keeps growing across reuse cycles.
	Handle last = e;
	for (std::uint32_t i = 0; i < 5; ++i)
	{
		CHECK(reg.retire(last, 0).ok);
		last = mustCreate(reg.create(bufferDesc(64)), "reuse");
		CHECK(last.slot == 1);
		CHECK(last.generation == 3 + i);
	}
	CHECK(last.generation == 7);

	// A lease defers reclaim: retire marks retiring, blocks new leases/versions,
	// and the last release reclaims the slot.
	CHECK(reg.acquireLease(b, 1).ok);
	CHECK(reg.retire(b, 0).ok);
	CHECK(reg.view().find(b) != nullptr);
	CHECK(reg.view().find(b)->retiring);
	CHECK(reg.stats().retiringResources == 1);
	CHECK(reg.stats().liveResources == 4);
	CHECK(reg.acquireLease(b, 1).code == ErrorCode::ResourceRetiring);
	CHECK(reg.newVersion(b).code == ErrorCode::ResourceRetiring);
	CHECK(reg.retire(b, 0).code == ErrorCode::AlreadyRetired);
	CHECK(reg.retire(b, 99).code == ErrorCode::AlreadyRetired);
	CHECK(reg.releaseLease(b, 1).ok);
	CHECK(reg.view().find(b) == nullptr);
	CHECK(reg.stats().retiringResources == 0);
	CHECK(reg.stats().liveResources == 3);
	CHECK(reg.acquireLease(b, 1).code == ErrorCode::StaleHandle);

	// A resource retired with a future lastUse waits for signalCompletion().
	CHECK(reg.acquireLease(c, 1).ok);
	CHECK(reg.retire(c, 5).ok);
	CHECK(reg.view().find(c) != nullptr);
	CHECK(reg.releaseLease(c, 1).ok);
	CHECK(reg.view().find(c) != nullptr); // lastUse 5 not reached yet
	CHECK(reg.stats().retiringResources == 1);
	CHECK(reg.collectRetired() == 0);
	CHECK(reg.signalCompletion(5).ok);
	CHECK(reg.view().find(c) == nullptr);
	CHECK(reg.stats().retiringResources == 0);
	CHECK(reg.stats().reclaimedTotal == 8);

	// releaseLease reclaims in place once the last lease and the last use are covered.
	Handle f = mustCreate(reg.create(bufferDesc(64)), "create f");
	CHECK(reg.acquireLease(f, 1).ok);
	CHECK(reg.retire(f, 0).ok);
	CHECK(reg.collectRetired() == 0);
	CHECK(reg.releaseLease(f, 1).ok);
	CHECK(reg.view().find(f) == nullptr);
	CHECK(reg.stats().reclaimedTotal == 9);

	// Two registries driven through the same sequence have the same state digest.
	ResourceRegistry r1;
	ResourceRegistry r2;
	for (int i = 0; i < 3; ++i)
	{
		mustCreate(r1.create(bufferDesc(32)), "r1");
		mustCreate(r2.create(bufferDesc(32)), "r2");
	}
	CHECK(r1.stateDigest() == r2.stateDigest());
	(void)r1.create(bufferDesc(32));
	CHECK(r1.stateDigest() != r2.stateDigest());
	(void)r2.create(bufferDesc(32));
	CHECK(r1.stateDigest() == r2.stateDigest());
}

// ---------------------------------------------------------------------------
// 4. ResourceRegistry: completion clock, leases, submission records
// ---------------------------------------------------------------------------

static void testRegistryCompletion()
{
	g_test = "registry-completion";
	ResourceRegistry reg;
	Handle tex = mustCreate(reg.create(textureDesc(4, 4, PixelFormat::RGBA8, true, false), 0), "create tex"); // uninitialized
	Handle buf = mustCreate(reg.create(bufferDesc(64)), "create buf");

	CHECK(reg.allocateCompletion() == 1);
	CHECK(reg.allocateCompletion() == 2);
	CHECK(reg.isComplete(0));
	CHECK(!reg.isComplete(1));
	CHECK(!reg.isComplete(2));
	CHECK(reg.signalCompletion(0).code == ErrorCode::CompletionNotAdvancing);
	CHECK(reg.signalCompletion(1).ok);
	CHECK(reg.isComplete(1));
	CHECK(!reg.isComplete(2));
	CHECK(reg.completedPoint() == 1);
	CHECK(reg.signalCompletion(1).code == ErrorCode::CompletionNotAdvancing);
	CHECK(reg.signalCompletion(0).code == ErrorCode::CompletionNotAdvancing);

	// registerSubmission validates its record.
	SubmissionRecord bad;
	bad.completion = 0;
	CHECK(reg.registerSubmission(bad).code == ErrorCode::InvalidArgument);
	SubmissionRecord badPage;
	badPage.completion = 3;
	badPage.hasPage = true;
	badPage.page = 0;
	CHECK(reg.registerSubmission(badPage).code == ErrorCode::InvalidArgument); // page not in use
	badPage.page = 7;
	CHECK(reg.registerSubmission(badPage).code == ErrorCode::InvalidArgument);

	// Submission with a lease + write: the write only counts once the marker is signaled.
	CHECK(reg.acquireLease(tex, 1).ok);
	SubmissionRecord rec;
	rec.completion = 3;
	rec.leases.push_back(VersionLease{ tex, 1 });
	rec.writes.push_back(ResourceRef{ tex, 1 });
	Result<std::uint64_t> seq = reg.registerSubmission(rec);
	CHECK(seq.ok && seq.value == 1);
	CHECK(reg.stats().submissionsStarted == 1);
	CHECK(reg.stats().liveSubmissions == 1);
	CHECK(!reg.view().findVersion(tex, 1)->initialized);
	CHECK(reg.signalCompletion(2).ok);
	CHECK(reg.stats().liveSubmissions == 1);
	CHECK(!reg.view().findVersion(tex, 1)->initialized);
	CHECK(reg.signalCompletion(3).ok);
	CHECK(reg.stats().liveSubmissions == 0);
	CHECK(reg.stats().submissionsCompleted == 1);
	CHECK(reg.stats().leasesReleased == 1);
	CHECK(reg.view().findVersion(tex, 1)->initialized);
	CHECK(reg.view().findVersion(tex, 1)->leases == 0);

	// Two live submissions are completed by the first marker at or after them.
	CHECK(reg.acquireLease(buf, 1).ok);
	SubmissionRecord r1;
	r1.completion = 4;
	r1.leases.push_back(VersionLease{ buf, 1 });
	CHECK(reg.registerSubmission(r1).ok);
	CHECK(reg.acquireLease(buf, 1).ok);
	SubmissionRecord r2;
	r2.completion = 5;
	r2.leases.push_back(VersionLease{ buf, 1 });
	Result<std::uint64_t> s2 = reg.registerSubmission(r2);
	// Sequences are allocated monotonically across successful registrations: the
	// leased tex record above took 1, r1 takes 2, r2 takes 3.
	CHECK(s2.ok && s2.value == 3);
	CHECK(reg.stats().liveSubmissions == 2);
	CHECK(reg.signalCompletion(4).ok);
	CHECK(reg.stats().liveSubmissions == 1);
	CHECK(reg.view().findVersion(buf, 1)->leases == 1);
	CHECK(reg.signalCompletion(5).ok);
	CHECK(reg.stats().liveSubmissions == 0);
	CHECK(reg.stats().submissionsCompleted == 3);
	CHECK(reg.view().findVersion(buf, 1)->leases == 0);
	CHECK(reg.stats().leasesAcquired == 3);
	CHECK(reg.stats().leasesReleased == 3);
	CHECK(reg.signalCompletion(5).code == ErrorCode::CompletionNotAdvancing);
}

// ---------------------------------------------------------------------------
// 5. ResourceRegistry: three upload pages, 16 MiB boundary, abort/release
// ---------------------------------------------------------------------------

static UploadRecord uploadRecord(Handle h, Version v, std::uint64_t offset, std::uint64_t bytes)
{
	UploadRecord u;
	u.target = ResourceRef{ h, v };
	u.targetOffset = offset;
	u.bytes = bytes;
	return u;
}

static void testRegistryUploadPages()
{
	g_test = "registry-upload-pages";
	ResourceRegistry reg;
	Handle big = mustCreate(reg.create(bufferDesc(ResourceRegistry::kUploadPageBytes + 64)), "create big");
	CHECK(reg.newVersion(big).value == 2);
	Handle t1 = mustCreate(reg.create(bufferDesc(64)), "create t1");
	Handle t2 = mustCreate(reg.create(bufferDesc(64)), "create t2");
	Handle t3 = mustCreate(reg.create(bufferDesc(64)), "create t3");
	Handle t4 = mustCreate(reg.create(bufferDesc(64)), "create t4");
	Handle t5 = mustCreate(reg.create(bufferDesc(64)), "create t5");
	CHECK(reg.newVersion(t1).value == 2);
	CHECK(reg.newVersion(t2).value == 2);
	CHECK(reg.newVersion(t3).value == 2);
	CHECK(reg.newVersion(t4).value == 2);
	CHECK(reg.newVersion(t5).value == 2);

	auto up = [](Handle h, std::uint64_t offset, std::uint64_t bytes) { return uploadRecord(h, 2, offset, bytes); };

	// Argument validation.
	CHECK(reg.acquireUploadPage({}, 1).code == ErrorCode::InvalidArgument);
	CHECK(reg.acquireUploadPage({ up(t1, 0, 0) }, 1).code == ErrorCode::InvalidArgument);

	// 16 MiB + 1 is refused with no state change (overflow-safe capacity check).
	const std::uint64_t digest0 = reg.stateDigest();
	CHECK(reg.acquireUploadPage({ up(big, 0, ResourceRegistry::kUploadPageBytes + 1) }, 1).code == ErrorCode::PageCapacityExceeded);
	CHECK(reg.acquireUploadPage({ up(big, 0, ResourceRegistry::kUploadPageBytes), up(t1, 0, 1) }, 1).code == ErrorCode::PageCapacityExceeded);
	CHECK(reg.stateDigest() == digest0);
	CHECK(reg.stats().pagesInUse == 0);
	CHECK(reg.stats().pagesAcquiredTotal == 0);
	CHECK(reg.completedPoint() == 0);

	// Exactly 16 MiB fits in one page (two 8 MiB halves).
	const std::uint64_t half = ResourceRegistry::kUploadPageBytes / 2;
	Result<PageTicket> p0 = reg.acquireUploadPage({ up(big, 0, half), up(big, half, half) }, 10);
	CHECK(p0.ok);
	if (p0.ok)
	{
		CHECK(p0.value.page == 0);
		CHECK(p0.value.completion == 10);
		CHECK(p0.value.sequence == 1);
		PageInfo pi = reg.pageInfo(0);
		CHECK(pi.inUse && pi.completion == 10 && pi.bytesUsed == ResourceRegistry::kUploadPageBytes);
		CHECK(pi.uploads.size() == 2);
		CHECK(pi.uploads.size() == 2 && pi.uploads[0].targetOffset == 0 && pi.uploads[1].targetOffset == half);
		CHECK(reg.stats().pagesInUse == 1);
		CHECK(reg.stats().pagesAcquiredTotal == 1);
	}

	// Target checks (page 1 is free, so these reach the per-upload validation).
	CHECK(reg.acquireUploadPage({ uploadRecord(t1, 1, 0, 8) }, 11).code == ErrorCode::VersionNotWritable); // v1 is Ready (v2 is the pending one)
	{
		UploadRecord stale = up(t1, 0, 8);
		stale.target = ResourceRef{ Handle{ 1, 77 }, 2 };
		CHECK(reg.acquireUploadPage({ stale }, 11).code == ErrorCode::StaleHandle);
	}
	{
		UploadRecord staleV = up(t1, 0, 8);
		staleV.target = ResourceRef{ t1, 9 };
		CHECK(reg.acquireUploadPage({ staleV }, 11).code == ErrorCode::StaleVersion);
	}
	CHECK(reg.acquireUploadPage({ up(t1, 60, 8) }, 11).code == ErrorCode::UploadOutOfBounds);
	CHECK(reg.acquireUploadPage({ up(t1, 64, 1) }, 11).code == ErrorCode::UploadOutOfBounds);
	// A retiring target is refused.
	CHECK(reg.acquireLease(t5, 1).ok);
	CHECK(reg.retire(t5, 0).ok);
	CHECK(reg.acquireUploadPage({ up(t5, 0, 8) }, 11).code == ErrorCode::ResourceRetiring);
	CHECK(reg.releaseLease(t5, 1).ok);
	CHECK(reg.view().find(t5) == nullptr);
	CHECK(reg.acquireUploadPage({ up(t5, 0, 8) }, 11).code == ErrorCode::StaleHandle);
	CHECK(reg.stats().pagesInUse == 1);
	CHECK(reg.stats().pagesAcquiredTotal == 1);

	// completion == 0 binds the page to the next allocated point, allocated only on success.
	Result<PageTicket> pz = reg.acquireUploadPage({ up(t4, 0, 8) }, 0);
	CHECK(pz.ok);
	if (pz.ok)
	{
		CHECK(pz.value.page == 1);
		CHECK(pz.value.completion == 1);
		CHECK(reg.pageInfo(1).completion == 1);
		CHECK(reg.allocateCompletion() == 2); // the page consumed point 1
		reg.abortUploadPage(pz.value);
	}
	CHECK(!reg.pageInfo(1).inUse);
	CHECK(reg.stats().pagesInUse == 1);

	// Three pages can be in use; the fourth acquisition is refused with PageBusy.
	Result<PageTicket> p1 = reg.acquireUploadPage({ up(t2, 0, 8) }, 11);
	Result<PageTicket> p2 = reg.acquireUploadPage({ up(t3, 0, 8) }, 12);
	CHECK(p1.ok && p1.value.page == 1);
	CHECK(p2.ok && p2.value.page == 2);
	CHECK(reg.stats().pagesInUse == 3);
	const std::uint64_t busyDigest = reg.stateDigest();
	CHECK(reg.acquireUploadPage({ up(t4, 0, 8) }, 13).code == ErrorCode::PageBusy);
	CHECK(reg.stateDigest() == busyDigest);
	CHECK(reg.stats().pagesInUse == 3);
	CHECK(reg.stats().pagesAcquiredTotal == 4); // p0, pz (aborted), p1, p2

	// Aborting a page frees it; a stale ticket cannot abort the page that reused it.
	reg.abortUploadPage(p1.value);
	CHECK(!reg.pageInfo(1).inUse);
	CHECK(reg.pageInfo(1).uploads.empty());
	CHECK(reg.stats().pagesInUse == 2);
	Result<PageTicket> p1b = reg.acquireUploadPage({ up(t4, 0, 8) }, 13);
	CHECK(p1b.ok && p1b.value.page == 1);
	CHECK(p1b.ok && p1b.value.sequence != p1.value.sequence);
	reg.abortUploadPage(p1.value); // stale sequence: no-op
	CHECK(reg.pageInfo(1).inUse);
	CHECK(reg.pageInfo(1).completion == 13);

	// Out-of-range page queries and tickets are harmless.
	CHECK(!reg.pageInfo(7).inUse);
	reg.abortUploadPage(PageTicket{ 7, 1, 0 });

	// signalCompletion releases every page whose completion point is covered.
	CHECK(reg.signalCompletion(10).ok);
	CHECK(!reg.pageInfo(0).inUse);
	CHECK(reg.pageInfo(1).inUse);
	CHECK(reg.pageInfo(2).inUse);
	CHECK(reg.stats().pagesInUse == 2);
	CHECK(reg.stats().pagesReleasedTotal == 1);
	CHECK(reg.stats().reclaimedTotal == 1); // t5 was retired and is now complete
	CHECK(reg.signalCompletion(12).ok);
	CHECK(reg.pageInfo(1).inUse);
	CHECK(!reg.pageInfo(2).inUse);
	CHECK(reg.stats().pagesInUse == 1);
	CHECK(reg.stats().pagesReleasedTotal == 2);
	CHECK(reg.signalCompletion(13).ok);
	CHECK(!reg.pageInfo(1).inUse);
	CHECK(reg.stats().pagesInUse == 0);
	CHECK(reg.stats().pagesReleasedTotal == 3);
}

// ---------------------------------------------------------------------------
// 6. ResourceRegistry: version upload state machine
// ---------------------------------------------------------------------------

static void testRegistryUploadStateMachine()
{
	g_test = "registry-upload-state";
	ResourceRegistry reg;
	Handle t = mustCreate(reg.create(bufferDesc(64)), "create t");
	Handle tex = mustCreate(reg.create(textureDesc(4, 4, PixelFormat::RGBA8, true, false), 64), "create tex");
	CHECK(reg.newVersion(t).value == 2);
	CHECK(reg.newVersion(tex).value == 2);

	// Pending -> Uploading -> Ready (via signalCompletion) or back to Pending on abort.
	CHECK(reg.beginVersionUpload(t, 2, 7).ok);
	CHECK(reg.view().findVersion(t, 2)->state == VersionState::Uploading);
	CHECK(reg.view().findVersion(t, 2)->uploadCompletion == 7);
	CHECK(reg.beginVersionUpload(t, 2, 7).code == ErrorCode::VersionUploadInFlight);
	CHECK(reg.beginVersionUpload(t, 1, 7).code == ErrorCode::VersionNotWritable);
	CHECK(reg.beginVersionUpload(t, 9, 7).code == ErrorCode::StaleVersion);
	CHECK(reg.beginVersionUpload(Handle{ 1, 9 }, 2, 7).code == ErrorCode::StaleHandle);
	CHECK(reg.abortVersionUpload(t, 2).ok);
	CHECK(reg.view().findVersion(t, 2)->state == VersionState::PendingUpload);
	CHECK(reg.view().findVersion(t, 2)->uploadCompletion == 0);
	CHECK(reg.abortVersionUpload(t, 2).ok); // idempotent on Pending
	CHECK(reg.abortVersionUpload(t, 1).code == ErrorCode::InvalidArgument); // Ready is not uploading
	CHECK(reg.abortVersionUpload(t, 9).code == ErrorCode::StaleVersion);
	CHECK(reg.abortVersionUpload(Handle{ 1, 9 }, 2).code == ErrorCode::StaleHandle);

	// An Uploading version can be leased (by its submitting frame) but not re-uploaded.
	CHECK(reg.beginVersionUpload(t, 2, 8).ok);
	CHECK(reg.acquireLease(t, 2).ok);
	CHECK(reg.view().findVersion(t, 2)->leases == 1);
	CHECK(reg.releaseLease(t, 2).ok);
	CHECK(reg.beginVersionUpload(t, 2, 8).code == ErrorCode::VersionUploadInFlight);
	CHECK(reg.abortVersionUpload(t, 2).ok);
	CHECK(reg.view().findVersion(t, 2)->state == VersionState::PendingUpload);

	// markInitialized defines a ready version and is refused on stale/retiring ones.
	Handle r = mustCreate(reg.create(textureDesc(4, 4, PixelFormat::RGBA8, true, false), 0), "create r");
	CHECK(!reg.view().findVersion(r, 1)->initialized);
	CHECK(reg.markInitialized(ResourceRef{ r, 1 }).ok);
	CHECK(reg.view().findVersion(r, 1)->initialized);
	CHECK(reg.markInitialized(ResourceRef{ r, 2 }).code == ErrorCode::StaleVersion);
	CHECK(reg.markInitialized(ResourceRef{ Handle{ 1, 9 }, 1 }).code == ErrorCode::StaleHandle);
	CHECK(reg.acquireLease(r, 1).ok);
	CHECK(reg.retire(r, 0).ok);
	CHECK(reg.markInitialized(ResourceRef{ r, 1 }).code == ErrorCode::ResourceRetiring);
	CHECK(reg.releaseLease(r, 1).ok);
	CHECK(reg.view().find(r) == nullptr);

	// An upload whose completion point is signaled becomes Ready and initialized.
	CHECK(reg.beginVersionUpload(tex, 2, 9).ok);
	{
		// signalCompletion() only promotes versions carried by a registered submission.
		SubmissionRecord upRec;
		upRec.completion = 9;
		upRec.uploadVersions.push_back(VersionLease{ tex, 2 });
		CHECK(reg.registerSubmission(upRec).ok);
	}
	CHECK(reg.signalCompletion(9).ok);
	const VersionInfo* tex2 = reg.view().findVersion(tex, 2);
	CHECK(tex2 != nullptr && tex2->state == VersionState::Ready && tex2->initialized);
}

// Registry-level coverage for ResourceRegistry::abortSubmission (the executor's
// device-failure rollback path). T14 exercises it through GlExecutor::rollback;
// these checks pin the pure-CPU state machine on its own.
static void testRegistryAbortSubmission()
{
	g_test = "registry-abort-submission";
	ResourceRegistry reg;
	Handle a = mustCreate(reg.create(bufferDesc(64)), "create a");
	Handle b = mustCreate(reg.create(bufferDesc(16)), "create b");
	Handle c = mustCreate(reg.create(bufferDesc(8)), "create c");
	Handle tex = mustCreate(reg.create(textureDesc(4, 4, PixelFormat::RGBA8, true, false), 0), "create tex");
	CHECK(reg.newVersion(tex).value == 2);

	// A live submission that owns one upload page (with an Uploading version), a
	// leased buffer, a lease on the uploading version and a retiring resource
	// whose last use is the submission's completion point.
	const Result<PageTicket> page = reg.acquireUploadPage({ UploadRecord{ ref(tex, 2), 0, 64 } }, 0);
	CHECK(page.ok);
	CHECK(page.value.completion != 0);
	CHECK(page.value.page < reg.pageCount());
	const Completion point = page.value.completion;
	CHECK(reg.beginVersionUpload(tex, 2, point).ok);
	CHECK(reg.acquireLease(a, 1).ok);
	CHECK(reg.acquireLease(tex, 2).ok);
	CHECK(reg.acquireLease(c, 1).ok);
	CHECK(reg.retire(c, point).ok);
	// |c| is retiring, its lease is still held by the submission, and the
	// completion point is not reached yet: it must stay alive until then.
	CHECK(reg.view().find(c) != nullptr && reg.view().find(c)->retiring);
	CHECK(reg.view().findVersion(c, 1)->leases == 1);

	SubmissionRecord rec;
	rec.completion = point;
	rec.hasPage = true;
	rec.page = page.value.page;
	rec.leases = { VersionLease{ a, 1 }, VersionLease{ tex, 2 }, VersionLease{ c, 1 } };
	rec.uploadVersions = { VersionLease{ tex, 2 } };
	rec.writes = { ref(tex, 2) };
	const Result<std::uint64_t> seq = reg.registerSubmission(rec);
	CHECK(seq.ok);
	CHECK(seq.value != 0);
	CHECK(reg.stats().liveSubmissions == 1);
	CHECK(reg.stats().pagesInUse == 1);
	CHECK(reg.pageInfo(page.value.page).inUse);
	CHECK(reg.view().findVersion(tex, 2)->state == VersionState::Uploading);
	CHECK(reg.view().findVersion(tex, 2)->uploadCompletion == point);
	CHECK(reg.view().findVersion(tex, 2)->leases == 1);
	CHECK(reg.view().findVersion(a, 1)->leases == 1);
	CHECK(reg.stats().leasesAcquired == 3);

	// Aborting is not completing: no version is promoted to Ready, nothing becomes
	// initialized, the logical clock does not advance, the page and leases are freed.
	const Completion completedBefore = reg.completedPoint();
	const std::uint64_t digestBefore = reg.stateDigest();
	const RegistryStats statsBefore = reg.stats();
	CHECK(reg.abortSubmission(seq.value).ok);
	const RegistryStats statsAfter = reg.stats();
	CHECK(statsAfter.liveSubmissions == 0);
	CHECK(statsAfter.pagesInUse == 0);
	CHECK(!reg.pageInfo(page.value.page).inUse);
	CHECK(reg.pageInfo(page.value.page).uploads.empty());
	CHECK(reg.view().findVersion(tex, 2)->state == VersionState::PendingUpload);
	CHECK(reg.view().findVersion(tex, 2)->uploadCompletion == 0);
	CHECK(!reg.view().findVersion(tex, 2)->initialized);
	CHECK(reg.view().findVersion(tex, 2)->leases == 0);
	CHECK(reg.view().findVersion(a, 1)->leases == 0);
	CHECK(reg.view().findVersion(c, 1)->leases == 0);
	CHECK(reg.completedPoint() == completedBefore); // logical clock untouched
	CHECK(statsAfter.leasesReleased == 3);
	CHECK(statsAfter.pagesReleasedTotal == statsBefore.pagesReleasedTotal + 1);
	CHECK(statsAfter.submissionsStarted == 1);
	CHECK(statsAfter.submissionsCompleted == 1); // an aborted submission is no longer live
	// |c| is retired with lastUse == point, which is not complete yet: still alive.
	CHECK(reg.view().find(c) != nullptr && reg.view().find(c)->retiring);

	// The aborted sequence is gone: repeated / unknown aborts are AbortInvalid and
	// leave the registry exactly as it was.
	const std::uint64_t digestAfter = reg.stateDigest();
	CHECK(digestAfter != digestBefore);
	CHECK(reg.abortSubmission(seq.value).code == ErrorCode::AbortInvalid);
	CHECK(reg.abortSubmission(0).code == ErrorCode::AbortInvalid);
	CHECK(reg.abortSubmission(9999).code == ErrorCode::AbortInvalid);
	CHECK(reg.stateDigest() == digestAfter);
	CHECK(reg.stats().liveSubmissions == 0);

	// Aborting one live submission leaves another live submission (and its leases)
	// intact, and only releases the leases that submission owned.
	CHECK(reg.acquireLease(b, 1).ok);
	SubmissionRecord other;
	other.completion = reg.allocateCompletion();
	other.leases = { VersionLease{ b, 1 } };
	const Result<std::uint64_t> seq2 = reg.registerSubmission(other);
	CHECK(seq2.ok && seq2.value != 0 && seq2.value != seq.value);
	CHECK(reg.stats().liveSubmissions == 1);
	CHECK(reg.abortSubmission(seq2.value).ok);
	CHECK(reg.view().findVersion(b, 1)->leases == 0);
	CHECK(reg.stats().liveSubmissions == 0);
	CHECK(reg.stats().submissionsCompleted == 2);
	CHECK(reg.stats().leasesAcquired == 4 && reg.stats().leasesReleased == 4);

	// Signaling the orphaned completion point afterwards only advances the clock:
	// the Uploading version was already moved back to PendingUpload by the abort
	// (no promotion to Ready, no initialized flag), and |c| is reclaimed once its
	// last use is complete.
	CHECK(reg.signalCompletion(point).ok);
	CHECK(reg.completedPoint() == point);
	CHECK(reg.view().findVersion(tex, 2)->state == VersionState::PendingUpload);
	CHECK(!reg.view().findVersion(tex, 2)->initialized);
	CHECK(reg.view().find(c) == nullptr);
	CHECK(reg.stats().reclaimedTotal >= 1);

	// A fresh submission on the same version can now upload again: back to Pending
	// means the page can be re-acquired for version 2.
	const Result<PageTicket> page2 = reg.acquireUploadPage({ UploadRecord{ ref(tex, 2), 0, 64 } }, 0);
	CHECK(page2.ok);
	CHECK(page2.value.completion != point);
	CHECK(reg.beginVersionUpload(tex, 2, page2.value.completion).ok);
	CHECK(reg.view().findVersion(tex, 2)->state == VersionState::Uploading);
}

// ---------------------------------------------------------------------------
// 7. validate(): pass structure, attachments, access declarations, feedback loops
// ---------------------------------------------------------------------------

static void testValidatePasses()
{
	g_test = "validate-passes";
	Fixture f;
	armUploadBuf(f);
	const std::uint64_t digest = f.reg.stateDigest();
	auto expect = [&](Commands c, ErrorCode code, int index, const char* what) { expectError(f, c, code, index, what); };

	// The canonical list validates cleanly and reports the expected summary.
	{
		ValidationReport rep;
		Status st = validate(baseList(f), f.reg.view(), &rep);
		CHECK(st.ok);
		CHECK(rep.ok);
		CHECK(rep.commandsAccepted == 15);
		CHECK(rep.passCount == 1);
		CHECK(rep.drawCount == 2);
		CHECK(rep.drawSkipped == 1);
		CHECK(rep.instanceDrawCount == 1);
		CHECK(rep.uploadCount == 1);
		CHECK(rep.uploadBytes == 8);
		CHECK(rep.resolveCount == 1);
		CHECK(rep.compositeCount == 1);
		CHECK(rep.uiCount == 1);
		CHECK(rep.captureCount == 1);
		CHECK(rep.presentCount == 1);
		CHECK(rep.constantsCount == 1);
		CHECK(rep.skips.size() == 1);
		if (rep.skips.size() == 1)
		{
			CHECK(rep.skips[0].commandIndex == 8);
			CHECK(rep.skips[0].reason == SkipReason::ZeroInstances);
			CHECK(rep.skips[0].pass == 1);
			CHECK(rep.skips[0].viewId == 7);
		}
	}
	// An empty list is valid and reports zeros.
	{
		ValidationReport rep;
		CHECK(validate(Commands{}, f.reg.view(), &rep).ok);
		CHECK(rep.ok && rep.commandsAccepted == 0 && rep.passCount == 0 && rep.drawCount == 0 && rep.skips.empty());
	}
	// validate() never mutates the registry.
	CHECK(f.reg.stateDigest() == digest);

	// Pass structure.
	{
		Commands c;
		c.frameId = 42;
		c.list.emplace_back(EndPassCmd{ 1 });
		expect(c, ErrorCode::PassNotOpen, 0, "EndPass without an open pass");
	}
	{
		Commands c = baseList(f);
		c.list[9] = Command{ EndPassCmd{ 2 } };
		expect(c, ErrorCode::PassMismatch, 9, "EndPass pass id mismatch");
	}
	{
		Commands c = baseList(f);
		c.list.insert(c.list.begin() + 2, Command{ makeBegin(2, 8, { ref(f.color) }) });
		expect(c, ErrorCode::PassNested, 2, "nested BeginPass");
	}
	{
		Commands c = baseList(f);
		c.list.insert(c.list.begin() + 10, Command{ EndPassCmd{ 1 } });
		expect(c, ErrorCode::PassNotOpen, 10, "second EndPass");
	}
	{
		// A pass that is never ended is reported after every command was accepted;
		// keep the list to just the initial upload and the open pass so no later
		// command fails first. PassUnclosed points at the last accepted command.
		Commands c = baseList(f);
		c.list.resize(2);
		expect(c, ErrorCode::PassUnclosed, 1, "pass not closed");
	}

	// BeginPass field checks.
	{
		Commands c = baseList(f);
		std::get<BeginPassCmd>(c.list[1].payload).pass = 0;
		expect(c, ErrorCode::InvalidCommand, 1, "pass id zero");
	}
	{
		Commands c = baseList(f);
		std::get<BeginPassCmd>(c.list[1].payload).viewId = 0;
		expect(c, ErrorCode::InvalidCommand, 1, "view id zero");
	}
	{
		Commands c = baseList(f);
		std::get<BeginPassCmd>(c.list[1].payload).viewport.width = 0;
		expect(c, ErrorCode::InvalidCommand, 1, "empty viewport");
	}
	{
		Commands c = baseList(f);
		std::get<BeginPassCmd>(c.list[1].payload).colors.clear();
		expect(c, ErrorCode::InvalidCommand, 1, "no color attachment");
	}
	{
		Commands c = baseList(f);
		auto& b = std::get<BeginPassCmd>(c.list[1].payload);
		for (int i = 0; i < 9; ++i) b.colors.push_back(ref(f.color));
		expect(c, ErrorCode::InvalidCommand, 1, "too many color attachments");
	}

	// Depth clear without a depth attachment.
	{
		Commands c = baseList(f);
		auto& b = std::get<BeginPassCmd>(c.list[1].payload);
		b.depth = {};
		expect(c, ErrorCode::AttachmentMismatch, 1, "depth clear without depth attachment");
	}
	{
		Commands c = baseList(f);
		auto& b = std::get<BeginPassCmd>(c.list[1].payload);
		b.depth = {};
		b.clear.flags = ClearFlags::Color | ClearFlags::Stencil;
		expect(c, ErrorCode::AttachmentMismatch, 1, "stencil clear without depth attachment");
	}
	// Color attachments must be color-format color textures and must not repeat.
	{
		Commands c = baseList(f);
		std::get<BeginPassCmd>(c.list[1].payload).colors[0] = ref(f.depthAsColor);
		expect(c, ErrorCode::AttachmentMismatch, 1, "depth texture as color attachment");
	}
	{
		Commands c = baseList(f);
		std::get<BeginPassCmd>(c.list[1].payload).colors[0] = ref(f.pipeline);
		expect(c, ErrorCode::WrongResourceKind, 1, "pipeline as color attachment");
	}
	{
		Commands c = baseList(f);
		std::get<BeginPassCmd>(c.list[1].payload).colors.push_back(ref(f.color));
		expect(c, ErrorCode::AttachmentConflict, 1, "duplicate color attachment");
	}
	{
		Commands c = baseList(f);
		std::get<BeginPassCmd>(c.list[1].payload).depth = ref(f.colorAsDepth);
		expect(c, ErrorCode::AttachmentMismatch, 1, "color texture as depth attachment");
	}
	{
		Commands c = baseList(f);
		std::get<BeginPassCmd>(c.list[1].payload).depth = ref(f.pipeline);
		expect(c, ErrorCode::WrongResourceKind, 1, "pipeline as depth attachment");
	}
	{
		Commands c = baseList(f);
		std::get<BeginPassCmd>(c.list[1].payload).colors[0] = ref(Handle{ 1, 99 });
		expect(c, ErrorCode::StaleHandle, 1, "stale color attachment handle");
	}
	{
		Commands c = baseList(f);
		std::get<BeginPassCmd>(c.list[1].payload).colors[0] = ref(f.color, 2);
		expect(c, ErrorCode::StaleVersion, 1, "stale color attachment version");
	}
	// An uninitialized texture is fine as a write attachment (attachments are written).
	{
		Commands c = baseList(f);
		std::get<BeginPassCmd>(c.list[1].payload).colors[0] = ref(f.uninitColor);
		ValidationReport rep;
		CHECK(validate(c, f.reg.view(), &rep).ok);
		CHECK(rep.passCount == 1 && rep.drawCount == 2);
	}

	// Access declarations are checked before the pass is entered.
	{
		Commands c = baseList(f);
		std::get<BeginPassCmd>(c.list[1].payload).access.push_back(AccessDecl{ ref(f.color), AccessFlags::Read, 0, 0 });
		expect(c, ErrorCode::FeedbackLoop, 1, "declared read of an attachment written by the pass");
	}
	{
		Commands c = baseList(f);
		std::get<BeginPassCmd>(c.list[1].payload).access.push_back(AccessDecl{ ref(f.color), AccessFlags::None, 0, 0 });
		expect(c, ErrorCode::InvalidCommand, 1, "access declaration with no flags");
	}
	{
		Commands c = baseList(f);
		std::get<BeginPassCmd>(c.list[1].payload).access.push_back(AccessDecl{ ref(f.color), AccessFlags::Read, 1, 0 });
		expect(c, ErrorCode::InvalidCommand, 1, "access declaration mip != 0");
	}
	{
		Commands c = baseList(f);
		std::get<BeginPassCmd>(c.list[1].payload).access.push_back(AccessDecl{ ref(f.color), AccessFlags::Read, 0, 1 });
		expect(c, ErrorCode::InvalidCommand, 1, "access declaration layer != 0");
	}
	{
		Commands c = baseList(f);
		std::get<BeginPassCmd>(c.list[1].payload).access.push_back(AccessDecl{ ResourceRef{}, AccessFlags::Read, 0, 0 });
		expect(c, ErrorCode::InvalidCommand, 1, "access declaration with an empty reference");
	}
	{
		Commands c = baseList(f);
		std::get<BeginPassCmd>(c.list[1].payload).access.push_back(AccessDecl{ ref(Handle{ 1, 99 }), AccessFlags::Read, 0, 0 });
		expect(c, ErrorCode::StaleHandle, 1, "access declaration with a stale handle");
	}
	{
		Commands c = baseList(f);
		std::get<BeginPassCmd>(c.list[1].payload).access.push_back(AccessDecl{ ref(f.color, 9), AccessFlags::Read, 0, 0 });
		expect(c, ErrorCode::StaleVersion, 1, "access declaration with a stale version");
	}

	// A pass may declare ReadWrite on its own attachment and resolve into another declared target.
	{
		Commands c;
		c.frameId = 42;
		BeginPassCmd b = makeBegin(1, 7, { ref(f.color) }, ref(f.depth), fullClear());
		b.access.push_back(AccessDecl{ ref(f.color), AccessFlags::Read | AccessFlags::Write, 0, 0 });
		b.access.push_back(AccessDecl{ ref(f.resolveTarget), AccessFlags::Write, 0, 0 });
		c.list.emplace_back(b);
		c.list.emplace_back(BindPipelineCmd{ ref(f.pipeline) });
		c.list.emplace_back(BindMaterialCmd{ ref(f.material) });
		c.list.emplace_back(BindGeometryCmd{ ref(f.geometryInst) });
		c.list.emplace_back(plainDraw(36));
		ResolveCmd r;
		r.source = ref(f.color);
		r.target = ref(f.resolveTarget);
		r.samples = 4;
		r.region = RectI{ 0, 0, 64, 64 };
		c.list.emplace_back(r);
		c.list.emplace_back(EndPassCmd{ 1 });
		c.list.emplace_back(PresentCmd{ 7 });
		ValidationReport rep;
		Status st = validate(c, f.reg.view(), &rep);
		CHECK(st.ok);
		CHECK(rep.passCount == 1 && rep.drawCount == 1 && rep.resolveCount == 1 && rep.presentCount == 1);
	}

	// The same resolve inside a pass without declarations is UndeclaredAccess at the resolve.
	{
		Commands c;
		c.frameId = 42;
		c.list.emplace_back(makeBegin(1, 7, { ref(f.color) }, ref(f.depth), fullClear()));
		ResolveCmd r;
		r.source = ref(f.color);
		r.target = ref(f.resolveTarget);
		r.samples = 4;
		r.region = RectI{ 0, 0, 64, 64 };
		c.list.emplace_back(r);
		c.list.emplace_back(EndPassCmd{ 1 });
		expect(c, ErrorCode::UndeclaredAccess, 1, "resolve inside pass without access declaration");
	}

	// Capture inside a pass: undeclared read is refused, a declared Read is accepted.
	{
		Commands c;
		c.frameId = 42;
		c.list.emplace_back(makeBegin(1, 7, { ref(f.color) }, ref(f.depth), fullClear()));
		CaptureCmd cap;
		cap.frameId = 42;
		cap.source = ref(f.captureTex);
		cap.stage = CaptureStage::SceneColor;
		cap.region = RectI{ 0, 0, 64, 64 };
		c.list.emplace_back(cap);
		c.list.emplace_back(EndPassCmd{ 1 });
		expect(c, ErrorCode::UndeclaredAccess, 1, "capture inside pass without access declaration");

		Commands decl = c;
		auto& b = std::get<BeginPassCmd>(decl.list[0].payload);
		b.access.push_back(AccessDecl{ ref(f.captureTex), AccessFlags::Read, 0, 0 });
		ValidationReport rep;
		CHECK(validate(decl, f.reg.view(), &rep).ok);
		CHECK(rep.captureCount == 1 && rep.passCount == 1);
	}

	// Top-level-only commands inside an open pass.
	{
		Commands c = baseList(f);
		UiStateCmd ui;
		ui.viewId = 7;
		ui.region = RectI{ 0, 0, 64, 64 };
		c.list.insert(c.list.begin() + 8, Command{ ui });
		expect(c, ErrorCode::NotTopLevel, 8, "UiState inside pass");
	}
	{
		Commands c = baseList(f);
		UploadRecord u;
		u.target = ref(f.uploadBuf, 2);
		u.bytes = 8;
		c.list.insert(c.list.begin() + 2, Command{ u });
		expect(c, ErrorCode::NotTopLevel, 2, "Upload inside pass");
	}
	{
		Commands c = baseList(f);
		c.list.insert(c.list.begin() + 9, Command{ PresentCmd{ 7 } });
		expect(c, ErrorCode::NotTopLevel, 9, "Present inside pass");
	}
}

// ---------------------------------------------------------------------------
// 8. validate(): draws (bindings, ranges, topologies, instance ranges, skips)
// ---------------------------------------------------------------------------

static void testValidateDraws()
{
	g_test = "validate-draws";
	Fixture f;
	armUploadBuf(f);
	auto expect = [&](Commands c, ErrorCode code, int index, const char* what) { expectError(f, c, code, index, what); };

	// Missing bindings.
	{
		Commands c = baseList(f);
		c.list.erase(c.list.begin() + 2);
		expect(c, ErrorCode::DrawWithoutPipeline, 5, "draw without a pipeline");
	}
	{
		Commands c = baseList(f);
		c.list.erase(c.list.begin() + 3);
		expect(c, ErrorCode::DrawWithoutMaterial, 5, "draw without a material");
	}
	{
		Commands c = baseList(f);
		c.list.erase(c.list.begin() + 4);
		expect(c, ErrorCode::DrawWithoutGeometry, 5, "draw without geometry");
	}
	// The constants binding is optional.
	{
		Commands c = baseList(f);
		c.list.erase(c.list.begin() + 5);
		ValidationReport rep;
		CHECK(validate(c, f.reg.view(), &rep).ok);
		CHECK(rep.constantsCount == 0 && rep.drawCount == 2);
	}

	// Index ranges and topologies.
	{
		Commands c = baseList(f);
		std::get<DrawCmd>(c.list[6].payload).indexCount = 0;
		expect(c, ErrorCode::DrawInvalidIndexRange, 6, "zero index count");
	}
	{
		Commands c = baseList(f);
		std::get<DrawCmd>(c.list[6].payload).indexOffset = 4;
		expect(c, ErrorCode::DrawInvalidIndexRange, 6, "index range exceeds geometry");
	}
	{
		Commands c = baseList(f);
		std::get<DrawCmd>(c.list[6].payload).indexOffset = 36;
		std::get<DrawCmd>(c.list[6].payload).indexCount = 3;
		expect(c, ErrorCode::DrawInvalidIndexRange, 6, "index offset at geometry end");
	}
	{
		Commands c = baseList(f);
		std::get<DrawCmd>(c.list[6].payload).indexCount = 35;
		expect(c, ErrorCode::DrawInvalidIndexRange, 6, "triangle list not a multiple of 3");
	}
	{
		Commands c = baseList(f);
		auto& d = std::get<DrawCmd>(c.list[6].payload);
		d.topology = PrimitiveTopology::TriangleStrip;
		d.indexCount = 2;
		expect(c, ErrorCode::DrawInvalidIndexRange, 6, "triangle strip needs 3 indices");
	}
	{
		Commands c = baseList(f);
		auto& d = std::get<DrawCmd>(c.list[6].payload);
		d.topology = PrimitiveTopology::LineList;
		d.indexCount = 3;
		expect(c, ErrorCode::DrawInvalidIndexRange, 6, "line list needs an even count");
	}
	{
		Commands c = baseList(f);
		auto& d = std::get<DrawCmd>(c.list[6].payload);
		d.topology = PrimitiveTopology::PointList;
		d.indexCount = 1;
		ValidationReport rep;
		CHECK(validate(c, f.reg.view(), &rep).ok);
		CHECK(rep.drawCount == 2 && rep.instanceDrawCount == 1);
	}

	// The index type must match the geometry element size.
	{
		Commands c = baseList(f);
		std::get<DrawCmd>(c.list[6].payload).indexType = IndexType::UInt16;
		expect(c, ErrorCode::DrawIndexTypeMismatch, 6, "UInt16 indices on 4-byte geometry");
	}
	{
		Commands c = baseList(f);
		c.list[4] = Command{ BindGeometryCmd{ ref(f.geometry16) } };
		for (int i = 6; i <= 8; ++i)
		{
			auto& d = std::get<DrawCmd>(c.list[i].payload);
			d.indexType = IndexType::UInt16;
			d.indexCount = 6;
			d.instanceCount = 1;
		}
		ValidationReport rep;
		CHECK(validate(c, f.reg.view(), &rep).ok);
		CHECK(rep.drawCount == 3);
		std::get<DrawCmd>(c.list[6].payload).indexType = IndexType::UInt32;
		expect(c, ErrorCode::DrawIndexTypeMismatch, 6, "UInt32 indices on 2-byte geometry");
	}

	// Instance ranges.
	{
		Commands c = baseList(f);
		auto& d = std::get<DrawCmd>(c.list[7].payload);
		d.instanceOffset = 7;
		d.instanceCount = 3;
		expect(c, ErrorCode::DrawInvalidInstanceRange, 7, "instance range exceeds capacity");
	}
	{
		Commands c = baseList(f);
		auto& d = std::get<DrawCmd>(c.list[7].payload);
		d.instanceOffset = 8;
		d.instanceCount = 1;
		expect(c, ErrorCode::DrawInvalidInstanceRange, 7, "instance offset at capacity");
	}
	{
		Commands c = baseList(f);
		auto& d = std::get<DrawCmd>(c.list[7].payload);
		d.instanceOffset = 5;
		d.instanceCount = 3;
		ValidationReport rep;
		CHECK(validate(c, f.reg.view(), &rep).ok);
		CHECK(rep.instanceDrawCount == 1 && rep.drawCount == 2);
	}
	// Non-instanced geometry: only a single instance at offset 0 is allowed.
	{
		Commands c = baseList(f);
		c.list[4] = Command{ BindGeometryCmd{ ref(f.geometryNoInst) } };
		for (int i = 6; i <= 8; ++i) std::get<DrawCmd>(c.list[i].payload).indexCount = 3;
		expect(c, ErrorCode::DrawInvalidInstanceRange, 7, "instances on non-instanced geometry");
		std::get<DrawCmd>(c.list[7].payload).instanceCount = 1;
		std::get<DrawCmd>(c.list[8].payload).instanceCount = 1;
		std::get<DrawCmd>(c.list[8].payload).instanceOffset = 1;
		expect(c, ErrorCode::DrawInvalidInstanceRange, 8, "instance offset on non-instanced geometry");
		std::get<DrawCmd>(c.list[8].payload).instanceOffset = 0;
		ValidationReport rep;
		CHECK(validate(c, f.reg.view(), &rep).ok);
		CHECK(rep.drawCount == 3 && rep.instanceDrawCount == 0);
	}

	// Zero instances are skipped before the instance range is checked.
	{
		Commands c = baseList(f);
		auto& d = std::get<DrawCmd>(c.list[8].payload);
		d.instanceOffset = 100;
		d.instanceCount = 0;
		ValidationReport rep;
		CHECK(validate(c, f.reg.view(), &rep).ok);
		CHECK(rep.drawCount == 2 && rep.drawSkipped == 1 && rep.skips.size() == 1);
		if (rep.skips.size() == 1) CHECK(rep.skips[0].commandIndex == 8 && rep.skips[0].reason == SkipReason::ZeroInstances);
	}

	// No depth attachment: every draw is skipped with NoSceneDepth.
	{
		Commands c = baseList(f);
		auto& b = std::get<BeginPassCmd>(c.list[1].payload);
		b.depth = {};
		b.clear.flags = ClearFlags::Color;
		ValidationReport rep;
		CHECK(validate(c, f.reg.view(), &rep).ok);
		CHECK(rep.drawCount == 0);
		CHECK(rep.drawSkipped == 3);
		CHECK(rep.instanceDrawCount == 0);
		CHECK(rep.skips.size() == 3);
		if (rep.skips.size() == 3)
		{
			CHECK(rep.skips[0].commandIndex == 6 && rep.skips[0].reason == SkipReason::NoSceneDepth);
			CHECK(rep.skips[1].commandIndex == 7 && rep.skips[1].reason == SkipReason::NoSceneDepth);
			CHECK(rep.skips[2].commandIndex == 8 && rep.skips[2].reason == SkipReason::ZeroInstances);
		}
	}

	// A geometry version pending upload cannot be bound yet.
	{
		Fixture g;
		armUploadBuf(g);
		CHECK(g.reg.newVersion(g.geometryInst).value == 2);
		Commands c = baseList(g);
		c.list[4] = Command{ BindGeometryCmd{ ref(g.geometryInst, 2) } };
		expectError(g, c, ErrorCode::VersionNotReady, 4, "bind pending geometry version");
	}
}

// ---------------------------------------------------------------------------
// 9. validate(): uploads (top-level only, slices, upload-then-use ordering)
// ---------------------------------------------------------------------------

static void testValidateUploads()
{
	g_test = "validate-uploads";
	Fixture f;
	armUploadBuf(f);
	auto expect = [&](Commands c, ErrorCode code, int index, const char* what) { expectError(f, c, code, index, what); };

	// Valid upload-only list.
	{
		ValidationReport rep;
		CHECK(validate(uploadList(ref(f.uploadBuf, 2), 8), f.reg.view(), &rep).ok);
		CHECK(rep.uploadCount == 1 && rep.uploadBytes == 8 && rep.commandsAccepted == 1);
	}
	// Target state errors.
	expect(uploadList(ref(f.uploadBuf, 1), 8), ErrorCode::VersionNotWritable, 0, "upload to a ready version");
	expect(uploadList(ref(f.pipeline, 1), 8), ErrorCode::WrongResourceKind, 0, "upload to a pipeline");
	expect(uploadList(ref(Handle{ 1, 99 }, 1), 8), ErrorCode::StaleHandle, 0, "upload to a stale handle");
	expect(uploadList(ref(f.uploadBuf, 9), 8), ErrorCode::StaleVersion, 0, "upload to a stale version");
	// Slice errors.
	expect(uploadList(ref(f.uploadBuf, 2), 0), ErrorCode::InvalidSlice, 0, "zero-byte upload");
	expect(uploadList(ref(f.uploadBuf, 2), 8, 1), ErrorCode::InvalidSlice, 0, "block index out of range");
	expect(uploadList(ref(f.uploadBuf, 2), 8, 0, 60), ErrorCode::InvalidSlice, 0, "block slice out of range");
	expect(uploadList(ref(f.uploadBuf, 2), 8, 0, 0, 60), ErrorCode::UploadOutOfBounds, 0, "target slice out of range");
	expect(uploadList(ref(f.uploadBuf, 2), 8, 0, 0, 64), ErrorCode::UploadOutOfBounds, 0, "target offset at end");
	{
		ValidationReport rep;
		CHECK(validate(uploadList(ref(f.uploadBuf, 2), 8, 0, 0, 56), f.reg.view(), &rep).ok);
		CHECK(rep.uploadCount == 1);
	}
	// A version that already has an upload in flight rejects a new upload.
	{
		Fixture g;
		armUploadBuf(g);
		CHECK(g.reg.newVersion(g.uploadTex).value == 2);
		CHECK(g.reg.beginVersionUpload(g.uploadTex, 2, 5).ok);
		expectError(g, uploadList(ref(g.uploadTex, 2), 8), ErrorCode::VersionUploadInFlight, 0, "upload to a version already uploading");
	}

	// Upload then use in the same list: geometry bound in the same pass.
	{
		Fixture g;
		armUploadBuf(g);
		CHECK(g.reg.newVersion(g.uploadGeo).value == 2);
		Commands c;
		c.frameId = 3;
		c.blocks.push_back(ByteBlock(160, std::byte{ 0x44 }));
		UploadRecord u;
		u.target = ref(g.uploadGeo, 2);
		u.targetOffset = 0;
		u.bytes = 144;
		u.blockIndex = 0;
		u.blockOffset = 0;
		c.list.emplace_back(u);
		c.list.emplace_back(makeBegin(1, 7, { ref(g.color) }, ref(g.depth), fullClear()));
		c.list.emplace_back(BindPipelineCmd{ ref(g.pipeline) });
		c.list.emplace_back(BindMaterialCmd{ ref(g.material) });
		c.list.emplace_back(BindGeometryCmd{ ref(g.uploadGeo, 2) });
		c.list.emplace_back(plainDraw(36));
		c.list.emplace_back(EndPassCmd{ 1 });
		ValidationReport rep;
		Status st = validate(c, g.reg.view(), &rep);
		CHECK(st.ok);
		CHECK(rep.uploadCount == 1 && rep.drawCount == 1);
		// Without the upload the bind is refused at the same command index.
		Commands noUpload = c;
		noUpload.list.erase(noUpload.list.begin());
		expectError(g, noUpload, ErrorCode::VersionNotReady, 3, "bind geometry before its upload");
		// Validation never modified the registry.
		CHECK(g.reg.view().findVersion(g.uploadGeo, 2)->state == VersionState::PendingUpload);
	}

	// Upload then read in the same list: texture used as a resolve source.
	{
		Fixture g;
		armUploadBuf(g);
		CHECK(g.reg.newVersion(g.uploadTex).value == 2);
		Commands c;
		c.frameId = 3;
		c.blocks.push_back(ByteBlock(32, std::byte{ 0x55 }));
		UploadRecord u;
		u.target = ref(g.uploadTex, 2);
		u.targetOffset = 0;
		u.bytes = 16;
		u.blockIndex = 0;
		u.blockOffset = 0;
		c.list.emplace_back(u);
		ResolveCmd r;
		r.source = ref(g.uploadTex, 2);
		r.target = ref(g.resolveTarget);
		r.samples = 4;
		r.region = RectI{ 0, 0, 64, 64 };
		c.list.emplace_back(r);
		ValidationReport rep;
		CHECK(validate(c, g.reg.view(), &rep).ok);
		CHECK(rep.uploadCount == 1 && rep.resolveCount == 1);
		// Read before upload in the same list is refused.
		Commands reversed = c;
		std::swap(reversed.list[0], reversed.list[1]);
		expectError(g, reversed, ErrorCode::VersionNotReady, 0, "read before upload");
		// Without any upload the source is pending.
		Commands noUpload = c;
		noUpload.list.erase(noUpload.list.begin());
		expectError(g, noUpload, ErrorCode::VersionNotReady, 0, "resolve pending source");
	}
}

// ---------------------------------------------------------------------------
// 10. validate(): resolve / composite / ui / capture / present
// ---------------------------------------------------------------------------

static void testValidatePostPass()
{
	g_test = "validate-post-pass";
	Fixture f;
	armUploadBuf(f);
	auto expect = [&](Commands c, ErrorCode code, int index, const char* what) { expectError(f, c, code, index, what); };

	// Resolve.
	{
		Commands c = baseList(f);
		std::get<ResolveCmd>(c.list[10].payload).source = ref(f.depthAsColor);
		expect(c, ErrorCode::ResolveInvalid, 10, "resolve from a depth texture");
	}
	{
		Commands c = baseList(f);
		std::get<ResolveCmd>(c.list[10].payload).target = ref(f.depthAsColor);
		expect(c, ErrorCode::ResolveInvalid, 10, "resolve into a depth texture");
	}
	{
		Commands c = baseList(f);
		std::get<ResolveCmd>(c.list[10].payload).target = ref(f.finalTarget);
		expect(c, ErrorCode::ResolveInvalid, 10, "resolve format mismatch");
	}
	{
		Commands c = baseList(f);
		std::get<ResolveCmd>(c.list[10].payload).target = ref(f.smallColor);
		expect(c, ErrorCode::ResolveInvalid, 10, "resolve size mismatch");
	}
	{
		Commands c = baseList(f);
		std::get<ResolveCmd>(c.list[10].payload).region = RectI{ 0, 0, 65, 64 };
		expect(c, ErrorCode::ResolveInvalid, 10, "resolve region exceeds the texture");
	}
	{
		Commands c = baseList(f);
		std::get<ResolveCmd>(c.list[10].payload).samples = 1;
		expect(c, ErrorCode::ResolveInvalid, 10, "resolve samples 1");
	}
	{
		Commands c = baseList(f);
		std::get<ResolveCmd>(c.list[10].payload).samples = 3;
		expect(c, ErrorCode::ResolveInvalid, 10, "resolve samples 3");
	}
	{
		Commands c = baseList(f);
		std::get<ResolveCmd>(c.list[10].payload).samples = 8;
		ValidationReport rep;
		CHECK(validate(c, f.reg.view(), &rep).ok);
		CHECK(rep.resolveCount == 1);
	}
	{
		Commands c = baseList(f);
		std::get<ResolveCmd>(c.list[10].payload).target = ref(f.color);
		expect(c, ErrorCode::ResolveInvalid, 10, "resolve onto the same subresource");
	}
	{
		Commands c = baseList(f);
		std::get<ResolveCmd>(c.list[10].payload).source = ref(f.uninitColor);
		expect(c, ErrorCode::ReadUninitialized, 10, "resolve from an uninitialized texture");
	}

	// Composite.
	{
		Commands c = baseList(f);
		std::get<CompositeCmd>(c.list[11].payload).samples = 3;
		expect(c, ErrorCode::CompositeInvalid, 11, "composite samples 3");
	}
	{
		Commands c = baseList(f);
		std::get<CompositeCmd>(c.list[11].payload).samples = 0;
		expect(c, ErrorCode::CompositeInvalid, 11, "composite samples 0");
	}
	{
		Commands c = baseList(f);
		std::get<CompositeCmd>(c.list[11].payload).source = ref(f.smallColor);
		expect(c, ErrorCode::CompositeInvalid, 11, "composite size mismatch");
	}
	{
		Commands c = baseList(f);
		std::get<CompositeCmd>(c.list[11].payload).region = RectI{ 0, 0, 64, 65 };
		expect(c, ErrorCode::CompositeInvalid, 11, "composite region exceeds the texture");
	}
	{
		Commands c = baseList(f);
		std::get<CompositeCmd>(c.list[11].payload).source = ref(f.finalTarget);
		expect(c, ErrorCode::CompositeInvalid, 11, "composite from the same subresource");
	}
	{
		Commands c = baseList(f);
		std::get<CompositeCmd>(c.list[11].payload).source = ref(f.depthAsColor);
		expect(c, ErrorCode::CompositeInvalid, 11, "composite from a depth texture");
	}
	{
		Commands c = baseList(f);
		std::get<CompositeCmd>(c.list[11].payload).source = ref(f.color);
		ValidationReport rep;
		CHECK(validate(c, f.reg.view(), &rep).ok);
		CHECK(rep.compositeCount == 1 && rep.uiCount == 1);
	}

	// UI state requires a preceding composite.
	{
		Commands c = baseList(f);
		c.list.erase(c.list.begin() + 11); // composite
		expect(c, ErrorCode::UiBeforeComposite, 11, "UI state before composite");
	}

	// Capture.
	{
		Commands c = baseList(f);
		c.list.erase(c.list.begin() + 12); // UI
		expect(c, ErrorCode::CaptureInvalid, 12, "after-ui capture without a UI state");
	}
	{
		Commands c = baseList(f);
		c.list.erase(c.list.begin() + 12); // UI
		c.list.erase(c.list.begin() + 11); // composite
		std::get<CaptureCmd>(c.list[11].payload).stage = CaptureStage::Composite;
		expect(c, ErrorCode::CaptureInvalid, 11, "composite capture without a composite");
	}
	{
		Commands c = baseList(f);
		std::get<CaptureCmd>(c.list[13].payload).frameId = 43;
		expect(c, ErrorCode::CaptureInvalid, 13, "capture frameId mismatch");
	}
	{
		Commands c = baseList(f);
		std::get<CaptureCmd>(c.list[13].payload).frameId = 0;
		expect(c, ErrorCode::CaptureInvalid, 13, "capture frameId zero");
	}
	{
		Commands c = baseList(f);
		std::get<CaptureCmd>(c.list[13].payload).source = ref(f.depthAsColor);
		expect(c, ErrorCode::CaptureInvalid, 13, "capture from a depth texture");
	}
	{
		Commands c = baseList(f);
		std::get<CaptureCmd>(c.list[13].payload).source = ref(f.uninitColor);
		expect(c, ErrorCode::ReadUninitialized, 13, "capture from an uninitialized texture");
	}
	{
		Commands c = baseList(f);
		std::get<CaptureCmd>(c.list[13].payload).region = RectI{ 0, 0, 65, 64 };
		expect(c, ErrorCode::CaptureInvalid, 13, "capture region exceeds the texture");
	}
	{
		Commands c = baseList(f);
		std::get<CaptureCmd>(c.list[13].payload).source = ref(f.captureTex);
		ValidationReport rep;
		CHECK(validate(c, f.reg.view(), &rep).ok);
		CHECK(rep.captureCount == 1);
	}
	// SceneColor capture needs neither composite nor UI.
	{
		Commands c = baseList(f);
		c.list.erase(c.list.begin() + 12); // UI
		c.list.erase(c.list.begin() + 11); // composite
		CaptureCmd cap = std::get<CaptureCmd>(c.list[11].payload);
		cap.stage = CaptureStage::SceneColor;
		// The SceneColor pass target is uninitialized here; capture an initialized
		// color texture instead so the stage sequencing is what is under test.
		cap.source = ref(f.captureTex);
		c.list[11] = Command{ cap };
		ValidationReport rep;
		CHECK(validate(c, f.reg.view(), &rep).ok);
		CHECK(rep.captureCount == 1 && rep.compositeCount == 0 && rep.uiCount == 0);
	}

	// Present.
	{
		Commands c = baseList(f);
		c.list.pop_back();
		ValidationReport rep;
		CHECK(validate(c, f.reg.view(), &rep).ok);
		CHECK(rep.presentCount == 0);
	}
	{
		Commands c = baseList(f);
		std::get<PresentCmd>(c.list[14].payload).viewId = 0;
		expect(c, ErrorCode::InvalidCommand, 14, "present viewId zero");
	}
	{
		Commands c = baseList(f);
		c.list.push_back(Command{ PresentCmd{ 7 } });
		expect(c, ErrorCode::PresentNotLast, 15, "duplicate Present");
	}
	{
		Commands c = baseList(f);
		Command p = c.list[14];
		c.list.erase(c.list.begin() + 14);
		c.list.insert(c.list.begin() + 10, p);
		expect(c, ErrorCode::PresentNotLast, 10, "Present in the middle");
	}

	// Resolve inside a pass without a declaration is an undeclared read.
	{
		Commands c = baseList(f);
		Command r = c.list[10];
		c.list.erase(c.list.begin() + 10);
		c.list.insert(c.list.begin() + 8, r);
		expect(c, ErrorCode::UndeclaredAccess, 8, "resolve inside pass without declaration");
	}
}

// ---------------------------------------------------------------------------
// 11. validate(): stale handles/versions, retiring resources, bindings outside passes
// ---------------------------------------------------------------------------

static void testValidateRefs()
{
	g_test = "validate-refs";
	Fixture f;
	armUploadBuf(f);
	auto expect = [&](Commands c, ErrorCode code, int index, const char* what) { expectError(f, c, code, index, what); };

	{
		Commands c = baseList(f);
		c.list[2] = Command{ BindPipelineCmd{ ref(Handle{ 1, 99 }) } };
		expect(c, ErrorCode::StaleHandle, 2, "stale pipeline handle");
	}
	{
		Commands c = baseList(f);
		c.list[2] = Command{ BindPipelineCmd{ ref(f.pipeline, 2) } };
		expect(c, ErrorCode::StaleVersion, 2, "stale pipeline version");
	}
	{
		Commands c = baseList(f);
		c.list[2] = Command{ BindPipelineCmd{ ref(f.material) } };
		expect(c, ErrorCode::WrongResourceKind, 2, "material bound as pipeline");
	}
	{
		Commands c = baseList(f);
		c.list[3] = Command{ BindMaterialCmd{ ref(f.pipeline) } };
		expect(c, ErrorCode::WrongResourceKind, 3, "pipeline bound as material");
	}
	{
		Commands c = baseList(f);
		c.list[4] = Command{ BindGeometryCmd{ ref(f.pipeline) } };
		expect(c, ErrorCode::WrongResourceKind, 4, "pipeline bound as geometry");
	}
	{
		Commands c = baseList(f);
		c.list[4] = Command{ BindGeometryCmd{ ref(f.geometryInst, 9) } };
		expect(c, ErrorCode::StaleVersion, 4, "stale geometry version");
	}
	{
		Commands c = baseList(f);
		c.list[2] = Command{ BindPipelineCmd{ ResourceRef{} } };
		expect(c, ErrorCode::InvalidCommand, 2, "empty pipeline reference");
	}
	{
		Commands c = baseList(f);
		c.list[5] = Command{ BindConstantsCmd{ ref(f.pipeline), 0, 0, 64 } };
		expect(c, ErrorCode::WrongResourceKind, 5, "pipeline bound as constants");
	}
	{
		Commands c = baseList(f);
		c.list[5] = Command{ BindConstantsCmd{ ref(f.constants), 0, 0, 0 } };
		expect(c, ErrorCode::InvalidSlice, 5, "empty constants slice");
	}
	{
		Commands c = baseList(f);
		c.list[5] = Command{ BindConstantsCmd{ ref(f.constants), 0, 200, 64 } };
		expect(c, ErrorCode::InvalidSlice, 5, "constants slice out of range");
	}
	{
		Commands c = baseList(f);
		c.list[5] = Command{ BindConstantsCmd{ ref(f.constants), 0, 128, 128 } };
		ValidationReport rep;
		CHECK(validate(c, f.reg.view(), &rep).ok);
		CHECK(rep.constantsCount == 1);
	}

	// Retiring resources are refused; once reclaimed the same handle is stale.
	{
		Fixture g;
		armUploadBuf(g);
		Handle p2 = mustCreate(g.reg.create(kindDesc(ResourceKind::Pipeline)), "create p2");
		CHECK(g.reg.acquireLease(p2, 1).ok);
		CHECK(g.reg.retire(p2, 0).ok);
		Commands c = baseList(g);
		c.list[2] = Command{ BindPipelineCmd{ ref(p2) } };
		expectError(g, c, ErrorCode::ResourceRetiring, 2, "retiring pipeline");
		CHECK(g.reg.releaseLease(p2, 1).ok);
		expectError(g, c, ErrorCode::StaleHandle, 2, "reclaimed pipeline");
	}

	// Bindings outside a pass.
	{
		Commands c;
		c.frameId = 1;
		c.list.emplace_back(BindPipelineCmd{ ref(f.pipeline) });
		expect(c, ErrorCode::NotInPass, 0, "pipeline bind outside a pass");
	}
	{
		Commands c;
		c.frameId = 1;
		c.list.emplace_back(BindGeometryCmd{ ref(f.geometryInst) });
		expect(c, ErrorCode::NotInPass, 0, "geometry bind outside a pass");
	}
	{
		Commands c;
		c.frameId = 1;
		c.list.emplace_back(BindMaterialCmd{ ref(f.material) });
		expect(c, ErrorCode::NotInPass, 0, "material bind outside a pass");
	}
	{
		Commands c;
		c.frameId = 1;
		c.list.emplace_back(BindConstantsCmd{ ref(f.constants), 0, 0, 64 });
		expect(c, ErrorCode::NotInPass, 0, "constants bind outside a pass");
	}
	{
		Commands c;
		c.frameId = 1;
		c.list.emplace_back(DrawCmd{});
		expect(c, ErrorCode::NotInPass, 0, "draw outside a pass");
	}
	{
		Commands c;
		c.frameId = 1;
		c.list.emplace_back(Command{});
		expect(c, ErrorCode::InvalidCommand, 0, "empty command payload");
	}
}

// ---------------------------------------------------------------------------
// 12. beginSubmission(): lifecycle, rollback, pages, completion
// ---------------------------------------------------------------------------

static void testBeginSubmission()
{
	g_test = "begin-submission";

	// --- A: upload + resolve lifecycle ---
	{
		Fixture f;
		CHECK(f.reg.newVersion(f.uploadTex).value == 2);
		Commands c;
		c.frameId = 77;
		c.sceneEpoch = 3;
		c.blocks.push_back(ByteBlock(32, std::byte{ 0x5A }));
		UploadRecord u;
		u.target = ref(f.uploadTex, 2);
		u.targetOffset = 0;
		u.bytes = 16;
		u.blockIndex = 0;
		u.blockOffset = 0;
		c.list.emplace_back(u);
		ResolveCmd r;
		r.source = ref(f.uploadTex, 2);
		r.target = ref(f.resolveTarget);
		r.samples = 4;
		r.region = RectI{ 0, 0, 64, 64 };
		c.list.emplace_back(r);
		ValidationReport rep;
		CHECK(validate(c, f.reg.view(), &rep).ok);
		CHECK(rep.uploadCount == 1 && rep.uploadBytes == 16 && rep.resolveCount == 1);
		CHECK(f.reg.view().findVersion(f.uploadTex, 2)->state == VersionState::PendingUpload);
		const std::uint64_t before = f.reg.stateDigest();
		Result<Submission> sub = beginSubmission(c, f.reg);
		CHECK(sub.ok);
		CHECK(f.reg.stateDigest() != before);
		if (sub.ok)
		{
			const Submission& s = sub.value;
			CHECK(s.sequence == 1);
			CHECK(s.hasPage);
			CHECK(s.page < 3);
			CHECK(s.uploadBytes == 16);
			CHECK(s.uploads.size() == 1 && s.uploads.size() == 1 && s.uploads[0].target == ref(f.uploadTex, 2));
			CHECK(s.completion == 1);
			CHECK(s.leases.size() == 2);
			RegistryView v = f.reg.view();
			const VersionInfo* uv = v.findVersion(f.uploadTex, 2);
			CHECK(uv != nullptr && uv->state == VersionState::Uploading && uv->uploadCompletion == 1);
			CHECK(uv != nullptr && uv->leases == 1);
			CHECK(v.findVersion(f.uploadTex, 1)->leases == 0);
			CHECK(v.findVersion(f.resolveTarget, 1)->leases == 1);
			CHECK(!v.findVersion(f.resolveTarget, 1)->initialized);
			PageInfo pi = f.reg.pageInfo(s.page);
			CHECK(pi.inUse && pi.completion == 1 && pi.bytesUsed == 16 && pi.uploads.size() == 1 && pi.sequence == s.sequence);
			RegistryStats st = f.reg.stats();
			CHECK(st.pagesInUse == 1 && st.liveSubmissions == 1 && st.submissionsStarted == 1);
			CHECK(st.pagesAcquiredTotal == 1 && st.pagesReleasedTotal == 0);
			CHECK(st.leasesAcquired == 2 && st.leasesReleased == 0);

			// While the upload is in flight another list cannot read the version.
			Commands other;
			other.frameId = 77;
			other.list.emplace_back(r);
			ValidationReport rep2;
			Status vs2 = validate(other, f.reg.view(), &rep2);
			CHECK(!vs2.ok && vs2.code == ErrorCode::VersionUploadInFlight);

			// Signal completion: Ready + initialized, leases released, page freed.
			CHECK(f.reg.signalCompletion(s.completion).ok);
			v = f.reg.view();
			uv = v.findVersion(f.uploadTex, 2);
			CHECK(uv != nullptr && uv->state == VersionState::Ready && uv->initialized && uv->leases == 0);
			CHECK(v.findVersion(f.resolveTarget, 1)->initialized);
			CHECK(v.findVersion(f.resolveTarget, 1)->leases == 0);
			CHECK(!f.reg.pageInfo(s.page).inUse);
			st = f.reg.stats();
			CHECK(st.pagesInUse == 0 && st.pagesReleasedTotal == 1 && st.liveSubmissions == 0);
			CHECK(st.submissionsCompleted == 1 && st.leasesReleased == 2);
			CHECK(f.reg.completedPoint() == 1);
			ValidationReport rep3;
			CHECK(validate(other, f.reg.view(), &rep3).ok);
		}
	}

	// --- B: failed validation leaves the registry untouched ---
	{
		Fixture f;
		armUploadBuf(f);
		Commands bad = baseList(f);
		bad.list.erase(bad.list.begin() + 2); // drop BindPipeline
		const std::uint64_t before = f.reg.stateDigest();
		const RegistryStats sb = f.reg.stats();
		Result<Submission> r = beginSubmission(bad, f.reg);
		CHECK(!r.ok);
		CHECK(r.code == ErrorCode::DrawWithoutPipeline);
		CHECK(r.commandIndex == 5);
		CHECK(f.reg.stateDigest() == before);
		CHECK(sameStats(f.reg.stats(), sb));
		CHECK(f.reg.completedPoint() == 0);
	}

	// --- C: busy / oversized pages roll back completely ---
	{
		Fixture f;
		armUploadBuf(f);
		Handle p[4];
		for (int i = 0; i < 4; ++i)
		{
			p[i] = mustCreate(f.reg.create(bufferDesc(64)), "create pending buffer");
			CHECK(f.reg.newVersion(p[i]).value == 2);
		}
		Result<PageTicket> t0 = f.reg.acquireUploadPage({ uploadRecord(p[0], 2, 0, 8) }, 10);
		Result<PageTicket> t1 = f.reg.acquireUploadPage({ uploadRecord(p[1], 2, 0, 8) }, 11);
		Result<PageTicket> t2 = f.reg.acquireUploadPage({ uploadRecord(p[2], 2, 0, 8) }, 12);
		CHECK(t0.ok && t1.ok && t2.ok);
		CHECK(f.reg.stats().pagesInUse == 3);

		// PageBusy: the upload list itself is valid, the page acquisition is refused.
		Commands busy;
		busy.frameId = 9;
		busy.blocks.push_back(ByteBlock(16, std::byte{ 0x01 }));
		busy.list.emplace_back(uploadRecord(p[3], 2, 0, 8));
		ValidationReport rep;
		CHECK(validate(busy, f.reg.view(), &rep).ok);
		const std::uint64_t digestBusy = f.reg.stateDigest();
		const RegistryStats statsBusy = f.reg.stats();
		Result<Submission> rb = beginSubmission(busy, f.reg);
		CHECK(!rb.ok && rb.code == ErrorCode::PageBusy);
		CHECK(f.reg.stateDigest() == digestBusy);
		CHECK(sameStats(f.reg.stats(), statsBusy));
		CHECK(f.reg.completedPoint() == 0);
		CHECK(f.reg.view().findVersion(p[3], 2)->state == VersionState::PendingUpload);
		CHECK(f.reg.view().findVersion(p[3], 2)->leases == 0);

		// Free one page and submit an upload that fills exactly 16 MiB.
		f.reg.abortUploadPage(t1.value);
		Handle big = mustCreate(f.reg.create(bufferDesc(ResourceRegistry::kUploadPageBytes + 64)), "create big");
		CHECK(f.reg.newVersion(big).value == 2);
		Commands exact;
		exact.frameId = 9;
		exact.blocks.push_back(ByteBlock(ResourceRegistry::kUploadPageBytes, std::byte{ 0x02 }));
		UploadRecord ub = uploadRecord(big, 2, 0, ResourceRegistry::kUploadPageBytes);
		exact.list.emplace_back(ub);
		CHECK(validate(exact, f.reg.view(), &rep).ok);
		Result<Submission> re = beginSubmission(exact, f.reg);
		CHECK(re.ok);
		if (re.ok)
		{
			CHECK(re.value.hasPage);
			CHECK(re.value.page == 1);
			CHECK(re.value.uploadBytes == ResourceRegistry::kUploadPageBytes);
			CHECK(re.value.completion == 1); // first allocated completion point
			CHECK(f.reg.pageInfo(1).inUse && f.reg.pageInfo(1).bytesUsed == ResourceRegistry::kUploadPageBytes);
			CHECK(f.reg.pageInfo(1).completion == 1);
			CHECK(f.reg.view().findVersion(big, 2)->state == VersionState::Uploading);
			CHECK(f.reg.signalCompletion(1).ok);
			CHECK(!f.reg.pageInfo(1).inUse);
			CHECK(f.reg.view().findVersion(big, 2)->state == VersionState::Ready);
		}

		// Oversized page: valid list, refused with PageCapacityExceeded and no side effects.
		Handle big2 = mustCreate(f.reg.create(bufferDesc(ResourceRegistry::kUploadPageBytes + 64)), "create big2");
		CHECK(f.reg.newVersion(big2).value == 2);
		Commands over;
		over.frameId = 9;
		over.blocks.push_back(ByteBlock(ResourceRegistry::kUploadPageBytes + 1, std::byte{ 0x03 }));
		UploadRecord uo = uploadRecord(big2, 2, 0, ResourceRegistry::kUploadPageBytes + 1);
		over.list.emplace_back(uo);
		const std::uint64_t digestOver = f.reg.stateDigest();
		const RegistryStats statsOver = f.reg.stats();
		Result<Submission> ro = beginSubmission(over, f.reg);
		CHECK(!ro.ok && ro.code == ErrorCode::PageCapacityExceeded);
		CHECK(f.reg.stateDigest() == digestOver);
		CHECK(sameStats(f.reg.stats(), statsOver));
		CHECK(f.reg.view().findVersion(big2, 2)->state == VersionState::PendingUpload);
	}

	// --- D: submission without uploads: no page, completion allocated, writes + leases released ---
	{
		Fixture f;
		Commands c;
		c.frameId = 5;
		c.list.emplace_back(makeBegin(1, 7, { ref(f.color) }, {}, ClearDesc{ ClearFlags::Color, { 0.0f, 0.0f, 0.0f, 1.0f }, 1.0f, 0 }));
		c.list.emplace_back(BindPipelineCmd{ ref(f.pipeline) });
		c.list.emplace_back(BindMaterialCmd{ ref(f.material) });
		c.list.emplace_back(BindGeometryCmd{ ref(f.geometryInst) });
		c.list.emplace_back(plainDraw(36));
		c.list.emplace_back(EndPassCmd{ 1 });
		ValidationReport rep;
		CHECK(validate(c, f.reg.view(), &rep).ok);
		CHECK(rep.drawCount == 0 && rep.drawSkipped == 1 && rep.skips.size() == 1);
		if (rep.skips.size() == 1)
		{
			CHECK(rep.skips[0].commandIndex == 4 && rep.skips[0].reason == SkipReason::NoSceneDepth);
			CHECK(rep.skips[0].pass == 1 && rep.skips[0].viewId == 7);
		}
		const std::uint64_t before = f.reg.stateDigest();
		Result<Submission> sub = beginSubmission(c, f.reg);
		CHECK(sub.ok);
		if (sub.ok)
		{
			CHECK(!sub.value.hasPage);
			CHECK(sub.value.uploadBytes == 0);
			CHECK(sub.value.completion == 1);
			CHECK(sub.value.leases.size() == 4); // color, pipeline, material, geometry
			CHECK(f.reg.stats().pagesInUse == 0);
			CHECK(f.reg.stats().liveSubmissions == 1);
			CHECK(f.reg.view().findVersion(f.color, 1)->leases == 1);
			CHECK(f.reg.view().findVersion(f.pipeline, 1)->leases == 1);
			CHECK(f.reg.view().findVersion(f.material, 1)->leases == 1);
			CHECK(f.reg.view().findVersion(f.geometryInst, 1)->leases == 1);
			CHECK(f.reg.signalCompletion(1).ok);
			CHECK(f.reg.stats().liveSubmissions == 0);
			CHECK(f.reg.stats().submissionsCompleted == 1);
			CHECK(f.reg.stats().leasesReleased == 4);
			CHECK(f.reg.view().findVersion(f.color, 1)->leases == 0);
			CHECK(f.reg.stateDigest() != before);
		}
	}

	// --- E: two live submissions; the later marker completes both ---
	{
		Fixture f;
		Result<Submission> s1 = beginSubmission(resolveOnlyList(f, 5), f.reg);
		Result<Submission> s2 = beginSubmission(resolveOnlyList(f, 6), f.reg);
		CHECK(s1.ok && s2.ok);
		if (s1.ok && s2.ok)
		{
			CHECK(s1.value.completion == 1 && s2.value.completion == 2);
			CHECK(s1.value.sequence == 1 && s2.value.sequence == 2);
			CHECK(s1.value.leases.size() == 2 && s2.value.leases.size() == 2);
			CHECK(f.reg.stats().liveSubmissions == 2);
			CHECK(f.reg.view().findVersion(f.color, 1)->leases == 2);
			CHECK(f.reg.view().findVersion(f.resolveTarget, 1)->leases == 2);
			CHECK(f.reg.signalCompletion(2).ok);
			CHECK(f.reg.stats().liveSubmissions == 0);
			CHECK(f.reg.stats().submissionsCompleted == 2);
			CHECK(f.reg.stats().leasesReleased == 4);
			CHECK(f.reg.view().findVersion(f.color, 1)->leases == 0);
			CHECK(f.reg.view().findVersion(f.resolveTarget, 1)->leases == 0);
			CHECK(f.reg.view().findVersion(f.resolveTarget, 1)->initialized);
			CHECK(f.reg.signalCompletion(1).code == ErrorCode::CompletionNotAdvancing);
			CHECK(f.reg.signalCompletion(2).code == ErrorCode::CompletionNotAdvancing);
		}
	}
}

// ---------------------------------------------------------------------------
// 13. encode(): PreparedFrame -> command stream -> validate()
// ---------------------------------------------------------------------------

static GL_RUNTIME::PreparedInstanceBatch makeBatch(std::uint32_t proxyStableId, std::vector<std::uint32_t> indices)
{
	GL_RUNTIME::PreparedInstanceBatch b;
	b.proxyStableId = proxyStableId;
	b.batchKey = 1000 + proxyStableId;
	b.instanceCount = static_cast<std::uint32_t>(indices.size());
	b.compacted = true;
	b.visibleStableIndices = std::move(indices);
	b.visibleMatrices.assign(b.visibleStableIndices.size(), glm::mat4(1.0f));
	return b;
}

static GL_RUNTIME::PreparedFrame makeEncodeFrame()
{
	GL_RUNTIME::PreparedFrame frame;
	frame.frameId = 42;
	frame.sceneEpoch = 7;
	frame.digest = 0x123456789ABCDEF0ull;

	GL_RUNTIME::PreparedView v1;
	v1.viewId = 7;
	v1.opaqueIds = { 1 };
	v1.transparentIds = { 3 };
	// Two runs of consecutive equal instance slots: [0,0] and [2,2].
	v1.instanceBatches.push_back(makeBatch(20, { 0, 0, 2, 2 }));

	GL_RUNTIME::PreparedView v2;
	v2.viewId = 8;
	v2.opaqueIds = { 1 };
	v2.instanceBatches.push_back(makeBatch(20, { 0, 1 }));

	frame.views.push_back(v1);
	frame.views.push_back(v2);
	return frame;
}

static EncodeBindings makeEncodeBindings(const Fixture& f)
{
	EncodeBindings b;
	b.sceneColor = ref(f.color);
	b.sceneDepth = ref(f.depth);
	b.resolveTarget = ref(f.resolveTarget);
	b.finalTarget = ref(f.finalTarget);
	b.pipeline = ref(f.pipeline);
	b.material = ref(f.material);
	b.constants = ref(f.constants);
	b.constantsOffset = 0;
	b.constantsSize = 64;
	b.geometries = {
		EncodeBindings::GeometryBinding{ 1, ref(f.geometryInst), 36, 0 },
		// Transparent geometry stores 2-byte (UInt16) indices.
		EncodeBindings::GeometryBinding{ 3, ref(f.geometry16), 6, 0, IndexType::UInt16 },
		EncodeBindings::GeometryBinding{ 20, ref(f.geometryInst), 36, 0 },
	};
	b.clear.flags = ClearFlags::Color | ClearFlags::Depth;
	b.clear.color = { 0.25f, 0.5f, 0.75f, 1.0f };
	b.clear.depth = 1.0f;
	b.ui = true;
	b.capture = true;
	b.present = true;
	return b;
}

static BackendCaps makeEncodeCaps()
{
	BackendCaps caps;
	caps.defaultWidth = 64;
	caps.defaultHeight = 64;
	caps.samples = 4;
	return caps;
}

template <typename T>
static const T& cmdAt(const Commands& c, std::size_t i, CommandKind kind, const char* what)
{
	++g_checks;
	if (i >= c.list.size() || commandKindOf(c.list[i]) != kind)
	{
		++g_failures;
		std::printf("FAIL [%s] %s: command %zu is not the expected kind %d\n", g_test, what, i, static_cast<int>(kind));
		static const T fallback{};
		return fallback;
	}
	return std::get<T>(c.list[i].payload);
}

static void testEncode()
{
	g_test = "encode";
	Fixture f;
	const GL_RUNTIME::PreparedFrame frame = makeEncodeFrame();
	EncodeBindings b = makeEncodeBindings(f);
	BackendCaps caps = makeEncodeCaps();
	const std::uint64_t digest = f.reg.stateDigest();
	Result<Commands> enc = encode(frame, b, caps);
	CHECK(enc.ok);
	CHECK(f.reg.stateDigest() == digest); // encode never touches the registry
	if (enc.ok)
	{
		const Commands& c = enc.value;
		CHECK(c.frameId == 42 && c.sceneEpoch == 7);
		CHECK(c.frameDigest == 0x123456789ABCDEF0ull);
		CHECK(c.list.size() == 36);
		if (c.list.size() == 36)
		{
			const CommandKind expectedKinds[36] = {
				CommandKind::BeginPass,
				CommandKind::BindPipeline, CommandKind::BindMaterial, CommandKind::BindGeometry, CommandKind::BindConstants, CommandKind::Draw,
				CommandKind::BindPipeline, CommandKind::BindMaterial, CommandKind::BindGeometry, CommandKind::BindConstants, CommandKind::Draw,
				CommandKind::BindPipeline, CommandKind::BindMaterial, CommandKind::BindGeometry, CommandKind::BindConstants, CommandKind::Draw, CommandKind::Draw,
				CommandKind::EndPass,
				CommandKind::BeginPass,
				CommandKind::BindPipeline, CommandKind::BindMaterial, CommandKind::BindGeometry, CommandKind::BindConstants, CommandKind::Draw,
				CommandKind::BindPipeline, CommandKind::BindMaterial, CommandKind::BindGeometry, CommandKind::BindConstants, CommandKind::Draw, CommandKind::Draw,
				CommandKind::EndPass,
				CommandKind::Resolve, CommandKind::Composite, CommandKind::UiState, CommandKind::Capture, CommandKind::Present
			};
			bool kindsOk = true;
			for (int i = 0; i < 36; ++i)
			{
				if (commandKindOf(c.list[i]) != expectedKinds[i])
				{
					kindsOk = false;
					std::printf("FAIL [%s] command %d kind %d != expected %d\n", g_test, i, static_cast<int>(commandKindOf(c.list[i])), static_cast<int>(expectedKinds[i]));
				}
			}
			CHECK(kindsOk);

			// View 1: pass 1, view 7, clear, color + depth.
			const BeginPassCmd& b0 = cmdAt<BeginPassCmd>(c, 0, CommandKind::BeginPass, "begin0");
			CHECK(b0.pass == 1);
			CHECK(b0.viewId == 7);
			CHECK(b0.viewport.x == 0 && b0.viewport.y == 0 && b0.viewport.width == 64 && b0.viewport.height == 64);
			CHECK(b0.colors.size() == 1 && b0.colors.size() == 1 && b0.colors[0] == ref(f.color));
			CHECK(b0.depth == ref(f.depth));
			CHECK(b0.clear.flags == (ClearFlags::Color | ClearFlags::Depth));
			CHECK(b0.clear.color[0] == 0.25f && b0.clear.color[1] == 0.5f && b0.clear.color[2] == 0.75f && b0.clear.color[3] == 1.0f);
			CHECK(b0.clear.depth == 1.0f);
			CHECK(b0.access.empty());

			// Standard opaque draw (stable id 1).
			CHECK(cmdAt<BindPipelineCmd>(c, 1, CommandKind::BindPipeline, "bindP1").pipeline == ref(f.pipeline));
			CHECK(cmdAt<BindMaterialCmd>(c, 2, CommandKind::BindMaterial, "bindM1").material == ref(f.material));
			CHECK(cmdAt<BindGeometryCmd>(c, 3, CommandKind::BindGeometry, "bindG1").geometry == ref(f.geometryInst));
			{
				const BindConstantsCmd& k = cmdAt<BindConstantsCmd>(c, 4, CommandKind::BindConstants, "bindK1");
				CHECK(k.buffer == ref(f.constants) && k.slot == 0 && k.offset == 0 && k.size == 64);
			}
			{
				const DrawCmd& d = cmdAt<DrawCmd>(c, 5, CommandKind::Draw, "draw1");
				CHECK(d.indexType == IndexType::UInt32 && d.indexOffset == 0 && d.indexCount == 36);
				CHECK(d.instanceOffset == 0 && d.instanceCount == 1 && d.topology == PrimitiveTopology::TriangleList);
			}
			// Transparent draw (stable id 3 -> 2-byte geometry, 6 indices).
			CHECK(cmdAt<BindGeometryCmd>(c, 8, CommandKind::BindGeometry, "bindG2").geometry == ref(f.geometry16));
			{
				const DrawCmd& d = cmdAt<DrawCmd>(c, 10, CommandKind::Draw, "draw2");
				CHECK(d.indexType == IndexType::UInt16 && d.indexCount == 6 && d.instanceCount == 1 && d.indexOffset == 0);
			}
			// Instanced batch 20: visible ids [0,0,2,2] collapse into draws (offset 0, count 2) and (offset 2, count 2).
			CHECK(cmdAt<BindGeometryCmd>(c, 13, CommandKind::BindGeometry, "bindG3").geometry == ref(f.geometryInst));
			{
				const DrawCmd& d = cmdAt<DrawCmd>(c, 15, CommandKind::Draw, "draw3a");
				CHECK(d.indexType == IndexType::UInt32 && d.indexCount == 36 && d.instanceOffset == 0 && d.instanceCount == 2);
			}
			{
				const DrawCmd& d = cmdAt<DrawCmd>(c, 16, CommandKind::Draw, "draw3b");
				CHECK(d.indexType == IndexType::UInt32 && d.indexCount == 36 && d.instanceOffset == 2 && d.instanceCount == 2);
			}
			CHECK(cmdAt<EndPassCmd>(c, 17, CommandKind::EndPass, "end1").pass == 1);

			// View 2: pass 2, view 8, no clear (only the first view clears).
			const BeginPassCmd& b1 = cmdAt<BeginPassCmd>(c, 18, CommandKind::BeginPass, "begin1");
			CHECK(b1.pass == 2 && b1.viewId == 8);
			CHECK(b1.clear.flags == ClearFlags::None);
			CHECK(b1.colors.size() == 1 && b1.colors[0] == ref(f.color));
			CHECK(b1.depth == ref(f.depth));
			CHECK(cmdAt<BindPipelineCmd>(c, 19, CommandKind::BindPipeline, "bindP4").pipeline == ref(f.pipeline));
			{
				const DrawCmd& d = cmdAt<DrawCmd>(c, 23, CommandKind::Draw, "draw4");
				CHECK(d.indexType == IndexType::UInt32 && d.indexCount == 36 && d.instanceOffset == 0 && d.instanceCount == 1);
			}
			CHECK(cmdAt<BindGeometryCmd>(c, 26, CommandKind::BindGeometry, "bindG4").geometry == ref(f.geometryInst));
			{
				const DrawCmd& d = cmdAt<DrawCmd>(c, 28, CommandKind::Draw, "draw5a");
				CHECK(d.indexCount == 36 && d.instanceOffset == 0 && d.instanceCount == 1);
			}
			{
				const DrawCmd& d = cmdAt<DrawCmd>(c, 29, CommandKind::Draw, "draw5b");
				CHECK(d.indexCount == 36 && d.instanceOffset == 1 && d.instanceCount == 1);
			}
			CHECK(cmdAt<EndPassCmd>(c, 30, CommandKind::EndPass, "end2").pass == 2);

			// Post-pass commands.
			{
				const ResolveCmd& r = cmdAt<ResolveCmd>(c, 31, CommandKind::Resolve, "resolve");
				CHECK(r.source == ref(f.color) && r.target == ref(f.resolveTarget));
				CHECK(r.samples == 4 && r.region.x == 0 && r.region.y == 0 && r.region.width == 64 && r.region.height == 64);
			}
			{
				const CompositeCmd& comp = cmdAt<CompositeCmd>(c, 32, CommandKind::Composite, "composite");
				CHECK(comp.source == ref(f.resolveTarget) && comp.target == ref(f.finalTarget));
				CHECK(comp.samples == 1 && comp.region.width == 64 && comp.region.height == 64);
			}
			{
				const UiStateCmd& ui = cmdAt<UiStateCmd>(c, 33, CommandKind::UiState, "ui");
				CHECK(ui.viewId == 7 && ui.visible);
			}
			{
				const CaptureCmd& cap = cmdAt<CaptureCmd>(c, 34, CommandKind::Capture, "capture");
				CHECK(cap.frameId == 42 && cap.source == ref(f.color) && cap.stage == CaptureStage::SceneColor);
			}
			{
				PresentCmd p = cmdAt<PresentCmd>(c, 35, CommandKind::Present, "present");
				CHECK(p.viewId == 7);
			}

			// The encoded stream passes the same validator the executor trusts.
			ValidationReport rep;
			Status st = validate(c, f.reg.view(), &rep);
			CHECK(st.ok);
			CHECK(rep.ok);
			CHECK(rep.commandsAccepted == 36);
			CHECK(rep.passCount == 2);
			CHECK(rep.drawCount == 7);
			CHECK(rep.instanceDrawCount == 2); // batch 20: (off 0, cnt 2) and (off 2, cnt 2)
			CHECK(rep.constantsCount == 5);
			CHECK(rep.resolveCount == 1 && rep.compositeCount == 1 && rep.uiCount == 1 && rep.captureCount == 1 && rep.presentCount == 1);
			CHECK(rep.uploadCount == 0 && rep.uploadBytes == 0 && rep.drawSkipped == 0 && rep.skips.empty());

			// Encoding is deterministic.
			Result<Commands> again = encode(frame, b, caps);
			CHECK(again.ok);
			if (again.ok)
			{
				CHECK(again.value.list.size() == c.list.size());
				bool same = again.value.list.size() == c.list.size();
				for (std::size_t i = 0; same && i < c.list.size(); ++i) same = commandKindOf(again.value.list[i]) == commandKindOf(c.list[i]);
				CHECK(same);
				CHECK(std::get<DrawCmd>(again.value.list[15].payload).instanceCount == 2);
			}
		}
	}

	// --- encode() preconditions and error paths ---
	auto expectErr = [](const GL_RUNTIME::PreparedFrame& fr, const EncodeBindings& bb, const BackendCaps& cc, ErrorCode code, const char* what)
	{
		Result<Commands> r = encode(fr, bb, cc);
		++g_checks;
		if (r.ok || r.code != code)
		{
			++g_failures;
			std::printf("FAIL [%s] encode %s: expected %s, got ok=%d %s (%s)\n", g_test, what, errorCodeName(code), static_cast<int>(r.ok), errorCodeName(r.code), r.detail.c_str());
		}
	};

	{
		GL_RUNTIME::PreparedFrame fr = makeEncodeFrame();
		fr.views.clear();
		expectErr(fr, b, caps, ErrorCode::InvalidCommand, "frame with no views");
	}
	{
		BackendCaps bad = caps;
		bad.defaultWidth = 0;
		expectErr(frame, b, bad, ErrorCode::InvalidArgument, "default render width zero");
	}
	{
		BackendCaps bad = caps;
		bad.maxColorAttachments = 0;
		expectErr(frame, b, bad, ErrorCode::NotSupported, "no color attachments supported");
	}
	{
		EncodeBindings bad = b;
		bad.sceneColor = {};
		expectErr(frame, bad, caps, ErrorCode::InvalidCommand, "missing scene color");
	}
	{
		EncodeBindings bad = b;
		bad.pipeline = {};
		expectErr(frame, bad, caps, ErrorCode::InvalidCommand, "missing pipeline binding");
	}
	{
		EncodeBindings bad = b;
		bad.material = {};
		expectErr(frame, bad, caps, ErrorCode::InvalidCommand, "missing material binding");
	}
	{
		BackendCaps bad = caps;
		bad.supportsDepth = false;
		expectErr(frame, b, bad, ErrorCode::NotSupported, "depth requested without depth support");
	}
	{
		BackendCaps bad = caps;
		bad.supportsResolve = false;
		expectErr(frame, b, bad, ErrorCode::NotSupported, "resolve requested without resolve support");
	}
	{
		BackendCaps bad = caps;
		bad.samples = 1;
		expectErr(frame, b, bad, ErrorCode::NotSupported, "resolve requested without multisampling");
	}
	{
		BackendCaps bad = caps;
		bad.supportsComposite = false;
		expectErr(frame, b, bad, ErrorCode::NotSupported, "composite requested without composite support");
	}
	{
		BackendCaps bad = caps;
		bad.supportsUi = false;
		expectErr(frame, b, bad, ErrorCode::NotSupported, "UI requested without UI support");
	}
	{
		EncodeBindings bad = b;
		bad.finalTarget = {};
		expectErr(frame, bad, caps, ErrorCode::UiBeforeComposite, "UI requested without a composite target");
	}
	{
		BackendCaps bad = caps;
		bad.supportsCapture = false;
		expectErr(frame, b, bad, ErrorCode::NotSupported, "capture requested without capture support");
	}
	{
		BackendCaps bad = caps;
		bad.supportsPresent = false;
		expectErr(frame, b, bad, ErrorCode::NotSupported, "present requested without present support");
	}
	{
		GL_RUNTIME::PreparedFrame fr = makeEncodeFrame();
		fr.frameId = 0;
		expectErr(fr, b, caps, ErrorCode::InvalidCommand, "capture with frameId 0");
	}
	{
		GL_RUNTIME::PreparedFrame fr = makeEncodeFrame();
		fr.views[0].viewId = 0;
		expectErr(fr, b, caps, ErrorCode::InvalidCommand, "prepared view with viewId 0");
	}
	// Missing geometry bindings.
	{
		GL_RUNTIME::PreparedFrame fr = makeEncodeFrame();
		fr.views[0].opaqueIds = { 99 };
		expectErr(fr, b, caps, ErrorCode::EncodeMissingGeometry, "opaque id without geometry binding");
	}
	{
		GL_RUNTIME::PreparedFrame fr = makeEncodeFrame();
		fr.views[0].transparentIds = { 98 };
		expectErr(fr, b, caps, ErrorCode::EncodeMissingGeometry, "transparent id without geometry binding");
	}
	{
		GL_RUNTIME::PreparedFrame fr = makeEncodeFrame();
		fr.views[0].instanceBatches[0] = makeBatch(21, { 0, 1 });
		expectErr(fr, b, caps, ErrorCode::EncodeMissingGeometry, "instanced proxy without geometry binding");
	}
	{
		EncodeBindings bad = b;
		bad.geometries[0].indexCount = 0;
		expectErr(frame, bad, caps, ErrorCode::EncodeMissingGeometry, "geometry binding with no indices");
	}
	{
		EncodeBindings bad = b;
		bad.geometries[0].geometry = {};
		expectErr(frame, bad, caps, ErrorCode::EncodeMissingGeometry, "geometry binding with an empty reference");
	}
	// Malformed instance batches.
	{
		GL_RUNTIME::PreparedFrame fr = makeEncodeFrame();
		fr.views[0].instanceBatches[0].error = "instance-source-malformed";
		expectErr(fr, b, caps, ErrorCode::InvalidCommand, "instance batch with an error");
	}
	{
		GL_RUNTIME::PreparedFrame fr = makeEncodeFrame();
		fr.views[0].instanceBatches[0].visibleMatrices.pop_back();
		expectErr(fr, b, caps, ErrorCode::InvalidCommand, "instance batch with mismatched matrix count");
	}

	// A batch with zero visible instances produces no draw at all.
	{
		GL_RUNTIME::PreparedFrame fr;
		fr.frameId = 5;
		fr.sceneEpoch = 1;
		GL_RUNTIME::PreparedView v;
		v.viewId = 3;
		v.instanceBatches.push_back(makeBatch(20, {}));
		fr.views.push_back(v);
		EncodeBindings bb;
		bb.sceneColor = ref(f.color);
		bb.sceneDepth = ref(f.depth);
		bb.pipeline = ref(f.pipeline);
		bb.material = ref(f.material);
		bb.present = true;
		BackendCaps cc = makeEncodeCaps();
		cc.samples = 1;
		Result<Commands> r = encode(fr, bb, cc);
		CHECK(r.ok);
		if (r.ok)
		{
			CHECK(r.value.list.size() == 3); // BeginPass, EndPass, Present
			ValidationReport rep;
			CHECK(validate(r.value, f.reg.view(), &rep).ok);
			CHECK(rep.drawCount == 0 && rep.drawSkipped == 0);
		}
	}

	// Extras: encoded when an extra geometry binding is supplied, skipped (and not an error) otherwise.
	{
		GL_RUNTIME::PreparedFrame fr;
		fr.frameId = 5;
		fr.sceneEpoch = 1;
		GL_RUNTIME::PreparedView v;
		v.viewId = 3;
		v.extraOpaqueIndices = { 0, 1 };
		fr.views.push_back(v);
		EncodeBindings bb;
		bb.sceneColor = ref(f.color);
		bb.sceneDepth = ref(f.depth);
		bb.pipeline = ref(f.pipeline);
		bb.material = ref(f.material);
		bb.present = true;
		BackendCaps cc = makeEncodeCaps();
		cc.samples = 1;

		Result<Commands> skipped = encode(fr, bb, cc);
		CHECK(skipped.ok);
		if (skipped.ok)
		{
			CHECK(skipped.value.list.size() == 3); // BeginPass, EndPass, Present
			ValidationReport rep;
			CHECK(validate(skipped.value, f.reg.view(), &rep).ok);
			CHECK(rep.drawCount == 0 && rep.drawSkipped == 0 && rep.skips.empty());
		}

		EncodeBindings withExtra = bb;
		withExtra.extraGeometry = EncodeBindings::GeometryBinding{ 0, ref(f.geometryNoInst), 3, 0 };
		Result<Commands> full = encode(fr, withExtra, cc);
		CHECK(full.ok);
		if (full.ok)
		{
			// BeginPass + 2 * (BindPipeline, BindMaterial, BindGeometry, Draw) + EndPass + Present = 11
			CHECK(full.value.list.size() == 11);
			ValidationReport rep;
			CHECK(validate(full.value, f.reg.view(), &rep).ok);
			CHECK(rep.drawCount == 2 && rep.drawSkipped == 0);
		}
	}

	// Without a resolve target the composite consumes the scene color directly.
	{
		EncodeBindings bb = b;
		bb.resolveTarget = {};
		Result<Commands> r = encode(frame, bb, caps);
		CHECK(r.ok);
		if (r.ok)
		{
			CHECK(r.value.list.size() == 35); // one less command (no Resolve)
			const CompositeCmd& comp = std::get<CompositeCmd>(r.value.list[31].payload);
			CHECK(comp.source == ref(f.color));
			CHECK(comp.target == ref(f.finalTarget));
			ValidationReport rep;
			CHECK(validate(r.value, f.reg.view(), &rep).ok);
			CHECK(rep.resolveCount == 0 && rep.compositeCount == 1 && rep.uiCount == 1);
		}
	}

	// Without present the list still validates; capture can be the last command.
	{
		EncodeBindings bb = b;
		bb.present = false;
		Result<Commands> r = encode(frame, bb, caps);
		CHECK(r.ok);
		if (r.ok)
		{
			CHECK(r.value.list.size() == 35);
			CHECK(commandKindOf(r.value.list.back()) == CommandKind::Capture);
			ValidationReport rep;
			CHECK(validate(r.value, f.reg.view(), &rep).ok);
			CHECK(rep.presentCount == 0 && rep.captureCount == 1);
		}
	}
}

// ---------------------------------------------------------------------------
// main
// ---------------------------------------------------------------------------

int main()
{
	testCommandModel();
	testRegistryBasics();
	testRegistryRetire();
	testRegistryCompletion();
	testRegistryUploadPages();
	testRegistryUploadStateMachine();
	testRegistryAbortSubmission();
	testValidatePasses();
	testValidateDraws();
	testValidateUploads();
	testValidatePostPass();
	testValidateRefs();
	testBeginSubmission();
	testEncode();

	std::printf("RHI commands test: checks=%d passed=%s\n", g_checks, g_failures == 0 ? "yes" : "no");
	if (g_failures != 0)
	{
		std::printf("RHI commands test: failures=%d\n", g_failures);
		return 1;
	}
	return 0;
}
