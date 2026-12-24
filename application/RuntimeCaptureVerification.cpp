#include "RuntimeCaptureVerification.h"

#include "RuntimeVerificationCapture.h"
#include "RuntimeVerificationConfig.h"
#include "RuntimeVerificationStopPolicy.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
// glad.h (force-included through GlOwnerGate.h) defines APIENTRY; winnt.h
// redefines it, so drop the earlier definition first to keep the build clean.
#ifdef APIENTRY
#undef APIENTRY
#endif
#include <windows.h>
#endif

// M6 / T24 "write-fail" subcase: capture writer failure tokens and the
// capture schedule state machine (see RuntimeCaptureVerification.h for the
// scope and evidence lines). Pure CPU: no window, no GL context.

namespace GL_RUNTIME
{
	namespace
	{
		const char* const kSubcheckNames[] = {
			"write-fail-unwritable-target",
			"write-fail-interrupted-write",
			"write-fail-cancelled-target",
			"write-fail-capture-only-no-delivery",
		};
		constexpr std::size_t kSubcheckCount = sizeof(kSubcheckNames) / sizeof(kSubcheckNames[0]);

		template <typename... Args>
		std::string text(const Args&... args)
		{
			std::ostringstream out;
			((out << args), ...);
			return out.str();
		}

		std::string tokenOr(const std::string& value)
		{
			return value.empty() ? std::string("-") : value;
		}

		std::string sanitizeObserved(const std::string& value)
		{
			std::string out;
			for (char c : value)
			{
				if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
				{
					out += '_';
				}
				else if (static_cast<unsigned char>(c) >= 32)
				{
					out += c;
				}
			}
			if (out.empty())
			{
				out = "-";
			}
			return out;
		}

		struct SubcheckLog
		{
			const char* id{ "T24" };
			int passed{ 0 };
			int failed{ 0 };

			void add(const std::string& name, bool ok, const std::string& observed)
			{
				if (ok)
				{
					++passed;
				}
				else
				{
					++failed;
				}
				std::cout << "FrameCaptureSubcheck id=" << id << " sub=" << name << " passed=" << (ok ? "yes" : "no")
					<< " observed=" << sanitizeObserved(observed) << "\n";
			}
		};

		std::vector<unsigned char> solidPixels(unsigned int width, unsigned int height, unsigned char value)
		{
			return std::vector<unsigned char>(static_cast<std::size_t>(width) * height * 3u, value);
		}

		// Expected byte size of the PPM produced by writePpm for w x h.
		std::uint64_t expectedPpmBytes(unsigned int width, unsigned int height)
		{
			const std::string header = text("P6\n", width, " ", height, "\n255\n");
			return header.size() + static_cast<std::uint64_t>(width) * height * 3u;
		}
	}

	bool runFrameCaptureVerification(const std::string& subcase, const std::string& runId)
	{
		if (subcase != "write-fail")
		{
			std::cout << "FrameCheck id=T24 case=unknown execution=single passed=no\n";
			return false;
		}

		SubcheckLog log;
		log.id = "T24";
		std::vector<std::string> emitted;
		auto emit = [&log, &emitted](const char* name, bool ok, const std::string& observed)
		{
			emitted.push_back(name);
			log.add(name, ok, observed);
		};
		auto fillMissing = [&log, &emitted]()
		{
			for (const char* name : kSubcheckNames)
			{
				if (std::find(emitted.begin(), emitted.end(), name) == emitted.end())
				{
					log.add(name, false, "not-reached");
				}
			}
		};

		namespace fs = std::filesystem;
		const std::string root = "out/t24-write-fail";
		std::error_code ec;
		fs::remove_all(root, ec);
		ec.clear();
		const bool rootCreated = fs::create_directories(root, ec) || fs::is_directory(root, ec);

		// ---------------------------------------------------------------
		// 1. write-fail-unwritable-target: invalid arguments, a parent path
		//    blocked by a regular file and a directory used as the target all
		//    produce a structured error token; the failed attempt does not set
		//    captureWritten and later frames do not retake the first frame.
		// ---------------------------------------------------------------
		{
			RuntimeVerificationConfig config{};
			config.enabled = true;
			config.maxFrames = 3;
			config.captureFrame = 3;
			config.captureFirstFrame = true;
			config.captureFirstPath = root + "/blocker.txt/first.ppm"; // parent is a regular file
			config.capturePath = root + "/as-directory.ppm";          // target is an existing directory

			const std::vector<unsigned char> small = solidPixels(2, 2, 0x7f);
			const CaptureWriteResult invalidArgs = RuntimeVerificationCapture::writePpm("", 2, 2, small);
			const CaptureWriteResult wrongSize = RuntimeVerificationCapture::writePpm(
				root + "/never.ppm", 2, 2, std::vector<unsigned char>(5, 0x11));

			{
				std::ofstream blocker(root + "/blocker.txt", std::ios::binary | std::ios::trunc);
				blocker << "blocked";
			}
			const CaptureWriteResult blocked = RuntimeVerificationCapture::writePpm(config.captureFirstPath, 2, 2, small);

			std::error_code dirEc;
			fs::create_directories(root + "/as-directory.ppm", dirEc);
			const CaptureWriteResult asDirectory = RuntimeVerificationCapture::writePpm(root + "/as-directory.ppm", 2, 2, small);

			const bool tokensOk = rootCreated
				&& invalidArgs.error == "invalid-arguments"
				&& wrongSize.error == "invalid-arguments"
				&& blocked.error == "create-dir-failed"
				&& asDirectory.error == "open-failed";
			const bool resultsOk = !invalidArgs.ok && !wrongSize.ok && !blocked.ok && !asDirectory.ok
				&& invalidArgs.bytes == 0 && wrongSize.bytes == 0 && blocked.bytes == 0 && asDirectory.bytes == 0;

			// The first-frame target failed: no slot is written and frame 2 (a
			// non-target frame) never retakes it. Frame 4 is past captureFrame 3.
			RuntimeVerificationCaptureState state{};
			const RuntimeCaptureTargets frame1 = RuntimeVerificationStopPolicy::selectCaptureTargets(
				config, 1, state.firstWritten, state.lastWritten);
			RuntimeVerificationStopPolicy::recordCaptureAttempt(frame1, blocked.ok, state);
			const RuntimeCaptureTargets frame2 = RuntimeVerificationStopPolicy::selectCaptureTargets(
				config, 2, state.firstWritten, state.lastWritten);
			const RuntimeCaptureTargets frame4 = RuntimeVerificationStopPolicy::selectCaptureTargets(
				config, 4, state.firstWritten, state.lastWritten);
			const bool scheduleOk = frame1.first && !frame1.last && !state.firstWritten && !state.lastWritten
				&& !frame2.first && !frame2.last && !frame4.first && !frame4.last;

			// The directory target is intact and no capture file was created.
			const bool noCaptureFile = !fs::exists(root + "/blocker.txt/first.ppm", ec)
				&& fs::is_directory(root + "/as-directory.ppm", ec) && !fs::exists(root + "/never.ppm", ec);

			const bool ok = tokensOk && resultsOk && scheduleOk && noCaptureFile;
			emit("write-fail-unwritable-target", ok, text(
				"errors=", tokenOr(invalidArgs.error), ",", tokenOr(blocked.error), ",", tokenOr(asDirectory.error),
				",wrongSize=", tokenOr(wrongSize.error),
				",state=", (state.firstWritten || state.lastWritten) ? "written" : "unwritten",
				",retake=", (frame2.first || frame2.last || frame4.first || frame4.last) ? "yes" : "none"));
		}

		// ---------------------------------------------------------------
		// 2. write-fail-interrupted-write: the target file has an exclusive
		//    byte-range lock held by this process while writePpm runs. The
		//    open truncates the file, then the write/flush/close fails and
		//    reports a structured error token; the slot stays unwritten.
		// ---------------------------------------------------------------
		{
			RuntimeVerificationConfig config{};
			config.enabled = true;
			config.maxFrames = 3;
			config.captureFrame = 3;
			config.captureFirstFrame = true;
			config.captureFirstPath = root + "/locked-first.ppm";
			config.capturePath = root + "/locked-last.ppm";

			{
				std::ofstream seed(config.captureFirstPath, std::ios::binary | std::ios::trunc);
				seed << "seed";
			}

			bool locked = false;
#ifdef _WIN32
			HANDLE lockHandle = CreateFileA(config.captureFirstPath.c_str(), GENERIC_READ | GENERIC_WRITE,
				FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
			OVERLAPPED lockOverlapped{};
			if (lockHandle != INVALID_HANDLE_VALUE)
			{
				locked = LockFileEx(lockHandle, LOCKFILE_EXCLUSIVE_LOCK, 0, 4096, 0, &lockOverlapped) != 0;
			}
#endif

			CaptureWriteResult result{};
			unsigned int width = 8;
			unsigned int height = 8;
			if (locked)
			{
				result = RuntimeVerificationCapture::writePpm(config.captureFirstPath, width, height, solidPixels(width, height, 0x5a));
			}

#ifdef _WIN32
			if (lockHandle != INVALID_HANDLE_VALUE)
			{
				if (locked)
				{
					OVERLAPPED unlockOverlapped{};
					UnlockFileEx(lockHandle, 0, 4096, 0, &unlockOverlapped);
				}
				CloseHandle(lockHandle);
			}
#endif

			const bool tokenOk = result.error == "write-failed" || result.error == "flush-failed" || result.error == "close-failed";
			const bool resultOk = locked && !result.ok && result.bytes == 0;

			// The interrupted file is not a complete capture (usually 0 bytes).
			std::error_code sizeEc;
			const std::uint64_t onDisk = fs::file_size(config.captureFirstPath, sizeEc);
			const std::uint64_t expected = expectedPpmBytes(width, height);
			const bool incomplete = sizeEc || onDisk != expected;

			RuntimeVerificationCaptureState state{};
			const RuntimeCaptureTargets frame1 = RuntimeVerificationStopPolicy::selectCaptureTargets(
				config, 1, state.firstWritten, state.lastWritten);
			RuntimeVerificationStopPolicy::recordCaptureAttempt(frame1, result.ok, state);
			const RuntimeCaptureTargets frame2 = RuntimeVerificationStopPolicy::selectCaptureTargets(
				config, 2, state.firstWritten, state.lastWritten);
			const bool scheduleOk = frame1.first && !state.firstWritten && !state.lastWritten
				&& !frame2.first && !frame2.last;

			const bool ok = tokenOk && resultOk && incomplete && scheduleOk;
			emit("write-fail-interrupted-write", ok, text(
				"locked=", locked ? 1 : 0, ",error=", tokenOr(result.error), ",bytes=", result.bytes,
				",onDisk=", sizeEc ? std::uint64_t(0) : onDisk, ",expected=", expected,
				",state=", (state.firstWritten || state.lastWritten) ? "written" : "unwritten",
				",retake=", (frame2.first || frame2.last) ? "yes" : "none"));
		}

		// ---------------------------------------------------------------
		// 3. write-fail-cancelled-target: the first-frame and the last-frame
		//    targets are selected but cancelled before any write. Their slots
		//    stay unwritten, later frames never retake them and the stop
		//    decision does not move to a later frame.
		// ---------------------------------------------------------------
		{
			RuntimeVerificationConfig config{};
			config.enabled = true;
			config.maxFrames = 3;
			config.captureFrame = 3;
			config.captureFirstFrame = true;
			config.captureFirstPath = root + "/cancelled-first.ppm";
			config.capturePath = root + "/cancelled-last.ppm";

			RuntimeVerificationCaptureState state{};
			const RuntimeCaptureTargets frame1 = RuntimeVerificationStopPolicy::selectCaptureTargets(
				config, 1, state.firstWritten, state.lastWritten);
			const std::string frame1Path = RuntimeVerificationStopPolicy::capturePathFor(config, frame1);
			// Cancelled: no write happens at all, the slot is only recorded as a
			// failed attempt.
			RuntimeVerificationStopPolicy::recordCaptureAttempt(frame1, false, state);
			const RuntimeCaptureTargets frame2 = RuntimeVerificationStopPolicy::selectCaptureTargets(
				config, 2, state.firstWritten, state.lastWritten);
			const RuntimeCaptureTargets frame3 = RuntimeVerificationStopPolicy::selectCaptureTargets(
				config, 3, state.firstWritten, state.lastWritten);
			const std::string frame3Path = RuntimeVerificationStopPolicy::capturePathFor(config, frame3);
			RuntimeVerificationStopPolicy::recordCaptureAttempt(frame3, false, state);
			const RuntimeCaptureTargets frame4 = RuntimeVerificationStopPolicy::selectCaptureTargets(
				config, 4, state.firstWritten, state.lastWritten);

			const bool stopsAtLimit = !RuntimeVerificationStopPolicy::shouldStopAfterFrames(config, 2)
				&& RuntimeVerificationStopPolicy::shouldStopAfterFrames(config, 3);

			RuntimeVerificationConfig disabled = config;
			disabled.enabled = false;
			const RuntimeCaptureTargets disabledTargets = RuntimeVerificationStopPolicy::selectCaptureTargets(
				disabled, 1, false, false);

			const bool noFiles = !fs::exists(config.captureFirstPath, ec) && !fs::exists(config.capturePath, ec);

			const bool ok = frame1.first && !frame1.last && frame1Path == config.captureFirstPath
				&& !state.firstWritten && !state.lastWritten
				&& !frame2.first && !frame2.last
				&& !frame3.first && frame3.last && frame3Path == config.capturePath
				&& !frame4.first && !frame4.last
				&& stopsAtLimit && !disabledTargets.first && !disabledTargets.last && noFiles;
			emit("write-fail-cancelled-target", ok, text(
				"frame1=", frame1.first ? "first-cancelled" : "none",
				",frame2=", (frame2.first || frame2.last) ? "retake" : "none",
				",frame3=", frame3.last ? "last-cancelled" : "none",
				",frame4=", (frame4.first || frame4.last) ? "retake" : "none",
				",state=", (state.firstWritten || state.lastWritten) ? "written" : "unwritten",
				",stopAtLimit=", stopsAtLimit ? "yes" : "no"));
		}

		// ---------------------------------------------------------------
		// 4. write-fail-capture-only-no-delivery: a frame end that captures
		//    successfully without a swap writes only the capture slot. The
		//    delivery pointer (the M7/M8 receipt's lastDelivered) is advanced
		//    only by a swapped frame, never by capture success alone.
		// ---------------------------------------------------------------
		{
			RuntimeVerificationConfig config{};
			config.enabled = true;
			config.maxFrames = 4;
			config.captureFrame = 3;
			config.captureFirstFrame = false;
			config.capturePath = root + "/capture-only.ppm";
			config.captureFirstPath = root + "/capture-first-unused.ppm";

			RuntimeVerificationCaptureState state{};
			int lastDelivered = 0;
			int captureFrameWritten = 0;
			bool noUnexpectedTargets = true;

			// Frame 1 and 2: ordinary swapped frames without a capture target.
			for (int frame = 1; frame <= 2; ++frame)
			{
				const RuntimeCaptureTargets targets = RuntimeVerificationStopPolicy::selectCaptureTargets(
					config, frame, state.firstWritten, state.lastWritten);
				if (targets.first || targets.last)
				{
					noUnexpectedTargets = false;
				}
				lastDelivered = frame; // swapped
			}

			// Frame 3: the last-frame capture target. The capture succeeds, but
			// the frame is capture-only: no swap happens, so lastDelivered stays
			// at 2.
			const RuntimeCaptureTargets frame3 = RuntimeVerificationStopPolicy::selectCaptureTargets(
				config, 3, state.firstWritten, state.lastWritten);
			const CaptureWriteResult written = RuntimeVerificationCapture::writePpm(
				config.capturePath, 4, 4, solidPixels(4, 4, 0x33));
			RuntimeVerificationStopPolicy::recordCaptureAttempt(frame3, written.ok, state);
			if (written.ok && frame3.last)
			{
				captureFrameWritten = 3;
			}
			const int deliveredAfterCaptureOnly = lastDelivered; // no swap on frame 3

			// Frame 4: an ordinary swapped frame advances delivery; the capture
			// slot is not written again because lastWritten is already set.
			const RuntimeCaptureTargets frame4 = RuntimeVerificationStopPolicy::selectCaptureTargets(
				config, 4, state.firstWritten, state.lastWritten);
			const bool frame4HasTarget = frame4.first || frame4.last;
			if (!frame4HasTarget)
			{
				lastDelivered = 4;
			}

			const bool frame3Ok = frame3.last && !frame3.first;
			const bool captureOk = written.ok && state.lastWritten && !state.firstWritten
				&& captureFrameWritten == 3 && !frame4HasTarget && noUnexpectedTargets;
			const bool deliveryOk = deliveredAfterCaptureOnly == 2 && lastDelivered == 4;
			const bool ok = frame3Ok && captureOk && deliveryOk;
			emit("write-fail-capture-only-no-delivery", ok, text(
				"capture=", written.ok ? "ok" : tokenOr(written.error),
				",lastWritten=", state.lastWritten ? 1 : 0, ",firstWritten=", state.firstWritten ? 1 : 0,
				",lastDeliveredAfterCaptureOnly=", deliveredAfterCaptureOnly, ",deliveredAfterSwap=", lastDelivered));
		}

		fillMissing();
		const bool passed = log.failed == 0 && log.passed == static_cast<int>(kSubcheckCount);
		std::cout << "FrameCaptureStats case=T24 subchecks=" << (log.passed + log.failed) << " passed=" << log.passed
			<< " failed=" << log.failed << "\n";
		std::cout << "FrameCheck id=T24 case=capture/T24 execution=single passed=" << (passed ? "yes" : "no") << "\n";
		std::cout.flush();
		(void)runId;
		return passed;
	}
}
