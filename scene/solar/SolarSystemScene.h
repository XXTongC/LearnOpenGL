#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "../../third_party/glm/glm.hpp"

class Camera;
namespace GLframework { class Object; }
class Camera;

namespace GLframework
{
	class InstancedMesh;
	class Material;
	class Mesh;
	class Renderer;
	class Scene;
}

namespace GL_SOLAR
{
	// One planet entry of the compressed solar-system table (see
	// C:\Users\asus\Desktop\works\Render\docs\02-design.md, section 9).
	struct SolarSystemBody
	{
		std::string name;
		float orbitRadius{ 0.0f };
		float orbitAngleRadians{ 0.0f };
		float displayRadius{ 1.0f };
		// Orbital and spin motion. Periods are visual (see the design doc):
		// one Earth year is kEarthYearSeconds and the other periods follow
		// Kepler's third law on the compressed radii.
		float orbitPeriodSeconds{ 60.0f };
		float spinRadiansPerSecond{ 0.0f };
		float spinPhaseRadians{ 0.0f };
		// Realistic pole orientation: the spin axis is the planet's IAU pole
		// projected into the ecliptic frame (tilt from +Y, azimuth around Y).
		float tiltDegrees{ 0.0f };
		float poleAzimuthDegrees{ 0.0f };
		std::string dayTexture;
		std::string nightTexture;
		// Pivot node: carries the pole azimuth (Y) while the children carry
		// the axial tilt (X) and the spin (Y), so the pole stays fixed in
		// inertial space instead of wobbling with the spin.
		std::shared_ptr<GLframework::Object> pivot{ nullptr };
		std::shared_ptr<GLframework::Mesh> daySphere{ nullptr };
		// Only the Earth carries a night texture, so it is the only body that
		// builds a PBRCelestialMaterial.
		glm::vec3 position{ 0.0f };
	};

	// Layout switch for ISS-009: the default build uses the compressed demo
	// table (orbits 10-90), while the real-scale build uses the design-doc
	// formulas R = 40 * aAU^0.75 and r = 1.2 * sqrt(rEarth), which is an honest
	// scale but leaves the planets only a few pixels wide in the overview.
	struct SolarSystemBuildOptions
	{
		bool realScale{ false };
		// Asteroid belt used as a multi-mesh stress case. The belt sits just
		// outside the outermost orbit and reuses three irregular sphere
		// geometries, so its cost is per-object draws rather than vertex data.
		bool beltEnabled{ false };
		// One density unit is roughly 1200 rocks (clamped to 6000).
		float beltDensity{ 1.0f };
		// Belt placement relative to the outermost orbit radius.
		float beltRadiusFactor{ 1.16f };
		float beltWidthFactor{ 0.10f };
		unsigned int beltSeed{ 1337u };
		// Off by default: thousands of shadow casters would dominate the
		// frame, which is a different experiment from the draw-call stress.
		bool beltCastShadows{ false };
		// Rock radius as a fraction of the outermost orbit radius.
		float beltSizeFactor{ 0.008f };
	};

	struct SolarSystemBuildResult
	{
		std::shared_ptr<GLframework::Mesh> sun{ nullptr };
		// Sky sphere carrying the star field texture; drawn from the inside.
		std::shared_ptr<GLframework::Mesh> starfield{ nullptr };
		// Saturn's rings: a flat annulus with the ring alpha strip texture.
		std::shared_ptr<GLframework::Mesh> saturnRing{ nullptr };
		// Earth's moon, orbiting inside the Earth orbit.
		std::shared_ptr<GLframework::Mesh> moon{ nullptr };
		// Faint annulus per planet marking its orbit.
		std::vector<std::shared_ptr<GLframework::Mesh>> orbitLines{};
		// Shared material of the orbit markers, faded by the camera driver.
		std::shared_ptr<GLframework::Material> orbitMaterial{ nullptr };
		// World-space radius of the sun mesh, used to frame it when focused.
		float sunRadius{ 8.0f };
		std::vector<SolarSystemBody> planets{};
		// Asteroid belt rendered as three instanced meshes (one per rock
		// variant): a single draw call per variant replaces thousands of
		// per-object submissions. The parallel arrays mirror each instance's
		// placement and spin so the update loop can rebuild the matrix buffer
		// without keeping a full Object per rock.
		struct AsteroidInstanceGroup
		{
			std::shared_ptr<GLframework::InstancedMesh> mesh{};
			std::vector<glm::vec3> positions{};
			std::vector<float> sizes{};
			std::vector<float> tiltX{};
			std::vector<float> tiltZ{};
			std::vector<float> spinBase{};
			std::vector<float> spinRate{};
			// Per-instance world bounding spheres (xyz centre, w radius); the
			// full matrix list is filled for unbounded views or shared shadow casters and the
			// compacted visible list holds the matrices actually uploaded after
			// the frustum test (ascending stable index order). The 3rd-party
			// verification reads `visibleMatrices`/`beltVisibleInstances`.
			std::vector<glm::vec4> bounds{};
			std::vector<glm::mat4> matrices{};
			std::vector<glm::mat4> visibleMatrices{};
			// M4 prepared state: the pure-CPU half (prepareSolarBeltInstances)
			// writes these and NEVER touches GL; the explicit upload half
			// (uploadSolarBeltInstances) consumes them. preparedCompacted says
			// the prepared list lives in visibleMatrices, otherwise it lives in
			// matrices (full stream: shadow casters / unknown visibility).
			std::vector<std::uint32_t> preparedStableIndices{};
			std::uint32_t preparedTested{ 0 };
			std::uint32_t preparedCulled{ 0 };
			bool preparedCompacted{ false };
			bool preparedFullStream{ false };
			bool prepared{ false };
		};
		std::vector<AsteroidInstanceGroup> asteroidGroups{};
		// Uploaded instances, including offscreen casters when shadows share the stream.
		int beltVisibleInstances{ 0 };
		int asteroidCount{ 0 };
		float beltInnerRadius{ 0.0f };
		float beltOuterRadius{ 0.0f };
		int meshCount{ 0 };
		float simulationTimeSeconds{ 0.0f };
		// Verification captures must be bit-identical across runs, so when
		// deterministicTime is set every animated value is derived from an
		// exact frame-indexed time instead of accumulating real deltas
		// (which differ by one tick when startup frame counts vary).
		bool deterministicTime{ false };
		float deterministicTimeSeconds{ 0.0f };
		// Layout that produced this build, plus the derived numbers the runtime
		// needs to frame it (overview distance) and animate it (Earth orbit and
		// moon orbit are not constants across layouts).
		bool realScale{ false };
		float overviewDistance{ 111.0f };
		float earthOrbitRadius{ 23.0f };
		float moonOrbitRadius{ 3.6f };
		// Live animation controls, driven from the runtime tweak panel.
		// timeScale multiplies every orbital and spin rate; orbitRadiusScale
		// multiplies every orbit radius; orbitSpacing stretches/compresses the
		// ratio between planets around Earth (spacing == 1 keeps the table).
		// All three default to 1 so the verification captures stay unchanged.
		float timeScale{ 1.0f };
		float orbitRadiusScale{ 1.0f };
		float orbitSpacing{ 1.0f };
	};

	// Builds the whole solar system into |scene| using |renderer|'s shaders.
	// The caller is expected to replace the off-screen scene with an empty
	// Scene first; this function only adds children.
	SolarSystemBuildResult buildSolarSystem(
		GLframework::Renderer& renderer,
		GLframework::Scene& scene,
		SolarSystemBuildOptions options = {}
	);

	// Advances the orbital and spin animation by |deltaSeconds|. Called once
	// per frame before rendering so the verification captures stay
	// deterministic (fixed 1/60 s delta).
	// A tracking camera needs the new body pose before instance visibility.
	void advanceSolarBodies(SolarSystemBuildResult& build, float deltaSeconds);
	// M2 derived clock: evaluates the solar system at an absolute world time
	// that was already scaled by the frame clock (10-time-and-solar §10.2).
	// The world time is assigned, never accumulated, and timeScale is not
	// applied a second time. deterministicTime is cleared so the next
	// advanceSolarBodies() keeps accumulating from this world time.
	void setSolarWorldTime(SolarSystemBuildResult& build, double worldTime);
	// M4: pure-CPU half of the old prepareSolarBelt. Decides the visited stable
	// instance indices and builds their matrices for every belt group without
	// any GL call, filling each group's prepared list and
	// build.beltVisibleInstances. Optional verification output records the
	// stable (group, source index) of each prepared matrix.
	void prepareSolarBeltInstances(SolarSystemBuildResult& build, const Camera* camera,
		std::vector<std::vector<std::size_t>>* submittedSourceIds = nullptr);
	// M4: explicit device-upload half. Uploads each prepared group's list in
	// one call through InstancedMesh::uploadVisibleMatricesDirect (an empty
	// list is an explicit zero upload that clears the previous prefix).
	void uploadSolarBeltInstances(SolarSystemBuildResult& build);
	// Kept for existing callers: prepareSolarBeltInstances + uploadSolarBeltInstances.
	// Optional verification output records the stable (group, source index)
	// corresponding to each uploaded matrix. Normal rendering leaves it null.
	void prepareSolarBelt(SolarSystemBuildResult& build, const Camera* camera,
		std::vector<std::vector<std::size_t>>* submittedSourceIds = nullptr);
	void updateSolarSystem(
			SolarSystemBuildResult& build,
			float deltaSeconds,
			const Camera* camera = nullptr
		);

	// Overview camera: whole system visible. The distance comes from the build
	// (the real-scale layout needs a much wider framing than the demo table).
	void placeOverviewCamera(Camera& camera, float distance = 111.0f);
	// Close-up camera: Earth fills a good part of the frame with the
	// terminator clearly visible.
	void placeEarthFocusCamera(Camera& camera);
	// Close-up camera for Jupiter, used to check that the bright side of a
	// planet in a different orbital position still faces the sun.
	void placeJupiterFocusCamera(Camera& camera);
	// Close-up camera for Saturn that shows the rings at an angle.
	void placeSaturnFocusCamera(Camera& camera);

	std::string formatSolarSystemStats(const SolarSystemBuildResult& build);
}
