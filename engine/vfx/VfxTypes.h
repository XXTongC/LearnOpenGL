#pragma once

// VFX effect system — shared value types (task book 07-interface-contracts.md).
//
// This header is the single place where the small shared vocabulary lives:
//   * Tick      : the fixed 1/60 s simulation time, an integer tick. Never a
//                 floating point simulation clock. One tick is always exactly
//                 1/60 s (design 04 ADR-V01, ADR-V04).
//   * ErrorCode : stable machine-checkable failure classes. Their spelling is
//                 part of the interface contract (design 07 §错误码): a
//                 missing recipe, a non-monotonic tick, a stale handle and a
//                 stale view packet must be distinguishable by the caller.
//   * Error     : code + stage + field + message (+ optional source line for
//                 text recipes). Editors show |field| and the message, never
//                 a bare "failed".
//   * Result<T> : explicit success-or-error return value for every fallible
//                 VFX entry point (no exceptions, matching the rest of the
//                 engine).
//
// This file must stay dependency-free (no GL, no ImGui, no scene document), so
// the CPU core (engine/trajectory, engine/vfx) can be reused by the editor,
// by headless verification and by the renderer alike.

#include <cstdint>
#include <string>
#include <utility>

namespace GL_VFX
{
	// Fixed-step simulation tick. One tick == 1/60 s.
	using Tick = std::int64_t;

	inline constexpr double kVfxTicksPerSecond = 60.0;

	// 07 §时间与换算: tick = floor(double(simTime) * 60 + 0.5); a negative
	// simulation time clamps to tick 0. Conversion is done once at the
	// simulation boundary; inside the core only integer ticks are used.
	inline Tick tickFromSeconds(double simulationSeconds)
	{
		if (!(simulationSeconds > 0.0))
		{
			return 0;
		}
		const double scaled = simulationSeconds * kVfxTicksPerSecond + 0.5;
		if (scaled >= 9223372036854775807.0)
		{
			return INT64_MAX;
		}
		return static_cast<Tick>(scaled);
	}

	inline double secondsFromTick(Tick tick)
	{
		return static_cast<double>(tick) / kVfxTicksPerSecond;
	}

	// Stable failure classes (design 07 §错误码). Do not renumber or rename;
	// verification modes and the editor rely on these names.
	enum class ErrorCode
	{
		None = 0,
		// A field is out of its allowed range, malformed, duplicated, unknown,
		// non-finite or missing a required value.
		InvalidField,
		// A recipe version / settings version this build does not implement.
		UnsupportedVersion,
		// A path is absolute, escapes the project, has a wrong extension or
		// disagrees with the project root in case.
		InvalidPath,
		// The path names no readable recipe file.
		MissingRecipe,
		// Handle (effect id, token, selection/generation) belongs to an older
		// generation or an already retired slot.
		StaleHandle,
		// A tick went backwards or repeated where a strict advance is required.
		NonMonotonic,
		// A numeric argument lies outside its accepted range (capacity, tick
		// range, seek target, ...).
		OutOfRange,
		// The requested seek target is not reachable from the retained window.
		SeekUnsupported,
		// A fixed-capacity pool (effect slots or spark pool) is full.
		CapacityExceeded,
		// A view packet / frozen snapshot was used with a mismatched frame,
		// view or scene generation.
		StalePacket,
		// Drawing was requested without a usable depth buffer for the scene
		// (only valid for the explicit diagnostic path; see design 02).
		NoSceneDepth,
		// File system / serialization layer failure.
		IoError,
		// Unexpected internal state; never expected in verified paths.
		Internal,
	};

	inline const char* errorCodeName(ErrorCode code)
	{
		switch (code)
		{
		case ErrorCode::None: return "None";
		case ErrorCode::InvalidField: return "InvalidField";
		case ErrorCode::UnsupportedVersion: return "UnsupportedVersion";
		case ErrorCode::InvalidPath: return "InvalidPath";
		case ErrorCode::MissingRecipe: return "MissingRecipe";
		case ErrorCode::StaleHandle: return "StaleHandle";
		case ErrorCode::NonMonotonic: return "NonMonotonic";
		case ErrorCode::OutOfRange: return "OutOfRange";
		case ErrorCode::SeekUnsupported: return "SeekUnsupported";
		case ErrorCode::CapacityExceeded: return "CapacityExceeded";
		case ErrorCode::StalePacket: return "StalePacket";
		case ErrorCode::NoSceneDepth: return "NoSceneDepth";
		case ErrorCode::IoError: return "IoError";
		case ErrorCode::Internal: return "Internal";
		default: return "Unknown";
		}
	}

	struct Error
	{
		ErrorCode code{ ErrorCode::None };
		std::string stage;    // which layer raised it: "parse", "validate", "session", ...
		std::string field;    // offending field / argument name (empty if n/a)
		std::string message;  // human readable, includes offending value when useful
		int line{ 0 };        // 1-based source line for text recipes (0 = n/a)

		bool isError() const { return code != ErrorCode::None; }
		std::string toString() const
		{
			std::string text = errorCodeName(code);
			if (!stage.empty()) { text += " stage=" + stage; }
			if (!field.empty()) { text += " field=" + field; }
			if (line > 0) { text += " line=" + std::to_string(line); }
			if (!message.empty()) { text += " : " + message; }
			return text;
		}
	};

	inline Error makeError(ErrorCode code, std::string stage, std::string field, std::string message, int line = 0)
	{
		Error error{};
		error.code = code;
		error.stage = std::move(stage);
		error.field = std::move(field);
		error.message = std::move(message);
		error.line = line;
		return error;
	}

	// Result<T>: explicit success-or-error. Copying is allowed but the common
	// case is move/return-value optimisation.
	template <typename T>
	struct Result
	{
		bool ok{ false };
		T value{};
		Error error{};

		static Result success(T v)
		{
			Result result{};
			result.ok = true;
			result.value = std::move(v);
			return result;
		}

		static Result failure(Error e)
		{
			Result result{};
			result.ok = false;
			result.error = std::move(e);
			return result;
		}

		explicit operator bool() const { return ok; }
	};

	template <>
	struct Result<void>
	{
		bool ok{ false };
		Error error{};

		static Result success()
		{
			Result result{};
			result.ok = true;
			return result;
		}

		static Result failure(Error e)
		{
			Result result{};
			result.ok = false;
			result.error = std::move(e);
			return result;
		}

		explicit operator bool() const { return ok; }
	};
}
