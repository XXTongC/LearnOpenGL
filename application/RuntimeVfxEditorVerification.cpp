// VFX effect system — `--verify-vfx-editor` report (task book 06 V09, V10, V11
// editor / persistence cases).
//
// Drives the solar runtime camera in addition to the headless ejection
// settings adapter, the SceneAsset text / binary writers and an independent
// VfxPreview headless host copy. Covers:
//   V09  settings canonical round trip (encode -> decode), text round trip
//        through SceneAsset::toText/fromText, binary archive round trip,
//        64-bit tick precision, bare 0/1 Bool compatibility, old documents
//        stay disabled, normal advance equals reopen + advance;
//   V10  outcome preview isolation (impact / escape), close restores the
//        official context, drag cancel writes nothing, drag commit merges to
//        exactly one record, stale tokens are rejected without side effects;
//   V11  preview prepare failure keeps the official state.
//
// GUI-level checks (F5 confirm/cancel dialog, save-as guards, real undo/redo
// inside the solar Inspector, close-effect restore) are exercised manually and
// documented in the V09–V11 acceptance record; the headless checks here pin
// the same underlying rules wherever they live in the shared modules.

#include "RuntimeVfxEditorVerification.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "RuntimeVerificationConfig.h"
#include "RuntimeVerificationOutcome.h"
#include "VfxPreview.h"
#include "VfxSolarHost.h"
#include "scene/solar/SolarSystemScene.h"
#include "RuntimeSolarSystemVerification.h"
#include "AppRuntimeContext.h"
#include "camera/perspectiveCamera.h"
#include <fstream>
#include "engine/serialization/ProjectPaths.h"
#include "engine/serialization/PropertyBag.h"
#include "engine/serialization/SceneAsset.h"
#include "engine/serialization/SceneAssetBinaryArchive.h"
#include "engine/vfx/VfxTypes.h"
#include "engine/vfx/VfxVec3.h"
#include "scene/solar/SolarEjectionSettings.h"
#include "scene/solar/SolarEjectionSource.h"

namespace GL_RUNTIME
{
	namespace
	{
		using GL_SOLAR::BeltRock;
		using GL_SOLAR::BeltSnapshot;
		using GL_SOLAR::EjectionSettings;
		using GL_VFX::Tick;

		struct CheckCounter
		{
			int passed{ 0 };
			int failed{ 0 };
		};

		void emit(CheckCounter& counter, const char* id, const char* name, bool ok, const std::string& note = std::string())
		{
			std::cout << "VFX check id=" << id << " case=" << name << " passed=" << (ok ? "yes" : "no") << '\n';
			if (ok)
			{
				++counter.passed;
			}
			else
			{
				++counter.failed;
				std::cout << "VFX info id=" << id << " case=" << name << " detail="
					<< (note.empty() ? std::string("(no detail)") : note) << '\n';
			}
		}

		bool near(double a, double b, double tolerance)
		{
			return std::fabs(a - b) <= tolerance * std::max(1.0, std::fabs(b));
		}

		bool nearFloat(float a, float b, float tolerance = 1e-5f)
		{
			return std::fabs(a - b) <= tolerance * std::max(1.0f, std::fabs(b));
		}

		bool nearVec(const GL_VFX::Vec3& a, const GL_VFX::Vec3& b, double tolerance = 1e-9)
		{
			return near(a.x, b.x, tolerance) && near(a.y, b.y, tolerance) && near(a.z, b.z, tolerance);
		}

		// Project root for the host / preview checks (RecipeStore loads
		// `game:/Content/VFX/...` against an initialized ProjectPaths). Walk up
		// from the working directory, same strategy as the solar verification.
		void ensureProjectRoot()
		{
			namespace fs = std::filesystem;
			GLengine::Serialization::ProjectPaths& paths = GLengine::Serialization::ProjectPaths::instance();
			const fs::path marker = fs::path("Content") / "VFX" / "solar-eject.vfx";
			if (paths.isInitialized() && !paths.root().empty())
			{
				std::error_code ec;
				if (fs::is_regular_file(fs::path(paths.root()) / marker, ec))
				{
					return;
				}
			}
			std::error_code ec;
			fs::path directory = fs::current_path(ec);
			if (ec)
			{
				return;
			}
			for (int depth = 0; depth < 8; ++depth)
			{
				std::error_code probeError;
				if (fs::is_regular_file(directory / marker, probeError))
				{
					std::string initError;
					paths.initializeForRoot(directory.string(), GLengine::Serialization::ProjectRootSource::MarkerFile, &initError);
					return;
				}
				const fs::path parent = directory.parent_path();
				if (parent.empty() || parent == directory)
				{
					break;
				}
				directory = parent;
			}
		}

		// Same deterministic belt fixture as the solar / core verifications.
		BeltSnapshot makeBelt(int count = 12)
		{
			BeltSnapshot belt{};
			belt.sunCenter = GL_VFX::Vec3(0.0, 0.0, 0.0);
			belt.sunRadius = 8.0;
			belt.innerRadius = 110.0;
			belt.outerRadius = 122.0;
			for (int ordinal = 0; ordinal < count; ++ordinal)
			{
				const double angle = 0.37 * static_cast<double>(ordinal) + 0.11;
				const double radius = 112.0 + 0.7 * static_cast<double>(ordinal % 5);
				const double height = ((ordinal % 3) - 1) * 0.6;
				BeltRock rock{};
				rock.group = static_cast<std::uint32_t>(ordinal % 3);
				rock.index = static_cast<std::uint32_t>(ordinal / 3);
				rock.position = GL_VFX::Vec3(radius * std::cos(angle), height, radius * std::sin(angle));
				rock.size = 0.5 + 0.13 * static_cast<double>(ordinal);
				belt.rocks.push_back(rock);
			}
			return belt;
		}

		EjectionSettings makeSettings()
		{
			EjectionSettings settings{};
			settings.present = true;
			settings.version = GL_SOLAR::kEjectVersion;
			settings.enabled = true;
			settings.recipe = GL_SOLAR::kEjectDefaultRecipe;
			settings.seed = GL_SOLAR::kEjectDefaultSeed;
			settings.intervalTicks = GL_SOLAR::kEjectDefaultIntervalTicks;
			settings.fallProbability = GL_SOLAR::kEjectDefaultFallProbability;
			settings.sizeRatio = GL_SOLAR::kEjectDefaultSizeRatio;
			settings.intensity = GL_SOLAR::kEjectDefaultIntensity;
			settings.epochTick = 0;
			settings.savedTick = 1234567890123LL;
			settings.savedTickExplicit = true;
			return settings;
		}

		bool sameTicks(const EjectionSettings& a, const EjectionSettings& b)
		{
			return a.present == b.present && a.version == b.version && a.enabled == b.enabled
				&& a.recipe == b.recipe && a.seed == b.seed && a.intervalTicks == b.intervalTicks
				&& nearFloat(a.fallProbability, b.fallProbability) && nearFloat(a.sizeRatio, b.sizeRatio)
				&& nearFloat(a.intensity, b.intensity) && a.epochTick == b.epochTick && a.savedTick == b.savedTick;
		}

		bool sameStatus(const SolarEjectionStatus& a, const SolarEjectionStatus& b)
		{
			return a.active == b.active && a.enabled == b.enabled && a.beltReady == b.beltReady
				&& a.currentTick == b.currentTick && a.periodIndex == b.periodIndex
				&& a.emitTick == b.emitTick && a.durationTicks == b.durationTicks && a.retireTick == b.retireTick
				&& a.outcome == b.outcome && a.bodyPresent == b.bodyPresent && a.draining == b.draining
				&& nearVec(a.bodyPosition, b.bodyPosition, 1e-9) && near(a.bodyRadius, b.bodyRadius, 1e-9)
				&& a.effectLive == b.effectLive && a.liveParticles == b.liveParticles
				&& a.centerlineSamples == b.centerlineSamples;
		}

		std::string statusDiff(const SolarEjectionStatus& a, const SolarEjectionStatus& b)
		{
			std::ostringstream out;
			auto cmp = [&out](const char* name, auto av, auto bv) {
				if (!(av == bv)) { out << name << " a=" << av << " b=" << bv << "; "; }
			};
			cmp("active", a.active, b.active);
			cmp("enabled", a.enabled, b.enabled);
			cmp("beltReady", a.beltReady, b.beltReady);
			cmp("currentTick", a.currentTick, b.currentTick);
			cmp("periodIndex", a.periodIndex, b.periodIndex);
			cmp("emitTick", a.emitTick, b.emitTick);
			cmp("durationTicks", a.durationTicks, b.durationTicks);
			cmp("retireTick", a.retireTick, b.retireTick);
			cmp("outcome", a.outcome, b.outcome);
			cmp("bodyPresent", a.bodyPresent, b.bodyPresent);
			cmp("draining", a.draining, b.draining);
			cmp("bodyRadius", a.bodyRadius, b.bodyRadius);
			cmp("effectLive", a.effectLive, b.effectLive);
			cmp("liveParticles", a.liveParticles, b.liveParticles);
			cmp("centerlineSamples", a.centerlineSamples, b.centerlineSamples);
			cmp("bodyX", a.bodyPosition.x, b.bodyPosition.x);
			cmp("bodyY", a.bodyPosition.y, b.bodyPosition.y);
			cmp("bodyZ", a.bodyPosition.z, b.bodyPosition.z);
			return out.str();
		}

		std::string settingKindName(const GLengine::Serialization::PropertyBag& bag, const char* key)
		{
			const GLengine::Serialization::PropertyValue* value = bag.find(key);
			return value == nullptr ? std::string("(missing)") : std::string(GLengine::Serialization::PropertyBag::kindName(value->kind));
		}

		// ---------------------------------------------------------------- V09

		void runV09(CheckCounter& counter)
		{
			const EjectionSettings original = makeSettings();

			// 1) canonical round trip: encode into a bag -> decode -> equal,
			// canonical kinds, unrelated keys preserved.
			{
				GLengine::Serialization::PropertyBag candidate{};
				candidate.setString("unrelatedKey", "keep-me");
				candidate.setInt("unrelatedInt", 42);
				const GL_VFX::Result<void> enc = GL_SOLAR::encodeEjection(original, candidate);
				const GL_VFX::Result<EjectionSettings> dec = GL_SOLAR::decodeEjection(candidate);
				bool ok = enc.ok && dec.ok && sameTicks(dec.value, original)
					&& candidate.contains("unrelatedKey") && candidate.contains("unrelatedInt");
				std::string detail;
				if (!enc.ok) { detail = enc.error.toString(); ok = false; }
				else if (!dec.ok) { detail = dec.error.toString(); ok = false; }
				if (!ok && detail.empty()) { detail = "decoded settings differ from the original"; }
				if (ok)
				{
					const std::string epochKind = settingKindName(candidate, GL_SOLAR::kEjectEpochTickKey);
					const std::string savedKind = settingKindName(candidate, GL_SOLAR::kEjectSavedTickKey);
					const std::string enabledKind = settingKindName(candidate, GL_SOLAR::kEjectEnabledKey);
					ok = epochKind == "string" && savedKind == "string" && enabledKind == "bool"
						&& settingKindName(candidate, GL_SOLAR::kEjectSeedKey) == "int"
						&& settingKindName(candidate, GL_SOLAR::kEjectIntervalTicksKey) == "int"
						&& settingKindName(candidate, GL_SOLAR::kEjectFallProbabilityKey) == "float";
					if (!ok) { detail = "unexpected canonical kinds epoch=" + epochKind + " saved=" + savedKind + " enabled=" + enabledKind; }
				}
				emit(counter, "V09", "settings_canonical_roundtrip", ok, detail);
			}

			// 2) text round trip through SceneAsset::toText / fromText.
			{
				GLengine::Serialization::PropertyBag candidate{};
				candidate.setString("unrelatedKey", "keep-me");
				candidate.setInt("unrelatedInt", 42);
				const GL_VFX::Result<void> enc = GL_SOLAR::encodeEjection(original, candidate);
				GLengine::Serialization::SceneAsset asset{};
				asset.id = "vfx-editor-verify";
				asset.name = "editor verification";
				asset.settings = candidate;
				const std::string text = asset.toText();
				GLengine::Serialization::SceneAsset parsed{};
				std::string parseError;
				const bool parsedOk = GLengine::Serialization::SceneAsset::fromText(text, parsed, &parseError);
				bool ok = enc.ok && parsedOk;
				std::string detail;
				if (!enc.ok) { detail = enc.error.toString(); }
				else if (!parsedOk) { detail = "SceneAsset text parse failed: " + parseError; }
				if (ok)
				{
					const GL_VFX::Result<EjectionSettings> dec = GL_SOLAR::decodeEjection(parsed.settings);
					ok = dec.ok && sameTicks(dec.value, original)
						&& parsed.settings.contains("unrelatedKey") && parsed.settings.contains("unrelatedInt");
					if (!dec.ok) { detail = dec.error.toString(); }
					else if (!ok) { detail = "text round trip changed the ejection settings or dropped unrelated keys"; }
				}
				emit(counter, "V09", "settings_text_roundtrip", ok, detail);
			}

			// 3) binary archive round trip.
			{
				GLengine::Serialization::PropertyBag candidate{};
				const GL_VFX::Result<void> enc = GL_SOLAR::encodeEjection(original, candidate);
				GLengine::Serialization::SceneAsset asset{};
				asset.id = "vfx-editor-verify";
				asset.name = "editor verification";
				asset.settings = candidate;
				std::vector<std::uint8_t> bytes;
				std::string binaryError;
				bool ok = enc.ok && GLengine::Serialization::SceneAssetBinaryArchive::toBytes(asset, bytes, &binaryError);
				std::string detail;
				if (!ok) { detail = enc.ok ? ("binary encode failed: " + binaryError) : enc.error.toString(); }
				GLengine::Serialization::SceneAsset back{};
				if (ok)
				{
					ok = GLengine::Serialization::SceneAssetBinaryArchive::fromBytes(bytes, back, &binaryError);
					if (!ok) { detail = "binary decode failed: " + binaryError; }
				}
				if (ok)
				{
					const GL_VFX::Result<EjectionSettings> dec = GL_SOLAR::decodeEjection(back.settings);
					ok = dec.ok && sameTicks(dec.value, original);
					if (!dec.ok) { detail = dec.error.toString(); }
					else if (!ok) { detail = "binary round trip changed the ejection settings"; }
				}
				emit(counter, "V09", "binary_roundtrip", ok, detail);
			}

			// 4) far-future 64-bit tick precision: the decimal string must stay
			// a String and survive the text round trip bit-exactly (no double /
			// float / int32 truncation).
			{
				EjectionSettings far = original;
				far.epochTick = 9007199254740993LL;  // 2^53 + 1
				far.savedTick = 9007199254740995LL;  // 2^53 + 3
				GLengine::Serialization::PropertyBag candidate{};
				const GL_VFX::Result<void> enc = GL_SOLAR::encodeEjection(far, candidate);
				GLengine::Serialization::SceneAsset asset{};
				asset.id = "vfx-editor-verify-far";
				asset.name = "far future ticks";
				asset.settings = candidate;
				const std::string text = asset.toText();
				GLengine::Serialization::SceneAsset parsed{};
				std::string parseError;
				const bool parsedOk = GLengine::Serialization::SceneAsset::fromText(text, parsed, &parseError);
				bool ok = enc.ok && parsedOk;
				std::string detail;
				if (!enc.ok) { detail = enc.error.toString(); }
				else if (!parsedOk) { detail = "text parse failed: " + parseError; }
				if (ok)
				{
					const GL_VFX::Result<EjectionSettings> dec = GL_SOLAR::decodeEjection(parsed.settings);
					const bool kindsOk = settingKindName(parsed.settings, GL_SOLAR::kEjectEpochTickKey) == "string"
						&& settingKindName(parsed.settings, GL_SOLAR::kEjectSavedTickKey) == "string";
					ok = dec.ok && kindsOk && dec.value.epochTick == far.epochTick && dec.value.savedTick == far.savedTick;
					if (!dec.ok) { detail = dec.error.toString(); }
					else if (!ok) { detail = "far-future ticks changed: epoch=" + std::to_string(dec.value.epochTick) + " saved=" + std::to_string(dec.value.savedTick) + " kinds=" + (kindsOk ? "ok" : "bad"); }
				}
				emit(counter, "V09", "far_future_tick", ok, detail);
			}

			// 5) bare 0/1 Bool compatibility: SceneAsset::readSetting turns a
			// bare 0/1 token into Bool; the decoder accepts that for the
			// integer / float ejection fields.
			{
				const std::string text =
					"[scene]\n"
					"schema=engine.scene\n"
					"version=2\n"
					"id=bool-compat\n"
					"mode=hybrid\n"
					"name=bool compat\n"
					"\n"
					"[scene.settings]\n"
					"ejectVersion=1\n"
					"ejectEnabled=1\n"
					"ejectSeed=1\n"
					"ejectIntervalTicks=1080\n"
					"ejectFallProbability=1\n"
					"ejectSizeRatio=0.15\n"
					"ejectIntensity=1\n"
					"ejectEpochTick=\"0\"\n"
					"ejectSavedTick=\"0\"\n"
					"ejectRecipe=game:/Content/VFX/solar-eject.vfx\n"
					"\n";
				GLengine::Serialization::SceneAsset parsed{};
				std::string parseError;
				const bool parsedOk = GLengine::Serialization::SceneAsset::fromText(text, parsed, &parseError);
				bool ok = false;
				std::string detail;
				if (!parsedOk)
				{
					detail = "text parse failed: " + parseError;
				}
				else
				{
					const GL_VFX::Result<EjectionSettings> dec = GL_SOLAR::decodeEjection(parsed.settings);
					ok = dec.ok && dec.value.present && dec.value.enabled && dec.value.seed == 1
						&& dec.value.intervalTicks == 1080 && nearFloat(dec.value.fallProbability, 1.0f)
						&& nearFloat(dec.value.intensity, 1.0f) && nearFloat(dec.value.sizeRatio, 0.15f)
						&& dec.value.epochTick == 0;
					if (!dec.ok) { detail = dec.error.toString(); }
					else if (!ok) { detail = "bare 0/1 Bool tokens were not accepted as the field's numeric value"; }
				}
				emit(counter, "V09", "bare_bool_compat", ok, detail);
			}

			// 6) old documents (no ejection keys) stay disabled and saving does
			// not grow a default group.
			{
				const std::string text =
					"[scene]\n"
					"schema=engine.scene\n"
					"version=2\n"
					"id=old-scene\n"
					"mode=hybrid\n"
					"name=old scene\n"
					"\n"
					"[scene.settings]\n"
					"exposure=1.25\n"
					"somePref=keep\n"
					"\n";
				GLengine::Serialization::SceneAsset parsed{};
				std::string parseError;
				const bool parsedOk = GLengine::Serialization::SceneAsset::fromText(text, parsed, &parseError);
				bool ok = parsedOk;
				std::string detail;
				if (!parsedOk) { detail = "text parse failed: " + parseError; }
				if (ok)
				{
					const GL_VFX::Result<EjectionSettings> dec = GL_SOLAR::decodeEjection(parsed.settings);
					ok = dec.ok && !dec.value.present && !dec.value.enabled;
					if (!dec.ok) { detail = dec.error.toString(); }
					else if (!ok) { detail = "an old document without eject* keys must decode as absent / disabled"; }
				}
				if (ok)
				{
					GLengine::Serialization::PropertyBag candidate = parsed.settings;
					const std::size_t before = candidate.entries().size();
					// Saving an old document round-trips the decoded (absent)
					// settings: the writer must not grow a default eject group.
					const GL_VFX::Result<EjectionSettings> absent = GL_SOLAR::decodeEjection(parsed.settings);
					const GL_VFX::Result<void> enc = absent.ok
						? GL_SOLAR::encodeEjection(absent.value, candidate)
						: GL_VFX::Result<void>::failure(absent.error);
					const bool hasAny = candidate.contains(GL_SOLAR::kEjectVersionKey)
						|| candidate.contains(GL_SOLAR::kEjectEnabledKey) || candidate.contains(GL_SOLAR::kEjectSeedKey);
					ok = enc.ok && !hasAny && candidate.entries().size() == before
						&& candidate.contains("exposure") && candidate.contains("somePref");
					if (!enc.ok) { detail = enc.error.toString(); }
					else if (!ok) { detail = "encodeEjection must leave a bag without the ejection group untouched"; }
				}
				emit(counter, "V09", "old_file_stays_disabled", ok, detail);
			}

			// 7) reopen + advance equals a direct seek: reopening the document
			// at the emission tick and stepping the preview clock forward must
			// produce exactly the frozen status of applying it directly at each
			// target tick.
			{
				ensureProjectRoot();
				const BeltSnapshot belt = makeBelt(12);
				bool ok = true;
				std::string detail;
				bool sawFlight = false;
				VfxSolarHost probe;
				const GL_VFX::Result<void> probeApplied = probe.applyPreviewState(original, belt, true, 0.0);
				const SolarEjectionStatus probeStatus = probe.status();
				if (!probeApplied.ok || (!probeStatus.hasNextEmit && !probeStatus.active))
				{
					ok = false;
					detail = probeApplied.ok
						? "could not locate the first emission tick from tick 0"
						: ("tick-0 probe failed: " + probeApplied.error.toString());
				}
				else
				{
					const Tick emit = probeStatus.hasNextEmit ? probeStatus.nextEmitTick : probeStatus.emitTick;
					const Tick targets[] = { emit, emit + 1, emit + 5, emit + 30, emit + 120, emit + 300, emit + 500 };
					for (const Tick target : targets)
					{
						VfxSolarHost direct;
						VfxSolarHost reopened;
						const GL_VFX::Result<void> r0 = direct.applyPreviewState(original, belt, true, GL_VFX::secondsFromTick(target));
						const GL_VFX::Result<void> r1 = reopened.applyPreviewState(original, belt, true, GL_VFX::secondsFromTick(emit));
						GL_VFX::Result<void> r2{};
						r2.ok = true;
						if (r1.ok)
						{
							r2 = reopened.advancePreviewTo(target);
						}
						if (!r0.ok || !r1.ok || !r2.ok)
						{
							ok = false;
							detail = !r0.ok ? ("direct apply failed at " + std::to_string(target) + ": " + r0.error.toString())
								: (!r1.ok ? ("reopen apply failed: " + r1.error.toString())
									: ("advance failed at " + std::to_string(target) + ": " + r2.error.toString()));
							break;
						}
						const SolarEjectionStatus a = direct.status();
						const SolarEjectionStatus b = reopened.status();
						if (a.effectLive > 0 || a.bodyPresent || a.draining)
						{
							sawFlight = true;
						}
						if (!sameStatus(a, b))
						{
							ok = false;
							detail = "status differs at tick " + std::to_string(target)
								+ " direct(outcome=" + a.outcome + " live=" + std::to_string(a.effectLive) + " tick=" + std::to_string(a.currentTick) + ")"
								+ " reopened(outcome=" + b.outcome + " live=" + std::to_string(b.effectLive) + " tick=" + std::to_string(b.currentTick) + ")"
								+ " diff=[" + statusDiff(a, b) + "]";
							break;
						}
					}
				}
				if (ok && !sawFlight)
				{
					ok = false;
					detail = "none of the sampled ticks covered a live flight";
				}
				emit(counter, "V09", "reopen_advance_equivalence", ok, detail);
			}
		}

		void checkMeteorFollow(CheckCounter& counter, GLframework::AppRuntimeContext& context,
			GLengine::Serialization::SceneAsset scene)
		{
			using Solar = RuntimeSolarSystemVerification;
			const auto previousScene = context.renderResources.sceneOffScreen();
			const auto previousCameraLights = context.cameraLights;
			PerspectiveCamera camera(45.0f, 16.0f / 9.0f, 0.1f, 6000.0f);
			context.cameraLights.camera = &camera;
			std::string error;
			scene.solarGenerator.timeScale = 1.0f;
			if (!Solar::applySceneState(scene, context, &error))
			{
				context.cameraLights = previousCameraLights;
				emit(counter, "V04", "meteor_follow", false, "no solar camera: " + error);
				return;
			}
			auto& host = VfxSolarHost::instance();
			unsigned frame = 0;
			auto step = [&](float dt) { Solar::advanceFrame(context, RuntimeVerificationConfig{}, dt, ++frame); };
			auto centered = [&](const GL_VFX::Vec3& body)
			{
				const glm::vec4 view = camera.getViewMatrix() * glm::vec4(body.x, body.y, body.z, 1.0);
				return std::abs(view.x) < 0.001f && std::abs(view.y) < 0.001f
					&& -view.z > camera.mNear && nearFloat(-view.z, Solar::focusedDistance(), 0.001f);
			};
			constexpr int meteor = 9; // Sun + eight planets remain in their original slots.
			const float overview = Solar::focusedDistance();
			const auto start = host.status();
			const bool listed = start.bodyPresent && Solar::bodyCount() == 10
				&& Solar::bodyName(meteor).find("Meteor") != std::string::npos;
			Solar::requestFocus(meteor);
			step(0.0f);
			const float closeUp = Solar::focusedDistance();
			const bool close = centered(start.bodyPosition) && closeUp < overview * 0.1f;
			// Frame some of the coloured trail, not just the bright first segment.
			bool tailVisible = false;
			if (const auto* plan = host.liveBodyPlan())
			{
				const auto tail = GL_SOLAR::SolarFlight(*plan).bodyPosition(start.currentTick - 20);
				if (tail)
				{
					const auto& p = tail.value;
					const glm::vec4 clip = camera.getProjectionMatrix() * camera.getViewMatrix() * glm::vec4(p.x, p.y, p.z, 1);
					tailVisible = std::abs(clip.x) < clip.w && std::abs(clip.y) < clip.w && std::abs(clip.z) < clip.w;
				}
			}
			emit(counter, "V04", "meteor_tail_framing", tailVisible, "20-tick trail point within initial view");
			Solar::orbitBy(17.0f, 8.0f);
			Solar::zoomBy(2.0f);
			step(0.25f);
			const auto moved = host.status();
			GLengine::Serialization::SceneAsset saved;
			const bool follows = !nearVec(start.bodyPosition, moved.bodyPosition)
				&& Solar::focusedBody() == meteor && centered(moved.bodyPosition)
				&& Solar::focusedDistance() < closeUp;
			emit(counter, "V04", "meteor_follow", listed && close && follows
				&& Solar::captureSceneState(saved, &error) && saved.cameraRig.focus == -1
				&& nearFloat(saved.cameraRig.distance, overview), error);

			step(static_cast<float>(GL_VFX::secondsFromTick(moved.emitTick + moved.durationTicks - moved.currentTick)));
			const auto terminal = host.status();
			const bool retired = !terminal.bodyPresent && Solar::bodyCount() == 9
				&& Solar::bodyName(meteor).empty() && Solar::focusedBody() == -1
				&& nearFloat(Solar::focusedDistance(), overview);
			Solar::requestFocus(meteor);
			const bool ignored = Solar::focusedBody() == -1;
			Solar::requestFocus(3);
			step(0.0f);
			const bool preview = Solar::ejectionBeginOutcomePreview(1, &error);
			step(0.1f);
			const bool relisted = Solar::bodyCount() == 10 && Solar::focusedBody() == 3;
			Solar::requestFocus(meteor);
			step(0.2f);
			const auto shown = VfxPreview::instance().frame();
			const bool tracked = shown.bodyPresent && centered(shown.bodyPosition)
				&& host.currentTick() == terminal.currentTick;
			Solar::ejectionClosePreview();
			step(0.0f);
			std::ostringstream detail;
			detail << "end=" << moved.emitTick + moved.durationTicks << " tick=" << terminal.currentTick
				<< " retired=" << retired << " ignored=" << ignored << " preview=" << preview
				<< " listed=" << relisted << " tracked=" << tracked << " count=" << Solar::bodyCount()
				<< " focus=" << Solar::focusedBody() << " " << error;
			emit(counter, "V04", "meteor_retire_preview", retired && ignored && preview && relisted
				&& tracked && Solar::bodyCount() == 9 && Solar::focusedBody() == 3, detail.str());

			const int interval = host.committedSettings().intervalTicks;
			step(static_cast<float>(GL_VFX::secondsFromTick(interval + 360 - host.currentTick())));
			const bool nextFlight = Solar::bodyCount() == 10 && Solar::focusedBody() == 3;
			Solar::requestFocus(meteor);
			step(0.0f);
			const bool selected = Solar::focusedBody() == meteor && centered(host.status().bodyPosition);
			Solar::setBeltCastShadows(!Solar::beltCastShadows());
			step(0.0f);
			const bool sameFlight = Solar::focusedBody() == meteor && centered(host.status().bodyPosition);
			emit(counter, "V04", "meteor_shadow_toggle", sameFlight, "shadow-only rebuild keeps the current flight");
			step(static_cast<float>(GL_VFX::secondsFromTick(interval)));
			const bool released = Solar::focusedBody() == 3 && Solar::bodyCount() == 10;
			Solar::requestFocus(meteor);
			step(0.0f);
			Solar::requestOverview();
			step(0.1f);
			emit(counter, "V04", "meteor_next_flight", nextFlight && selected && released
				&& Solar::focusedBody() == -1, "skip a gap without retargeting, then exit manually");
			Solar::deactivate();
			context.cameraLights = previousCameraLights;
			context.renderResources.sceneOffScreen() = previousScene;
		}

		void runProductionCases(CheckCounter& counter, GLframework::AppRuntimeContext& context)
		{
			ensureProjectRoot();
			auto settings = makeSettings();
			settings.savedTick = 360;
			settings.savedTickExplicit = true;
			const auto belt = makeBelt();
			GL_SOLAR::SolarSystemBuildResult build{};
			build.sunRadius = static_cast<float>(belt.sunRadius);
			build.beltInnerRadius = static_cast<float>(belt.innerRadius);
			build.beltOuterRadius = static_cast<float>(belt.outerRadius);
			build.asteroidGroups.resize(3);
			for (const auto& rock : belt.rocks)
			{
				auto& group = build.asteroidGroups[rock.group];
				group.positions.emplace_back(rock.position.x, rock.position.y, rock.position.z);
				group.sizes.push_back(static_cast<float>(rock.size));
			}
			VfxSolarHost host;
			const auto opened = host.applySceneState(settings, build, true, 0.0, 1337);
			const bool initial = opened.ok && host.currentTick() == 360;
			host.advance(build, true, nullptr);
			const bool paused = host.currentTick() == 360;
			build.simulationTimeSeconds = 1.0f;
			host.advance(build, true, nullptr);
			GLengine::Serialization::PropertyBag bag;
			const auto captured = host.capture(bag, 1.0);
			const auto decoded = GL_SOLAR::decodeEjection(bag);
			emit(counter, "V09", "production_saved_tick", initial && paused && captured.ok && decoded.ok
				&& host.currentTick() == 420 && decoded.value.savedTick == 420,
				"expected 360 / 360 / 420; got " + std::to_string(host.currentTick()));

			auto farSettings = settings;
			farSettings.savedTick = 9007199254740995LL;
			farSettings.epochTick = farSettings.savedTick - 360;
			build.simulationTimeSeconds = 0.0f;
			const auto farOpened = host.applySceneState(farSettings, build, true, 0.0, 1337);
			const bool farExact = farOpened.ok && host.currentTick() == farSettings.savedTick;
			build.simulationTimeSeconds = 1.0f;
			host.advance(build, true, nullptr);
			GLengine::Serialization::PropertyBag farBag;
			const auto farCaptured = host.capture(farBag, 1.0);
			const auto farDecoded = GL_SOLAR::decodeEjection(farBag);
			emit(counter, "V09", "production_far_tick", farExact && farCaptured.ok && farDecoded.ok
				&& host.currentTick() == farSettings.savedTick + 60
				&& host.lastReplaySteps() <= 900
				&& farDecoded.value.savedTick == farSettings.savedTick + 60, "int64 clock above 2^53");

			GLengine::Serialization::SceneAsset good{};
			good.hasSolarGenerator = true;
			good.solarGenerator.beltEnabled = true;
			good.solarGenerator.beltDensity = 1.0f;
			const auto encodedGood = GL_SOLAR::encodeEjection(settings, good.settings);
			PreparedSolarScene prepared;
			std::string prepareError;
			const bool preparedOk = encodedGood.ok && RuntimeSolarSystemVerification::prepareSceneState(good, context, prepared, &prepareError);
			const auto* visible = preparedOk ? prepared.vfx.beginFrame(1) : nullptr;
			const bool bodyDraw = visible && visible->extraMeshes.size() == 1 && visible->snapshot;
			const auto initialStatus = prepared.vfx.status();
			const auto endTick = initialStatus.emitTick + initialStatus.durationTicks;
			prepared.build.simulationTimeSeconds = static_cast<float>(GL_VFX::secondsFromTick(endTick - 360));
			if (preparedOk) prepared.vfx.advance(prepared.build, true, nullptr);
			const auto* terminal = preparedOk ? prepared.vfx.beginFrame(2) : nullptr;
			emit(counter, "V04", "production_rock_mesh_lifecycle", bodyDraw && terminal
				&& terminal->extraMeshes.empty() && !prepared.vfx.status().bodyPresent, prepareError);

			// A syntactically invalid but existing recipe passes path validation.
			// Reject it before replacing the actual offscreen scene or host.
			const auto resolved = GLengine::Serialization::ProjectPaths::instance().resolve("game:/Content/VFX/solar-eject.vfx");
			const auto badPath = std::filesystem::path(resolved).parent_path() / "verify-invalid-transaction.vfx";
			if (std::filesystem::exists(badPath))
			{
				emit(counter, "V11", "production_failed_open_atomic", false, "fixture already exists");
				return;
			}
			std::ofstream(badPath) << "version=9999\n";
			GLengine::Serialization::SceneAsset candidate{};
			candidate.hasSolarGenerator = true;
			candidate.solarGenerator.beltEnabled = true;
			candidate.solarGenerator.beltDensity = 0.5f;
			settings.recipe = "game:/Content/VFX/verify-invalid-transaction.vfx";
			const auto encoded = GL_SOLAR::encodeEjection(settings, candidate.settings);
			const auto before = context.renderResources.sceneOffScreen();
			const auto generation = VfxSolarHost::instance().generation();
			std::string error;
			const bool rejected = encoded.ok && !RuntimeSolarSystemVerification::applySceneState(candidate, context, &error);
			const bool unchanged = context.renderResources.sceneOffScreen() == before
				&& generation == VfxSolarHost::instance().generation();
			std::error_code ec;
			std::filesystem::remove(badPath, ec);
			emit(counter, "V11", "production_failed_open_atomic", rejected && unchanged && !error.empty(), error);
			if (!unchanged)
			{
				RuntimeSolarSystemVerification::deactivate();
				context.renderResources.sceneOffScreen() = before;
			}
			checkMeteorFollow(counter, context, good);
		}

		// ---------------------------------------------------------------- V10 / V11

		void runV10(CheckCounter& counter)
		{
			ensureProjectRoot();
			VfxSolarHost& official = VfxSolarHost::instance();
			VfxPreview& preview = VfxPreview::instance();
			preview.shutdown();
			official.shutdown();

			const BeltSnapshot belt = makeBelt(12);
			const EjectionSettings settings = makeSettings();
			const std::uint64_t sceneGeneration = 7u;
			const GL_VFX::Result<void> officialApplied = official.applyPreviewState(settings, belt, true, 0.0);
			const std::uint64_t officialGeneration = official.generation();
			const std::uint64_t officialSerial = official.generation();
			const bool officialOk = officialApplied.ok && official.currentTick() == 0 && !official.frozenByPreview();
			std::string setupDetail;
			if (!officialApplied.ok) { setupDetail = "official applyPreviewState failed: " + officialApplied.error.toString(); }
			else if (!officialOk) { setupDetail = "official host not at tick 0 after apply"; }

			// 8) Impact preview: independent outcome, official untouched.
			bool impactOk = false;
			{
				const GL_VFX::Result<PreviewToken> begun = officialOk ? preview.begin(settings, PreviewMode::Impact, belt, 0.0, sceneGeneration)
					: GL_VFX::Result<PreviewToken>{};
				std::string detail = setupDetail;
				if (officialOk && !begun.ok) { detail = begun.error.toString(); }
				if (officialOk && begun.ok)
				{
					const PreviewFrame startFrame = preview.frame();
					const Tick target = startFrame.emitTick + 10;
					preview.seekTo(target);
					preview.frameExtras(2001u);
					const PreviewFrame frame = preview.frame();
					const bool independent = preview.previewing() && preview.mode() == PreviewMode::Impact
						&& preview.officialFrozen() && official.frozenByPreview()
						&& frame.tick == target && frame.emitTick == startFrame.emitTick
						&& frame.outcome == "impact" && (frame.liveEffects > 0 || frame.liveParticles > 0)
						&& frame.hasSnapshot;
					const bool untouched = official.generation() == officialGeneration
						&& official.currentTick() == 0 && official.committedSettings().fallProbability == settings.fallProbability;
					impactOk = independent && untouched;
					if (!impactOk)
					{
						detail = "independent=" + std::string(independent ? "yes" : "no") + " untouched=" + std::string(untouched ? "yes" : "no")
							+ " tick=" + std::to_string(frame.tick) + " emit=" + std::to_string(frame.emitTick)
							+ " outcome=" + frame.outcome + " liveEffects=" + std::to_string(frame.liveEffects)
							+ " liveParticles=" + std::to_string(frame.liveParticles) + " frozen=" + (preview.officialFrozen() ? "yes" : "no");
					}
					preview.shutdown();
				}
				emit(counter, "V10", "preview_impact_isolation", impactOk, detail);
			}

			// 9) Escape preview: independent outcome, official untouched.
			bool escapeOk = false;
			{
				const GL_VFX::Result<PreviewToken> begun = officialOk ? preview.begin(settings, PreviewMode::Escape, belt, 0.0, sceneGeneration)
					: GL_VFX::Result<PreviewToken>{};
				std::string detail = setupDetail;
				if (officialOk && !begun.ok) { detail = begun.error.toString(); }
				if (officialOk && begun.ok)
				{
					const PreviewFrame startFrame = preview.frame();
					const Tick target = startFrame.emitTick + 10;
					preview.seekTo(target);
					preview.frameExtras(2002u);
					const PreviewFrame frame = preview.frame();
					const bool independent = preview.previewing() && preview.mode() == PreviewMode::Escape
						&& preview.officialFrozen() && official.frozenByPreview()
						&& frame.tick == target && frame.emitTick == startFrame.emitTick
						&& frame.outcome == "escape" && (frame.liveEffects > 0 || frame.liveParticles > 0)
						&& frame.hasSnapshot;
					const bool untouched = official.generation() == officialGeneration
						&& official.currentTick() == 0 && official.committedSettings().fallProbability == settings.fallProbability;
					escapeOk = independent && untouched;
					if (!escapeOk)
					{
						detail = "independent=" + std::string(independent ? "yes" : "no") + " untouched=" + std::string(untouched ? "yes" : "no")
							+ " tick=" + std::to_string(frame.tick) + " emit=" + std::to_string(frame.emitTick)
							+ " outcome=" + frame.outcome + " liveEffects=" + std::to_string(frame.liveEffects)
							+ " liveParticles=" + std::to_string(frame.liveParticles) + " frozen=" + (preview.officialFrozen() ? "yes" : "no");
					}
					preview.shutdown();
				}
				emit(counter, "V10", "preview_escape_isolation", escapeOk, detail);
			}

			// 10) close() restores the official context: preview gone, official
			// unfrozen, token rejected on reuse, official state / generation
			// unchanged by the preview cycle.
			{
				bool ok = false;
				std::string detail = setupDetail;
				if (officialOk)
				{
					const bool officialActiveBefore = official.active();
					const GL_VFX::Result<PreviewToken> begun = preview.begin(settings, PreviewMode::Impact, belt, 0.0, sceneGeneration);
					if (!begun.ok) { detail = begun.error.toString(); }
					else
					{
						const PreviewToken token = begun.value;
						preview.seekTo(preview.frame().emitTick + 5);
						const GL_VFX::Result<void> closed = preview.close(token);
						const bool restored = closed.ok && !preview.previewing() && !preview.active() && !preview.dragging()
							&& !preview.officialFrozen() && !official.frozenByPreview()
							&& !preview.frame().active && official.active() == officialActiveBefore
							&& official.generation() == officialGeneration && official.currentTick() == 0;
						const GL_VFX::Result<void> again = preview.close(token);
						const bool staleRejected = !again.ok && again.error.code == GL_VFX::ErrorCode::StaleHandle;
						ok = restored && staleRejected;
						if (!ok)
						{
							detail = "restored=" + std::string(restored ? "yes" : "no") + " staleRejected=" + std::string(staleRejected ? "yes" : "no")
								+ " previewing=" + (preview.previewing() ? "yes" : "no") + " frozen=" + (preview.officialFrozen() ? "yes" : "no")
								+ " officialActive=" + (official.active() ? "yes" : "no") + " gen=" + std::to_string(official.generation());
						}
					}
				}
				emit(counter, "V10", "preview_close_restores", ok, detail);
			}

			// 11) drag cancel restores the original values and records nothing.
			{
				bool ok = false;
				std::string detail = setupDetail;
				if (officialOk)
				{
					int commitCalls = 0;
					const GL_VFX::Result<PreviewToken> begun = preview.beginDrag(settings, belt, 0.0, sceneGeneration);
					if (!begun.ok) { detail = begun.error.toString(); }
					else
					{
						PreviewToken dragToken = begun.value;
						EjectionSettings draft = settings;
						draft.fallProbability = 0.2f;
						const GL_VFX::Result<PreviewToken> updated = preview.updateDrag(dragToken, draft, 0.0);
						if (!updated.ok) { detail = updated.error.toString(); }
						else
						{
							dragToken = updated.value;
							const bool dragging = preview.dragging() && preview.previewing();
							preview.cancelDrag(dragToken);
							const bool restored = !preview.dragging() && !preview.previewing() && !preview.active()
								&& !preview.officialFrozen() && !official.frozenByPreview()
								&& official.generation() == officialGeneration && official.currentTick() == 0
								&& official.committedSettings().fallProbability == settings.fallProbability
								&& official.committedSettings().seed == settings.seed && commitCalls == 0;
							ok = dragging && restored;
							if (!ok)
							{
								detail = "dragging=" + std::string(dragging ? "yes" : "no") + " restored=" + std::string(restored ? "yes" : "no")
									+ " commitCalls=" + std::to_string(commitCalls)
									+ " committedFall=" + std::to_string(official.committedSettings().fallProbability);
							}
						}
						preview.shutdown();
					}
				}
				emit(counter, "V10", "drag_cancel_no_record", ok, detail);
			}

			// 12) drag commit merges the whole drag into exactly one record and
			// restores the official context; no change -> no commit.
			{
				bool ok = false;
				std::string detail = setupDetail;
				if (officialOk)
				{
					int commitCalls = 0;
					EjectionSettings committed{};
					const GL_VFX::Result<PreviewToken> begun = preview.beginDrag(settings, belt, 0.0, sceneGeneration);
					if (!begun.ok) { detail = begun.error.toString(); }
					else
					{
						PreviewToken dragToken = begun.value;
						EjectionSettings draft = settings;
						bool updatesOk = true;
						for (int step = 0; step < 3; ++step)
						{
							draft.fallProbability = 0.55f + 0.05f * static_cast<float>(step);
							const GL_VFX::Result<PreviewToken> updated = preview.updateDrag(dragToken, draft, 0.0);
							if (!updated.ok) { updatesOk = false; detail = updated.error.toString(); break; }
							dragToken = updated.value;
						}
						EjectionSettings finalDraft = settings;
						finalDraft.fallProbability = 0.8f;
						finalDraft.sizeRatio = 0.2f;
						std::string endError;
						GL_VFX::Result<void> ended{};
						ended.ok = false;
						if (updatesOk)
						{
							ended = preview.endDrag(dragToken, finalDraft, [&](const EjectionSettings& value, std::string*) {
								++commitCalls;
								committed = value;
								return true;
							}, &endError);
						}
						const bool closed = !preview.dragging() && !preview.previewing() && !preview.active()
							&& !preview.officialFrozen() && !official.frozenByPreview();
						const bool oneRecord = commitCalls == 1 && ended.ok
							&& committed.present && nearFloat(committed.fallProbability, 0.8f) && nearFloat(committed.sizeRatio, 0.2f);
						// Apply the single committed draft to the official host (what
						// the Inspector commit callback does) and verify the official
						// context now carries the draft.
						bool appliedOk = false;
						if (oneRecord)
						{
							const GL_VFX::Result<void> applied = official.applyPreviewState(committed, belt, true, 0.0);
							appliedOk = applied.ok && official.committedSettings().present
								&& nearFloat(official.committedSettings().fallProbability, 0.8f)
								&& nearFloat(official.committedSettings().sizeRatio, 0.2f);
						}
						ok = updatesOk && ended.ok && closed && oneRecord && appliedOk;
						if (!ok)
						{
							detail = "updatesOk=" + std::string(updatesOk ? "yes" : "no") + " ended=" + (ended.ok ? std::string("yes") : endError)
								+ " closed=" + std::string(closed ? "yes" : "no") + " commitCalls=" + std::to_string(commitCalls)
								+ " appliedOk=" + std::string(appliedOk ? "yes" : "no");
						}
					}
				}
				emit(counter, "V10", "drag_commit_single_record", ok, detail);
			}

			// 13) stale token: after updateDrag the earlier token is stale;
			// close/endDrag with it fail with StaleHandle and change nothing.
			{
				bool ok = false;
				std::string detail = setupDetail;
				if (officialOk)
				{
					int commitCalls = 0;
					const GL_VFX::Result<PreviewToken> begun = preview.beginDrag(settings, belt, 0.0, sceneGeneration);
					if (!begun.ok) { detail = begun.error.toString(); }
					else
					{
						const PreviewToken stale = begun.value;
						EjectionSettings draft = settings;
						draft.fallProbability = 0.3f;
						const GL_VFX::Result<PreviewToken> updated = preview.updateDrag(stale, draft, 0.0);
						if (!updated.ok) { detail = updated.error.toString(); }
						else
						{
							const GL_VFX::Result<void> badClose = preview.close(stale);
							std::string endError;
							const GL_VFX::Result<void> badEnd = preview.endDrag(stale, draft, [&](const EjectionSettings&, std::string*) {
								++commitCalls;
								return true;
							}, &endError);
							const bool staleRejected = !badClose.ok && badClose.error.code == GL_VFX::ErrorCode::StaleHandle
								&& !badEnd.ok && badEnd.error.code == GL_VFX::ErrorCode::StaleHandle
								&& commitCalls == 0;
							const bool untouched = preview.dragging() && preview.previewing()
								&& preview.token() == updated.value;
							ok = staleRejected && untouched;
							if (!ok)
							{
								detail = "staleRejected=" + std::string(staleRejected ? "yes" : "no") + " untouched=" + std::string(untouched ? "yes" : "no")
									+ " commitCalls=" + std::to_string(commitCalls)
									+ " close=" + (badClose.ok ? std::string("ok") : badClose.error.toString())
									+ " end=" + (badEnd.ok ? std::string("ok") : badEnd.error.toString());
							}
							preview.cancelDrag(updated.value);
						}
					}
					preview.shutdown();
				}
				emit(counter, "V10", "stale_token_rejected", ok, detail);
			}

			// 14) V11: preview prepare failure keeps the official state — an
			// invalid draft (non-finite / out of range) is rejected before any
			// swap; official generation, clock and freeze flag stay unchanged.
			{
				bool ok = false;
				std::string detail = setupDetail;
				if (officialOk)
				{
					EjectionSettings bad = settings;
					bad.intervalTicks = 10;  // out of [1080, 36000] and not overridden by the preview mode
					const std::uint64_t generationBefore = official.generation();
					const float fallBefore = official.committedSettings().fallProbability;
					const GL_VFX::Result<PreviewToken> rejected = preview.begin(bad, PreviewMode::Impact, belt, 0.0, sceneGeneration);
					const bool kept = !rejected.ok && !preview.previewing() && !preview.active() && !preview.officialFrozen()
						&& !official.frozenByPreview() && official.generation() == generationBefore
						&& official.currentTick() == 0 && official.committedSettings().fallProbability == fallBefore;
					ok = kept;
					if (!ok)
					{
						detail = rejected.ok ? "invalid draft was accepted"
							: ("kept=" + std::string(kept ? "yes" : "no") + " previewing=" + (preview.previewing() ? "yes" : "no")
								+ " frozen=" + (preview.officialFrozen() ? "yes" : "no") + " gen=" + std::to_string(official.generation())
								+ " err=" + rejected.error.toString());
					}
				}
				emit(counter, "V11", "preview_prepare_failure_keeps_official", ok, detail);
			}

			preview.shutdown();
			official.shutdown();
			(void)officialSerial;
		}
	}

	void RuntimeVfxEditorVerification::report(GLframework::AppRuntimeContext& context, const RuntimeVerificationConfig& config)
	{
		std::cout << "VFX verify mode=editor config="
			<< (config.scene.enableVfxEditor ? "enableVfxEditor" : "disabled") << '\n';
		CheckCounter counter{};
		runV09(counter);
		runV10(counter);
		runProductionCases(counter, context);
		const bool passed = counter.failed == 0;
		std::cout << "VFX editor stats: checks=" << (counter.passed + counter.failed)
			<< " passed=" << counter.passed << " failed=" << counter.failed
			<< " passed=" << (passed ? "yes" : "no") << '\n';
		if (!passed)
		{
			RuntimeVerificationOutcome::markFailed();
		}
	}
}
