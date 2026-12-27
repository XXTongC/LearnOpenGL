// M8 / T17 verification: frame runtime lifecycle (RuntimeFrameExecution).
//
// Drives the real RuntimeFrameExecution (application/RuntimeFrameExecution.h)
// through the hidden-window GL device handshake, frame execution, closing and
// teardown, and prints machine-readable evidence consumed by
// tools/runtime_evidence.psm1:
//
//   FrameRuntimeSubcheck id=T17 sub=<name> passed=yes|no observed=<token>
//   FrameRuntimeStats case=T17 subchecks=7 passed=7 failed=0 iterations=20 execution=<mode>
//   FrameCheck id=T17 case=runtime/lifecycle execution=<mode> passed=yes|no
//
// The seven sub-assertions run in a fixed order; the first six iterate 20
// times. The harness only creates hidden GLFW OpenGL 4.6 core windows: it
// never makes a context current, never loads GLAD, never binds the GL owner
// and never calls a GL entry point. Every window is destroyed only after
// shutdown() returned. Device ownership, GL work and the release chain happen
// inside the execution (on the GT in Single mode, on the dedicated RT in
// Threaded mode), which is exactly what the recorded facts prove.
//
// Deadlines only protect against hangs; normal iteration timing is not used as
// a pacing condition. Nothing is written to stderr.

#include "RuntimeRuntimeLifecycleVerification.h"

#include "RuntimeFrameExecution.h"

#include "../engine/frame/FrameExchange.h"
#include "../engine/frame/FramePacket.h"
#include "../renderer/rhi/gl/GlOwnerGate.h"
#include "../third_party/glad/glad.h"
#include "../third_party/GLFW/glfw3.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace GL_RUNTIME
{
	namespace
	{
		using namespace GL_FRAME;
		using Clock = std::chrono::steady_clock;

		constexpr int kIterations = 20;
		constexpr int kWindowWidth = 64;
		constexpr int kWindowHeight = 64;
		constexpr int kHandshakeTimeoutMs = 5000;
		constexpr std::int64_t kShutdownLimitMs = 5000;
		constexpr std::int64_t kDrainLimitMs = 3000;
		constexpr int kControlCapacity = 8;
		constexpr int kResizeWidth = 640;
		constexpr int kResizeHeight = 360;

		// ---- reporting -------------------------------------------------------

		template <typename... Args>
		std::string text(Args&&... args)
		{
			std::ostringstream out;
			(out << ... << args);
			return out.str();
		}

		// One-line observed payload: no whitespace and no control characters so
		// the evidence parser can treat it as a single token.
		std::string sanitizeObserved(const std::string& value)
		{
			if (value.empty()) return "-";
			std::string out;
			out.reserve(value.size());
			for (const char c : value)
			{
				const unsigned char u = static_cast<unsigned char>(c);
				if (u <= 0x20u || u == 0x7Fu) out.push_back('_');
				else out.push_back(c);
			}
			if (out.size() > 360) out = out.substr(0, 360) + "...";
			return out;
		}

		struct SubcheckResult
		{
			bool ok{ false };
			std::string observed;
		};

		struct FailureTally
		{
			std::vector<std::pair<std::string, int>> items;

			void add(const std::string& tag)
			{
				for (auto& item : items)
				{
					if (item.first == tag)
					{
						++item.second;
						return;
					}
				}
				items.emplace_back(tag, 1);
			}

			bool empty() const { return items.empty(); }

			std::string token() const
			{
				std::string out;
				for (std::size_t i = 0; i < items.size() && i < 8; ++i)
				{
					if (i != 0) out += ",";
					out += items[i].first;
					if (items[i].second > 1) out += "x" + std::to_string(items[i].second);
				}
				return out;
			}
		};

		bool expect(bool condition, FailureTally& tally, const std::string& tag)
		{
			if (!condition) tally.add(tag);
			return condition;
		}

		std::string withFailure(const FailureTally& tally, const std::string& observations)
		{
			if (tally.empty()) return observations;
			return "failed:" + tally.token() + ";" + observations;
		}

		bool containsToken(const std::string& value, const char* token)
		{
			return value.find(token) != std::string::npos;
		}

		struct RuntimeSubcheckLog
		{
			std::string id{ "T17" };
			int total{ 0 };
			int passed{ 0 };
			int failed{ 0 };

			void add(const std::string& name, bool ok, const std::string& observed)
			{
				++total;
				if (ok) ++passed;
				else ++failed;
				std::cout << "FrameRuntimeSubcheck id=" << id << " sub=" << name
					<< " passed=" << (ok ? "yes" : "no")
					<< " observed=" << sanitizeObserved(observed) << std::endl;
			}
		};

		// ---- hidden window / GLFW session ------------------------------------

		// Owns one hidden OpenGL 4.6 core window. Created per iteration and
		// destroyed only after the execution's shutdown() returned (the window
		// owner member is declared before the execution and destroyed after).
		// The harness never touches the context; the execution does.
		struct HiddenWindow
		{
			GLFWwindow* handle{ nullptr };

			HiddenWindow() = default;
			HiddenWindow(const HiddenWindow&) = delete;
			HiddenWindow& operator=(const HiddenWindow&) = delete;
			~HiddenWindow() { destroy(); }

			bool create()
			{
				destroy();
				glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
				glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 4);
				glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 6);
				glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
				handle = glfwCreateWindow(kWindowWidth, kWindowHeight, "runtime-t17", nullptr, nullptr);
				return handle != nullptr;
			}

			void destroy()
			{
				if (handle != nullptr)
				{
					glfwDestroyWindow(handle);
					handle = nullptr;
				}
			}
		};

		struct GlfwSession
		{
			bool ready{ false };

			GlfwSession() { ready = glfwInit() == GLFW_TRUE; }
			GlfwSession(const GlfwSession&) = delete;
			GlfwSession& operator=(const GlfwSession&) = delete;
			~GlfwSession()
			{
				if (ready)
				{
					ready = false;
					glfwTerminate();
				}
			}
		};

		// ---- small helpers ---------------------------------------------------

		std::int64_t elapsedMs(Clock::time_point since)
		{
			return static_cast<std::int64_t>(
				std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - since).count());
		}

		std::uint64_t currentThreadHash()
		{
			return static_cast<std::uint64_t>(std::hash<std::thread::id>{}(std::this_thread::get_id()));
		}

		ExecutionConfig baseConfig(ExecutionMode mode, GLFWwindow* window)
		{
			ExecutionConfig config;
			config.mode = mode;
			config.window = window;
			config.width = kWindowWidth;
			config.height = kWindowHeight;
			config.controlCapacity = kControlCapacity;
			config.handshakeTimeoutMs = kHandshakeTimeoutMs;
			return config;
		}

		// Compact single-token device evidence:
		//   serial=<handshake>/<releaseBegin>/<lastGlCall>/<unbind>/<releaseEnd>
		//   gl=<init>/<release>/<afterUnbind>
		//   ctx=<init><release><exit><afterJoin>  own=<init><release><afterJoin>
		//   gate=<allowedAtUnbind>/<allowedAfterJoin>/<rejectedDuringRun>
		//   dev=<deviceIsRtThread>/<deviceThreadHash==gtThreadHash>
		std::string lifecycleToken(const ExecutionDeviceFacts& f)
		{
			return text(
				"serial=", f.handshakeReadySerial, "/", f.releaseBeginSerial, "/", f.lastGlCallSerial, "/",
				f.unbindSerial, "/", f.releaseEndSerial,
				",gl=", f.glCallsInInit, "/", f.glCallsInRelease, "/", f.glCallsAfterUnbind,
				",ctx=", f.contextBoundAtInit ? 1 : 0, f.contextBoundAtRelease ? 1 : 0,
				f.contextUnboundAtExit ? 1 : 0, f.contextBoundAfterJoin ? 1 : 0,
				",own=", f.ownerBoundAtInit ? 1 : 0, f.ownerBoundAtRelease ? 1 : 0, f.ownerBoundAfterJoin ? 1 : 0,
				",gate=", f.gateAllowedAtUnbind, "/", f.gateAllowedAfterJoin, "/", f.gateRejectedDuringRun,
				",dev=", f.deviceIsRtThread ? 1 : 0, "/", f.gtThreadHash == f.deviceThreadHash ? 1 : 0);
		}

		struct StartOutcome
		{
			bool startOk{ false };
			bool waitOk{ false };
			std::string startError;
			std::string waitError;
			std::int64_t startMs{ 0 };
			std::int64_t waitMs{ 0 };
		};

		StartOutcome startAndWait(RuntimeFrameExecution& execution)
		{
			StartOutcome out;
			const auto startBegin = Clock::now();
			out.startOk = execution.start(out.startError);
			out.startMs = elapsedMs(startBegin);
			const auto waitBegin = Clock::now();
			out.waitOk = execution.waitReady(out.waitError);
			out.waitMs = elapsedMs(waitBegin);
			return out;
		}

		struct ShutdownOutcome
		{
			bool ok{ false };
			std::string error;
			std::int64_t ms{ 0 };
		};

		ShutdownOutcome stopAndShutdown(RuntimeFrameExecution& execution)
		{
			ShutdownOutcome out;
			const auto begin = Clock::now();
			out.ok = execution.shutdown(out.error);
			out.ms = elapsedMs(begin);
			return out;
		}

		struct PublishOutcome
		{
			bool acquired{ false };
			bool published{ false };
			Ticket ticket{};
			QueueCode acquireCode{ QueueCode::Ok };
			QueueCode publishCode{ QueueCode::Ok };
		};

		// tryAcquire + makePacket + publish. When |keepBlocks| is set the
		// packet's shared FrameBlocks reference is retained before publish so
		// the caller can prove the exchange releases every reference.
		PublishOutcome publishFrame(
			FrameExchange& exchange,
			std::uint64_t stateVersion,
			bool full,
			std::shared_ptr<const FrameBlocks>* keepBlocks = nullptr,
			const std::string& capturePath = {})
		{
			PublishOutcome out;
			ExchangeResult<Lease> lease = exchange.tryAcquire();
			out.acquireCode = lease.code;
			if (!lease.ok) return out;
			out.acquired = true;
			FramePacket packet = RuntimeFrameExecution::makePacket(lease.value, stateVersion, full, capturePath);
			if (keepBlocks != nullptr) *keepBlocks = packet.blocks;
			ExchangeResult<Ticket> published = exchange.publish(std::move(lease.value), std::move(packet));
			out.publishCode = published.code;
			if (!published.ok) return out;
			out.published = true;
			out.ticket = published.value;
			return out;
		}

		// All receipts the exchange still holds: the collected log first, then
		// whatever pollReceipt can drain (both are in publication order).
		std::vector<FrameReceipt> collectAllReceipts(FrameExchange& exchange)
		{
			std::vector<FrameReceipt> receipts = exchange.takeCollected();
			for (;;)
			{
				const std::optional<FrameReceipt> next = exchange.pollReceipt();
				if (!next.has_value()) break;
				receipts.push_back(*next);
			}
			return receipts;
		}

		// Terminal ends accepted by the lifecycle scenarios: no zero-size resize
		// and no capture path are ever used here, so only these three can occur.
		bool isAllowedTerminalEnd(FrameEnd end)
		{
			return end == FrameEnd::Swapped || end == FrameEnd::Cancelled || end == FrameEnd::Failed;
		}

		// ---- shared fact assertions ------------------------------------------

		// Device-thread identity: which thread performed init/release, and which
		// thread held the GL owner at those points.
		void expectDeviceIdentity(
			const ExecutionDeviceFacts& f, ExecutionMode mode, std::uint64_t gtHash, FailureTally& tally,
			const std::string& prefix = {})
		{
			auto tag = [&prefix](const char* name) { return prefix + name; };
			expect(f.gtThreadHash == gtHash, tally, tag("gt-hash"));
			if (mode == ExecutionMode::Threaded)
			{
				expect(f.deviceIsRtThread, tally, tag("device-not-rt"));
				expect(f.deviceThreadHash != f.gtThreadHash, tally, tag("device-hash-eq-gt"));
				expect(f.initOwnerThreadHash == f.deviceThreadHash, tally, tag("init-owner-hash"));
				expect(f.releaseOwnerThreadHash == f.deviceThreadHash, tally, tag("release-owner-hash"));
			}
			else
			{
				expect(!f.deviceIsRtThread, tally, tag("single-device-rt"));
				expect(f.deviceThreadHash == f.gtThreadHash, tally, tag("single-device-hash"));
				expect(f.initOwnerThreadHash == f.gtThreadHash, tally, tag("single-init-owner-hash"));
				expect(f.releaseOwnerThreadHash == f.gtThreadHash, tally, tag("single-release-owner-hash"));
			}
		}

		// Full device-ordering contract for a normal start -> run -> shutdown:
		//   handshakeReady < releaseBegin < lastGlCall < unbind <= releaseEnd,
		// the context/owner were bound while running and unbound at exit/join,
		// the gate only grew, and no GL call happened after the unbind.
		void expectLifecycleOrder(
			const ExecutionDeviceFacts& f, ExecutionMode mode, std::uint64_t gtHash, FailureTally& tally,
			const std::string& prefix = {})
		{
			auto tag = [&prefix](const char* name) { return prefix + name; };
			expectDeviceIdentity(f, mode, gtHash, tally, prefix);
			expect(f.contextBoundAtInit, tally, tag("ctx-init"));
			expect(f.ownerBoundAtInit, tally, tag("owner-init"));
			expect(f.contextBoundAtRelease, tally, tag("ctx-release"));
			expect(f.ownerBoundAtRelease, tally, tag("owner-release"));
			expect(f.contextUnboundAtExit, tally, tag("ctx-exit"));
			// Header contract (RuntimeFrameExecution.h): contextBoundAfterJoin is
			// "GT: glfwGetCurrentContext() == nullptr", i.e. true means the GT has
			// no current context once the execution was joined.
			expect(f.contextBoundAfterJoin, tally, tag("ctx-detached-after-join"));
			expect(!f.ownerBoundAfterJoin, tally, tag("owner-after-join"));
			expect(f.handshakeReadySerial > 0, tally, tag("handshake-serial"));
			expect(f.releaseBeginSerial > f.handshakeReadySerial, tally, tag("release-after-handshake"));
			expect(f.lastGlCallSerial > f.releaseBeginSerial, tally, tag("last-gl-after-release-begin"));
			expect(f.unbindSerial > f.lastGlCallSerial, tally, tag("unbind-after-last-gl"));
			expect(f.releaseEndSerial >= f.unbindSerial, tally, tag("release-end-after-unbind"));
			expect(f.gateAllowedAtUnbind >= f.gateAllowedAtReleaseBegin, tally, tag("gate-allowed-monotonic"));
			expect(f.gateAllowedAfterJoin == f.gateAllowedAtUnbind, tally, tag("gate-after-join"));
			expect(f.gateRejectedDuringRun == 0, tally, tag("gate-rejected"));
			expect(f.glCallsAfterUnbind == 0, tally, tag("gl-after-unbind"));
			expect(f.glCallsInRelease > 0, tally, tag("gl-release"));
		}

		// ======================================================================
		// 1. unbound
		// ======================================================================
		// window == nullptr: start refuses with "window-not-bound" in both modes,
		// nothing is started, waitReady fails, shutdown succeeds immediately and
		// the GL gate counters plus the owner binding are untouched (no RT thread
		// is created, so there is no thread to leak).
		SubcheckResult runUnbound()
		{
			FailureTally tally;
			const std::uint64_t gtHash = currentThreadHash();
			(void)gtHash;
			int iterations = 0;
			int single = 0;
			int threaded = 0;
			int startFalse = 0;
			int failedCount = 0;
			int waitFalse = 0;
			int shutdownTrue = 0;
			int gateUnchanged = 0;
			std::string errorSeen = "-";
			for (int i = 0; i < kIterations; ++i)
			{
				const ExecutionMode mode = (i % 2 == 0) ? ExecutionMode::Single : ExecutionMode::Threaded;
				if (mode == ExecutionMode::Single) ++single;
				else ++threaded;
				const bool boundBefore = GL_RHI::glOwnerThreadBound();
				const std::uint64_t allowedBefore = GL_RHI::glOwnerGateAllowedCalls();
				const std::uint64_t rejectedBefore = GL_RHI::glOwnerGateRejectedCalls();
				const std::uint64_t bindBefore = GL_RHI::glOwnerGateBindCount();

				ExecutionConfig config;
				config.mode = mode;
				config.window = nullptr;
				config.width = kWindowWidth;
				config.height = kWindowHeight;
				RuntimeFrameExecution execution(config);

				std::string startError;
				const bool startOk = execution.start(startError);
				if (!startOk) ++startFalse;
				if (startError != "window-not-bound") errorSeen = startError;
				expect(!startOk, tally, "start-true");
				expect(startError == "window-not-bound", tally, "start-error");
				expect(!execution.started(), tally, "started-true");
				if (execution.failed()) ++failedCount;
				expect(execution.failed(), tally, "failed-false");
				expect(!execution.ready(), tally, "ready-true");

				std::string waitError;
				const bool waitOk = execution.waitReady(waitError);
				if (!waitOk) ++waitFalse;
				expect(!waitOk, tally, "wait-true");
				expect(!execution.ready(), tally, "ready-after-wait");

				std::string shutdownError;
				const auto begin = Clock::now();
				const bool shutdownOk = execution.shutdown(shutdownError);
				const std::int64_t shutdownMs = elapsedMs(begin);
				if (shutdownOk) ++shutdownTrue;
				expect(shutdownOk, tally, "shutdown-false");
				expect(shutdownMs < kShutdownLimitMs, tally, "shutdown-slow");

				const bool unchanged = GL_RHI::glOwnerThreadBound() == boundBefore
					&& GL_RHI::glOwnerGateAllowedCalls() == allowedBefore
					&& GL_RHI::glOwnerGateRejectedCalls() == rejectedBefore
					&& GL_RHI::glOwnerGateBindCount() == bindBefore;
				if (unchanged) ++gateUnchanged;
				expect(unchanged, tally, "gate-changed");
				++iterations;
			}
			expect(startFalse == kIterations, tally, "start-false-count");
			expect(failedCount == kIterations, tally, "failed-count");
			expect(waitFalse == kIterations, tally, "wait-false-count");
			expect(shutdownTrue == kIterations, tally, "shutdown-true-count");
			expect(gateUnchanged == kIterations, tally, "gate-unchanged-count");
			expect(single == kIterations / 2 && threaded == kIterations / 2, tally, "mode-coverage");
			const std::string observed = text(
				"iters=", iterations, ",single=", single, ",threaded=", threaded,
				",startFalse=", startFalse, ",failed=", failedCount, ",waitFalse=", waitFalse,
				",shutdownTrue=", shutdownTrue, ",gateUnchanged=", gateUnchanged,
				",error=", errorSeen);
			return { tally.empty(), withFailure(tally, observed) };
		}

		// ======================================================================
		// 2. device-start-failure
		// ======================================================================
		SubcheckResult runDeviceStartFailure(ExecutionMode mode)
		{
			FailureTally tally;
			const std::uint64_t gtHash = currentThreadHash();
			if (mode == ExecutionMode::Single)
			{
				// Single: start() fails inline with "device-start-failed" and no
				// release runs at all; only the listed fields are asserted.
				int iterations = 0;
				int startFalse = 0;
				int shutdownTrue = 0;
				int failedFlag = 0;
				std::string errorSeen = "-";
				std::string sample = "-";
				std::int64_t maxShutdownMs = 0;
				for (int i = 0; i < kIterations; ++i)
				{
					HiddenWindow window;
					if (!expect(window.create(), tally, "window-create")) continue;
					ExecutionConfig config = baseConfig(mode, window.handle);
					config.failDeviceStart = true;
					RuntimeFrameExecution execution(config);
					std::string startError;
					const bool startOk = execution.start(startError);
					if (!startOk) ++startFalse;
					if (startError.find("device-start-failed") == std::string::npos) errorSeen = startError;
					expect(!startOk, tally, "start-true");
					expect(containsToken(startError, "device-start-failed"), tally, "start-error-token");
					if (execution.failed()) ++failedFlag;

					const ShutdownOutcome shutdown = stopAndShutdown(execution);
					if (shutdown.ok) ++shutdownTrue;
					maxShutdownMs = std::max(maxShutdownMs, shutdown.ms);
					expect(shutdown.ok, tally, "shutdown-false");
					expect(shutdown.ms < kShutdownLimitMs, tally, "shutdown-slow");
					execution.finishObservations();
					const ExecutionDeviceFacts f = execution.facts();
					if (i == 0)
					{
						sample = text(
							"serial=", f.handshakeReadySerial, "/", f.releaseBeginSerial, "/", f.lastGlCallSerial, "/",
							f.unbindSerial, "/", f.releaseEndSerial,
							",gl=", f.glCallsInInit, "/", f.glCallsInRelease, "/", f.glCallsAfterUnbind,
							",ctx=", f.contextBoundAtInit ? 1 : 0, f.contextBoundAtRelease ? 1 : 0,
							f.contextUnboundAtExit ? 1 : 0, f.contextBoundAfterJoin ? 1 : 0,
							",own=", f.ownerBoundAtInit ? 1 : 0, f.ownerBoundAtRelease ? 1 : 0, f.ownerBoundAfterJoin ? 1 : 0,
							",dev=", f.deviceIsRtThread ? 1 : 0, "/", f.deviceThreadHash == f.gtThreadHash ? 1 : 0);
					}
					expect(f.handshakeReadySerial == 0, tally, "handshake-nonzero");
					expect(f.releaseBeginSerial == 0, tally, "release-begin-nonzero");
					expect(!f.contextBoundAtInit, tally, "ctx-init");
					expect(!f.contextBoundAtRelease, tally, "ctx-release");
					expect(!f.ownerBoundAtInit, tally, "owner-init");
					expect(!f.ownerBoundAtRelease, tally, "owner-release");
					expect(!f.contextUnboundAtExit, tally, "ctx-exit");
					expect(f.deviceThreadHash == f.gtThreadHash, tally, "device-hash");
					expect(f.gtThreadHash == gtHash, tally, "gt-hash");
					expect(!f.deviceIsRtThread, tally, "device-rt");
					expect(f.glCallsInInit == 0, tally, "gl-init");
					++iterations;
				}
				expect(startFalse == kIterations, tally, "start-false-count");
				expect(shutdownTrue == kIterations, tally, "shutdown-true-count");
				expect(failedFlag == kIterations, tally, "failed-flag-count");
				const std::string observed = text(
					"iters=", iterations, ",startFalse=", startFalse, ",shutdownTrue=", shutdownTrue,
					",maxShutdownMs=", maxShutdownMs, ",failedFlag=", failedFlag,
					",error=", errorSeen, ",", sample);
				return { tally.empty(), withFailure(tally, observed) };
			}

			// Threaded.
			int iterations = 0;
			int startTrue = 0;
			int waitFalse = 0;
			int shutdownTrue = 0;
			int exitFailedTrue = 0;
			int exchangeFailedTrue = 0;
			int detailExact = 0;
			std::int64_t maxShutdownMs = 0;
			std::string waitErrorSeen = "-";
			std::string sample = "-";
			for (int i = 0; i < kIterations; ++i)
			{
				HiddenWindow window;
				if (!expect(window.create(), tally, "window-create")) continue;
				ExecutionConfig config = baseConfig(mode, window.handle);
				config.failDeviceStart = true;
				RuntimeFrameExecution execution(config);
				const StartOutcome started = startAndWait(execution);
				if (started.startOk) ++startTrue;
				if (!started.waitOk) ++waitFalse;
				if (i == 0) waitErrorSeen = started.waitError;
				expect(started.startOk, tally, "start-false");
				expect(!started.waitOk, tally, "wait-true");
				expect(containsToken(started.waitError, "device-start-failed"), tally, "wait-error-token");
				if (execution.failed()) ++exitFailedTrue;
				expect(execution.failed(), tally, "execution-not-failed");
				if (execution.exchange().failed()) ++exchangeFailedTrue;
				expect(execution.exchange().failed(), tally, "exchange-not-failed");
				const std::string detail = execution.exchange().failureDetail();
				if (detail == "device-start-failed") ++detailExact;
				expect(detail == "device-start-failed", tally, "failure-detail");

				const ShutdownOutcome shutdown = stopAndShutdown(execution);
				if (shutdown.ok) ++shutdownTrue;
				maxShutdownMs = std::max(maxShutdownMs, shutdown.ms);
				expect(shutdown.ok, tally, "shutdown-false");
				expect(shutdown.ms < kShutdownLimitMs, tally, "shutdown-slow");
				execution.finishObservations();
				const ExecutionDeviceFacts f = execution.facts();
				if (i == 0)
				{
					sample = text(
						"serial=", f.handshakeReadySerial, "/", f.releaseBeginSerial, "/", f.lastGlCallSerial, "/",
						f.unbindSerial, "/", f.releaseEndSerial,
						",gl=", f.glCallsInInit, "/", f.glCallsInRelease, "/", f.glCallsAfterUnbind,
						",ctx=", f.contextBoundAtInit ? 1 : 0, f.contextBoundAtRelease ? 1 : 0,
						f.contextUnboundAtExit ? 1 : 0, f.contextBoundAfterJoin ? 1 : 0,
						",own=", f.ownerBoundAtInit ? 1 : 0, f.ownerBoundAtRelease ? 1 : 0, f.ownerBoundAfterJoin ? 1 : 0,
						",dev=", f.deviceIsRtThread ? 1 : 0, "/", f.deviceThreadHash == f.gtThreadHash ? 1 : 0);
				}
				expect(f.gtThreadHash == gtHash, tally, "gt-hash");
				expect(f.handshakeReadySerial == 0, tally, "handshake-nonzero");
				expect(f.glCallsInInit == 0, tally, "gl-init");
				expect(!f.ownerBoundAtRelease, tally, "owner-release");
				expect(!f.contextBoundAtRelease, tally, "ctx-release");
				expect(!f.contextBoundAtInit, tally, "ctx-init");
				expect(!f.ownerBoundAtInit, tally, "owner-init");
				expect(f.deviceIsRtThread, tally, "device-rt");
				expect(f.deviceThreadHash != f.gtThreadHash, tally, "device-hash-eq-gt");
				expect(f.glCallsAfterUnbind == 0, tally, "gl-after-unbind");
				++iterations;
			}
			expect(startTrue == kIterations, tally, "start-true-count");
			expect(waitFalse == kIterations, tally, "wait-false-count");
			expect(shutdownTrue == kIterations, tally, "shutdown-true-count");
			expect(exitFailedTrue == kIterations, tally, "execution-failed-count");
			expect(exchangeFailedTrue == kIterations, tally, "exchange-failed-count");
			expect(detailExact == kIterations, tally, "detail-exact-count");
			const std::string observed = text(
				"iters=", iterations, ",startTrue=", startTrue, ",waitFalse=", waitFalse,
				",shutdownTrue=", shutdownTrue, ",maxShutdownMs=", maxShutdownMs,
				",detail=", detailExact, ",waitError=", waitErrorSeen, ",", sample);
			return { tally.empty(), withFailure(tally, observed) };
		}

		// ======================================================================
		// 3. content-prepare-failure
		// ======================================================================
		SubcheckResult runContentPrepareFailure(ExecutionMode mode)
		{
			FailureTally tally;
			const std::uint64_t gtHash = currentThreadHash();
			int iterations = 0;
			int startFalse = 0;
			int waitFalse = 0;
			int shutdownTrue = 0;
			int failedFlag = 0;
			int exchangeFailedFlag = 0;
			int detailExact = 0;
			std::int64_t maxShutdownMs = 0;
			std::string waitErrorSeen = "-";
			std::string sample = "-";
			for (int i = 0; i < kIterations; ++i)
			{
				HiddenWindow window;
				if (!expect(window.create(), tally, "window-create")) continue;
				ExecutionConfig config = baseConfig(mode, window.handle);
				config.failPrepareContent = true;
				RuntimeFrameExecution execution(config);
				const StartOutcome started = startAndWait(execution);
				if (!started.startOk) ++startFalse;
				if (!started.waitOk) ++waitFalse;
				if (i == 0) waitErrorSeen = started.waitError;
				expect(!started.waitOk, tally, "wait-true");
				expect(containsToken(started.waitError, "content-prepare-failed"), tally, "wait-error-token");
				if (execution.failed()) ++failedFlag;
				if (execution.exchange().failed()) ++exchangeFailedFlag;
				if (execution.exchange().failureDetail() == "consumer-exception: content-prepare-failed"
					|| containsToken(execution.exchange().failureDetail(), "content-prepare-failed"))
				{
					++detailExact;
				}
				if (mode == ExecutionMode::Threaded)
				{
					expect(started.startOk, tally, "start-false");
					expect(execution.failed(), tally, "execution-not-failed");
					expect(execution.exchange().failed(), tally, "exchange-not-failed");
					expect(containsToken(execution.exchange().failureDetail(), "content-prepare-failed"), tally, "failure-detail");
				}
				else
				{
					expect(!started.startOk, tally, "start-true");
					expect(containsToken(started.startError, "content-prepare-failed"), tally, "start-error-token");
				}

				const ShutdownOutcome shutdown = stopAndShutdown(execution);
				if (shutdown.ok) ++shutdownTrue;
				maxShutdownMs = std::max(maxShutdownMs, shutdown.ms);
				expect(shutdown.ok, tally, "shutdown-false");
				expect(shutdown.ms < kShutdownLimitMs, tally, "shutdown-slow");
				execution.finishObservations();
				const ExecutionDeviceFacts f = execution.facts();
				if (i == 0) sample = lifecycleToken(f);

				expectDeviceIdentity(f, mode, gtHash, tally);
				expect(f.contextBoundAtInit, tally, "ctx-init");
				expect(f.ownerBoundAtInit, tally, "owner-init");
				expect(f.releaseOwnerThreadHash == f.deviceThreadHash, tally, "release-owner-hash");
				expect(f.ownerBoundAtRelease, tally, "owner-release");
				expect(f.contextBoundAtRelease, tally, "ctx-release");
				expect(f.contextUnboundAtExit, tally, "ctx-exit");
				// See expectLifecycleOrder: header contract = "glfwGetCurrentContext() == nullptr".
				expect(f.contextBoundAfterJoin, tally, "ctx-detached-after-join");
				expect(!f.ownerBoundAfterJoin, tally, "owner-after-join");
				expect(f.unbindSerial > f.lastGlCallSerial, tally, "unbind-after-last-gl");
				expect(f.lastGlCallSerial > f.releaseBeginSerial, tally, "last-gl-after-release-begin");
				expect(f.releaseEndSerial >= f.unbindSerial, tally, "release-end-after-unbind");
				expect(f.releaseBeginSerial > 0, tally, "release-begin");
				expect(f.glCallsInRelease >= 1, tally, "gl-release");
				expect(f.glCallsAfterUnbind == 0, tally, "gl-after-unbind");
				expect(f.glCallsInInit >= 1, tally, "gl-init");
				expect(f.gateRejectedDuringRun == 0, tally, "gate-rejected");
				++iterations;
			}
			expect(waitFalse == kIterations, tally, "wait-false-count");
			expect(shutdownTrue == kIterations, tally, "shutdown-true-count");
			if (mode == ExecutionMode::Single)
			{
				// start() already returned false; no release chain assertion is
				// made beyond the listed facts (observed: failedFlag).
				expect(startFalse == kIterations, tally, "start-false-count");
			}
			const std::string observed = text(
				"iters=", iterations, ",startFalse=", startFalse, ",waitFalse=", waitFalse,
				",shutdownTrue=", shutdownTrue, ",maxShutdownMs=", maxShutdownMs,
				",failedFlag=", failedFlag, ",exchangeFailedFlag=", exchangeFailedFlag,
				",detailMatch=", detailExact, ",waitError=", waitErrorSeen, ",", sample);
			return { tally.empty(), withFailure(tally, observed) };
		}

		// ======================================================================
		// 4. empty-queue-close
		// ======================================================================
		SubcheckResult runEmptyQueueClose(ExecutionMode mode)
		{
			FailureTally tally;
			const std::uint64_t gtHash = currentThreadHash();
			int iterations = 0;
			int shutdownTrue = 0;
			int shutdownAgainTrue = 0;
			int finishedCount = 0;
			std::int64_t maxShutdownMs = 0;
			std::string sample = "-";
			for (int i = 0; i < kIterations; ++i)
			{
				HiddenWindow window;
				if (!expect(window.create(), tally, "window-create")) continue;
				ExecutionConfig config = baseConfig(mode, window.handle);
				RuntimeFrameExecution execution(config);
				const StartOutcome started = startAndWait(execution);
				expect(started.startOk, tally, "start-false");
				expect(started.waitOk, tally, "wait-false");
				expect(execution.started(), tally, "not-started");
				expect(execution.ready(), tally, "not-ready");
				expect(!execution.failed(), tally, "failed-true");

				const ShutdownOutcome shutdown = stopAndShutdown(execution);
				if (shutdown.ok) ++shutdownTrue;
				maxShutdownMs = std::max(maxShutdownMs, shutdown.ms);
				expect(shutdown.ok, tally, "shutdown-false");
				expect(shutdown.ms < kShutdownLimitMs, tally, "shutdown-slow");

				execution.finishObservations();
				const ExecutionDeviceFacts f = execution.facts();
				if (i == 0) sample = lifecycleToken(f);
				if (execution.finished()) ++finishedCount;
				expect(execution.finished(), tally, "not-finished");
				expectLifecycleOrder(f, mode, gtHash, tally);

				FrameExchange& exchange = execution.exchange();
				expect(exchange.closing(), tally, "not-closing");
				expect(exchange.stopReason() == StopReason::Shutdown, tally, "stop-reason");
				expect(!exchange.pollReceipt().has_value(), tally, "pending-receipt");
				const ExchangeStats stats = exchange.stats();
				expect(stats.published == 0, tally, "published");
				expect(stats.receipts == 0, tally, "receipts");
				expect(stats.outstanding == 0, tally, "outstanding");

				std::string againError;
				const bool again = execution.shutdown(againError);
				if (again) ++shutdownAgainTrue;
				expect(again, tally, "shutdown-again-false");
				++iterations;
			}
			expect(shutdownTrue == kIterations, tally, "shutdown-true-count");
			expect(shutdownAgainTrue == kIterations, tally, "shutdown-again-count");
			const std::string observed = text(
				"iters=", iterations, ",shutdownTrue=", shutdownTrue, ",shutdownAgain=", shutdownAgainTrue,
				",finished=", finishedCount, ",maxShutdownMs=", maxShutdownMs, ",noReceipts=1,", sample);
			return { tally.empty(), withFailure(tally, observed) };
		}

		// ======================================================================
		// 5. full-queue-close
		// ======================================================================
		SubcheckResult runFullQueueClose(ExecutionMode mode)
		{
			FailureTally tally;
			const std::uint64_t gtHash = currentThreadHash();
			int iterations = 0;
			int controlFullRounds = 0;
			int queueFullRounds = 0;
			int shutdownTrue = 0;
			std::int64_t maxShutdownMs = 0;
			int totalPublished = 0;
			int totalReceipts = 0;
			int totalSwapped = 0;
			int totalCancelled = 0;
			int totalFailed = 0;
			std::string sample = "-";
			for (int i = 0; i < kIterations; ++i)
			{
				HiddenWindow window;
				if (!expect(window.create(), tally, "window-create")) continue;
				ExecutionConfig config = baseConfig(mode, window.handle);
				RuntimeFrameExecution execution(config);
				const StartOutcome started = startAndWait(execution);
				expect(started.startOk, tally, "start-false");
				expect(started.waitOk, tally, "wait-false");
				expect(execution.started(), tally, "not-started");
				expect(execution.ready(), tally, "not-ready");
				expect(!execution.failed(), tally, "failed-true");
				FrameExchange& exchange = execution.exchange();

				// Adjacent resizes coalesce. Confirm the replacement first, then
				// fill the remaining slots with reliable notices. The last notice
				// is a barrier: the next resize must return ControlFull.
				int acceptedControls = 0;
				bool controlFull = false;
				std::string controlError = "-";
				expect(execution.requestResize(kResizeWidth + 1, kResizeHeight, 2), tally, "first-resize");
				if (execution.requestResize(kResizeWidth, kResizeHeight, 3)) ++acceptedControls;
				expect(exchange.stats().controlCoalesced == 1 && exchange.stats().controlPosted == 1,
					tally, "resize-not-merged");
				for (int k = 1; k < kControlCapacity; ++k)
				{
					if (exchange.postControl({ GL_FRAME::ControlMessage::Kind::Notice,
						static_cast<std::uint64_t>(k), "reliable" }).ok) ++acceptedControls;
				}
				expect(exchange.stats().controlPeak == kControlCapacity, tally, "control-high-water");
				if (execution.requestResize(kResizeWidth, kResizeHeight, static_cast<std::uint64_t>(2 + kControlCapacity)))
				{
					++acceptedControls;
				}
				else
				{
					controlError = execution.lastError();
				}
				if (controlError == "control-post-failed:ControlFull") controlFull = true;
				expect(acceptedControls == kControlCapacity, tally, "control-capacity");
				expect(controlFull, tally, "control-full");
				expect(execution.lastError() == "control-post-failed:ControlFull", tally, "control-error");
				expect(exchange.stats().controlPosted == static_cast<std::uint64_t>(kControlCapacity), tally, "control-posted");

				// Publish two frames (both slots); the third acquire must be Busy.
				std::vector<Ticket> accepted;
				for (int n = 0; n < 2; ++n)
				{
					const PublishOutcome published = publishFrame(exchange, static_cast<std::uint64_t>(n + 1), true);
					expect(published.acquired, tally, "acquire-frame");
					expect(published.published, tally, "publish-frame");
					if (published.published) accepted.push_back(published.ticket);
				}
				const ExchangeResult<Lease> third = exchange.tryAcquire();
				const bool queueFull = third.ok == false && third.code == QueueCode::Busy;
				if (queueFull) ++queueFullRounds;
				expect(!third.ok, tally, "queue-not-full");
				expect(third.code == QueueCode::Busy, tally, "queue-full-code");

				const ShutdownOutcome shutdown = stopAndShutdown(execution);
				if (shutdown.ok) ++shutdownTrue;
				maxShutdownMs = std::max(maxShutdownMs, shutdown.ms);
				expect(shutdown.ok, tally, "shutdown-false");
				expect(shutdown.ms < kShutdownLimitMs, tally, "shutdown-slow");

				// Every accepted ticket must have a terminal receipt; drain/poll
				// the known receipts after shutdown.
				if (!accepted.empty())
				{
					const QueueResult drained = exchange.drainThrough(accepted.back(), deadlineAfterMs(kDrainLimitMs));
					expect(drained.ok, tally, "drain-false");
				}
				const std::vector<FrameReceipt> receipts = collectAllReceipts(exchange);
				const ExchangeStats stats = exchange.stats();
				expect(receipts.size() == accepted.size(), tally, "receipt-count");
				expect(stats.published == accepted.size(), tally, "published-count");
				expect(stats.receipts == stats.published, tally, "receipts-published");
				expect(stats.outstanding == 0, tally, "outstanding");
				for (std::size_t k = 0; k < receipts.size(); ++k)
				{
					if (k < accepted.size()) expect(receipts[k].ticket == accepted[k], tally, "receipt-order");
					expect(isAllowedTerminalEnd(receipts[k].end), tally, "receipt-end");
					if (receipts[k].end == FrameEnd::Swapped) ++totalSwapped;
					else if (receipts[k].end == FrameEnd::Cancelled) ++totalCancelled;
					else if (receipts[k].end == FrameEnd::Failed) ++totalFailed;
				}
				totalPublished += static_cast<int>(stats.published);
				totalReceipts += static_cast<int>(stats.receipts);

				execution.finishObservations();
				const ExecutionDeviceFacts f = execution.facts();
				if (i == 0) sample = lifecycleToken(f);
				expectLifecycleOrder(f, mode, gtHash, tally);
				expect(!execution.failed(), tally, "execution-failed");
				if (controlFull) ++controlFullRounds;
				++iterations;
			}
			expect(queueFullRounds == kIterations, tally, "queue-full-rounds");
			expect(shutdownTrue == kIterations, tally, "shutdown-true-count");
			const std::string observed = text(
				"iters=", iterations, ",controlFull=", controlFullRounds, ",queueFull=", queueFullRounds,
				",published=", totalPublished, ",receipts=", totalReceipts,
				",swapped=", totalSwapped, ",cancelled=", totalCancelled, ",failed=", totalFailed,
				",shutdownTrue=", shutdownTrue, ",maxShutdownMs=", maxShutdownMs, ",", sample);
			return { tally.empty(), withFailure(tally, observed) };
		}

		// ======================================================================
		// 6. execution-failure
		// ======================================================================
		// failExecutionAtFrameId = 2: frame 1 swaps; frame 2 throws
		// ("injected-execution-failure") -> Failed receipt + fatal exchange; a
		// third frame is only accepted in Threaded (race: the consumer may not
		// have failed yet) and is then cancelled; in Single the exchange is
		// already closing so tryAcquire returns Closing.
		SubcheckResult runExecutionFailure(ExecutionMode mode)
		{
			FailureTally tally;
			const std::uint64_t gtHash = currentThreadHash();
			int iterations = 0;
			int frame1Swapped = 0;
			int frame2Failed = 0;
			int frame3Accepted = 0;
			int shutdownTrue = 0;
			int executionFailedTrue = 0;
			int exchangeFailedTrue = 0;
			int detailOk = 0;
			int lastFailureOk = 0;
			int framesExecutedTwo = 0;
			std::uint64_t totalCancelled = 0;
			std::int64_t maxShutdownMs = 0;
			std::string sample = "-";
			for (int i = 0; i < kIterations; ++i)
			{
				HiddenWindow window;
				if (!expect(window.create(), tally, "window-create")) continue;
				ExecutionConfig config = baseConfig(mode, window.handle);
				config.failExecutionAtFrameId = 2;
				RuntimeFrameExecution execution(config);
				const StartOutcome started = startAndWait(execution);
				expect(started.startOk, tally, "start-false");
				expect(started.waitOk, tally, "wait-false");
				expect(execution.ready(), tally, "not-ready");
				FrameExchange& exchange = execution.exchange();

				// Receipts are collected as they become available (frame 1 before
				// frame 2 is published) so every ticket is checked against the
				// phase it belongs to, independent of batching.
				std::vector<FrameReceipt> allReceipts;

				// Frame 1: executes and swaps.
				const PublishOutcome first = publishFrame(exchange, 1, true);
				expect(first.acquired, tally, "acquire1");
				expect(first.published, tally, "publish1");
				if (first.published)
				{
					const QueueResult drained = exchange.drainThrough(first.ticket, deadlineAfterMs(kDrainLimitMs));
					expect(drained.ok, tally, "drain1-false");
					for (const FrameReceipt& receipt : collectAllReceipts(exchange)) allReceipts.push_back(receipt);
					expect(allReceipts.size() == 1, tally, "receipt1-count");
					if (!allReceipts.empty())
					{
						const FrameReceipt& receipt = allReceipts[0];
						if (receipt.end == FrameEnd::Swapped) ++frame1Swapped;
						expect(receipt.end == FrameEnd::Swapped, tally, "frame1-end");
						expect(receipt.statusOk, tally, "frame1-status");
						expect(receipt.ticket == first.ticket, tally, "frame1-ticket");
					}
				}

				// Frame 2: the consumer throws for this frame id.
				const PublishOutcome second = publishFrame(exchange, 2, true);
				expect(second.acquired, tally, "acquire2");
				expect(second.published, tally, "publish2");
				Ticket lastTicket = second.ticket;
				bool accepted3 = false;
				Ticket thirdTicket{};
				if (second.published)
				{
					// A third frame races with the consumer failure: in Threaded it
					// may be accepted before frame 2 finishes (and is then
					// cancelled); in Single the exchange is already closing. Busy
					// can also occur transiently while both slots are occupied, so
					// retry until the ticket is accepted or the exchange reports
					// Closing.
					QueueCode thirdCode = QueueCode::Ok;
					for (int attempt = 0; attempt < 4000; ++attempt)
					{
						ExchangeResult<Lease> lease = exchange.tryAcquire();
						if (!lease.ok)
						{
							thirdCode = lease.code;
							if (thirdCode == QueueCode::Busy)
							{
								std::this_thread::sleep_for(std::chrono::milliseconds(1));
								continue;
							}
							break;
						}
						FramePacket packet = RuntimeFrameExecution::makePacket(lease.value, 3, true);
						ExchangeResult<Ticket> published = exchange.publish(std::move(lease.value), std::move(packet));
						if (published.ok)
						{
							accepted3 = true;
							thirdTicket = published.value;
						}
						else
						{
							thirdCode = published.code;
						}
						break;
					}
					if (accepted3)
					{
						lastTicket = thirdTicket;
					}
					else
					{
						// Single reports Closing; Threaded may also report a late
						// Busy if both slots stayed occupied until the stop.
						expect(thirdCode == QueueCode::Closing || thirdCode == QueueCode::Busy, tally, "third-code");
					}
				}
				const std::size_t publishedCount = 2 + (accepted3 ? 1 : 0);
				if (accepted3) ++frame3Accepted;
				if (second.published)
				{
					const QueueResult drained = exchange.drainThrough(lastTicket, deadlineAfterMs(kDrainLimitMs));
					expect(drained.ok, tally, "drain-last-false");
				}
				for (const FrameReceipt& receipt : collectAllReceipts(exchange)) allReceipts.push_back(receipt);
				const ExchangeStats stats = exchange.stats();
				const std::vector<FrameReceipt>& receipts = allReceipts;
				expect(receipts.size() == publishedCount, tally, "receipt-count");
				expect(stats.published == publishedCount, tally, "published-count");
				expect(stats.receipts == stats.published, tally, "receipts-published");
				expect(stats.outstanding == 0, tally, "outstanding");
				expect(stats.failed == 1, tally, "failed-count");
				expect(stats.cancelled == static_cast<std::uint64_t>(accepted3 ? 1 : 0), tally, "cancelled-count");
				expect(stats.swapped == 1, tally, "swapped-count");
				totalCancelled += stats.cancelled;
				for (std::size_t k = 0; k < receipts.size(); ++k)
				{
					expect(receipts[k].ticket.frameId == static_cast<Id>(k + 1), tally, "receipt-order");
				}
				if (receipts.size() >= 2)
				{
					const FrameReceipt& failed = receipts[1];
					expect(failed.ticket == second.ticket, tally, "frame2-ticket");
					if (failed.end == FrameEnd::Failed && containsToken(failed.status, "injected-execution-failure")
						&& !failed.statusOk)
					{
						++frame2Failed;
					}
					expect(failed.end == FrameEnd::Failed, tally, "frame2-end");
					expect(containsToken(failed.status, "injected-execution-failure"), tally, "frame2-status");
					expect(!failed.statusOk, tally, "frame2-status-ok");
				}
				else
				{
					expect(false, tally, "frame2-receipt-missing");
				}
				if (accepted3)
				{
					expect(receipts.size() >= 3, tally, "frame3-receipt-missing");
					if (receipts.size() >= 3)
					{
						expect(receipts[2].end == FrameEnd::Cancelled, tally, "frame3-end");
						expect(receipts[2].ticket == thirdTicket, tally, "frame3-ticket");
					}
				}
				expect(exchange.closing(), tally, "not-closing");
				expect(exchange.failed(), tally, "exchange-not-failed");
				if (exchange.failed()) ++exchangeFailedTrue;
				expect(exchange.stopReason() == StopReason::ConsumerFailure, tally, "stop-reason");
				expect(containsToken(exchange.failureDetail(), "injected-execution-failure"), tally, "failure-detail");
				if (containsToken(exchange.failureDetail(), "injected-execution-failure")) ++detailOk;

				const ShutdownOutcome shutdown = stopAndShutdown(execution);
				if (shutdown.ok) ++shutdownTrue;
				maxShutdownMs = std::max(maxShutdownMs, shutdown.ms);
				expect(shutdown.ok, tally, "shutdown-false");
				expect(shutdown.ms < kShutdownLimitMs, tally, "shutdown-slow");
				execution.finishObservations();
				const ExecutionDeviceFacts f = execution.facts();
				if (i == 0) sample = lifecycleToken(f);
				expect(f.framesExecuted == 2, tally, "frames-executed");
				if (f.framesExecuted == 2) ++framesExecutedTwo;
				expect(containsToken(f.lastFailure, "injected-execution-failure"), tally, "last-failure");
				if (containsToken(f.lastFailure, "injected-execution-failure")) ++lastFailureOk;
				if (execution.failed()) ++executionFailedTrue;
				expect(execution.failed(), tally, "execution-not-failed");
				expectLifecycleOrder(f, mode, gtHash, tally);
				++iterations;
			}
			expect(frame1Swapped == kIterations, tally, "frame1-swapped-count");
			expect(frame2Failed == kIterations, tally, "frame2-failed-count");
			expect(shutdownTrue == kIterations, tally, "shutdown-true-count");
			if (mode == ExecutionMode::Single)
			{
				expect(frame3Accepted == 0, tally, "single-frame3-accepted");
				expect(totalCancelled == 0, tally, "single-cancelled");
			}
			else
			{
				expect(totalCancelled >= 1, tally, "threaded-cancelled-zero");
				expect(frame3Accepted >= 1, tally, "threaded-frame3-never-accepted");
			}
			const std::string observed = text(
				"iters=", iterations, ",frame1Swapped=", frame1Swapped, ",frame2Failed=", frame2Failed,
				",frame3Accepted=", frame3Accepted, ",cancelled=", totalCancelled,
				",failed=", iterations, ",framesExecuted2=", framesExecutedTwo,
				",exchangeFailed=", exchangeFailedTrue, ",detail=", detailOk, ",lastFailure=", lastFailureOk,
				",shutdownTrue=", shutdownTrue, ",maxShutdownMs=", maxShutdownMs, ",", sample);
			return { tally.empty(), withFailure(tally, observed) };
		}

		// ======================================================================
		// 7. shutdown-handshake
		// ======================================================================
		SubcheckResult runShutdownHandshake(ExecutionMode mode)
		{
			FailureTally tally;
			const std::uint64_t gtHash = currentThreadHash();
			int rounds = 0;
			int aShutdownTrue = 0;
			int bShutdownTrue = 0;
			int cFirstDoubleShutdown = 0;
			int cSecondSwapped = 0;
			int dShutdownTrue = 0;
			int dReceiptsOk = 0;
			int dBlocksReleased = 0;
			int dAcquireAfterClose = 0;
			int eShutdownTrue = 0;
			int eAcquireAfterClose = 0;
			int ePublishFailed = 0;
			std::int64_t maxShutdownMs = 0;
			std::string sample = "-";
			for (int i = 0; i < kIterations; ++i)
			{
				// ---- (a) stop right after start: wake-up earlier than waitReady --
				{
					HiddenWindow window;
					if (!expect(window.create(), tally, "a-window")) continue;
					ExecutionConfig config = baseConfig(mode, window.handle);
					RuntimeFrameExecution execution(config);
					std::string startError;
					const bool startOk = execution.start(startError);
					expect(startOk, tally, "a-start-false");
					execution.exchange().requestStop();
					const ShutdownOutcome shutdown = stopAndShutdown(execution);
					maxShutdownMs = std::max(maxShutdownMs, shutdown.ms);
					if (shutdown.ok) ++aShutdownTrue;
					expect(shutdown.ok, tally, "a-shutdown-false");
					expect(shutdown.ms < kShutdownLimitMs, tally, "a-shutdown-slow");
					execution.finishObservations();
					const ExecutionDeviceFacts f = execution.facts();
					expectLifecycleOrder(f, mode, gtHash, tally, "a-");
				}

				// ---- (b) shutdown before start: immediate true, twice ------------
				{
					ExecutionConfig config;
					config.mode = mode;
					config.window = nullptr;
					config.width = kWindowWidth;
					config.height = kWindowHeight;
					config.controlCapacity = kControlCapacity;
					config.handshakeTimeoutMs = kHandshakeTimeoutMs;
					const bool boundBefore = GL_RHI::glOwnerThreadBound();
					const std::uint64_t allowedBefore = GL_RHI::glOwnerGateAllowedCalls();
					const std::uint64_t rejectedBefore = GL_RHI::glOwnerGateRejectedCalls();
					const std::uint64_t bindBefore = GL_RHI::glOwnerGateBindCount();
					RuntimeFrameExecution execution(config);
					std::string firstError;
					const auto begin = Clock::now();
					const bool first = execution.shutdown(firstError);
					const std::int64_t firstMs = elapsedMs(begin);
					std::string secondError;
					const bool second = execution.shutdown(secondError);
					if (first && second) ++bShutdownTrue;
					expect(first, tally, "b-shutdown1-false");
					expect(second, tally, "b-shutdown2-false");
					expect(firstMs < 1000, tally, "b-shutdown-slow");
					expect(!execution.started(), tally, "b-started");
					const bool unchanged = GL_RHI::glOwnerThreadBound() == boundBefore
						&& GL_RHI::glOwnerGateAllowedCalls() == allowedBefore
						&& GL_RHI::glOwnerGateRejectedCalls() == rejectedBefore
						&& GL_RHI::glOwnerGateBindCount() == bindBefore;
					expect(unchanged, tally, "b-gate-changed");
				}

				// ---- (c) same window: two shutdowns, then a new execution --------
				{
					HiddenWindow window;
					if (!expect(window.create(), tally, "c-window")) continue;
					ExecutionConfig config = baseConfig(mode, window.handle);
					bool firstDouble = false;
					{
						RuntimeFrameExecution first(config);
						const StartOutcome started = startAndWait(first);
						expect(started.startOk, tally, "c-first-start");
						expect(started.waitOk, tally, "c-first-ready");
						const ShutdownOutcome shut1 = stopAndShutdown(first);
						maxShutdownMs = std::max(maxShutdownMs, shut1.ms);
						expect(shut1.ok, tally, "c-first-shutdown1");
						const ShutdownOutcome shut2 = stopAndShutdown(first);
						expect(shut2.ok, tally, "c-first-shutdown2");
						firstDouble = shut1.ok && shut2.ok;
					}
					if (firstDouble) ++cFirstDoubleShutdown;

					RuntimeFrameExecution second(config);
					const StartOutcome started2 = startAndWait(second);
					expect(started2.startOk, tally, "c-second-start");
					expect(started2.waitOk, tally, "c-second-ready");
					if (started2.startOk && started2.waitOk)
					{
						FrameExchange& exchange = second.exchange();
						const PublishOutcome frame = publishFrame(exchange, 1, true);
						expect(frame.acquired, tally, "c-second-acquire");
						expect(frame.published, tally, "c-second-publish");
						if (frame.published)
						{
							const QueueResult drained = exchange.drainThrough(frame.ticket, deadlineAfterMs(kDrainLimitMs));
							expect(drained.ok, tally, "c-second-drain");
							const std::vector<FrameReceipt> batch = collectAllReceipts(exchange);
							expect(batch.size() == 1, tally, "c-second-receipts");
							if (batch.size() == 1)
							{
								expect(batch[0].end == FrameEnd::Swapped, tally, "c-second-swap");
								expect(batch[0].statusOk, tally, "c-second-status");
								expect(batch[0].ticket.frameId == 1, tally, "c-second-fresh-ticket");
								if (batch[0].end == FrameEnd::Swapped) ++cSecondSwapped;
							}
						}
					}
					const ShutdownOutcome shut2 = stopAndShutdown(second);
					maxShutdownMs = std::max(maxShutdownMs, shut2.ms);
					expect(shut2.ok, tally, "c-second-shutdown");
					second.finishObservations();
					expectLifecycleOrder(second.facts(), mode, gtHash, tally, "c-");
				}

				// ---- (d) retained blocks released before the join completes -----
				{
					HiddenWindow window;
					if (!expect(window.create(), tally, "d-window")) continue;
					ExecutionConfig config = baseConfig(mode, window.handle);
					RuntimeFrameExecution execution(config);
					const StartOutcome started = startAndWait(execution);
					expect(started.startOk, tally, "d-start");
					expect(started.waitOk, tally, "d-ready");
					FrameExchange& exchange = execution.exchange();
					std::vector<Ticket> accepted;
					std::shared_ptr<const FrameBlocks> kept;
					for (int n = 0; n < 2; ++n)
					{
						const PublishOutcome frame = publishFrame(
							exchange, static_cast<std::uint64_t>(n + 1), true, n == 0 ? &kept : nullptr);
						if (!expect(frame.acquired, tally, "d-acquire")) break;
						if (!expect(frame.published, tally, "d-publish")) break;
						accepted.push_back(frame.ticket);
					}
					expect(accepted.size() == 2, tally, "d-published");
					expect(kept != nullptr, tally, "d-kept");
					exchange.requestStop();
					const ShutdownOutcome shutdown = stopAndShutdown(execution);
					if (shutdown.ok) ++dShutdownTrue;
					maxShutdownMs = std::max(maxShutdownMs, shutdown.ms);
					expect(shutdown.ok, tally, "d-shutdown-false");
					expect(shutdown.ms < kShutdownLimitMs, tally, "d-shutdown-slow");
					if (!accepted.empty())
					{
						const QueueResult drained = exchange.drainThrough(accepted.back(), deadlineAfterMs(kDrainLimitMs));
						expect(drained.ok, tally, "d-drain-false");
					}
					const std::vector<FrameReceipt> receipts = collectAllReceipts(exchange);
					const ExchangeStats stats = exchange.stats();
					expect(receipts.size() == accepted.size(), tally, "d-receipt-count");
					expect(stats.published == accepted.size(), tally, "d-published-count");
					expect(stats.receipts == stats.published, tally, "d-receipts-published");
					expect(stats.outstanding == 0, tally, "d-outstanding");
					for (const FrameReceipt& receipt : receipts) expect(isAllowedTerminalEnd(receipt.end), tally, "d-receipt-end");
					if (receipts.size() == accepted.size() && stats.outstanding == 0) ++dReceiptsOk;
					if (kept != nullptr)
					{
						expect(kept.use_count() == 1, tally, "d-blocks-retained");
						if (kept.use_count() == 1) ++dBlocksReleased;
					}
					// Closed exchange: a new acquire is refused without crashing.
					const ExchangeResult<Lease> after = exchange.tryAcquire();
					expect(!after.ok && after.code == QueueCode::Closing, tally, "d-acquire-after-close");
					if (!after.ok && after.code == QueueCode::Closing) ++dAcquireAfterClose;
					execution.finishObservations();
					const ExecutionDeviceFacts f = execution.facts();
					if (sample == "-") sample = lifecycleToken(f);
					expectLifecycleOrder(f, mode, gtHash, tally, "d-");
					expect(!execution.failed(), tally, "d-failed");
				}

				// ---- (e) closed exchange rejects acquire/publish without crashing -
				{
					HiddenWindow window;
					if (!expect(window.create(), tally, "e-window")) continue;
					ExecutionConfig config = baseConfig(mode, window.handle);
					RuntimeFrameExecution execution(config);
					const StartOutcome started = startAndWait(execution);
					expect(started.startOk, tally, "e-start");
					expect(started.waitOk, tally, "e-ready");
					FrameExchange& exchange = execution.exchange();
					ExchangeResult<Lease> lease = exchange.tryAcquire();
					expect(lease.ok, tally, "e-acquire");
					const ShutdownOutcome shutdown = stopAndShutdown(execution);
					if (shutdown.ok) ++eShutdownTrue;
					maxShutdownMs = std::max(maxShutdownMs, shutdown.ms);
					expect(shutdown.ok, tally, "e-shutdown-false");
					expect(shutdown.ms < kShutdownLimitMs, tally, "e-shutdown-slow");
					const ExchangeResult<Lease> afterTry = exchange.tryAcquire();
					expect(!afterTry.ok && afterTry.code == QueueCode::Closing, tally, "e-acquire-after-close");
					const ExchangeResult<Lease> afterWait = exchange.acquire(deadlineAfterMs(20));
					expect(!afterWait.ok && afterWait.code == QueueCode::Closing, tally, "e-acquire-deadline-after-close");
					if (!afterTry.ok && afterTry.code == QueueCode::Closing && !afterWait.ok && afterWait.code == QueueCode::Closing)
					{
						++eAcquireAfterClose;
					}
					if (lease.ok)
					{
						FramePacket packet = RuntimeFrameExecution::makePacket(lease.value, 1, true);
						const ExchangeResult<Ticket> published = exchange.publish(std::move(lease.value), std::move(packet));
						expect(!published.ok, tally, "e-publish-after-close");
						const bool knownCode = published.code == QueueCode::Closing || published.code == QueueCode::StaleLease
							|| published.code == QueueCode::StaleEpoch || published.code == QueueCode::Invalid;
						expect(knownCode, tally, "e-publish-code");
						if (!published.ok) ++ePublishFailed;
					}
					// No receipt can exist: nothing was ever accepted.
					expect(!exchange.pollReceipt().has_value(), tally, "e-pending-receipt");
					execution.finishObservations();
					expectLifecycleOrder(execution.facts(), mode, gtHash, tally, "e-");
				}
				++rounds;
			}
			expect(aShutdownTrue == kIterations, tally, "a-shutdown-count");
			expect(bShutdownTrue == kIterations, tally, "b-shutdown-count");
			expect(cFirstDoubleShutdown == kIterations, tally, "c-first-double-count");
			expect(cSecondSwapped == kIterations, tally, "c-second-swapped-count");
			expect(dShutdownTrue == kIterations, tally, "d-shutdown-count");
			expect(dReceiptsOk == kIterations, tally, "d-receipts-count");
			expect(dBlocksReleased == kIterations, tally, "d-blocks-count");
			expect(dAcquireAfterClose == kIterations, tally, "d-acquire-close-count");
			expect(eShutdownTrue == kIterations, tally, "e-shutdown-count");
			expect(eAcquireAfterClose == kIterations, tally, "e-acquire-close-count");
			expect(ePublishFailed == kIterations, tally, "e-publish-count");
			const std::string observed = text(
				"rounds=", rounds, ",aShutdown=", aShutdownTrue, ",bShutdown=", bShutdownTrue,
				",cDoubleShutdown=", cFirstDoubleShutdown, ",cRestartSwapped=", cSecondSwapped,
				",dShutdown=", dShutdownTrue, ",dReceipts=", dReceiptsOk, ",dBlocksReleased=", dBlocksReleased,
				",dAcquireClosed=", dAcquireAfterClose, ",eShutdown=", eShutdownTrue,
				",eAcquireClosed=", eAcquireAfterClose, ",ePublishFailed=", ePublishFailed,
				",maxShutdownMs=", maxShutdownMs, ",", sample);
			return { tally.empty(), withFailure(tally, observed) };
		}

		ExecutionMode parseExecutionMode(const std::string& execution)
		{
			std::string lowered;
			lowered.reserve(execution.size());
			for (const char c : execution)
			{
				if (c >= 'A' && c <= 'Z') lowered.push_back(static_cast<char>(c - 'A' + 'a'));
				else lowered.push_back(c);
			}
			return lowered == "threaded" ? ExecutionMode::Threaded : ExecutionMode::Single;
		}

		template <typename Fn>
		SubcheckResult guarded(Fn&& body)
		{
			try
			{
				return body();
			}
			catch (const std::exception& error)
			{
				return { false, std::string("exception:") + error.what() };
			}
			catch (...)
			{
				return { false, "exception:unknown" };
			}
		}
	}

	bool runFrameRuntimeLifecycleVerification(const std::string& runId, const std::string& execution)
	{
		(void)runId;
		const ExecutionMode mode = parseExecutionMode(execution);
		const char* modeName = mode == ExecutionMode::Threaded ? "threaded" : "single";

		RuntimeSubcheckLog log;

		// 1. unbound: pure CPU refusal, no window / GLFW / GL involved.
		{
			const SubcheckResult result = guarded([] { return runUnbound(); });
			log.add("unbound", result.ok, result.observed);
		}

		// 2-7. Window-based lifecycle scenarios: one hidden 4.6 core window per
		// iteration, destroyed after shutdown() returned; GLFW init/terminate
		// wraps the whole group.
		{
			GlfwSession glfw;
			const auto runWithWindow = [&](const char* name, auto&& body) {
				if (!glfw.ready)
				{
					log.add(name, false, "failed:glfw-init;iterations=0");
					return;
				}
				const SubcheckResult result = guarded(body);
				log.add(name, result.ok, result.observed);
			};
			runWithWindow("device-start-failure", [&] { return runDeviceStartFailure(mode); });
			runWithWindow("content-prepare-failure", [&] { return runContentPrepareFailure(mode); });
			runWithWindow("empty-queue-close", [&] { return runEmptyQueueClose(mode); });
			runWithWindow("full-queue-close", [&] { return runFullQueueClose(mode); });
			runWithWindow("execution-failure", [&] { return runExecutionFailure(mode); });
			runWithWindow("shutdown-handshake", [&] { return runShutdownHandshake(mode); });
		}

		// Stats exactly describe the subcheck lines printed above.
		std::cout << "FrameRuntimeStats case=T17 subchecks=" << log.total << " passed=" << log.passed
			<< " failed=" << log.failed << " iterations=" << kIterations
			<< " execution=" << modeName << std::endl;
		const bool passed = log.total == 7 && log.passed == 7 && log.failed == 0;
		std::cout << "FrameCheck id=T17 case=runtime/lifecycle execution=" << modeName
			<< " passed=" << (passed ? "yes" : "no") << std::endl;
		return passed;
	}
}
