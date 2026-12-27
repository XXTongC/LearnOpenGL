#include "RuntimeVerificationCapture.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <vector>

#include "../tools/Logger/LogManager.h"
#include "GL_ERROR_FIND.h"
#include "core.h"

namespace
{
	void reportLine(const std::string& message)
	{
		std::cout << message << std::endl;
		LogInfo(message);
	}

	std::string ppmHeader(unsigned int width, unsigned int height)
	{
		return "P6\n" + std::to_string(width) + ' ' + std::to_string(height) + "\n255\n";
	}
}

namespace GL_RUNTIME
{
	CaptureWriteResult RuntimeVerificationCapture::writePpm(
		const std::string& path,
		unsigned int width,
		unsigned int height,
		const std::vector<unsigned char>& rgbTopDown,
		bool announce
	)
	{
		CaptureWriteResult result{};
		if (path.empty() || width == 0 || height == 0
			|| !rgbSize(width, height) || rgbTopDown.size() != rgbSize(width, height))
		{
			result.error = "invalid-arguments";
			if (announce) reportLine("Runtime verification capture failed: invalid arguments for " + path);
			return result;
		}

		const std::filesystem::path capturePath{ path };
		const auto parentPath = capturePath.parent_path();
		if (!parentPath.empty())
		{
			std::error_code error{};
			std::filesystem::create_directories(parentPath, error);
			if (error)
			{
				result.error = "create-dir-failed";
				if (announce) reportLine("Runtime verification capture failed: cannot create " + parentPath.string());
				return result;
			}
		}

		const std::string header = ppmHeader(width, height);
		const std::uint64_t expectedSize =
			static_cast<std::uint64_t>(header.size())
			+ static_cast<std::uint64_t>(width) * height * 3;

		std::ofstream output(path, std::ios::binary | std::ios::trunc);
		if (!output.is_open())
		{
			result.error = "open-failed";
			if (announce) reportLine("Runtime verification capture failed: cannot write " + path);
			return result;
		}

		output.write(header.data(), static_cast<std::streamsize>(header.size()));
		const auto rowStride = static_cast<std::streamsize>(width * 3);
		for (unsigned int row = 0; row < height; ++row)
		{
			// rgbTopDown row 0 is the top row and PPM stores rows top-down,
			// so rows are written in order (captureDefaultFramebuffer already
			// flipped the GL bottom-up readback into top-down order).
			const auto rowOffset = static_cast<std::size_t>(row) * static_cast<std::size_t>(rowStride);
			output.write(
				reinterpret_cast<const char*>(rgbTopDown.data() + rowOffset),
				rowStride
			);
		}
		if (!output.good())
		{
			result.error = "write-failed";
			if (announce) reportLine("Runtime verification capture failed: write error for " + path);
			return result;
		}
		output.flush();
		if (!output.good())
		{
			result.error = "flush-failed";
			if (announce) reportLine("Runtime verification capture failed: flush error for " + path);
			return result;
		}
		output.close();
		if (output.fail())
		{
			result.error = "close-failed";
			if (announce) reportLine("Runtime verification capture failed: close error for " + path);
			return result;
		}

		std::error_code sizeError{};
		const auto actualSize = std::filesystem::file_size(capturePath, sizeError);
		if (sizeError || static_cast<std::uint64_t>(actualSize) != expectedSize)
		{
			result.error = "size-mismatch";
			if (announce) reportLine("Runtime verification capture failed: size mismatch for " + path);
			return result;
		}

		result.ok = true;
		result.bytes = expectedSize;
		if (announce) reportLine("Runtime verification capture written: " + path);
		return result;
	}

	CaptureWriteResult RuntimeVerificationCapture::captureDefaultFramebuffer(
		const std::string& path,
		unsigned int width,
		unsigned int height
	)
	{
		CaptureWriteResult result{};
		if (width == 0 || height == 0 || path.empty())
		{
			result.error = "invalid-arguments";
			return result;
		}

		const auto bytes = rgbSize(width, height);
		if (!bytes) return { false, "capture-capacity" };
		Reservation reservation(bytes);
		if (!reservation.acquired) return { false, "capture-busy" };
		std::vector<unsigned char> pixels;
		try { pixels.resize(bytes); }
		catch (const std::bad_alloc&) { return { false, "capture-memory" }; }
		{
			static bool loggedRenderer = false;
			if (!loggedRenderer)
			{
				loggedRenderer = true;
				const auto* rendererName = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
				const auto* vendorName = reinterpret_cast<const char*>(glGetString(GL_VENDOR));
				reportLine(std::string("Capture GL renderer: ") + (rendererName ? rendererName : "?")
					+ " / vendor: " + (vendorName ? vendorName : "?"));
			}
		}
		// Only an error raised by the readback itself should fail the capture.
		// Drain any error state left behind by earlier rendering (for example
		// GPU timing queries) before issuing the readback calls.
		while (glGetError() != GL_NO_ERROR)
		{
		}
		GL_CALL(glBindFramebuffer(GL_FRAMEBUFFER, 0));
		GL_CALL(glPixelStorei(GL_PACK_ALIGNMENT, 1));
		GL_CALL(glReadBuffer(GL_BACK));
		GL_CALL(glReadPixels(0, 0, width, height, GL_RGB, GL_UNSIGNED_BYTE, pixels.data()));
		const GLenum glError = glGetError();
		if (glError != GL_NO_ERROR)
		{
			result.error = "gl-error";
			reportLine("Runtime verification capture failed: GL readback error for " + path);
			return result;
		}

		// GL row 0 is the bottom row; writePpm expects top-down rows.
		const std::size_t rowBytes = static_cast<std::size_t>(width) * 3;
		for (unsigned int row = 0; row < height / 2; ++row)
		{
			const std::size_t sourceRow = static_cast<std::size_t>(height - 1 - row);
			auto* bottom = pixels.data() + sourceRow * rowBytes;
			std::swap_ranges(bottom, bottom + rowBytes, pixels.data() + static_cast<std::size_t>(row) * rowBytes);
		}
		return writePpm(path, width, height, pixels);
	}
}
