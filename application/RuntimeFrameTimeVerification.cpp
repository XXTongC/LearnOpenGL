// Multithreaded render phase 1 — M2 time verification (task-48).
//
// Pure CPU: T04 (time derivation) and T05 (fixed-step sampling and session
// advance paths) read `vectors.json` from the working directory and print
// their own FrameSubcheck / FrameCheck lines. No GL, no window, no scene is
// touched here; T06 only records the request and reports its own lines from
// the solar scenario module.
//
// Output contract (tools/verify_frame_pipeline.ps1 time mode):
//   FrameTimeVectors source=vectors.json clock=5 interpolation=1 rates=5 tick240=9 advance=4
//   FrameSubcheck id=T04 sub=<name> passed=yes|no
//   FrameCheck id=T04 case=time/clocks execution=single passed=yes|no
//   FrameSubcheck id=T05 sub=<name> passed=yes|no
//   FrameCheck id=T05 case=time/samples execution=single passed=yes|no
// Failure details go to stdout as `FrameTimeInfo ... detail=...` lines.

#include "RuntimeFrameTimeVerification.h"

#include "VfxSession.h"
#include "../engine/frame/FrameTime.h"
#include "../engine/trajectory/Trajectory.h"
#include "../engine/vfx/EffectRecipe.h"
#include "../engine/vfx/EffectWorld.h"
#include "../engine/vfx/VfxTypes.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace GL_RUNTIME
{
	namespace
	{
		// ------------------------------------------------------------------
		// Minimal JSON reader. The fixture (docs/multithread-render/examples/
		// vectors.json) is a flat object of numbers, booleans and arrays; the
		// repository has no JSON library and this verification must stay pure
		// CPU and dependency-free.
		// ------------------------------------------------------------------
		struct JsonValue
		{
			enum class Kind { Null, Bool, Number, String, Array, Object };
			Kind kind{ Kind::Null };
			bool boolean{ false };
			double number{ 0.0 };
			std::string string;
			std::vector<JsonValue> array;
			std::map<std::string, JsonValue> object;

			const JsonValue* find(const std::string& key) const
			{
				if (kind != Kind::Object) return nullptr;
				const auto it = object.find(key);
				return it == object.end() ? nullptr : &it->second;
			}
		};

		class JsonParser
		{
		public:
			explicit JsonParser(const std::string& text) : mText(text) {}

			bool parse(JsonValue& out, std::string& error)
			{
				skipSpace();
				if (!parseValue(out, 0, error)) return false;
				skipSpace();
				if (mPos != mText.size())
				{
					error = "trailing characters at offset " + std::to_string(mPos);
					return false;
				}
				return true;
			}

		private:
			void skipSpace()
			{
				while (mPos < mText.size())
				{
					const char ch = mText[mPos];
					if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r') ++mPos;
					else break;
				}
			}

			bool fail(const std::string& message, std::string& error)
			{
				error = message + " at offset " + std::to_string(mPos);
				return false;
			}

			bool parseValue(JsonValue& out, int depth, std::string& error)
			{
				if (depth > 48) return fail("nesting too deep", error);
				skipSpace();
				if (mPos >= mText.size()) return fail("unexpected end of input", error);
				const char ch = mText[mPos];
				if (ch == '{') return parseObject(out, depth, error);
				if (ch == '[') return parseArray(out, depth, error);
				if (ch == '"')
				{
					out = JsonValue{};
					out.kind = JsonValue::Kind::String;
					return parseString(out.string, error);
				}
				if (ch == 't')
				{
					if (mText.compare(mPos, 4, "true") != 0) return fail("expected true", error);
					mPos += 4;
					out = JsonValue{};
					out.kind = JsonValue::Kind::Bool;
					out.boolean = true;
					return true;
				}
				if (ch == 'f')
				{
					if (mText.compare(mPos, 5, "false") != 0) return fail("expected false", error);
					mPos += 5;
					out = JsonValue{};
					out.kind = JsonValue::Kind::Bool;
					out.boolean = false;
					return true;
				}
				if (ch == 'n')
				{
					if (mText.compare(mPos, 4, "null") != 0) return fail("expected null", error);
					mPos += 4;
					out = JsonValue{};
					return true;
				}
				return parseNumber(out, error);
			}

			bool parseObject(JsonValue& out, int depth, std::string& error)
			{
				out = JsonValue{};
				out.kind = JsonValue::Kind::Object;
				++mPos; // '{'
				skipSpace();
				if (mPos < mText.size() && mText[mPos] == '}')
				{
					++mPos;
					return true;
				}
				for (;;)
				{
					skipSpace();
					std::string key;
					if (mPos >= mText.size() || mText[mPos] != '"') return fail("expected object key", error);
					if (!parseString(key, error)) return false;
					skipSpace();
					if (mPos >= mText.size() || mText[mPos] != ':') return fail("expected ':'", error);
					++mPos;
					JsonValue value;
					if (!parseValue(value, depth + 1, error)) return false;
					out.object[key] = std::move(value);
					skipSpace();
					if (mPos >= mText.size()) return fail("unterminated object", error);
					if (mText[mPos] == ',')
					{
						++mPos;
						continue;
					}
					if (mText[mPos] == '}')
					{
						++mPos;
						return true;
					}
					return fail("expected ',' or '}'", error);
				}
			}

			bool parseArray(JsonValue& out, int depth, std::string& error)
			{
				out = JsonValue{};
				out.kind = JsonValue::Kind::Array;
				++mPos; // '['
				skipSpace();
				if (mPos < mText.size() && mText[mPos] == ']')
				{
					++mPos;
					return true;
				}
				for (;;)
				{
					JsonValue value;
					if (!parseValue(value, depth + 1, error)) return false;
					out.array.push_back(std::move(value));
					skipSpace();
					if (mPos >= mText.size()) return fail("unterminated array", error);
					if (mText[mPos] == ',')
					{
						++mPos;
						continue;
					}
					if (mText[mPos] == ']')
					{
						++mPos;
						return true;
					}
					return fail("expected ',' or ']'", error);
				}
			}

			bool parseString(std::string& out, std::string& error)
			{
				out.clear();
				if (mPos >= mText.size() || mText[mPos] != '"') return fail("expected string", error);
				++mPos;
				while (mPos < mText.size())
				{
					const char ch = mText[mPos++];
					if (ch == '"') return true;
					if (ch != '\\')
					{
						out.push_back(ch);
						continue;
					}
					if (mPos >= mText.size()) return fail("unterminated escape", error);
					const char esc = mText[mPos++];
					switch (esc)
					{
					case '"': out.push_back('"'); break;
					case '\\': out.push_back('\\'); break;
					case '/': out.push_back('/'); break;
					case 'b': out.push_back('\b'); break;
					case 'f': out.push_back('\f'); break;
					case 'n': out.push_back('\n'); break;
					case 'r': out.push_back('\r'); break;
					case 't': out.push_back('\t'); break;
					case 'u':
					{
						if (mPos + 4 > mText.size()) return fail("truncated \\u escape", error);
						unsigned int code = 0;
						for (int i = 0; i < 4; ++i)
						{
							const char h = mText[mPos++];
							code <<= 4;
							if (h >= '0' && h <= '9') code |= static_cast<unsigned int>(h - '0');
							else if (h >= 'a' && h <= 'f') code |= static_cast<unsigned int>(h - 'a' + 10);
							else if (h >= 'A' && h <= 'F') code |= static_cast<unsigned int>(h - 'A' + 10);
							else return fail("bad \\u escape", error);
						}
						out.push_back(code < 0x80 ? static_cast<char>(code) : '?');
						break;
					}
					default: return fail("unknown escape", error);
					}
				}
				return fail("unterminated string", error);
			}

			bool parseNumber(JsonValue& out, std::string& error)
			{
				const std::size_t start = mPos;
				if (mPos < mText.size() && (mText[mPos] == '-' || mText[mPos] == '+')) ++mPos;
				while (mPos < mText.size())
				{
					const char ch = mText[mPos];
					if ((ch >= '0' && ch <= '9') || ch == '.' || ch == 'e' || ch == 'E' || ch == '+' || ch == '-') ++mPos;
					else break;
				}
				if (mPos == start) return fail("unexpected character", error);
				const std::string token = mText.substr(start, mPos - start);
				char* end = nullptr;
				const double value = std::strtod(token.c_str(), &end);
				if (end == token.c_str() || *end != '\0') return fail("bad number '" + token + "'", error);
				out = JsonValue{};
				out.kind = JsonValue::Kind::Number;
				out.number = value;
				return true;
			}

			const std::string& mText;
			std::size_t mPos{ 0 };
		};

		// ------------------------------------------------------------------
		// Small assertion collector.
		// ------------------------------------------------------------------
		std::string numberText(double value)
		{
			std::ostringstream out;
			out << std::setprecision(17) << value;
			return out.str();
		}

		struct Check
		{
			bool ok{ true };
			std::vector<std::string> fails;

			void fail(const std::string& what)
			{
				ok = false;
				if (fails.size() < 8) fails.push_back(what);
			}

			void require(bool condition, const std::string& what)
			{
				if (!condition) fail(what);
			}

			void eqBool(bool actual, bool expected, const std::string& what)
			{
				if (actual == expected) return;
				fail(what + " actual=" + (actual ? "true" : "false") + " expected=" + (expected ? "true" : "false"));
			}

			void eqInt(std::int64_t actual, std::int64_t expected, const std::string& what)
			{
				if (actual == expected) return;
				fail(what + " actual=" + std::to_string(actual) + " expected=" + std::to_string(expected));
			}

			void near(double actual, double expected, double tolerance, const std::string& what)
			{
				if (std::isfinite(actual) && std::isfinite(expected) && std::fabs(actual - expected) <= tolerance) return;
				fail(what + " actual=" + numberText(actual) + " expected=" + numberText(expected) + " tol=" + numberText(tolerance));
			}
		};

		void recordCheck(const std::string& caseId, bool& caseOk, const std::string& sub, const Check& check)
		{
			std::cout << "FrameSubcheck id=" << caseId << " sub=" << sub << " passed=" << (check.ok ? "yes" : "no") << '\n';
			if (check.ok) return;
			caseOk = false;
			if (check.fails.empty())
			{
				std::cout << "FrameTimeInfo id=" << caseId << " sub=" << sub << " detail=failed" << '\n';
				return;
			}
			for (const std::string& line : check.fails)
			{
				std::cout << "FrameTimeInfo id=" << caseId << " sub=" << sub << " detail=" << line << '\n';
			}
		}

		// ------------------------------------------------------------------
		// vectors.json access.
		// ------------------------------------------------------------------
		struct Vectors
		{
			bool loaded{ false };
			std::string error;
			JsonValue root;
		};

		Vectors loadVectors()
		{
			Vectors vectors;
			std::ifstream in("vectors.json", std::ios::binary);
			if (!in)
			{
				vectors.error = "vectors.json not readable in working directory";
				return vectors;
			}
			std::ostringstream buffer;
			buffer << in.rdbuf();
			if (in.bad())
			{
				vectors.error = "vectors.json read error";
				return vectors;
			}
			const std::string text = buffer.str();
			JsonParser parser(text);
			std::string parseError;
			if (!parser.parse(vectors.root, parseError))
			{
				vectors.error = "parse: " + parseError;
				return vectors;
			}
			if (vectors.root.kind != JsonValue::Kind::Object)
			{
				vectors.error = "root is not an object";
				return vectors;
			}
			vectors.loaded = true;
			return vectors;
		}

		const JsonValue* arrayField(const JsonValue& object, const char* key)
		{
			const JsonValue* value = object.find(key);
			return value && value->kind == JsonValue::Kind::Array ? value : nullptr;
		}

		const JsonValue* objectField(const JsonValue& object, const char* key)
		{
			const JsonValue* value = object.find(key);
			return value && value->kind == JsonValue::Kind::Object ? value : nullptr;
		}

		bool numberField(const JsonValue& object, const char* key, double& out)
		{
			const JsonValue* value = object.find(key);
			if (!value || value->kind != JsonValue::Kind::Number || !std::isfinite(value->number)) return false;
			out = value->number;
			return true;
		}

		bool boolField(const JsonValue& object, const char* key, bool& out)
		{
			const JsonValue* value = object.find(key);
			if (!value || value->kind != JsonValue::Kind::Bool) return false;
			out = value->boolean;
			return true;
		}

		std::string countText(const JsonValue* value)
		{
			return value ? std::to_string(value->array.size()) : std::string("0");
		}

		std::string vectorsLine(const Vectors& vectors)
		{
			if (!vectors.loaded)
				return "FrameTimeVectors source=vectors.json error=" + vectors.error;
			const JsonValue& root = vectors.root;
			const JsonValue* interpolation = objectField(root, "interpolation");
			std::ostringstream out;
			out << "FrameTimeVectors source=vectors.json clock=" << countText(arrayField(root, "clock"))
				<< " interpolation=" << (interpolation ? 1 : 0)
				<< " rates=" << countText(arrayField(root, "rates"))
				<< " tick240=" << countText(arrayField(root, "tick240"))
				<< " advance=" << countText(arrayField(root, "advance"));
			return out.str();
		}

		// ------------------------------------------------------------------
		// T04: time derivation.
		// ------------------------------------------------------------------
		GL_FRAME::ClockState previousState(GL_FRAME::Ns previousSampleNs, double worldTime, bool paused = false)
		{
			GL_FRAME::ClockState state{};
			state.hasPrevious = true;
			state.previousSampleNs = previousSampleNs;
			state.worldTime = worldTime;
			state.paused = paused;
			return state;
		}

		GL_FRAME::ClockInput sampleInput(GL_FRAME::Ns nowNs, double timeScale)
		{
			GL_FRAME::ClockInput input{};
			input.hasSample = true;
			input.nowNs = nowNs;
			input.timeScale = timeScale;
			return input;
		}

		Check checkClockVectors(const Vectors& vectors)
		{
			Check check;
			if (!vectors.loaded)
			{
				check.require(false, "vectors.json: " + vectors.error);
				return check;
			}
			const JsonValue* clock = arrayField(vectors.root, "clock");
			if (!clock)
			{
				check.require(false, "clock array missing in vectors.json");
				return check;
			}
			check.eqInt(static_cast<std::int64_t>(clock->array.size()), 5, "clock vector count");
			for (std::size_t i = 0; i < clock->array.size(); ++i)
			{
				const JsonValue& vector = clock->array[i];
				double rawMs = 0.0, scale = 0.0, worldAdvanceMs = 0.0;
				bool paused = false;
				const std::string label = "clock[" + std::to_string(i) + "] ";
				if (!numberField(vector, "raw", rawMs) || !numberField(vector, "scale", scale)
					|| !numberField(vector, "worldAdvance", worldAdvanceMs) || !boolField(vector, "paused", paused))
				{
					check.fail(label + "malformed vector");
					continue;
				}
				const GL_FRAME::Ns nowNs = static_cast<GL_FRAME::Ns>(std::llround(rawMs * 1.0e6));
				GL_FRAME::ClockInput input = sampleInput(nowNs, scale);
				input.paused = paused;
				const GL_FRAME::FrameTime time = GL_FRAME::deriveTime(input, previousState(0, 0.0, false));
				check.near(time.worldTime, worldAdvanceMs / 1000.0, 1e-9, label + "worldTime");
				check.eqBool(time.paused, paused, label + "paused");
				check.eqBool(time.reset, false, label + "reset");
				check.eqBool(time.anomaly, false, label + "anomaly");
				check.eqInt(time.rawElapsed, nowNs, label + "rawElapsed");
				if (paused)
				{
					check.near(time.gameDt, 0.0, 0.0, label + "gameDt");
					check.eqBool(time.clamped, false, label + "clamped");
				}
				else
				{
					const double rawSeconds = rawMs / 1000.0;
					const double expectedDt = rawSeconds > 0.25 ? 0.25 : rawSeconds;
					check.near(time.gameDt, expectedDt, 1e-12, label + "gameDt");
					check.eqBool(time.clamped, rawSeconds > 0.25, label + "clamped");
					check.near(time.worldTime, expectedDt * scale, 1e-9, label + "worldTimeByDt");
				}
			}
			return check;
		}

		Check checkFirstFrame()
		{
			Check check;
			GL_FRAME::ClockState none; // no previous sample
			GL_FRAME::ClockInput input = sampleInput(400000000, 1.0);
			GL_FRAME::FrameTime time = GL_FRAME::deriveTime(input, none);
			check.eqBool(time.reset, true, "scale1 reset");
			check.eqBool(time.anomaly, false, "scale1 anomaly");
			check.eqBool(time.clamped, false, "scale1 clamped");
			check.eqBool(time.paused, false, "scale1 paused");
			check.eqInt(time.rawElapsed, 0, "scale1 rawElapsed");
			check.near(time.gameDt, 1.0 / 60.0, 1e-12, "scale1 gameDt");
			check.near(time.worldTime, 1.0 / 60.0, 1e-12, "scale1 worldTime");
			check.eqInt(time.tick, 1, "scale1 tick");
			check.near(time.sampleTime, 1.0 / 60.0, 1e-12, "scale1 sampleTime");

			input.timeScale = 2.0;
			time = GL_FRAME::deriveTime(input, none);
			check.eqBool(time.reset, true, "scale2 reset");
			check.eqInt(time.rawElapsed, 0, "scale2 rawElapsed");
			check.near(time.gameDt, 1.0 / 60.0, 1e-12, "scale2 gameDt");
			check.near(time.worldTime, 2.0 / 60.0, 1e-12, "scale2 worldTime");
			check.eqInt(time.tick, 2, "scale2 tick");
			check.near(time.sampleTime, 2.0 / 60.0, 1e-12, "scale2 sampleTime");

			// No sample at all: one fallback step at the previous world time.
			GL_FRAME::ClockInput unsampled{};
			unsampled.hasSample = false;
			unsampled.timeScale = 3.0;
			const GL_FRAME::ClockState previous = previousState(100000000, 0.5, false);
			time = GL_FRAME::deriveTime(unsampled, previous);
			check.eqBool(time.reset, true, "nosample reset");
			check.eqInt(time.rawElapsed, 0, "nosample rawElapsed");
			check.near(time.gameDt, 1.0 / 60.0, 1e-12, "nosample gameDt");
			check.near(time.worldTime, 0.5 + 3.0 / 60.0, 1e-12, "nosample worldTime");
			check.eqInt(time.tick, 33, "nosample tick");
			check.near(time.sampleTime, 0.55, 1e-9, "nosample sampleTime");
			return check;
		}

		Check checkClamp025()
		{
			Check check;
			const GL_FRAME::ClockState previous = previousState(1000000000, 1.0, false);
			GL_FRAME::ClockInput input = sampleInput(1400000000, 1.0);
			GL_FRAME::FrameTime time = GL_FRAME::deriveTime(input, previous);
			check.eqBool(time.clamped, true, "raw400 clamped");
			check.eqBool(time.anomaly, false, "raw400 anomaly");
			check.eqBool(time.reset, false, "raw400 reset");
			check.near(time.gameDt, 0.25, 0.0, "raw400 gameDt");
			check.near(time.worldTime, 1.25, 1e-12, "raw400 worldTime");
			check.eqInt(time.rawElapsed, 400000000, "raw400 rawElapsed");
			check.eqInt(time.tick, 75, "raw400 tick");
			check.near(time.sampleTime, 75.0 / 60.0, 1e-12, "raw400 sampleTime");

			// Exactly the 0.25 s budget is accepted without clamping.
			input.nowNs = 1250000000;
			time = GL_FRAME::deriveTime(input, previous);
			check.eqBool(time.clamped, false, "raw250 clamped");
			check.near(time.gameDt, 0.25, 1e-15, "raw250 gameDt");
			check.near(time.worldTime, 1.25, 1e-12, "raw250 worldTime");
			check.eqInt(time.rawElapsed, 250000000, "raw250 rawElapsed");
			check.eqInt(time.tick, 75, "raw250 tick");

			// One nanosecond past the budget clamps the step to 0.25 s.
			input.nowNs = 1250000001;
			time = GL_FRAME::deriveTime(input, previous);
			check.eqBool(time.clamped, true, "raw250+1ns clamped");
			check.near(time.gameDt, 0.25, 0.0, "raw250+1ns gameDt");
			check.near(time.worldTime, 1.25, 1e-12, "raw250+1ns worldTime");
			check.eqInt(time.rawElapsed, 250000001, "raw250+1ns rawElapsed");
			return check;
		}

		Check checkScaleZero()
		{
			Check check;
			const GL_FRAME::ClockState previous = previousState(0, 0.5, false);
			GL_FRAME::ClockInput input = sampleInput(16000000, 0.0);
			GL_FRAME::FrameTime time = GL_FRAME::deriveTime(input, previous);
			check.eqBool(time.reset, false, "scale0 reset");
			check.eqBool(time.anomaly, false, "scale0 anomaly");
			check.eqBool(time.clamped, false, "scale0 clamped");
			check.eqInt(time.rawElapsed, 16000000, "scale0 rawElapsed");
			check.near(time.gameDt, 0.016, 1e-15, "scale0 gameDt");
			check.near(time.worldTime, 0.5, 1e-15, "scale0 worldTime");
			check.eqInt(time.tick, 30, "scale0 tick");
			check.near(time.sampleTime, 0.5, 1e-12, "scale0 sampleTime");

			// Non-finite time scales are treated as zero: real time is still
			// measured but the world does not advance and stays finite.
			const double invalidScales[] = {
				std::numeric_limits<double>::quiet_NaN(),
				std::numeric_limits<double>::infinity(),
				-std::numeric_limits<double>::infinity(),
			};
			const char* labels[] = { "scaleNaN", "scaleInf", "scaleNegInf" };
			for (int i = 0; i < 3; ++i)
			{
				input = sampleInput(16000000, invalidScales[i]);
				time = GL_FRAME::deriveTime(input, previous);
				const std::string label = labels[i];
				check.eqBool(time.anomaly, false, label + " anomaly");
				check.near(time.gameDt, 0.016, 1e-15, label + " gameDt");
				check.near(time.worldTime, 0.5, 1e-15, label + " worldTime");
				check.require(std::isfinite(time.worldTime), label + " finite worldTime");
				check.eqInt(time.tick, 30, label + " tick");
				check.near(time.sampleTime, 0.5, 1e-12, label + " sampleTime");
			}
			return check;
		}

		Check checkPauseResume()
		{
			Check check;
			const GL_FRAME::ClockState before = previousState(0, 0.0, false);
			GL_FRAME::ClockInput pausedInput = sampleInput(400000000, 1.0);
			pausedInput.paused = true;
			GL_FRAME::FrameTime time = GL_FRAME::deriveTime(pausedInput, before);
			check.eqBool(time.paused, true, "paused flag");
			check.near(time.gameDt, 0.0, 0.0, "paused gameDt");
			check.near(time.worldTime, 0.0, 0.0, "paused worldTime");
			check.eqInt(time.rawElapsed, 400000000, "paused rawElapsed");
			check.eqBool(time.reset, false, "paused reset");
			check.eqBool(time.clamped, false, "paused clamped");
			check.eqBool(time.anomaly, false, "paused anomaly");
			check.eqInt(time.tick, 0, "paused tick");

			const GL_FRAME::ClockState afterPause = GL_FRAME::commitClockState(pausedInput, before, time);
			check.eqBool(afterPause.hasPrevious, true, "committed paused hasPrevious");
			check.eqInt(afterPause.previousSampleNs, 400000000, "committed paused previousSampleNs");
			check.near(afterPause.worldTime, 0.0, 0.0, "committed paused worldTime");
			check.eqBool(afterPause.paused, true, "committed paused flag");

			// Resume: one fallback step; the 400 ms pause is not simulated.
			GL_FRAME::ClockInput resumeInput = sampleInput(416000000, 1.0);
			GL_FRAME::FrameTime resumed = GL_FRAME::deriveTime(resumeInput, afterPause);
			check.eqBool(resumed.reset, true, "resume reset");
			check.eqInt(resumed.rawElapsed, 0, "resume rawElapsed");
			check.eqBool(resumed.clamped, false, "resume clamped");
			check.eqBool(resumed.anomaly, false, "resume anomaly");
			check.eqBool(resumed.paused, false, "resume paused flag");
			check.near(resumed.gameDt, 1.0 / 60.0, 1e-12, "resume gameDt");
			check.near(resumed.worldTime, 1.0 / 60.0, 1e-12, "resume worldTime");
			check.eqInt(resumed.tick, 1, "resume tick");

			// The frame after resume advances normally from the new origin.
			const GL_FRAME::ClockState afterResume = GL_FRAME::commitClockState(resumeInput, afterPause, resumed);
			GL_FRAME::ClockInput nextInput = sampleInput(432000000, 1.0);
			const GL_FRAME::FrameTime next = GL_FRAME::deriveTime(nextInput, afterResume);
			check.eqBool(next.reset, false, "post-resume reset");
			check.eqInt(next.rawElapsed, 16000000, "post-resume rawElapsed");
			check.near(next.gameDt, 0.016, 1e-15, "post-resume gameDt");
			check.near(next.worldTime, 1.0 / 60.0 + 0.016, 1e-12, "post-resume worldTime");
			check.eqInt(next.tick, 2, "post-resume tick");
			check.near(next.sampleTime, 2.0 / 60.0, 1e-12, "post-resume sampleTime");
			return check;
		}

		Check checkNegativeAnomaly()
		{
			Check check;
			const GL_FRAME::ClockState previous = previousState(400000000, 0.25, false);
			GL_FRAME::ClockInput input = sampleInput(300000000, 1.0);
			GL_FRAME::FrameTime time = GL_FRAME::deriveTime(input, previous);
			check.eqBool(time.anomaly, true, "negative anomaly flag");
			check.eqBool(time.reset, false, "negative reset");
			check.eqBool(time.clamped, false, "negative clamped");
			check.eqInt(time.rawElapsed, -100000000, "negative rawElapsed");
			check.near(time.gameDt, 1.0 / 60.0, 1e-12, "negative gameDt fallback");
			check.near(time.worldTime, 0.25 + 1.0 / 60.0, 1e-12, "negative worldTime");
			check.eqInt(time.tick, 16, "negative tick");

			// Fallback dt is still scaled by timeScale.
			input.timeScale = 2.0;
			time = GL_FRAME::deriveTime(input, previous);
			check.eqBool(time.anomaly, true, "negative scale2 anomaly");
			check.near(time.gameDt, 1.0 / 60.0, 1e-12, "negative scale2 gameDt");
			check.near(time.worldTime, 0.25 + 2.0 / 60.0, 1e-12, "negative scale2 worldTime");
			check.eqInt(time.tick, 17, "negative scale2 tick");

			// Nanosecond counter overflow is treated like a non-finite raw delta.
			const std::int64_t maxNs = std::numeric_limits<std::int64_t>::max();
			const GL_FRAME::ClockState overflowPrevious = previousState(maxNs - 10, 0.0, false);
			GL_FRAME::ClockInput overflowInput = sampleInput(maxNs, 1.0);
			time = GL_FRAME::deriveTime(overflowInput, overflowPrevious);
			check.eqBool(time.anomaly, true, "overflow anomaly flag");
			check.eqInt(time.rawElapsed, 0, "overflow rawElapsed");
			check.eqBool(time.reset, false, "overflow reset");
			check.near(time.gameDt, 1.0 / 60.0, 1e-12, "overflow gameDt fallback");
			check.near(time.worldTime, 1.0 / 60.0, 1e-12, "overflow worldTime");
			return check;
		}

		Check checkTickReverse()
		{
			Check check;
			// Forward from a non-zero origin: originTick + round((5.1 - 5.0) * 60).
			{
				const GL_FRAME::ClockState previous = previousState(0, 5.0, false);
				GL_FRAME::ClockInput input = sampleInput(100000000, 1.0);
				input.originSeconds = 5.0;
				input.originTick = 100;
				const GL_FRAME::FrameTime time = GL_FRAME::deriveTime(input, previous);
				check.near(time.worldTime, 5.1, 1e-12, "origin fwd worldTime");
				check.eqInt(time.tick, 106, "origin fwd tick");
				check.near(time.sampleTime, 106.0 / 60.0, 1e-12, "origin fwd sampleTime");
			}
			// Reverse with a non-zero origin at an exact half-tick boundary:
			// worldTime 0.25 -> 0.125, origin 0.25 / tick 10 -> tick 2.
			{
				const GL_FRAME::ClockState previous = previousState(0, 0.25, false);
				GL_FRAME::ClockInput input = sampleInput(125000000, -1.0);
				input.originSeconds = 0.25;
				input.originTick = 10;
				GL_FRAME::FrameTime time = GL_FRAME::deriveTime(input, previous);
				check.eqBool(time.reset, false, "reverse reset");
				check.near(time.gameDt, 0.125, 1e-15, "reverse gameDt");
				check.near(time.worldTime, 0.125, 1e-15, "reverse worldTime");
				check.eqInt(time.tick, 2, "reverse tick");
				check.near(time.sampleTime, 2.0 / 60.0, 1e-12, "reverse sampleTime");

				// 124 ms: 0.126, delta -0.124 -> 7.44 ticks -> 7 steps back -> tick 3.
				input.nowNs = 124000000;
				time = GL_FRAME::deriveTime(input, previous);
				check.near(time.worldTime, 0.126, 1e-12, "reverse below worldTime");
				check.eqInt(time.tick, 3, "reverse below tick");
			}
			// Reverse never yields a negative tick: originTick 3 minus 6 steps -> 0.
			{
				const GL_FRAME::ClockState previous = previousState(0, 10.0, false);
				GL_FRAME::ClockInput input = sampleInput(100000000, -1.0);
				input.originSeconds = 10.0;
				input.originTick = 3;
				const GL_FRAME::FrameTime time = GL_FRAME::deriveTime(input, previous);
				check.near(time.worldTime, 9.9, 1e-12, "reverse clamp worldTime");
				check.eqInt(time.tick, 0, "reverse clamp tick");
				check.near(time.sampleTime, 0.0, 1e-12, "reverse clamp sampleTime");
			}
			// worldTime itself is clamped at zero under a negative timeScale.
			{
				const GL_FRAME::ClockState previous = previousState(0, 0.0, false);
				GL_FRAME::ClockInput input = sampleInput(25000000, -1.0);
				input.originSeconds = 0.0;
				input.originTick = 5;
				const GL_FRAME::FrameTime time = GL_FRAME::deriveTime(input, previous);
				check.near(time.worldTime, 0.0, 0.0, "reverse zero worldTime");
				check.eqInt(time.tick, 5, "reverse zero tick");
				check.near(time.sampleTime, 5.0 / 60.0, 1e-12, "reverse zero sampleTime");
			}
			// Half-tick boundaries round up on the forward path:
			// 0.125 s -> 7.5 -> tick 8; 0.025 s -> 1.5 -> tick 2; 0.124 s -> 7.44 -> 7.
			{
				const GL_FRAME::ClockState previous = previousState(0, 0.0, false);
				GL_FRAME::ClockInput input = sampleInput(125000000, 1.0);
				GL_FRAME::FrameTime time = GL_FRAME::deriveTime(input, previous);
				check.near(time.worldTime, 0.125, 1e-15, "half fwd worldTime");
				check.eqInt(time.tick, 8, "half fwd 7.5 tick");
				check.near(time.sampleTime, 8.0 / 60.0, 1e-12, "half fwd 7.5 sampleTime");

				input.nowNs = 25000000;
				time = GL_FRAME::deriveTime(input, previous);
				check.near(time.worldTime, 0.025, 1e-15, "half fwd 1.5 worldTime");
				check.eqInt(time.tick, 2, "half fwd 1.5 tick");
				check.near(time.sampleTime, 2.0 / 60.0, 1e-12, "half fwd 1.5 sampleTime");

				input.nowNs = 124000000;
				time = GL_FRAME::deriveTime(input, previous);
				check.eqInt(time.tick, 7, "below half fwd tick");
			}
			return check;
		}

		Check checkFixedVerificationClock()
		{
			Check check;
			const double scales[] = { 1.0, 2.0 };
			for (int s = 0; s < 2; ++s)
			{
				const double scale = scales[s];
				const std::string label = scale == 1.0 ? "scale1 " : "scale2 ";
				GL_FRAME::ClockState previous;
				for (int frame = 1; frame <= 8; ++frame)
				{
					GL_FRAME::ClockInput input{};
					input.hasSample = true;
					input.nowNs = static_cast<GL_FRAME::Ns>(frame) * 1000000;
					input.timeScale = scale;
					input.hasVerificationFrame = true;
					input.verificationFrame = frame;
					input.verificationStepSeconds = 1.0 / 60.0;
					const GL_FRAME::FrameTime time = GL_FRAME::deriveTime(input, previous);
					const std::string at = label + "frame" + std::to_string(frame) + " ";
					check.near(time.gameDt, 1.0 / 60.0, 1e-12, at + "gameDt");
					check.near(time.worldTime, static_cast<double>(frame) * scale / 60.0, 1e-12, at + "worldTime");
					check.eqInt(time.tick, static_cast<std::int64_t>(frame) * static_cast<std::int64_t>(scale), at + "tick");
					check.eqBool(time.reset, frame == 1, at + "reset");
					check.eqBool(time.anomaly, false, at + "anomaly");
					check.eqBool(time.clamped, false, at + "clamped");
					check.eqBool(time.paused, false, at + "paused");
					check.near(time.sampleTime, static_cast<double>(frame) * scale / 60.0, 1e-12, at + "sampleTime");
					check.eqInt(time.rawElapsed, frame == 1 ? 0 : 1000000, at + "rawElapsed");
					previous = GL_FRAME::commitClockState(input, previous, time);
				}
			}
			return check;
		}

		bool gActive = false;
		bool gCheckPassed = true;
		bool gCheckPrinted = false;
		std::string gCase;
		bool gSmooth = false;
		std::string gOutcome = "impact";

		void runT04(const Vectors& vectors)
		{
			bool caseOk = true;
			std::cout << vectorsLine(vectors) << '\n';
			if (!vectors.loaded)
			{
				Check failed;
				failed.require(false, "vectors.json: " + vectors.error);
				const char* subs[] = { "vectors", "first-frame", "clamp-025", "scale-zero",
					"pause-resume", "negative-anomaly", "tick-reverse", "fixed-verification-clock" };
				for (const char* sub : subs) recordCheck("T04", caseOk, sub, failed);
			}
			else
			{
				recordCheck("T04", caseOk, "vectors", checkClockVectors(vectors));
				recordCheck("T04", caseOk, "first-frame", checkFirstFrame());
				recordCheck("T04", caseOk, "clamp-025", checkClamp025());
				recordCheck("T04", caseOk, "scale-zero", checkScaleZero());
				recordCheck("T04", caseOk, "pause-resume", checkPauseResume());
				recordCheck("T04", caseOk, "negative-anomaly", checkNegativeAnomaly());
				recordCheck("T04", caseOk, "tick-reverse", checkTickReverse());
				recordCheck("T04", caseOk, "fixed-verification-clock", checkFixedVerificationClock());
			}
			gCheckPassed = caseOk;
		}

		// ------------------------------------------------------------------
		// T05: fixed-step sampling and the VfxSession advance paths.
		// ------------------------------------------------------------------
		Check checkInterpolation47ms(const Vectors& vectors)
		{
			Check check;
			if (!vectors.loaded)
			{
				check.require(false, "vectors.json: " + vectors.error);
				return check;
			}
			const JsonValue* interpolation = objectField(vectors.root, "interpolation");
			if (!interpolation)
			{
				check.require(false, "interpolation object missing in vectors.json");
				return check;
			}
			double fixedStepMs = 0.0, elapsedMs = 0.0, completedStepsValue = 0.0, remainderMs = 0.0;
			double expectedAlpha = 0.0, expectedSampleMs = 0.0;
			if (!numberField(*interpolation, "fixedStep", fixedStepMs) || !numberField(*interpolation, "elapsed", elapsedMs)
				|| !numberField(*interpolation, "completedSteps", completedStepsValue)
				|| !numberField(*interpolation, "remainder", remainderMs)
				|| !numberField(*interpolation, "alpha", expectedAlpha)
				|| !numberField(*interpolation, "sampleTime", expectedSampleMs))
			{
				check.require(false, "interpolation object is missing a field");
				return check;
			}
			const std::int64_t expectedSteps = static_cast<std::int64_t>(std::llround(completedStepsValue));
			GL_FRAME::FixedStepConfig config;
			config.fixedStepSeconds = fixedStepMs / 1000.0;
			config.maxSteps = 8;
			GL_FRAME::FixedStepState state;
			const GL_FRAME::FixedStepResult result = GL_FRAME::advanceFixedStep(config, state, elapsedMs / 1000.0);
			check.eqBool(result.needsResync, false, "47ms needsResync");
			check.eqInt(result.steps, expectedSteps, "47ms steps");
			check.eqInt(state.completedSteps, expectedSteps, "47ms completedSteps");
			check.eqBool(state.started, true, "47ms started");
			check.near(result.remainder, remainderMs / 1000.0, 1e-12, "47ms remainder");
			check.near(state.accumulator, remainderMs / 1000.0, 1e-12, "47ms accumulator");
			check.near(result.alpha, expectedAlpha, 1e-9, "47ms alpha");
			check.near(result.sampleTime, expectedSampleMs / 1000.0, 1e-9, "47ms sampleTime");
			check.near(result.previousTime, static_cast<double>(expectedSteps - 1) * config.fixedStepSeconds, 1e-12, "47ms previousTime");
			check.near(result.currentTime, static_cast<double>(expectedSteps) * config.fixedStepSeconds, 1e-12, "47ms currentTime");
			return check;
		}

		// Rates fixture: 60/120/144/200/240 Hz sampled for one second. The
		// fixture's newTicks/sameTick counts describe tick changes between
		// adjacent accepted samples at i / hz, which is exactly the derived
		// clock path (deriveTime with integer-nanosecond samples, tick is
		// always derived from worldTime). The fixed-step accumulator is covered
		// by the 47 ms interpolation vector and the resync-limit subcheck.
		Check checkRates(const Vectors& vectors)
		{
			Check check;
			if (!vectors.loaded)
			{
				check.require(false, "vectors.json: " + vectors.error);
				return check;
			}
			const JsonValue* rates = arrayField(vectors.root, "rates");
			if (!rates)
			{
				check.require(false, "rates array missing in vectors.json");
				return check;
			}
			check.eqInt(static_cast<std::int64_t>(rates->array.size()), 5, "rate vector count");
			std::set<int> seenHz;
			for (std::size_t r = 0; r < rates->array.size(); ++r)
			{
				const JsonValue& vector = rates->array[r];
				double hzValue = 0.0, intervalsValue = 0.0, expectedNewValue = 0.0, expectedSameValue = 0.0;
				if (!numberField(vector, "hz", hzValue) || !numberField(vector, "intervals", intervalsValue)
					|| !numberField(vector, "newTicks", expectedNewValue) || !numberField(vector, "sameTick", expectedSameValue))
				{
					check.fail("rates[" + std::to_string(r) + "] malformed");
					continue;
				}
				const int hz = static_cast<int>(std::llround(hzValue));
				const int intervals = static_cast<int>(std::llround(intervalsValue));
				const int expectedNew = static_cast<int>(std::llround(expectedNewValue));
				const int expectedSame = static_cast<int>(std::llround(expectedSameValue));
				const std::string label = "rates[" + std::to_string(hz) + "Hz] ";
				seenHz.insert(hz);
				GL_FRAME::ClockState previous = previousState(0, 0.0, false);
				std::int64_t previousTick = 0;
				int newTicks = 0;
				int sameTick = 0;
				bool ok = true;
				for (int i = 1; i <= intervals; ++i)
				{
					const GL_FRAME::Ns nowNs = static_cast<GL_FRAME::Ns>(
						(static_cast<double>(i) * 1.0e9) / static_cast<double>(hz));
					const GL_FRAME::ClockInput input = sampleInput(nowNs, 1.0);
					const GL_FRAME::FrameTime time = GL_FRAME::deriveTime(input, previous);
					if (!std::isfinite(time.worldTime) || time.anomaly || time.clamped || time.reset) ok = false;
					if (time.tick != previousTick) ++newTicks;
					else ++sameTick;
					previousTick = time.tick;
					previous = GL_FRAME::commitClockState(input, previous, time);
				}
				check.eqBool(ok, true, label + " clean samples");
				check.eqInt(newTicks, expectedNew, label + " newTicks");
				check.eqInt(sameTick, expectedSame, label + " sameTick");
			}
			check.require(seenHz.count(60) && seenHz.count(120) && seenHz.count(144) && seenHz.count(200) && seenHz.count(240),
				"rates must cover 60/120/144/200/240 Hz");
			return check;
		}

		Check checkTick240(const Vectors& vectors)
		{
			Check check;
			if (!vectors.loaded)
			{
				check.require(false, "vectors.json: " + vectors.error);
				return check;
			}
			const JsonValue* tick240 = arrayField(vectors.root, "tick240");
			if (!tick240)
			{
				check.require(false, "tick240 array missing in vectors.json");
				return check;
			}
			check.eqInt(static_cast<std::int64_t>(tick240->array.size()), 9, "tick240 sample count");
			for (std::size_t i = 0; i < tick240->array.size(); ++i)
			{
				if (tick240->array[i].kind != JsonValue::Kind::Number)
				{
					check.fail("tick240[" + std::to_string(i) + "] is not a number");
					continue;
				}
				const std::int64_t expected = static_cast<std::int64_t>(std::llround(tick240->array[i].number));
				// Exact-tick evaluation: verification frame 1 with step = i/240 s
				// yields worldTime == i/240 without accumulation rounding.
				const double worldTime = static_cast<double>(i) / 240.0;
				GL_FRAME::ClockInput input{};
				input.hasSample = true;
				input.nowNs = 1000;
				input.hasVerificationFrame = true;
				input.verificationFrame = 1;
				input.verificationStepSeconds = worldTime;
				input.timeScale = 1.0;
				GL_FRAME::ClockState none;
				const GL_FRAME::FrameTime time = GL_FRAME::deriveTime(input, none);
				check.near(time.worldTime, worldTime, 1e-15, "tick240[" + std::to_string(i) + "] worldTime");
				check.eqInt(time.tick, expected, "tick240[" + std::to_string(i) + "] tick");
			}
			return check;
		}

		// Test recipe: a short ribbon + core so emission, drain and retirement
		// all happen within a few dozen ticks. lifeTicks 6 retires the residual
		// trail shortly after the stop tick.
		std::shared_ptr<const GL_VFX::EffectRecipe> buildTestRecipe(std::string& error)
		{
			static const char* kRecipeText =
				"[effect]\n"
				"version=1\n"
				"id=frame-time-test\n"
				"intensity=2.0\n"
				"\n"
				"[curves]\n"
				"color=0,1,0.95,0.85|0.5,1,0.6,0.2|1,0.2,0.05,0\n"
				"radiance=0,1|0.5,0.6|1,0\n"
				"width=0,1|0.5,0.8|1,0\n"
				"\n"
				"[core]\n"
				"diameter=3\n"
				"minPixels=2\n"
				"maxPixels=0\n"
				"\n"
				"[ribbon]\n"
				"lifeTicks=6\n"
				"maxPoints=16\n"
				"width=1.5\n"
				"minPixels=1\n"
				"outerWidth=0\n"
				"outerGain=0\n"
				"noise=0\n";
			const GL_VFX::Result<GL_VFX::EffectRecipe> parsed = GL_VFX::parseRecipe(kRecipeText);
			if (!parsed)
			{
				error = parsed.error.toString();
				return nullptr;
			}
			return std::make_shared<GL_VFX::EffectRecipe>(parsed.value);
		}

		struct EventKey
		{
			int kind{ 0 };
			GL_VFX::Tick tick{ 0 };
			int reason{ 0 };
			std::uint32_t slot{ 0 };
			std::uint32_t slotGeneration{ 0 };

			bool operator==(const EventKey& other) const
			{
				return kind == other.kind && tick == other.tick && reason == other.reason
					&& slot == other.slot && slotGeneration == other.slotGeneration;
			}
		};

		EventKey eventKey(const GL_VFX::EffectEvent& event)
		{
			EventKey key;
			key.kind = static_cast<int>(event.kind);
			key.tick = event.tick;
			key.reason = static_cast<int>(event.reason);
			key.slot = event.id.slot;
			key.slotGeneration = event.id.slotGeneration;
			return key;
		}

		std::vector<EventKey> eventKeys(const std::vector<GL_VFX::EffectEvent>& events)
		{
			std::vector<EventKey> keys;
			keys.reserve(events.size());
			for (const GL_VFX::EffectEvent& event : events) keys.push_back(eventKey(event));
			return keys;
		}

		bool sameEvents(const std::vector<EventKey>& a, const std::vector<EventKey>& b)
		{
			return a == b;
		}

		std::vector<EventKey> prefixUpTo(const std::vector<EventKey>& keys, GL_VFX::Tick tick)
		{
			std::vector<EventKey> out;
			for (const EventKey& key : keys)
			{
				if (key.tick <= tick) out.push_back(key);
			}
			return out;
		}

		std::string eventsText(const std::vector<EventKey>& keys)
		{
			std::ostringstream out;
			out << '[';
			for (std::size_t i = 0; i < keys.size(); ++i)
			{
				if (i != 0) out << ',';
				const char* kind = keys[i].kind == 0 ? "Spawned" : (keys[i].kind == 1 ? "EmissionStopped" : "Retired");
				out << kind << '@' << keys[i].tick << '/' << keys[i].slot << ':' << keys[i].slotGeneration;
			}
			out << ']';
			return out.str();
		}

		// Deterministic test source for the session advance checks. It spawns
		// one effect at tick 0, emits samples through tick 9 (the stop tick; the
		// drain is requested after that step, so the effect is still active and
		// must receive a sample at tick 9), requests a drain stop at tick 9 and
		// records every event it is notified of. seekStart is tick 0 so a seek
		// replays the whole history.
		class TestEjectionProvider : public SourceProvider
		{
		public:
			static constexpr GL_VFX::Tick kStopTick = 9;

			explicit TestEjectionProvider(std::shared_ptr<const GL_VFX::EffectRecipe> recipe)
				: mRecipe(std::move(recipe)) {}

			std::vector<GL_VFX::EffectDesc> spawnsAt(GL_VFX::Tick tick) override
			{
				std::vector<GL_VFX::EffectDesc> spawns;
				if (tick != 0 || mSpawned || !mRecipe) return spawns;
				mSpawned = true;
				GL_VFX::EffectDesc desc;
				desc.recipe = mRecipe;
				desc.seed = 2468;
				desc.startTick = 0;
				desc.emitterKey = "frame-time:eject";
				spawns.push_back(std::move(desc));
				return spawns;
			}

			GL_VFX::Result<std::vector<GL_VFX::SourceFrame>> sourcesAt(GL_VFX::Tick tick) override
			{
				std::vector<GL_VFX::SourceFrame> frames;
				if (mId.valid() && tick <= kStopTick)
				{
					GL_VFX::SourceFrame frame;
					frame.id = mId;
					frame.sample.tick = tick;
					frame.sample.worldPosition = GL_VFX::Vec3(0.5 + 0.25 * static_cast<double>(tick), 1.0, 0.0);
					frame.sample.velocity = GL_VFX::Vec3(15.0, 0.0, 0.0);
					frame.sample.arcLength = 0.5 + 0.25 * static_cast<double>(tick);
					frame.sample.segmentId = 1;
					frame.emitScale = 1.0f;
					frame.radianceScale = 1.0f;
					frames.push_back(frame);
				}
				return GL_VFX::Result<std::vector<GL_VFX::SourceFrame>>::success(std::move(frames));
			}

			void onEffectSpawned(const GL_VFX::EffectId& id, const GL_VFX::EffectDesc&) override
			{
				mId = id;
			}

			void onAfterStep(GL_VFX::Tick tick, std::vector<StopRequest>& stops) override
			{
				if (tick == kStopTick && mId.valid() && !mStopped)
				{
					StopRequest request;
					request.id = mId;
					request.mode = GL_VFX::StopMode::Drain;
					request.reason = GL_VFX::StopReason::Completed;
					stops.push_back(request);
					mStopped = true;
				}
			}

			void onEvents(const std::vector<GL_VFX::EffectEvent>& events) override
			{
				for (const GL_VFX::EffectEvent& event : events) mEvents.push_back(eventKey(event));
			}

			bool supportsSeek() const override { return true; }

			GL_VFX::Result<GL_VFX::Tick> seekStartTick(GL_VFX::Tick /*target*/) const override
			{
				return GL_VFX::Result<GL_VFX::Tick>::success(0);
			}

			void onSeekStart() override
			{
				mId = GL_VFX::EffectId{};
				mSpawned = false;
				mStopped = false;
				mEvents.clear();
				++mSeekStarts;
			}

			const std::vector<EventKey>& events() const { return mEvents; }
			int seekStarts() const { return mSeekStarts; }

		private:
			std::shared_ptr<const GL_VFX::EffectRecipe> mRecipe;
			GL_VFX::EffectId mId{};
			bool mSpawned{ false };
			bool mStopped{ false };
			int mSeekStarts{ 0 };
			std::vector<EventKey> mEvents;
		};

		PreparedVfx makePrepared(const std::shared_ptr<const GL_VFX::EffectRecipe>& recipe)
		{
			PreparedVfx prepared;
			if (recipe) prepared.recipes.push_back(recipe);
			prepared.fromScene = false;
			return prepared;
		}

		// Snapshot comparison for the advance paths. The session generation and
		// EffectId::sessionGeneration differ by construction after a seek (the
		// state is rebuilt in a new generation), so identity is compared by
		// slot/slotGeneration and all simulation state is compared field-wise.
		// Particle counts are compared; particle positions depend only on the
		// per-generation RNG stream and are covered by the VFX verification.
		bool sameWorld(const GL_VFX::WorldSnapshot& a, const GL_VFX::WorldSnapshot& b)
		{
			if (a.tick != b.tick || a.nextTick != b.nextTick || a.initialized != b.initialized) return false;
			if (a.bounds.valid != b.bounds.valid) return false;
			if (a.bounds.valid && !(a.bounds.min == b.bounds.min && a.bounds.max == b.bounds.max)) return false;
			const GL_VFX::WorldStats& sa = a.stats;
			const GL_VFX::WorldStats& sb = b.stats;
			if (sa.slotCapacity != sb.slotCapacity || sa.liveEffects != sb.liveEffects || sa.activeEffects != sb.activeEffects
				|| sa.emittingEffects != sb.emittingEffects || sa.drainingEffects != sb.drainingEffects
				|| sa.liveParticles != sb.liveParticles || sa.emittedParticles != sb.emittedParticles
				|| sa.droppedParticles != sb.droppedParticles || sa.retiredEffects != sb.retiredEffects
				|| sa.eventCount != sb.eventCount)
				return false;
			if (a.events.size() != b.events.size() || a.effects.size() != b.effects.size()) return false;
			for (std::size_t i = 0; i < a.effects.size(); ++i)
			{
				const GL_VFX::EffectSnapshot& ea = a.effects[i];
				const GL_VFX::EffectSnapshot& eb = b.effects[i];
				if (ea.id.slot != eb.id.slot || ea.id.slotGeneration != eb.id.slotGeneration) return false;
				if (ea.effectOrdinal != eb.effectOrdinal || ea.recipe.get() != eb.recipe.get()) return false;
				if (ea.emitterKey != eb.emitterKey || ea.startTick != eb.startTick || ea.stopTick != eb.stopTick) return false;
				if (ea.seed != eb.seed || ea.timeDomain != eb.timeDomain || ea.intensity != eb.intensity
					|| ea.spatialScale != eb.spatialScale)
					return false;
				if (ea.started != eb.started || ea.draining != eb.draining || ea.coreActive != eb.coreActive) return false;
				if (!(ea.corePosition == eb.corePosition) || ea.coreRadius != eb.coreRadius
					|| ea.coreAgeNormalized != eb.coreAgeNormalized || ea.coreEmitScale != eb.coreEmitScale
					|| ea.coreRadianceScale != eb.coreRadianceScale)
					return false;
				if (ea.hasSample != eb.hasSample || ea.sampleTick != eb.sampleTick
					|| !(ea.samplePosition == eb.samplePosition) || !(ea.sampleVelocity == eb.sampleVelocity))
					return false;
				if (ea.centerline.size() != eb.centerline.size() || ea.particles.size() != eb.particles.size()
					|| ea.emittedParticles != eb.emittedParticles || ea.droppedParticles != eb.droppedParticles)
					return false;
			}
			return true;
		}

		struct Baseline
		{
			bool ok{ false };
			std::string error;
			std::vector<EventKey> events;
			GL_VFX::WorldSnapshot snapshot;
		};

		// Reference straight-line run: fresh session (generation 1), fixed-step
		// advance from tick 0 through |target| with no seek.
		Baseline runBaseline(const std::shared_ptr<const GL_VFX::EffectRecipe>& recipe, GL_VFX::Tick target)
		{
			Baseline baseline;
			VfxSession session;
			TestEjectionProvider provider(recipe);
			session.adopt(makePrepared(recipe), 1);
			const GL_VFX::Result<void> advanced = session.advanceTo(target, provider);
			if (!advanced)
			{
				baseline.error = "advanceTo(" + std::to_string(target) + "): " + advanced.error.toString();
				return baseline;
			}
			baseline.ok = true;
			baseline.events = provider.events();
			baseline.snapshot = session.snapshot();
			return baseline;
		}

		Check checkAdvancePaths(const std::shared_ptr<const GL_VFX::EffectRecipe>& recipe, const std::string& recipeError)
		{
			Check check;
			if (!recipe)
			{
				check.require(false, "test recipe unavailable: " + recipeError);
				return check;
			}
			const Baseline b16 = runBaseline(recipe, 16);
			const Baseline b17 = runBaseline(recipe, 17);
			const Baseline b24 = runBaseline(recipe, 24);
			const Baseline b25 = runBaseline(recipe, 25);
			const Baseline b26 = runBaseline(recipe, 26);
			const Baseline* baselines[] = { &b16, &b17, &b24, &b25, &b26 };
			for (const Baseline* baseline : baselines)
			{
				if (!baseline->ok) check.fail("baseline failed: " + baseline->error);
			}
			if (!check.ok) return check;

			// Fixture sanity: Spawned@0, EmissionStopped@9, Retired@r <= 17.
			check.eqInt(static_cast<std::int64_t>(b26.events.size()), 3, "baseline events at 26 (spawn+stop+retire)");
			check.require(!b26.events.empty() && b26.events[0].kind == 0 && b26.events[0].tick == 0, "baseline first event is Spawned@0");
			check.require(b26.events.size() >= 2 && b26.events[1].kind == 1 && b26.events[1].tick == TestEjectionProvider::kStopTick,
				"baseline second event is EmissionStopped@9");
			check.require(b26.events.size() >= 3 && b26.events[2].kind == 2 && b26.events[2].tick <= 26, "baseline third event is Retired");
			check.eqBool(sameEvents(prefixUpTo(b26.events, 16), b16.events), true, "baseline prefix 16");
			check.eqBool(sameEvents(prefixUpTo(b26.events, 17), b17.events), true, "baseline prefix 17");
			check.eqBool(sameEvents(prefixUpTo(b26.events, 24), b24.events), true, "baseline prefix 24");
			check.eqBool(sameEvents(prefixUpTo(b26.events, 25), b25.events), true, "baseline prefix 25");
			check.eqInt(b26.snapshot.tick, 26, "baseline snapshot tick");
			check.eqInt(b26.snapshot.nextTick, 27, "baseline snapshot nextTick");
			check.eqInt(static_cast<std::int64_t>(b16.events.size()), 3, "baseline retired before tick 16");

			VfxSession session;
			TestEjectionProvider provider(recipe);
			session.adopt(makePrepared(recipe), 1);

			auto advance = [&](GL_VFX::Tick target, const std::string& label) -> bool
			{
				const GL_VFX::Result<void> result = session.advanceTo(target, provider);
				if (!result)
				{
					check.fail(label + " advanceTo(" + std::to_string(target) + ") failed: " + result.error.toString());
					return false;
				}
				return true;
			};
			auto expectState = [&](GL_VFX::Tick target, const Baseline& baseline, std::uint64_t expectedGeneration,
				int expectedSeekStarts, const std::string& label)
			{
				check.eqInt(session.currentTick(), target, label + " currentTick");
				check.eqInt(static_cast<std::int64_t>(session.generation()), static_cast<std::int64_t>(expectedGeneration),
					label + " generation");
				check.eqInt(provider.seekStarts(), expectedSeekStarts, label + " seekStarts");
				if (!sameEvents(provider.events(), baseline.events))
					check.fail(label + " events actual=" + eventsText(provider.events()) + " expected=" + eventsText(baseline.events));
				if (!sameWorld(session.snapshot(), baseline.snapshot))
					check.fail(label + " snapshot differs from baseline tick=" + std::to_string(target));
			};

			// Adopt -> first advance to 17 (17 stepped ticks, generation 1).
			if (advance(17, "advance")) expectState(17, b17, 1, 0, "advance 0->17");

			// 17 -> 17: same tick is a no-op (no replay, no event, no state change).
			{
				const std::size_t eventsBefore = provider.events().size();
				const GL_VFX::WorldSnapshot snapshotBefore = session.snapshot();
				const int seeksBefore = provider.seekStarts();
				if (advance(17, "noop"))
				{
					check.eqInt(static_cast<std::int64_t>(session.generation()), 1, "noop 17->17 generation");
					check.eqInt(provider.seekStarts(), seeksBefore, "noop 17->17 seekStarts");
					check.eqInt(static_cast<std::int64_t>(provider.events().size()), static_cast<std::int64_t>(eventsBefore),
						"noop 17->17 event count");
					check.eqBool(sameWorld(session.snapshot(), snapshotBefore), true, "noop 17->17 snapshot unchanged");
				}
			}

			// 17 -> 25: exactly kMaxCatchUpTicks (8) steps, no seek.
			if (advance(25, "advance")) expectState(25, b25, 1, 0, "step 17->25");

			// 25 -> 17: backwards target rebuilds through seek (generation 2).
			if (advance(17, "advance")) expectState(17, b17, 2, 1, "seek 25->17");

			// 17 -> 26: jump of 9 ticks > kMaxCatchUpTicks (8) rebuilds (generation 3).
			if (advance(26, "advance")) expectState(26, b26, 3, 2, "seek 17->26");

			// 26 -> 16: backwards rebuild (generation 4).
			if (advance(16, "advance")) expectState(16, b16, 4, 3, "seek 26->16");

			// 16 -> 24: steps 17..24 on the rebuilt generation (8 ticks, no seek).
			if (advance(24, "advance")) expectState(24, b24, 4, 3, "step 16->24");

			// 24 -> 26: two more steps; end state equals the baseline at 26.
			if (advance(26, "advance")) expectState(26, b26, 4, 3, "step 24->26");

			check.eqInt(provider.seekStarts(), 3, "total seek rebuilds");
			return check;
		}

		Check checkSameTickNoReplay(const std::shared_ptr<const GL_VFX::EffectRecipe>& recipe, const std::string& recipeError)
		{
			Check check;
			if (!recipe)
			{
				check.require(false, "test recipe unavailable: " + recipeError);
				return check;
			}
			const Baseline b17 = runBaseline(recipe, 17);
			if (!b17.ok)
			{
				check.require(false, "baseline failed: " + b17.error);
				return check;
			}
			VfxSession session;
			TestEjectionProvider provider(recipe);
			session.adopt(makePrepared(recipe), 1);
			const GL_VFX::Result<void> first = session.advanceTo(9, provider);
			if (!first)
			{
				check.require(false, "advanceTo(9) failed: " + first.error.toString());
				return check;
			}
			const std::vector<EventKey> eventsAt9 = provider.events();
			check.eqInt(static_cast<std::int64_t>(eventsAt9.size()), 2, "events at tick 9 (Spawned+EmissionStopped)");
			check.require(eventsAt9.size() == 2 && eventsAt9[0].kind == 0 && eventsAt9[0].tick == 0
					&& eventsAt9[1].kind == 1 && eventsAt9[1].tick == 9,
				"tick 9 events actual=" + eventsText(eventsAt9));
			const GL_VFX::WorldSnapshot snapshotAt9 = session.snapshot();
			const std::int64_t generationBefore = static_cast<std::int64_t>(session.generation());
			const int seeksBefore = provider.seekStarts();
			const std::int64_t eventCountBefore = static_cast<std::int64_t>(snapshotAt9.stats.eventCount);

			// Re-advancing to the current tick must not step the world, replay
			// events or rebuild the session.
			const GL_VFX::Result<void> repeat = session.advanceTo(9, provider);
			check.eqBool(repeat.ok, true, "repeat advanceTo(9) ok");
			if (!repeat.ok) check.fail("repeat advanceTo(9): " + repeat.error.toString());
			check.eqInt(session.currentTick(), 9, "repeat currentTick");
			check.eqInt(static_cast<std::int64_t>(session.generation()), generationBefore, "repeat generation unchanged");
			check.eqInt(provider.seekStarts(), seeksBefore, "repeat no seek");
			check.eqBool(sameEvents(provider.events(), eventsAt9), true, "repeat events unchanged");
			check.eqBool(sameWorld(session.snapshot(), snapshotAt9), true, "repeat snapshot unchanged");
			check.eqInt(session.world().nextTick(), 10, "repeat nextTick stays 10");
			check.eqInt(static_cast<std::int64_t>(session.snapshot().stats.eventCount), eventCountBefore, "repeat eventCount unchanged");

			// Stepping on from 9 only appends the new events: at 17 the event
			// list equals the straight-line baseline (Spawned once, stop once,
			// Retired once) and the state matches the baseline snapshot.
			const GL_VFX::Result<void> later = session.advanceTo(17, provider);
			check.eqBool(later.ok, true, "advanceTo(17) ok");
			if (!later.ok) check.fail("advanceTo(17): " + later.error.toString());
			const std::vector<EventKey> eventsAt17 = provider.events();
			check.eqInt(static_cast<std::int64_t>(session.generation()), generationBefore, "17 generation unchanged (steps)");
			check.eqInt(provider.seekStarts(), seeksBefore, "17 no seek");
			check.eqBool(sameEvents(prefixUpTo(eventsAt17, 9), eventsAt9), true, "events through 9 unchanged");
			check.require(eventsAt17.size() == eventsAt9.size() + 1, "exactly one Retired event appended, events=" + eventsText(eventsAt17));
			check.eqBool(sameEvents(eventsAt17, b17.events), true, "events at 17 equal baseline " + eventsText(eventsAt17));
			check.eqBool(sameWorld(session.snapshot(), b17.snapshot), true, "snapshot at 17 equal baseline");
			return check;
		}

		Check checkResyncLimit()
		{
			Check check;
			GL_FRAME::FixedStepConfig config;
			config.fixedStepSeconds = 0.02;
			config.maxSteps = 8;

			// Exactly maxSteps (0.16 s at 20 ms) is accepted.
			{
				GL_FRAME::FixedStepState state;
				const GL_FRAME::FixedStepResult result = GL_FRAME::advanceFixedStep(config, state, 0.16);
				check.eqBool(result.needsResync, false, "8 steps needsResync");
				check.eqInt(result.steps, 8, "8 steps count");
				check.eqInt(state.completedSteps, 8, "8 steps completedSteps");
				check.eqBool(state.started, true, "8 steps started");
				check.near(result.remainder, 0.0, 1e-12, "8 steps remainder");
				check.near(state.accumulator, 0.0, 1e-12, "8 steps accumulator");
				check.near(result.alpha, 0.0, 1e-12, "8 steps alpha");
				check.near(result.previousTime, 0.14, 1e-12, "8 steps previousTime");
				check.near(result.currentTime, 0.16, 1e-12, "8 steps currentTime");
				check.near(result.sampleTime, 0.14, 1e-12, "8 steps sampleTime");
			}
			// 9 steps (0.18 s) exceeds maxSteps: resync, steps 0, state untouched.
			{
				GL_FRAME::FixedStepState state;
				const GL_FRAME::FixedStepResult result = GL_FRAME::advanceFixedStep(config, state, 0.18);
				check.eqBool(result.needsResync, true, "9 steps needsResync");
				check.eqInt(result.steps, 0, "9 steps steps");
				check.eqInt(state.completedSteps, 0, "9 steps completedSteps unchanged");
				check.eqBool(state.started, false, "9 steps started unchanged");
				check.near(state.accumulator, 0.0, 0.0, "9 steps accumulator unchanged");
				check.near(result.remainder, 0.0, 0.0, "9 steps remainder is previous accumulator");
				check.near(result.alpha, 0.0, 0.0, "9 steps alpha");
				check.near(result.previousTime, 0.0, 0.0, "9 steps previousTime");
				check.near(result.currentTime, 0.0, 0.0, "9 steps currentTime");
			}
			// Resync on an already-advanced state keeps that state unchanged.
			{
				GL_FRAME::FixedStepState state;
				GL_FRAME::advanceFixedStep(config, state, 0.16);
				const std::int64_t completedBefore = state.completedSteps;
				const double accumulatorBefore = state.accumulator;
				const bool startedBefore = state.started;
				const GL_FRAME::FixedStepResult result = GL_FRAME::advanceFixedStep(config, state, 0.18);
				check.eqBool(result.needsResync, true, "stale state needsResync");
				check.eqInt(result.steps, 0, "stale state steps");
				check.eqInt(state.completedSteps, completedBefore, "stale state completedSteps unchanged");
				check.near(state.accumulator, accumulatorBefore, 0.0, "stale state accumulator unchanged");
				check.eqBool(state.started, startedBefore, "stale state started unchanged");
				check.near(result.remainder, accumulatorBefore, 0.0, "stale state remainder is previous accumulator");
				check.near(result.previousTime, 0.14, 1e-12, "stale state previousTime");
				check.near(result.currentTime, 0.16, 1e-12, "stale state currentTime");
			}
			// 8 steps followed by 1 step accumulates to 9 steps over two calls.
			{
				GL_FRAME::FixedStepState state;
				GL_FRAME::advanceFixedStep(config, state, 0.16);
				const GL_FRAME::FixedStepResult result = GL_FRAME::advanceFixedStep(config, state, 0.02);
				check.eqBool(result.needsResync, false, "8+1 needsResync");
				check.eqInt(result.steps, 1, "8+1 steps");
				check.eqInt(state.completedSteps, 9, "8+1 completedSteps");
				check.near(result.currentTime, 0.18, 1e-12, "8+1 currentTime");
				check.near(result.previousTime, 0.16, 1e-12, "8+1 previousTime");
			}
			// Negative elapsed time is rejected and leaves the state untouched.
			{
				GL_FRAME::FixedStepState state;
				GL_FRAME::advanceFixedStep(config, state, 0.04);
				const std::int64_t completedBefore = state.completedSteps;
				const GL_FRAME::FixedStepResult result = GL_FRAME::advanceFixedStep(config, state, -0.01);
				check.eqBool(result.needsResync, true, "negative elapsed needsResync");
				check.eqInt(result.steps, 0, "negative elapsed steps");
				check.eqInt(state.completedSteps, completedBefore, "negative elapsed state unchanged");
			}
			return check;
		}

		void runT05(const Vectors& vectors)
		{
			bool caseOk = true;
			std::cout << vectorsLine(vectors) << '\n';
			std::string recipeError;
			const std::shared_ptr<const GL_VFX::EffectRecipe> recipe = buildTestRecipe(recipeError);

			recordCheck("T05", caseOk, "interpolation-47ms", checkInterpolation47ms(vectors));
			recordCheck("T05", caseOk, "rates", checkRates(vectors));
			recordCheck("T05", caseOk, "tick240", checkTick240(vectors));
			recordCheck("T05", caseOk, "advance-paths", checkAdvancePaths(recipe, recipeError));
			recordCheck("T05", caseOk, "same-tick-no-replay", checkSameTickNoReplay(recipe, recipeError));
			recordCheck("T05", caseOk, "resync-limit", checkResyncLimit());
			gCheckPassed = caseOk;
		}

	}

	void RuntimeFrameTimeVerification::begin(const FrameVerificationRequest& request)
	{
		gActive = true;
		gCheckPassed = true;
		gCheckPrinted = false;
		gCase = request.timeCase;
		gSmooth = request.sampling == "smooth";
		gOutcome = request.frameTimeOutcome;
		if (gCase == "T04" || gCase == "T05")
		{
			const Vectors vectors = loadVectors();
			if (gCase == "T04") runT04(vectors);
			else runT05(vectors);
		}
		// T06 records the request only: the solar scenario module prints its
		// own FrameSubcheck / FrameCheck lines and reports through
		// RuntimeFramePipelineVerification::reportTimeCaseResult().
	}

	bool RuntimeFrameTimeVerification::finish(unsigned int expectedFrames)
	{
		(void)expectedFrames;
		if (!gActive) return true;
		if (gCase == "T04" || gCase == "T05")
		{
			if (!gCheckPrinted)
			{
				gCheckPrinted = true;
				const char* caseName = gCase == "T04" ? "time/clocks" : "time/samples";
				std::cout << "FrameCheck id=" << gCase << " case=" << caseName
					<< " execution=single passed=" << (gCheckPassed ? "yes" : "no") << '\n';
			}
			return gCheckPassed;
		}
		return true;
	}

	bool RuntimeFrameTimeVerification::active()
	{
		return gActive;
	}

	const std::string& RuntimeFrameTimeVerification::timeCase()
	{
		return gCase;
	}

	bool RuntimeFrameTimeVerification::smoothSampling()
	{
		return gSmooth;
	}

	const std::string& RuntimeFrameTimeVerification::outcome()
	{
		return gOutcome;
	}
}
