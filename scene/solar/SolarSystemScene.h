#pragma once

#include <memory>
#include <string>
#include <vector>

#include "../../third_party/glm/glm.hpp"

class Camera;
namespace GLframework { class Object; }

namespace GLframework
{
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
		int meshCount{ 0 };
		float simulationTimeSeconds{ 0.0f };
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
	void updateSolarSystem(SolarSystemBuildResult& build, float deltaSeconds);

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

