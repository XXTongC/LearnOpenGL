// Multithreaded render phase 4 - M8 runtime surface / resize verification (T21).
// Implements application/RuntimeRuntimeSurfaceVerification.h.
//
// Drives the real hidden-window OpenGL device through RuntimeFrameExecution
// (production GT/RT handshake, FBO target lifecycle, resize controls, state
// deltas, synchronous swap and capture) across many independent executions.
// No queue fakes, no mock surface: every sub-assertion below observes
// receipts, surface()/facts() and the bytes of real PPM captures written by
// the RT consumer.
//
// stdout contract (tools/runtime_evidence.psm1): only the four
// FrameRuntimeSubcheck lines (fixed names and order), one FrameRuntimeStats
// and one FrameCheck are printed; diagnostics never reach stdout/stderr.
// Observed tokens are single whitespace-free tokens; on failure the recorded
// failure labels appear as additional "failed-<label>" observed tokens.
//
// Sub-assertions (fixed names, fixed order):
//   1  resize-rounds      100 isolated executions; every round: initial
//                         640x360 full frame, 1280x720, 0x0 (SkippedSurface,
//                         no swap), 1024x768, 800x600, 640x360 and every
//                         10th round 1920x1080; the 1024x768 frame of rounds
//                         1/20/40/60/80/100 and the 1920x1080 frame of rounds
//                         10/100 capture PPMs whose pixels are verified.
//                         Surface targets, zero-size accounting, suspended
//                         receipts, swaps and applied state come from facts().
//   2  allocation-failure  the 1st non-zero resize allocation fails: the old
//                         640x360 target stays intact, the surface is
//                         suspended, frames are SkippedSurface while state is
//                         still applied; retry allocates 1280x720, captures
//                         and swaps again.
//   3  lost-surface        0x0 suspension takes effect at the next frame (an
//                         idle control is not drained without a frame); that
//                         frame applies state but returns SkippedSurface;
//                         recovery to 960x540, a state gap (Failed receipt,
//                         needs-resync), a new scene epoch and a full state
//                         120 snapshot that is rendered and captured.
//   4  capture-chain       two successful captures (800x600), one blocked
//                         capture (parent path is a regular file) that still
//                         swaps and reports create-dir-failed, a successful
//                         recovery capture and a final frame without capture.
//
// |execution| selects RuntimeFrameExecution's mode: "single" (GT consumer
// itself) or "threaded" (GT control + RT consumer); an unknown token fails
// every sub-assertion. |runId| is framed by the driver's FrameRun line.

#include "RuntimeRuntimeSurfaceVerification.h"

#include "RuntimeFrameExecution.h"
#include "../renderer/rhi/gl/GlOwnerGate.h"
#include "../third_party/glad/glad.h"
#include "../third_party/GLFW/glfw3.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace
{
	using GL_RUNTIME::ExecutionConfig;
	using GL_RUNTIME::ExecutionDeviceFacts;
	using GL_RUNTIME::ExecutionMode;
	using GL_RUNTIME::ExecutionSurfaceState;
	using GL_RUNTIME::RuntimeFrameExecution;

	// One RT handshake plus target allocation is allowed several seconds on a
	// cold GL driver; frames themselves are single-digit milliseconds.
	constexpr int kHandshakeTimeoutMs = 10000;
	constexpr std::int64_t kFrameTimeoutMs = 10000;
	constexpr int kNoResize = -1;
	constexpr int kResizeRounds = 100;
	constexpr int kSubcheckCount = 4;

	// Observed/failure tokens must stay single whitespace-free tokens.
	std::string sanitizeToken(const std::string& text)
	{
		std::string token;
		token.reserve(text.size());
		for (const char raw : text)
		{
			const unsigned char c = static_cast<unsigned char>(raw);
			if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')
				|| c == '-' || c == '_' || c == '.' || c == '/' || c == ':')
			{
				token.push_back(raw);
			}
			else if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
			{
				token.push_back('-');
			}
			else
			{
				token.push_back('?');
			}
		}
		return token.empty() ? std::string("empty") : token;
	}

	// Sub-assertion line under construction. Observed tokens are appended in
	// observation order; failure labels are appended after them on failure.
	struct Subcheck
	{
		std::string name;
		std::vector<std::string> observed;
		std::vector<std::string> failures;

		void add(const std::string& token)
		{
			observed.push_back(token);
		}

		void fail(const std::string& label)
		{
			failures.push_back(label);
		}

		bool passed() const
		{
			return failures.empty();
		}

		std::string observedField() const
		{
			std::string field;
			const auto append = [&field](const std::string& token)
			{
				if (token.empty())
				{
					return;
				}
				if (!field.empty())
				{
					field += ",";
				}
				field += token;
			};
			for (const std::string& token : observed)
			{
				append(token);
			}
			for (const std::string& label : failures)
			{
				append("failed-" + sanitizeToken(label));
			}
			return field.empty() ? std::string("none") : field;
		}
	};

	void emitSubcheck(const Subcheck& sc)
	{
		std::cout << "FrameRuntimeSubcheck id=T21 sub=" << sc.name
			<< " passed=" << (sc.passed() ? "yes" : "no")
			<< " observed=" << sc.observedField() << '\n';
	}

	// Aggregate counters carried into FrameRuntimeStats; only advanced by a
	// sub-assertion whose execution facts matched expectations.
	struct RunTotals
	{
		int rounds{ 0 };
		int resizes{ 0 };
		int zero{ 0 };
		int swaps{ 0 };
		int skipped{ 0 };
		int captures{ 0 };
		int targetAllocs{ 0 };
		int allocFailures{ 0 };
	};

	void addTotals(RunTotals& totals, const ExecutionDeviceFacts& f)
	{
		totals.resizes += f.resizesApplied;
		totals.zero += f.zeroSizeRequests;
		totals.swaps += f.swaps;
		totals.skipped += f.suspendedReceipts;
		totals.captures += f.capturesWritten;
		totals.targetAllocs += f.targetAllocations;
		totals.allocFailures += f.targetAllocationFailures;
	}

	// ---- PPM verification -------------------------------------------------

	// P6 header size: "P6\n" + width + " " + height + "\n255\n".
	std::uint64_t ppmHeaderSize(int width, int height)
	{
		const auto digits = [](int value) -> std::uint64_t
		{
			std::uint64_t count = 1;
			for (int rest = value; rest >= 10; rest /= 10)
			{
				++count;
			}
			return count;
		};
		return 3 + digits(width) + 1 + digits(height) + 5;
	}

	std::uint64_t ppmFileSize(int width, int height)
	{
		return ppmHeaderSize(width, height) + static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height) * 3;
	}

	struct PpmImage
	{
		int width{ 0 };
		int height{ 0 };
		std::vector<unsigned char> rgb;
	};

	std::vector<unsigned char> readBinaryFile(const std::string& path)
	{
		std::ifstream in(path, std::ios::binary);
		if (!in)
		{
			return {};
		}
		return std::vector<unsigned char>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
	}

	bool parsePpmToken(const std::vector<unsigned char>& bytes, std::size_t& cursor, std::string& token)
	{
		token.clear();
		while (cursor < bytes.size())
		{
			const unsigned char c = bytes[cursor];
			if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
			{
				++cursor;
				continue;
			}
			if (c == '#')
			{
				while (cursor < bytes.size() && bytes[cursor] != '\n')
				{
					++cursor;
				}
				continue;
			}
			break;
		}
		if (cursor >= bytes.size())
		{
			return false;
		}
		while (cursor < bytes.size())
		{
			const unsigned char c = bytes[cursor];
			if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
			{
				break;
			}
			token.push_back(static_cast<char>(c));
			++cursor;
		}
		return !token.empty();
	}

	bool parseIntToken(const std::string& token, int& value)
	{
		if (token.empty() || token.size() > 9)
		{
			return false;
		}
		int parsed = 0;
		for (const char c : token)
		{
			if (c < '0' || c > '9')
			{
				return false;
			}
			parsed = parsed * 10 + (c - '0');
		}
		value = parsed;
		return true;
	}

	// Reads the captured file as the binary P6 image RuntimeVerificationCapture
	// writes: a header followed by exactly width*height*3 bytes.
	bool readPpm(const std::string& path, PpmImage& image)
	{
		const std::vector<unsigned char> bytes = readBinaryFile(path);
		if (bytes.empty())
		{
			return false;
		}
		std::size_t cursor = 0;
		std::string magic;
		std::string widthToken;
		std::string heightToken;
		std::string maxvalToken;
		if (!parsePpmToken(bytes, cursor, magic) || magic != "P6")
		{
			return false;
		}
		if (!parsePpmToken(bytes, cursor, widthToken) || !parseIntToken(widthToken, image.width))
		{
			return false;
		}
		if (!parsePpmToken(bytes, cursor, heightToken) || !parseIntToken(heightToken, image.height))
		{
			return false;
		}
		if (!parsePpmToken(bytes, cursor, maxvalToken) || maxvalToken != "255")
		{
			return false;
		}
		// Exactly one newline separates the header from the raster.
		if (cursor >= bytes.size() || bytes[cursor] != '\n')
		{
			return false;
		}
		++cursor;
		if (image.width <= 0 || image.height <= 0)
		{
			return false;
		}
		const std::size_t pixelBytes = static_cast<std::size_t>(image.width) * static_cast<std::size_t>(image.height) * 3;
		if (bytes.size() - cursor != pixelBytes)
		{
			return false;
		}
		image.rgb.assign(bytes.begin() + static_cast<std::ptrdiff_t>(cursor), bytes.end());
		return true;
	}

	bool pixelIs(const PpmImage& image, int x, int y, unsigned char red, unsigned char green, unsigned char blue)
	{
		if (x < 0 || y < 0 || x >= image.width || y >= image.height)
		{
			return false;
		}
		const std::size_t index = (static_cast<std::size_t>(y) * static_cast<std::size_t>(image.width) + static_cast<std::size_t>(x)) * 3;
		if (index + 2 >= image.rgb.size())
		{
			return false;
		}
		return image.rgb[index] == red && image.rgb[index + 1] == green && image.rgb[index + 2] == blue;
	}

	// The frame clears its target with the red channel of the applied state
	// and zero green/blue, so a surviving capture must be a solid (red,0,0)
	// image of the expected size. Checks the center and two opposite corners.
	bool verifyPpm(Subcheck& sc, const std::string& tag, const std::string& path, int width, int height, unsigned char red)
	{
		PpmImage image;
		if (!readPpm(path, image))
		{
			sc.fail(tag + "-missing-or-malformed");
			return false;
		}
		if (image.width != width || image.height != height)
		{
			sc.fail(tag + "-size-" + std::to_string(image.width) + "x" + std::to_string(image.height));
			return false;
		}
		if (!pixelIs(image, width / 2, height / 2, red, 0, 0)
			|| !pixelIs(image, 0, 0, red, 0, 0)
			|| !pixelIs(image, width - 1, height - 1, red, 0, 0))
		{
			const std::size_t center = (static_cast<std::size_t>(height / 2) * static_cast<std::size_t>(width) + static_cast<std::size_t>(width / 2)) * 3;
			sc.fail(tag + "-color");
			sc.add(tag + "-seen-" + std::to_string(image.rgb[center]) + "-" + std::to_string(image.rgb[center + 1]) + "-" + std::to_string(image.rgb[center + 2]));
			return false;
		}
		return true;
	}

	// ---- GLFW fixture -----------------------------------------------------

	struct GlfwFixture
	{
		GLFWwindow* window{ nullptr };
		bool glfwReady{ false };

		bool create(std::string& why)
		{
			if (glfwInit() != GLFW_TRUE)
			{
				why = "glfw-init-failed";
				return false;
			}
			glfwReady = true;
			glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
			glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 4);
			glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 6);
			glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
			glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GLFW_TRUE);
			window = glfwCreateWindow(64, 64, "text2-runtime-surface-verification", nullptr, nullptr);
			if (window == nullptr)
			{
				why = "window-create-failed";
				destroy();
				return false;
			}
			glfwMakeContextCurrent(window);
			if (gladLoadGLLoader(reinterpret_cast<GLADloadproc>(glfwGetProcAddress)) == 0)
			{
				why = "glad-load-failed";
				destroy();
				return false;
			}
			if (!GL_RHI::glOwnerThreadBound())
			{
				GL_RHI::bindGlOwnerThread();
			}
			if (!GL_RHI::glOwnerThreadBound() || !GL_RHI::glOnOwnerThread())
			{
				why = "owner-bind-failed";
				destroy();
				return false;
			}
			return true;
		}

		void destroy()
		{
			if (window != nullptr)
			{
				glfwMakeContextCurrent(nullptr);
				glfwDestroyWindow(window);
				window = nullptr;
			}
			if (glfwReady)
			{
				glfwTerminate();
				glfwReady = false;
			}
		}
	};

	// ---- execution session ------------------------------------------------

	struct Session
	{
		std::unique_ptr<RuntimeFrameExecution> exec;

		bool begin(GLFWwindow* window, ExecutionMode runMode, int width, int height, int failAllocationAtResizeRequest, std::string& why)
		{
			if (window == nullptr)
			{
				why = "no-window";
				return false;
			}
			// A previous execution's shutdown detached GT and released the
			// owner binding; re-arm both on the calling thread.
			glfwMakeContextCurrent(window);
			if (glfwGetCurrentContext() != window)
			{
				why = "make-context-failed";
				return false;
			}
			if (!GL_RHI::glOwnerThreadBound())
			{
				GL_RHI::bindGlOwnerThread();
			}
			if (!GL_RHI::glOwnerThreadBound() || !GL_RHI::glOnOwnerThread())
			{
				why = "owner-bind-failed";
				return false;
			}
			ExecutionConfig config;
			config.mode = runMode;
			config.window = window;
			config.width = width;
			config.height = height;
			config.handshakeTimeoutMs = kHandshakeTimeoutMs;
			config.failAllocationAtResizeRequest = failAllocationAtResizeRequest;
			exec = std::make_unique<RuntimeFrameExecution>(config);
			if (!exec->start(why))
			{
				return false;
			}
			if (!exec->waitReady(why))
			{
				return false;
			}
			return true;
		}

		// Shuts the execution down and collects post-join observations. Safe
		// to call again (RuntimeFrameExecution::shutdown is idempotent).
		bool finish()
		{
			if (exec == nullptr)
			{
				return true;
			}
			std::string error;
			const bool ok = exec->shutdown(error);
			exec->finishObservations();
			return ok;
		}
	};

	// ---- frame driving ----------------------------------------------------

	struct FrameCheckSpec
	{
		std::string tag;
		std::uint64_t stateVersion{ 0 };
		bool full{ false };
		std::string capturePath;
		GL_FRAME::FrameEnd expectedEnd{ GL_FRAME::FrameEnd::Swapped };
		const char* statusContains{ nullptr };
		bool resizeAfterAcquire{ false };
	};

	FrameCheckSpec makeSpec(const std::string& tag, std::uint64_t stateVersion, bool full, const std::string& capturePath,
		GL_FRAME::FrameEnd expectedEnd, const char* statusContains)
	{
		FrameCheckSpec spec;
		spec.tag = tag;
		spec.stateVersion = stateVersion;
		spec.full = full;
		spec.capturePath = capturePath;
		spec.expectedEnd = expectedEnd;
		spec.statusContains = statusContains;
		return spec;
	}

	// Acquires the next publication ticket, posts the frame through the real
	// exchange and blocks until its receipt is collected. The receipt's frame
	// end and status substring are asserted; identity is checked against the
	// ticket the exchange accepted.
	bool runCheckedFrame(Subcheck& sc, RuntimeFrameExecution& exec, const FrameCheckSpec& spec, GL_FRAME::FrameReceipt& receipt)
	{
		GL_FRAME::FrameExchange& exchange = exec.exchange();
		GL_FRAME::Lease lease;
		{
			GL_FRAME::ExchangeResult<GL_FRAME::Lease> acquired = exchange.acquire(GL_FRAME::deadlineAfterMs(kFrameTimeoutMs));
			if (!acquired.ok)
			{
				sc.fail(spec.tag + "-acquire-" + sanitizeToken(GL_FRAME::queueCodeName(acquired.code)));
				return false;
			}
			lease = std::move(acquired.value);
		}
		if (spec.resizeAfterAcquire && !exec.requestResize(640, 360, 4))
		{
			sc.fail(spec.tag + "-late-resize");
			return false;
		}
		const std::string capturePath = spec.capturePath;
		GL_FRAME::FramePacket packet = RuntimeFrameExecution::makePacket(lease, spec.stateVersion, spec.full, capturePath);
		GL_FRAME::Ticket accepted;
		{
			GL_FRAME::ExchangeResult<GL_FRAME::Ticket> published = exchange.publish(std::move(lease), std::move(packet));
			if (!published.ok)
			{
				sc.fail(spec.tag + "-publish-" + sanitizeToken(GL_FRAME::queueCodeName(published.code)));
				return false;
			}
			accepted = published.value;
		}
		const GL_FRAME::QueueResult drained = exchange.drainThrough(accepted, GL_FRAME::deadlineAfterMs(kFrameTimeoutMs));
		bool haveReceipt = false;
		std::vector<GL_FRAME::FrameReceipt> collected = exchange.takeCollected();
		for (const GL_FRAME::FrameReceipt& candidate : collected)
		{
			if (candidate.ticket == accepted)
			{
				receipt = candidate;
				haveReceipt = true;
				break;
			}
		}
		if (!haveReceipt)
		{
			const auto deadline = GL_FRAME::deadlineAfterMs(kFrameTimeoutMs);
			while (!haveReceipt)
			{
				std::optional<GL_FRAME::FrameReceipt> next = exchange.pollReceipt();
				if (next.has_value())
				{
					if (next->ticket == accepted)
					{
						receipt = *next;
						haveReceipt = true;
						(void)exchange.takeCollected();
					}
					continue;
				}
				if (std::chrono::steady_clock::now() >= deadline)
				{
					break;
				}
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
		}
		if (!haveReceipt)
		{
			sc.fail(spec.tag + (drained.ok ? "-no-receipt" : ("-drain-" + sanitizeToken(GL_FRAME::queueCodeName(drained.code)))));
			return false;
		}
		const bool swapOk = receipt.end == GL_FRAME::FrameEnd::Swapped;
		const bool wantsSwap = spec.expectedEnd == GL_FRAME::FrameEnd::Swapped;
		if (receipt.end != spec.expectedEnd || swapOk != wantsSwap)
		{
			sc.fail(spec.tag + "-end-" + sanitizeToken(GL_FRAME::frameEndName(receipt.end)));
			return false;
		}
		if (spec.statusContains != nullptr && receipt.status.find(spec.statusContains) == std::string::npos)
		{
			sc.fail(spec.tag + "-status-" + sanitizeToken(receipt.status));
			return false;
		}
		return true;
	}

	bool checkSurface(Subcheck& sc, RuntimeFrameExecution& exec, const std::string& tag,
		bool expectReady, bool expectSuspended, int expectWidth, int expectHeight, std::uint64_t expectEpoch)
	{
		const ExecutionSurfaceState surface = exec.surface();
		if (surface.ready != expectReady || surface.suspended != expectSuspended
			|| surface.width != expectWidth || surface.height != expectHeight || surface.epoch != expectEpoch)
		{
			sc.fail(tag);
			sc.add(tag + "-seen-r" + std::string(surface.ready ? "1" : "0") + "-s" + std::string(surface.suspended ? "1" : "0")
				+ "-" + std::to_string(surface.width) + "x" + std::to_string(surface.height) + "-e" + std::to_string(surface.epoch));
			return false;
		}
		return true;
	}

	// ---- sub-assertion 1: resize rounds -----------------------------------

	bool checkResizeFacts(Subcheck& sc, const std::string& prefix, const ExecutionDeviceFacts& f,
		int expFrames, int expResizes, int expAllocs, int expCaptures, std::uint64_t expState)
	{
		bool ok = true;
		const auto expect = [&](bool condition, const char* tag)
		{
			if (!condition)
			{
				sc.fail(prefix + "-facts-" + tag);
				ok = false;
			}
		};
		expect(f.framesExecuted == expFrames, "frames");
		expect(f.swaps == expResizes, "swaps");
		expect(f.suspendedReceipts == 1, "suspended");
		expect(f.targetAllocations == expAllocs, "allocs");
		expect(f.targetAllocationFailures == 0, "allocfail");
		expect(f.zeroSizeRequests == 1, "zero");
		expect(f.resizesApplied == expResizes, "resizes");
		expect(f.resizeControlsReceived == expResizes, "controls");
		expect(f.capturesWritten == expCaptures, "captures");
		expect(f.captureFailures == 0, "capturefail");
		expect(f.appliedState == expState, "state");
		expect(f.lastSurfaceError.empty(), "surfaceerr");
		expect(f.lastCaptureError.empty(), "captureerr");
		if (!ok)
		{
			sc.add(prefix + "-seen-f" + std::to_string(f.framesExecuted) + "-s" + std::to_string(f.swaps)
				+ "-a" + std::to_string(f.targetAllocations) + "-c" + std::to_string(f.capturesWritten));
		}
		return ok;
	}

	// One isolated execution per round: 640x360 -> 1280x720 -> 0x0 ->
	// 1024x768 -> 800x600 -> 640x360, plus 1920x1080 every 10th round. Frames
	// are full state snapshots on round 1 and deltas afterwards; every resize
	// is a control drained at the next frame's start. Stops at the first
	// failing round and records the completed-round totals.
	void checkResizeRounds(GLFWwindow* window, ExecutionMode runMode, Subcheck& sc, RunTotals& totals)
	{
		int completed = 0;
		for (int round = 1; round <= kResizeRounds; ++round)
		{
			const bool wide = (round % 10) == 0;
			const std::string prefix = "r" + std::to_string(round);
			Session session;
			std::string why;
			if (!session.begin(window, runMode, 640, 360, 0, why))
			{
				sc.fail(prefix + "-start-" + sanitizeToken(why));
				session.finish();
				break;
			}
			RuntimeFrameExecution& exec = *session.exec;
			bool ok = checkSurface(sc, exec, prefix + "-initial-surface", true, false, 640, 360, 0);
			if (ok)
			{
				const ExecutionSurfaceState initial = exec.surface();
				if (initial.appliedSeq != 0 || initial.targetAllocations != 1 || !initial.error.empty())
				{
					sc.fail(prefix + "-initial-state");
					ok = false;
				}
			}

			// Runs one frame after an optional resize control (the sentinel
			// kNoResize posts nothing) and checks the receipt, the surface
			// epoch/size and, when a capture path is given, the PPM bytes
			// before the next control is posted.
			const auto step = [&](const std::string& tag, int resizeW, int resizeH, std::uint64_t edge,
				std::uint64_t state, bool full, const std::string& capture, GL_FRAME::FrameEnd end, const char* status,
				bool expectReady, bool expectSuspended, int expectW, int expectH, std::uint64_t expectEpoch) -> bool
			{
				if (resizeW != kNoResize)
				{
					if (!exec.requestResize(resizeW, resizeH, edge))
					{
						sc.fail(prefix + "-" + tag + "-resize-rejected");
						return false;
					}
				}
				const FrameCheckSpec spec = makeSpec(prefix + "-" + tag, state, full, capture, end, status);
				GL_FRAME::FrameReceipt receipt;
				if (!runCheckedFrame(sc, exec, spec, receipt))
				{
					return false;
				}
				if (!checkSurface(sc, exec, prefix + "-" + tag + "-surface", expectReady, expectSuspended, expectW, expectH, expectEpoch))
				{
					return false;
				}
				if (!capture.empty())
				{
					if (!verifyPpm(sc, prefix + "-" + tag + "-capture", capture, expectW, expectH, static_cast<unsigned char>(state & 0xFFu)))
					{
						return false;
					}
				}
				return true;
			};

			// f1: full frame 1 on the initial 640x360 target.
			if (ok)
			{
				ok = step("f1-initial", kNoResize, 0, 0, 1, true, "", GL_FRAME::FrameEnd::Swapped, nullptr, true, false, 640, 360, 0);
			}
			// f2: 1280x720 target (allocation #2).
			if (ok)
			{
				ok = step("f2-1280", 1280, 720, 1, 2, false, "", GL_FRAME::FrameEnd::Swapped, nullptr, true, false, 1280, 720, 1);
			}
			// f3: 0x0 suspends the target (epoch 2); state 3 applies, no swap.
			if (ok)
			{
				ok = step("f3-zero", 0, 0, 2, 3, false, "", GL_FRAME::FrameEnd::SkippedSurface, "surface-suspended:zero-size", false, true, 0, 0, 2);
			}
			// f4: recover to 1024x768 (allocation #3); selected rounds capture.
			const bool capture1024 = round == 1 || round == 20 || round == 40 || round == 60 || round == 80 || round == 100;
			const std::string cap1024 = capture1024 ? ("out/rt-t21-r" + std::to_string(round) + "-1024x768.ppm") : std::string();
			if (ok)
			{
				ok = step("f4-1024", 1024, 768, 3, 4, false, cap1024, GL_FRAME::FrameEnd::Swapped, nullptr, true, false, 1024, 768, 3);
			}
			// f5: 800x600 (allocation #4).
			if (ok)
			{
				ok = step("f5-800", 800, 600, 4, 5, false, "", GL_FRAME::FrameEnd::Swapped, nullptr, true, false, 800, 600, 4);
			}
			// f6: back to 640x360 (allocation #5).
			if (ok)
			{
				ok = step("f6-640", 640, 360, 5, 6, false, "", GL_FRAME::FrameEnd::Swapped, nullptr, true, false, 640, 360, 5);
			}
			// f7 (every 10th round): 1920x1080 (allocation #6) with capture.
			const std::string cap1920 = wide ? ("out/rt-t21-r" + std::to_string(round) + "-1920x1080.ppm") : std::string();
			if (ok && wide)
			{
				ok = step("f7-1920", 1920, 1080, 6, 7, false, cap1920, GL_FRAME::FrameEnd::Swapped, nullptr, true, false, 1920, 1080, 6);
			}
			const bool stepsOk = ok;
			const bool shutdownOk = session.finish();
			if (!stepsOk)
			{
				break;
			}
			if (!shutdownOk)
			{
				sc.fail(prefix + "-shutdown");
				break;
			}
			const int expSwaps = wide ? 6 : 5;
			const int expAllocs = wide ? 6 : 5;
			const int expCaptures = (capture1024 ? 1 : 0) + (wide ? 1 : 0);
			const ExecutionDeviceFacts f = exec.facts();
			if (!checkResizeFacts(sc, prefix, f, wide ? 7 : 6, expSwaps, expAllocs, expCaptures, static_cast<std::uint64_t>(wide ? 7 : 6)))
			{
				break;
			}
			++completed;
			totals.rounds = completed;
			addTotals(totals, f);
		}
		sc.add("rounds=" + std::to_string(completed) + "/" + std::to_string(kResizeRounds));
		sc.add("resizes=" + std::to_string(totals.resizes));
		sc.add("zero=" + std::to_string(totals.zero));
		sc.add("swaps=" + std::to_string(totals.swaps));
		sc.add("skipped=" + std::to_string(totals.skipped));
		sc.add("captures=" + std::to_string(totals.captures));
		sc.add("targetAllocs=" + std::to_string(totals.targetAllocs));
		sc.add("allocFailures=" + std::to_string(totals.allocFailures));
		sc.add(completed == kResizeRounds && sc.passed() ? "ok=1" : "ok=0");
	}

	// ---- sub-assertion 2: allocation failure ------------------------------

	void checkAllocationFailure(GLFWwindow* window, ExecutionMode runMode, Subcheck& sc, RunTotals& totals)
	{
		Session session;
		std::string why;
		if (!session.begin(window, runMode, 640, 360, 1, why))
		{
			sc.fail("start-" + sanitizeToken(why));
			sc.add("ok=0");
			session.finish();
			return;
		}
		RuntimeFrameExecution& exec = *session.exec;
		bool ok = true;
		GL_FRAME::FrameReceipt receipt;

		// f1: full frame 1 on the initial 640x360 target; nothing failed yet.
		if (ok)
		{
			ok = runCheckedFrame(sc, exec, makeSpec("f1", 1, true, "", GL_FRAME::FrameEnd::Swapped, nullptr), receipt);
		}
		if (ok)
		{
			ok = checkSurface(sc, exec, "f1-surface", true, false, 640, 360, 0);
		}
		// f2: the 1st non-zero resize allocation is injected to fail; state 2
		// still applies and the frame is SkippedSurface without a swap.
		if (ok && !exec.requestResize(1280, 720, 1))
		{
			sc.fail("f2-resize-rejected");
			ok = false;
		}
		if (ok)
		{
			ok = runCheckedFrame(sc, exec, makeSpec("f2-skipped", 2, false, "", GL_FRAME::FrameEnd::SkippedSurface, "surface-unavailable:target-allocation-failed"), receipt);
		}
		if (ok)
		{
			const ExecutionSurfaceState s = exec.surface();
			if (!(!s.ready && s.suspended && s.width == 640 && s.height == 360 && s.epoch == 0 && s.appliedSeq == 1
				&& s.targetAllocations == 1 && s.allocationFailures == 1 && s.error == "target-allocation-failed"))
			{
				sc.fail("f2-surface");
				sc.add("f2-seen-" + std::to_string(s.width) + "x" + std::to_string(s.height) + "-e" + std::to_string(s.epoch)
					+ "-af" + std::to_string(s.allocationFailures) + "-err-" + sanitizeToken(s.error));
				ok = false;
			}
		}
		if (ok)
		{
			const ExecutionDeviceFacts f = exec.facts();
			if (!(f.appliedState == 2 && f.targetAllocations == 1 && f.targetAllocationFailures == 1 && f.resizesApplied == 1
				&& f.resizeControlsReceived == 1 && f.suspendedReceipts == 1 && f.swaps == 1 && f.framesExecuted == 2 && f.zeroSizeRequests == 0))
			{
				sc.fail("f2-facts");
				ok = false;
			}
		}
		// f3: still suspended; state 3 applies, allocation is not retried, no swap.
		if (ok)
		{
			ok = runCheckedFrame(sc, exec, makeSpec("f3-still-suspended", 3, false, "", GL_FRAME::FrameEnd::SkippedSurface, "surface-unavailable:target-allocation-failed"), receipt);
		}
		if (ok)
		{
			const ExecutionDeviceFacts f = exec.facts();
			const ExecutionSurfaceState s = exec.surface();
			if (!(f.appliedState == 3 && f.targetAllocations == 1 && f.targetAllocationFailures == 1 && f.suspendedReceipts == 2
				&& f.swaps == 1 && f.framesExecuted == 3 && s.suspended && !s.ready && s.appliedSeq == 1))
			{
				sc.fail("f3-facts");
				ok = false;
			}
		}
		// f4: the retry (2nd non-zero resize) allocates 1280x720, captures and swaps.
		if (ok && !exec.requestResize(1280, 720, 2))
		{
			sc.fail("f4-resize-rejected");
			ok = false;
		}
		if (ok)
		{
			ok = runCheckedFrame(sc, exec, makeSpec("f4-retry", 4, false, "out/rt-t21-alloc-retry.ppm", GL_FRAME::FrameEnd::Swapped, nullptr), receipt);
		}
		if (ok)
		{
			const ExecutionSurfaceState s = exec.surface();
			if (!(s.ready && !s.suspended && s.width == 1280 && s.height == 720 && s.epoch == 2 && s.appliedSeq == 2
				&& s.targetAllocations == 2 && s.allocationFailures == 1 && s.error.empty()))
			{
				sc.fail("f4-surface");
				ok = false;
			}
		}
		if (ok)
		{
			ok = verifyPpm(sc, "f4-capture", "out/rt-t21-alloc-retry.ppm", 1280, 720, 4);
		}
		const bool shutdownOk = session.finish();
		if (ok && !shutdownOk)
		{
			sc.fail("shutdown");
			ok = false;
		}
		if (ok)
		{
			const ExecutionDeviceFacts f = exec.facts();
			const bool factsOk = f.framesExecuted == 4 && f.swaps == 2 && f.suspendedReceipts == 2 && f.targetAllocations == 2
				&& f.targetAllocationFailures == 1 && f.zeroSizeRequests == 0 && f.resizesApplied == 2 && f.resizeControlsReceived == 2
				&& f.capturesWritten == 1 && f.captureFailures == 0 && f.appliedState == 4 && f.lastSurfaceError.empty()
				&& f.lastCaptureError.empty() && f.captureBytes == ppmFileSize(1280, 720);
			if (!factsOk)
			{
				sc.fail("final-facts");
				sc.add("final-seen-s" + std::to_string(f.swaps) + "-c" + std::to_string(f.capturesWritten) + "-b" + std::to_string(f.captureBytes)
					+ "-st" + std::to_string(f.appliedState) + "-af" + std::to_string(f.targetAllocationFailures));
				ok = false;
			}
			else
			{
				sc.add("injected=1");
				sc.add("allocFailures=" + std::to_string(f.targetAllocationFailures));
				sc.add("skipped=" + std::to_string(f.suspendedReceipts));
				sc.add("retry-ok");
				sc.add("targetAllocs=" + std::to_string(f.targetAllocations));
				sc.add("swaps=" + std::to_string(f.swaps));
				sc.add("captures=" + std::to_string(f.capturesWritten));
				sc.add("applied=" + std::to_string(f.appliedState));
				sc.add("bytes=" + std::to_string(f.captureBytes));
				addTotals(totals, f);
			}
		}
		sc.add(ok ? "ok=1" : "ok=0");
	}

	// ---- sub-assertion 3: lost surface / state gap / new generation --------

	void checkLostSurface(GLFWwindow* window, ExecutionMode runMode, Subcheck& sc, RunTotals& totals)
	{
		Session session;
		std::string why;
		if (!session.begin(window, runMode, 1280, 720, 0, why))
		{
			sc.fail("start-" + sanitizeToken(why));
			sc.add("ok=0");
			session.finish();
			return;
		}
		RuntimeFrameExecution& exec = *session.exec;
		bool ok = true;
		GL_FRAME::FrameReceipt receipt;

		// fA: full state 1 on the initial 1280x720 target, captured.
		if (ok)
		{
			ok = runCheckedFrame(sc, exec, makeSpec("fA", 1, true, "out/rt-t21-lost-a.ppm", GL_FRAME::FrameEnd::Swapped, nullptr), receipt);
		}
		if (ok)
		{
			ok = checkSurface(sc, exec, "fA-surface", true, false, 1280, 720, 0);
		}
		if (ok)
		{
			ok = verifyPpm(sc, "fA-capture", "out/rt-t21-lost-a.ppm", 1280, 720, 1);
		}
		// Resize to 960x540; a delta with no state change is still drawn,
		// captured on the new target and swapped.
		if (ok && !exec.requestResize(960, 540, 1))
		{
			sc.fail("fB-resize-rejected");
			ok = false;
		}
		if (ok)
		{
			ok = runCheckedFrame(sc, exec, makeSpec("fB", 1, false, "out/rt-t21-lost-b.ppm", GL_FRAME::FrameEnd::Swapped, nullptr), receipt);
		}
		if (ok)
		{
			ok = checkSurface(sc, exec, "fB-surface", true, false, 960, 540, 1);
		}
		if (ok)
		{
			ok = verifyPpm(sc, "fB-capture", "out/rt-t21-lost-b.ppm", 960, 540, 1);
		}
		// Post a 0x0 resize while no frame is in flight: the control waits on
		// the channel and the surface stays ready until the next frame starts.
		if (ok && !exec.requestResize(0, 0, 2))
		{
			sc.fail("idle-resize-rejected");
			ok = false;
		}
		if (ok)
		{
			std::this_thread::sleep_for(std::chrono::milliseconds(30));
			const ExecutionSurfaceState s = exec.surface();
			const ExecutionDeviceFacts f = exec.facts();
			if (!(s.ready && !s.suspended && s.width == 960 && s.height == 540 && s.epoch == 1
				&& f.zeroSizeRequests == 0 && f.resizesApplied == 1 && f.targetAllocations == 2))
			{
				sc.fail("idle-control-drained");
				sc.add("idle-seen-r" + std::string(s.ready ? "1" : "0") + "-e" + std::to_string(s.epoch)
					+ "-z" + std::to_string(f.zeroSizeRequests) + "-ra" + std::to_string(f.resizesApplied));
				ok = false;
			}
		}
		// fC: the pending 0x0 control is consumed first; state 2 still applies
		// but the frame is SkippedSurface and nothing swaps.
		if (ok)
		{
			ok = runCheckedFrame(sc, exec, makeSpec("fC", 2, false, "", GL_FRAME::FrameEnd::SkippedSurface, "surface-suspended:zero-size"), receipt);
		}
		if (ok)
		{
			const ExecutionSurfaceState s = exec.surface();
			if (!(!s.ready && s.suspended && s.width == 0 && s.height == 0 && s.epoch == 2 && s.appliedSeq == 2
				&& s.targetAllocations == 2 && s.error.find("zero-size") != std::string::npos))
			{
				sc.fail("fC-surface");
				sc.add("fC-seen-" + std::to_string(s.width) + "x" + std::to_string(s.height) + "-e" + std::to_string(s.epoch)
					+ "-as" + std::to_string(s.appliedSeq) + "-err-" + sanitizeToken(s.error));
				ok = false;
			}
		}
		if (ok)
		{
			const ExecutionDeviceFacts f = exec.facts();
			if (!(f.appliedState == 2 && f.zeroSizeRequests == 1 && f.resizesApplied == 2 && f.resizeControlsReceived == 2
				&& f.suspendedReceipts == 1 && f.targetAllocations == 2 && f.targetAllocationFailures == 0
				&& f.swaps == 2 && f.framesExecuted == 3))
			{
				sc.fail("fC-facts");
				sc.add("fC-facts-seen-st" + std::to_string(f.appliedState) + "-z" + std::to_string(f.zeroSizeRequests)
					+ "-ra" + std::to_string(f.resizesApplied) + "-sr" + std::to_string(f.suspendedReceipts));
				ok = false;
			}
		}
		// Recover to 960x540 (allocation #3): a no-change delta renders on the
		// restored target and is captured.
		if (ok && !exec.requestResize(960, 540, 3))
		{
			sc.fail("fD-resize-rejected");
			ok = false;
		}
		if (ok)
		{
			ok = runCheckedFrame(sc, exec, makeSpec("fD", 2, false, "out/rt-t21-lost-d.ppm", GL_FRAME::FrameEnd::Swapped, nullptr), receipt);
		}
		if (ok)
		{
			const ExecutionSurfaceState s = exec.surface();
			if (!(s.ready && !s.suspended && s.width == 960 && s.height == 540 && s.epoch == 3 && s.appliedSeq == 3
				&& s.targetAllocations == 3 && s.error.empty()))
			{
				sc.fail("fD-surface");
				ok = false;
			}
		}
		if (ok)
		{
			ok = verifyPpm(sc, "fD-capture", "out/rt-t21-lost-d.ppm", 960, 540, 2);
		}
		// fE: a state gap (99 after applied 2, not a full snapshot) is a Failed
		// receipt; applied state and surface stay untouched, exchange usable.
		if (ok)
		{
			ok = runCheckedFrame(sc, exec, makeSpec("fE", 99, false, "", GL_FRAME::FrameEnd::Failed, "needs-resync:state-gap"), receipt);
		}
		if (ok)
		{
			const ExecutionDeviceFacts f = exec.facts();
			const ExecutionSurfaceState s = exec.surface();
			if (!(f.appliedState == 2 && f.resyncRequests == 1 && f.swaps == 3 && f.framesExecuted == 5
				&& f.resizesApplied == 3 && f.targetAllocations == 3 && s.ready && s.width == 960 && s.height == 540 && s.epoch == 3))
			{
				sc.fail("fE-facts");
				ok = false;
			}
		}
		// A new scene generation, then a full state 120 snapshot is adopted
		// regardless of the gap and rendered/captured on the restored surface.
		if (ok)
		{
			const GL_FRAME::QueueResult began = exec.exchange().beginSceneEpoch(2, "resync");
			if (!began.ok)
			{
				sc.fail("new-epoch-" + sanitizeToken(GL_FRAME::queueCodeName(began.code)));
				ok = false;
			}
		}
		if (ok)
		{
			ok = runCheckedFrame(sc, exec, makeSpec("fF", 120, true, "out/rt-t21-lost-f.ppm", GL_FRAME::FrameEnd::Swapped, nullptr), receipt);
		}
		if (ok)
		{
			ok = checkSurface(sc, exec, "fF-surface", true, false, 960, 540, 3);
		}
		if (ok)
		{
			ok = verifyPpm(sc, "fF-capture", "out/rt-t21-lost-f.ppm", 960, 540, 120);
		}
		// Change to a positive size after acquiring the old ticket. The old
		// delta must survive even though its surface is no longer presentable.
		if (ok)
		{
			auto stale = makeSpec("fG", 121, false, "", GL_FRAME::FrameEnd::SkippedSurface, "surface-superseded");
			stale.resizeAfterAcquire = true;
			ok = runCheckedFrame(sc, exec, stale, receipt);
			if (ok && (receipt.ticket.surfaceEpoch != 3 || exec.facts().appliedState != 121))
			{
				sc.fail("lost-resize-delta");
				ok = false;
			}
		}
		if (ok)
		{
			ok = runCheckedFrame(sc, exec, makeSpec("fH", 121, false, "", GL_FRAME::FrameEnd::Swapped, nullptr), receipt);
			if (ok && receipt.ticket.surfaceEpoch != 4)
			{
				sc.fail("wrong-resume-epoch");
				ok = false;
			}
		}
		const bool shutdownOk = session.finish();
		if (ok && !shutdownOk)
		{
			sc.fail("shutdown");
			ok = false;
		}
		if (ok)
		{
			const ExecutionDeviceFacts f = exec.facts();
			const std::uint64_t expectedBytes = ppmFileSize(1280, 720) + 3 * ppmFileSize(960, 540);
			const bool factsOk = f.framesExecuted == 8 && f.swaps == 5 && f.suspendedReceipts == 2 && f.resyncRequests == 1
				&& f.targetAllocations == 4 && f.targetAllocationFailures == 0 && f.zeroSizeRequests == 1
				&& f.resizesApplied == 4 && f.resizeControlsReceived == 4 && f.capturesWritten == 4 && f.captureFailures == 0
				&& f.captureBytes == expectedBytes && f.appliedState == 121 && f.lastCapturePath == "out/rt-t21-lost-f.ppm"
				&& f.lastCaptureError.empty() && f.lastSurfaceError.empty();
			if (!factsOk)
			{
				sc.fail("final-facts");
				sc.add("final-seen-s" + std::to_string(f.swaps) + "-c" + std::to_string(f.capturesWritten) + "-b" + std::to_string(f.captureBytes)
					+ "-st" + std::to_string(f.appliedState) + "-rr" + std::to_string(f.resyncRequests) + "-ta" + std::to_string(f.targetAllocations));
				ok = false;
			}
			else
			{
				sc.add("start=1280x720");
				sc.add("min=0x0-suspended-skipped");
				sc.add("idle-control-deferred");
				sc.add("recovered=960x540");
				sc.add("gap=resync-epoch2");
				sc.add("swaps=" + std::to_string(f.swaps));
				sc.add("captures=" + std::to_string(f.capturesWritten));
				sc.add("targetAllocs=" + std::to_string(f.targetAllocations));
				sc.add("applied=" + std::to_string(f.appliedState));
				sc.add("bytes=" + std::to_string(f.captureBytes));
				addTotals(totals, f);
			}
		}
		sc.add(ok ? "ok=1" : "ok=0");
	}

	// ---- sub-assertion 4: capture chain -----------------------------------

	void checkCaptureChain(GLFWwindow* window, ExecutionMode runMode, Subcheck& sc, RunTotals& totals)
	{
		std::error_code ec;
		std::filesystem::create_directories("out", ec);
		std::filesystem::remove_all("out/rt-block-file", ec);
		{
			std::ofstream blocker("out/rt-block-file", std::ios::binary | std::ios::trunc);
			blocker << "not-a-directory";
		}
		if (!std::filesystem::is_regular_file("out/rt-block-file", ec))
		{
			sc.fail("blocker-setup");
			sc.add("ok=0");
			return;
		}
		Session session;
		std::string why;
		if (!session.begin(window, runMode, 800, 600, 0, why))
		{
			sc.fail("start-" + sanitizeToken(why));
			sc.add("ok=0");
			session.finish();
			return;
		}
		RuntimeFrameExecution& exec = *session.exec;
		bool ok = true;
		GL_FRAME::FrameReceipt receipt;
		const std::string okPath = "out/rt-t21-capture-ok.ppm";
		const std::string blockedPath = "out/rt-block-file/x.ppm";
		const std::string recoveredPath = "out/rt-t21-capture-recover.ppm";
		const std::uint64_t oneCaptureBytes = ppmFileSize(800, 600);

		// f1: full frame 1, no capture.
		if (ok)
		{
			ok = runCheckedFrame(sc, exec, makeSpec("f1", 1, true, "", GL_FRAME::FrameEnd::Swapped, nullptr), receipt);
		}
		if (ok)
		{
			const ExecutionDeviceFacts f = exec.facts();
			if (!(f.framesExecuted == 1 && f.swaps == 1 && f.capturesWritten == 0 && f.captureFailures == 0 && f.captureBytes == 0))
			{
				sc.fail("f1-facts");
				ok = false;
			}
		}
		// f2: a successful capture; the complete PPM is observable as soon as
		// the swap receipt has been collected.
		if (ok)
		{
			ok = runCheckedFrame(sc, exec, makeSpec("f2", 2, false, okPath, GL_FRAME::FrameEnd::Swapped, nullptr), receipt);
		}
		if (ok)
		{
			const bool fileOk = verifyPpm(sc, "f2-capture", okPath, 800, 600, 2);
			const ExecutionDeviceFacts f = exec.facts();
			if (!receipt.captureWritten || !receipt.captureError.empty() || !fileOk || !(f.framesExecuted == 2 && f.swaps == 2 && f.capturesWritten == 1 && f.captureFailures == 0
				&& f.captureBytes == oneCaptureBytes && f.lastCapturePath == okPath && f.lastCaptureError.empty()))
			{
				if (fileOk)
				{
					sc.fail("f2-facts");
					sc.add("f2-seen-c" + std::to_string(f.capturesWritten) + "-cf" + std::to_string(f.captureFailures) + "-b" + std::to_string(f.captureBytes));
				}
				ok = false;
			}
		}
		// f3: blocked capture: the parent path is a regular file, so the
		// capture fails to create its directory; the frame still swaps and the
		// failure is recorded, the target path never appears.
		if (ok)
		{
			ok = runCheckedFrame(sc, exec, makeSpec("f3", 3, false, blockedPath, GL_FRAME::FrameEnd::Swapped, nullptr), receipt);
		}
		if (ok)
		{
			const ExecutionDeviceFacts f = exec.facts();
			const bool absent = !std::filesystem::exists(blockedPath, ec);
			const bool stillFile = std::filesystem::is_regular_file("out/rt-block-file", ec);
			const std::string errText = f.lastCaptureError.empty() ? std::string("none") : f.lastCaptureError;
			if (receipt.captureWritten || receipt.captureError != "create-dir-failed" || !(absent && stillFile && f.framesExecuted == 3 && f.swaps == 3 && f.capturesWritten == 1 && f.captureFailures == 1
				&& f.captureBytes == oneCaptureBytes && f.lastCapturePath == blockedPath && errText == "create-dir-failed"))
			{
				sc.fail("f3-blocked-capture");
				sc.add("f3-seen-c" + std::to_string(f.capturesWritten) + "-cf" + std::to_string(f.captureFailures)
					+ "-err-" + sanitizeToken(errText) + "-s" + std::to_string(f.swaps));
				ok = false;
			}
		}
		// f4: recovery capture succeeds; the failure is cleared and the total
		// byte count is the sum of the two successful captures.
		if (ok)
		{
			ok = runCheckedFrame(sc, exec, makeSpec("f4", 4, false, recoveredPath, GL_FRAME::FrameEnd::Swapped, nullptr), receipt);
		}
		if (ok)
		{
			const bool fileOk = verifyPpm(sc, "f4-capture", recoveredPath, 800, 600, 4);
			const ExecutionDeviceFacts f = exec.facts();
			if (!receipt.captureWritten || !receipt.captureError.empty() || !fileOk || !(f.framesExecuted == 4 && f.swaps == 4 && f.capturesWritten == 2 && f.captureFailures == 1
				&& f.captureBytes == 2 * oneCaptureBytes && f.lastCapturePath == recoveredPath && f.lastCaptureError.empty()))
			{
				if (fileOk)
				{
					sc.fail("f4-facts");
					sc.add("f4-seen-c" + std::to_string(f.capturesWritten) + "-cf" + std::to_string(f.captureFailures) + "-b" + std::to_string(f.captureBytes));
				}
				ok = false;
			}
		}
		// f5: no capture path; state 5 swaps and the capture counters and
		// lastCapturePath stay as they were.
		if (ok)
		{
			ok = runCheckedFrame(sc, exec, makeSpec("f5", 5, false, "", GL_FRAME::FrameEnd::Swapped, nullptr), receipt);
		}
		const bool shutdownOk = session.finish();
		if (ok && !shutdownOk)
		{
			sc.fail("shutdown");
			ok = false;
		}
		if (ok)
		{
			const ExecutionDeviceFacts f = exec.facts();
			const bool factsOk = f.framesExecuted == 5 && f.swaps == 5 && f.capturesWritten == 2 && f.captureFailures == 1
				&& f.captureBytes == 2 * oneCaptureBytes && f.lastCapturePath == recoveredPath && f.lastCaptureError.empty()
				&& f.appliedState == 5 && f.targetAllocations == 1 && f.resizesApplied == 0 && f.resizeControlsReceived == 0
				&& f.lastSurfaceError.empty() && f.resyncRequests == 0;
			if (!factsOk)
			{
				sc.fail("final-facts");
				sc.add("final-seen-c" + std::to_string(f.capturesWritten) + "-cf" + std::to_string(f.captureFailures) + "-b" + std::to_string(f.captureBytes)
					+ "-s" + std::to_string(f.swaps) + "-st" + std::to_string(f.appliedState));
				ok = false;
			}
			else
			{
				sc.add("written=" + std::to_string(f.capturesWritten));
				sc.add("failures=" + std::to_string(f.captureFailures));
				sc.add("error=create-dir-failed");
				sc.add("recovered=yes");
				sc.add("swaps=" + std::to_string(f.swaps));
				sc.add("bytes=" + std::to_string(f.captureBytes));
				addTotals(totals, f);
			}
		}
		std::filesystem::remove("out/rt-block-file", ec);
		sc.add(ok ? "ok=1" : "ok=0");
	}

	// Removes stale captures and the capture-blocker from earlier runs.
	void cleanupOldArtifacts()
	{
		std::error_code ec;
		std::filesystem::create_directories("out", ec);
		std::filesystem::remove_all("out/rt-block-file", ec);
		std::filesystem::directory_iterator it("out", ec);
		if (ec)
		{
			return;
		}
		std::vector<std::filesystem::path> stale;
		const std::filesystem::directory_iterator end;
		for (auto current = it; current != end; current.increment(ec))
		{
			if (ec)
			{
				break;
			}
			const std::string name = current->path().filename().string();
			if (name.rfind("rt-t21-", 0) == 0)
			{
				stale.push_back(current->path());
			}
		}
		for (const std::filesystem::path& path : stale)
		{
			std::filesystem::remove_all(path, ec);
		}
	}
}

namespace GL_RUNTIME
{
	bool runFrameRuntimeSurfaceVerification(const std::string& runId, const std::string& execution)
	{
		(void)runId;
		Subcheck rounds;
		rounds.name = "resize-rounds";
		Subcheck allocation;
		allocation.name = "allocation-failure";
		Subcheck lost;
		lost.name = "lost-surface";
		Subcheck capture;
		capture.name = "capture-chain";
		RunTotals totals;

		ExecutionMode mode = ExecutionMode::Threaded;
		bool modeValid = true;
		if (execution == "single")
		{
			mode = ExecutionMode::Single;
		}
		else if (execution == "threaded")
		{
			mode = ExecutionMode::Threaded;
		}
		else
		{
			modeValid = false;
			mode = ExecutionMode::Single;
		}

		const auto failAll = [&](const std::string& label, const std::string& token)
		{
			Subcheck* const all[kSubcheckCount] = { &rounds, &allocation, &lost, &capture };
			for (Subcheck* sc : all)
			{
				sc->fail(label);
				sc->add(token);
				sc->add("ok=0");
			}
		};

		if (!modeValid)
		{
			failAll("invalid-execution", "execution-invalid");
		}
		else
		{
			cleanupOldArtifacts();
			GlfwFixture fixture;
			std::string setupWhy;
			if (!fixture.create(setupWhy))
			{
				failAll("setup-failed", "setup-" + sanitizeToken(setupWhy));
			}
			else
			{
				checkResizeRounds(fixture.window, mode, rounds, totals);
				checkAllocationFailure(fixture.window, mode, allocation, totals);
				checkLostSurface(fixture.window, mode, lost, totals);
				checkCaptureChain(fixture.window, mode, capture, totals);
				fixture.destroy();
			}
		}

		int passedCount = 0;
		if (rounds.passed()) { ++passedCount; }
		if (allocation.passed()) { ++passedCount; }
		if (lost.passed()) { ++passedCount; }
		if (capture.passed()) { ++passedCount; }
		const int failedCount = kSubcheckCount - passedCount;
		const bool allPassed = passedCount == kSubcheckCount;

		emitSubcheck(rounds);
		emitSubcheck(allocation);
		emitSubcheck(lost);
		emitSubcheck(capture);
		std::cout << "FrameRuntimeStats case=T21 subchecks=" << kSubcheckCount << " passed=" << passedCount << " failed=" << failedCount
			<< " rounds=" << totals.rounds << " resizes=" << totals.resizes << " zero=" << totals.zero
			<< " swaps=" << totals.swaps << " skipped=" << totals.skipped << " captures=" << totals.captures
			<< " targetAllocs=" << totals.targetAllocs << " allocFailures=" << totals.allocFailures << '\n';
		std::cout << "FrameCheck id=T21 case=runtime/resize execution=" << (mode == ExecutionMode::Threaded ? "threaded" : "single")
			<< " passed=" << (allPassed ? "yes" : "no") << '\n';
		std::cout.flush();
		return allPassed;
	}
}
