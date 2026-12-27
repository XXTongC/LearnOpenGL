#pragma once

// M6: capture writer with explicit failure reporting (T24 "write-fail" subcase
// is exercised at M6 level, before the full capture pipeline lands in M8).

#include <cstdint>
#include <atomic>
#include <string>
#include <vector>

namespace GL_RUNTIME
{
	struct CaptureWriteResult
	{
		bool ok{ false };
		// Stable tokens: "invalid-arguments", "create-dir-failed", "open-failed",
		// "write-failed", "flush-failed", "close-failed", "size-mismatch",
		// "gl-error".
		std::string error;
		std::uint64_t bytes{ 0 };

		explicit operator bool() const { return ok; }
	};

	class RuntimeVerificationCapture
	{
	public:
		static constexpr std::size_t capacity = 32u << 20;
		static std::size_t rgbSize(unsigned width, unsigned height)
		{
			if (!width || !height || width > capacity / 3 / height) return 0;
			return static_cast<std::size_t>(width) * height * 3;
		}
		struct Reservation
		{
			bool acquired{};
			explicit Reservation(std::size_t bytes)
			{
				std::size_t empty{};
				acquired = bytes && bytes <= capacity && live.compare_exchange_strong(empty, bytes);
				if (acquired && bytes > peak) peak = bytes;
			}
			~Reservation() { if (acquired) live = 0; }
			Reservation(const Reservation&) = delete;
		};
		inline static std::atomic<std::size_t> live{}, peak{};

		// CPU only: writes a binary PPM (P6) from top-down RGB pixels and verifies
		// header, row length, flush, close and the final file size. With announce=false
		// no diagnostic line is printed to stdout (used by the RT consumer so the
		// runtime verification stdout contract stays clean).
		// header, row length, flush, close and the final file size. Error tokens:
		// "invalid-arguments", "create-dir-failed", "open-failed", "write-failed",
		// "flush-failed", "close-failed", "size-mismatch".
		static CaptureWriteResult writePpm(
			const std::string& path,
			unsigned int width,
			unsigned int height,
			const std::vector<unsigned char>& rgbTopDown,
			bool announce = true
		);

		// Reads the default framebuffer's back buffer (GL_BACK) and writes it
		// through writePpm. Returns the same structured result; the GL readback
		// error token is "gl-error".
		static CaptureWriteResult captureDefaultFramebuffer(
			const std::string& path,
			unsigned int width,
			unsigned int height
		);
	};
}
