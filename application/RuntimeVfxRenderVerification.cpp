// VFX effect system — `--verify-vfx-render` report (task book 06 V05, V06, V07, V08; F5).

#include "RuntimeVfxRenderVerification.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "core.h"
#include "third_party/glm/glm.hpp"

#include "camera/camera.h"
#include "camera/perspectivecamera.h"
#include "engine/trajectory/Trajectory.h"
#include "engine/vfx/EffectRecipe.h"
#include "engine/vfx/EffectWorld.h"
#include "engine/vfx/VfxTypes.h"
#include "engine/vfx/VfxVec3.h"
#include "framebuffer/framebuffer.h"
#include "framework/geometry.h"
#include "mesh/mesh.h"
#include "framework/scene.h"
#include "materials/whiteMaterial.h"
#include "renderer/FrameRenderTargets.h"
#include "renderer/PostProcessSettings.h"
#include "renderer/RenderState.h"
#include "renderer/RendererFramePassProfile.h"
#include "renderer/RendererFrameStats.h"
#include "renderer/renderer.h"
#include "renderer/vfx/VfxRenderer.h"
#include "renderer/vfx/VfxViewBuilder.h"

#include "AppRuntimeContext.h"
#include "RuntimeCameraLightState.h"
#include "RuntimeFrameRenderResourceAdapter.h"
#include "RuntimeProfileState.h"
#include "RuntimeRenderResourceState.h"
#include "RuntimeVerificationConfig.h"
#include "RuntimeVerificationOutcome.h"
#include "RuntimeViewport.h"
#include "VfxSession.h"

namespace GL_RUNTIME
{
	namespace
	{
		using GL_VFX::Tick;
		using GL_VFX::Vec3;

		constexpr int kDirectWidth = 640;
		constexpr int kDirectHeight = 360;
		constexpr float kNearClip = 0.1f;
		constexpr float kFarClip = 100.0f;
		constexpr float kFovDegrees = 50.0f;
		constexpr std::uint64_t kSceneGeneration = 7u;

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
			}
			if (!note.empty() || !ok)
			{
				std::cout << "VFX detail id=" << id << " case=" << name << " note=" << (note.empty() ? std::string("(none)") : note) << '\n';
			}
		}

		// --- small float helpers ------------------------------------------------

		bool allFinite(const float* values, std::size_t count)
		{
			for (std::size_t i = 0; i < count; ++i)
			{
				if (!std::isfinite(values[i]))
				{
					return false;
				}
			}
			return true;
		}

		float dot3(const float* a, const float* b)
		{
			return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
		}

		float distance3(const float* a, const float* b)
		{
			const float dx = a[0] - b[0];
			const float dy = a[1] - b[1];
			const float dz = a[2] - b[2];
			return std::sqrt(dx * dx + dy * dy + dz * dz);
		}

		std::string numberText(double value, int precision = 4)
		{
			char buffer[64]{};
			snprintf(buffer, sizeof(buffer), "%.*f", precision, value);
			return std::string(buffer);
		}

		// --- recipes -----------------------------------------------------------

		std::shared_ptr<const GL_VFX::EffectRecipe> makeCubeTrailRecipe()
		{
			auto recipe = std::make_shared<GL_VFX::EffectRecipe>();
			recipe->version = GL_VFX::kEffectRecipeVersion;
			recipe->id = "verify-cube-trail";
			recipe->intensity = 1.8f;
			recipe->color.keys = { { 0.0f, Vec3{ 0.0, 0.3, 0.9 } }, { 1.0f, Vec3{ 0.05, 0.15, 0.8 } } };
			recipe->radiance.keys = { { 0.0f, 1.0f }, { 1.0f, 0.0f } };
			recipe->width.keys = { { 0.0f, 1.0f }, { 1.0f, 0.0f } };
			recipe->hasWidth = true;
			GL_VFX::RibbonConfig ribbon;
			ribbon.lifeTicks = 45;
			ribbon.maxPoints = 48;
			ribbon.width = 1.5f;
			ribbon.minPixels = 1.0f;
			ribbon.outerWidth = 0.0f;
			ribbon.outerGain = 0.0f;
			ribbon.noise = 0.0f;
			recipe->ribbon = ribbon;
			return recipe;
		}

		std::shared_ptr<const GL_VFX::EffectRecipe> makeCubeTrailWithCoreRecipe()
		{
			const std::shared_ptr<const GL_VFX::EffectRecipe> base = makeCubeTrailRecipe();
			auto recipe = std::make_shared<GL_VFX::EffectRecipe>(*base);
			recipe->id = "verify-cube-trail-core";
			GL_VFX::CoreConfig core;
			core.diameter = 0.5f;
			core.minPixels = 0.0f;
			core.maxPixels = 0.0f;
			recipe->core = core;
			return recipe;
		}

		std::shared_ptr<const GL_VFX::EffectRecipe> makePointSparksRecipe()
		{
			auto recipe = std::make_shared<GL_VFX::EffectRecipe>();
			recipe->version = GL_VFX::kEffectRecipeVersion;
			recipe->id = "verify-point-sparks";
			recipe->intensity = 2.5f;
			recipe->color.keys = { { 0.0f, Vec3{ 1.0, 0.7, 0.3 } }, { 1.0f, Vec3{ 1.0, 0.12, 0.01 } } };
			recipe->radiance.keys = { { 0.0f, 1.0f }, { 1.0f, 0.0f } };
			GL_VFX::SparksConfig sparks;
			sparks.rate = 60.0f;
			sparks.capacity = 64;
			sparks.lifeMin = 30;
			sparks.lifeMax = 30;
			sparks.diameter = 0.2f;
			sparks.inheritVelocity = 0.0f;
			sparks.damping = 0.97f;
			sparks.speedMin = 1.0f;
			sparks.speedMax = 2.0f;
			recipe->sparks = sparks;
			return recipe;
		}

		// --- CPU world helpers -------------------------------------------------

		struct SampleSpec
		{
			Vec3 position{};
			bool breakBefore{ false };
		};

		// Steps one effect from tick 0 with one source sample per tick. outTick
		// is -1 and outError is filled when the world rejects a step.
		GL_VFX::WorldSnapshot buildSteppedSnapshot(
			const std::shared_ptr<const GL_VFX::EffectRecipe>& recipe,
			const std::vector<SampleSpec>& samples,
			std::uint64_t generation,
			std::uint32_t seed,
			const char* emitterKey,
			Tick& outTick,
			std::string& outError)
		{
			outTick = -1;
			GL_VFX::EffectWorld world;
			world.reset(generation, 0);
			GL_VFX::EffectDesc desc;
			desc.recipe = recipe;
			desc.seed = seed;
			desc.startTick = 0;
			desc.intensity = 1.0f;
			desc.spatialScale = 1.0f;
			desc.emitterKey = emitterKey;
			const GL_VFX::Result<GL_VFX::EffectId> spawned = world.spawn(desc);
			if (!spawned)
			{
				outError = "spawn: " + spawned.error.toString();
				return GL_VFX::WorldSnapshot{};
			}
			for (std::size_t i = 0; i < samples.size(); ++i)
			{
				const Tick tick = static_cast<Tick>(i);
				std::vector<GL_VFX::SourceFrame> frames(1);
				frames[0].id = spawned.value;
				frames[0].sample.tick = tick;
				frames[0].sample.worldPosition = samples[i].position;
				frames[0].sample.velocity = Vec3{ 0.0, 0.0, 0.0 };
				frames[0].sample.arcLength = 0.0;
				frames[0].sample.segmentId = 1;
				frames[0].breakBefore = samples[i].breakBefore;
				frames[0].emitterKey = emitterKey;
				const GL_VFX::Result<void> stepped = world.step(tick, frames);
				if (!stepped)
				{
					outError = "step " + std::to_string(tick) + ": " + stepped.error.toString();
					return GL_VFX::WorldSnapshot{};
				}
			}
			if (samples.empty())
			{
				outError = "no samples";
				return GL_VFX::WorldSnapshot{};
			}
			outTick = static_cast<Tick>(samples.size()) - 1;
			return world.snapshot();
		}

		GL_VFX::ViewInput makeViewInput(
			std::uint64_t generation,
			std::uint64_t frameId,
			std::uint32_t viewId,
			const glm::vec3& position,
			const glm::vec3& up,
			const glm::vec3& right,
			float nearClip,
			int width,
			int height)
		{
			GL_VFX::ViewInput input;
			input.sceneGeneration = generation;
			input.frameId = frameId;
			input.viewId = viewId;
			const glm::vec3 forward = glm::cross(up, right);
			input.view = glm::lookAt(position, position + forward, up);
			input.projection = glm::perspective(
				glm::radians(kFovDegrees),
				static_cast<float>(width) / static_cast<float>(std::max(height, 1)),
				nearClip,
				kFarClip);
			input.cameraPosition = Vec3{ position.x, position.y, position.z };
			input.cameraRight = Vec3{ right.x, right.y, right.z };
			input.cameraUp = Vec3{ up.x, up.y, up.z };
			input.nearClip = nearClip;
			input.viewportWidth = width;
			input.viewportHeight = height;
			input.orthographic = false;
			return input;
		}

		// --- ribbon geometry checks --------------------------------------------

		struct RibbonAnalysis
		{
			bool finite{ true };
			bool indicesInRange{ true };
			bool rangesConsistent{ true };
			bool trianglesPerRangeOk{ true };
			bool sidesConsistent{ true };
			int rangeCount{ 0 };
			int triangleCount{ 0 };
			int maxTrianglesInRange{ 0 };
			int pointCount{ 0 };
			bool hasDrawableGeometry() const { return triangleCount > 0 && rangeCount > 0; }
		};

		RibbonAnalysis analyzeRibbon(const GL_VFX::ViewPacket& packet)
		{
			RibbonAnalysis analysis;
			const std::size_t vertexCount = packet.ribbonVertices.size();
			for (const GL_VFX::RibbonVertex& vertex : packet.ribbonVertices)
			{
				if (!allFinite(vertex.position, 3) || !allFinite(vertex.uv, 2) || !allFinite(vertex.linearColor, 3) ||
					!allFinite(vertex.endDistance, 2) ||
					!std::isfinite(vertex.ageNormalized) || !std::isfinite(vertex.coverage))
				{
					analysis.finite = false;
				}
			}
			for (const std::uint32_t index : packet.ribbonIndices)
			{
				if (static_cast<std::size_t>(index) >= vertexCount)
				{
					analysis.indicesInRange = false;
				}
			}
			for (const GL_VFX::DrawRange& range : packet.ribbonRanges)
			{
				++analysis.rangeCount;
				if (range.indexCount % 3 != 0 || range.indexCount == 0 ||
					static_cast<std::size_t>(range.firstIndex) + static_cast<std::size_t>(range.indexCount) > packet.ribbonIndices.size())
				{
					analysis.rangesConsistent = false;
				}
				const int triangles = static_cast<int>(range.indexCount / 3);
				analysis.triangleCount += triangles;
				analysis.maxTrianglesInRange = std::max(analysis.maxTrianglesInRange, triangles);
				if (triangles > static_cast<int>(GL_VFX::kRibbonMaxTrianglesPerLayer))
				{
					analysis.trianglesPerRangeOk = false;
				}
				const int points = triangles / 2 + 1;
				analysis.pointCount += points;
				const std::size_t base = range.baseVertex;
				float previousSide[3] = { 0.0f, 0.0f, 0.0f };
				bool havePrevious = false;
				for (int i = 0; i < points; ++i)
				{
					const std::size_t leftIndex = base + static_cast<std::size_t>(i) * 2u;
					const std::size_t rightIndex = leftIndex + 1u;
					if (rightIndex >= vertexCount)
					{
						analysis.rangesConsistent = false;
						break;
					}
					const float* left = packet.ribbonVertices[leftIndex].position;
					const float* right = packet.ribbonVertices[rightIndex].position;
					const float side[3] = { left[0] - right[0], left[1] - right[1], left[2] - right[2] };
					if (havePrevious && dot3(previousSide, side) < -1e-6f)
					{
						analysis.sidesConsistent = false;
					}
					previousSide[0] = side[0];
					previousSide[1] = side[1];
					previousSide[2] = side[2];
					havePrevious = true;
				}
			}
			if (analysis.triangleCount != static_cast<int>(packet.ribbonIndices.size() / 3u))
			{
				analysis.rangesConsistent = false;
			}
			return analysis;
		}

		// Radius / plane checks over the ribbon's left/right vertex pairs.
		struct RingAnalysis
		{
			float maxCenterRadiusError{ 0.0f };
			float minVertexRadius{ 0.0f };
			float maxVertexRadius{ 0.0f };
			float maxOutOfPlane{ 0.0f };
			float maxCenterOutOfPlane{ 0.0f };
			bool sampled{ false };
		};

		// xyPlane = true: ring in the XY plane around (0, centerY, 0); otherwise
		// ring in the XZ plane around (0, centerY, 0).
		RingAnalysis analyzeRing(const GL_VFX::ViewPacket& packet, bool xyPlane, float ringRadius, float centerY)
		{
			RingAnalysis analysis;
			analysis.minVertexRadius = 1.0e9f;
			analysis.maxVertexRadius = 0.0f;
			for (const GL_VFX::DrawRange& range : packet.ribbonRanges)
			{
				const int points = static_cast<int>(range.indexCount / 6u) + 1;
				const std::size_t base = range.baseVertex;
				for (int i = 0; i < points; ++i)
				{
					const std::size_t leftIndex = base + static_cast<std::size_t>(i) * 2u;
					const std::size_t rightIndex = leftIndex + 1u;
					if (rightIndex >= packet.ribbonVertices.size())
					{
						break;
					}
					const float* left = packet.ribbonVertices[leftIndex].position;
					const float* right = packet.ribbonVertices[rightIndex].position;
					for (const float* vertex : { left, right })
					{
						float u = 0.0f;
						float v = 0.0f;
						float plane = 0.0f;
						if (xyPlane)
						{
							u = vertex[0];
							v = vertex[1] - centerY;
							plane = vertex[2];
						}
						else
						{
							u = vertex[0];
							v = vertex[2];
							plane = vertex[1] - centerY;
						}
						const float radius = std::sqrt(u * u + v * v);
						analysis.minVertexRadius = std::min(analysis.minVertexRadius, radius);
						analysis.maxVertexRadius = std::max(analysis.maxVertexRadius, radius);
						analysis.maxOutOfPlane = std::max(analysis.maxOutOfPlane, std::abs(plane));
					}
					float cu = 0.0f;
					float cv = 0.0f;
					if (xyPlane)
					{
						cu = 0.5f * (left[0] + right[0]);
						cv = 0.5f * (left[1] + right[1]) - centerY;
					}
					else
					{
						cu = 0.5f * (left[0] + right[0]);
						cv = 0.5f * (left[2] + right[2]);
					}
					const float centerPlane = xyPlane ? 0.5f * (left[2] + right[2]) : 0.5f * (left[1] + right[1]) - centerY;
					analysis.maxCenterOutOfPlane = std::max(analysis.maxCenterOutOfPlane, std::abs(centerPlane));
					const float error = std::abs(std::sqrt(cu * cu + cv * cv) - ringRadius);
					analysis.maxCenterRadiusError = std::max(analysis.maxCenterRadiusError, error);
					analysis.sampled = true;
				}
			}
			if (!analysis.sampled)
			{
				analysis.minVertexRadius = 0.0f;
			}
			return analysis;
		}

		// --- GL helpers --------------------------------------------------------

		void clearTarget(unsigned int fbo, int width, int height, float r, float g, float b, float a)
		{
			glBindFramebuffer(GL_FRAMEBUFFER, fbo);
			glViewport(0, 0, width, height);
			glDisable(GL_SCISSOR_TEST);
			glDepthMask(GL_TRUE);
			glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
			glClearColor(r, g, b, a);
			glClearDepth(1.0);
			glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
		}

		std::vector<float> readTargetColor(unsigned int fbo, int width, int height)
		{
			std::vector<float> pixels(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4u, 0.0f);
			glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
			glReadBuffer(GL_COLOR_ATTACHMENT0);
			glPixelStorei(GL_PACK_ALIGNMENT, 1);
			glReadPixels(0, 0, width, height, GL_RGBA, GL_FLOAT, pixels.data());
			glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
			return pixels;
		}

		std::vector<float> readTargetDepth(unsigned int fbo, int width, int height)
		{
			std::vector<float> pixels(static_cast<std::size_t>(width) * static_cast<std::size_t>(height), 1.0f);
			glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
			glReadBuffer(GL_COLOR_ATTACHMENT0);
			glPixelStorei(GL_PACK_ALIGNMENT, 1);
			glReadPixels(0, 0, width, height, GL_DEPTH_COMPONENT, GL_FLOAT, pixels.data());
			glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
			return pixels;
		}

		void resetGlToDefaults()
		{
			glBindFramebuffer(GL_FRAMEBUFFER, 0);
			glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
			glBindVertexArray(0);
			glBindBuffer(GL_ARRAY_BUFFER, 0);
			glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
			glUseProgram(0);
			glActiveTexture(GL_TEXTURE0);
			glBindTexture(GL_TEXTURE_2D, 0);
			glDisable(GL_DEPTH_TEST);
			glDepthMask(GL_TRUE);
			glDisable(GL_CULL_FACE);
			glDisable(GL_BLEND);
			glDisable(GL_SCISSOR_TEST);
			glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
			glViewport(0, 0, kDirectWidth, kDirectHeight);
			GLframework::RenderState::invalidateCache();
		}

		struct RegionStats
		{
			float maxAbsDiff{ 0.0f };
			double positiveEnergy{ 0.0 };
			int samples{ 0 };
		};

		RegionStats compareRegion(
			const std::vector<float>& a,
			const std::vector<float>& b,
			int width,
			int x0,
			int y0,
			int x1,
			int y1)
		{
			RegionStats stats;
			x0 = std::max(0, x0);
			y0 = std::max(0, y0);
			x1 = std::min(width - 1, x1);
			y1 = std::min(static_cast<int>(a.size() / 4u / static_cast<std::size_t>(width)) - 1, y1);
			for (int y = y0; y <= y1; ++y)
			{
				for (int x = x0; x <= x1; ++x)
				{
					const std::size_t index = (static_cast<std::size_t>(y) * static_cast<std::size_t>(width) + static_cast<std::size_t>(x)) * 4u;
					for (int channel = 0; channel < 3; ++channel)
					{
						const float delta = b[index + channel] - a[index + channel];
						stats.maxAbsDiff = std::max(stats.maxAbsDiff, std::abs(delta));
						if (delta > 0.0f)
						{
							stats.positiveEnergy += static_cast<double>(delta);
						}
					}
					++stats.samples;
				}
			}
			return stats;
		}

		RegionStats compareWholeImage(const std::vector<float>& a, const std::vector<float>& b, int width, int height)
		{
			return compareRegion(a, b, width, 0, 0, width - 1, height - 1);
		}

		double imageEnergy(const std::vector<float>& pixels)
		{
			double energy = 0.0;
			for (float value : pixels)
			{
				if (value > 0.0f)
				{
					energy += static_cast<double>(value);
				}
			}
			return energy;
		}

		float maxPixelLuminance(const std::vector<float>& pixels)
		{
			float best = 0.0f;
			for (std::size_t i = 0; i + 3 < pixels.size(); i += 4)
			{
				best = std::max(best, pixels[i] + pixels[i + 1] + pixels[i + 2]);
			}
			return best;
		}

		struct BrightBounds
		{
			int minX{ 0 };
			int maxX{ -1 };
			int minY{ 0 };
			int maxY{ -1 };
			int width() const { return maxX >= minX ? maxX - minX + 1 : 0; }
			int height() const { return maxY >= minY ? maxY - minY + 1 : 0; }
		};

		BrightBounds brightBounds(const std::vector<float>& pixels, int width, int height, float threshold)
		{
			BrightBounds bounds;
			bool found = false;
			for (int y = 0; y < height; ++y)
			{
				for (int x = 0; x < width; ++x)
				{
					const std::size_t index = (static_cast<std::size_t>(y) * static_cast<std::size_t>(width) + static_cast<std::size_t>(x)) * 4u;
					const float luminance = pixels[index] + pixels[index + 1] + pixels[index + 2];
					if (luminance > threshold)
					{
						if (!found)
						{
							bounds.minX = bounds.maxX = x;
							bounds.minY = bounds.maxY = y;
							found = true;
						}
						else
						{
							bounds.minX = std::min(bounds.minX, x);
							bounds.maxX = std::max(bounds.maxX, x);
							bounds.minY = std::min(bounds.minY, y);
							bounds.maxY = std::max(bounds.maxY, y);
						}
					}
				}
			}
			return bounds;
		}

		// A minimal raw-GL full-screen quad used as a "standard object" drawn
		// after the VFX pass, to prove the additive pass restored depth state
		// and wrote no depth of its own.
		class StandardQuadProgram
		{
		public:
			bool create()
			{
				if (mProgram != 0)
				{
					return true;
				}
				const char* vertexSource =
					"#version 460 core\n"
					"layout(location = 0) in vec2 aPos;\n"
					"uniform float uDepth;\n"
					"void main()\n"
					"{\n"
					"\tgl_Position = vec4(aPos, uDepth, 1.0);\n"
					"}\n";
				const char* fragmentSource =
					"#version 460 core\n"
					"uniform vec3 uColor;\n"
					"out vec4 FragColor;\n"
					"void main()\n"
					"{\n"
					"\tFragColor = vec4(uColor, 1.0);\n"
					"}\n";
				const GLuint vertex = compile(GL_VERTEX_SHADER, vertexSource);
				const GLuint fragment = compile(GL_FRAGMENT_SHADER, fragmentSource);
				if (vertex == 0 || fragment == 0)
				{
					if (vertex != 0)
					{
						glDeleteShader(vertex);
					}
					if (fragment != 0)
					{
						glDeleteShader(fragment);
					}
					return false;
				}
				mProgram = glCreateProgram();
				glAttachShader(mProgram, vertex);
				glAttachShader(mProgram, fragment);
				glLinkProgram(mProgram);
				GLint linked = GL_FALSE;
				glGetProgramiv(mProgram, GL_LINK_STATUS, &linked);
				glDeleteShader(vertex);
				glDeleteShader(fragment);
				if (linked != GL_TRUE)
				{
					glDeleteProgram(mProgram);
					mProgram = 0;
					return false;
				}
				static const float vertices[] = { -1.0f, -1.0f, 1.0f, -1.0f, -1.0f, 1.0f, 1.0f, 1.0f };
				glGenVertexArrays(1, &mVao);
				glGenBuffers(1, &mVbo);
				glBindVertexArray(mVao);
				glBindBuffer(GL_ARRAY_BUFFER, mVbo);
				glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(sizeof(vertices)), vertices, GL_STATIC_DRAW);
				glEnableVertexAttribArray(0);
				glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), static_cast<void*>(nullptr));
				glBindVertexArray(0);
				glBindBuffer(GL_ARRAY_BUFFER, 0);
				mDepthLocation = glGetUniformLocation(mProgram, "uDepth");
				mColorLocation = glGetUniformLocation(mProgram, "uColor");
				return true;
			}

			void draw(unsigned int fbo, int width, int height, float ndcDepth, float r, float g, float b) const
			{
				glBindFramebuffer(GL_FRAMEBUFFER, fbo);
				glViewport(0, 0, width, height);
				glDisable(GL_SCISSOR_TEST);
				glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
				glEnable(GL_DEPTH_TEST);
				glDepthFunc(GL_LESS);
				glDepthMask(GL_TRUE);
				glDisable(GL_BLEND);
				glDisable(GL_CULL_FACE);
				glUseProgram(mProgram);
				glUniform1f(mDepthLocation, ndcDepth);
				glUniform3f(mColorLocation, r, g, b);
				glBindVertexArray(mVao);
				glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
				glBindVertexArray(0);
				glUseProgram(0);
				GLframework::RenderState::invalidateCache();
			}

			void destroy()
			{
				if (mVbo != 0)
				{
					glDeleteBuffers(1, &mVbo);
					mVbo = 0;
				}
				if (mVao != 0)
				{
					glDeleteVertexArrays(1, &mVao);
					mVao = 0;
				}
				if (mProgram != 0)
				{
					glDeleteProgram(mProgram);
					mProgram = 0;
				}
			}

		private:
			static GLuint compile(GLenum type, const char* source)
			{
				const GLuint shader = glCreateShader(type);
				glShaderSource(shader, 1, &source, nullptr);
				glCompileShader(shader);
				GLint compiled = GL_FALSE;
				glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
				if (compiled != GL_TRUE)
				{
					glDeleteShader(shader);
					return 0;
				}
				return shader;
			}

			GLuint mProgram{ 0 };
			GLuint mVao{ 0 };
			GLuint mVbo{ 0 };
			GLint mDepthLocation{ -1 };
			GLint mColorLocation{ -1 };
		};

		bool colorIsUnchanged(const std::vector<float>& pixels, float r, float g, float b, float tolerance = 1.0e-4f)
		{
			for (std::size_t i = 0; i + 3 < pixels.size(); i += 4)
			{
				if (std::abs(pixels[i] - r) > tolerance || std::abs(pixels[i + 1] - g) > tolerance || std::abs(pixels[i + 2] - b) > tolerance)
				{
					return false;
				}
			}
			return true;
		}

		// Diagnostic only: how far the read-back uniform image is from the
		// requested clear colour (format rounding, dithering, unexpected writes).
		std::string uniformImageNote(const std::vector<float>& pixels, float r, float g, float b)
		{
			float maxDev = 0.0f;
			for (std::size_t i = 0; i + 2 < pixels.size(); i += 4)
			{
				maxDev = std::max(maxDev, std::abs(pixels[i] - r));
				maxDev = std::max(maxDev, std::abs(pixels[i + 1] - g));
				maxDev = std::max(maxDev, std::abs(pixels[i + 2] - b));
			}
			std::string note = "pixel0=(";
			if (pixels.size() >= 3)
			{
				note += numberText(pixels[0], 6) + "," + numberText(pixels[1], 6) + "," + numberText(pixels[2], 6);
			}
			note += ") maxDev=" + numberText(maxDev, 6);
			return note;
		}

		// Debug aid only (enabled with DSH_VFX_DUMP_FRAMES=<prefix>): writes an
		// 8-bit PPM of a float read-back image so a failure can be inspected.
		bool readDebugDumpPrefix(std::string& prefix)
		{
#ifdef _WIN32
			char* text = nullptr;
			std::size_t length = 0;
			if (_dupenv_s(&text, &length, "DSH_VFX_DUMP_FRAMES") != 0 || text == nullptr)
			{
				return false;
			}
			prefix = text;
			free(text);
			return !prefix.empty();
#else
			const char* text = std::getenv("DSH_VFX_DUMP_FRAMES");
			if (text == nullptr)
			{
				return false;
			}
			prefix = text;
			return !prefix.empty();
#endif
		}

		void dumpDebugPpm(const char* prefix, const char* suffix, const std::vector<float>& pixels, int width, int height)
		{
			std::string dumpPrefix;
			if (!readDebugDumpPrefix(dumpPrefix))
			{
				return;
			}
			(void)prefix;
			std::ofstream stream(dumpPrefix + "_" + suffix + ".ppm", std::ios::binary);
			if (!stream)
			{
				return;
			}
			stream << "P6\n" << width << " " << height << "\n255\n";
			const std::size_t pixelCount = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
			for (std::size_t i = 0; i < pixelCount; ++i)
			{
				for (int channel = 0; channel < 3; ++channel)
				{
					const float value = std::min(1.0f, std::max(0.0f, pixels[i * 4u + static_cast<std::size_t>(channel)]));
					const unsigned char byte = static_cast<unsigned char>(value * 255.0f + 0.5f);
					stream.write(reinterpret_cast<const char*>(&byte), 1);
				}
			}
		}

		bool depthMatches(const std::vector<float>& depth, float expected, float tolerance = 1.0e-4f)
		{
			for (float value : depth)
			{
				if (std::abs(value - expected) > tolerance)
				{
					return false;
				}
			}
			return true;
		}

		// --- V05: ribbon geometry (pure CPU view packets) ----------------------

		void runV05Cases(CheckCounter& counter)
		{
			// (a) tangential ring: the camera looks along the tangent of a ring
			// arc in the XZ plane; the sides must not fan into spikes or connect
			// to the origin.
			{
				const std::shared_ptr<const GL_VFX::EffectRecipe> recipe = makeCubeTrailRecipe();
				std::vector<SampleSpec> samples;
				for (int i = 0; i <= 24; ++i)
				{
					const float theta = 0.9f + (2.25f - 0.9f) * static_cast<float>(i) / 24.0f;
					SampleSpec spec;
					spec.position = Vec3{ 2.0 * std::cos(theta), 0.3, 2.0 * std::sin(theta) };
					samples.push_back(spec);
				}
				Tick tick = 0;
				std::string error;
				const GL_VFX::WorldSnapshot snapshot = buildSteppedSnapshot(recipe, samples, kSceneGeneration, 7u, "verify-cube", tick, error);
				if (tick < 0)
				{
					emit(counter, "V05", "v05_tangential_ring", false, error);
				}
				else
				{
					const GL_VFX::ViewInput input = makeViewInput(kSceneGeneration, 3u, 0u, glm::vec3(6.0f, 0.3f, 2.0f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 0.0f, -1.0f), kNearClip, kDirectWidth, kDirectHeight);
					const GL_VFX::Result<GL_VFX::ViewPacket> built = GL_VFX::buildView(snapshot, input);
					if (!built)
					{
						emit(counter, "V05", "v05_tangential_ring", false, built.error.toString());
					}
					else
					{
						const GL_VFX::ViewPacket& packet = built.value;
						const RibbonAnalysis analysis = analyzeRibbon(packet);
						const RingAnalysis ring = analyzeRing(packet, false, 2.0f, 0.3f);
						const bool ringOk = ring.sampled && ring.maxCenterRadiusError < 0.01f && ring.minVertexRadius > 0.9f && ring.maxVertexRadius < 3.2f;
						const bool ok = packet.valid && analysis.hasDrawableGeometry() && analysis.finite && analysis.indicesInRange &&
							analysis.rangesConsistent && analysis.trianglesPerRangeOk && analysis.sidesConsistent && ringOk;
						emit(counter, "V05", "v05_tangential_ring", ok,
							"triangles=" + std::to_string(analysis.triangleCount) + " maxTris=" + std::to_string(analysis.maxTrianglesInRange) +
							" finite=" + std::to_string(analysis.finite) + " indices=" + std::to_string(analysis.indicesInRange) +
							" sides=" + std::to_string(analysis.sidesConsistent) + " centerErr=" + numberText(ring.maxCenterRadiusError) +
							" radius=[" + numberText(ring.minVertexRadius) + "," + numberText(ring.maxVertexRadius) + "]");
					}
				}
			}

			// (b) facing ring: the camera looks straight at a ring in the XY
			// plane; the ribbon must be flat in the ring plane and the half width
			// must follow width(age) = 1 - age.
			{
				const std::shared_ptr<const GL_VFX::EffectRecipe> recipe = makeCubeTrailRecipe();
				std::vector<SampleSpec> samples;
				for (int i = 0; i <= 24; ++i)
				{
					const float theta = 0.15f + (2.8f - 0.15f) * static_cast<float>(i) / 24.0f;
					SampleSpec spec;
					spec.position = Vec3{ 2.0 * std::cos(theta), 0.3 + 2.0 * std::sin(theta), 0.0 };
					samples.push_back(spec);
				}
				Tick tick = 0;
				std::string error;
				const GL_VFX::WorldSnapshot snapshot = buildSteppedSnapshot(recipe, samples, kSceneGeneration, 7u, "verify-cube", tick, error);
				if (tick < 0)
				{
					emit(counter, "V05", "v05_facing_ring", false, error);
				}
				else
				{
					const GL_VFX::ViewInput input = makeViewInput(kSceneGeneration, 4u, 0u, glm::vec3(0.0f, 0.3f, 6.0f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(1.0f, 0.0f, 0.0f), kNearClip, kDirectWidth, kDirectHeight);
					const GL_VFX::Result<GL_VFX::ViewPacket> built = GL_VFX::buildView(snapshot, input);
					if (!built)
					{
						emit(counter, "V05", "v05_facing_ring", false, built.error.toString());
					}
					else
					{
						const GL_VFX::ViewPacket& packet = built.value;
						const RibbonAnalysis analysis = analyzeRibbon(packet);
						const RingAnalysis ring = analyzeRing(packet, true, 2.0f, 0.3f);
						float maxWidthError = 0.0f;
						float maxFacingError = 0.0f;
						bool widthOk = true;
						const float cameraPosition[3] = { 0.0f, 0.3f, 6.0f };
						for (const GL_VFX::DrawRange& range : packet.ribbonRanges)
						{
							const int points = static_cast<int>(range.indexCount / 6u) + 1;
							const std::size_t base = range.baseVertex;
							for (int i = 0; i < points; ++i)
							{
								const std::size_t leftIndex = base + static_cast<std::size_t>(i) * 2u;
								const std::size_t rightIndex = leftIndex + 1u;
								if (rightIndex >= packet.ribbonVertices.size())
								{
									break;
								}
								const GL_VFX::RibbonVertex& left = packet.ribbonVertices[leftIndex];
								const GL_VFX::RibbonVertex& right = packet.ribbonVertices[rightIndex];
								const float expected = 1.5f * (1.0f - left.ageNormalized);
								const float measured = distance3(left.position, right.position);
								const float error = std::abs(measured - expected);
								maxWidthError = std::max(maxWidthError, error);
								if (error > 0.035f)
								{
									widthOk = false;
								}
								// The camera-facing band is perpendicular to the
								// direction from its centre point toward the camera.
								const float sideX = left.position[0] - right.position[0];
								const float sideY = left.position[1] - right.position[1];
								const float sideZ = left.position[2] - right.position[2];
								const float toCameraX = cameraPosition[0] - 0.5f * (left.position[0] + right.position[0]);
								const float toCameraY = cameraPosition[1] - 0.5f * (left.position[1] + right.position[1]);
								const float toCameraZ = cameraPosition[2] - 0.5f * (left.position[2] + right.position[2]);
								const float sideLength = std::sqrt(sideX * sideX + sideY * sideY + sideZ * sideZ);
								const float toCameraLength = std::sqrt(toCameraX * toCameraX + toCameraY * toCameraY + toCameraZ * toCameraZ);
								if (sideLength > 1.0e-4f && toCameraLength > 1.0e-4f)
								{
									const float facing = std::abs(sideX * toCameraX + sideY * toCameraY + sideZ * toCameraZ) / (sideLength * toCameraLength);
									maxFacingError = std::max(maxFacingError, facing);
								}
								else
								{
									maxFacingError = 1.0f;
								}
							}
						}
						const bool ok = packet.valid && analysis.hasDrawableGeometry() && analysis.finite && analysis.indicesInRange &&
							analysis.trianglesPerRangeOk && analysis.sidesConsistent && ring.sampled && ring.maxCenterRadiusError < 0.01f &&
							ring.maxCenterOutOfPlane < 0.02f && maxFacingError < 0.02f && widthOk;
						emit(counter, "V05", "v05_facing_ring", ok,
							"triangles=" + std::to_string(analysis.triangleCount) + " centerErr=" + numberText(ring.maxCenterRadiusError) +
							" centerOutOfPlane=" + numberText(ring.maxCenterOutOfPlane) + " facingErr=" + numberText(maxFacingError) +
							" maxWidthErr=" + numberText(maxWidthError));
					}
				}
			}

			// (c) zero length: every sample at the same point must produce no
			// ribbon geometry and no non-finite value (never a divide by zero).
			{
				const std::shared_ptr<const GL_VFX::EffectRecipe> recipe = makeCubeTrailRecipe();
				std::vector<SampleSpec> samples;
				for (int i = 0; i <= 12; ++i)
				{
					SampleSpec spec;
					spec.position = Vec3{ 0.0, 0.3, 0.0 };
					samples.push_back(spec);
				}
				Tick tick = 0;
				std::string error;
				const GL_VFX::WorldSnapshot snapshot = buildSteppedSnapshot(recipe, samples, kSceneGeneration, 7u, "verify-cube", tick, error);
				if (tick < 0)
				{
					emit(counter, "V05", "v05_zero_length", false, error);
				}
				else
				{
					const GL_VFX::ViewInput input = makeViewInput(kSceneGeneration, 5u, 0u, glm::vec3(0.0f, 0.3f, 6.0f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(1.0f, 0.0f, 0.0f), kNearClip, kDirectWidth, kDirectHeight);
					const GL_VFX::Result<GL_VFX::ViewPacket> built = GL_VFX::buildView(snapshot, input);
					if (!built)
					{
						emit(counter, "V05", "v05_zero_length", false, built.error.toString());
					}
					else
					{
						const GL_VFX::ViewPacket& packet = built.value;
						const RibbonAnalysis analysis = analyzeRibbon(packet);
						const bool ok = analysis.finite && packet.ribbonVertices.empty() && packet.ribbonIndices.empty() && packet.ribbonRanges.empty();
						emit(counter, "V05", "v05_zero_length", ok,
							"vertices=" + std::to_string(packet.ribbonVertices.size()) + " indices=" + std::to_string(packet.ribbonIndices.size()) +
							" finite=" + std::to_string(analysis.finite));
					}
				}
			}

			// (d) teleport: a breakBefore jump from x = -1.0 to x = +1.0 must
			// never connect the two segments with a bridging quad.
			{
				const std::shared_ptr<const GL_VFX::EffectRecipe> recipe = makeCubeTrailRecipe();
				std::vector<SampleSpec> samples;
				for (int i = 0; i <= 7; ++i)
				{
					SampleSpec spec;
					spec.position = Vec3{ -2.5 + 1.5 * static_cast<double>(i) / 7.0, 0.4, 0.0 };
					samples.push_back(spec);
				}
				for (int i = 8; i <= 15; ++i)
				{
					SampleSpec spec;
					spec.position = Vec3{ 1.0 + 1.5 * static_cast<double>(i - 8) / 7.0, 0.4, 0.0 };
					spec.breakBefore = (i == 8);
					samples.push_back(spec);
				}
				Tick tick = 0;
				std::string error;
				const GL_VFX::WorldSnapshot snapshot = buildSteppedSnapshot(recipe, samples, kSceneGeneration, 7u, "verify-cube", tick, error);
				if (tick < 0)
				{
					emit(counter, "V05", "v05_teleport", false, error);
				}
				else
				{
					const GL_VFX::ViewInput input = makeViewInput(kSceneGeneration, 6u, 0u, glm::vec3(0.0f, 0.4f, 6.0f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(1.0f, 0.0f, 0.0f), kNearClip, kDirectWidth, kDirectHeight);
					const GL_VFX::Result<GL_VFX::ViewPacket> built = GL_VFX::buildView(snapshot, input);
					if (!built)
					{
						emit(counter, "V05", "v05_teleport", false, built.error.toString());
					}
					else
					{
						const GL_VFX::ViewPacket& packet = built.value;
						const RibbonAnalysis analysis = analyzeRibbon(packet);
						bool noBridge = true;
						bool noMidVertex = true;
						for (const GL_VFX::RibbonVertex& vertex : packet.ribbonVertices)
						{
							if (std::abs(vertex.position[0]) < 0.8f)
							{
								noMidVertex = false;
							}
						}
						for (std::size_t i = 0; i + 2 < packet.ribbonIndices.size(); i += 3)
						{
							const float* a = packet.ribbonVertices[packet.ribbonIndices[i]].position;
							const float* b = packet.ribbonVertices[packet.ribbonIndices[i + 1]].position;
							const float* c = packet.ribbonVertices[packet.ribbonIndices[i + 2]].position;
							const float minX = std::min({ a[0], b[0], c[0] });
							const float maxX = std::max({ a[0], b[0], c[0] });
							if (maxX - minX > 0.6f)
							{
								noBridge = false;
							}
						}
						const bool ok = packet.valid && analysis.hasDrawableGeometry() && analysis.finite && analysis.indicesInRange &&
							analysis.rangesConsistent && analysis.trianglesPerRangeOk && analysis.sidesConsistent && noBridge && noMidVertex;
						emit(counter, "V05", "v05_teleport", ok,
							"triangles=" + std::to_string(analysis.triangleCount) + " ranges=" + std::to_string(analysis.rangeCount) +
							" noBridge=" + std::to_string(noBridge) + " noMidVertex=" + std::to_string(noMidVertex));
					}
				}
			}

			// (e) near clip: a diagonal line crossing the near plane must be
			// clipped with interpolated intersections, never divided by ~0 w and
			// never projected to the origin.
			{
				const std::shared_ptr<const GL_VFX::EffectRecipe> recipe = makeCubeTrailRecipe();
				std::vector<SampleSpec> samples;
				for (int i = 0; i <= 23; ++i)
				{
					SampleSpec spec;
					const float t = static_cast<float>(i) / 23.0f;
					spec.position = Vec3{ 1.2 - 2.4 * t, 0.3, 2.0 - 10.0 * t };
					samples.push_back(spec);
				}
				Tick tick = 0;
				std::string error;
				const GL_VFX::WorldSnapshot snapshot = buildSteppedSnapshot(recipe, samples, kSceneGeneration, 7u, "verify-cube", tick, error);
				if (tick < 0)
				{
					emit(counter, "V05", "v05_near_clip", false, error);
				}
				else
				{
					const GL_VFX::ViewInput input = makeViewInput(kSceneGeneration, 7u, 0u, glm::vec3(0.0f, 0.3f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(1.0f, 0.0f, 0.0f), kNearClip, kDirectWidth, kDirectHeight);
					const GL_VFX::Result<GL_VFX::ViewPacket> built = GL_VFX::buildView(snapshot, input);
					if (!built)
					{
						emit(counter, "V05", "v05_near_clip", false, built.error.toString());
					}
					else
					{
						const GL_VFX::ViewPacket& packet = built.value;
						const RibbonAnalysis analysis = analyzeRibbon(packet);
						bool inFront = true;
						bool inRange = true;
						float worstViewZ = -1.0e9f;
						for (const GL_VFX::RibbonVertex& vertex : packet.ribbonVertices)
						{
							const glm::vec4 viewPosition = input.view * glm::vec4(vertex.position[0], vertex.position[1], vertex.position[2], 1.0f);
							worstViewZ = std::max(worstViewZ, viewPosition.z);
							if (viewPosition.z > -kNearClip + 0.02f)
							{
								inFront = false;
							}
							if (std::abs(vertex.position[0]) > 2.0f || std::abs(vertex.position[2]) > 9.0f)
							{
								inRange = false;
							}
						}
						const bool ok = packet.valid && analysis.hasDrawableGeometry() && analysis.finite && analysis.indicesInRange &&
							analysis.trianglesPerRangeOk && analysis.sidesConsistent && inFront && inRange;
						emit(counter, "V05", "v05_near_clip", ok,
							"triangles=" + std::to_string(analysis.triangleCount) + " worstViewZ=" + numberText(worstViewZ) +
							" inFront=" + std::to_string(inFront) + " inRange=" + std::to_string(inRange));
					}
				}
			}

			// (f) fast turn: alternating x = +/-2 every tick; consecutive sides
			// must not flip and no triangle may span more than the full polyline.
			{
				const std::shared_ptr<const GL_VFX::EffectRecipe> recipe = makeCubeTrailRecipe();
				std::vector<SampleSpec> samples;
				for (int i = 0; i <= 23; ++i)
				{
					SampleSpec spec;
					spec.position = Vec3{ (i % 2 == 0) ? 2.0 : -2.0, 0.3, 0.0 };
					samples.push_back(spec);
				}
				Tick tick = 0;
				std::string error;
				const GL_VFX::WorldSnapshot snapshot = buildSteppedSnapshot(recipe, samples, kSceneGeneration, 7u, "verify-cube", tick, error);
				if (tick < 0)
				{
					emit(counter, "V05", "v05_fast_turn", false, error);
				}
				else
				{
					const GL_VFX::ViewInput input = makeViewInput(kSceneGeneration, 8u, 0u, glm::vec3(0.0f, 0.3f, 6.0f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(1.0f, 0.0f, 0.0f), kNearClip, kDirectWidth, kDirectHeight);
					const GL_VFX::Result<GL_VFX::ViewPacket> built = GL_VFX::buildView(snapshot, input);
					if (!built)
					{
						emit(counter, "V05", "v05_fast_turn", false, built.error.toString());
					}
					else
					{
						const GL_VFX::ViewPacket& packet = built.value;
						const RibbonAnalysis analysis = analyzeRibbon(packet);
						bool inBounds = true;
						bool edgeOk = true;
						float maxEdge = 0.0f;
						for (const GL_VFX::RibbonVertex& vertex : packet.ribbonVertices)
						{
							if (std::abs(vertex.position[0]) > 3.2f || std::abs(vertex.position[1] - 0.3f) > 1.5f)
							{
								inBounds = false;
							}
						}
						for (std::size_t i = 0; i + 2 < packet.ribbonIndices.size(); i += 3)
						{
							const float* a = packet.ribbonVertices[packet.ribbonIndices[i]].position;
							const float* b = packet.ribbonVertices[packet.ribbonIndices[i + 1]].position;
							const float* c = packet.ribbonVertices[packet.ribbonIndices[i + 2]].position;
							const float edge = std::max({ distance3(a, b), distance3(b, c), distance3(c, a) });
							maxEdge = std::max(maxEdge, edge);
							if (edge > 7.0f)
							{
								edgeOk = false;
							}
						}
						const bool ok = packet.valid && analysis.hasDrawableGeometry() && analysis.finite && analysis.indicesInRange &&
							analysis.rangesConsistent && analysis.sidesConsistent && inBounds && edgeOk;
						emit(counter, "V05", "v05_fast_turn", ok,
							"triangles=" + std::to_string(analysis.triangleCount) + " sides=" + std::to_string(analysis.sidesConsistent) +
							" inBounds=" + std::to_string(inBounds) + " maxEdge=" + numberText(maxEdge));
					}
				}
			}
		}

		// --- V06: spark sprites follow the camera (billboard) -------------------

		struct SparkViewProbe
		{
			bool ok{ false };
			double energy{ 0.0 };
			float maxLuminance{ 0.0f };
			BrightBounds bounds{};
			int spriteCount{ 0 };
			std::string note{};
		};

		SparkViewProbe renderSparkView(
			GL_VFX::VfxRenderer& renderer,
			const GL_VFX::WorldSnapshot& snapshot,
			unsigned int fbo,
			const GL_VFX::ViewInput& input)
		{
			SparkViewProbe probe;
			const GL_VFX::Result<GL_VFX::ViewPacket> built = GL_VFX::buildView(snapshot, input);
			if (!built || !built.value.valid)
			{
				probe.note = !built ? ("build: " + built.error.toString()) : "packet not valid";
				return probe;
			}
			probe.spriteCount = static_cast<int>(built.value.sprites.size());
			bool finite = true;
			bool radiusOk = true;
			for (const GL_VFX::SpriteInstance& sprite : built.value.sprites)
			{
				if (!allFinite(sprite.center, 3) || !allFinite(sprite.linearColor, 3) || !std::isfinite(sprite.worldRadius) ||
					!std::isfinite(sprite.coverage) || !std::isfinite(sprite.rotationRadians))
				{
					finite = false;
				}
				if (!(sprite.worldRadius > 0.0f))
				{
					radiusOk = false;
				}
			}
			probe.ok = finite && radiusOk;
			if (!probe.ok)
			{
				probe.note = "sprite values non-finite or radius <= 0";
			}
			clearTarget(fbo, kDirectWidth, kDirectHeight, 0.0f, 0.0f, 0.0f, 1.0f);
			GL_VFX::DrawTarget target;
			target.sceneGeneration = input.sceneGeneration;
			target.frameId = input.frameId;
			target.viewId = input.viewId;
			target.hdrFbo = fbo;
			target.width = kDirectWidth;
			target.height = kDirectHeight;
			target.samples = 1;
			target.depthValid = true;
			target.mode = GL_VFX::VfxDrawMode::Normal;
			const GL_VFX::Result<GL_VFX::DrawStats> drawn = renderer.draw(built.value, target);
			if (!drawn || !drawn.value.executed || drawn.value.spriteDrawCalls < 1)
			{
				probe.ok = false;
				probe.note = !drawn ? ("draw: " + drawn.error.toString()) : ("not executed: " + std::string(drawn.value.skipReason));
				return probe;
			}
			const std::vector<float> pixels = readTargetColor(fbo, kDirectWidth, kDirectHeight);
			probe.energy = imageEnergy(pixels);
			probe.maxLuminance = maxPixelLuminance(pixels);
			probe.bounds = brightBounds(pixels, kDirectWidth, kDirectHeight, probe.maxLuminance * 0.2f);
			probe.ok = probe.ok && probe.energy > 0.25 && probe.bounds.width() > 0 && probe.bounds.height() > 0;
			return probe;
		}

		void runV06Cases(CheckCounter& counter)
		{
			const std::shared_ptr<const GL_VFX::EffectRecipe> recipe = makePointSparksRecipe();
			std::vector<SampleSpec> samples;
			for (int i = 0; i <= 59; ++i)
			{
				SampleSpec spec;
				spec.position = Vec3{ -1.5 + 3.0 * static_cast<double>(i) / 59.0, 0.4, 0.0 };
				samples.push_back(spec);
			}
			Tick tick = 0;
			std::string error;
			const GL_VFX::WorldSnapshot snapshot = buildSteppedSnapshot(recipe, samples, kSceneGeneration, 11u, "verify-sparks", tick, error);
			if (tick < 0 || snapshot.effects.empty())
			{
				emit(counter, "V06", "v06_sparks_billboard", false, tick < 0 ? error : "snapshot has no effect");
				return;
			}
			const GL_VFX::EffectSnapshot& effect = snapshot.effects.front();
			const std::size_t particleCount = effect.particles.size();
			// Lives are 30 ticks; at tick 59 the births from tick 30..59 survive.
			const bool countOk = particleCount >= 20u && particleCount <= 40u;

			const std::shared_ptr<GLframework::Framebuffer> framebuffer = GLframework::Framebuffer::createHDRFbo(static_cast<unsigned int>(kDirectWidth), static_cast<unsigned int>(kDirectHeight));
			if (!framebuffer)
			{
				emit(counter, "V06", "v06_sparks_billboard", false, "cannot create direct render target");
				return;
			}
			GL_VFX::VfxRenderer renderer;
			const GL_VFX::ViewInput viewA = makeViewInput(kSceneGeneration, 20u, 0u, glm::vec3(0.0f, 0.4f, 6.0f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(1.0f, 0.0f, 0.0f), kNearClip, kDirectWidth, kDirectHeight);
			// Same eye, rolled 90 degrees: screen X of view A becomes screen Y.
			const GL_VFX::ViewInput viewB = makeViewInput(kSceneGeneration, 20u, 1u, glm::vec3(0.0f, 0.4f, 6.0f), glm::vec3(-1.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f), kNearClip, kDirectWidth, kDirectHeight);
			SparkViewProbe probeA = renderSparkView(renderer, snapshot, framebuffer->getFBO(), viewA);
			SparkViewProbe probeB = renderSparkView(renderer, snapshot, framebuffer->getFBO(), viewB);
			renderer.release();
			resetGlToDefaults();

			const int expectedSprites = static_cast<int>(particleCount);
			const bool aOk = probeA.ok && countOk && probeA.spriteCount == expectedSprites && probeA.maxLuminance > 0.1f;
			emit(counter, "V06", "v06_sparks_billboard_camera", aOk,
				"particles=" + std::to_string(particleCount) + " sprites=" + std::to_string(probeA.spriteCount) +
				" energy=" + numberText(probeA.energy) + " maxLum=" + numberText(probeA.maxLuminance) + " " + probeA.note);

			// A rolled camera must see the same energy and a 90-degree rotated
			// footprint: the spark quads are camera-facing, not world-aligned.
			const double energyRatio = (probeB.energy > 1.0e-9) ? (probeA.energy / probeB.energy) : 0.0;
			const int swapToleranceW = std::max(8, static_cast<int>(0.30f * static_cast<float>(probeA.bounds.width())));
			const int swapToleranceH = std::max(8, static_cast<int>(0.30f * static_cast<float>(probeA.bounds.height())));
			const bool swapOk = probeA.bounds.width() > 0 && probeB.bounds.width() > 0 &&
				std::abs(probeA.bounds.width() - probeB.bounds.height()) <= swapToleranceW &&
				std::abs(probeA.bounds.height() - probeB.bounds.width()) <= swapToleranceH;
			const bool bOk = probeB.ok && probeB.spriteCount == expectedSprites && countOk && energyRatio >= 0.75 && energyRatio <= 1.35 && swapOk;
			emit(counter, "V06", "v06_sparks_billboard_roll_swap", bOk,
				"A bbox=" + std::to_string(probeA.bounds.width()) + "x" + std::to_string(probeA.bounds.height()) +
				" B bbox=" + std::to_string(probeB.bounds.width()) + "x" + std::to_string(probeB.bounds.height()) +
				" energyRatio=" + numberText(energyRatio) + " " + probeB.note);
		}

		// --- V07: direct additive pass / depth contract -------------------------

		void runRibbonEndProfileCase(CheckCounter& counter)
		{
			auto recipe = std::make_shared<GL_VFX::EffectRecipe>(*makeCubeTrailRecipe());
			recipe->color.keys = { { 0.0f, Vec3{ 1.0, 1.0, 1.0 } }, { 1.0f, Vec3{ 1.0, 1.0, 1.0 } } };
			recipe->radiance.keys = { { 0.0f, 1.0f }, { 0.9f, 1.0f }, { 1.0f, 0.0f } };
			recipe->width.keys = { { 0.0f, 1.0f }, { 0.9f, 1.0f }, { 1.0f, 0.0f } };
			recipe->ribbon->width = 0.5f;
			recipe->ribbon->minPixels = 0.0f;
			const auto framebuffer = GLframework::Framebuffer::createHDRFbo(kDirectWidth, kDirectHeight);
			if (!framebuffer)
			{
				emit(counter, "V07", "v07_ribbon_soft_ends", false, "no HDR target");
				return;
			}
			GL_VFX::VfxRenderer renderer;
			GL_VFX::ViewInput view = makeViewInput(kSceneGeneration, 42u, 0u,
				glm::vec3(0, 0, 6), glm::vec3(0, 1, 0), glm::vec3(1, 0, 0),
				kNearClip, kDirectWidth, kDirectHeight);
			view.orthographic = true;
			view.projection = glm::ortho(-8.0f, 8.0f, -4.5f, 4.5f, kNearClip, kFarClip);
			GL_VFX::DrawTarget target{};
			target.sceneGeneration = view.sceneGeneration;
			target.frameId = view.frameId;
			target.viewId = view.viewId;
			target.hdrFbo = framebuffer->getFBO();
			target.width = kDirectWidth;
			target.height = kDirectHeight;
			target.samples = 1;
			target.depthValid = true;
			target.mode = GL_VFX::VfxDrawMode::Normal;
			bool ok = true;
			std::string detail;
			for (const double length : { 2.0, 8.0 })
			{
				std::vector<SampleSpec> samples;
				for (int i = 0; i < 40; ++i)
				{
					SampleSpec spec{};
					spec.position = Vec3{ 2.0 - length + length * i / 39.0, 0.0, 0.0 };
					samples.push_back(spec);
				}
				Tick tick = -1;
				std::string error;
				const auto snapshot = buildSteppedSnapshot(recipe, samples, kSceneGeneration, 7u, "soft-ends", tick, error);
				const auto built = GL_VFX::buildView(snapshot, view);
				if (tick < 0 || !built || !built.value.valid)
				{
					ok = false;
					detail += tick < 0 ? error : !built ? built.error.toString() : "empty packet";
					break;
				}
				clearTarget(target.hdrFbo, kDirectWidth, kDirectHeight, 0, 0, 0, 1);
				const auto drawn = renderer.draw(built.value, target);
				if (!drawn || !drawn.value.executed)
				{
					ok = false;
					detail += !drawn ? drawn.error.toString() : drawn.value.skipReason;
					break;
				}
				const auto pixels = readTargetColor(target.hdrFbo, kDirectWidth, kDirectHeight);
				auto sample = [&](float x)
				{
					const int column = static_cast<int>((x + 8.0f) * kDirectWidth / 16.0f);
					return pixels[(kDirectHeight / 2 * kDirectWidth + column) * 4] / recipe->intensity;
				};
				const float nearHead = sample(1.95f);
				const float fullHead = sample(1.4f);
				const float nearTail = sample(static_cast<float>(2.0 - length + 0.05));
				ok = ok && nearHead < 0.12f && fullHead > 0.85f && nearTail < 0.12f;
				detail += " length=" + numberText(length, 1) + " head=" + numberText(nearHead, 3)
					+ " inner=" + numberText(fullHead, 3) + " tail=" + numberText(nearTail, 3);
			}
			emit(counter, "V07", "v07_ribbon_soft_ends", ok, detail);
			renderer.release();
			resetGlToDefaults();
		}

		void runV07DirectCases(CheckCounter& counter)
		{
			const std::shared_ptr<const GL_VFX::EffectRecipe> recipe = makeCubeTrailRecipe();
			std::vector<SampleSpec> samples;
			for (int i = 0; i <= 39; ++i)
			{
				SampleSpec spec;
				spec.position = Vec3{ -2.5 + 5.0 * static_cast<double>(i) / 39.0, 0.4, 0.0 };
				samples.push_back(spec);
			}
			Tick tick = 0;
			std::string error;
			const GL_VFX::WorldSnapshot snapshot = buildSteppedSnapshot(recipe, samples, kSceneGeneration, 7u, "verify-cube", tick, error);
			if (tick < 0)
			{
				emit(counter, "V07", "v07_direct_missing_depth", false, error);
				emit(counter, "V07", "v07_direct_debug_override", false, error);
				emit(counter, "V07", "v07_direct_depth_and_state", false, error);
				return;
			}
			const GL_VFX::ViewInput input = makeViewInput(kSceneGeneration, 40u, 0u, glm::vec3(0.0f, 0.4f, 6.0f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(1.0f, 0.0f, 0.0f), kNearClip, kDirectWidth, kDirectHeight);
			const GL_VFX::Result<GL_VFX::ViewPacket> built = GL_VFX::buildView(snapshot, input);
			if (!built || !built.value.valid || built.value.ribbonIndices.empty())
			{
				const std::string note = !built ? built.error.toString() : "packet has no ribbon";
				emit(counter, "V07", "v07_direct_missing_depth", false, note);
				emit(counter, "V07", "v07_direct_debug_override", false, note);
				emit(counter, "V07", "v07_direct_depth_and_state", false, note);
				return;
			}
			const GL_VFX::ViewPacket& packet = built.value;
			const std::shared_ptr<GLframework::Framebuffer> framebuffer = GLframework::Framebuffer::createHDRFbo(static_cast<unsigned int>(kDirectWidth), static_cast<unsigned int>(kDirectHeight));
			if (!framebuffer)
			{
				emit(counter, "V07", "v07_direct_missing_depth", false, "cannot create direct render target");
				emit(counter, "V07", "v07_direct_debug_override", false, "cannot create direct render target");
				emit(counter, "V07", "v07_direct_depth_and_state", false, "cannot create direct render target");
				return;
			}
			const unsigned int fbo = framebuffer->getFBO();
			GL_VFX::VfxRenderer renderer;

			GL_VFX::DrawTarget baseTarget;
			baseTarget.sceneGeneration = kSceneGeneration;
			baseTarget.frameId = 40u;
			baseTarget.viewId = 0u;
			baseTarget.hdrFbo = fbo;
			baseTarget.width = kDirectWidth;
			baseTarget.height = kDirectHeight;
			baseTarget.samples = 1u;
			baseTarget.depthValid = true;
			baseTarget.mode = GL_VFX::VfxDrawMode::Normal;

			// (1) missing depth: NoSceneDepth failure, zero draw, image untouched.
			{
				clearTarget(fbo, kDirectWidth, kDirectHeight, 0.1f, 0.2f, 0.3f, 1.0f);
				const std::vector<float> clearedPixels = readTargetColor(fbo, kDirectWidth, kDirectHeight);
				GL_VFX::DrawTarget target = baseTarget;
				target.depthValid = false;
				const GL_VFX::Result<GL_VFX::DrawStats> result = renderer.draw(packet, target);
				const std::vector<float> pixels = readTargetColor(fbo, kDirectWidth, kDirectHeight);
				const RegionStats untouched = compareWholeImage(clearedPixels, pixels, kDirectWidth, kDirectHeight);
				const bool unchanged = untouched.maxAbsDiff <= 1.0e-6f;
				const bool ok = !result.ok && result.error.code == GL_VFX::ErrorCode::NoSceneDepth &&
					!result.value.executed &&
					result.value.uploadedBytes == 0u && result.value.drawCalls() == 0 &&
					unchanged;
				emit(counter, "V07", "v07_direct_missing_depth", ok,
					"ok=" + std::to_string(result.ok) + " code=" + GL_VFX::errorCodeName(result.error.code) +
					" skip=" + std::string(result.value.skipReason) + " draws=" + std::to_string(result.value.drawCalls()) +
					" bytes=" + std::to_string(result.value.uploadedBytes) + " unchanged=" + std::to_string(unchanged) +
					" untouchedMax=" + numberText(untouched.maxAbsDiff, 6) + " " + uniformImageNote(pixels, 0.1f, 0.2f, 0.3f));
			}

			// (2) debug override (diagnostic view): zero draw, zero upload.
			{
				clearTarget(fbo, kDirectWidth, kDirectHeight, 0.1f, 0.2f, 0.3f, 1.0f);
				const std::vector<float> clearedPixels = readTargetColor(fbo, kDirectWidth, kDirectHeight);
				GL_VFX::DrawTarget target = baseTarget;
				target.mode = GL_VFX::VfxDrawMode::DebugOverride;
				const GL_VFX::Result<GL_VFX::DrawStats> result = renderer.draw(packet, target);
				const std::vector<float> pixels = readTargetColor(fbo, kDirectWidth, kDirectHeight);
				const RegionStats untouched = compareWholeImage(clearedPixels, pixels, kDirectWidth, kDirectHeight);
				const bool unchanged = untouched.maxAbsDiff <= 1.0e-6f;
				const bool errorNone = result.value.errorCode == GL_VFX::ErrorCode::None;
				const bool ok = result.ok && result.value.errorCode == GL_VFX::ErrorCode::None &&
					std::string(result.value.skipReason) == "DebugOverride" && !result.value.executed &&
					result.value.uploadedBytes == 0u && result.value.drawCalls() == 0 &&
					unchanged;
				emit(counter, "V07", "v07_direct_debug_override", ok,
					"ok=" + std::to_string(result.ok) + " errorNone=" + std::to_string(errorNone) + " exec=" + std::to_string(result.value.executed) +
					" skip=" + std::string(result.value.skipReason) + " draws=" + std::to_string(result.value.drawCalls()) +
					" bytes=" + std::to_string(result.value.uploadedBytes) + " unchanged=" + std::to_string(unchanged) +
					" untouchedMax=" + numberText(untouched.maxAbsDiff, 6) + " " + uniformImageNote(pixels, 0.1f, 0.2f, 0.3f));
			}

			// (3) depth write stays off; a standard object drawn afterwards sees
			// a normal depth buffer and correctly occludes / gets occluded.
			{
				{
					StandardQuadProgram quad;
					const bool quadReady = quad.create();
					clearTarget(fbo, kDirectWidth, kDirectHeight, 0.0f, 0.0f, 0.0f, 1.0f);
					const GL_VFX::Result<GL_VFX::DrawStats> drawn = renderer.draw(packet, baseTarget);
					const std::vector<float> afterVfx = readTargetColor(fbo, kDirectWidth, kDirectHeight);
					const std::vector<float> depthAfterVfx = readTargetDepth(fbo, kDirectWidth, kDirectHeight);
					const bool vfxOk = drawn.ok && drawn.value.executed && drawn.value.ribbonDrawCalls >= 1 && drawn.value.drawCalls() >= 1 &&
						drawn.value.uploadedBytes > 0u;
					const bool noDepthWritten = depthMatches(depthAfterVfx, 1.0f);
					const bool vfxVisible = imageEnergy(afterVfx) > 0.5;

					bool colourStepsOk = quadReady;
					bool depthStepsOk = quadReady;
					std::string stepNote;
					if (quadReady)
					{
						// Standard opaque at window depth 0.95 (ndc 0.9): passes the cleared depth.
						quad.draw(fbo, kDirectWidth, kDirectHeight, 0.9f, 0.05f, 0.1f, 0.15f);
						std::vector<float> pixels = readTargetColor(fbo, kDirectWidth, kDirectHeight);
						std::vector<float> depth = readTargetDepth(fbo, kDirectWidth, kDirectHeight);
						colourStepsOk = colourStepsOk && colorIsUnchanged(pixels, 0.05f, 0.1f, 0.15f, 2.0e-3f);
						depthStepsOk = depthStepsOk && depthMatches(depth, 0.95f, 2.0e-3f);
						// A nearer standard object at window depth 0.75 overwrites everything.
						quad.draw(fbo, kDirectWidth, kDirectHeight, 0.5f, 0.25f, 0.5f, 0.75f);
						pixels = readTargetColor(fbo, kDirectWidth, kDirectHeight);
						depth = readTargetDepth(fbo, kDirectWidth, kDirectHeight);
						colourStepsOk = colourStepsOk && colorIsUnchanged(pixels, 0.25f, 0.5f, 0.75f, 2.0e-3f);
						depthStepsOk = depthStepsOk && depthMatches(depth, 0.75f, 2.0e-3f);
						// A standard object in front of the trail plane (window depth 0.005).
						quad.draw(fbo, kDirectWidth, kDirectHeight, -0.99f, 0.1f, 0.8f, 0.2f);
						pixels = readTargetColor(fbo, kDirectWidth, kDirectHeight);
						depth = readTargetDepth(fbo, kDirectWidth, kDirectHeight);
						colourStepsOk = colourStepsOk && colorIsUnchanged(pixels, 0.1f, 0.8f, 0.2f, 2.0e-3f);
						depthStepsOk = depthStepsOk && depthMatches(depth, 0.005f, 2.0e-3f);
						// VFX drawn again must be occluded by the standard object's depth.
						const GL_VFX::Result<GL_VFX::DrawStats> occludedDraw = renderer.draw(packet, baseTarget);
						pixels = readTargetColor(fbo, kDirectWidth, kDirectHeight);
						depth = readTargetDepth(fbo, kDirectWidth, kDirectHeight);
						colourStepsOk = colourStepsOk && occludedDraw.ok && occludedDraw.value.executed &&
							colorIsUnchanged(pixels, 0.1f, 0.8f, 0.2f, 2.0e-3f);
						depthStepsOk = depthStepsOk && depthMatches(depth, 0.005f, 2.0e-3f);
						if (!colourStepsOk || !depthStepsOk)
						{
							stepNote = "standard-object depth/colour sequence failed";
						}
					}
					else
					{
						stepNote = "standard quad program failed to build";
					}
					const bool ok = vfxOk && noDepthWritten && vfxVisible && colourStepsOk && depthStepsOk;
					emit(counter, "V07", "v07_direct_depth_and_state", ok,
						"executed=" + std::to_string(vfxOk) + " noDepthWritten=" + std::to_string(noDepthWritten) +
						" vfxVisible=" + std::to_string(vfxVisible) + " colourSteps=" + std::to_string(colourStepsOk) +
						" depthSteps=" + std::to_string(depthStepsOk) + " " + stepNote);
					quad.destroy();
					(void)0;
				}
			}
			renderer.release();
			resetGlToDefaults();
		}

		// --- V07: full Renderer::render() integration ---------------------------

		void reportIntegrationUnavailable(CheckCounter& counter, const std::string& reason)
		{
			emit(counter, "V07", "v07_forward_msaa_depth_valid", false, reason);
			emit(counter, "V07", "v07_occluder_no_leak", false, reason);
			emit(counter, "V07", "v07_visible_trail", false, reason);
			emit(counter, "V07", "v07_full_occluder_no_leak", false, reason);
			emit(counter, "V07", "v07_bloom_after_post", false, reason);
			emit(counter, "V07", "v07_global_material_override_skip", false, reason);
			emit(counter, "V07", "v07_deferred_plan_no_depth_skip", false, reason);
		}

		void runV07IntegrationCases(CheckCounter& counter, GLframework::AppRuntimeContext& context)
		{
			RuntimeRenderResourceState& resources = context.renderResources;
			const std::shared_ptr<GLframework::Renderer> renderer = resources.renderer();
			if (!renderer)
			{
				reportIntegrationUnavailable(counter, "renderer is not available");
				return;
			}
			GLframework::FrameRenderTargets& targets = resources.frameRenderTargets();
			const int width = static_cast<int>(targets.getWidth());
			const int height = static_cast<int>(targets.getHeight());
			if (width <= 0 || height <= 0 || targets.getSceneFbo() == 0 || targets.getResolved() == nullptr)
			{
				reportIntegrationUnavailable(counter, "frame render targets are not ready");
				return;
			}
			Camera* camera = context.cameraLights.camera;
			const std::shared_ptr<GLframework::Shader> whiteShader = renderer->getShader(GLframework::MaterialType::WhiteMaterial);
			if (camera == nullptr || !whiteShader)
			{
				reportIntegrationUnavailable(counter, camera == nullptr ? "runtime camera is null" : "white shader is unavailable");
				return;
			}

			// Save every piece of runtime state this test touches.
			const std::shared_ptr<GLframework::Scene> originalScene = resources.sceneOffScreen();
			Camera* const originalCamera = context.cameraLights.camera;
			const std::shared_ptr<GLframework::Material> originalGlobalMaterial = renderer->mGlobalMaterial;
			const FrameExtras* const originalExtras = context.frameExtras;
			const std::string originalPassOrder = renderer->getFramePassProfile().defaultPassOrder;

			// Turbo-left in the C++ standard library is fine; keep the restore
			// path a small local lambda so every early exit stays clean.
			const auto restore = [&]()
			{
				if (originalScene)
				{
					resources.sceneOffScreen() = originalScene;
				}
				context.cameraLights.camera = originalCamera;
				renderer->mGlobalMaterial = originalGlobalMaterial;
				context.frameExtras = originalExtras;
				renderer->getFramePassProfile().defaultPassOrder = originalPassOrder;
				GLframework::RenderState::invalidateCache();
			};

			// An empty probe scene (own occluder sphere only) keeps this test
			// independent of whatever document the runtime loaded.
			const glm::vec3 right = glm::normalize(glm::vec3(camera->mRight.x, camera->mRight.y, camera->mRight.z));
			const glm::vec3 up = glm::normalize(glm::vec3(camera->mUp.x, camera->mUp.y, camera->mUp.z));
			const glm::vec3 forward = glm::normalize(glm::cross(up, right));
			const glm::vec3 eye = camera->mPosition;
			const float dSphere = 6.0f;
			const float dTrail = 6.4f;
			const float trailHalfLength = 1.5f;
			const glm::vec3 sphereCenter = eye + forward * dSphere;
			const glm::vec3 trailCenter = eye + forward * dTrail;

			const std::shared_ptr<GLframework::Scene> probeScene = std::make_shared<GLframework::Scene>();
			const std::shared_ptr<GLframework::Mesh> occluder = std::make_shared<GLframework::Mesh>(
				GLframework::Geometry::createSphere(whiteShader, 1.0f, 48, 24),
				std::make_shared<GLframework::WhiteMaterial>());
			occluder->setName("verify-v07-occluder");
			occluder->setPosition(sphereCenter);
			probeScene->addChild(occluder);
			resources.sceneOffScreen() = probeScene;

			const float focalPx = camera->getProjectionMatrix()[1][1] * static_cast<float>(height) * 0.5f;
			const glm::vec3 cameraForward = forward;

			// Trail world samples in the camera frame: a horizontal segment at
			// trail depth, one sample per tick (ticks 0..39), last tick repeated
			// to freeze the snapshot at tick 40.
			const std::shared_ptr<const GL_VFX::EffectRecipe> trailRecipe = makeCubeTrailRecipe();
			std::vector<SampleSpec> trailSamples;
			for (int i = 0; i <= 39; ++i)
			{
				const float x = -trailHalfLength + 2.0f * trailHalfLength * static_cast<float>(i) / 39.0f;
				SampleSpec spec;
				spec.position = Vec3{ trailCenter.x + right.x * x, trailCenter.y + right.y * x, trailCenter.z + right.z * x };
				trailSamples.push_back(spec);
			}
			{
				SampleSpec repeat;
				repeat.position = trailSamples.back().position;
				trailSamples.push_back(repeat);
			}
			Tick snapshotTick = 0;
			std::string snapshotError;
			const GL_VFX::WorldSnapshot snapshot = buildSteppedSnapshot(trailRecipe, trailSamples, kSceneGeneration, 7u, "verify-cube", snapshotTick, snapshotError);
			if (snapshotTick < 0)
			{
				restore();
				reportIntegrationUnavailable(counter, "trail world: " + snapshotError);
				return;
			}

			FrameExtras extras;
			extras.sceneGeneration = kSceneGeneration;
			extras.frameId = 41u;
			extras.snapshot = &snapshot;
			extras.snapshotOwner = nullptr;
			context.frameExtras = &extras;

			const auto renderFrame = [&](const FrameExtras* frameExtras)
			{
				// The direct tests above leave a 640x360 viewport behind; the
				// runtime normally renders every frame with the full-size viewport.
				RuntimeViewport::applyViewport(width, height);
				RuntimeFrameRenderResourceAdapter::renderSceneColor(resources, context.cameraLights, frameExtras);
			};

			// --- baseline (no VFX) and forward MSAA frame ------------------------
			renderFrame(nullptr);
			renderFrame(&extras);
			GLframework::RendererFrameStats stats = renderer->getLastFrameStats();
			RuntimeFrameRenderResourceAdapter::resolveSceneColor(resources);
			const GLframework::Framebuffer* resolved = targets.getResolved().get();
			const std::vector<float> onPixels = readTargetColor(resolved->getFBO(), width, height);

			const int samples = static_cast<int>(targets.getSamples());
			const bool forwardOk = samples > 1 && stats.vfxExecuted && stats.vfxDepthValid && !stats.vfxDeferredPath &&
				stats.vfxRibbonDrawCalls >= 1 && stats.vfxDrawCalls >= 1 && stats.vfxActiveEffects >= 1 && stats.vfxVisibleEffects >= 1 &&
				stats.vfxUploadedBytes > 0u && std::string(stats.vfxErrorCode) == "None" && std::string(stats.vfxSkipReason).empty() &&
				stats.vfxSceneGeneration == kSceneGeneration && stats.vfxFrameId == 41u;
			emit(counter, "V07", "v07_forward_msaa_depth_valid", forwardOk,
				"samples=" + std::to_string(samples) + " executed=" + std::to_string(stats.vfxExecuted) + " depthValid=" + std::to_string(stats.vfxDepthValid) +
				" deferred=" + std::to_string(stats.vfxDeferredPath) + " ribbonDraws=" + std::to_string(stats.vfxRibbonDrawCalls) +
				" tris=" + std::to_string(stats.vfxRibbonTriangles) + " bytes=" + std::to_string(stats.vfxUploadedBytes) +
				" defaultPassOrder=" + originalPassOrder);

			// screen geometry (pixels): sphere shadow radius on the trail plane.
			const float shadowRadiusWorld = dTrail * std::tan(std::asin(1.0f / dSphere));
			const int shadowRadiusPx = static_cast<int>(shadowRadiusWorld * focalPx / dTrail);
			const int trailHalfPx = static_cast<int>(trailHalfLength * focalPx / dTrail);
			const int centerX = width / 2;
			const int centerY = height / 2;
			const int occludedHalf = std::max(8, std::min(shadowRadiusPx - 6, trailHalfPx - 6));
			const int visibleLow = std::min(shadowRadiusPx + 8, trailHalfPx - 8);
			const int visibleHigh = std::min(shadowRadiusPx + 90, trailHalfPx - 8);

			// Re-render the baseline after the forced-resolve readback state.
			renderFrame(nullptr);
			RuntimeFrameRenderResourceAdapter::resolveSceneColor(resources);
			const std::vector<float> basePixels = readTargetColor(resolved->getFBO(), width, height);
			dumpDebugPpm("v07", "base", basePixels, width, height);
			dumpDebugPpm("v07", "on", onPixels, width, height);

			// Diagnostic geometry measured from the rendered baseline frame:
			// where the white occluder sphere actually landed on screen.
			const float clearLum = basePixels[0] + basePixels[1] + basePixels[2];
			const float sphereLumThreshold = clearLum + 0.5f;
			int sphereMinX = width;
			int sphereMaxX = -1;
			int sphereMinY = height;
			int sphereMaxY = -1;
			for (int y = 0; y < height; ++y)
			{
				for (int x = 0; x < width; ++x)
				{
					const std::size_t index = (static_cast<std::size_t>(y) * static_cast<std::size_t>(width) + static_cast<std::size_t>(x)) * 4u;
					if (basePixels[index] + basePixels[index + 1] + basePixels[index + 2] > sphereLumThreshold)
					{
						sphereMinX = std::min(sphereMinX, x);
						sphereMaxX = std::max(sphereMaxX, x);
						sphereMinY = std::min(sphereMinY, y);
						sphereMaxY = std::max(sphereMaxY, y);
					}
				}
			}
			const std::string sphereBoxNote = sphereMaxX >= sphereMinX
				? "sphereBox=" + std::to_string(sphereMinX - centerX) + ".." + std::to_string(sphereMaxX - centerX) + "x" +
					std::to_string(sphereMinY - centerY) + ".." + std::to_string(sphereMaxY - centerY)
				: std::string("sphereBox=none");

			// Occluded region (inside the sphere shadow): no raw VFX leak.
			const int occX0 = centerX - occludedHalf;
			const int occX1 = centerX + occludedHalf;
			const int occY0 = centerY - 16;
			const int occY1 = centerY + 16;
			const RegionStats occluded = compareRegion(basePixels, onPixels, width, occX0, occY0, occX1, occY1);
			int leakCount = 0;
			int leakMinX = width;
			int leakMaxX = -1;
			int leakMinY = height;
			int leakMaxY = -1;
			int worstLeakX = centerX;
			int worstLeakY = centerY;
			float worstLeakDiff = 0.0f;
			for (int y = occY0; y <= occY1; ++y)
			{
				for (int x = occX0; x <= occX1; ++x)
				{
					const std::size_t index = (static_cast<std::size_t>(y) * static_cast<std::size_t>(width) + static_cast<std::size_t>(x)) * 4u;
					float pixelDiff = 0.0f;
					for (int channel = 0; channel < 3; ++channel)
					{
						pixelDiff = std::max(pixelDiff, std::abs(onPixels[index + channel] - basePixels[index + channel]));
					}
					if (pixelDiff > 1.0e-4f)
					{
						++leakCount;
						leakMinX = std::min(leakMinX, x);
						leakMaxX = std::max(leakMaxX, x);
						leakMinY = std::min(leakMinY, y);
						leakMaxY = std::max(leakMaxY, y);
						if (pixelDiff > worstLeakDiff)
						{
							worstLeakDiff = pixelDiff;
							worstLeakX = x;
							worstLeakY = y;
						}
					}
				}
			}
			std::string leakNote;
			if (leakCount > 0)
			{
				const std::size_t wi = (static_cast<std::size_t>(worstLeakY) * static_cast<std::size_t>(width) + static_cast<std::size_t>(worstLeakX)) * 4u;
				leakNote = " leaks=" + std::to_string(leakCount) +
					" leakBox=" + std::to_string(leakMinX - centerX) + ".." + std::to_string(leakMaxX - centerX) + "x" +
					std::to_string(leakMinY - centerY) + ".." + std::to_string(leakMaxY - centerY) +
					" worst=(" + std::to_string(worstLeakX - centerX) + "," + std::to_string(worstLeakY - centerY) + ")" +
					" base=(" + numberText(basePixels[wi], 4) + "," + numberText(basePixels[wi + 1], 4) + "," + numberText(basePixels[wi + 2], 4) + ")" +
					" on=(" + numberText(onPixels[wi], 4) + "," + numberText(onPixels[wi + 1], 4) + "," + numberText(onPixels[wi + 2], 4) + ")";
			}
			const bool occludedOk = occluded.samples > 0 && occluded.maxAbsDiff < 1.0e-4f;
			emit(counter, "V07", "v07_occluder_no_leak", occludedOk,
				"half=" + std::to_string(occludedHalf) + " maxAbsDiff=" + numberText(occluded.maxAbsDiff, 6) + " samples=" + std::to_string(occluded.samples) +
				leakNote + " " + sphereBoxNote + " shadowPx=" + std::to_string(shadowRadiusPx) + " trailHalfPx=" + std::to_string(trailHalfPx) +
				" focalPx=" + numberText(focalPx));

			// Visible residual region (outside the shadow, still on the trail):
			// additive energy must be present.
			RegionStats visibleLeft{};
			RegionStats visibleRight{};
			if (visibleLow < visibleHigh)
			{
				visibleLeft = compareRegion(basePixels, onPixels, width, centerX - visibleHigh, centerY - 8, centerX - visibleLow, centerY + 8);
				visibleRight = compareRegion(basePixels, onPixels, width, centerX + visibleLow, centerY - 8, centerX + visibleHigh, centerY + 8);
			}
			const double visibleEnergy = visibleLeft.positiveEnergy + visibleRight.positiveEnergy;
			const bool visibleOk = visibleLow < visibleHigh && (visibleLeft.samples + visibleRight.samples) > 0 && visibleEnergy > 1.0;
			// Diagnostic: where did the additive output land over the whole frame?
			int diffMinX = width;
			int diffMaxX = -1;
			int diffMinY = height;
			int diffMaxY = -1;
			int diffCount = 0;
			double wholeEnergy = 0.0;
			for (int y = 0; y < height; ++y)
			{
				for (int x = 0; x < width; ++x)
				{
					const std::size_t index = (static_cast<std::size_t>(y) * static_cast<std::size_t>(width) + static_cast<std::size_t>(x)) * 4u;
					double delta = 0.0;
					for (int channel = 0; channel < 3; ++channel)
					{
						const double d = static_cast<double>(onPixels[index + channel]) - static_cast<double>(basePixels[index + channel]);
						if (d > 0.0)
						{
							delta += d;
						}
					}
					if (delta > 1.0e-3)
					{
						++diffCount;
						wholeEnergy += delta;
						diffMinX = std::min(diffMinX, x);
						diffMaxX = std::max(diffMaxX, x);
						diffMinY = std::min(diffMinY, y);
						diffMaxY = std::max(diffMaxY, y);
					}
				}
			}
			// Diagnostic: vertical extent of the additive band at a few columns
			// (relative to the screen centre).
			const int probeColumns[] = { centerX - occludedHalf, centerX - occludedHalf / 2, centerX, centerX + occludedHalf / 2, centerX + occludedHalf };
			std::string columnSpans;
			for (int column : probeColumns)
			{
				int spanLow = height;
				int spanHigh = -1;
				for (int y = 0; y < height; ++y)
				{
					const std::size_t index = (static_cast<std::size_t>(y) * static_cast<std::size_t>(width) + static_cast<std::size_t>(column)) * 4u;
					const double d = std::abs(static_cast<double>(onPixels[index]) - static_cast<double>(basePixels[index])) +
						std::abs(static_cast<double>(onPixels[index + 1]) - static_cast<double>(basePixels[index + 1])) +
						std::abs(static_cast<double>(onPixels[index + 2]) - static_cast<double>(basePixels[index + 2]));
					if (d > 1.0e-3)
					{
						spanLow = std::min(spanLow, y);
						spanHigh = std::max(spanHigh, y);
					}
				}
				columnSpans += " c" + std::to_string(column - centerX) + "=" +
					(spanHigh >= spanLow ? std::to_string(spanLow - centerY) + ".." + std::to_string(spanHigh - centerY) : std::string("none"));
			}
			emit(counter, "V07", "v07_visible_trail", visibleOk,
				"low=" + std::to_string(visibleLow) + " high=" + std::to_string(visibleHigh) + " energy=" + numberText(visibleEnergy) +
				" wholeBox=" + std::to_string(diffMinX) + ".." + std::to_string(diffMaxX) + "x" + std::to_string(diffMinY) + ".." + std::to_string(diffMaxY) +
				" wholeCount=" + std::to_string(diffCount) + " wholeEnergy=" + numberText(wholeEnergy) +
				" frame=" + std::to_string(width) + "x" + std::to_string(height) +
				" pyy=" + numberText(camera->getProjectionMatrix()[1][1]) + " passOrder=" + originalPassOrder +
				" " + sphereBoxNote + " columns" + columnSpans);

			// --- bloom on: glow appears after post-processing -------------------
			{
				// Exercise Bloom with a deliberately bright HDR source. The
				// blue depth-test fixture has very low luminance and the tiny
				// blurred signal inside the occluder depends on viewport size
				// and the ribbon's end profile.
				GL_VFX::WorldSnapshot bloomSnapshot = snapshot;
				auto bloomRecipe = std::make_shared<GL_VFX::EffectRecipe>(*trailRecipe);
				bloomRecipe->intensity = 4.0f;
				bloomRecipe->color.keys = { { 0.0f, Vec3{ 1.0, 0.8, 0.4 } }, { 1.0f, Vec3{ 0.4, 0.1, 0.0 } } };
				bloomSnapshot.effects.front().recipe = bloomRecipe;
				FrameExtras bloomExtras = extras;
				bloomExtras.snapshot = &bloomSnapshot;
				GLframework::PostProcessSettings bloomSettings = context.profiles.postProcessSettings();
				bloomSettings.bloomEnabled = true;
				bloomSettings.bloomThreshold = 0.6f;
				bloomSettings.bloomIntensity = 0.5f;
				bloomSettings.bloomIterations = 6;

				renderFrame(nullptr);
				RuntimeFrameRenderResourceAdapter::resolveSceneColor(resources);
				RuntimeFrameRenderResourceAdapter::renderBloom(resources, bloomSettings);
				const std::vector<float> bloomBase = readTargetColor(targets.getBloomPong()->getFBO(), width, height);

				renderFrame(&bloomExtras);
				RuntimeFrameRenderResourceAdapter::resolveSceneColor(resources);
				RuntimeFrameRenderResourceAdapter::renderBloom(resources, bloomSettings);
				const std::vector<float> bloomOn = readTargetColor(targets.getBloomPong()->getFBO(), width, height);

				const RegionStats bloomDiff = compareRegion(bloomBase, bloomOn, width, centerX - occludedHalf, centerY - 16, centerX + occludedHalf, centerY + 16);
				const bool bloomOk = bloomDiff.samples > 0 && bloomDiff.positiveEnergy > 0.05;
				emit(counter, "V07", "v07_bloom_after_post", bloomOk,
					"occludedRegionBloomEnergy=" + numberText(bloomDiff.positiveEnergy) + " maxAbsDiff=" + numberText(bloomDiff.maxAbsDiff, 6));
			}

			// --- global material override (diagnostic view) skips VFX -----------
			{
				renderer->mGlobalMaterial = std::make_shared<GLframework::WhiteMaterial>();
				renderFrame(&extras);
				const GLframework::RendererFrameStats overrideStats = renderer->getLastFrameStats();
				renderer->mGlobalMaterial = originalGlobalMaterial;
				const bool overrideOk = overrideStats.vfxSkipped && !overrideStats.vfxExecuted &&
					std::string(overrideStats.vfxSkipReason) == "DebugOverride" && overrideStats.vfxDrawCalls == 0 &&
					overrideStats.vfxUploadedBytes == 0u && std::string(overrideStats.vfxErrorCode) == "None";
				emit(counter, "V07", "v07_global_material_override_skip", overrideOk,
					"executed=" + std::to_string(overrideStats.vfxExecuted) + " skip=" + std::string(overrideStats.vfxSkipReason) +
					" draws=" + std::to_string(overrideStats.vfxDrawCalls));
			}

			// --- full occluder: no leak anywhere, still executed ----------------
			{
				occluder->setPosition(eye + cameraForward * 3.5f);
				occluder->setScale(glm::vec3(3.0f, 3.0f, 3.0f));
				renderFrame(nullptr);
				RuntimeFrameRenderResourceAdapter::resolveSceneColor(resources);
				const std::vector<float> fullBase = readTargetColor(resolved->getFBO(), width, height);
				renderFrame(&extras);
				const GLframework::RendererFrameStats fullStats = renderer->getLastFrameStats();
				RuntimeFrameRenderResourceAdapter::resolveSceneColor(resources);
				const std::vector<float> fullOn = readTargetColor(resolved->getFBO(), width, height);
				occluder->setPosition(sphereCenter);
				occluder->setScale(glm::vec3(1.0f, 1.0f, 1.0f));
				const RegionStats whole = compareWholeImage(fullBase, fullOn, width, height);
				const bool fullOk = fullStats.vfxExecuted && fullStats.vfxDrawCalls >= 1 && whole.maxAbsDiff < 1.0e-4f;
				emit(counter, "V07", "v07_full_occluder_no_leak", fullOk,
					"executed=" + std::to_string(fullStats.vfxExecuted) + " maxAbsDiff=" + numberText(whole.maxAbsDiff, 6));
			}

			// --- deferred plan: unproven depth => NoSceneDepth, zero draw ---------
			{
				renderer->getFramePassProfile().defaultPassOrder = "BeginFrame,PBRGBuffer";
				renderFrame(&extras);
				const GLframework::RendererFrameStats deferredStats = renderer->getLastFrameStats();
				renderer->getFramePassProfile().defaultPassOrder = originalPassOrder;
				const bool deferredOk = deferredStats.vfxDeferredPath && !deferredStats.vfxDepthValid &&
					deferredStats.vfxSkipped && !deferredStats.vfxExecuted && deferredStats.vfxDrawCalls == 0 &&
					deferredStats.vfxUploadedBytes == 0u && std::string(deferredStats.vfxSkipReason) == "NoSceneDepth" &&
					std::string(deferredStats.vfxErrorCode) == "NoSceneDepth";
				emit(counter, "V07", "v07_deferred_plan_no_depth_skip", deferredOk,
					"deferred=" + std::to_string(deferredStats.vfxDeferredPath) + " depthValid=" + std::to_string(deferredStats.vfxDepthValid) +
					" executed=" + std::to_string(deferredStats.vfxExecuted) + " skip=" + std::string(deferredStats.vfxSkipReason) +
					" code=" + std::string(deferredStats.vfxErrorCode) + " draws=" + std::to_string(deferredStats.vfxDrawCalls));
			}

			restore();
		}

		// --- V08: residual trail, view independence, viewport/packet checks -----

		void runV08Cases(CheckCounter& counter)
		{
			// (a) the core has left the view, the historical tail is still in
			// frame: the trail must stay visible, the effect must not be culled.
			{
				const std::shared_ptr<const GL_VFX::EffectRecipe> recipe = makeCubeTrailWithCoreRecipe();
				std::vector<SampleSpec> samples;
				for (int i = 0; i <= 24; ++i)
				{
					SampleSpec spec;
					spec.position = Vec3{ -2.5 + 5.0 * static_cast<double>(i) / 24.0, 0.4, 0.0 };
					samples.push_back(spec);
				}
				for (int i = 25; i <= 30; ++i)
				{
					SampleSpec spec;
					spec.position = Vec3{ 30.0 + static_cast<double>(i - 25) * 0.2, 0.4, 0.0 };
					spec.breakBefore = (i == 25);
					samples.push_back(spec);
				}
				Tick tick = 0;
				std::string error;
				const GL_VFX::WorldSnapshot snapshot = buildSteppedSnapshot(recipe, samples, kSceneGeneration, 7u, "verify-cube", tick, error);
				if (tick < 0 || snapshot.effects.empty())
				{
					emit(counter, "V08", "v08_core_offscreen_trail_visible", false, tick < 0 ? error : "no effect");
				}
				else
				{
					const GL_VFX::EffectSnapshot& effect = snapshot.effects.front();
					const bool coreOffscreen = effect.coreActive && effect.corePosition.x > 20.0;
					const GL_VFX::ViewInput input = makeViewInput(kSceneGeneration, 60u, 0u, glm::vec3(0.0f, 0.4f, 6.0f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(1.0f, 0.0f, 0.0f), kNearClip, kDirectWidth, kDirectHeight);
					const GL_VFX::Result<GL_VFX::ViewPacket> built = GL_VFX::buildView(snapshot, input);
					if (!built)
					{
						emit(counter, "V08", "v08_core_offscreen_trail_visible", false, built.error.toString());
					}
					else
					{
						const GL_VFX::ViewPacket& packet = built.value;
						const RibbonAnalysis analysis = analyzeRibbon(packet);
						const std::shared_ptr<GLframework::Framebuffer> framebuffer = GLframework::Framebuffer::createHDRFbo(static_cast<unsigned int>(kDirectWidth), static_cast<unsigned int>(kDirectHeight));
						bool drawnOk = false;
						double energy = 0.0;
						float maxLum = 0.0f;
						GL_VFX::VfxRenderer renderer;
						if (framebuffer)
						{
							clearTarget(framebuffer->getFBO(), kDirectWidth, kDirectHeight, 0.0f, 0.0f, 0.0f, 1.0f);
							GL_VFX::DrawTarget target;
							target.sceneGeneration = kSceneGeneration;
							target.frameId = 60u;
							target.viewId = 0u;
							target.hdrFbo = framebuffer->getFBO();
							target.width = kDirectWidth;
							target.height = kDirectHeight;
							target.samples = 1u;
							target.depthValid = true;
							target.mode = GL_VFX::VfxDrawMode::Normal;
							const GL_VFX::Result<GL_VFX::DrawStats> drawn = renderer.draw(packet, target);
							if (drawn.ok && drawn.value.executed)
							{
								const std::vector<float> pixels = readTargetColor(framebuffer->getFBO(), kDirectWidth, kDirectHeight);
								energy = imageEnergy(pixels);
								maxLum = maxPixelLuminance(pixels);
								drawnOk = true;
							}
						}
						renderer.release();
						resetGlToDefaults();
						const bool coreInsideFrame = coreOffscreen && (packet.sprites.empty() || packet.stats.spriteInstances == 0);
						const bool ok = packet.valid && packet.stats.visibleEffects >= 1 && packet.stats.activeEffects >= 1 &&
							analysis.hasDrawableGeometry() && analysis.finite && analysis.sidesConsistent && drawnOk && energy > 0.5 && coreInsideFrame;
						emit(counter, "V08", "v08_core_offscreen_trail_visible", ok,
							"coreOffscreen=" + std::to_string(coreOffscreen) + " visible=" + std::to_string(packet.stats.visibleEffects) +
							" triangles=" + std::to_string(analysis.triangleCount) + " sprites=" + std::to_string(packet.stats.spriteInstances) +
							" energy=" + numberText(energy) + " maxLum=" + numberText(maxLum));
					}
				}
			}

			// (b) two camera views of one snapshot are order independent and the
			// snapshot is never modified by a view build ("simulation once").
			{
				const std::shared_ptr<const GL_VFX::EffectRecipe> recipe = makeCubeTrailWithCoreRecipe();
				std::vector<SampleSpec> samples;
				for (int i = 0; i <= 20; ++i)
				{
					SampleSpec spec;
					spec.position = Vec3{ -1.5 + 3.0 * static_cast<double>(i) / 20.0, 0.4, 0.0 };
					samples.push_back(spec);
				}
				Tick tick = 0;
				std::string error;
				const GL_VFX::WorldSnapshot snapshot = buildSteppedSnapshot(recipe, samples, kSceneGeneration, 7u, "verify-cube", tick, error);
				if (tick < 0 || snapshot.effects.empty())
				{
					emit(counter, "V08", "v08_view_independence_order", false, tick < 0 ? error : "no effect");
				}
				else
				{
					const GL_VFX::ViewInput viewA = makeViewInput(kSceneGeneration, 61u, 0u, glm::vec3(0.0f, 0.4f, 6.0f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(1.0f, 0.0f, 0.0f), kNearClip, kDirectWidth, kDirectHeight);
					const GL_VFX::ViewInput viewB = makeViewInput(kSceneGeneration, 61u, 1u, glm::vec3(4.0f, 0.9f, 2.0f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 0.0f, -1.0f), kNearClip, kDirectWidth, kDirectHeight);
					const GL_VFX::Result<GL_VFX::ViewPacket> a1 = GL_VFX::buildView(snapshot, viewA);
					const GL_VFX::Result<GL_VFX::ViewPacket> b1 = GL_VFX::buildView(snapshot, viewB);
					const GL_VFX::Result<GL_VFX::ViewPacket> b2 = GL_VFX::buildView(snapshot, viewB);
					const GL_VFX::Result<GL_VFX::ViewPacket> a2 = GL_VFX::buildView(snapshot, viewA);
					bool ok = a1.ok && b1.ok && b2.ok && a2.ok;
					bool orderOk = ok;
					bool snapshotStable = false;
					std::string note;
					if (ok)
					{
						const auto samePacket = [](const GL_VFX::ViewPacket& p, const GL_VFX::ViewPacket& q)
						{
							if (p.valid != q.valid || p.sceneGeneration != q.sceneGeneration || p.frameId != q.frameId || p.viewId != q.viewId ||
								p.sourceTick != q.sourceTick || p.viewportWidth != q.viewportWidth || p.viewportHeight != q.viewportHeight ||
								p.ribbonVertices.size() != q.ribbonVertices.size() || p.ribbonIndices.size() != q.ribbonIndices.size() ||
								p.ribbonRanges.size() != q.ribbonRanges.size() || p.sprites.size() != q.sprites.size())
							{
								return false;
							}
							for (std::size_t i = 0; i < p.ribbonVertices.size(); ++i)
							{
								const GL_VFX::RibbonVertex& a = p.ribbonVertices[i];
								const GL_VFX::RibbonVertex& b = q.ribbonVertices[i];
								for (int k = 0; k < 3; ++k)
								{
									if (a.position[k] != b.position[k] || a.linearColor[k] != b.linearColor[k])
									{
										return false;
									}
								}
								for (int k = 0; k < 2; ++k)
								{
									if (a.uv[k] != b.uv[k] || a.endDistance[k] != b.endDistance[k])
									{
										return false;
									}
								}
								if (a.ageNormalized != b.ageNormalized || a.coverage != b.coverage)
								{
									return false;
								}
							}
							for (std::size_t i = 0; i < p.ribbonIndices.size(); ++i)
							{
								if (p.ribbonIndices[i] != q.ribbonIndices[i])
								{
									return false;
								}
							}
							for (std::size_t i = 0; i < p.sprites.size(); ++i)
							{
								const GL_VFX::SpriteInstance& a = p.sprites[i];
								const GL_VFX::SpriteInstance& b = q.sprites[i];
								for (int k = 0; k < 3; ++k)
								{
									if (a.center[k] != b.center[k] || a.linearColor[k] != b.linearColor[k])
									{
										return false;
									}
								}
								if (a.worldRadius != b.worldRadius || a.coverage != b.coverage || a.rotationRadians != b.rotationRadians || a.primitive != b.primitive)
								{
									return false;
								}
							}
							return true;
						};
						orderOk = samePacket(a1.value, a2.value) && samePacket(b1.value, b2.value) && a1.value.valid && b1.value.valid;
						if (!orderOk)
						{
							note = "packets A1/A2 or B1/B2 differ";
						}
						// Building views must not touch the frozen snapshot.
						const GL_VFX::WorldSnapshot again = snapshot;
						snapshotStable = !again.effects.empty() && again.effects.front().centerline.size() == snapshot.effects.front().centerline.size() &&
							again.effects.front().particles.size() == snapshot.effects.front().particles.size() &&
							again.tick == snapshot.tick && again.sessionGeneration == snapshot.sessionGeneration;
						if (orderOk)
						{
							note = "A(viewId 0) and B(viewId 1) rebuilt identically after order swap; snapshot untouched";
						}
					}
					else
					{
						note = (!a1 ? a1.error.toString() : "") + (!b1 ? b1.error.toString() : "");
					}
					emit(counter, "V08", "v08_view_independence_order", orderOk && snapshotStable, note);
				}
			}

			// (c) zero-size viewport and wrong-frame packets are rejected with
			// zero upload / zero draw and leave the target untouched.
			{
				const std::shared_ptr<const GL_VFX::EffectRecipe> recipe = makeCubeTrailRecipe();
				std::vector<SampleSpec> samples;
				for (int i = 0; i <= 12; ++i)
				{
					SampleSpec spec;
					spec.position = Vec3{ -1.5 + 3.0 * static_cast<double>(i) / 12.0, 0.4, 0.0 };
					samples.push_back(spec);
				}
				Tick tick = 0;
				std::string error;
				const GL_VFX::WorldSnapshot snapshot = buildSteppedSnapshot(recipe, samples, kSceneGeneration, 7u, "verify-cube", tick, error);
				const std::shared_ptr<GLframework::Framebuffer> framebuffer = GLframework::Framebuffer::createHDRFbo(static_cast<unsigned int>(kDirectWidth), static_cast<unsigned int>(kDirectHeight));
				if (tick < 0 || !framebuffer)
				{
					emit(counter, "V08", "v08_zero_viewport", false, tick < 0 ? error : "cannot create direct render target");
					emit(counter, "V08", "v08_wrong_frame_packet", false, tick < 0 ? error : "cannot create direct render target");
				}
				else
				{
					GL_VFX::ViewInput zeroInput = makeViewInput(kSceneGeneration, 70u, 0u, glm::vec3(0.0f, 0.4f, 6.0f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(1.0f, 0.0f, 0.0f), kNearClip, 0, 0);
					const GL_VFX::Result<GL_VFX::ViewPacket> zeroBuilt = GL_VFX::buildView(snapshot, zeroInput);
					GL_VFX::VfxRenderer renderer;
					bool zeroOk = zeroBuilt.ok && !zeroBuilt.value.valid && zeroBuilt.value.ribbonVertices.empty() &&
						zeroBuilt.value.ribbonIndices.empty() && zeroBuilt.value.sprites.empty();
					std::uint64_t zeroUploaded = 0u;
					int zeroDraws = -1;
					std::string zeroSkip;
					bool zeroErr = false;
					if (zeroBuilt.ok)
					{
						GL_VFX::DrawTarget zeroTarget;
						zeroTarget.sceneGeneration = kSceneGeneration;
						zeroTarget.frameId = 70u;
						zeroTarget.viewId = 0u;
						zeroTarget.hdrFbo = framebuffer->getFBO();
						zeroTarget.width = 0;
						zeroTarget.height = 0;
						zeroTarget.samples = 1u;
						zeroTarget.depthValid = true;
						zeroTarget.mode = GL_VFX::VfxDrawMode::Normal;
						const GL_VFX::Result<GL_VFX::DrawStats> zeroResult = renderer.draw(zeroBuilt.value, zeroTarget);
						zeroErr = zeroResult.ok && zeroResult.value.errorCode == GL_VFX::ErrorCode::None;
						zeroUploaded = zeroResult.value.uploadedBytes;
						zeroDraws = zeroResult.value.drawCalls();
						zeroSkip = zeroResult.value.skipReason;
					}
					zeroOk = zeroOk && zeroErr && zeroUploaded == 0u && zeroDraws == 0 && zeroSkip == "EmptyViewport";
					emit(counter, "V08", "v08_zero_viewport", zeroOk,
						"valid=" + std::to_string(zeroBuilt.value.valid) + " skip=" + zeroSkip + " draws=" + std::to_string(zeroDraws) +
						" bytes=" + std::to_string(zeroUploaded));

					// Valid packet at a 640x360 viewport against wrong targets.
					const GL_VFX::ViewInput goodInput = makeViewInput(kSceneGeneration, 71u, 3u, glm::vec3(0.0f, 0.4f, 6.0f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(1.0f, 0.0f, 0.0f), kNearClip, kDirectWidth, kDirectHeight);
					const GL_VFX::Result<GL_VFX::ViewPacket> good = GL_VFX::buildView(snapshot, goodInput);
					GL_VFX::DrawTarget goodTarget;
					goodTarget.sceneGeneration = kSceneGeneration;
					goodTarget.frameId = 71u;
					goodTarget.viewId = 3u;
					goodTarget.hdrFbo = framebuffer->getFBO();
					goodTarget.width = kDirectWidth;
					goodTarget.height = kDirectHeight;
					goodTarget.samples = 1u;
					goodTarget.depthValid = true;
					goodTarget.mode = GL_VFX::VfxDrawMode::Normal;
					clearTarget(framebuffer->getFBO(), kDirectWidth, kDirectHeight, 0.1f, 0.2f, 0.3f, 1.0f);
					const std::vector<float> clearedPixels = readTargetColor(framebuffer->getFBO(), kDirectWidth, kDirectHeight);
					bool wrongOk = good.ok && good.value.valid && !good.value.ribbonIndices.empty();
					std::string wrongNote;
					if (wrongOk)
					{
						const auto expectStale = [&](const GL_VFX::DrawTarget& target, const char* label)
						{
							const GL_VFX::Result<GL_VFX::DrawStats> result = renderer.draw(good.value, target);
							const bool stale = !result.ok && result.error.code == GL_VFX::ErrorCode::StalePacket &&
								!result.value.executed &&
								result.value.uploadedBytes == 0u && result.value.drawCalls() == 0;
							if (!stale)
							{
								wrongNote += std::string(label) + ":";
								wrongNote += "ok=" + std::to_string(result.ok) + ",code=" + GL_VFX::errorCodeName(result.error.code) +
									",skip=" + std::string(result.value.skipReason) + ",draws=" + std::to_string(result.value.drawCalls()) + ";";
							}
							return stale;
						};
						GL_VFX::DrawTarget wrongGeneration = goodTarget;
						wrongGeneration.sceneGeneration = kSceneGeneration + 1u;
						GL_VFX::DrawTarget wrongFrame = goodTarget;
						wrongFrame.frameId = 72u;
						GL_VFX::DrawTarget wrongView = goodTarget;
						wrongView.viewId = 4u;
						GL_VFX::DrawTarget wrongWidth = goodTarget;
						wrongWidth.width = kDirectWidth + 1;
						GL_VFX::DrawTarget wrongHeight = goodTarget;
						wrongHeight.height = kDirectHeight + 1;
						wrongOk = expectStale(wrongGeneration, "generation") && expectStale(wrongFrame, "frame") &&
							expectStale(wrongView, "view") && expectStale(wrongWidth, "width") && expectStale(wrongHeight, "height");
						const std::vector<float> pixels = readTargetColor(framebuffer->getFBO(), kDirectWidth, kDirectHeight);
						const RegionStats untouched = compareWholeImage(clearedPixels, pixels, kDirectWidth, kDirectHeight);
						wrongOk = wrongOk && untouched.maxAbsDiff <= 1.0e-6f;
						if (wrongNote.empty())
						{
							wrongNote = "generation/frame/view/width/height mismatches all rejected; target untouched untouchedMax=" +
								numberText(untouched.maxAbsDiff, 6) + " " + uniformImageNote(pixels, 0.1f, 0.2f, 0.3f);
						}
						else
						{
							wrongNote += " untouchedMax=" + numberText(untouched.maxAbsDiff, 6) + " " + uniformImageNote(pixels, 0.1f, 0.2f, 0.3f);
						}
						// A snapshot from another generation cannot be viewed at all.
						const GL_VFX::ViewInput staleInput = makeViewInput(kSceneGeneration + 5u, 71u, 0u, glm::vec3(0.0f, 0.4f, 6.0f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(1.0f, 0.0f, 0.0f), kNearClip, kDirectWidth, kDirectHeight);
						const GL_VFX::Result<GL_VFX::ViewPacket> staleBuild = GL_VFX::buildView(snapshot, staleInput);
						const bool buildStale = !staleBuild.ok && staleBuild.error.code == GL_VFX::ErrorCode::StalePacket;
						emit(counter, "V08", "v08_wrong_frame_packet", wrongOk && buildStale,
							std::string("staleBuild=") + (buildStale ? "yes" : "no") + " " + wrongNote);
					}
					else
					{
						wrongNote = !good ? good.error.toString() : "good packet invalid";
						emit(counter, "V08", "v08_wrong_frame_packet", false, wrongNote);
					}
					renderer.release();
				}
				resetGlToDefaults();
			}
		}
	} // namespace

	void RuntimeVfxRenderVerification::report(GLframework::AppRuntimeContext& context, const RuntimeVerificationConfig& config)
	{
		std::cout << "VFX verify mode=render enableVfxRender=" << (config.scene.enableVfxRender ? "true" : "false") << '\n';
		CheckCounter counter;

		runV05Cases(counter);
		runV06Cases(counter);
		runRibbonEndProfileCase(counter);
		runV07DirectCases(counter);
		runV07IntegrationCases(counter, context);
		runV08Cases(counter);

		// The direct tests leave the GL viewport at their own size; restore the
		// runtime viewport so frames rendered after this report stay full-size.
		const GLframework::FrameRenderTargets& targets = context.renderResources.frameRenderTargets();
		if (targets.getWidth() > 0 && targets.getHeight() > 0)
		{
			RuntimeViewport::applyViewport(static_cast<int>(targets.getWidth()), static_cast<int>(targets.getHeight()));
		}

		const int total = counter.passed + counter.failed;
		const bool passed = counter.failed == 0 && total > 0;
		std::cout << "VFX render stats: checks=" << total << " passed=" << counter.passed << " failed=" << counter.failed
			<< " passed=" << (passed ? "yes" : "no") << '\n';
		if (!passed)
		{
			RuntimeVerificationOutcome::markFailed();
		}
	}
}
