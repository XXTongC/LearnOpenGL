// tools/test_vfx_smooth.cpp
// Pure CPU unit test for the M2 smooth presentation path in VfxViewBuilder
// (design 10 §10.2, task 46). No GL: builds a real EffectWorld with a
// core + ribbon recipe, freezes real WorldSnapshots and checks that a
// SmoothAnchor clips / replaces / appends the temporary draw copy without
// ever touching the snapshot or the exact-path packet.
//
// Output: one `VfxSmooth case=<name> passed=yes|no` line per case and
// `VfxSmooth tests passed` on success. Exit code 0 on success, 1 on failure.

#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#include "engine/vfx/EffectRecipe.h"
#include "engine/vfx/EffectWorld.h"
#include "renderer/vfx/VfxViewBuilder.h"
#include "third_party/glm/gtc/matrix_transform.hpp"

namespace
{
	using namespace GL_VFX;

	// ------------------------------------------------------------------
	// Checker: one line per case, collects every failure reason.
	// ------------------------------------------------------------------
	class Checker
	{
	public:
		void begin(const char* name)
		{
			mName = name;
			mFailures.clear();
		}

		void require(bool condition, const std::string& message)
		{
			if (!condition)
			{
				mFailures.push_back(message);
			}
		}

		void end()
		{
			if (mFailures.empty())
			{
				++mPassed;
				std::cout << "VfxSmooth case=" << mName << " passed=yes\n";
				return;
			}
			++mFailed;
			std::cout << "VfxSmooth case=" << mName << " passed=no\n";
			for (const std::string& failure : mFailures)
			{
				std::cout << "  " << failure << "\n";
			}
		}

		int passed() const { return mPassed; }
		int failed() const { return mFailed; }

	private:
		std::string mName;
		std::vector<std::string> mFailures;
		int mPassed{ 0 };
		int mFailed{ 0 };
	};

	// ------------------------------------------------------------------
	// Deterministic path and recipe: a straight, slightly rising trail in
	// front of the camera (identity view, z = -0.5, nearClip 0.1).
	// ------------------------------------------------------------------
	constexpr double kStepX = 0.03;
	constexpr double kStepY = 0.004;

	Vec3 pathAt(double t)
	{
		return Vec3(kStepX * t - 0.36, 0.3 + kStepY * t, -0.5);
	}

	double arcAt(double t)
	{
		return std::sqrt(kStepX * kStepX + kStepY * kStepY) * t;
	}

	Sample sampleAt(Tick tick)
	{
		Sample sample{};
		sample.tick = tick;
		sample.worldPosition = pathAt(static_cast<double>(tick));
		sample.velocity = Vec3(kStepX * 60.0, kStepY * 60.0, 0.0);
		sample.arcLength = arcAt(static_cast<double>(tick));
		sample.segmentId = 1;
		return sample;
	}

	SourceFrame frameFor(const EffectId& id, Tick tick)
	{
		SourceFrame frame{};
		frame.id = id;
		frame.sample = sampleAt(tick);
		frame.emitterKey = "smooth:emitter";
		return frame;
	}

	std::shared_ptr<const EffectRecipe> makeTrailRecipe()
	{
		EffectRecipe recipe{};
		recipe.version = kEffectRecipeVersion;
		recipe.id = "smooth-trail";
		recipe.intensity = 2.0f;
		recipe.color.keys = { { 0.0f, Vec3{ 1.0, 0.8, 0.4 } }, { 1.0f, Vec3{ 1.0, 0.1, 0.01 } } };
		recipe.radiance.keys = { { 0.0f, 1.0f }, { 1.0f, 0.0f } };
		recipe.width.keys = { { 0.0f, 1.0f }, { 1.0f, 0.0f } };
		recipe.hasWidth = true;
		CoreConfig core{};
		core.diameter = 0.5f;
		core.minPixels = 2.0f;
		recipe.core = core;
		RibbonConfig ribbon{};
		ribbon.lifeTicks = 45;
		ribbon.maxPoints = 48;
		ribbon.width = 1.5f;
		ribbon.minPixels = 1.0f;
		recipe.ribbon = ribbon;
		return std::make_shared<const EffectRecipe>(recipe);
	}

	struct TrailWorld
	{
		EffectWorld world;
		EffectId id{};
		std::shared_ptr<const EffectRecipe> recipe;
	};

	bool buildTrail(TrailWorld& fixture, Tick lastTick)
	{
		fixture.recipe = makeTrailRecipe();
		fixture.world.reset(1, 0);
		EffectDesc desc{};
		desc.recipe = fixture.recipe;
		desc.seed = 7u;
		desc.startTick = 0;
		desc.emitterKey = "smooth:emitter";
		const Result<EffectId> spawned = fixture.world.spawn(desc);
		if (!spawned)
		{
			return false;
		}
		fixture.id = spawned.value;
		for (Tick tick = 0; tick <= lastTick; ++tick)
		{
			const Result<void> stepped = fixture.world.step(tick, { frameFor(fixture.id, tick) });
			if (!stepped)
			{
				return false;
			}
		}
		return true;
	}

	ViewInput makeView(std::uint64_t generation, std::uint64_t frameId, std::uint32_t viewId)
	{
		ViewInput view{};
		view.sceneGeneration = generation;
		view.frameId = frameId;
		view.viewId = viewId;
		view.view = glm::mat4(1.0f);
		view.projection = glm::mat4(1.0f);
		view.cameraPosition = Vec3(0.0, 0.3, 0.0);
		view.cameraRight = Vec3(1.0, 0.0, 0.0);
		view.cameraUp = Vec3(0.0, 1.0, 0.0);
		view.nearClip = 0.1f;
		view.viewportWidth = 640;
		view.viewportHeight = 360;
		view.orthographic = false;
		return view;
	}

	SmoothAnchor anchorAt(const EffectId& id, double u, std::uint32_t segmentId = 1,
		float emitScale = 1.0f, float radianceScale = 1.0f)
	{
		SmoothAnchor anchor{};
		anchor.active = true;
		anchor.effectId = id;
		anchor.u = u;
		anchor.position = pathAt(u);
		anchor.arcLength = arcAt(u);
		anchor.emitScale = emitScale;
		anchor.radianceScale = radianceScale;
		anchor.segmentId = segmentId;
		return anchor;
	}

	// ------------------------------------------------------------------
	// Comparisons.
	// ------------------------------------------------------------------
	bool near(double a, double b, double tolerance = 1e-6)
	{
		return std::abs(a - b) <= tolerance * std::max(1.0, std::max(std::abs(a), std::abs(b)));
	}

	bool positionNear(const Vec3& a, const Vec3& b, double tolerance = 1e-5)
	{
		return near(a.x, b.x, tolerance) && near(a.y, b.y, tolerance) && near(a.z, b.z, tolerance);
	}

	Vec3 vertexPosition(const RibbonVertex& vertex)
	{
		return Vec3(vertex.position[0], vertex.position[1], vertex.position[2]);
	}

	Vec3 spriteCenter(const SpriteInstance& sprite)
	{
		return Vec3(sprite.center[0], sprite.center[1], sprite.center[2]);
	}

	Vec3 midpoint(const RibbonVertex& a, const RibbonVertex& b)
	{
		return Vec3(0.5 * (a.position[0] + b.position[0]), 0.5 * (a.position[1] + b.position[1]),
			0.5 * (a.position[2] + b.position[2]));
	}

	bool vertexFinite(const RibbonVertex& vertex)
	{
		for (int i = 0; i < 3; ++i)
		{
			if (!std::isfinite(vertex.position[i]) || !std::isfinite(vertex.linearColor[i]))
			{
				return false;
			}
		}
		for (int i = 0; i < 2; ++i)
		{
			if (!std::isfinite(vertex.uv[i]) || !std::isfinite(vertex.endDistance[i]))
			{
				return false;
			}
		}
		return std::isfinite(vertex.ageNormalized) && std::isfinite(vertex.coverage);
	}

	bool vertexNear(const RibbonVertex& a, const RibbonVertex& b, double tolerance = 1e-6)
	{
		for (int i = 0; i < 3; ++i)
		{
			if (!near(a.position[i], b.position[i], tolerance) || !near(a.linearColor[i], b.linearColor[i], tolerance))
			{
				return false;
			}
		}
		for (int i = 0; i < 2; ++i)
		{
			if (!near(a.uv[i], b.uv[i], tolerance) || !near(a.endDistance[i], b.endDistance[i], tolerance))
			{
				return false;
			}
		}
		return near(a.ageNormalized, b.ageNormalized, tolerance) && near(a.coverage, b.coverage, tolerance);
	}

	// History points keep their world position, age, colour and coverage when
	// the anchor head is appended. uv.x and endDistance are arc-span relative
	// to the whole segment, so they legitimately change with the new head.
	bool vertexGeometryNear(const RibbonVertex& a, const RibbonVertex& b, double tolerance = 1e-6)
	{
		for (int i = 0; i < 3; ++i)
		{
			if (!near(a.position[i], b.position[i], tolerance) || !near(a.linearColor[i], b.linearColor[i], tolerance))
			{
				return false;
			}
		}
		return near(a.ageNormalized, b.ageNormalized, tolerance) && near(a.coverage, b.coverage, tolerance)
			&& near(a.uv[1], b.uv[1], tolerance);
	}

	// Checks that the first pointCount history points of exact survive in
	// packet. Points before the last keep their full geometry; the last kept
	// point keeps its centre, age, colour and coverage, while its tangent (and
	// therefore its ribbon side) may follow the new anchor head.
	bool historyKept(const ViewPacket& exact, const ViewPacket& packet, std::size_t pointCount, double tolerance = 1e-6)
	{
		if (exact.ribbonVertices.size() < pointCount * 2 || packet.ribbonVertices.size() < pointCount * 2)
		{
			return false;
		}
		for (std::size_t i = 0; i + 2 < pointCount * 2; ++i)
		{
			if (!vertexGeometryNear(exact.ribbonVertices[i], packet.ribbonVertices[i], tolerance))
			{
				return false;
			}
		}
		const std::size_t last = pointCount * 2 - 2;
		if (!positionNear(midpoint(exact.ribbonVertices[last], exact.ribbonVertices[last + 1]),
			midpoint(packet.ribbonVertices[last], packet.ribbonVertices[last + 1]), tolerance))
		{
			return false;
		}
		for (std::size_t k = 0; k < 2; ++k)
		{
			const RibbonVertex& a = exact.ribbonVertices[last + k];
			const RibbonVertex& b = packet.ribbonVertices[last + k];
			if (!near(a.ageNormalized, b.ageNormalized, tolerance) || !near(a.coverage, b.coverage, tolerance))
			{
				return false;
			}
			for (int c = 0; c < 3; ++c)
			{
				if (!near(a.linearColor[c], b.linearColor[c], tolerance))
				{
					return false;
				}
			}
		}
		return true;
	}

	bool spriteNear(const SpriteInstance& a, const SpriteInstance& b, double tolerance = 1e-6)
	{
		for (int i = 0; i < 3; ++i)
		{
			if (!near(a.center[i], b.center[i], tolerance) || !near(a.linearColor[i], b.linearColor[i], tolerance))
			{
				return false;
			}
		}
		return near(a.worldRadius, b.worldRadius, tolerance) && near(a.coverage, b.coverage, tolerance)
			&& near(a.rotationRadians, b.rotationRadians, tolerance) && a.primitive == b.primitive;
	}

	bool rangeNear(const DrawRange& a, const DrawRange& b)
	{
		return a.firstIndex == b.firstIndex && a.indexCount == b.indexCount && a.baseVertex == b.baseVertex
			&& a.effectIndex == b.effectIndex && a.layer == b.layer;
	}

	bool statsEqual(const ViewBuildStats& a, const ViewBuildStats& b)
	{
		return a.activeEffects == b.activeEffects && a.visibleEffects == b.visibleEffects
			&& a.culledEffects == b.culledEffects && a.historyPoints == b.historyPoints
			&& a.ribbonVertices == b.ribbonVertices && a.ribbonTriangles == b.ribbonTriangles
			&& a.ribbonLayers == b.ribbonLayers && a.spriteInstances == b.spriteInstances
			&& a.liveParticles == b.liveParticles && a.dropped == b.dropped
			&& a.nonFiniteSkipped == b.nonFiniteSkipped && a.resampledSegments == b.resampledSegments;
	}

	bool packetEqual(const ViewPacket& a, const ViewPacket& b, double tolerance = 1e-6)
	{
		if (a.valid != b.valid || a.sceneGeneration != b.sceneGeneration || a.frameId != b.frameId
			|| a.viewId != b.viewId || a.sourceTick != b.sourceTick || a.orthographic != b.orthographic
			|| a.viewportWidth != b.viewportWidth || a.viewportHeight != b.viewportHeight)
		{
			return false;
		}
		if (a.ribbonVertices.size() != b.ribbonVertices.size() || a.ribbonIndices != b.ribbonIndices
			|| a.ribbonRanges.size() != b.ribbonRanges.size() || a.sprites.size() != b.sprites.size())
		{
			return false;
		}
		for (std::size_t i = 0; i < a.ribbonVertices.size(); ++i)
		{
			if (!vertexNear(a.ribbonVertices[i], b.ribbonVertices[i], tolerance))
			{
				return false;
			}
		}
		for (std::size_t i = 0; i < a.ribbonRanges.size(); ++i)
		{
			if (!rangeNear(a.ribbonRanges[i], b.ribbonRanges[i]))
			{
				return false;
			}
		}
		for (std::size_t i = 0; i < a.sprites.size(); ++i)
		{
			if (!spriteNear(a.sprites[i], b.sprites[i], tolerance))
			{
				return false;
			}
		}
		return statsEqual(a.stats, b.stats);
	}

	bool exactPacket(const WorldSnapshot& snapshot, ViewPacket& out)
	{
		const ViewInput view = makeView(snapshot.sessionGeneration, 100, 0);
		const Result<ViewPacket> built = buildView(snapshot, view);
		if (!built.ok)
		{
			return false;
		}
		out = built.value;
		return true;
	}

	// ------------------------------------------------------------------
	// Cases.
	// ------------------------------------------------------------------

	// Baseline: the exact path (no anchor) of a real 25-sample trail.
	void caseExactBaseline(Checker& check)
	{
		check.begin("exact_baseline");
		TrailWorld fixture;
		if (!buildTrail(fixture, 24))
		{
			check.require(false, "fixture build failed");
			check.end();
			return;
		}
		const WorldSnapshot snapshot = fixture.world.snapshot();
		check.require(snapshot.tick == 24, "snapshot tick must be 24");
		check.require(snapshot.effects.size() == 1, "snapshot must hold one effect");
		if (snapshot.effects.size() != 1)
		{
			check.end();
			return;
		}
		const EffectSnapshot& effect = snapshot.effects[0];
		check.require(effect.centerline.size() == 25, "centerline must hold 25 samples");
		check.require(effect.coreActive, "core must be active while emitting");
		check.require(positionNear(effect.corePosition, pathAt(24.0)), "core position must be the last sample");

		const ViewInput view = makeView(snapshot.sessionGeneration, 100, 0);
		const Result<ViewPacket> built = buildView(snapshot, view);
		check.require(built.ok, "exact buildView must succeed");
		if (!built.ok)
		{
			check.end();
			return;
		}
		const ViewPacket& packet = built.value;
		check.require(packet.valid, "exact packet must be valid");
		check.require(packet.ribbonVertices.size() == 50, "exact ribbon must have 25 points x 2 vertices");
		check.require(packet.ribbonIndices.size() == 24u * 6u, "exact ribbon must have 24 quads");
		check.require(packet.ribbonRanges.size() == 1, "exact ribbon must have one draw range");
		check.require(packet.stats.ribbonTriangles == 48, "exact ribbon must have 48 triangles");
		check.require(packet.stats.activeEffects == 1 && packet.stats.visibleEffects == 1, "one active and visible effect");
		check.require(packet.stats.culledEffects == 0, "no culled effect");
		check.require(packet.stats.historyPoints == 25, "25 history points inspected");
		check.require(packet.stats.spriteInstances == 1, "one core sprite");
		check.require(packet.sprites.size() == 1, "one sprite instance");
		if (packet.sprites.size() == 1)
		{
			check.require(packet.sprites[0].primitive == static_cast<std::uint32_t>(SpritePrimitive::Core), "sprite must be the core");
			check.require(positionNear(spriteCenter(packet.sprites[0]), pathAt(24.0)), "core sprite at the last sample");
		}
		for (const RibbonVertex& vertex : packet.ribbonVertices)
		{
			if (!vertexFinite(vertex))
			{
				check.require(false, "exact ribbon vertex must be finite");
				break;
			}
		}
		const Vec3 head = midpoint(packet.ribbonVertices[packet.ribbonVertices.size() - 2], packet.ribbonVertices.back());
		check.require(positionNear(head, pathAt(24.0)), "exact head midpoint must be the last sample");
		check.end();
	}

	// Integer u == the last sample tick: the anchor replaces that sample in
	// place, so the packet must be the exact packet field by field.
	void caseIntegerAnchor(Checker& check)
	{
		check.begin("integer_u_matches_exact");
		TrailWorld fixture;
		if (!buildTrail(fixture, 24))
		{
			check.require(false, "fixture build failed");
			check.end();
			return;
		}
		const WorldSnapshot snapshot = fixture.world.snapshot();
		ViewPacket exact;
		if (!exactPacket(snapshot, exact))
		{
			check.require(false, "exact buildView failed");
			check.end();
			return;
		}
		ViewInput view = makeView(snapshot.sessionGeneration, 100, 0);
		view.smoothAnchor = anchorAt(fixture.id, 24.0);
		const Result<ViewPacket> built = buildView(snapshot, view);
		check.require(built.ok, "smooth buildView must succeed");
		if (built.ok)
		{
			check.require(packetEqual(exact, built.value), "integer u must reproduce the exact packet field by field");
			check.require(built.value.ribbonVertices.size() == exact.ribbonVertices.size(), "same vertex count as exact");
			check.require(built.value.sprites.size() == 1, "one core sprite");
			if (built.value.sprites.size() == 1)
			{
				check.require(positionNear(spriteCenter(built.value.sprites[0]), pathAt(24.0)), "core at the anchor");
			}
		}
		check.end();
	}

	// Inactive anchor: even with stale fields set, the packet is the exact one.
	void caseInactiveAnchor(Checker& check)
	{
		check.begin("inactive_anchor_matches_exact");
		TrailWorld fixture;
		if (!buildTrail(fixture, 24))
		{
			check.require(false, "fixture build failed");
			check.end();
			return;
		}
		const WorldSnapshot snapshot = fixture.world.snapshot();
		ViewPacket exact;
		if (!exactPacket(snapshot, exact))
		{
			check.require(false, "exact buildView failed");
			check.end();
			return;
		}
		ViewInput view = makeView(snapshot.sessionGeneration, 100, 0);
		view.smoothAnchor = anchorAt(fixture.id, 24.5);
		view.smoothAnchor.active = false;
		view.smoothAnchor.position = Vec3(9.0, 9.0, 9.0);
		view.smoothAnchor.segmentId = 7;
		const Result<ViewPacket> built = buildView(snapshot, view);
		check.require(built.ok, "smooth buildView must succeed");
		if (built.ok)
		{
			check.require(packetEqual(exact, built.value), "an inactive anchor must leave the exact packet unchanged");
		}
		check.end();
	}

	// Fractional u ahead of the last sample: the head is the anchor, the
	// history stays untouched, and the head moves with u.
	void caseFractionalHead(Checker& check)
	{
		check.begin("fractional_u_moves_head");
		TrailWorld fixture;
		if (!buildTrail(fixture, 24))
		{
			check.require(false, "fixture build failed");
			check.end();
			return;
		}
		const WorldSnapshot snapshot = fixture.world.snapshot();
		ViewPacket exact;
		if (!exactPacket(snapshot, exact))
		{
			check.require(false, "exact buildView failed");
			check.end();
			return;
		}
		const double us[] = { 24.25, 24.5, 24.75 };
		double previousHeadX = -1.0e9;
		for (double u : us)
		{
			ViewInput view = makeView(snapshot.sessionGeneration, 100, 0);
			view.smoothAnchor = anchorAt(fixture.id, u);
			const Result<ViewPacket> built = buildView(snapshot, view);
			check.require(built.ok, "smooth buildView must succeed");
			if (!built.ok)
			{
				continue;
			}
			const ViewPacket& packet = built.value;
			check.require(packet.valid, "packet must be valid");
			check.require(packet.ribbonVertices.size() == 52, "25 history points + anchor head = 26 points");
			check.require(packet.stats.ribbonTriangles == 50, "26 points -> 50 triangles");
			check.require(packet.sprites.size() == 1, "core sprite present");
			if (packet.ribbonVertices.size() != 52 || packet.sprites.size() != 1)
			{
				continue;
			}
			const Vec3 headMid = midpoint(packet.ribbonVertices[packet.ribbonVertices.size() - 2], packet.ribbonVertices.back());
			check.require(positionNear(headMid, pathAt(u)), "head midpoint must be the anchor position");
			check.require(positionNear(spriteCenter(packet.sprites[0]), pathAt(u)), "core sprite must follow the anchor");
			check.require(near(packet.ribbonVertices.back().ageNormalized, 0.0, 1e-6), "head age must be 0");
			check.require(near(packet.ribbonVertices.back().uv[0], 1.0, 1e-6), "head uv.x must be 1");
			check.require(historyKept(exact, packet, 25), "all 25 history points must be kept with their geometry");
			check.require(headMid.x > previousHeadX + 0.005, "head must advance with u");
			previousHeadX = headMid.x;
			for (const RibbonVertex& vertex : packet.ribbonVertices)
			{
				if (!vertexFinite(vertex))
				{
					check.require(false, "smooth ribbon vertex must be finite");
					break;
				}
			}
		}
		const Vec3 exactHead = midpoint(exact.ribbonVertices[exact.ribbonVertices.size() - 2], exact.ribbonVertices.back());
		check.require(positionNear(exactHead, pathAt(24.0)), "exact head midpoint is the last sample");
		check.require(previousHeadX > exactHead.x + 0.005, "fractional heads must sit ahead of the exact head");
		check.end();
	}

	// u between two history points: samples later than u are skipped, the
	// anchor is appended as the head.
	void caseBetweenHistory(Checker& check)
	{
		check.begin("u_between_history_points");
		TrailWorld fixture;
		if (!buildTrail(fixture, 24))
		{
			check.require(false, "fixture build failed");
			check.end();
			return;
		}
		const WorldSnapshot snapshot = fixture.world.snapshot();
		ViewPacket exact;
		if (!exactPacket(snapshot, exact))
		{
			check.require(false, "exact buildView failed");
			check.end();
			return;
		}
		const double u = 10.5;
		ViewInput view = makeView(snapshot.sessionGeneration, 100, 0);
		view.smoothAnchor = anchorAt(fixture.id, u);
		const Result<ViewPacket> built = buildView(snapshot, view);
		check.require(built.ok, "smooth buildView must succeed");
		if (!built.ok)
		{
			check.end();
			return;
		}
		const ViewPacket& packet = built.value;
		check.require(packet.valid, "packet must be valid");
		check.require(packet.ribbonVertices.size() == 24, "11 kept samples (tick 0..10) + anchor head = 12 points");
		check.require(packet.stats.ribbonTriangles == 22, "12 points -> 22 triangles");
		check.require(packet.sprites.size() == 1, "core sprite present");
		if (packet.ribbonVertices.size() != 24 || packet.sprites.size() != 1)
		{
			check.end();
			return;
		}
		const Vec3 headMid = midpoint(packet.ribbonVertices[packet.ribbonVertices.size() - 2], packet.ribbonVertices.back());
		check.require(positionNear(headMid, pathAt(u)), "head midpoint must be the anchor at u");
		check.require(positionNear(spriteCenter(packet.sprites[0]), pathAt(u)), "core must follow the anchor at u");
		check.require(historyKept(exact, packet, 11), "the 11 kept samples (tick 0..10) must survive with their geometry");
		const double limitX = pathAt(u).x + 0.15;
		for (const RibbonVertex& vertex : packet.ribbonVertices)
		{
			if (!(vertex.position[0] <= limitX))
			{
				check.require(false, "a sample later than u leaked into the ribbon");
				break;
			}
			if (!vertexFinite(vertex))
			{
				check.require(false, "smooth ribbon vertex must be finite");
				break;
			}
		}
		check.end();
	}

	// u exactly on a history sample: that sample is replaced in place (no
	// duplicate point, no extra vertex), the later samples are skipped.
	void caseSameTimeReplace(Checker& check)
	{
		check.begin("same_time_replaces");
		TrailWorld fixture;
		if (!buildTrail(fixture, 24))
		{
			check.require(false, "fixture build failed");
			check.end();
			return;
		}
		const WorldSnapshot snapshot = fixture.world.snapshot();
		ViewPacket exact;
		if (!exactPacket(snapshot, exact))
		{
			check.require(false, "exact buildView failed");
			check.end();
			return;
		}
		const double u = 12.0;
		SmoothAnchor anchor = anchorAt(fixture.id, u, 1, 0.8f, 0.9f);
		anchor.position = pathAt(u) + Vec3(0.0, 0.05, 0.0);
		ViewInput view = makeView(snapshot.sessionGeneration, 100, 0);
		view.smoothAnchor = anchor;
		const Result<ViewPacket> built = buildView(snapshot, view);
		check.require(built.ok, "smooth buildView must succeed");
		if (!built.ok)
		{
			check.end();
			return;
		}
		const ViewPacket& packet = built.value;
		check.require(packet.valid, "packet must be valid");
		check.require(packet.ribbonVertices.size() == 26, "12 kept samples + replaced tick 12 = 13 points, no duplicate");
		check.require(packet.stats.ribbonTriangles == 24, "13 points -> 24 triangles");
		check.require(packet.sprites.size() == 1, "core sprite present");
		if (packet.ribbonVertices.size() != 26 || packet.sprites.size() != 1)
		{
			check.end();
			return;
		}
		const Vec3 headMid = midpoint(packet.ribbonVertices[packet.ribbonVertices.size() - 2], packet.ribbonVertices.back());
		check.require(positionNear(headMid, anchor.position), "replaced point must sit at the anchor position");
		check.require(positionNear(spriteCenter(packet.sprites[0]), anchor.position), "core must sit at the anchor position");
		check.require(historyKept(exact, packet, 12), "the 12 kept samples (tick 0..11) must survive with their geometry");
		check.require(std::abs(packet.ribbonVertices[24].position[1] - exact.ribbonVertices[24].position[1]) > 0.01,
			"replaced tick 12 vertex must move with the anchor");
		check.require(near(packet.ribbonVertices[24].ageNormalized, exact.ribbonVertices[24].ageNormalized, 1e-6),
			"replaced point keeps the tick 12 age");
		int matches = 0;
		for (std::size_t i = 0; i + 1 < packet.ribbonVertices.size(); i += 2)
		{
			if (positionNear(midpoint(packet.ribbonVertices[i], packet.ribbonVertices[i + 1]), anchor.position, 1e-4))
			{
				++matches;
			}
		}
		check.require(matches == 1, "the anchor must replace exactly one point (no duplicate tick)");
		check.end();
	}

	// A different segment id must not bridge to the previous segment: the
	// lone anchor point forms no triangle, the old strip stays as it was.
	void caseSegmentChange(Checker& check)
	{
		check.begin("segment_change_no_bridge");
		TrailWorld fixture;
		if (!buildTrail(fixture, 24))
		{
			check.require(false, "fixture build failed");
			check.end();
			return;
		}
		const WorldSnapshot snapshot = fixture.world.snapshot();
		ViewPacket exact;
		if (!exactPacket(snapshot, exact))
		{
			check.require(false, "exact buildView failed");
			check.end();
			return;
		}
		SmoothAnchor anchor = anchorAt(fixture.id, 24.5, 2);
		anchor.position = pathAt(24.5) + Vec3(0.5, 0.3, 0.0);
		ViewInput view = makeView(snapshot.sessionGeneration, 100, 0);
		view.smoothAnchor = anchor;
		const Result<ViewPacket> built = buildView(snapshot, view);
		check.require(built.ok, "smooth buildView must succeed");
		if (!built.ok)
		{
			check.end();
			return;
		}
		const ViewPacket& packet = built.value;
		check.require(packet.valid, "packet must be valid");
		check.require(packet.ribbonVertices.size() == 50, "the lone new-segment anchor point must not add ribbon vertices");
		check.require(packet.stats.ribbonTriangles == 48, "no triangle may bridge the old segment and the anchor");
		check.require(packet.ribbonRanges.size() == 1, "only the old segment has a draw range");
		check.require(packet.stats.dropped == exact.stats.dropped + 1, "the lone anchor point is dropped as degenerate");
		check.require(packet.sprites.size() == 1, "core sprite present");
		if (packet.sprites.size() == 1)
		{
			check.require(positionNear(spriteCenter(packet.sprites[0]), anchor.position), "core still follows the anchor");
		}
		for (std::size_t i = 0; i < packet.ribbonVertices.size(); ++i)
		{
			if (!vertexNear(exact.ribbonVertices[i], packet.ribbonVertices[i], 1e-6))
			{
				check.require(false, "old segment vertex changed at index " + std::to_string(i));
				break;
			}
			const Vec3 position = vertexPosition(packet.ribbonVertices[i]);
			const double dx = position.x - anchor.position.x;
			const double dy = position.y - anchor.position.y;
			const double dz = position.z - anchor.position.z;
			if (std::sqrt(dx * dx + dy * dy + dz * dz) < 0.15)
			{
				check.require(false, "a vertex was emitted at the new-segment anchor position");
				break;
			}
		}
		check.end();
	}

	// First frame: an empty centerline leaves only the anchor point -> no
	// ribbon triangle, the core sprite still exists. A real first frame with
	// one sample must never connect back to the origin.
	void caseFirstFrame(Checker& check)
	{
		check.begin("first_frame_no_history");
		TrailWorld fixture;
		if (!buildTrail(fixture, 24))
		{
			check.require(false, "fixture build failed");
			check.end();
			return;
		}
		WorldSnapshot empty = fixture.world.snapshot();
		if (empty.effects.size() != 1)
		{
			check.require(false, "fixture must hold one effect");
			check.end();
			return;
		}
		empty.effects[0].centerline.clear();
		ViewInput view = makeView(empty.sessionGeneration, 100, 0);
		view.smoothAnchor = anchorAt(fixture.id, 24.5);
		const Result<ViewPacket> built = buildView(empty, view);
		check.require(built.ok, "empty-history buildView must succeed");
		if (built.ok)
		{
			const ViewPacket& packet = built.value;
			check.require(packet.valid, "core-only packet must still be valid");
			check.require(packet.ribbonVertices.empty() && packet.ribbonIndices.empty(), "a single anchor point must not emit a ribbon");
			check.require(packet.stats.ribbonTriangles == 0, "a single anchor point must not emit triangles");
			check.require(packet.stats.dropped >= 1, "the single point is dropped as degenerate");
			check.require(packet.sprites.size() == 1, "the core sprite must still exist");
			if (packet.sprites.size() == 1)
			{
				check.require(packet.sprites[0].primitive == static_cast<std::uint32_t>(SpritePrimitive::Core), "sprite must be the core");
				check.require(positionNear(spriteCenter(packet.sprites[0]), pathAt(24.5)), "core at the anchor");
			}
		}

		// Real first frame: spawn + step(0) -> one history sample at tick 0.
		TrailWorld first;
		if (!buildTrail(first, 0))
		{
			check.require(false, "first-frame fixture build failed");
			check.end();
			return;
		}
		const WorldSnapshot firstSnapshot = first.world.snapshot();
		check.require(firstSnapshot.tick == 0 && firstSnapshot.effects.size() == 1, "first frame snapshot");
		if (firstSnapshot.effects.size() == 1)
		{
			check.require(firstSnapshot.effects[0].centerline.size() == 1, "first frame holds one sample");
		}
		ViewInput firstView = makeView(firstSnapshot.sessionGeneration, 100, 0);
		firstView.smoothAnchor = anchorAt(first.id, 0.5);
		const Result<ViewPacket> firstBuilt = buildView(firstSnapshot, firstView);
		check.require(firstBuilt.ok, "first-frame buildView must succeed");
		if (firstBuilt.ok)
		{
			const ViewPacket& packet = firstBuilt.value;
			check.require(packet.valid, "first-frame packet must be valid");
			check.require(packet.ribbonVertices.size() == 4, "one sample + anchor head = 2 points");
			check.require(packet.stats.ribbonTriangles == 2, "2 points -> 2 triangles");
			check.require(packet.sprites.size() == 1, "core sprite present");
			if (packet.ribbonVertices.size() == 4)
			{
				const Vec3 headMid = midpoint(packet.ribbonVertices[2], packet.ribbonVertices[3]);
				check.require(positionNear(headMid, pathAt(0.5)), "first-frame head must be the anchor");
				for (const RibbonVertex& vertex : packet.ribbonVertices)
				{
					const double length = std::sqrt(vertex.position[0] * vertex.position[0] + vertex.position[1] * vertex.position[1]
						+ vertex.position[2] * vertex.position[2]);
					if (length < 0.1)
					{
						check.require(false, "first-frame ribbon must not connect to the origin");
						break;
					}
				}
			}
			if (packet.sprites.size() == 1)
			{
				check.require(positionNear(spriteCenter(packet.sprites[0]), pathAt(0.5)), "first-frame core at the anchor");
			}
		}
		check.end();
	}

	// End tick: the snapshot is draining (coreActive false), so even with an
	// active anchor no bright core may appear; the trail still follows u.
	void caseDrainingEndTick(Checker& check)
	{
		check.begin("draining_end_tick_no_core");
		TrailWorld fixture;
		if (!buildTrail(fixture, 24))
		{
			check.require(false, "fixture build failed");
			check.end();
			return;
		}
		const Result<void> stopped = fixture.world.stop(fixture.id, StopMode::Drain, StopReason::Completed);
		check.require(stopped.ok, "stop(Drain) must succeed");
		const WorldSnapshot snapshot = fixture.world.snapshot();
		check.require(snapshot.effects.size() == 1, "draining snapshot must hold one effect");
		if (snapshot.effects.size() != 1)
		{
			check.end();
			return;
		}
		check.require(!snapshot.effects[0].coreActive && snapshot.effects[0].draining, "draining snapshot must have no active core");
		check.require(snapshot.effects[0].centerline.size() == 25, "draining snapshot keeps the history");

		ViewPacket exact;
		if (exactPacket(snapshot, exact))
		{
			check.require(exact.sprites.empty(), "exact draining packet must have no core sprite");
		}
		ViewInput view = makeView(snapshot.sessionGeneration, 100, 0);
		view.smoothAnchor = anchorAt(fixture.id, 24.5);
		const Result<ViewPacket> built = buildView(snapshot, view);
		check.require(built.ok, "smooth buildView must succeed");
		if (built.ok)
		{
			const ViewPacket& packet = built.value;
			check.require(packet.valid, "draining packet must stay valid through the ribbon");
			check.require(packet.sprites.empty(), "no core sprite may appear while draining");
			check.require(packet.stats.spriteInstances == 0, "spriteInstances must be 0 while draining");
			check.require(packet.ribbonVertices.size() == 52, "draining trail still follows the anchor head");
			check.require(packet.stats.ribbonTriangles == 50, "draining trail still has 50 triangles");
			if (packet.ribbonVertices.size() == 52)
			{
				const Vec3 headMid = midpoint(packet.ribbonVertices[50], packet.ribbonVertices[51]);
				check.require(positionNear(headMid, pathAt(24.5)), "draining head must be the anchor");
			}
		}
		check.end();
	}

	// Two cameras of the same snapshot: each view carries its own anchor, the
	// build order does not matter and the snapshot is never modified.
	void caseTwoViews(Checker& check)
	{
		check.begin("two_views_independent");
		TrailWorld fixture;
		if (!buildTrail(fixture, 24))
		{
			check.require(false, "fixture build failed");
			check.end();
			return;
		}
		const WorldSnapshot snapshot = fixture.world.snapshot();
		const WorldSnapshot before = snapshot;
		ViewInput viewA = makeView(snapshot.sessionGeneration, 120, 0);
		ViewInput viewB = makeView(snapshot.sessionGeneration, 120, 1);
		viewB.view = glm::mat4(glm::lookAt(glm::dvec3(2.0, 1.2, 1.5), glm::dvec3(0.0, 0.3, -0.5), glm::dvec3(0.0, 1.0, 0.0)));
		viewB.projection = glm::mat4(glm::perspective(glm::radians(50.0), 16.0 / 9.0, 0.1, 100.0));
		viewB.cameraPosition = Vec3(2.0, 1.2, 1.5);
		viewB.cameraRight = Vec3(1.0, 0.0, 0.0);
		viewB.cameraUp = Vec3(0.0, 1.0, 0.0);
		viewA.smoothAnchor = anchorAt(fixture.id, 24.25);
		viewB.smoothAnchor = anchorAt(fixture.id, 24.75);
		const Result<ViewPacket> a1 = buildView(snapshot, viewA);
		const Result<ViewPacket> b1 = buildView(snapshot, viewB);
		const Result<ViewPacket> a2 = buildView(snapshot, viewA);
		const Result<ViewPacket> b2 = buildView(snapshot, viewB);
		check.require(a1.ok && b1.ok && a2.ok && b2.ok, "all builds must succeed");
		if (a1.ok && b1.ok && a2.ok && b2.ok)
		{
			check.require(a1.value.valid && b1.value.valid, "both views must be valid");
			check.require(packetEqual(a1.value, a2.value), "view A must be reproducible after view B");
			check.require(packetEqual(b1.value, b2.value), "view B must be reproducible after view A");
			check.require(a1.value.ribbonVertices.size() == 52 && b1.value.ribbonVertices.size() == 52, "both views carry the anchor head");
			check.require(a1.value.sprites.size() == 1 && b1.value.sprites.size() == 1, "both views carry the core sprite");
			if (a1.value.ribbonVertices.size() == 52 && b1.value.ribbonVertices.size() == 52)
			{
				const Vec3 headA = midpoint(a1.value.ribbonVertices[50], a1.value.ribbonVertices[51]);
				const Vec3 headB = midpoint(b1.value.ribbonVertices[50], b1.value.ribbonVertices[51]);
				check.require(positionNear(headA, pathAt(24.25)), "view A head must be anchor A");
				check.require(positionNear(headB, pathAt(24.75)), "view B head must be anchor B");
				check.require(!positionNear(headA, headB, 1e-3), "the two views must not share one anchor");
			}
			if (a1.value.sprites.size() == 1 && b1.value.sprites.size() == 1)
			{
				check.require(positionNear(spriteCenter(a1.value.sprites[0]), pathAt(24.25)), "view A core must be anchor A");
				check.require(positionNear(spriteCenter(b1.value.sprites[0]), pathAt(24.75)), "view B core must be anchor B");
			}
		}

		// A third view (same camera as A, anchor A) built after B must equal A;
		// a fourth view (same camera as A, anchor B) must carry anchor B.
		ViewInput viewC = makeView(snapshot.sessionGeneration, 120, 0);
		viewC.smoothAnchor = anchorAt(fixture.id, 24.25);
		const Result<ViewPacket> c1 = buildView(snapshot, viewC);
		check.require(c1.ok && c1.value.valid, "view C must build");
		if (c1.ok && a1.ok)
		{
			check.require(packetEqual(a1.value, c1.value), "view C (anchor A, same camera) must equal view A");
		}
		ViewInput viewD = makeView(snapshot.sessionGeneration, 120, 2);
		viewD.smoothAnchor = anchorAt(fixture.id, 24.75);
		const Result<ViewPacket> d1 = buildView(snapshot, viewD);
		check.require(d1.ok && d1.value.valid, "view D must build");
		if (d1.ok && d1.value.ribbonVertices.size() == 52)
		{
			const Vec3 headD = midpoint(d1.value.ribbonVertices[50], d1.value.ribbonVertices[51]);
			check.require(positionNear(headD, pathAt(24.75)), "view D head must be anchor B");
			const Result<ViewPacket> a3 = buildView(snapshot, viewA);
			check.require(a3.ok && packetEqual(a1.value, a3.value), "view A must be unchanged after view D");
		}

		// The snapshot must be untouched by the anchored builds.
		check.require(snapshot.tick == before.tick && snapshot.effects.size() == before.effects.size(), "snapshot header unchanged");
		if (snapshot.effects.size() == 1 && before.effects.size() == 1)
		{
			const EffectSnapshot& after = snapshot.effects[0];
			const EffectSnapshot& prior = before.effects[0];
			bool same = after.centerline.size() == prior.centerline.size();
			for (std::size_t i = 0; same && i < after.centerline.size(); ++i)
			{
				same = after.centerline[i].tick == prior.centerline[i].tick
					&& after.centerline[i].segmentId == prior.centerline[i].segmentId
					&& after.centerline[i].position == prior.centerline[i].position;
			}
			check.require(same, "snapshot centerline must be unchanged");
			check.require(after.corePosition == prior.corePosition, "snapshot core position must be unchanged");
			check.require(after.coreActive == prior.coreActive && after.draining == prior.draining, "snapshot core flags unchanged");
			check.require(after.particles.size() == prior.particles.size(), "snapshot particles unchanged");
		}
		check.end();
	}

	// Existing behaviour with an active anchor: zero viewport, non-finite
	// matrix, stale generation and an anchor for another effect.
	void caseRegression(Checker& check)
	{
		check.begin("regression_zero_viewport_and_errors");
		TrailWorld fixture;
		if (!buildTrail(fixture, 24))
		{
			check.require(false, "fixture build failed");
			check.end();
			return;
		}
		const WorldSnapshot snapshot = fixture.world.snapshot();
		ViewPacket exact;
		if (!exactPacket(snapshot, exact))
		{
			check.require(false, "exact buildView failed");
			check.end();
			return;
		}

		ViewInput zero = makeView(snapshot.sessionGeneration, 100, 0);
		zero.viewportWidth = 0;
		zero.smoothAnchor = anchorAt(fixture.id, 24.5);
		const Result<ViewPacket> zeroBuilt = buildView(snapshot, zero);
		check.require(zeroBuilt.ok, "zero viewport must still succeed");
		if (zeroBuilt.ok)
		{
			check.require(!zeroBuilt.value.valid, "zero viewport packet must be invalid");
			check.require(zeroBuilt.value.ribbonVertices.empty() && zeroBuilt.value.ribbonIndices.empty()
				&& zeroBuilt.value.sprites.empty(), "zero viewport packet must be empty");
		}

		ViewInput bad = makeView(snapshot.sessionGeneration, 100, 0);
		bad.view[0][0] = std::numeric_limits<float>::quiet_NaN();
		bad.smoothAnchor = anchorAt(fixture.id, 24.5);
		const Result<ViewPacket> badBuilt = buildView(snapshot, bad);
		check.require(!badBuilt.ok && badBuilt.error.code == ErrorCode::InvalidField, "non-finite matrix must be InvalidField");

		ViewInput stale = makeView(snapshot.sessionGeneration + 1, 100, 0);
		stale.smoothAnchor = anchorAt(fixture.id, 24.5);
		const Result<ViewPacket> staleBuilt = buildView(snapshot, stale);
		check.require(!staleBuilt.ok && staleBuilt.error.code == ErrorCode::StalePacket, "wrong generation must be StalePacket");

		ViewInput other = makeView(snapshot.sessionGeneration, 100, 0);
		other.smoothAnchor = anchorAt(fixture.id, 24.5);
		other.smoothAnchor.effectId = EffectId{ snapshot.sessionGeneration, fixture.id.slot + 1u, 1u };
		const Result<ViewPacket> otherBuilt = buildView(snapshot, other);
		check.require(otherBuilt.ok && packetEqual(exact, otherBuilt.value), "an anchor for another effect must not change the packet");
		check.end();
	}
}

int main()
{
	Checker check;
	caseExactBaseline(check);
	caseIntegerAnchor(check);
	caseInactiveAnchor(check);
	caseFractionalHead(check);
	caseBetweenHistory(check);
	caseSameTimeReplace(check);
	caseSegmentChange(check);
	caseFirstFrame(check);
	caseDrainingEndTick(check);
	caseTwoViews(check);
	caseRegression(check);
	std::cout << "VfxSmooth summary: cases=" << (check.passed() + check.failed()) << " passed=" << check.passed()
		<< " failed=" << check.failed() << "\n";
	if (check.failed() == 0)
	{
		std::cout << "VfxSmooth tests passed\n";
		return 0;
	}
	std::cout << "VfxSmooth tests failed\n";
	return 1;
}
