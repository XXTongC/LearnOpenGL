// VFX effect system — `--verify-vfx-perf` report (task book 06 V12 perf, V14
// lifecycle checks).
//
// V12 measures the real renderer with three groups at the same simulation
// ticks, interleaved round by round in the order ABC, BCA, CAB:
//   A = off      : default solar system and asteroid belt;
//   B = body     : A plus the opaque rock on the deterministic flight;
//   C = full     : B plus the production solar VFX host and recipe.
// It also checks the paused-camera path (world frozen, camera rotating) and
// the pool-full peak (32 live effects, 33rd spawn rejected).
//
// V14 covers the core/GL lifecycle: 100 spawn/retire cycles in fresh
// generations, 20 alternating solar/normal scene switches, stale-handle
// rejection (retired / reused slot / previous generation / after shutdown),
// capacity stability and release + lazy rebuild of the VFX GL resources.
//
// GPU timing rule: a GPU time is only printed when the timer query has
// actually completed (`vfxGpuTimingAvailable`); otherwise the reported value
// is `n/a`, never a fabricated zero.

#include "RuntimeVfxPerfVerification.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "AppRuntimeContext.h"
#include "core.h"
#include "RuntimeFrameRenderResourceAdapter.h"
#include "RuntimeRenderResourceState.h"
#include "RuntimeVerificationConfig.h"
#include "RuntimeVerificationOutcome.h"
#include "RuntimeVerificationCapture.h"
#include <unordered_set>
#include "VfxSession.h"
#include "VfxSolarHost.h"
#include "scene/solar/SolarSystemScene.h"
#include "scene/solar/OrbitCameraRig.h"
#include "camera/perspectiveCamera.h"
#include "scene/solar/SolarEjectionSource.h"
#include "framework/scene.h"
#include "mesh/mesh.h"
#include "light/pointLight.h"
#include "light/directionalLight.h"
#include "light/spotLight.h"
#include "light/ambientLight.h"
#include "renderer/FrameRenderTargets.h"
#include "../camera/camera.h"
#include "../engine/vfx/EffectRecipe.h"
#include "../engine/vfx/EffectWorld.h"
#include "../engine/vfx/VfxTypes.h"
#include "../renderer/RendererFrameStats.h"
#include "../renderer/renderer.h"

namespace GL_RUNTIME
{
	namespace
	{
		using namespace GL_VFX;
		using Clock = std::chrono::steady_clock;

		std::string fmtFixed(double value, int precision = 4)
		{
			std::ostringstream out;
			out << std::fixed << std::setprecision(precision) << value;
			return out.str();
		}

		// Environment switches (read inside this report only; no args/config
		// change is needed):
		//   DSH_VFX_PERF_FULL=1    full V12 sign-off shape: 120 warmup + 600
		//                          measured ticks x 3 rounds + close-up stress
		//                          sample + raw CSV/config files.
		//   DSH_VFX_PERF_STRICT=1  make an exceeded 0.30/0.50/1.00 ms target
		//                          fail the report (default: reported only).
		//   DSH_VFX_PERF_RUN_ID    explicit run id (default: local timestamp).
		bool envFlag(const char* name)
		{
			char* value = nullptr;
			std::size_t size = 0;
			if (_dupenv_s(&value, &size, name) != 0 || value == nullptr) return false;
			const std::string text(value);
			std::free(value);
			return !text.empty() && text != "0" && text != "false" && text != "no";
		}

		std::string envString(const char* name)
		{
			char* value = nullptr;
			std::size_t size = 0;
			if (_dupenv_s(&value, &size, name) != 0 || value == nullptr) return std::string();
			const std::string text(value);
			std::free(value);
			return text;
		}

		std::string buildName()
		{
			// The Release x64 configuration links the bundled Debug CRT (/MDd)
			// because the native Release assimp/zlib libraries are absent, and
			// /MDd defines _DEBUG even in Release. The project itself defines
			// NDEBUG only for Release, so NDEBUG is the reliable discriminator
			// (verified in the CL.command tlogs: Release = /D NDEBUG /MDd,
			// Debug = /D _DEBUG /MDd).
#ifdef NDEBUG
			return "Release";
#else
			return "Debug";
#endif
		}

		// ------------------------------------------------------------------
		// Case bookkeeping: one "VFX check" line per case; the first failure
		// message is kept for `detail=` and the returned detail string.
		// ------------------------------------------------------------------
		struct CaseLog
		{
			std::string firstFailure;
			int checks{ 0 };

			void require(bool condition, const std::string& message)
			{
				++checks;
				if (!condition && firstFailure.empty())
				{
					firstFailure = message;
				}
			}
			bool passed() const { return firstFailure.empty(); }
		};

		struct RunState
		{
			int failures{ 0 };
			std::string detail;
			std::uint64_t generation{ 0 };
			int peakActiveEffects{ 0 };
			int poolFullRejected{ 0 };
		};

		void emitCase(RunState& state, const char* id, const char* name, const CaseLog& log)
		{
			std::cout << "VFX check id=" << id << " case=" << name << " passed=" << (log.passed() ? "yes" : "no");
			if (!log.passed())
			{
				std::cout << " detail=" << log.firstFailure;
				++state.failures;
				if (!state.detail.empty()) state.detail += " | ";
				state.detail += std::string(id) + "/" + name + ": " + log.firstFailure;
			}
			std::cout << "\n";
		}

		void emitInfo(const std::string& text)
		{
			std::cout << "VFX perf info: " << text << "\n";
		}

		// ------------------------------------------------------------------
		// Deterministic source path shared by V12 and V14. The path stays
		// inside the default camera view (around the origin) so the full
		// effect is actually visible in the measured frames.
		// ------------------------------------------------------------------
		Sample sampleAt(Tick tick)
		{
			const double t = static_cast<double>(tick) / 60.0;
			Sample sample{};
			sample.tick = tick;
			sample.worldPosition = Vec3(2.2 * std::cos(0.8 * t), 0.9 * std::sin(1.1 * t), 0.35 * std::sin(0.6 * t));
			sample.velocity = Vec3(-1.76 * std::sin(0.8 * t), 0.99 * std::cos(1.1 * t), 0.21 * std::cos(0.6 * t));
			sample.arcLength = 0.8 * t;
			sample.segmentId = 1;
			return sample;
		}

		SourceFrame frameFor(const EffectId& id, Tick tick, const std::string& emitterKey)
		{
			SourceFrame frame{};
			frame.id = id;
			frame.sample = sampleAt(tick);
			frame.emitterKey = emitterKey;
			return frame;
		}

		EffectDesc makeDesc(const std::shared_ptr<const EffectRecipe>& recipe, std::uint32_t seed, const std::string& emitterKey, Tick startTick = 0)
		{
			EffectDesc desc{};
			desc.recipe = recipe;
			desc.seed = seed;
			desc.startTick = startTick;
			desc.timeDomain = TimeDomain::Simulation;
			desc.intensity = 1.0f;
			desc.spatialScale = 1.0f;
			desc.emitterKey = emitterKey;
			return desc;
		}

		// ------------------------------------------------------------------
		// Recipes: the real committed solar-eject file, plus a core-only copy
		// derived from it (id changed so it is a distinct validated recipe).
		// ------------------------------------------------------------------
		struct PerfRecipes
		{
			std::shared_ptr<const EffectRecipe> full;
			std::shared_ptr<const EffectRecipe> body;
			std::string source;
		};

		bool loadPerfRecipes(PerfRecipes& out, std::string& error)
		{
			namespace fs = std::filesystem;
			std::error_code ec;
			fs::path dir = fs::current_path(ec);
			if (ec)
			{
				error = "cannot read current directory: " + ec.message();
				return false;
			}
			fs::path found;
			for (int depth = 0; depth < 10; ++depth)
			{
				const fs::path candidate = dir / "Content" / "VFX" / "solar-eject.vfx";
				ec.clear();
				if (fs::is_regular_file(candidate, ec) && !ec)
				{
					found = candidate;
					break;
				}
				const fs::path parent = dir.parent_path();
				if (parent.empty() || parent == dir) break;
				dir = parent;
			}
			if (found.empty())
			{
				error = "Content/VFX/solar-eject.vfx not found from " + fs::current_path(ec).string();
				return false;
			}
			std::ifstream input(found, std::ios::binary);
			if (!input)
			{
				error = "cannot open " + found.string();
				return false;
			}
			std::ostringstream text;
			text << input.rdbuf();
			const Result<EffectRecipe> parsed = parseRecipe(text.str());
			if (!parsed)
			{
				error = "parse " + found.filename().string() + ": " + parsed.error.toString();
				return false;
			}
			out.full = std::make_shared<const EffectRecipe>(parsed.value);
			EffectRecipe bodyRecipe = parsed.value;
			bodyRecipe.id = "solar-eject-body";
			bodyRecipe.ribbon.reset();
			bodyRecipe.sparks.reset();
			const Result<void> validated = validateRecipe(bodyRecipe);
			if (!validated)
			{
				error = "validate body recipe: " + validated.error.toString();
				return false;
			}
			out.body = std::make_shared<const EffectRecipe>(bodyRecipe);
			out.source = found.filename().string();
			return true;
		}

		// ------------------------------------------------------------------
		// One rendered frame: a value copy of the VFX part of
		// RendererFrameStats plus the CPU wall time of the render call.
		// ------------------------------------------------------------------
		struct FrameSample
		{
			bool executed{ false };
			bool skipped{ false };
			std::string skipReason;
			std::string errorCode;
			bool depthValid{ false };
			bool deferredPath{ false };
			int activeEffects{ 0 };
			int visibleEffects{ 0 };
			int historyPoints{ 0 };
			int dropped{ 0 };
			int ribbonVertices{ 0 };
			int ribbonTriangles{ 0 };
			int ribbonDrawCalls{ 0 };
			int spriteInstances{ 0 };
			int spriteDrawCalls{ 0 };
			int drawCalls{ 0 };
			std::uint64_t uploadedBytes{ 0 };
			double cpuBuildMs{ 0.0 };
			double cpuUploadMs{ 0.0 };
			double cpuDrawMs{ 0.0 };
			bool gpuTimingAvailable{ false };
			bool gpuTimingPending{ false };
			double gpuTimeMs{ 0.0 };
			std::uint64_t gpuSourceFrameId{ 0 };
			std::uint64_t sceneGeneration{ 0 };
			std::uint64_t frameId{ 0 };
			double wallMs{ 0.0 };
			double updateMs{ 0.0 };
			double postMs{ 0.0 };
			int bodyMeshes{ 0 };
			// Bright-core screen coverage estimate in pixels (see
			// estimateCoreCoveragePx); -1 / false = not measurable.
			double coreCoveragePx{ -1.0 };
			bool coreCoverageValid{ false };
			int viewportWidth{ 0 };
			int viewportHeight{ 0 };

			static FrameSample from(const GLframework::RendererFrameStats& stats, double wallMsValue)
			{
				FrameSample sample{};
				sample.executed = stats.vfxExecuted;
				sample.skipped = stats.vfxSkipped;
				sample.skipReason = stats.vfxSkipReason != nullptr ? stats.vfxSkipReason : "";
				sample.errorCode = stats.vfxErrorCode != nullptr ? stats.vfxErrorCode : "";
				sample.depthValid = stats.vfxDepthValid;
				sample.deferredPath = stats.vfxDeferredPath;
				sample.activeEffects = stats.vfxActiveEffects;
				sample.visibleEffects = stats.vfxVisibleEffects;
				sample.historyPoints = stats.vfxHistoryPoints;
				sample.dropped = stats.vfxDropped;
				sample.ribbonVertices = stats.vfxRibbonVertices;
				sample.ribbonTriangles = stats.vfxRibbonTriangles;
				sample.ribbonDrawCalls = stats.vfxRibbonDrawCalls;
				sample.spriteInstances = stats.vfxSpriteInstances;
				sample.spriteDrawCalls = stats.vfxSpriteDrawCalls;
				sample.drawCalls = stats.vfxDrawCalls;
				sample.uploadedBytes = stats.vfxUploadedBytes;
				sample.cpuBuildMs = stats.vfxCpuBuildMs;
				sample.cpuUploadMs = stats.vfxCpuUploadMs;
				sample.cpuDrawMs = stats.vfxCpuDrawMs;
				sample.gpuTimingAvailable = stats.vfxGpuTimingAvailable;
				sample.gpuTimingPending = stats.vfxGpuTimingPending;
				sample.gpuTimeMs = stats.vfxGpuTimeMs;
				sample.gpuSourceFrameId = stats.vfxGpuSourceFrameId;
				sample.sceneGeneration = stats.vfxSceneGeneration;
				sample.frameId = stats.vfxFrameId;
				sample.wallMs = wallMsValue;
				return sample;
			}
		};

		// Estimate of the bright-core screen coverage, in pixels. It replicates
		// the VfxViewBuilder core radius rule: geometric radius (0.5 * diameter
		// * spatialScale), then the recipe's minPixels floor scaled by radiance
		// coverage and the maxPixels cap (worldPerPixel at the core's view
		// depth), then converts the final radius to pixels and sums
		// pi * radius_px^2 over the active cores whose centre projects into the
		// viewport. Overlapping discs are double-counted and the glow falloff
		// outside the core is not included, so the value is an estimate, never
		// a readback. -1 = not measurable (no snapshot, no viewport, or a
		// non-finite projection); the CSV writes n/a instead of a fabricated 0.
		double estimateCoreCoveragePx(const Camera* camera, const GL_VFX::WorldSnapshot* snapshot, int& viewportWidth, int& viewportHeight)
		{
			viewportWidth = 0;
			viewportHeight = 0;
			if (camera == nullptr || snapshot == nullptr) return -1.0;
			GLint viewport[4] = { 0, 0, 0, 0 };
			glGetIntegerv(GL_VIEWPORT, viewport);
			viewportWidth = static_cast<int>(viewport[2]);
			viewportHeight = static_cast<int>(viewport[3]);
			if (viewportWidth <= 0 || viewportHeight <= 0) return -1.0;
			const glm::mat4 projection = camera->getProjectionMatrix();
			const glm::mat4 view = camera->getViewMatrix();
			const glm::mat4 viewProjection = projection * view;
			const double pyy = std::abs(static_cast<double>(projection[1][1]));
			if (!std::isfinite(pyy) || pyy <= 1.0e-8) return -1.0;
			const bool orthographic = projection[3][3] > 0.5f;
			double total = 0.0;
			for (const EffectSnapshot& effect : snapshot->effects)
			{
				if (!effect.coreActive || effect.recipe == nullptr || !effect.recipe->core.has_value()) continue;
				const EffectRecipe& recipe = *effect.recipe;
				const CoreConfig& config = *recipe.core;
				const double baseRadius = static_cast<double>(effect.coreRadius);
				if (!(baseRadius > 0.0) || !std::isfinite(baseRadius) || !effect.corePosition.finite()) continue;
				const glm::dvec4 viewPosition = glm::dmat4(view) * glm::dvec4(effect.corePosition.x, effect.corePosition.y, effect.corePosition.z, 1.0);
				const double depth = -viewPosition.z;
				const double wpp = orthographic
					? 2.0 / (static_cast<double>(viewportHeight) * pyy)
					: 2.0 * std::max(depth, 1.0e-4) / (static_cast<double>(viewportHeight) * pyy);
				const bool wppUsable = wpp > 0.0 && std::isfinite(wpp);
				double radius = baseRadius;
				if (wppUsable)
				{
					const float age = std::clamp(effect.coreAgeNormalized, 0.0f, 1.0f);
					const double coverage = std::clamp(static_cast<double>(recipe.radiance.evaluate(age)), 0.0, 1.0);
					if (config.minPixels > 0.0f)
					{
						radius = std::max(radius, 0.5 * static_cast<double>(config.minPixels) * wpp * coverage);
					}
					if (config.maxPixels > 0.0f)
					{
						radius = std::min(radius, 0.5 * static_cast<double>(config.maxPixels) * wpp);
					}
				}
				if (!(radius > 1.0e-9) || !std::isfinite(radius)) continue;
				const glm::vec4 clip = viewProjection * glm::vec4(
					static_cast<float>(effect.corePosition.x), static_cast<float>(effect.corePosition.y), static_cast<float>(effect.corePosition.z), 1.0f);
				if (clip.w <= 1.0e-6f) continue;
				const float ndcX = clip.x / clip.w;
				const float ndcY = clip.y / clip.w;
				if (ndcX < -1.0f || ndcX > 1.0f || ndcY < -1.0f || ndcY > 1.0f) continue;
				double radiusPx = 0.0;
				if (wppUsable)
				{
					radiusPx = radius / wpp;
				}
				else if (!orthographic)
				{
					radiusPx = radius * pyy / static_cast<double>(clip.w) * (static_cast<double>(viewportHeight) * 0.5);
				}
				else
				{
					radiusPx = radius * pyy * static_cast<double>(viewportHeight) * 0.5;
				}
				if (!(radiusPx > 0.0) || !std::isfinite(radiusPx)) continue;
				total += 3.14159265358979323846 * radiusPx * radiusPx;
			}
			return total;
		}

		FrameSample renderFrame(GLframework::AppRuntimeContext& context, const FrameExtras* extras)
		{
			const std::shared_ptr<GLframework::Renderer> renderer = context.renderResources.renderer();
			const Clock::time_point start = Clock::now();
			RuntimeFrameRenderResourceAdapter::renderSceneColor(context.renderResources, context.cameraLights, extras);
			const Clock::time_point end = Clock::now();
			const double wallMs = std::chrono::duration<double, std::milli>(end - start).count();
			FrameSample sample{};
			if (!renderer)
			{
				sample.wallMs = wallMs;
			}
			else
			{
				sample = FrameSample::from(renderer->getLastFrameStats(), wallMs);
			}
			if (extras != nullptr && extras->snapshot != nullptr)
			{
				int viewportWidth = 0;
				int viewportHeight = 0;
				const double coverage = estimateCoreCoveragePx(context.cameraLights.camera, extras->snapshot, viewportWidth, viewportHeight);
				sample.viewportWidth = viewportWidth;
				sample.viewportHeight = viewportHeight;
				sample.coreCoverageValid = coverage >= 0.0 && std::isfinite(coverage);
				sample.coreCoveragePx = sample.coreCoverageValid ? coverage : -1.0;
			}
			return sample;
		}

		double medianOf(std::vector<double> values)
		{
			if (values.empty()) return 0.0;
			std::sort(values.begin(), values.end());
			const std::size_t n = values.size();
			if (n % 2 == 1) return values[n / 2];
			return 0.5 * (values[n / 2 - 1] + values[n / 2]);
		}

		double percentileOf(std::vector<double> values, double percentile)
		{
			if (values.empty()) return 0.0;
			std::sort(values.begin(), values.end());
			const double rank = std::ceil(percentile * static_cast<double>(values.size()));
			const std::size_t index = rank <= 1.0 ? 0 : static_cast<std::size_t>(rank) - 1;
			return values[std::min(index, values.size() - 1)];
		}

		// ------------------------------------------------------------------
		// Camera helpers for the paused-camera case. The view matrix is
		// lookAt(mPosition, mPosition + cross(mUp, mRight), mUp), so an orbit
		// pose is (r sin yaw, height, r cos yaw) with up = +Y and
		// right = cross(front, up).
		// ------------------------------------------------------------------
		struct CameraPose
		{
			glm::vec3 position{};
			glm::vec3 up{};
			glm::vec3 right{};
			bool valid{ false };
		};

		CameraPose saveCameraPose(const Camera* camera)
		{
			CameraPose pose{};
			if (camera != nullptr)
			{
				pose.position = camera->mPosition;
				pose.up = camera->mUp;
				pose.right = camera->mRight;
				pose.valid = true;
			}
			return pose;
		}

		void restoreCameraPose(Camera* camera, const CameraPose& pose)
		{
			if (camera != nullptr && pose.valid)
			{
				camera->mPosition = pose.position;
				camera->mUp = pose.up;
				camera->mRight = pose.right;
			}
		}

		glm::vec3 placeOrbitCamera(Camera* camera, float yawRadians, float distance, float height)
		{
			if (camera == nullptr) return glm::vec3(0.0f);
			const glm::vec3 position(distance * std::sin(yawRadians), height, distance * std::cos(yawRadians));
			const glm::vec3 up(0.0f, 1.0f, 0.0f);
			const glm::vec3 front = glm::normalize(glm::vec3(0.0f) - position);
			const glm::vec3 right = glm::normalize(glm::cross(front, up));
			camera->mPosition = position;
			camera->mUp = up;
			camera->mRight = right;
			return front;
		}

		std::uint64_t viewSignature(const glm::vec3& front)
		{
			const auto quantize = [](float value) -> std::uint64_t {
				return static_cast<std::uint64_t>(static_cast<std::int64_t>(std::llround(static_cast<double>(value) * 1000.0)) + 2000000);
			};
			return (quantize(front.x) << 42) ^ (quantize(front.y) << 21) ^ quantize(front.z);
		}

		// ==================================================================
		// V14 — core/GL lifecycle (pure CPU parts run first, no GL needed)
		// ==================================================================

		// 100 generations: each generation spawns effect A, runs it to Drain
		// retirement, then spawns effect B into the same (just freed) slot to
		// prove in-generation slot reuse bumps slotGeneration by one. Every
		// effect delivers Spawned / EmissionStopped / Retired exactly once and
		// the live count returns to zero. A new generation starts from a fresh
		// slot pool (slotGeneration restarts at 1) and rejects the previous
		// generation's handle with StaleHandle.
		void caseLifecycle100(const PerfRecipes& recipes, RunState& state, CaseLog& log, std::string& summary)
		{
			VfxSession session;
			const int cycles = 100;
			int totalSpawned = 0;
			int totalRetired = 0;
			int totalEvents = 0;
			int slotReuseWithinGeneration = 0;
			std::uint32_t peakLive = 0;
			std::uint32_t slotCapacity = kEffectSlotCapacity;
			bool capacityConstant = true;
			EffectId previousId{};

			struct EventCounts
			{
				int spawned{ 0 };
				int stopped{ 0 };
				int retired{ 0 };
			};
			const auto drainCount = [&](EventCounts& counts)
			{
				VectorEventSink sink;
				session.drainEvents(sink);
				for (const EffectEvent& event : sink.events)
				{
					if (event.kind == EffectEventKind::Spawned) ++counts.spawned;
					else if (event.kind == EffectEventKind::EmissionStopped) ++counts.stopped;
					else if (event.kind == EffectEventKind::Retired) ++counts.retired;
					++totalEvents;
				}
			};
			const auto observe = [&](const std::string& tag) -> bool
			{
				const WorldSnapshot snapshot = session.snapshot();
				peakLive = std::max(peakLive, snapshot.stats.liveEffects);
				if (snapshot.stats.slotCapacity != kEffectSlotCapacity)
				{
					capacityConstant = false;
					slotCapacity = snapshot.stats.slotCapacity;
				}
				if (snapshot.stats.liveEffects > kEffectSlotCapacity)
				{
					log.require(false, tag + "live effects exceeded the fixed slot capacity");
					return false;
				}
				return true;
			};

			for (int cycle = 0; cycle < cycles && log.passed(); ++cycle)
			{
				const std::string tag = "cycle " + std::to_string(cycle) + ": ";
				const std::uint64_t generation = ++state.generation;
				PreparedVfx prepared{};
				prepared.recipes = { recipes.full };
				prepared.fromScene = false;
				session.adopt(std::move(prepared), generation);
				log.require(session.active(), tag + "session must be active after adopt");
				log.require(session.generation() == generation, tag + "session generation must be the adopted one");
				log.require(session.world().liveCount() == 0, tag + "a fresh generation must start with zero live effects");

				if (previousId.valid())
				{
					const Result<void> stale = session.stop(previousId, StopMode::Immediate, StopReason::Cancelled);
					log.require(!stale && stale.error.code == ErrorCode::StaleHandle,
						tag + "previous-generation handle must be rejected with StaleHandle, got " + (stale ? std::string("success") : stale.error.toString()));
				}

				// ---- Effect A: spawn, run, Drain at tick 24, retire. --------
				const Result<EffectId> spawnedA = session.spawn(makeDesc(recipes.full, static_cast<std::uint32_t>(cycle + 1), "verify:lifecycle-a"));
				if (!spawnedA)
				{
					log.require(false, tag + "spawn A failed: " + spawnedA.error.toString());
					break;
				}
				const EffectId idA = spawnedA.value;
				++totalSpawned;
				log.require(idA.valid() && idA.sessionGeneration == generation, tag + "spawned handle must be valid and belong to the new generation");
				log.require(idA.slotGeneration == 1, tag + "a fresh generation must start its slot pool at slotGeneration 1, got " + std::to_string(idA.slotGeneration));
				EventCounts countsA{};
				drainCount(countsA);
				const Tick stopTick = 24;
				Tick retiredAt = -1;
				for (Tick tick = 0; tick < 400; ++tick)
				{
					if (tick == stopTick)
					{
						const Result<void> stopped = session.stop(idA, StopMode::Drain, StopReason::Completed);
						if (!stopped)
						{
							log.require(false, tag + "stop(Drain) at tick " + std::to_string(tick) + " failed: " + stopped.error.toString());
							break;
						}
					}
					std::vector<SourceFrame> sources;
					if (tick < stopTick) sources.push_back(frameFor(idA, tick, "verify:lifecycle-a"));
					const Result<void> stepped = session.step(tick, sources);
					if (!stepped)
					{
						log.require(false, tag + "step(" + std::to_string(tick) + ") failed: " + stepped.error.toString());
						break;
					}
					drainCount(countsA);
					if (!observe(tag)) break;
					if (countsA.retired > 0 && session.world().liveCount() == 0)
					{
						retiredAt = tick;
						break;
					}
				}
				log.require(retiredAt >= 0, tag + "effect A must retire and return the live count to zero within 400 ticks");
				log.require(countsA.spawned == 1, tag + "effect A: Spawned event must be delivered exactly once, got " + std::to_string(countsA.spawned));
				log.require(countsA.stopped == 1, tag + "effect A: EmissionStopped event must be delivered exactly once, got " + std::to_string(countsA.stopped));
				log.require(countsA.retired == 1, tag + "effect A: Retired event must be delivered exactly once, got " + std::to_string(countsA.retired));
				totalRetired += countsA.retired;
				const WorldSnapshot afterA = session.snapshot();
				log.require(afterA.effects.empty() && afterA.stats.liveEffects == 0, tag + "the retired effect A must leave no live effect");
				log.require(afterA.events.empty(), tag + "effect A events must have been fully drained");
				log.require(afterA.stats.retiredEffects == 1, tag + "retiredEffects must be exactly 1 after A, got " + std::to_string(afterA.stats.retiredEffects));

				// ---- Effect B: same generation, reuses A's slot. -----------
				const Tick reuseStart = session.world().nextTick();
				const Result<EffectId> spawnedB = session.spawn(makeDesc(recipes.full, static_cast<std::uint32_t>(200 + cycle), "verify:lifecycle-b", reuseStart));
				if (!spawnedB)
				{
					log.require(false, tag + "spawn B (slot reuse) failed: " + spawnedB.error.toString());
					break;
				}
				const EffectId idB = spawnedB.value;
				++totalSpawned;
				log.require(idB != idA, tag + "a reused slot must produce a new handle");
				log.require(idB.sessionGeneration == generation, tag + "effect B must belong to the same generation");
				if (idB.slot == idA.slot)
				{
					++slotReuseWithinGeneration;
					log.require(idB.slotGeneration == idA.slotGeneration + 1,
						tag + "a reused slot must bump slotGeneration by exactly one, got " + std::to_string(idA.slotGeneration) + " -> " + std::to_string(idB.slotGeneration));
				}
				else
				{
					log.require(false, tag + "effect B must take the slot freed by A (slot " + std::to_string(idA.slot) + "), got slot " + std::to_string(idB.slot));
				}
				EventCounts countsB{};
				drainCount(countsB);
				const Result<void> stepB = session.step(reuseStart, { frameFor(idB, reuseStart, "verify:lifecycle-b") });
				log.require(static_cast<bool>(stepB), tag + "effect B step failed: " + stepB.error.toString());
				const Result<void> stopB = session.stop(idB, StopMode::Immediate, StopReason::OwnerRemoved);
				log.require(static_cast<bool>(stopB), tag + "effect B immediate stop failed: " + stopB.error.toString());
				drainCount(countsB);
				observe(tag);
				const WorldSnapshot afterB = session.snapshot();
				log.require(afterB.effects.empty() && afterB.stats.liveEffects == 0, tag + "the immediately stopped effect B must leave no live effect");
				log.require(afterB.stats.retiredEffects == 2, tag + "retiredEffects must be 2 after B, got " + std::to_string(afterB.stats.retiredEffects));
				log.require(countsB.spawned == 1, tag + "effect B: Spawned event must be delivered exactly once, got " + std::to_string(countsB.spawned));
				log.require(countsB.stopped == 1, tag + "effect B: EmissionStopped event must be delivered exactly once, got " + std::to_string(countsB.stopped));
				log.require(countsB.retired == 1, tag + "effect B: Retired event must be delivered exactly once, got " + std::to_string(countsB.retired));
				totalRetired += countsB.retired;
				log.require(afterB.events.empty(), tag + "effect B events must have been fully drained");
				log.require(afterB.stats.slotCapacity == kEffectSlotCapacity, tag + "slot capacity must stay " + std::to_string(kEffectSlotCapacity));

				// The handle of the slot A used before reuse must now be stale.
				const Result<void> staleA = session.stop(idA, StopMode::Immediate, StopReason::Cancelled);
				log.require(!staleA && staleA.error.code == ErrorCode::StaleHandle,
					tag + "the old handle of the reused slot must be rejected with StaleHandle, got " + (staleA ? std::string("success") : staleA.error.toString()));
				previousId = idB;
			}

			log.require(totalSpawned == cycles * 2, "expected " + std::to_string(cycles * 2) + " spawned effects, got " + std::to_string(totalSpawned));
			log.require(totalRetired == cycles * 2, "expected " + std::to_string(cycles * 2) + " retired effects, got " + std::to_string(totalRetired));
			log.require(totalEvents == cycles * 6, "expected 6 events per cycle (3 per effect), got " + std::to_string(totalEvents));
			log.require(slotReuseWithinGeneration == cycles, "every cycle must reuse A's slot for B (" + std::to_string(cycles) + " times), got " + std::to_string(slotReuseWithinGeneration));
			log.require(peakLive == 1, "one live effect at a time must keep the peak live count at 1, got " + std::to_string(peakLive));
			log.require(capacityConstant, "slot capacity must stay constant at 32, saw " + std::to_string(slotCapacity));
			state.peakActiveEffects = std::max(state.peakActiveEffects, static_cast<int>(peakLive));

			summary = "lifecycle100: generations=" + std::to_string(cycles) + " spawned=" + std::to_string(totalSpawned) + " retired=" + std::to_string(totalRetired)
				+ " events=" + std::to_string(totalEvents) + " slotReuseWithinGeneration=" + std::to_string(slotReuseWithinGeneration) + " peakLive=" + std::to_string(peakLive)
				+ " slotCapacity=" + std::to_string(slotCapacity);
		}

		// 20 alternating scene switches: solar scene (effect spawned, runs and
		// retires) <-> normal scene (empty prepared set, VFX idle). Every
		// switch must start from an empty generation, reject the previous
		// generation's handle and never leak a live effect.
		void caseSceneSwitches(const PerfRecipes& recipes, RunState& state, CaseLog& log, std::string& summary)
		{
			VfxSession session;
			const int switches = 20;
			int solarCount = 0;
			int normalCount = 0;
			int solarRetired = 0;
			int staleRejected = 0;
			std::uint32_t peakLive = 0;
			EffectId liveFromPrevious{};

			for (int index = 0; index < switches && log.passed(); ++index)
			{
				const std::string tag = "switch " + std::to_string(index) + ": ";
				const bool solar = (index % 2 == 0);
				const std::uint64_t generation = ++state.generation;
				PreparedVfx prepared{};
				if (solar)
				{
					prepared.recipes = { recipes.full, recipes.body };
				}
				session.adopt(std::move(prepared), generation);
				log.require(session.active() && session.generation() == generation, tag + "adopt must commit the new generation");
				log.require(session.world().liveCount() == 0, tag + "a new scene generation must start with no live effects");

				if (liveFromPrevious.valid())
				{
					const Result<void> stale = session.stop(liveFromPrevious, StopMode::Immediate, StopReason::Cancelled);
					const bool isStale = !stale && stale.error.code == ErrorCode::StaleHandle;
					log.require(isStale, tag + "the previous scene's handle must be rejected with StaleHandle, got " + (stale ? std::string("success") : stale.error.toString()));
					if (isStale) ++staleRejected;
					liveFromPrevious = EffectId{};
				}

				if (!solar)
				{
					++normalCount;
					const FrameExtras idle = session.freeze(generation * 100000ull + 1ull);
					log.require(idle.hasVfx() && idle.snapshot != nullptr && idle.snapshot->effects.empty() && idle.snapshot->stats.liveEffects == 0,
						tag + "a normal scene must freeze to a snapshot with no effects");
					const WorldSnapshot snap = session.snapshot();
					log.require(snap.effects.empty() && snap.stats.liveEffects == 0, tag + "a normal scene must hold no live effect");
					continue;
				}

				++solarCount;
				const Result<EffectId> spawned = session.spawn(makeDesc(recipes.full, static_cast<std::uint32_t>(100 + index), "verify:solar"));
				if (!spawned)
				{
					log.require(false, tag + "spawn failed: " + spawned.error.toString());
					break;
				}
				const EffectId id = spawned.value;
				liveFromPrevious = id;
				const Tick stopTick = 30;
				int retired = 0;
				VectorEventSink sink;
				for (Tick tick = 0; tick < 400; ++tick)
				{
					if (tick == stopTick)
					{
						const Result<void> stopped = session.stop(id, StopMode::Drain, StopReason::Completed);
						if (!stopped)
						{
							log.require(false, tag + "stop(Drain) at tick " + std::to_string(tick) + " failed: " + stopped.error.toString());
							break;
						}
					}
					std::vector<SourceFrame> sources;
					if (tick < stopTick) sources.push_back(frameFor(id, tick, "verify:solar"));
					const Result<void> stepped = session.step(tick, sources);
					if (!stepped)
					{
						log.require(false, tag + "step(" + std::to_string(tick) + ") failed: " + stepped.error.toString());
						break;
					}
					sink.events.clear();
					session.drainEvents(sink);
					for (const EffectEvent& event : sink.events)
					{
						if (event.kind == EffectEventKind::Retired) ++retired;
					}
					const WorldSnapshot snap = session.snapshot();
					peakLive = std::max(peakLive, snap.stats.liveEffects);
					if (retired > 0 && snap.stats.liveEffects == 0) break;
				}
				log.require(retired == 1 && session.world().liveCount() == 0, tag + "the solar effect must retire before the next scene switch");
				if (retired == 1) ++solarRetired;
			}

			session.shutdown();
			log.require(!session.active() && session.world().liveCount() == 0, "after 20 scene switches shutdown must leave no live effects");
			log.require(solarCount == switches / 2 && normalCount == switches / 2, "expected 10 solar and 10 normal scenes");
			log.require(solarRetired == solarCount, "every solar scene effect must retire, retired " + std::to_string(solarRetired) + "/" + std::to_string(solarCount));
			log.require(staleRejected == solarCount, "every switch after a solar scene must reject the previous generation's handle, rejected " + std::to_string(staleRejected) + "/" + std::to_string(solarCount));
			state.peakActiveEffects = std::max(state.peakActiveEffects, static_cast<int>(peakLive));

			summary = "sceneSwitches20: switches=" + std::to_string(switches) + " solar=" + std::to_string(solarCount) + " normal=" + std::to_string(normalCount)
				+ " retired=" + std::to_string(solarRetired) + " staleRejected=" + std::to_string(staleRejected) + " peakLive=" + std::to_string(peakLive);
		}

		// Stale-handle rejection in all four shapes: retired handle, old
		// handle of a reused slot, handle from a previous generation, and a
		// handle after session shutdown.
		void caseStaleHandles(const PerfRecipes& recipes, RunState& state, CaseLog& log, std::string& summary)
		{
			int staleRejected = 0;
			const auto expectStale = [&](const Result<void>& result, const std::string& label)
			{
				const bool isStale = !result && result.error.code == ErrorCode::StaleHandle;
				log.require(isStale, label + " must be rejected with StaleHandle, got " + (result ? std::string("success") : result.error.toString()));
				if (isStale) ++staleRejected;
			};

			VfxSession session;

			// (1) retired handle: the core-only recipe retires immediately on Drain.
			session.adopt(PreparedVfx{ { recipes.body }, {}, false }, ++state.generation);
			const Result<EffectId> firstSpawn = session.spawn(makeDesc(recipes.body, 21u, "verify:stale"));
			if (!firstSpawn)
			{
				log.require(false, "stale fixture spawn failed: " + firstSpawn.error.toString());
				return;
			}
			const EffectId firstId = firstSpawn.value;
			const Result<void> firstStep = session.step(0, { frameFor(firstId, 0, "verify:stale") });
			log.require(static_cast<bool>(firstStep), "stale fixture step failed: " + firstStep.error.toString());
			const Result<void> firstStop = session.stop(firstId, StopMode::Drain, StopReason::Completed);
			log.require(static_cast<bool>(firstStop), "the first stop failed: " + firstStop.error.toString());
			log.require(session.world().liveCount() == 0, "the core-only effect must retire immediately on Drain");
			expectStale(session.stop(firstId, StopMode::Drain, StopReason::Completed), "stop on a retired handle");
			expectStale(session.step(1, { frameFor(firstId, 1, "verify:stale") }), "a source frame for a retired handle");

			// (2) slot reuse: the next spawn takes the same slot with a new slot generation.
			const Result<EffectId> reusedSpawn = session.spawn(makeDesc(recipes.full, 22u, "verify:stale-reuse", 1));
			if (!reusedSpawn)
			{
				log.require(false, "reuse spawn failed: " + reusedSpawn.error.toString());
				return;
			}
			const EffectId reusedId = reusedSpawn.value;
			log.require(reusedId != firstId, "a reused slot must produce a new handle");
			log.require(reusedId.slot == firstId.slot && reusedId.slotGeneration == firstId.slotGeneration + 1, "a reused slot must bump slotGeneration by one");
			expectStale(session.stop(firstId, StopMode::Drain, StopReason::Completed), "stop on the old handle after slot reuse");
			for (Tick tick = 1; tick <= 5; ++tick)
			{
				const Result<void> stepped = session.step(tick, { frameFor(reusedId, tick, "verify:stale-reuse") });
				if (!stepped)
				{
					log.require(false, "reuse step(" + std::to_string(tick) + ") failed: " + stepped.error.toString());
					break;
				}
			}
			log.require(session.world().liveCount() == 1, "the reused effect must be live before the generation switch");

			// (3) cross-generation: adopting a new generation invalidates the live handle.
			session.adopt(PreparedVfx{ { recipes.full }, {}, false }, ++state.generation);
			log.require(session.world().liveCount() == 0, "a new generation must start empty");
			expectStale(session.stop(reusedId, StopMode::Drain, StopReason::Completed), "stop on a handle from the previous generation");
			expectStale(session.step(0, { frameFor(reusedId, 0, "verify:stale-reuse") }), "a source frame from the previous generation");

			// (4) after shutdown even a live handle is rejected and the world is empty.
			const Result<EffectId> liveSpawn = session.spawn(makeDesc(recipes.full, 23u, "verify:stale-live"));
			if (!liveSpawn)
			{
				log.require(false, "post-switch spawn failed: " + liveSpawn.error.toString());
				return;
			}
			const Result<void> liveStep = session.step(0, { frameFor(liveSpawn.value, 0, "verify:stale-live") });
			log.require(static_cast<bool>(liveStep), "post-switch step failed: " + liveStep.error.toString());
			session.shutdown();
			log.require(session.world().liveCount() == 0, "shutdown must drop live effects");
			expectStale(session.stop(liveSpawn.value, StopMode::Drain, StopReason::Completed), "stop on a handle after session shutdown");
			// shutdown() resets the world to tick 0, so the probe steps tick 0.
			expectStale(session.step(0, { frameFor(liveSpawn.value, 0, "verify:stale-live") }), "a source frame after session shutdown");
			log.require(staleRejected == 7, "expected 7 stale-handle rejections, got " + std::to_string(staleRejected));

			summary = "staleHandles: rejected=" + std::to_string(staleRejected) + " shapes=retired,reusedSlot,previousGeneration,afterShutdown";
		}

		// Fill all 32 slots, prove the 33rd spawn is rejected with
		// CapacityExceeded, then drain everything and prove the pool is
		// reusable in a new generation.
		void caseCapacityStable(const PerfRecipes& recipes, RunState& state, CaseLog& log, std::string& summary)
		{
			VfxSession session;
			session.adopt(PreparedVfx{ { recipes.full }, {}, false }, ++state.generation);
			std::vector<EffectId> ids;
			ids.reserve(kEffectSlotCapacity);
			for (std::uint32_t index = 0; index < kEffectSlotCapacity; ++index)
			{
				const Result<EffectId> spawned = session.spawn(makeDesc(recipes.full, 200u + index, ""));
				if (!spawned)
				{
					log.require(false, "pool spawn " + std::to_string(index) + " failed: " + spawned.error.toString());
					return;
				}
				ids.push_back(spawned.value);
			}
			log.require(session.world().liveCount() == kEffectSlotCapacity, "the pool must hold " + std::to_string(kEffectSlotCapacity) + " live effects, got " + std::to_string(session.world().liveCount()));
			log.require(static_cast<int>(ids.size()) == static_cast<int>(kEffectSlotCapacity), "expected 32 handles");

			const Result<EffectId> overflow = session.spawn(makeDesc(recipes.full, 9999u, ""));
			const bool overflowRejected = !overflow && overflow.error.code == ErrorCode::CapacityExceeded;
			state.poolFullRejected = overflowRejected ? 1 : 0;
			log.require(overflowRejected, "the 33rd spawn must be rejected with CapacityExceeded, got " + (overflow ? std::string("success") : overflow.error.toString()));
			log.require(session.world().liveCount() == kEffectSlotCapacity, "a rejected spawn must not change the live count");

			const int warmupTicks = 10;
			for (Tick tick = 0; tick < warmupTicks; ++tick)
			{
				std::vector<SourceFrame> sources;
				sources.reserve(ids.size());
				for (const EffectId& id : ids) sources.push_back(frameFor(id, tick, ""));
				const Result<void> stepped = session.step(tick, sources);
				if (!stepped)
				{
					log.require(false, "pool step(" + std::to_string(tick) + ") failed: " + stepped.error.toString());
					return;
				}
				const WorldSnapshot snap = session.snapshot();
				log.require(snap.stats.liveEffects == kEffectSlotCapacity, "live count must stay at 32 while stepping the full pool");
				log.require(snap.stats.slotCapacity == kEffectSlotCapacity, "slot capacity must stay 32 while stepping the full pool");
			}

			const WorldSnapshot full = session.snapshot();
			log.require(full.effects.size() == kEffectSlotCapacity, "the full-pool snapshot must contain 32 effect snapshots, got " + std::to_string(full.effects.size()));
			log.require(full.stats.activeEffects == kEffectSlotCapacity, "the full-pool snapshot must report 32 active effects, got " + std::to_string(full.stats.activeEffects));

			for (const EffectId& id : ids)
			{
				const Result<void> stopped = session.stop(id, StopMode::Immediate, StopReason::OwnerRemoved);
				if (!stopped)
				{
					log.require(false, "immediate stop failed: " + stopped.error.toString());
					return;
				}
			}
			log.require(session.world().liveCount() == 0, "the pool must be empty right after the immediate stops");
			const Result<void> finalStep = session.step(warmupTicks, {});
			log.require(static_cast<bool>(finalStep), "the step after immediate stops failed: " + finalStep.error.toString());
			const WorldSnapshot drained = session.snapshot();
			log.require(drained.stats.liveEffects == 0 && drained.effects.empty(), "the drained snapshot must hold no effect");
			log.require(drained.stats.retiredEffects == kEffectSlotCapacity, "retiredEffects must equal 32, got " + std::to_string(drained.stats.retiredEffects));

			// The pool is reusable in a new generation.
			session.adopt(PreparedVfx{ { recipes.full }, {}, false }, ++state.generation);
			const Result<EffectId> again = session.spawn(makeDesc(recipes.full, 4242u, ""));
			log.require(static_cast<bool>(again), "the pool must accept a spawn again in a new generation");
			if (again)
			{
				log.require(again.value.valid() && again.value.sessionGeneration == session.generation(), "the post-drain handle must belong to the new generation");
			}

			summary = "capacityStable: capacity=" + std::to_string(kEffectSlotCapacity) + " overflow=CapacityExceeded retired=32 reused=yes";
		}

		// Releasing the VFX GL objects is repeatable and the next rendered
		// frame rebuilds them lazily. Also checks session shutdown is
		// repeatable and drops every live effect.
		void caseResourcesReleased(GLframework::AppRuntimeContext& context, const PerfRecipes& recipes, RunState& state, CaseLog& log, std::string& summary)
		{
			VfxSession session;
			session.adopt(PreparedVfx{ { recipes.full }, {}, false }, ++state.generation);
			const Result<EffectId> spawned = session.spawn(makeDesc(recipes.full, 5u, "verify:release"));
			log.require(static_cast<bool>(spawned), "release fixture spawn failed: " + spawned.error.toString());
			if (spawned)
			{
				const Result<void> stepped = session.step(0, { frameFor(spawned.value, 0, "verify:release") });
				log.require(static_cast<bool>(stepped), "release fixture step failed: " + stepped.error.toString());
			}
			session.shutdown();
			session.shutdown();
			log.require(!session.active(), "shutdown must deactivate the session");
			log.require(session.world().liveCount() == 0, "shutdown must leave zero live effects");
			const WorldSnapshot snap = session.snapshot();
			log.require(snap.effects.empty(), "the shutdown snapshot must contain no effects");
			log.require(snap.events.empty(), "the shutdown snapshot must contain no pending events");
			const FrameExtras idle = session.freeze(1);
			log.require(!idle.hasVfx(), "a shut-down session must freeze to an empty frame");

			RuntimeFrameRenderResourceAdapter::releaseVfxResources(context.renderResources);
			RuntimeFrameRenderResourceAdapter::releaseVfxResources(context.renderResources);

			const std::uint64_t generation = ++state.generation;
			VfxSession fresh;
			fresh.adopt(PreparedVfx{ { recipes.full }, {}, false }, generation);
			const Result<EffectId> respawned = fresh.spawn(makeDesc(recipes.full, 6u, "verify:release"));
			log.require(static_cast<bool>(respawned), "re-spawn after VFX release failed: " + respawned.error.toString());
			if (respawned)
			{
				// Advance the effect a few ticks first so the ribbon has more
				// than one centerline point and therefore real triangles.
				int steppedTicks = 0;
				for (Tick tick = 0; tick < 8; ++tick)
				{
					const Result<void> stepped = fresh.step(tick, { frameFor(respawned.value, tick, "verify:release") });
					if (!stepped)
					{
						log.require(false, "re-step(" + std::to_string(tick) + ") failed: " + stepped.error.toString());
						break;
					}
					++steppedTicks;
				}
				log.require(steppedTicks == 8, "expected 8 steps after VFX release, got " + std::to_string(steppedTicks));
				int rendered = 0;
				int executed = 0;
				for (int index = 0; index < 3; ++index)
				{
					const FrameExtras extras = fresh.freeze(generation * 100000ull + static_cast<std::uint64_t>(index + 1));
					const FrameSample sample = renderFrame(context, &extras);
					++rendered;
					if (sample.executed) ++executed;
					log.require(sample.executed && !sample.skipped, "frame " + std::to_string(index) + " after VFX release must execute VFX (skip=" + sample.skipReason + ", error=" + sample.errorCode + ")");
					log.require(sample.errorCode == "None", "frame " + std::to_string(index) + " after VFX release error: " + sample.errorCode);
					log.require(sample.drawCalls > 0 && sample.ribbonDrawCalls > 0 && sample.spriteDrawCalls > 0, "frame " + std::to_string(index) + " after VFX release must draw ribbon and sprites");
					log.require(sample.activeEffects == 1 && sample.visibleEffects >= 1, "frame " + std::to_string(index) + " after VFX release must keep the single effect visible");
				}
				log.require(rendered == 3 && executed == 3, "expected 3 executed frames after VFX release, got " + std::to_string(executed) + "/" + std::to_string(rendered));
			}
			fresh.shutdown();
			RuntimeFrameRenderResourceAdapter::releaseVfxResources(context.renderResources);
			RuntimeFrameRenderResourceAdapter::releaseVfxResources(context.renderResources);

			summary = "resourcesReleased: shutdownTwice=yes releaseTwice=yes rebuildSteps=8 rebuildFrames=3 rebuildExecuted=3";
		}

		// ==================================================================
		// V12 — real-renderer measurements
		// ==================================================================

		struct PerfMeasurement
		{
			static constexpr int kGroups = 3;
			static constexpr int kRounds = 3;
			// samples[group][round], group: 0 = off, 1 = body, 2 = full
			std::vector<FrameSample> samples[kGroups][kRounds];
			std::string order[kRounds] = { "ABC", "BCA", "CAB" };
			int warmupFrames{ 8 };
			int measuredTicks{ 16 };
			bool sequenceOk{ false };
			unsigned int flightSeed{ 0 };
			Tick emitTick{ 0 };
			std::string sequenceError;
		};

		// Use the same generated solar system, camera, mesh group and analytic
		// flight for all three arms. Only C runs the actual VFX session.
		bool runGroupSequence(GLframework::AppRuntimeContext& context,
			GL_SOLAR::SolarSystemBuildResult& build, const GL_SOLAR::FlightPlan& plan,
			int group, std::uint64_t generation, int warmup, int measured,
			std::vector<FrameSample>& out, std::string& error)
		{
			out.clear();
			const int total = warmup + measured;
			const GL_SOLAR::SolarFlight flight(plan);
			auto rock = group == 1 ? makeSolarEjectionRockMesh(build, plan.referenceGroup) : nullptr;
			VfxSolarHost host;
			GL_SOLAR::EjectionSettings settings{};
			settings.present = true;
			settings.enabled = true;
			settings.seed = static_cast<int>(plan.seed);
			settings.fallProbability = 1.0f;
			settings.savedTick = plan.emitTick;
			settings.savedTickExplicit = true;
			build.simulationTimeSeconds = 0.0f;
			if (group == 2)
			{
				const auto applied = host.applySceneState(settings, build, true, 0.0, 1337);
				if (!applied) { error = applied.error.toString(); return false; }
			}
			if (group == 1 && !rock) { error = "rock mesh unavailable"; return false; }
			glFinish(); // drain the previous group before the warmup
			for (Tick tick = 0; tick < total; ++tick)
			{
				const auto frameStart = Clock::now();
				build.simulationTimeSeconds = static_cast<float>(secondsFromTick(plan.emitTick + tick));
				GL_SOLAR::advanceSolarBodies(build, 0.0f);
				GL_SOLAR::prepareSolarBelt(build, context.cameraLights.camera);
				const auto updateStart = Clock::now();
				const auto frameId = generation * 100000ull + static_cast<std::uint64_t>(tick + 1);
				FrameExtras extras{};
				extras.sceneGeneration = generation;
				extras.frameId = frameId;
				if (group == 1)
				{
					const auto pos = flight.bodyPosition(plan.emitTick + tick);
					if (!pos) { error = pos.error.toString(); return false; }
					rock->setPosition(glm::vec3(pos.value.x, pos.value.y, pos.value.z));
					rock->setScale(glm::vec3(static_cast<float>(plan.bodyScale)));
					extras.extraMeshes.push_back(rock);
				}
				else if (group == 2)
				{
					// The host clock is anchored at savedTick, use relative seconds.
					const float solarSeconds = build.simulationTimeSeconds;
					build.simulationTimeSeconds = static_cast<float>(secondsFromTick(tick));
					host.advance(build, true, &context);
					build.simulationTimeSeconds = solarSeconds;
					const auto* frozen = host.beginFrame(frameId);
					if (!frozen) { error = "flight did not produce a frozen frame"; return false; }
					extras = *frozen;
				}
				const auto updateEnd = Clock::now();
				FrameSample sample = renderFrame(context, &extras);
				const auto postStart = Clock::now();
				RuntimeFrameRenderResourceAdapter::resolveSceneColor(context.renderResources);
				RuntimeFrameRenderResourceAdapter::renderBloom(context.renderResources, context.profiles.postProcessSettings());
				const auto& targets = context.renderResources.frameRenderTargets();
				RuntimeFrameRenderResourceAdapter::renderScreenComposite(context.renderResources,
					context.profiles.postProcessSettings(), targets.getWidth(), targets.getHeight());
				const auto end = Clock::now();
				sample.updateMs = std::chrono::duration<double, std::milli>(updateEnd - updateStart).count();
				sample.postMs = std::chrono::duration<double, std::milli>(end - postStart).count();
				sample.wallMs = std::chrono::duration<double, std::milli>(end - frameStart).count();
				sample.bodyMeshes = static_cast<int>(extras.extraMeshes.size());
				sample.viewportWidth = targets.getWidth();
				sample.viewportHeight = targets.getHeight();
				if (tick >= warmup) out.push_back(sample);
			}
			glFinish();
			const auto& targets = context.renderResources.frameRenderTargets();
			const char* names[] = { "off", "body", "full" };
			if (!RuntimeVerificationCapture::captureDefaultFramebuffer(
				std::string("out/vfx_perf_solar_") + names[group] + ".ppm",
				targets.getWidth(), targets.getHeight()))
			{
				error = "failed to capture measured solar scene";
				return false;
			}
			return true;
		}

		bool runInterleaved(GLframework::AppRuntimeContext& context, const PerfRecipes&, PerfMeasurement& out)
		{
			const auto oldScene = context.renderResources.sceneOffScreen();
			const auto oldLights = context.cameraLights;
			auto scene = std::make_shared<GLframework::Scene>();
			GL_SOLAR::SolarSystemBuildOptions options{};
			options.beltEnabled = true;
			auto build = GL_SOLAR::buildSolarSystem(*context.renderResources.renderer(), *scene, options);
			const auto belt = snapshotBeltFromBuild(build);
			GL_SOLAR::EjectionParameters parameters{};
			parameters.fallProbability = 1.0f;
			GL_SOLAR::FlightPlan plan{};
			for (unsigned int seed = 2468; seed < 2568; ++seed)
			{
				parameters.seed = seed;
				const auto planned = GL_SOLAR::SolarEjectionSource(parameters, 0).plan(0, belt);
				if (planned && planned.value.durationTicks >= out.warmupFrames + out.measuredTicks)
				{
					plan = planned.value;
					break;
				}
			}
			if (build.asteroidCount != 1200 || plan.durationTicks < out.warmupFrames + out.measuredTicks)
			{
				out.sequenceError = "could not prepare 1200-rock belt and a complete measured flight";
				return false;
			}
			out.flightSeed = plan.seed;
			out.emitTick = plan.emitTick;
			context.renderResources.sceneOffScreen() = scene;
			auto sun = std::make_shared<GLframework::PointLight>();
			sun->setPosition({0, 0, 0});
			sun->setColor({6.0f, 5.76f, 5.40f});
			sun->setK(0.0f, 0.0f, 1.0f);
			context.cameraLights.pointLights.assign(1, sun);
			const float dirIntensity = oldLights.dirLight->getIntensity();
			const bool dirShadow = oldLights.dirLight->getCastShadow();
			const float spotIntensity = oldLights.spotLight->getIntensity();
			const auto ambientColor = oldLights.ambientLight->getColor();
			const float ambientIntensity = oldLights.ambientLight->getIntensity();
			oldLights.dirLight->setIntensity(0.0f);
			oldLights.dirLight->setCastShadow(false);
			oldLights.spotLight->setIntensity(0.0f);
			oldLights.ambientLight->setColor({0.32f, 0.32f, 0.36f});
			oldLights.ambientLight->setIntensity(1.0f);
			sun->setIntensity(1.0f);
			sun->setSpecularIntensity(0.0f);

			const int order[PerfMeasurement::kRounds][PerfMeasurement::kGroups] = { { 0, 1, 2 }, { 1, 2, 0 }, { 2, 0, 1 } };
			bool ok = true;
			for (int round = 0; round < PerfMeasurement::kRounds && ok; ++round)
			{
				for (int position = 0; position < PerfMeasurement::kGroups && ok; ++position)
				{
					const int group = order[round][position];
					const auto generation = static_cast<std::uint64_t>(round * PerfMeasurement::kGroups + position + 1);
					ok = runGroupSequence(context, build, plan, group, generation,
						out.warmupFrames, out.measuredTicks, out.samples[group][round], out.sequenceError);
				}
			}
			context.renderResources.sceneOffScreen() = oldScene;
			context.cameraLights = oldLights;
			oldLights.dirLight->setIntensity(dirIntensity);
			oldLights.dirLight->setCastShadow(dirShadow);
			oldLights.spotLight->setIntensity(spotIntensity);
			oldLights.ambientLight->setColor(ambientColor);
			oldLights.ambientLight->setIntensity(ambientIntensity);
			out.sequenceOk = ok;
			return ok;
		}

		void checkNoEffect(const PerfMeasurement& m, CaseLog& log)
		{
			int frames = 0;
			for (int round = 0; round < PerfMeasurement::kRounds; ++round)
			{
				for (const FrameSample& s : m.samples[0][round])
				{
					++frames;
					log.require(!s.executed, "off frame must not execute VFX");
					log.require(s.skipped, "off frame must be reported as skipped");
					log.require(s.skipReason == "NoSnapshot", "off frame skip reason must be NoSnapshot, got '" + s.skipReason + "'");
					log.require(s.errorCode == "None", "off frame must not carry an error, got " + s.errorCode);
					log.require(s.drawCalls == 0 && s.ribbonDrawCalls == 0 && s.spriteDrawCalls == 0, "off frame must issue zero VFX draws");
					log.require(s.uploadedBytes == 0, "off frame must upload zero VFX bytes");
					log.require(!s.gpuTimingPending && s.gpuSourceFrameId == 0, "off frame must not start or report a GPU timer");
					log.require(s.activeEffects == 0 && s.visibleEffects == 0 && s.ribbonTriangles == 0 && s.spriteInstances == 0, "off frame must report zero VFX content");
				}
			}
			log.require(frames == PerfMeasurement::kRounds * m.measuredTicks, "off frames expected " + std::to_string(PerfMeasurement::kRounds * m.measuredTicks) + ", got " + std::to_string(frames));
		}

		void checkStatsValid(const PerfMeasurement& m, CaseLog& log, int& peakActive)
		{
			int fullFrames = 0;
			int visibleFrames = 0;
			int bothChannels = 0;
			int bodyFrames = 0;
			for (int round = 0; round < PerfMeasurement::kRounds; ++round)
			{
				for (const FrameSample& s : m.samples[2][round])
				{
					++fullFrames;
					peakActive = std::max(peakActive, s.activeEffects);
					log.require(s.bodyMeshes == 1, "full frame must have the same opaque rock");
					log.require(s.errorCode == "None", "full frame must report errorCode None, got " + s.errorCode);
					log.require(s.depthValid, "full frame must carry a valid same-view depth buffer");
					log.require(!s.deferredPath, "full frame must take the forward path, not the deferred one");
					log.require(s.activeEffects == 1, "full frame must report the one active flight");
					if (s.visibleEffects == 0)
					{
						log.require(s.skipped && !s.executed && s.skipReason == "NoContent"
							&& s.coreCoverageValid && s.coreCoveragePx == 0.0 && s.drawCalls == 0
							&& s.uploadedBytes == 0 && !s.gpuTimingPending,
							"offscreen flight must skip all VFX drawing and uploads");
						continue;
					}
					++visibleFrames;
					log.require(s.executed && !s.skipped, "visible flight must execute VFX");
					log.require(s.drawCalls > 0, "visible frame must issue an additive draw");
					log.require((s.ribbonDrawCalls > 0) == (s.ribbonTriangles > 0 && s.ribbonVertices > 0),
						"ribbon draw and geometry counts must agree");
					log.require((s.spriteDrawCalls > 0) == (s.spriteInstances > 0),
						"sprite draw and instance counts must agree");
					if (s.ribbonDrawCalls > 0 && s.spriteDrawCalls > 0) ++bothChannels;
					log.require(s.historyPoints > 0, "full frame must report history points");
					log.require(s.sceneGeneration != 0 && s.frameId != 0, "full frame must carry scene generation and frame id");
				}
				for (const FrameSample& s : m.samples[1][round])
				{
					++bodyFrames;
					log.require(!s.executed && s.skipped && s.skipReason == "NoSnapshot", "body-only frame must skip the VFX pass");
					log.require(s.errorCode == "None", "body frame must report errorCode None, got " + s.errorCode);
					log.require(s.drawCalls == 0 && s.bodyMeshes == 1, "body frame must contain exactly one opaque rock and zero VFX draws");
					log.require(s.ribbonDrawCalls == 0 && s.ribbonTriangles == 0 && s.ribbonVertices == 0, "body frame must have no ribbon");
					log.require(s.spriteInstances == 0 && s.spriteDrawCalls == 0 && !s.gpuTimingPending, "body frame must have no sprites or VFX timer");
				}
			}
			log.require(bothChannels > fullFrames / 2, "a majority of frames must exercise both additive channels");
			log.require(visibleFrames > fullFrames / 2, "a majority of the measured flight must be visible");
			log.require(fullFrames == PerfMeasurement::kRounds * m.measuredTicks, "full frames expected " + std::to_string(PerfMeasurement::kRounds * m.measuredTicks) + ", got " + std::to_string(fullFrames));
			log.require(bodyFrames == PerfMeasurement::kRounds * m.measuredTicks, "body frames expected " + std::to_string(PerfMeasurement::kRounds * m.measuredTicks) + ", got " + std::to_string(bodyFrames));
		}

		// "GPU 计时未就绪时不得报零": an unavailable GPU time prints `n/a`; a
		// reported number is only taken from frames whose timer completed.
		void checkGpuTiming(const PerfMeasurement& m, CaseLog& log, int& availableFrames, int& totalFrames, double& medianMs, std::uint64_t& sourceFrameId, std::string& text)
		{
			std::vector<double> gpuTimes;
			std::unordered_set<std::uint64_t> completedFrames;
			availableFrames = 0;
			totalFrames = 0;
			sourceFrameId = 0;
			for (int round = 0; round < PerfMeasurement::kRounds; ++round)
			{
				for (const FrameSample& s : m.samples[2][round])
				{
					++totalFrames;
					if (s.gpuTimingAvailable)
					{
						log.require(s.gpuSourceFrameId != 0, "gpuTimingAvailable without a source frame id must not be reported");
						log.require(std::isfinite(s.gpuTimeMs), "an available GPU time must be finite");
						if (s.gpuSourceFrameId != 0 && std::isfinite(s.gpuTimeMs))
						{
							++availableFrames;
							if (completedFrames.insert(s.gpuSourceFrameId).second) gpuTimes.push_back(s.gpuTimeMs);
							sourceFrameId = s.gpuSourceFrameId;
						}
					}
					else
					{
						log.require(s.gpuSourceFrameId == 0, "an unavailable GPU time must not carry a source frame id");
						log.require(s.gpuTimeMs == 0.0, "an unavailable GPU time must be stored as zero internally");
					}
				}
			}
			if (!gpuTimes.empty())
			{
				medianMs = medianOf(gpuTimes);
				text = fmtFixed(medianMs, 4);
				log.require(medianMs > 0.0, "a reported GPU time must be positive, got " + fmtFixed(medianMs, 6));
			}
			else
			{
				medianMs = 0.0;
				text = "n/a";
			}
			// The printed value is either a real measured time or n/a — never a bare zero.
			log.require(availableFrames == 0 ? text == "n/a" : medianMs > 0.0, "an unavailable GPU time must print n/a, never 0; got '" + text + "'");
		}

		struct TimingSummary
		{
			double medianA{ 0.0 };
			double medianB{ 0.0 };
			double medianC{ 0.0 };
			double dcbMedian{ 0.0 };
			double dcbP95{ 0.0 };
			double dcbMin{ 0.0 };
			double dcbMax{ 0.0 };
			double dbaMedian{ 0.0 };
			double dbaP95{ 0.0 };
			double dbaMin{ 0.0 };
			double dbaMax{ 0.0 };
			// Whole-scene increment C - A (including the additional rock).
			double dcaMedian{ 0.0 };
			double dcaP95{ 0.0 };
			double dcaMin{ 0.0 };
			double dcaMax{ 0.0 };
		};

		// Per round: median and P95 of the paired same-tick differences
		// dCB = C - B, dBA = B - A and dCA = C - A; across rounds: median of
		// medians, worst P95 and the full observed range.
		TimingSummary summarizeTiming(const PerfMeasurement& m)
		{
			TimingSummary summary{};
			std::vector<double> medA, medB, medC, dcbMedians, dbaMedians, dcaMedians, dcbP95s, dbaP95s, dcaP95s;
			double dcbMin = 0.0, dcbMax = 0.0, dbaMin = 0.0, dbaMax = 0.0, dcaMin = 0.0, dcaMax = 0.0;
			bool first = true;
			for (int round = 0; round < PerfMeasurement::kRounds; ++round)
			{
				const int n = m.measuredTicks;
				std::vector<double> wa(n, 0.0), wb(n, 0.0), wc(n, 0.0), dcb(n, 0.0), dba(n, 0.0), dca(n, 0.0);
				for (int t = 0; t < n; ++t)
				{
					wa[t] = m.samples[0][round][t].wallMs;
					wb[t] = m.samples[1][round][t].wallMs;
					wc[t] = m.samples[2][round][t].wallMs;
					dcb[t] = wc[t] - wb[t];
					dba[t] = wb[t] - wa[t];
					dca[t] = wc[t] - wa[t];
					if (first)
					{
						dcbMin = dcbMax = dcb[t];
						dbaMin = dbaMax = dba[t];
						dcaMin = dcaMax = dca[t];
						first = false;
					}
					else
					{
						dcbMin = std::min(dcbMin, dcb[t]);
						dcbMax = std::max(dcbMax, dcb[t]);
						dbaMin = std::min(dbaMin, dba[t]);
						dbaMax = std::max(dbaMax, dba[t]);
						dcaMin = std::min(dcaMin, dca[t]);
						dcaMax = std::max(dcaMax, dca[t]);
					}
				}
				medA.push_back(medianOf(wa));
				medB.push_back(medianOf(wb));
				medC.push_back(medianOf(wc));
				dcbMedians.push_back(medianOf(dcb));
				dbaMedians.push_back(medianOf(dba));
				dcaMedians.push_back(medianOf(dca));
				dcbP95s.push_back(percentileOf(dcb, 0.95));
				dbaP95s.push_back(percentileOf(dba, 0.95));
				dcaP95s.push_back(percentileOf(dca, 0.95));
			}
			summary.medianA = medianOf(medA);
			summary.medianB = medianOf(medB);
			summary.medianC = medianOf(medC);
			summary.dcbMedian = medianOf(dcbMedians);
			summary.dcbP95 = dcbP95s.empty() ? 0.0 : *std::max_element(dcbP95s.begin(), dcbP95s.end());
			summary.dcbMin = dcbMin;
			summary.dcbMax = dcbMax;
			summary.dbaMedian = medianOf(dbaMedians);
			summary.dbaP95 = dbaP95s.empty() ? 0.0 : *std::max_element(dbaP95s.begin(), dbaP95s.end());
			summary.dbaMin = dbaMin;
			summary.dbaMax = dbaMax;
			summary.dcaMedian = medianOf(dcaMedians);
			summary.dcaP95 = dcaP95s.empty() ? 0.0 : *std::max_element(dcaP95s.begin(), dcaP95s.end());
			summary.dcaMin = dcaMin;
			summary.dcaMax = dcaMax;
			return summary;
		}

		void checkInterleaved(const PerfMeasurement& m, CaseLog& log, const TimingSummary& timing, std::string& summary)
		{
			log.require(m.sequenceOk, "interleaved sequence failed: " + m.sequenceError);
			for (int group = 0; group < PerfMeasurement::kGroups; ++group)
			{
				for (int round = 0; round < PerfMeasurement::kRounds; ++round)
				{
					log.require(static_cast<int>(m.samples[group][round].size()) == m.measuredTicks,
						"group " + std::string(1, static_cast<char>('A' + group)) + " round " + std::to_string(round) + " must have "
						+ std::to_string(m.measuredTicks) + " measured frames, got " + std::to_string(m.samples[group][round].size()));
				}
			}
			// The VFX content at the same simulation tick must be identical no
			// matter where the group sat in the round's order.
			for (int round = 1; round < PerfMeasurement::kRounds; ++round)
			{
				for (int t = 0; t < m.measuredTicks; ++t)
				{
					const FrameSample& full0 = m.samples[2][0][t];
					const FrameSample& full = m.samples[2][round][t];
					const FrameSample& body0 = m.samples[1][0][t];
					const FrameSample& body = m.samples[1][round][t];
					log.require(full.ribbonTriangles == full0.ribbonTriangles && full.spriteInstances == full0.spriteInstances && full.visibleEffects == full0.visibleEffects,
						"full group content at measured tick " + std::to_string(t) + " must be deterministic across rounds");
					log.require(body.spriteInstances == body0.spriteInstances && body.visibleEffects == body0.visibleEffects,
						"body group content at measured tick " + std::to_string(t) + " must be deterministic across rounds");
				}
			}
			log.require(std::isfinite(timing.dcbMedian) && std::isfinite(timing.dbaMedian) && std::isfinite(timing.dcbP95) && std::isfinite(timing.dbaP95),
				"interleaved timing statistics must be finite");
			log.require(PerfMeasurement::kRounds >= 3 && m.warmupFrames >= 1 && m.measuredTicks >= 8, "measurement shape must be 3+ rounds with warmup and at least 8 measured ticks");

			summary = "interleaved: order=ABC,BCA,CAB rounds=" + std::to_string(PerfMeasurement::kRounds) + " warmupFrames=" + std::to_string(m.warmupFrames)
				+ " measuredTicks=" + std::to_string(m.measuredTicks) + " framesPerGroup=" + std::to_string(PerfMeasurement::kRounds * m.measuredTicks);
		}

		// Paused world, rotating camera: the world does not advance, every
		// rotation frame still draws the frozen packet (new frame id, same
		// tick), and the camera actually visits distinct views.
		void casePausedCamera(GLframework::AppRuntimeContext& context, const PerfRecipes& recipes, RunState& state, CaseLog& log, std::string& summary)
		{
			Camera* camera = context.cameraLights.camera;
			if (camera == nullptr)
			{
				log.require(false, "camera is null; cannot run the paused-camera case");
				return;
			}
			const CameraPose saved = saveCameraPose(camera);
			const std::uint64_t generation = ++state.generation;
			VfxSession session;
			session.adopt(PreparedVfx{ { recipes.full }, {}, false }, generation);
			const Result<EffectId> spawned = session.spawn(makeDesc(recipes.full, 77u, "verify:paused"));
			if (!spawned)
			{
				log.require(false, "paused fixture spawn failed: " + spawned.error.toString());
				restoreCameraPose(camera, saved);
				return;
			}
			const EffectId id = spawned.value;
			const Tick runTicks = 40;
			for (Tick tick = 0; tick < runTicks; ++tick)
			{
				const Result<void> stepped = session.step(tick, { frameFor(id, tick, "verify:paused") });
				if (!stepped)
				{
					log.require(false, "paused fixture step(" + std::to_string(tick) + ") failed: " + stepped.error.toString());
					restoreCameraPose(camera, saved);
					return;
				}
			}
			const Tick pausedTick = session.snapshot().tick;
			const WorldSnapshot before = session.snapshot();
			log.require(pausedTick == runTicks - 1, "paused fixture must have stepped to tick " + std::to_string(runTicks - 1) + ", got " + std::to_string(pausedTick));
			log.require(before.stats.liveEffects == 1 && before.effects.size() == 1, "paused fixture must hold exactly one live effect");
			const std::size_t particlesBefore = before.effects.empty() ? 0 : before.effects[0].particles.size();
			const std::size_t centerlineBefore = before.effects.empty() ? 0 : before.effects[0].centerline.size();

			const int angles = 8;
			std::vector<std::uint64_t> viewSignatures;
			viewSignatures.reserve(angles);
			int executedFrames = 0;
			int ribbonFrames = 0;
			int minVisible = 0;
			int maxVisible = 0;
			for (int index = 0; index < angles; ++index)
			{
				const float yaw = static_cast<float>(index) * (6.28318530717958647692f / static_cast<float>(angles));
				const glm::vec3 front = placeOrbitCamera(camera, yaw, 7.5f, 0.6f);
				viewSignatures.push_back(viewSignature(front));
				const std::uint64_t frameId = generation * 100000ull + static_cast<std::uint64_t>(100 + index);
				const FrameExtras extras = session.freeze(frameId);
				const FrameSample sample = renderFrame(context, &extras);
				if (sample.executed) ++executedFrames;
				if (sample.ribbonTriangles > 0) ++ribbonFrames;
				if (index == 0)
				{
					minVisible = maxVisible = sample.visibleEffects;
				}
				else
				{
					minVisible = std::min(minVisible, sample.visibleEffects);
					maxVisible = std::max(maxVisible, sample.visibleEffects);
				}
				log.require(sample.executed && !sample.skipped, "paused frame " + std::to_string(index) + " must execute VFX (skip=" + sample.skipReason + ", error=" + sample.errorCode + ")");
				log.require(sample.errorCode == "None", "paused frame " + std::to_string(index) + " error: " + sample.errorCode);
				log.require(sample.drawCalls > 0, "paused frame " + std::to_string(index) + " must draw");
				log.require(sample.activeEffects == 1, "paused frame " + std::to_string(index) + " must keep the single active effect");
				log.require(sample.visibleEffects >= 1, "paused frame " + std::to_string(index) + " must keep the effect visible while rotating");
				log.require(sample.frameId == frameId && sample.sceneGeneration == generation, "paused frame " + std::to_string(index) + " must carry the frozen frame id and scene generation");
				log.require(extras.snapshot != nullptr && extras.snapshot->tick == pausedTick, "the frozen packet must stay at the paused tick");
			}
			// The world did not advance while the camera rotated.
			const WorldSnapshot after = session.snapshot();
			log.require(after.tick == pausedTick, "paused world tick must not advance (was " + std::to_string(pausedTick) + ", now " + std::to_string(after.tick) + ")");
			log.require(after.effects.size() == 1, "the paused snapshot must still hold the same single effect");
			if (!before.effects.empty() && !after.effects.empty())
			{
				log.require(after.effects[0].particles.size() == particlesBefore, "paused particles must not change while the camera rotates");
				log.require(after.effects[0].centerline.size() == centerlineBefore, "paused centerline must not change while the camera rotates");
			}
			std::sort(viewSignatures.begin(), viewSignatures.end());
			const std::size_t distinctViews = static_cast<std::size_t>(std::unique(viewSignatures.begin(), viewSignatures.end()) - viewSignatures.begin());
			log.require(distinctViews == static_cast<std::size_t>(angles), "the paused camera must visit " + std::to_string(angles) + " distinct yaw views, got " + std::to_string(distinctViews));
			log.require(executedFrames == angles && ribbonFrames == angles, "every paused rotation frame must draw ribbon and sprites, got " + std::to_string(executedFrames) + "/" + std::to_string(angles) + " executed, " + std::to_string(ribbonFrames) + "/" + std::to_string(angles) + " with ribbon");

			restoreCameraPose(camera, saved);
			summary = "pausedCamera: pausedTick=" + std::to_string(pausedTick) + " angles=" + std::to_string(angles) + " distinctViews=" + std::to_string(distinctViews)
				+ " executedFrames=" + std::to_string(executedFrames) + " ribbonFrames=" + std::to_string(ribbonFrames)
				+ " visibleRange=" + std::to_string(minVisible) + ".." + std::to_string(maxVisible) + " particles=" + std::to_string(particlesBefore);
		}

		// Pool-full peak: 32 full effects live at the same time, the 33rd
		// spawn rejected with CapacityExceeded, then everything drained
		// immediately and the pool proven reusable.
		void casePeakPool(GLframework::AppRuntimeContext& context, const PerfRecipes& recipes, RunState& state, CaseLog& log, std::string& summary)
		{
			const std::uint64_t generation = ++state.generation;
			VfxSession session;
			session.adopt(PreparedVfx{ { recipes.full }, {}, false }, generation);
			std::vector<EffectId> ids;
			ids.reserve(kEffectSlotCapacity);
			for (std::uint32_t index = 0; index < kEffectSlotCapacity; ++index)
			{
				// Unique emitter keys are not needed for the pool; empty keys are
				// allowed and never collide.
				const Result<EffectId> spawned = session.spawn(makeDesc(recipes.full, 1000u + index, ""));
				if (!spawned)
				{
					log.require(false, "pool spawn " + std::to_string(index) + " failed: " + spawned.error.toString());
					return;
				}
				ids.push_back(spawned.value);
			}
			log.require(session.world().liveCount() == kEffectSlotCapacity, "the pool must hold 32 live effects, got " + std::to_string(session.world().liveCount()));
			const Result<EffectId> overflow = session.spawn(makeDesc(recipes.full, 9999u, ""));
			const bool overflowRejected = !overflow && overflow.error.code == ErrorCode::CapacityExceeded;
			state.poolFullRejected = overflowRejected ? 1 : 0;
			log.require(overflowRejected, "the 33rd spawn must be rejected with CapacityExceeded, got " + (overflow ? std::string("success") : overflow.error.toString()));

			const int warmupTicks = 10;
			for (Tick tick = 0; tick < warmupTicks; ++tick)
			{
				std::vector<SourceFrame> sources;
				sources.reserve(ids.size());
				for (const EffectId& id : ids) sources.push_back(frameFor(id, tick, ""));
				const Result<void> stepped = session.step(tick, sources);
				if (!stepped)
				{
					log.require(false, "pool step(" + std::to_string(tick) + ") failed: " + stepped.error.toString());
					return;
				}
			}
			int peak = 0;
			int executedFrames = 0;
			int minVisible = 0;
			for (int index = 0; index < 3; ++index)
			{
				const std::uint64_t frameId = generation * 100000ull + static_cast<std::uint64_t>(100 + index);
				const FrameExtras extras = session.freeze(frameId);
				const FrameSample sample = renderFrame(context, &extras);
				if (sample.executed) ++executedFrames;
				peak = std::max(peak, sample.activeEffects);
				minVisible = index == 0 ? sample.visibleEffects : std::min(minVisible, sample.visibleEffects);
				log.require(sample.executed && !sample.skipped, "pool frame " + std::to_string(index) + " must execute VFX (skip=" + sample.skipReason + ", error=" + sample.errorCode + ")");
				log.require(sample.errorCode == "None", "pool frame " + std::to_string(index) + " error: " + sample.errorCode);
				log.require(sample.activeEffects == static_cast<int>(kEffectSlotCapacity), "pool frame " + std::to_string(index) + " must report 32 active effects, got " + std::to_string(sample.activeEffects));
				log.require(sample.visibleEffects >= 1 && sample.visibleEffects <= static_cast<int>(kEffectSlotCapacity), "pool frame " + std::to_string(index) + " visible effects must be in [1,32], got " + std::to_string(sample.visibleEffects));
				log.require(sample.drawCalls > 0 && sample.ribbonDrawCalls > 0 && sample.spriteDrawCalls > 0, "pool frame " + std::to_string(index) + " must draw ribbon and sprite ranges");
			}
			state.peakActiveEffects = std::max(state.peakActiveEffects, peak);
			log.require(peak == static_cast<int>(kEffectSlotCapacity), "peak active effects must reach 32, got " + std::to_string(peak));
			log.require(executedFrames == 3, "expected 3 executed pool frames, got " + std::to_string(executedFrames));

			for (const EffectId& id : ids)
			{
				const Result<void> stopped = session.stop(id, StopMode::Immediate, StopReason::OwnerRemoved);
				if (!stopped)
				{
					log.require(false, "immediate stop failed: " + stopped.error.toString());
					return;
				}
			}
			log.require(session.world().liveCount() == 0, "the pool must be empty right after the immediate stops");
			const Result<void> finalStep = session.step(warmupTicks, {});
			log.require(static_cast<bool>(finalStep), "the step after immediate stops failed: " + finalStep.error.toString());
			const WorldSnapshot drained = session.snapshot();
			log.require(drained.stats.liveEffects == 0 && drained.effects.empty(), "the drained pool snapshot must hold no effect");
			log.require(drained.stats.retiredEffects == kEffectSlotCapacity, "retiredEffects must equal 32, got " + std::to_string(drained.stats.retiredEffects));

			summary = "peakPool: activePeak=" + std::to_string(peak) + " visibleMin=" + std::to_string(minVisible) + " poolFullRejected=" + std::to_string(state.poolFullRejected)
				+ " executedFrames=" + std::to_string(executedFrames) + " retired=" + std::to_string(drained.stats.retiredEffects);
		}
		// ------------------------------------------------------------------
		// Full-protocol measurements (DSH_VFX_PERF_FULL=1): the close-up
		// stress sample, the budget verdict and the raw CSV/config artifacts.
		// ------------------------------------------------------------------
		struct GlInfo
		{
			std::string renderer{ "n/a" };
			std::string vendor{ "n/a" };
			int viewportWidth{ 0 };
			int viewportHeight{ 0 };
		};

		// Actual GL renderer/vendor and viewport of this run (never assumed:
		// the verification window may be the 1280x720 integrated-GPU default or
		// the 1920x1080 reference operating point).
		GlInfo queryGlInfo()
		{
			GlInfo info{};
			if (const auto* rendererName = reinterpret_cast<const char*>(glGetString(GL_RENDERER))) info.renderer = rendererName;
			if (const auto* vendorName = reinterpret_cast<const char*>(glGetString(GL_VENDOR))) info.vendor = vendorName;
			GLint viewport[4] = { 0, 0, 0, 0 };
			glGetIntegerv(GL_VIEWPORT, viewport);
			info.viewportWidth = static_cast<int>(viewport[2]);
			info.viewportHeight = static_cast<int>(viewport[3]);
			return info;
		}

		struct StressMeasurement
		{
			std::vector<FrameSample> samples;
			int warmupFrames{ 0 };
			int measuredTicks{ 0 };
			bool ok{ false };
			std::string error;
			int activeEffects{ 0 };
			int minVisible{ 0 };
			int maxVisible{ 0 };
			double medianWallMs{ 0.0 };
			double medianBuildMs{ 0.0 };
			double medianUploadMs{ 0.0 };
			double medianDrawMs{ 0.0 };
			int gpuAvailableFrames{ 0 };
			double gpuMedianMs{ 0.0 };
			int ribbonTrianglesMedian{ 0 };
			int spriteInstancesMedian{ 0 };
			double coreCoveragePxMedian{ 0.0 };
			double coreCoveragePxMax{ 0.0 };
			double coreCoverageViewportPctMedian{ 0.0 };
		};

		// Close-up, high-coverage stress sample (05-issues.md V12): the camera
		// tracks the emitter path at a view depth of 2.0 (emitter + (0, 0, 2.0),
		// looking along -z at the emitter) and four full effects are live at
		// once, so the bright cores, additive ribbons and sparks overlap at the
		// screen centre and the ribbon fills much of the viewport. Same
		// fixed-tick shape as the interleaved run.
		bool runStressCloseup(GLframework::AppRuntimeContext& context, const PerfRecipes& recipes, std::uint64_t generation, int warmup, int measured, StressMeasurement& out)
		{
			out.samples.clear();
			out.warmupFrames = warmup;
			out.measuredTicks = measured;
			out.ok = false;
			Camera* camera = context.cameraLights.camera;
			if (camera == nullptr)
			{
				out.error = "camera is not available";
				return false;
			}
			const CameraPose saved = saveCameraPose(camera);
			// The close-up camera is a tracking camera: every tick it is placed
			// at emitter + (0, 0, 2.0) looking along -z at the emitter, so the
			// core stays at the screen centre at a view depth of 2.0 (see the
			// tick loop below). This keeps the bright core and the ribbon
			// close to the lens for the whole sequence.
			EffectRecipe stressRecipe = *recipes.full;
			stressRecipe.id = "solar-eject-closeup-stress";
			stressRecipe.core->diameter = 0.6f;
			stressRecipe.core->minPixels = 0.0f;
			stressRecipe.core->maxPixels = 0.0f;
			const auto valid = validateRecipe(stressRecipe);
			if (!valid) { out.error = valid.error.toString(); return false; }
			const auto stressRecipePtr = std::make_shared<const EffectRecipe>(std::move(stressRecipe));
			VfxSession session;
			PreparedVfx prepared{};
			prepared.recipes = { stressRecipePtr };
			prepared.fromScene = false;
			session.adopt(std::move(prepared), generation);
			const std::uint32_t seeds[4] = { 0x511u, 0x522u, 0x533u, 0x544u };
			std::vector<EffectId> ids;
			ids.reserve(4);
			for (int index = 0; index < 4; ++index)
			{
				const Result<EffectId> spawned = session.spawn(makeDesc(stressRecipePtr, seeds[index], ""));
				if (!spawned)
				{
					out.error = "stress spawn " + std::to_string(index) + " failed: " + spawned.error.toString();
					restoreCameraPose(camera, saved);
					return false;
				}
				ids.push_back(spawned.value);
			}
			const int total = warmup + measured;
			for (Tick tick = 0; tick < total; ++tick)
			{
				std::vector<SourceFrame> sources;
				sources.reserve(ids.size());
				for (const EffectId& id : ids) sources.push_back(frameFor(id, tick, ""));
				const Result<void> stepped = session.step(tick, sources);
				if (!stepped)
				{
					out.error = "stress step(" + std::to_string(tick) + ") failed: " + stepped.error.toString();
					restoreCameraPose(camera, saved);
					return false;
				}
				// Tracking close-up camera: 2.0 units behind the emitter on +z,
				// looking along -z (mUp=(0,1,0), mRight=(1,0,0) gives
				// front = cross(mUp, mRight) = (0,0,-1)), so the emitter is at
				// the screen centre at view depth 2.0.
				const Sample target = sampleAt(tick);
				camera->mPosition = glm::vec3(
					static_cast<float>(target.worldPosition.x),
					static_cast<float>(target.worldPosition.y),
					static_cast<float>(target.worldPosition.z) + 2.0f);
				camera->mUp = glm::vec3(0.0f, 1.0f, 0.0f);
				camera->mRight = glm::vec3(1.0f, 0.0f, 0.0f);
				const FrameExtras extras = session.freeze(generation * 100000ull + static_cast<std::uint64_t>(tick + 1));
				const FrameSample sample = renderFrame(context, &extras);
				if (tick >= warmup) out.samples.push_back(sample);
			}
			restoreCameraPose(camera, saved);
			out.ok = true;
			return true;
		}

		void caseStressCloseup(GLframework::AppRuntimeContext& context, const PerfRecipes& recipes, RunState& state, CaseLog& log, std::string& summary, int warmup, int measured, StressMeasurement& out)
		{
			const std::uint64_t generation = ++state.generation;
			if (!runStressCloseup(context, recipes, generation, warmup, measured, out))
			{
				log.require(false, out.error);
				return;
			}
			log.require(out.ok, "the close-up stress sequence did not complete");
			log.require(static_cast<int>(out.samples.size()) == measured, "stress samples must be " + std::to_string(measured) + ", got " + std::to_string(out.samples.size()));
			std::vector<double> wall, build, upload, draw, gpu, coverage, coveragePct, ribbon, sprites;
			int minVisible = -1;
			int maxVisible = 0;
			int gpuAvailable = 0;
			for (std::size_t index = 0; index < out.samples.size(); ++index)
			{
				const FrameSample& s = out.samples[index];
				const std::string tag = "stress frame " + std::to_string(index) + ": ";
				log.require(s.executed && !s.skipped, tag + "must execute VFX (skip=" + s.skipReason + ", error=" + s.errorCode + ")");
				log.require(s.errorCode == "None", tag + "errorCode=" + s.errorCode);
				log.require(s.depthValid, tag + "the VFX depth prepass must be valid");
				log.require(s.activeEffects == 4, tag + "expected 4 active effects, got " + std::to_string(s.activeEffects));
				log.require(s.visibleEffects >= 4, tag + "expected at least 4 visible effects, got " + std::to_string(s.visibleEffects));
				log.require(s.drawCalls > 0 && s.ribbonDrawCalls > 0 && s.spriteDrawCalls > 0, tag + "ribbon and sprite ranges must both be drawn");
				log.require(s.ribbonTriangles > 0 && s.spriteInstances > 0, tag + "ribbon triangles and sprite instances must be positive");
        log.require(s.coreCoverageValid && s.coreCoveragePx > 0.0, tag + "the bright-core coverage estimate must be measurable and positive (coverage=" + std::to_string(s.coreCoveragePx) + " valid=" + std::string(s.coreCoverageValid ? "yes" : "no") + " viewport=" + std::to_string(s.viewportWidth) + "x" + std::to_string(s.viewportHeight) + " visible=" + std::to_string(s.visibleEffects) + " active=" + std::to_string(s.activeEffects) + ")");
				minVisible = minVisible < 0 ? s.visibleEffects : std::min(minVisible, s.visibleEffects);
				maxVisible = std::max(maxVisible, s.visibleEffects);
				wall.push_back(s.wallMs);
				build.push_back(s.cpuBuildMs);
				upload.push_back(s.cpuUploadMs);
				draw.push_back(s.cpuDrawMs);
				ribbon.push_back(static_cast<double>(s.ribbonTriangles));
				sprites.push_back(static_cast<double>(s.spriteInstances));
				if (s.gpuTimingAvailable && std::isfinite(s.gpuTimeMs) && s.gpuSourceFrameId != 0)
				{
					++gpuAvailable;
					gpu.push_back(s.gpuTimeMs);
				}
				if (s.coreCoverageValid)
				{
					coverage.push_back(s.coreCoveragePx);
					if (s.viewportWidth > 0 && s.viewportHeight > 0)
					{
						coveragePct.push_back(100.0 * s.coreCoveragePx / (static_cast<double>(s.viewportWidth) * static_cast<double>(s.viewportHeight)));
					}
				}
			}
			out.activeEffects = 4;
			out.minVisible = minVisible < 0 ? 0 : minVisible;
			out.maxVisible = maxVisible;
			out.medianWallMs = medianOf(wall);
			out.medianBuildMs = medianOf(build);
			out.medianUploadMs = medianOf(upload);
			out.medianDrawMs = medianOf(draw);
			out.gpuAvailableFrames = gpuAvailable;
			out.gpuMedianMs = gpu.empty() ? 0.0 : medianOf(gpu);
			out.ribbonTrianglesMedian = static_cast<int>(medianOf(ribbon));
			out.spriteInstancesMedian = static_cast<int>(medianOf(sprites));
			out.coreCoveragePxMedian = medianOf(coverage);
			out.coreCoveragePxMax = coverage.empty() ? 0.0 : *std::max_element(coverage.begin(), coverage.end());
			out.coreCoverageViewportPctMedian = medianOf(coveragePct);
			log.require(out.coreCoverageViewportPctMedian >= 1.0, "stress sample must cover at least 1% of the viewport by projected core area");
			summary = "stressCloseup: cameraDistance=2.0 activeEffects=4 visibleMin=" + std::to_string(out.minVisible) + " visibleMax=" + std::to_string(out.maxVisible)
				+ " ribbonTrianglesMedian=" + std::to_string(out.ribbonTrianglesMedian) + " spriteInstancesMedian=" + std::to_string(out.spriteInstancesMedian)
				+ " coreCoveragePxMedian=" + fmtFixed(out.coreCoveragePxMedian, 1) + " coreCoveragePxMax=" + fmtFixed(out.coreCoveragePxMax, 1)
				+ " coreCoverageViewportPctMedian=" + fmtFixed(out.coreCoverageViewportPctMedian, 2)
				+ " wallMsMedian=" + fmtFixed(out.medianWallMs, 3) + " buildMsMedian=" + fmtFixed(out.medianBuildMs, 3)
				+ " uploadMsMedian=" + fmtFixed(out.medianUploadMs, 3) + " drawMsMedian=" + fmtFixed(out.medianDrawMs, 3)
				+ " gpuFrames=" + std::to_string(out.gpuAvailableFrames) + "/" + std::to_string(out.samples.size())
				+ " gpuTimeMs=" + (out.gpuAvailableFrames > 0 ? fmtFixed(out.gpuMedianMs, 4) : std::string("n/a"));
		}

		struct PerfBudget
		{
			bool measured{ false };
			double cpuMedianMs{ 0.0 };
			double cpuTargetMs{ 0.30 };
			bool cpuWithin{ false };
			double frameP95Ms{ 0.0 };
			double frameP95TargetMs{ 1.00 };
			bool frameP95Within{ false };
			bool gpuMeasured{ false };
			double gpuMedianMs{ 0.0 };
			double gpuTargetMs{ 0.50 };
			bool gpuWithin{ false };
			bool strict{ false };
			std::string overall{ "n/a" };
			bool passed() const { return !strict || overall != "exceeded"; }
		};

		struct PerfArtifacts
		{
			std::string dir;
			std::string samplesCsv;
			std::string stressCsv;
			std::string configTxt;
			bool ready{ false };
			bool wroteSamples{ false };
			bool wroteStress{ false };
			bool wroteConfig{ false };
			std::string error;
		};

		std::string csvNumber(double value, int precision)
		{
			return std::isfinite(value) ? fmtFixed(value, precision) : std::string("n/a");
		}

		const char* kSampleCsvHeader = "round,order,group,groupName,tick,sceneGeneration,frameId,executed,skipped,skipReason,errorCode,activeEffects,visibleEffects,historyPoints,dropped,ribbonVertices,ribbonTriangles,ribbonDrawCalls,spriteInstances,spriteDrawCalls,drawCalls,uploadedBytes,cpuBuildMs,cpuUploadMs,cpuDrawMs,gpuTimingAvailable,gpuTimingPending,gpuTimeMs,gpuSourceFrameId,wallMs,updateMs,postMs,bodyMeshes,coreCoveragePxEst,coreCoverageNote,viewportWidth,viewportHeight\n";
		const char* kStressCsvHeader = "frame,tick,sceneGeneration,frameId,executed,errorCode,activeEffects,visibleEffects,historyPoints,ribbonVertices,ribbonTriangles,ribbonDrawCalls,spriteInstances,spriteDrawCalls,drawCalls,uploadedBytes,cpuBuildMs,cpuUploadMs,cpuDrawMs,gpuTimingAvailable,gpuTimingPending,gpuTimeMs,gpuSourceFrameId,wallMs,coreCoveragePxEst,coreCoverageNote,viewportWidth,viewportHeight\n";

		std::string sampleCsvRow(int round, int group, const FrameSample& s, int simulationTick)
		{
			static const char* kGroups[] = { "off", "body", "full" };
			static const char* kOrders[] = { "ABC", "BCA", "CAB" };
			std::ostringstream row;
			row << round << ',' << kOrders[round] << ',' << group << ',' << kGroups[group] << ',' << simulationTick << ','
				<< s.sceneGeneration << ',' << s.frameId << ',' << (s.executed ? "yes" : "no") << ',' << (s.skipped ? "yes" : "no") << ','
				<< (s.skipReason.empty() ? "-" : s.skipReason) << ',' << (s.errorCode.empty() ? "-" : s.errorCode) << ','
				<< s.activeEffects << ',' << s.visibleEffects << ',' << s.historyPoints << ',' << s.dropped << ','
				<< s.ribbonVertices << ',' << s.ribbonTriangles << ',' << s.ribbonDrawCalls << ',' << s.spriteInstances << ',' << s.spriteDrawCalls << ',' << s.drawCalls << ','
				<< s.uploadedBytes << ',' << csvNumber(s.cpuBuildMs, 4) << ',' << csvNumber(s.cpuUploadMs, 4) << ',' << csvNumber(s.cpuDrawMs, 4) << ','
				<< (s.gpuTimingAvailable ? "yes" : "no") << ',' << (s.gpuTimingPending ? "yes" : "no") << ','
				<< (s.gpuTimingAvailable ? csvNumber(s.gpuTimeMs, 4) : std::string("n/a")) << ',' << (s.gpuTimingAvailable ? s.gpuSourceFrameId : 0ull) << ','
				<< csvNumber(s.wallMs, 4) << ',' << csvNumber(s.updateMs, 4) << ','
				<< csvNumber(s.postMs, 4) << ',' << s.bodyMeshes << ','
				<< (s.coreCoverageValid ? csvNumber(s.coreCoveragePx, 1) : std::string("n/a")) << ',' << (s.coreCoverageValid ? "estimate" : "n/a") << ','
				<< s.viewportWidth << ',' << s.viewportHeight << '\n';
			return row.str();
		}

		std::string stressCsvRow(int index, const FrameSample& s, int warmup)
		{
			std::ostringstream row;
			row << index << ',' << (warmup + index) << ',' << s.sceneGeneration << ',' << s.frameId << ',' << (s.executed ? "yes" : "no") << ','
				<< (s.errorCode.empty() ? "-" : s.errorCode) << ',' << s.activeEffects << ',' << s.visibleEffects << ',' << s.historyPoints << ','
				<< s.ribbonVertices << ',' << s.ribbonTriangles << ',' << s.ribbonDrawCalls << ',' << s.spriteInstances << ',' << s.spriteDrawCalls << ',' << s.drawCalls << ','
				<< s.uploadedBytes << ',' << csvNumber(s.cpuBuildMs, 4) << ',' << csvNumber(s.cpuUploadMs, 4) << ',' << csvNumber(s.cpuDrawMs, 4) << ','
				<< (s.gpuTimingAvailable ? "yes" : "no") << ',' << (s.gpuTimingPending ? "yes" : "no") << ','
				<< (s.gpuTimingAvailable ? csvNumber(s.gpuTimeMs, 4) : std::string("n/a")) << ',' << (s.gpuTimingAvailable ? s.gpuSourceFrameId : 0ull) << ','
				<< csvNumber(s.wallMs, 4) << ',' << (s.coreCoverageValid ? csvNumber(s.coreCoveragePx, 1) : std::string("n/a")) << ',' << (s.coreCoverageValid ? "estimate" : "n/a") << ','
				<< s.viewportWidth << ',' << s.viewportHeight << '\n';
			return row.str();
		}

		std::string localTimestamp(const char* format)
		{
			const std::time_t now = std::time(nullptr);
			std::tm tm{};
#ifdef _WIN32
			localtime_s(&tm, &now);
#else
			tm = *std::localtime(&now);
#endif
			char buffer[32] = { 0 };
			std::strftime(buffer, sizeof(buffer), format, &tm);
			return std::string(buffer);
		}

		// out/vfx/<Configuration>/<runId>/; runId = DSH_VFX_PERF_RUN_ID or the
		// local timestamp. Resolved against the process working directory
		// (audit/run -> audit/run/out/vfx/...).
		PerfArtifacts preparePerfArtifacts()
		{
			PerfArtifacts out{};
			std::string runId = envString("DSH_VFX_PERF_RUN_ID");
			if (runId.empty()) runId = localTimestamp("%Y%m%d-%H%M%S");
			const std::filesystem::path dir = std::filesystem::path("out") / "vfx" / buildName() / runId;
			std::error_code ec{};
			std::filesystem::create_directories(dir, ec);
			if (ec)
			{
				out.error = "cannot create " + dir.generic_string() + ": " + ec.message();
				return out;
			}
			out.dir = dir.generic_string();
			out.samplesCsv = (dir / "vfx_perf_samples.csv").generic_string();
			out.stressCsv = (dir / "vfx_perf_stress.csv").generic_string();
			out.configTxt = (dir / "vfx_perf_config.txt").generic_string();
			out.ready = true;
			return out;
		}

		bool writeSamplesCsv(const PerfMeasurement& m, const PerfArtifacts& artifacts, std::string& error)
		{
			std::ofstream output(artifacts.samplesCsv, std::ios::binary | std::ios::trunc);
			if (!output)
			{
				error = "cannot write " + artifacts.samplesCsv;
				return false;
			}
			output << kSampleCsvHeader;
			for (int round = 0; round < PerfMeasurement::kRounds; ++round)
			{
				for (int group = 0; group < PerfMeasurement::kGroups; ++group)
				{
					for (std::size_t t = 0; t < m.samples[group][round].size(); ++t)
					{
						output << sampleCsvRow(round, group, m.samples[group][round][t], m.warmupFrames + static_cast<int>(t));
					}
				}
			}
			output.flush();
			if (!output)
			{
				error = "cannot write " + artifacts.samplesCsv;
				return false;
			}
			return true;
		}

		bool writeStressCsv(const StressMeasurement& stress, const PerfArtifacts& artifacts, std::string& error)
		{
			std::ofstream output(artifacts.stressCsv, std::ios::binary | std::ios::trunc);
			if (!output)
			{
				error = "cannot write " + artifacts.stressCsv;
				return false;
			}
			output << kStressCsvHeader;
			for (std::size_t index = 0; index < stress.samples.size(); ++index)
			{
				output << stressCsvRow(static_cast<int>(index), stress.samples[index], stress.warmupFrames);
			}
			output.flush();
			if (!output)
			{
				error = "cannot write " + artifacts.stressCsv;
				return false;
			}
			return true;
		}

		bool writePerfConfig(const PerfMeasurement& m, const StressMeasurement& stress, const TimingSummary& timing, const PerfBudget& budget, const PerfArtifacts& artifacts, const PerfRecipes& recipes, const GlInfo& gl, const std::string& mode, std::string& error)
		{
			std::ofstream output(artifacts.configTxt, std::ios::binary | std::ios::trunc);
			if (!output)
			{
				error = "cannot write " + artifacts.configTxt;
				return false;
			}
			output << "tool=--verify-vfx-perf\n";
			output << "mode=" << mode << "\n";
			output << "build=" << buildName() << "\n";
			output << "generated_local=" << localTimestamp("%Y-%m-%d %H:%M:%S") << "\n";
			output << "recipe=" << recipes.source << "\n";
			output << "groups=off,body,full\n";
			output << "order=ABC,BCA,CAB\n";
			output << "rounds=" << PerfMeasurement::kRounds << "\n";
			output << "warmup_frames=" << m.warmupFrames << "\n";
			output << "measured_ticks=" << m.measuredTicks << "\n";
			output << "total_frames_per_group=" << (m.warmupFrames + m.measuredTicks) << "\n";
			output << "tick_sequence=fixed 1/60 s ticks 0.." << (m.warmupFrames + m.measuredTicks - 1) << ", measured ticks " << m.warmupFrames << ".." << (m.warmupFrames + m.measuredTicks - 1) << "\n";
			output << "camera=solar orbit yaw=90deg pitch=34deg distance=300 fov=45 far=6000; solar belt=1200\n";
			output << "flight_seed=" << m.flightSeed << " emit_tick=" << m.emitTick << "\n";
      output << "stress_case=V12 stress_closeup: tracking close-up camera (position=emitter+(0,0,2.0), looking along -z at the emitter, view depth=2.0), 4 synthetic effects (core diameter=0.6, pixel clamp off), seeds=0x511,0x522,0x533,0x544, warmup_frames=" << stress.warmupFrames << ", measured_ticks=" << stress.measuredTicks << "\n";
			output << "gl_renderer=" << gl.renderer << "\n";
			output << "gl_vendor=" << gl.vendor << "\n";
			output << "viewport=" << gl.viewportWidth << "x" << gl.viewportHeight << "\n";
			output << "viewport_source=glGetIntegerv(GL_VIEWPORT) read at report time\n";
			output << "viewport_note=actual verification window; 05-issues.md reference condition is 1920x1080 on a discrete GPU\n";
			output << "gpu_timing=" << (envFlag("DSH_VFX_PERF_NO_GPU_QUERY") ? "disabled" : "GL_TIME_ELAPSED") << "; n/a until completed\n";
			output << "wall_clock_scope=solar update + VFX update/freeze + scene render + resolve + bloom + composite; CPU submission, no swap or UI\n";
			output << "core_coverage=estimate: sum of projected core discs (pi*r_px^2) using the VfxViewBuilder core radius rule (geometric radius, minPixels floor scaled by radiance coverage, maxPixels cap) and the camera view-projection/viewport height; overlaps double-counted, glow falloff excluded; n/a when no snapshot or no viewport\n";
			output << "budget_cpu_update_build_median_ms=" << fmtFixed(budget.cpuTargetMs, 2) << "\n";
			output << "budget_frame_p95_increment_ms=" << fmtFixed(budget.frameP95TargetMs, 2) << "\n";
			output << "budget_gpu_channel_median_ms=" << fmtFixed(budget.gpuTargetMs, 2) << "\n";
			output << "budget_strict=" << (budget.strict ? "yes" : "no") << "\n";
			output << "result_cpu_update_build_median_ms=" << fmtFixed(budget.cpuMedianMs, 4) << "\n";
			output << "result_cpu_within_target=" << (!budget.measured ? "n/a" : (budget.cpuWithin ? "yes" : "no")) << "\n";
			output << "result_frame_p95_increment_ms=" << fmtFixed(budget.frameP95Ms, 4) << "\n";
			output << "result_frame_p95_within_target=" << (!budget.measured ? "n/a" : (budget.frameP95Within ? "yes" : "no")) << "\n";
			output << "result_gpu_channel_median_ms=" << (budget.gpuMeasured ? fmtFixed(budget.gpuMedianMs, 4) : std::string("n/a")) << "\n";
			output << "result_gpu_within_target=" << (!budget.gpuMeasured ? "n/a" : (budget.gpuWithin ? "yes" : "no")) << "\n";
			output << "result_overall=" << budget.overall << "\n";
			output << "dCB_median_ms=" << fmtFixed(timing.dcbMedian, 4) << "\n";
			output << "dCB_p95_ms=" << fmtFixed(timing.dcbP95, 4) << "\n";
			output << "dCA_median_ms=" << fmtFixed(timing.dcaMedian, 4) << "\n";
			output << "dCA_p95_ms=" << fmtFixed(timing.dcaP95, 4) << "\n";
			output << "stress_active_effects=" << stress.activeEffects << "\n";
			output << "stress_visible_min=" << stress.minVisible << "\n";
			output << "stress_ribbon_triangles_median=" << stress.ribbonTrianglesMedian << "\n";
			output << "stress_sprite_instances_median=" << stress.spriteInstancesMedian << "\n";
			output << "stress_core_coverage_px_median=" << fmtFixed(stress.coreCoveragePxMedian, 1) << "\n";
			output << "stress_core_coverage_viewport_pct_median=" << fmtFixed(stress.coreCoverageViewportPctMedian, 2) << "\n";
			output << "stress_wall_ms_median=" << fmtFixed(stress.medianWallMs, 4) << "\n";
			output << "samples_csv=" << artifacts.samplesCsv << "\n";
			output << "stress_csv=" << artifacts.stressCsv << "\n";
			output << "config_txt=" << artifacts.configTxt << "\n";
			output.flush();
			if (!output)
			{
				error = "cannot write " + artifacts.configTxt;
				return false;
			}
			return true;
		}
	}

	void RuntimeVfxPerfVerification::report(GLframework::AppRuntimeContext& context, const RuntimeVerificationConfig& /*config*/)
	{
		RunState state{};

		PerfRecipes recipes{};
		std::string recipeError;
		const bool recipesOk = loadPerfRecipes(recipes, recipeError);
		const bool fullMode = envFlag("DSH_VFX_PERF_FULL");
		const bool strictBudget = envFlag("DSH_VFX_PERF_STRICT");
		const std::string modeName = fullMode ? "full" : "quick";

		// ---------------- V14: pure-CPU lifecycle cases -------------------
		{
			CaseLog log{};
			std::string summary;
			if (!recipesOk)
			{
				log.require(false, "cannot load the solar-eject recipe: " + recipeError);
			}
			else
			{
				caseLifecycle100(recipes, state, log, summary);
			}
			emitCase(state, "V14", "lifecycle100", log);
			if (log.passed() && !summary.empty()) emitInfo(summary);
		}
		{
			CaseLog log{};
			std::string summary;
			if (!recipesOk) log.require(false, "cannot load the solar-eject recipe: " + recipeError);
			else caseSceneSwitches(recipes, state, log, summary);
			emitCase(state, "V14", "scene_switches20", log);
			if (log.passed() && !summary.empty()) emitInfo(summary);
		}
		{
			CaseLog log{};
			std::string summary;
			if (!recipesOk) log.require(false, "cannot load the solar-eject recipe: " + recipeError);
			else caseStaleHandles(recipes, state, log, summary);
			emitCase(state, "V14", "stale_handles", log);
			if (log.passed() && !summary.empty()) emitInfo(summary);
		}
		{
			CaseLog log{};
			std::string summary;
			if (!recipesOk) log.require(false, "cannot load the solar-eject recipe: " + recipeError);
			else caseCapacityStable(recipes, state, log, summary);
			emitCase(state, "V14", "capacity_stable", log);
			if (log.passed() && !summary.empty()) emitInfo(summary);
		}

		// ---------------- V12: real-renderer measurements -----------------
		PerfMeasurement measurement{};
		measurement.warmupFrames = fullMode ? 120 : 8;
		measurement.measuredTicks = fullMode ? 600 : 16;
		TimingSummary timing{};
		int gpuAvailableFrames = 0;
		int gpuTotalFrames = 0;
		double gpuMedianMs = 0.0;
		std::uint64_t gpuSourceFrameId = 0;
		std::string gpuText = "n/a";
		const bool canRender = recipesOk && context.cameraLights.camera != nullptr && context.renderResources.renderer() != nullptr;

		if (canRender)
		{
			const CameraPose saved = saveCameraPose(context.cameraLights.camera);
			// Fixed viewing pose for every interleaved frame: the effect path
			// around the origin stays inside the view.
			auto& camera = *context.cameraLights.camera;
			const float oldFar = camera.mFar;
			auto* perspective = dynamic_cast<PerspectiveCamera*>(&camera);
			const float oldFov = perspective ? perspective->mFovy : 45.0f;
			camera.mFar = 6000.0f;
			if (perspective) perspective->mFovy = 45.0f;
			GL_SOLAR::OrbitCameraRig rig{};
			rig.distance = 300.0f;
			GL_SOLAR::applyRigToCamera(rig, camera);
			context.renderResources.renderer()->setVfxGpuTimingEnabled(!envFlag("DSH_VFX_PERF_NO_GPU_QUERY"));
			const bool sequenceRan = runInterleaved(context, recipes, measurement);
			context.renderResources.renderer()->setVfxGpuTimingEnabled(true);
			camera.mFar = oldFar;
			if (perspective) perspective->mFovy = oldFov;
			restoreCameraPose(context.cameraLights.camera, saved);
			if (!sequenceRan)
			{
				measurement.sequenceOk = false;
			}
			if (measurement.sequenceOk) timing = summarizeTiming(measurement);
		}
		else
		{
			measurement.sequenceError = !recipesOk ? ("recipe: " + recipeError) : "camera or renderer is not available";
		}

		{
			CaseLog log{};
			if (!canRender || !measurement.sequenceOk)
			{
				log.require(false, "cannot run V12 measurements: " + measurement.sequenceError);
			}
			else
			{
				checkNoEffect(measurement, log);
			}
			emitCase(state, "V12", "no_effect_zero", log);
		}
		{
			CaseLog log{};
			int peakActive = 0;
			if (!canRender || !measurement.sequenceOk)
			{
				log.require(false, "cannot run V12 measurements: " + measurement.sequenceError);
			}
			else
			{
				checkStatsValid(measurement, log, peakActive);
			}
			state.peakActiveEffects = std::max(state.peakActiveEffects, peakActive);
			emitCase(state, "V12", "stats_valid", log);
		}
		{
			CaseLog log{};
			if (!canRender || !measurement.sequenceOk)
			{
				log.require(false, "cannot run V12 measurements: " + measurement.sequenceError);
			}
			else
			{
				checkGpuTiming(measurement, log, gpuAvailableFrames, gpuTotalFrames, gpuMedianMs, gpuSourceFrameId, gpuText);
			}
			emitCase(state, "V12", "gpu_not_zero", log);
		}
		{
			CaseLog log{};
			std::string summary;
			if (!canRender || !measurement.sequenceOk)
			{
				log.require(false, "cannot run V12 measurements: " + measurement.sequenceError);
			}
			else
			{
				checkInterleaved(measurement, log, timing, summary);
			}
			emitCase(state, "V12", "interleaved", log);
			if (log.passed() && !summary.empty()) emitInfo(summary);
		}
		{
			CaseLog log{};
			std::string summary;
			if (!canRender)
			{
				log.require(false, "cannot run the paused-camera case: " + measurement.sequenceError);
			}
			else
			{
				casePausedCamera(context, recipes, state, log, summary);
			}
			emitCase(state, "V12", "paused_camera", log);
			if (log.passed() && !summary.empty()) emitInfo(summary);
		}
		{
			CaseLog log{};
			std::string summary;
			if (!canRender)
			{
				log.require(false, "cannot run the pool-full case: " + measurement.sequenceError);
			}
			else
			{
				casePeakPool(context, recipes, state, log, summary);
			}
			emitCase(state, "V12", "peak_pool", log);
			if (log.passed() && !summary.empty()) emitInfo(summary);
		}
		// V12 close-up stress sample (high coverage: 4 full effects at 2.0 units).
		StressMeasurement stress{};
		{
			CaseLog log{};
			std::string summary;
			if (!canRender)
			{
				log.require(false, "cannot run the close-up stress case: " + measurement.sequenceError);
			}
			else
			{
				caseStressCloseup(context, recipes, state, log, summary, measurement.warmupFrames, measurement.measuredTicks, stress);
			}
			emitCase(state, "V12", "stress_closeup", log);
			if (log.passed() && !summary.empty()) emitInfo(summary);
		}

		// ---------------- V14: GL release / rebuild -----------------------
		{
			CaseLog log{};
			std::string summary;
			if (!canRender)
			{
				log.require(false, "cannot run the VFX release case: " + measurement.sequenceError);
			}
			else
			{
				caseResourcesReleased(context, recipes, state, log, summary);
			}
			emitCase(state, "V14", "resources_released", log);
			if (log.passed() && !summary.empty()) emitInfo(summary);
		}

		// ---------------- V12 budget + artifacts --------------------------
		PerfBudget budget{};
		budget.strict = strictBudget;
		budget.measured = canRender && measurement.sequenceOk;
		if (budget.measured)
		{
			std::vector<double> updateBuild;
			for (int round = 0; round < PerfMeasurement::kRounds; ++round)
				for (int t = 0; t < measurement.measuredTicks; ++t)
				{
					const auto& c = measurement.samples[2][round][t];
					const auto& b = measurement.samples[1][round][t];
					updateBuild.push_back(c.updateMs + c.cpuBuildMs - b.updateMs);
				}
			budget.cpuMedianMs = medianOf(updateBuild);
			budget.cpuWithin = budget.cpuMedianMs <= budget.cpuTargetMs;
			budget.frameP95Ms = timing.dcbP95;
			budget.frameP95Within = budget.frameP95Ms <= budget.frameP95TargetMs;
			budget.gpuMeasured = gpuAvailableFrames > 0;
			budget.gpuMedianMs = gpuMedianMs;
			budget.gpuWithin = budget.gpuMeasured && budget.gpuMedianMs <= budget.gpuTargetMs;
			const bool cpuExceeded = !budget.cpuWithin;
			const bool frameExceeded = !budget.frameP95Within;
			const bool gpuExceeded = budget.gpuMeasured && !budget.gpuWithin;
			budget.overall = (cpuExceeded || frameExceeded || gpuExceeded) ? "exceeded" : "within";
		}
		else
		{
			budget.overall = "n/a";
		}

		GlInfo glInfo = queryGlInfo();
		PerfArtifacts artifacts{};
		if (fullMode)
		{
			{
				CaseLog log{};
				std::string summary;
				artifacts = preparePerfArtifacts();
				if (!artifacts.ready)
				{
					log.require(false, artifacts.error);
				}
				else if (!budget.measured)
				{
					log.require(false, "measurements did not run: " + measurement.sequenceError);
				}
				else
				{
					std::string writeError;
					artifacts.wroteSamples = writeSamplesCsv(measurement, artifacts, writeError);
					log.require(artifacts.wroteSamples, "samples CSV: " + writeError);
					artifacts.wroteStress = writeStressCsv(stress, artifacts, writeError);
					log.require(artifacts.wroteStress, "stress CSV: " + writeError);
					artifacts.wroteConfig = writePerfConfig(measurement, stress, timing, budget, artifacts, recipes, glInfo, modeName, writeError);
					log.require(artifacts.wroteConfig, "config: " + writeError);
				}
				if (log.passed())
				{
					summary = "artifacts: dir=" + artifacts.dir + " samples=" + artifacts.samplesCsv + " stress=" + artifacts.stressCsv + " config=" + artifacts.configTxt;
				}
				emitCase(state, "V12", "artifacts", log);
				if (log.passed() && !summary.empty()) emitInfo(summary);
			}
			{
				CaseLog log{};
				log.require(budget.passed(), "budget exceeded under DSH_VFX_PERF_STRICT=1: cpuUpdateBuildMedianMs=" + fmtFixed(budget.cpuMedianMs, 4)
					+ " (target " + fmtFixed(budget.cpuTargetMs, 2) + "), frameP95IncrementMs=" + fmtFixed(budget.frameP95Ms, 4)
					+ " (target " + fmtFixed(budget.frameP95TargetMs, 2) + "), gpuChannelMedianMs="
					+ (budget.gpuMeasured ? fmtFixed(budget.gpuMedianMs, 4) : std::string("n/a")) + " (target " + fmtFixed(budget.gpuTargetMs, 2) + ")");
				emitCase(state, "V12", "budget", log);
			}
		}
		else if (strictBudget && budget.overall == "exceeded")
		{
			++state.failures;
			state.detail += "V12/budget: budget exceeded under DSH_VFX_PERF_STRICT=1: cpuUpdateBuildMedianMs=" + fmtFixed(budget.cpuMedianMs, 4)
				+ " frameP95IncrementMs=" + fmtFixed(budget.frameP95Ms, 4)
				+ " gpuChannelMedianMs=" + (budget.gpuMeasured ? fmtFixed(budget.gpuMedianMs, 4) : std::string("n/a")) + "\n";
		}

		// ---------------- Summary ----------------------------------------
		// Statistics over the full group's measured frames.
		int framesTotal = 0;
		int vfxFrames = 0;
		std::vector<double> drawCalls, ribbonTriangles, spriteInstances, cpuBuild, cpuUpload, cpuDraw;
		if (canRender && measurement.sequenceOk)
		{
			for (int group = 0; group < PerfMeasurement::kGroups; ++group)
			{
				for (int round = 0; round < PerfMeasurement::kRounds; ++round)
				{
					for (const FrameSample& s : measurement.samples[group][round])
					{
						++framesTotal;
						if (s.executed) ++vfxFrames;
						if (group == 2)
						{
							drawCalls.push_back(static_cast<double>(s.drawCalls));
							ribbonTriangles.push_back(static_cast<double>(s.ribbonTriangles));
							spriteInstances.push_back(static_cast<double>(s.spriteInstances));
							cpuBuild.push_back(s.cpuBuildMs);
							cpuUpload.push_back(s.cpuUploadMs);
							cpuDraw.push_back(s.cpuDrawMs);
						}
					}
				}
			}
		}

		std::cout << "VFX perf timing: frameCpuMsMedian A=" << fmtFixed(timing.medianA, 3) << " B=" << fmtFixed(timing.medianB, 3) << " C=" << fmtFixed(timing.medianC, 3)
			<< " dCB_medianMs=" << fmtFixed(timing.dcbMedian, 3) << " dCB_p95Ms=" << fmtFixed(timing.dcbP95, 3)
			<< " dCB_rangeMs=" << fmtFixed(timing.dcbMin, 3) << ".." << fmtFixed(timing.dcbMax, 3)
			<< " dBA_medianMs=" << fmtFixed(timing.dbaMedian, 3) << " dBA_p95Ms=" << fmtFixed(timing.dbaP95, 3)
			<< " dBA_rangeMs=" << fmtFixed(timing.dbaMin, 3) << ".." << fmtFixed(timing.dbaMax, 3)
			<< " dCA_medianMs=" << fmtFixed(timing.dcaMedian, 3) << " dCA_p95Ms=" << fmtFixed(timing.dcaP95, 3)
			<< " dCA_rangeMs=" << fmtFixed(timing.dcaMin, 3) << ".." << fmtFixed(timing.dcaMax, 3) << "\n";

		const bool gpuReady = gpuAvailableFrames > 0;
		std::cout << "VFX perf stats: recipe=" << (recipesOk ? recipes.source : std::string("unavailable"))
			<< " groups=off,body,full order=ABC,BCA,CAB rounds=" << PerfMeasurement::kRounds
			<< " warmupFrames=" << measurement.warmupFrames << " measuredTicks=" << measurement.measuredTicks
			<< " frames=" << framesTotal << " vfxFrames=" << vfxFrames
			<< " peakActiveEffects=" << state.peakActiveEffects << " poolFull=" << state.poolFullRejected
			<< " drawCallsFull=" << static_cast<int>(medianOf(drawCalls)) << " ribbonTrianglesFull=" << static_cast<int>(medianOf(ribbonTriangles))
			<< " spriteInstancesFull=" << static_cast<int>(medianOf(spriteInstances))
			<< " cpuBuildMsMedian=" << fmtFixed(medianOf(cpuBuild), 4) << " cpuUploadMsMedian=" << fmtFixed(medianOf(cpuUpload), 4) << " cpuDrawMsMedian=" << fmtFixed(medianOf(cpuDraw), 4)
			<< " gpuTimingAvailable=" << (gpuReady ? "yes" : "no") << " gpuTimeMs=" << (gpuReady ? gpuText : std::string("n/a"))
			<< " gpuSourceFrameId=" << (gpuReady ? gpuSourceFrameId : 0ull)
			<< " gpuFrames=" << gpuAvailableFrames << "/" << gpuTotalFrames
			<< " mode=" << modeName
			<< " passed=" << (state.failures == 0 ? "yes" : "no") << "\n";

		std::cout << "VFX perf budget:"
			<< " cpuUpdateBuildMedianMs=" << fmtFixed(budget.cpuMedianMs, 4) << " cpuTargetMs=" << fmtFixed(budget.cpuTargetMs, 2)
			<< " cpuWithinTarget=" << (!budget.measured ? "n/a" : (budget.cpuWithin ? "yes" : "no"))
			<< " frameP95IncrementMs=" << fmtFixed(budget.frameP95Ms, 4) << " p95TargetMs=" << fmtFixed(budget.frameP95TargetMs, 2)
			<< " p95WithinTarget=" << (!budget.measured ? "n/a" : (budget.frameP95Within ? "yes" : "no"))
			<< " dCB_p95Ms=" << fmtFixed(timing.dcbP95, 4)
			<< " gpuChannelMedianMs=" << (budget.gpuMeasured ? fmtFixed(budget.gpuMedianMs, 4) : std::string("n/a")) << " gpuTargetMs=" << fmtFixed(budget.gpuTargetMs, 2)
			<< " gpuWithinTarget=" << (!budget.gpuMeasured ? "n/a" : (budget.gpuWithin ? "yes" : "no"))
			<< " overall=" << budget.overall << " strict=" << (budget.strict ? "yes" : "no") << "\n";

		if (fullMode)
		{
			std::cout << "VFX perf artifacts: samples=" << (artifacts.wroteSamples ? artifacts.samplesCsv : std::string("unavailable"))
				<< " stress=" << (artifacts.wroteStress ? artifacts.stressCsv : std::string("unavailable"))
				<< " config=" << (artifacts.wroteConfig ? artifacts.configTxt : std::string("unavailable")) << "\n";
		}

		if (state.failures != 0)
		{
			RuntimeVerificationOutcome::markFailed();
		}
	}
}
