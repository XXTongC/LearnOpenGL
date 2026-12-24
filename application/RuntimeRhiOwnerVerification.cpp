#include "RuntimeRhiOwnerVerification.h"

#include "renderer/rhi/Commands.h"
#include "renderer/rhi/ResourceRegistry.h"
#include "renderer/rhi/gl/GlExecutor.h"

#include "../third_party/glad/glad.h"
#include "../renderer/rhi/gl/GlOwnerGate.h"
#include "../third_party/GLFW/glfw3.h"
#include "../third_party/imgui/imgui.h"

#include <algorithm>
#include <array>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// M5b-2 / T14: real OpenGL device-owner verification (case rhi/owner).
//
// This module owns a hidden GLFW window + OpenGL 4.6 core context and drives
// the real GL_RHI::GlExecutor from the main (owner) thread plus two persistent
// worker threads (GT / RT). Every sub-assertion is printed as machine-readable
// evidence consumed by tools/rhi_evidence.psm1:
//
//   FrameRhiSubcheck id=T14 sub=<name> passed=yes|no observed=<...>
//   FrameCheck id=T14 case=rhi/owner execution=single passed=yes|no
//
// Sub-assertions (fixed names, fixed order):
//   1  context-owner              hidden window/context, owner thread + hashes
//   2  query-device               vendor/renderer/version/GLSL/limits, glError 0
//   3  create-resources           6 real objects (2 textures, upload texture,
//                                 buffer, pipeline, material), created order
//   4  upload-verify              8x8 RGBA8 pattern byte-exact readback + digest
//   5  clear-verify               clear (0.25,0.5,0.75,1) -> (64,128,191,255) +-2
//   6  readback-region            region {2,1,4,4} readback + echo
//   7  execute-replay             BeginPass(clear 0.5,0.25,0.75,1) + EndPass +
//                                 Capture + Present -> (128,64,191,255) +-2
//   8  replay-capture             two consecutive full readbacks, digest equal
//   9  font-atlas                 ImGui default atlas -> sampled RGBA8 texture,
//                                 byte-exact readback + digest
//  10  wrong-thread-gt-rejected   13 device calls on GT -> all WrongThread,
//                                 no GL, registry unchanged
//  11  wrong-thread-rt-rejected   same on RT
//  12  rollback-nonowner-rejected injectFailureAfter(0): failed execute leaves
//                                 a live submission; GT/RT rollback rejected;
//                                 owner rollback aborts it
//  13  rollback-path              injectFailureAfter(2): failed execute ->
//                                 DeviceIsolated -> rollback -> replay works
//  14  release-order              7 objects retired in reverse creation order
//  15  static-cache-exit          shutdown(), then 13 calls -> OwnerShutdown,
//                                 no GL, registry snapshot unchanged
//  16  destructor-wrong-thread    executor #2 destroyed on GT: no GL, no
//                                 deletion, destructorWrongThread == 1
//  17  create-failure-no-context  create on GT without a context -> NoContext
//  18  create-failure-invalid-config  width=0 / width=20000 / height=0 ->
//                                 InvalidConfig, no GL call
//  19  owner-gate                GlOwnerGate: glGenTextures on GT rejected
//                                 before GL (sentinel name untouched, rejected
//                                 counter +1, function name recorded); the
//                                 owner-thread call succeeds and glGetError is 0
//
// The module creates and destroys its own window; it never touches the engine
// Application or any production render state. T14 is the real-device
// counterpart of the pure-CPU T12/T13 checks.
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

	std::string hex64(std::uint64_t value)
	{
		static const char* digits = "0123456789abcdef";
		std::string out(16, '0');
		for (int i = 15; i >= 0; --i)
		{
			out[static_cast<std::size_t>(i)] = digits[value & 0xF];
			value >>= 4;
		}
		return out;
	}

	std::uint64_t fnv1a64(const std::uint8_t* data, std::size_t size)
	{
		std::uint64_t hash = 14695981039346656037ull;
		for (std::size_t i = 0; i < size; ++i)
		{
			hash ^= static_cast<std::uint64_t>(data[i]);
			hash *= 1099511628211ull;
		}
		return hash;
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

	// ---- persistent worker threads (GT / RT) ----

	class WorkerThread
	{
	public:
		WorkerThread() = default;
		~WorkerThread() { stop(); }
		WorkerThread(const WorkerThread&) = delete;
		WorkerThread& operator=(const WorkerThread&) = delete;

		void start()
		{
			thread_ = std::thread([this] { loop(); });
			std::unique_lock<std::mutex> lock(mutex_);
			cv_.wait(lock, [this] { return started_; });
		}

		// Runs |task| on this thread and blocks until it finished.
		void run(const std::function<void()>& task)
		{
			{
				std::lock_guard<std::mutex> lock(mutex_);
				task_ = task;
				hasTask_ = true;
				done_ = false;
			}
			cv_.notify_all();
			std::unique_lock<std::mutex> lock(mutex_);
			cv_.wait(lock, [this] { return done_; });
			task_ = nullptr;
		}

		void stop()
		{
			if (!thread_.joinable()) return;
			{
				std::lock_guard<std::mutex> lock(mutex_);
				stop_ = true;
			}
			cv_.notify_all();
			thread_.join();
		}

		std::uint64_t hash() const { return hash_; }

	private:
		void loop()
		{
			hash_ = static_cast<std::uint64_t>(std::hash<std::thread::id>{}(std::this_thread::get_id()));
			{
				std::lock_guard<std::mutex> lock(mutex_);
				started_ = true;
			}
			cv_.notify_all();
			for (;;)
			{
				std::function<void()> task;
				{
					std::unique_lock<std::mutex> lock(mutex_);
					cv_.wait(lock, [this] { return hasTask_ || stop_; });
					if (stop_ && !hasTask_) return;
					task = std::move(task_);
					hasTask_ = false;
				}
				task();
				{
					std::lock_guard<std::mutex> lock(mutex_);
					done_ = true;
				}
				cv_.notify_all();
			}
		}

		std::thread thread_;
		std::mutex mutex_;
		std::condition_variable cv_;
		std::function<void()> task_;
		bool hasTask_{ false };
		bool done_{ false };
		bool stop_{ false };
		bool started_{ false };
		std::uint64_t hash_{ 0 };
	};

	// ---- value helpers ----

	int absDiff(int a, int b)
	{
		return a > b ? a - b : b - a;
	}

	int maxDeviation(const std::vector<std::uint8_t>& pixels, std::size_t offset, std::size_t count, int r, int g, int b, int a)
	{
		int worst = 0;
		for (std::size_t i = offset; i + 3 < offset + count; i += 4)
		{
			worst = std::max(worst, absDiff(static_cast<int>(pixels[i + 0]), r));
			worst = std::max(worst, absDiff(static_cast<int>(pixels[i + 1]), g));
			worst = std::max(worst, absDiff(static_cast<int>(pixels[i + 2]), b));
			worst = std::max(worst, absDiff(static_cast<int>(pixels[i + 3]), a));
		}
		return worst;
	}

	bool sameRegistry(const RegistryStats& a, const RegistryStats& b)
	{
		return a.liveResources == b.liveResources && a.retiringResources == b.retiringResources
			&& a.freeSlots == b.freeSlots && a.pagesInUse == b.pagesInUse
			&& a.pagesAcquiredTotal == b.pagesAcquiredTotal && a.pagesReleasedTotal == b.pagesReleasedTotal
			&& a.reclaimedTotal == b.reclaimedTotal && a.submissionsStarted == b.submissionsStarted
			&& a.submissionsCompleted == b.submissionsCompleted && a.leasesAcquired == b.leasesAcquired
			&& a.leasesReleased == b.leasesReleased && a.liveSubmissions == b.liveSubmissions;
	}

	bool sameRegistryCore(const RegistryStats& a, const RegistryStats& b)
	{
		return a.liveSubmissions == b.liveSubmissions && a.leasesAcquired == b.leasesAcquired
			&& a.leasesReleased == b.leasesReleased && a.pagesInUse == b.pagesInUse
			&& a.submissionsCompleted == b.submissionsCompleted;
	}
}

namespace GL_RUNTIME
{
	bool runFrameRhiOwnerVerification(const std::string& runId)
	{
		(void)runId;
		SubcheckLog log;
		log.caseId = "T14";

		WorkerThread gt;
		WorkerThread rt;
		gt.start();
		rt.start();
		const std::uint64_t mainHash = static_cast<std::uint64_t>(std::hash<std::thread::id>{}(std::this_thread::get_id()));
		const std::uint64_t gtHash = gt.hash();
		const std::uint64_t rtHash = rt.hash();

		GLFWwindow* window = nullptr;
		bool glfwReady = false;

		auto finish = [&](bool ok) -> bool {
			gt.stop();
			rt.stop();
			if (window != nullptr)
			{
				glfwMakeContextCurrent(nullptr);
				glfwDestroyWindow(window);
				window = nullptr;
			}
			if (glfwReady) glfwTerminate();
			emitFrameCheck(log, "rhi/owner");
			return ok;
		};

		auto failSetup = [&](const std::string& observed) -> bool {
			log.add("context-owner", false, observed);
			return finish(false);
		};

		// ---- setup: hidden GLFW window + OpenGL 4.6 core context ----
		if (glfwInit() != GLFW_TRUE)
		{
			return failSetup("setup-failed:glfwInit");
		}
		glfwReady = true;
		glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
		glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 4);
		glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 6);
		glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
		window = glfwCreateWindow(64, 64, "rhi-owner-t14", nullptr, nullptr);
		if (window == nullptr)
		{
			return failSetup("setup-failed:glfwCreateWindow");
		}
		glfwMakeContextCurrent(window);
		if (gladLoadGLLoader((GLADloadproc)glfwGetProcAddress) == 0)
		{
			return failSetup("setup-failed:gladLoadGLLoader");
		}
		// M5d: this thread owns the GL device for the rest of the module (and for the engine run).
		GL_RHI::bindGlOwnerThread();

		std::uint64_t presentCallbacks = 0;
		GlExecutorConfig cfg;
		cfg.width = 64;
		cfg.height = 64;
		cfg.presentCallback = [&] {
			++presentCallbacks;
			glfwSwapBuffers(window);
		};

		auto created = GlExecutor::create(cfg);
		if (!created.ok || created.value == nullptr)
		{
			return failSetup(text("setup-failed:create:", errorCodeName(created.code)));
		}
		std::unique_ptr<GlExecutor> exec = std::move(created.value);
		std::shared_ptr<GlExecutorStats> st = exec->stats();

		// ---- 1. context-owner ----
		{
			const bool ownerOk = exec->alive() && exec->onOwnerThread() && exec->ownerThreadHash() == mainHash;
			const bool distinct = gtHash != mainHash && rtHash != mainHash && gtHash != rtHash;
			const bool ok = ownerOk && distinct;
			log.add("context-owner", ok, text("alive=", exec->alive() ? 1 : 0, ",onOwner=", exec->onOwnerThread() ? 1 : 0,
				",ownerHash=", hex64(exec->ownerThreadHash()), ",mainHash=", hex64(mainHash), ",gtDiff=", gtHash != mainHash ? 1 : 0,
				",rtDiff=", rtHash != mainHash ? 1 : 0, ",gtRtDiff=", gtHash != rtHash ? 1 : 0));
		}

		// ---- 2. query-device ----
		{
			auto q = exec->query();
			const DeviceQuery& d = q.value;
			const bool ok = q.ok && d.valid && !d.vendor.empty() && !d.renderer.empty() && !d.version.empty() && !d.glslVersion.empty()
				&& d.maxTextureSize >= 64 && d.maxColorAttachments >= 1 && d.glError == 0 && st->queries == 1;
			log.add("query-device", ok, text("ok=", q.ok ? 1 : 0, ",valid=", d.valid ? 1 : 0, ",vendorLen=", d.vendor.size(),
				",rendererLen=", d.renderer.size(), ",versionLen=", d.version.size(), ",glslLen=", d.glslVersion.size(),
				",maxTex=", d.maxTextureSize, ",maxColor=", d.maxColorAttachments, ",glError=", d.glError, ",queries=", st->queries));
		}

		// ---- 3. create-resources ----
		Handle colorHandle{};
		Handle depthHandle{};
		Handle uploadHandle{};
		Handle bufferHandle{};
		Handle pipelineHandle{};
		Handle materialHandle{};
		Handle fontHandle{};
		ResourceRef colorRef{};
		ResourceRef depthRef{};
		ResourceRef uploadRef{};

		auto createResource = [&](const ResourceDesc& desc, Handle& out) -> bool {
			auto r = exec->create(desc);
			if (!r.ok) return false;
			out = r.value;
			return true;
		};

		{
			ResourceDesc d;
			d.kind = ResourceKind::Texture;
			d.format = PixelFormat::RGBA8;
			d.width = 64;
			d.height = 64;
			d.colorAttachment = true;
			d.sampled = true;
			const bool c1 = createResource(d, colorHandle);

			d = ResourceDesc{};
			d.kind = ResourceKind::Texture;
			d.format = PixelFormat::Depth24;
			d.width = 64;
			d.height = 64;
			d.depthAttachment = true;
			d.sampled = false;
			const bool c2 = createResource(d, depthHandle);

			d = ResourceDesc{};
			d.kind = ResourceKind::Texture;
			d.format = PixelFormat::RGBA8;
			d.width = 8;
			d.height = 8;
			d.sampled = true;
			const bool c3 = createResource(d, uploadHandle);

			d = ResourceDesc{};
			d.kind = ResourceKind::Buffer;
			d.sizeBytes = 64;
			const bool c4 = createResource(d, bufferHandle);

			d = ResourceDesc{};
			d.kind = ResourceKind::Pipeline;
			const bool c5 = createResource(d, pipelineHandle);

			d = ResourceDesc{};
			d.kind = ResourceKind::Material;
			const bool c6 = createResource(d, materialHandle);

			colorRef = ResourceRef{ colorHandle, 1 };
			depthRef = ResourceRef{ depthHandle, 1 };
			uploadRef = ResourceRef{ uploadHandle, 1 };

			const bool allCreated = c1 && c2 && c3 && c4 && c5 && c6;
			const bool ok = allCreated && st->objectsCreated == 6 && st->objectsLive == 6 && exec->createdOrder().size() == 6;
			log.add("create-resources", ok, text("ok=", allCreated ? 1 : 0, ",created=", st->objectsCreated, ",live=", st->objectsLive,
				",order=", exec->createdOrder().size()));
		}

		// ---- 4. upload-verify ----
		std::array<std::uint8_t, 256> pattern{};
		for (int y = 0; y < 8; ++y)
		{
			for (int x = 0; x < 8; ++x)
			{
				const int i = (y * 8 + x) * 4;
				pattern[static_cast<std::size_t>(i + 0)] = static_cast<std::uint8_t>(x * 30);
				pattern[static_cast<std::size_t>(i + 1)] = static_cast<std::uint8_t>(y * 30);
				pattern[static_cast<std::size_t>(i + 2)] = 128;
				pattern[static_cast<std::size_t>(i + 3)] = 255;
			}
		}
		const std::uint64_t patternDigest = fnv1a64(pattern.data(), pattern.size());
		{
			auto up = exec->upload(uploadRef, reinterpret_cast<const std::byte*>(pattern.data()), pattern.size(), 0);
			auto rb = exec->readback(CaptureRequest{ 1, uploadRef, RectI{} });
			bool match = rb.ok && rb.value.valid && rb.value.width == 8 && rb.value.height == 8 && rb.value.pixels.size() == 256;
			if (match) match = std::memcmp(rb.value.pixels.data(), pattern.data(), 256) == 0;
			const bool digestOk = rb.ok && rb.value.digest == patternDigest;
			const bool ok = up.ok && match && digestOk && st->uploads == 1 && st->uploadBytes == 256;
			log.add("upload-verify", ok, text("ok=", up.ok ? 1 : 0, ",uploads=", st->uploads, ",uploadBytes=", st->uploadBytes,
				",rb=", rb.ok ? 1 : 0, ",w=", rb.value.width, ",h=", rb.value.height, ",bytes=", rb.value.pixels.size(),
				",match=", match ? 1 : 0, ",digest=", hex64(rb.value.digest), ",expect=", hex64(patternDigest)));
		}

		// ---- 5. clear-verify ----
		{
			ClearDesc cd;
			cd.flags = ClearFlags::Color;
			cd.color = { 0.25f, 0.5f, 0.75f, 1.0f };
			auto cl = exec->clear(colorRef, cd);
			auto rb = exec->readback(CaptureRequest{ 2, colorRef, RectI{} });
			const bool shape = rb.ok && rb.value.valid && rb.value.width == 64 && rb.value.height == 64 && rb.value.pixels.size() == 64 * 64 * 4;
			const int maxDev = shape ? maxDeviation(rb.value.pixels, 0, rb.value.pixels.size(), 64, 128, 191, 255) : 999;
			const bool near = shape && maxDev <= 2;
			const bool ok = cl.ok && near && st->clears == 1;
			log.add("clear-verify", ok, text("ok=", cl.ok ? 1 : 0, ",clears=", st->clears, ",rb=", rb.ok ? 1 : 0, ",w=", rb.value.width,
				",h=", rb.value.height, ",maxDev=", maxDev, ",near=", near ? 1 : 0));
		}

		// ---- 6. readback-region ----
		{
			CaptureRequest req;
			req.frameId = 3;
			req.source = colorRef;
			req.region = RectI{ 2, 1, 4, 4 };
			auto rb = exec->readback(req);
			const bool shape = rb.ok && rb.value.valid && rb.value.width == 4 && rb.value.height == 4 && rb.value.pixels.size() == 64
				&& rb.value.region.x == 2 && rb.value.region.y == 1 && rb.value.region.width == 4 && rb.value.region.height == 4;
			const int maxDev = shape ? maxDeviation(rb.value.pixels, 0, rb.value.pixels.size(), 64, 128, 191, 255) : 999;
			const bool near = shape && maxDev <= 2;
			log.add("readback-region", near, text("ok=", rb.ok ? 1 : 0, ",w=", rb.value.width, ",h=", rb.value.height,
				",bytes=", rb.value.pixels.size(), ",region=", rb.value.region.x, ",", rb.value.region.y, ",", rb.value.region.width, ",",
				rb.value.region.height, ",maxDev=", maxDev, ",near=", near ? 1 : 0));
		}

		// ---- 7. execute-replay ----
		Commands commands;
		commands.frameId = 3001;
		commands.sceneEpoch = 1;
		commands.frameDigest = 0x9E3779B97F4A7C15ull;
		{
			BeginPassCmd bp;
			bp.pass = 1;
			bp.viewId = 77;
			bp.viewport = Viewport{ 0, 0, 64, 64 };
			bp.colors = { colorRef };
			bp.depth = depthRef;
			bp.clear.flags = ClearFlags::Color | ClearFlags::Depth;
			bp.clear.color = { 0.5f, 0.25f, 0.75f, 1.0f };
			bp.clear.depth = 1.0f;
			bp.access = { AccessDecl{ colorRef, AccessFlags::Write, 0, 0 }, AccessDecl{ depthRef, AccessFlags::Write, 0, 0 } };
			commands.list.emplace_back(bp);

			EndPassCmd ep;
			ep.pass = 1;
			commands.list.emplace_back(ep);

			CaptureCmd cap;
			cap.frameId = 3001;
			cap.source = colorRef;
			cap.stage = CaptureStage::SceneColor;
			cap.region = RectI{ 0, 0, 64, 64 };
			commands.list.emplace_back(cap);

			PresentCmd pr;
			pr.viewId = 77;
			commands.list.emplace_back(pr);
		}
		{
			const std::uint64_t issuedBefore = st->commandsIssued;
			const std::uint64_t capturesBefore = st->captures;
			auto r = exec->execute(commands);
			const RegistryStats reg = exec->registryStats();
			const bool ok = r.ok && r.value.completion != 0 && st->submits == 1 && st->failedSubmissions == 0 && st->rollbacks == 0
				&& st->presents == 1 && presentCallbacks == 1 && st->commandsIssued - issuedBefore == 4
				&& st->captures - capturesBefore == 1 && reg.liveSubmissions == 0 && reg.pagesInUse == 0
				&& reg.leasesAcquired == reg.leasesReleased && reg.leasesAcquired > 0 && reg.submissionsCompleted >= 1;
			log.add("execute-replay", ok, text("ok=", r.ok ? 1 : 0, ",completion=", r.value.completion, ",submits=", st->submits,
				",failed=", st->failedSubmissions, ",rollbacks=", st->rollbacks, ",presents=", st->presents, ",callbacks=", presentCallbacks,
				",issuedDelta=", st->commandsIssued - issuedBefore, ",capturesDelta=", st->captures - capturesBefore,
				",liveSubmissions=", reg.liveSubmissions, ",pagesInUse=", reg.pagesInUse, ",leases=", reg.leasesAcquired, "/",
				reg.leasesReleased, ",completed=", reg.submissionsCompleted));
		}

		// ---- 8. replay-capture ----
		{
			const std::uint64_t capturesBefore = st->captures;
			auto rb1 = exec->readback(CaptureRequest{ 2, colorRef, RectI{} });
			auto rb2 = exec->readback(CaptureRequest{ 3, colorRef, RectI{} });
			const bool shape = rb1.ok && rb2.ok && rb1.value.valid && rb2.value.valid && rb1.value.width == 64 && rb1.value.height == 64
				&& rb2.value.width == 64 && rb2.value.height == 64 && rb1.value.pixels.size() == 64 * 64 * 4
				&& rb2.value.pixels.size() == 64 * 64 * 4;
			const int maxDev = shape ? maxDeviation(rb1.value.pixels, 0, rb1.value.pixels.size(), 128, 64, 191, 255) : 999;
			const bool near = shape && maxDev <= 2;
			const bool sameDigest = rb1.ok && rb2.ok && rb1.value.digest == rb2.value.digest;
			const bool ok = near && sameDigest && st->captures - capturesBefore == 2;
			log.add("replay-capture", ok, text("ok=", (rb1.ok && rb2.ok) ? 1 : 0, ",w=", rb1.value.width, ",h=", rb1.value.height,
				",maxDev=", maxDev, ",near=", near ? 1 : 0, ",digest1=", hex64(rb1.value.digest), ",digest2=", hex64(rb2.value.digest),
				",same=", sameDigest ? 1 : 0, ",capturesDelta=", st->captures - capturesBefore));
		}

		// ---- 9. font-atlas ----
		{
			const std::uint64_t createdBefore = st->objectsCreated;
			const std::uint64_t liveBefore = st->objectsLive;
			ImGui::CreateContext();
			ImGuiIO& io = ImGui::GetIO();
			io.Fonts->AddFontDefault();
			unsigned char* atlasPixels = nullptr;
			int atlasWidth = 0;
			int atlasHeight = 0;
			io.Fonts->GetTexDataAsRGBA32(&atlasPixels, &atlasWidth, &atlasHeight);
			const bool atlasOk = atlasPixels != nullptr && atlasWidth > 0 && atlasHeight > 0;
			const std::size_t atlasBytes = atlasOk ? static_cast<std::size_t>(atlasWidth) * static_cast<std::size_t>(atlasHeight) * 4 : 0;
			const std::uint64_t atlasDigest = atlasOk ? fnv1a64(atlasPixels, atlasBytes) : 0;
			auto fr = exec->uploadFontAtlas(atlasPixels, static_cast<std::uint32_t>(atlasWidth), static_cast<std::uint32_t>(atlasHeight));
			bool ok = atlasOk && fr.ok && st->fonts == 1 && st->objectsCreated - createdBefore == 1 && st->objectsLive - liveBefore == 1;
			std::uint64_t rbDigest1 = 0;
			std::uint64_t rbDigest2 = 0;
			std::uint32_t rbW = 0;
			std::uint32_t rbH = 0;
			std::size_t rbBytes = 0;
			if (fr.ok)
			{
				fontHandle = fr.value;
				auto rb1 = exec->readback(CaptureRequest{ 5, ResourceRef{ fr.value, 1 }, RectI{} });
				auto rb2 = exec->readback(CaptureRequest{ 6, ResourceRef{ fr.value, 1 }, RectI{} });
				rbDigest1 = rb1.value.digest;
				rbDigest2 = rb2.value.digest;
				rbW = rb1.value.width;
				rbH = rb1.value.height;
				rbBytes = rb1.value.pixels.size();
				ok = ok && rb1.ok && rb2.ok && rb1.value.valid && rb2.value.valid && rbW == static_cast<std::uint32_t>(atlasWidth)
					&& rbH == static_cast<std::uint32_t>(atlasHeight) && rbBytes == atlasBytes && rbDigest1 == atlasDigest
					&& rbDigest2 == atlasDigest;
			}
			ImGui::DestroyContext();
			log.add("font-atlas", ok, text("ok=", atlasOk ? 1 : 0, ",fw=", atlasWidth, ",fh=", atlasHeight, ",fonts=", st->fonts,
				",createdDelta=", st->objectsCreated - createdBefore, ",liveDelta=", st->objectsLive - liveBefore, ",rbW=", rbW, ",rbH=", rbH,
				",bytes=", rbBytes, ",digest=", hex64(rbDigest1), ",expect=", hex64(atlasDigest),
				",match=", (rbDigest1 == atlasDigest && rbDigest2 == atlasDigest) ? 1 : 0));
		}

		// ---- 10/11. wrong-thread rejection: 13 device calls on GT / RT ----
		auto thirteenCalls = [&](std::array<ErrorCode, 13>& codes, std::array<bool, 13>& oks) {
			std::array<std::uint8_t, 256> localAtlas{};
			std::array<std::byte, 16> localBytes{};
			ResourceDesc bufferDesc;
			bufferDesc.kind = ResourceKind::Buffer;
			bufferDesc.sizeBytes = 16;
			ClearDesc clearDesc;
			clearDesc.flags = ClearFlags::Color;
			clearDesc.color = { 0.0f, 0.0f, 0.0f, 1.0f };
			CaptureRequest rbReq;
			rbReq.frameId = 1;
			rbReq.source = uploadRef;
			rbReq.region = RectI{};
			Submission dummy;
			dummy.sequence = 1;
			dummy.completion = 1;

			{ auto r = exec->create(bufferDesc); codes[0] = r.code; oks[0] = r.ok; }
			{ auto s = exec->upload(uploadRef, localBytes.data(), localBytes.size(), 0); codes[1] = s.code; oks[1] = s.ok; }
			{ auto s = exec->clear(colorRef, clearDesc); codes[2] = s.code; oks[2] = s.ok; }
			{ auto r = exec->readback(rbReq); codes[3] = r.code; oks[3] = r.ok; }
			{ auto r = exec->query(); codes[4] = r.code; oks[4] = r.ok; }
			{ auto r = exec->uploadFontAtlas(localAtlas.data(), 8, 8); codes[5] = r.code; oks[5] = r.ok; }
			{ auto s = exec->present(77); codes[6] = s.code; oks[6] = s.ok; }
			{ auto r = exec->execute(commands); codes[7] = r.code; oks[7] = r.ok; }
			{ auto s = exec->rollback(dummy); codes[8] = s.code; oks[8] = s.ok; }
			{ auto s = exec->retire(colorHandle); codes[9] = s.code; oks[9] = s.ok; }
			{ auto r = exec->newVersion(colorHandle); codes[10] = r.code; oks[10] = r.ok; }
			{ auto s = exec->shutdown(); codes[11] = s.code; oks[11] = s.ok; }
			{ auto s = exec->injectFailureAfter(0); codes[12] = s.code; oks[12] = s.ok; }
		};

		auto countCodes = [](const std::array<ErrorCode, 13>& codes, const std::array<bool, 13>& oks, ErrorCode expected) {
			int count = 0;
			for (std::size_t i = 0; i < codes.size(); ++i)
			{
				if (codes[i] == expected && !oks[i]) ++count;
			}
			return count;
		};

		auto codeList = [](const std::array<ErrorCode, 13>& codes) {
			std::string out;
			for (std::size_t i = 0; i < codes.size(); ++i)
			{
				if (i != 0) out += ",";
				out += errorCodeName(codes[i]);
			}
			return out;
		};

		auto wrongThreadTest = [&](const char* name, WorkerThread& worker) {
			const std::uint64_t glBefore = st->glCalls;
			const std::uint64_t rejectionsBefore = st->wrongThreadRejections;
			const std::uint64_t wtRollbacksBefore = st->wrongThreadRollbacks;
			const std::uint64_t createdBefore = st->objectsCreated;
			const std::uint64_t deletedBefore = st->objectsDeleted;
			const RegistryStats regBefore = exec->registryStats();
			std::array<ErrorCode, 13> codes{};
			std::array<bool, 13> oks{};
			worker.run([&] { thirteenCalls(codes, oks); });
			const int wrong = countCodes(codes, oks, ErrorCode::WrongThread);
			const RegistryStats regAfter = exec->registryStats();
			const bool regSame = sameRegistryCore(regBefore, regAfter);
			const bool ok = wrong == 13 && st->glCalls == glBefore && st->wrongThreadRejections - rejectionsBefore == 13
				&& st->wrongThreadRollbacks - wtRollbacksBefore == 1 && st->objectsCreated == createdBefore
				&& st->objectsDeleted == deletedBefore && regSame && exec->alive();
			log.add(name, ok, text("codes=", wrong, "/13,glCallsDelta=", st->glCalls - glBefore, ",rejectionsDelta=",
				st->wrongThreadRejections - rejectionsBefore, ",wtRollbacksDelta=", st->wrongThreadRollbacks - wtRollbacksBefore,
				",createdDelta=", st->objectsCreated - createdBefore, ",deletedDelta=", st->objectsDeleted - deletedBefore,
				",regSame=", regSame ? 1 : 0, ",alive=", exec->alive() ? 1 : 0, ",codes=", codeList(codes)));
		};
		wrongThreadTest("wrong-thread-gt-rejected", gt);
		wrongThreadTest("wrong-thread-rt-rejected", rt);

		// ---- 12. rollback-nonowner-rejected ----
		{
			const std::uint64_t failedBefore = st->failedSubmissions;
			const std::uint64_t issuedBefore = st->commandsIssued;
			const std::uint64_t rollbacksBefore = st->rollbacks;
			const std::uint64_t wtRollbacksBefore = st->wrongThreadRollbacks;
			auto inj = exec->injectFailureAfter(0);
			auto r = exec->execute(commands);
			const bool execFailed = !r.ok && r.code == ErrorCode::ExecutionFailed && r.commandIndex == 0 && r.value.completion != 0;
			const std::uint64_t failedDelta = st->failedSubmissions - failedBefore;
			const std::uint64_t issuedDelta = st->commandsIssued - issuedBefore;
			const RegistryStats regMid = exec->registryStats();
			const std::uint64_t glBeforeRejects = st->glCalls;
			std::array<ErrorCode, 2> codes{};
			std::array<bool, 2> oks{};
			gt.run([&] { auto s = exec->rollback(r.value); codes[0] = s.code; oks[0] = s.ok; });
			rt.run([&] { auto s = exec->rollback(r.value); codes[1] = s.code; oks[1] = s.ok; });
			const bool gtRtRejected = codes[0] == ErrorCode::WrongThread && codes[1] == ErrorCode::WrongThread && !oks[0] && !oks[1];
			const std::uint64_t wtRollbacksDelta = st->wrongThreadRollbacks - wtRollbacksBefore;
			const bool glSame = st->glCalls == glBeforeRejects;
			const RegistryStats regAfterRejects = exec->registryStats();
			const bool liveStill1 = regAfterRejects.liveSubmissions == 1;
			auto rb = exec->rollback(r.value);
			const RegistryStats regAfter = exec->registryStats();
			const bool ok = inj.ok && execFailed && failedDelta == 1 && issuedDelta == 0 && regMid.liveSubmissions == 1
				&& gtRtRejected && wtRollbacksDelta == 2 && glSame && liveStill1 && rb.ok
				&& st->rollbacks - rollbacksBefore == 1 && regAfter.liveSubmissions == 0
				&& regAfter.leasesAcquired == regAfter.leasesReleased;
			log.add("rollback-nonowner-rejected", ok, text("inj=", inj.ok ? 1 : 0, ",exec=", errorCodeName(r.code), "@", r.commandIndex,
				",completion=", r.value.completion, ",failedDelta=", failedDelta, ",issuedDelta=", issuedDelta, ",liveMid=", regMid.liveSubmissions,
				",gt=", errorCodeName(codes[0]), ",rt=", errorCodeName(codes[1]), ",wtRollbacksDelta=", wtRollbacksDelta,
				",glCallsDelta=", st->glCalls - glBeforeRejects, ",liveAfterRejects=", regAfterRejects.liveSubmissions,
				",ownerRollback=", rb.ok ? 1 : 0, ",rollbacksDelta=", st->rollbacks - rollbacksBefore, ",liveAfter=", regAfter.liveSubmissions,
				",leases=", regAfter.leasesAcquired, "/", regAfter.leasesReleased));
		}

		// ---- 13. rollback-path ----
		{
			const std::uint64_t failedBefore = st->failedSubmissions;
			const std::uint64_t issuedBefore = st->commandsIssued;
			const std::uint64_t rollbacksBefore = st->rollbacks;
			auto inj = exec->injectFailureAfter(2);
			auto r2 = exec->execute(commands);
			const bool r2Failed = !r2.ok && r2.code == ErrorCode::ExecutionFailed && r2.commandIndex == 2 && r2.value.completion != 0;
			const std::uint64_t failedDelta = st->failedSubmissions - failedBefore;
			const std::uint64_t issuedDelta = st->commandsIssued - issuedBefore;
			const std::uint64_t glBeforeAgain = st->glCalls;
			const std::uint64_t issuedBeforeAgain = st->commandsIssued;
			const std::uint64_t failedBeforeAgain = st->failedSubmissions;
			auto again = exec->execute(commands);
			const bool isolated = !again.ok && again.code == ErrorCode::DeviceIsolated && st->commandsIssued == issuedBeforeAgain
				&& st->failedSubmissions == failedBeforeAgain && st->glCalls == glBeforeAgain;
			auto rb = exec->rollback(r2.value);
			const RegistryStats regAfterRollback = exec->registryStats();
			const bool regOk = regAfterRollback.liveSubmissions == 0 && regAfterRollback.leasesAcquired == regAfterRollback.leasesReleased
				&& regAfterRollback.pagesInUse == 0;
			const std::uint64_t submitsBeforeFinal = st->submits;
			auto replay = exec->execute(commands);
			const bool replayOk = replay.ok && st->submits - submitsBeforeFinal == 1;
			auto rbColor = exec->readback(CaptureRequest{ 4, colorRef, RectI{} });
			const bool shape = rbColor.ok && rbColor.value.valid && rbColor.value.width == 64 && rbColor.value.height == 64
				&& rbColor.value.pixels.size() == 64 * 64 * 4;
			const int maxDev = shape ? maxDeviation(rbColor.value.pixels, 0, rbColor.value.pixels.size(), 128, 64, 191, 255) : 999;
			const bool near = shape && maxDev <= 2;
			const bool ok = inj.ok && r2Failed && failedDelta == 1 && issuedDelta == 2 && isolated && rb.ok
				&& st->rollbacks - rollbacksBefore == 1 && regOk && replayOk && near;
			log.add("rollback-path", ok, text("inj=", inj.ok ? 1 : 0, ",exec=", errorCodeName(r2.code), "@", r2.commandIndex,
				",completion=", r2.value.completion, ",failedDelta=", failedDelta, ",issuedDelta=", issuedDelta, ",again=",
				errorCodeName(again.code), ",isolated=", isolated ? 1 : 0, ",rollback=", rb.ok ? 1 : 0, ",rollbacksDelta=",
				st->rollbacks - rollbacksBefore, ",liveAfterRollback=", regAfterRollback.liveSubmissions, ",leases=",
				regAfterRollback.leasesAcquired, "/", regAfterRollback.leasesReleased, ",pages=", regAfterRollback.pagesInUse,
				",replay=", replay.ok ? 1 : 0, ",submitsDelta=", st->submits - submitsBeforeFinal, ",maxDev=", maxDev,
				",near=", near ? 1 : 0));
		}

		// ---- 14. release-order ----
		{
			const std::uint64_t deletedBefore = st->objectsDeleted;
			const bool r1 = exec->retire(fontHandle, kImmediateCompletion).ok;
			const bool r2 = exec->retire(materialHandle, kImmediateCompletion).ok;
			const bool r3 = exec->retire(pipelineHandle, kImmediateCompletion).ok;
			const bool r4 = exec->retire(bufferHandle, kImmediateCompletion).ok;
			const bool r5 = exec->retire(uploadHandle, kImmediateCompletion).ok;
			const bool r6 = exec->retire(depthHandle, kImmediateCompletion).ok;
			const bool r7 = exec->retire(colorHandle, kImmediateCompletion).ok;
			const int retired = (r1 ? 1 : 0) + (r2 ? 1 : 0) + (r3 ? 1 : 0) + (r4 ? 1 : 0) + (r5 ? 1 : 0) + (r6 ? 1 : 0) + (r7 ? 1 : 0);
			const std::vector<Handle> createdOrder = exec->createdOrder();
			const std::vector<Handle> releaseOrder = exec->releaseOrder();
			bool reverse = createdOrder.size() == 7 && releaseOrder.size() == 7;
			if (reverse)
			{
				for (std::size_t i = 0; i < 7; ++i)
				{
					if (!(releaseOrder[i] == createdOrder[6 - i])) reverse = false;
				}
			}
			const bool backFront = !createdOrder.empty() && !releaseOrder.empty() && releaseOrder.back() == createdOrder.front();
			const bool ok = retired == 7 && st->objectsDeleted - deletedBefore == 7 && st->objectsLive == 0 && reverse && backFront
				&& st->releaseOrderViolations == 0;
			log.add("release-order", ok, text("retired=", retired, "/7,deletedDelta=", st->objectsDeleted - deletedBefore, ",live=",
				st->objectsLive, ",created=", createdOrder.size(), ",released=", releaseOrder.size(), ",reverse=", reverse ? 1 : 0,
				",backFront=", backFront ? 1 : 0, ",violations=", st->releaseOrderViolations));
		}

		// ---- 15. static-cache-exit ----
		{
			auto sd = exec->shutdown();
			const bool shutdownOk = sd.ok && st->shutdowns == 1 && !exec->alive() && st->objectsLive == 0;
			const std::uint64_t glCalls0 = st->glCalls;
			const std::uint64_t afterBefore = st->afterShutdownRejections;
			const RegistryStats regBefore = exec->registryStats();
			std::array<ErrorCode, 13> codes{};
			std::array<bool, 13> oks{};
			thirteenCalls(codes, oks);
			const int ownerShutdown = countCodes(codes, oks, ErrorCode::OwnerShutdown);
			const RegistryStats regAfter = exec->registryStats();
			const bool regSame = sameRegistry(regBefore, regAfter);
			const bool ok = shutdownOk && ownerShutdown == 13 && st->afterShutdownRejections - afterBefore == 13
				&& st->glCalls == glCalls0 && !exec->alive() && regSame;
			log.add("static-cache-exit", ok, text("shutdown=", sd.ok ? 1 : 0, ",shutdowns=", st->shutdowns, ",alive=", exec->alive() ? 1 : 0,
				",live=", st->objectsLive, ",codes=", ownerShutdown, "/13,afterShutdownDelta=", st->afterShutdownRejections - afterBefore,
				",glCallsDelta=", st->glCalls - glCalls0, ",regSame=", regSame ? 1 : 0, ",codes=", codeList(codes)));
		}

		// ---- 16. destructor-wrong-thread ----
		{
			auto created2 = GlExecutor::create(cfg);
			bool ok = false;
			std::string observed;
			if (!created2.ok || created2.value == nullptr)
			{
				observed = text("create-failed:", errorCodeName(created2.code));
			}
			else
			{
				std::unique_ptr<GlExecutor> exec2 = std::move(created2.value);
				std::shared_ptr<GlExecutorStats> st2 = exec2->stats();
				ResourceDesc bd;
				bd.kind = ResourceKind::Buffer;
				bd.sizeBytes = 16;
				ResourceDesc md;
				md.kind = ResourceKind::Material;
				auto c1 = exec2->create(bd);
				auto c2 = exec2->create(md);
				const std::uint64_t glCalls2 = st2->glCalls;
				const bool pre = c1.ok && c2.ok && st2->objectsCreated == 2 && st2->objectsLive == 2 && st2->objectsDeleted == 0;
				std::unique_ptr<GlExecutor>* slot = &exec2;
				gt.run([slot] {
					std::unique_ptr<GlExecutor> doomed = std::move(*slot);
					doomed.reset();
				});
				ok = pre && st2->destructorWrongThread == 1 && st2->objectsDeleted == 0 && st2->objectsLive == 2
					&& st2->glCalls == glCalls2 && st2->shutdowns == 0;
				observed = text("pre=", pre ? 1 : 0, ",created=", st2->objectsCreated, ",live=", st2->objectsLive, ",deleted=",
					st2->objectsDeleted, ",destructorWrongThread=", st2->destructorWrongThread, ",glCallsDelta=", st2->glCalls - glCalls2,
					",shutdowns=", st2->shutdowns);
			}
			log.add("destructor-wrong-thread", ok, observed);
		}

		// ---- 17. create-failure-no-context ----
		{
			const std::uint64_t glBefore = st->glCalls;
			Result<std::unique_ptr<GlExecutor>> r;
			gt.run([&] { r = GlExecutor::create(cfg); });
			const bool ok = !r.ok && r.code == ErrorCode::NoContext && r.value == nullptr && st->glCalls == glBefore;
			log.add("create-failure-no-context", ok, text("ok=", r.ok ? 1 : 0, ",code=", errorCodeName(r.code), ",null=",
				r.value == nullptr ? 1 : 0, ",glCallsDelta=", st->glCalls - glBefore));
		}

		// ---- 18. create-failure-invalid-config ----
		{
			const std::uint64_t glBefore = st->glCalls;
			auto attempt = [&](std::uint32_t w, std::uint32_t h) {
				GlExecutorConfig c;
				c.width = w;
				c.height = h;
				return GlExecutor::create(c);
			};
			auto a = attempt(0, 64);
			auto b = attempt(20000, 64);
			auto c = attempt(64, 0);
			const bool ok = !a.ok && a.code == ErrorCode::InvalidConfig && a.value == nullptr
				&& !b.ok && b.code == ErrorCode::InvalidConfig && b.value == nullptr
				&& !c.ok && c.code == ErrorCode::InvalidConfig && c.value == nullptr && st->glCalls == glBefore;
			log.add("create-failure-invalid-config", ok, text("codes=", errorCodeName(a.code), ",", errorCodeName(b.code), ",",
				errorCodeName(c.code), ",null=", (a.value == nullptr ? 1 : 0) + (b.value == nullptr ? 1 : 0) + (c.value == nullptr ? 1 : 0),
				",glCallsDelta=", st->glCalls - glBefore));
		}

		// ---- 19. owner-gate ----
		// M5d single GL owner: every entry point reached by the legacy binder or by
		// the executor passes through the GlOwnerGate wrappers (GlOwnerGate.h).
		// A non-owner thread is rejected before glad is touched; the owner thread passes.
		{
			const bool boundOk = GL_RHI::glOwnerThreadBound() && GL_RHI::glOnOwnerThread()
				&& GL_RHI::glOwnerGateOwnerThreadHash() == mainHash;
			const std::uint64_t rejectedBefore = GL_RHI::glOwnerGateRejectedCalls();
			const std::uint64_t allowedBefore = GL_RHI::glOwnerGateAllowedCalls();
			GLuint wrongTex = 0xDEADBEEFu;
			bool wrongOnOwner = true;
			gt.run([&] {
				wrongOnOwner = GL_RHI::glOnOwnerThread();
				glGenTextures(1, &wrongTex);
			});
			const std::uint64_t rejectedAfter = GL_RHI::glOwnerGateRejectedCalls();
			const char* const rejectedFn = GL_RHI::glOwnerGateLastRejectedFunction();
			const bool rejectedOk = rejectedAfter == rejectedBefore + 1 && !wrongOnOwner
				&& wrongTex == 0xDEADBEEFu && rejectedFn != nullptr && std::strcmp(rejectedFn, "glGenTextures") == 0;
			GLuint ownerTex = 0;
			glGenTextures(1, &ownerTex);
			const GLenum ownerErr = glGetError();
			const std::uint64_t allowedAfter = GL_RHI::glOwnerGateAllowedCalls();
			const bool ownerOk = ownerTex != 0 && ownerErr == GL_NO_ERROR && allowedAfter >= allowedBefore + 1;
			const GLenum cleanupErr = ownerTex != 0 ? (glDeleteTextures(1, &ownerTex), glGetError()) : GL_INVALID_VALUE;
			const bool ok = boundOk && rejectedOk && ownerOk && cleanupErr == GL_NO_ERROR;
			log.add("owner-gate", ok, text("bound=", boundOk ? 1 : 0, ",rejected=", rejectedAfter - rejectedBefore,
				",fn=", rejectedFn != nullptr ? rejectedFn : "(none)", ",sentinel=", wrongTex == 0xDEADBEEFu ? 1 : 0,
				",wrongOnOwner=", wrongOnOwner ? 1 : 0, ",ownerTex=", ownerTex != 0 ? 1 : 0, ",ownerErr=", ownerErr,
				",cleanupErr=", cleanupErr, ",allowedDelta=", allowedAfter - allowedBefore));
		}

		exec.reset();
		return finish(log.count == 19 && log.allPassed);
	}
}
