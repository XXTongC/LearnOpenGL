#include "SolarSystemScene.h"

#include "camera/camera.h"
#include "renderer/VisibilityView.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <memory>
#include <random>
#include <sstream>
#include <string>

#include "../../camera/camera.h"
#include "../../framework/object.h"
#include "../../framework/geometry.h"
#include "../../framework/scene.h"
#include "../../mesh/instancedMesh.h"
#include "../../framework/texture.h"
#include "../../materials/MaterialTypes.h"
#include "../../materials/atmosphereMaterial.h"
#include "../../materials/pbrMaterial/PBRCelestialMaterial.h"
#include "../../materials/pbrMaterial/PBRMaterial.h"
#include "../../materials/unlitTexturedMaterial.h"
#include "../../mesh/mesh.h"
#include "../../renderer/scene/InstancePreparation.h"
#include "../../renderer/renderer.h"

namespace
{
	constexpr float kSunRadius = 8.0f;
	constexpr float kEarthOrbitRadius = 23.0f;
	constexpr float kEarthDisplayRadius = 2.2f;
	constexpr float kEarthYearSeconds = 60.0f;
	// Real-scale layout (ISS-009): orbit R = 40 * aAU^0.75, body radius
	// r = 1.2 * sqrt(rEarth), sun radius 12. Same formulas as design doc §9.
	constexpr float kRealOrbitScale = 40.0f;
	constexpr float kRealRadiusScale = 1.2f;
	constexpr float kRealSunRadius = 12.0f;
	constexpr float kRealEarthOrbitRadius = 40.0f;
	// Real-scale Earth-moon pair: moon orbit in units and moon radius.
	constexpr float kRealMoonOrbitRadius = 3.0f;
	constexpr float kRealMoonRadius = 0.63f;
	// Earth blends its day albedo with a city-lights map inside the celestial
	// shader, so a single sphere replaces the old two-sphere hack. See
	// docs/02-design.md section 3.4.
	// Star sphere lives well inside the far plane (6000) but far beyond every
	// planet, so it always reads as background.
	constexpr float kStarfieldRadius = 1200.0f;
	// Saturn's rings: inner/outer radius relative to the planet radius.
	constexpr float kSaturnRingInnerRatio = 1.2f;
	constexpr float kSaturnRingOuterRatio = 2.25f;
	// Realistic pole orientation per body, derived from the IAU north pole
	// (right ascension / declination) projected into the ecliptic frame:
	//   tilt = angle between the pole and the ecliptic +Y axis;
	//   azimuth = atan2(pole.x, pole.z) in the XZ ecliptic plane.
	// Computed values: Earth 23.44 deg toward ecliptic longitude 90, Saturn
	// 28.05 deg toward longitude ~80, Uranus 82.28 deg so the planet lies on
	// its side, Venus flipped (retrograde).
	struct PoleOrientation
	{
		const char* name;
		float tiltDegrees;
		float azimuthDegrees;
	};

	PoleOrientation poleOrientationFor(const std::string& name)
	{
		static const PoleOrientation kPoles[] = {
			{ "Mercury", 7.03f, 131.74f },
			{ "Venus", 177.40f, 239.81f },
			{ "Earth", 23.44f, 0.00f },
			{ "Mars", 26.71f, 97.09f },
			{ "Jupiter", 2.21f, -157.81f },
			{ "Saturn", 28.05f, 10.47f },
			{ "Uranus", 82.28f, -167.65f },
			{ "Neptune", 28.03f, 130.76f },
		};
		for (const auto& pole : kPoles)
		{
			if (name == pole.name)
			{
				return pole;
			}
		}
		return { "", 0.0f, 0.0f };
	}
	// Moon: display radius, orbit radius around Earth and a short visual period.
	constexpr float kMoonRadius = 0.55f;
	constexpr float kMoonOrbitRadius = 3.6f;
	constexpr float kMoonOrbitPeriodSeconds = 6.0f;
	// Star field drift: a very slow yaw so the sky feels alive without
	// distracting from the planets (degrees per second).
	constexpr float kStarfieldDriftDegreesPerSecond = 0.25f;

	std::shared_ptr<GLframework::Texture> makeSolidTexture(unsigned char r, unsigned char g, unsigned char b, unsigned char a)
	{
		return GLframework::Texture::createSolidTexture(r, g, b, a);
	}

	struct BodyTableEntry
	{
		const char* name;
		float orbitRadius;      // compressed demo layout
		float orbitAngleDegrees;
		float displayRadius;    // compressed demo layout
		float aAU;              // real semimajor axis, used by the real layout
		float radiusEarth;      // real radius in Earth radii
		float spinPeriodSeconds;
		const char* dayTexture;
		const char* nightTexture;
	};

	// Compressed, non-physical layout: orbit radius follows a^0.75 on visual
	// units, display radius follows sqrt(rEarth). Angles spread the planets so
	// the overview is readable at t = 0. The aAU/radiusEarth columns feed the
	// real-scale layout: R = 40 * aAU^0.75, r = 1.2 * sqrt(rEarth).
	const BodyTableEntry kBodyTable[] = {
		{ "Mercury", 10.0f, 20.0f, 1.2f, 0.39f, 0.383f, 20.0f, "Texture/solar system/2k_mercury.jpg", "" },
		{ "Venus", 16.0f, 110.0f, 2.0f, 0.72f, 0.949f, 30.0f, "Texture/solar system/2k_venus_surface.jpg", "" },
		{ "Earth", kEarthOrbitRadius, 200.0f, kEarthDisplayRadius, 1.00f, 1.000f, 4.0f, "Texture/solar system/2k_earth_daymap.jpg", "Texture/solar system/2k_earth_nightmap.jpg" },
		{ "Mars", 30.0f, 300.0f, 1.4f, 1.52f, 0.532f, 5.0f, "Texture/solar system/2k_mars.jpg", "" },
		{ "Jupiter", 45.0f, 45.0f, 5.0f, 5.20f, 11.21f, 2.0f, "Texture/solar system/2k_jupiter.jpg", "" },
		{ "Saturn", 60.0f, 160.0f, 4.5f, 9.58f, 9.45f, 3.0f, "Texture/solar system/2k_saturn.jpg", "" },
		{ "Uranus", 75.0f, 250.0f, 3.0f, 19.20f, 4.01f, 8.0f, "Texture/solar system/2k_uranus.jpg", "" },
		{ "Neptune", 90.0f, 330.0f, 3.0f, 30.10f, 3.88f, 9.0f, "Texture/solar system/2k_neptune.jpg", "" },
	};

	float realOrbitRadius(float aAU)
	{
		return kRealOrbitScale * std::pow(aAU, 0.75f);
	}

	float realDisplayRadius(float radiusEarth)
	{
		return kRealRadiusScale * std::sqrt(radiusEarth);
	}

	constexpr int kSphereSectors = 64;
	constexpr int kSphereStacks = 32;

	std::shared_ptr<GLframework::PBRMaterial> makePlanetMaterial(
		const std::shared_ptr<GLframework::Texture>& albedoTexture,
		float roughness
	)
	{
		auto material = std::make_shared<GLframework::PBRMaterial>();
		material->setAlbedoMap(albedoTexture);
		material->setMetallic(0.0f);
		material->setRoughness(roughness);
		return material;
	}

	std::shared_ptr<GLframework::UnlitTexturedMaterial> makeUnlitMaterial(
		const std::shared_ptr<GLframework::Texture>& diffuse,
		float intensity
	)
	{
		auto material = std::make_shared<GLframework::UnlitTexturedMaterial>();
		material->setDiffuseTexture(diffuse);
		material->setIntensity(intensity);
		return material;
	}

	glm::vec3 orbitPosition(float radius, float angleRadians)
	{
		return { std::cos(angleRadians) * radius, 0.0f, std::sin(angleRadians) * radius };
	}

	// M4: beltRockMatrix moved to GL_RUNTIME::instanceMatrix/instanceMatrixAt
	// (renderer/scene/InstancePreparation.h). The matrix construction is
	// bit-identical; the belt path no longer keeps a private copy.

	// Kepler's third law on the layout radii: T = T_earth * (r / r_earth)^1.5.
	float orbitPeriodSeconds(float orbitRadius, float earthOrbitRadius)
	{
		const float ratio = orbitRadius / earthOrbitRadius;
		return kEarthYearSeconds * std::pow(ratio, 1.5f);
	}

	// Live orbit radius: a global multiplier plus a spacing exponent that
	// stretches or compresses the gaps between planets while keeping Earth at
	// its table radius (ratio == 1). Both controls default to 1, so the
	// verification builds use the table values unchanged.
	float scaledOrbitRadius(const GL_SOLAR::SolarSystemBuildResult& build, float baseRadius)
	{
		const float ratio = baseRadius / build.earthOrbitRadius;
		return baseRadius
			* build.orbitRadiusScale
			* std::pow(ratio, build.orbitSpacing - 1.0f);
	}

	void aimCameraAt(Camera& camera, const glm::vec3& position, const glm::vec3& target)
	{
		const glm::vec3 front = glm::normalize(target - position);
		const glm::vec3 worldUp{ 0.0f, 1.0f, 0.0f };
		const glm::vec3 right = glm::normalize(glm::cross(front, worldUp));
		camera.mPosition = position;
		camera.mRight = right;
		camera.mUp = glm::normalize(glm::cross(right, front));
	}

	// Camera framing helper shared by the planet close-ups: the eye sits just
	// off the sun side of the planet, mostly perpendicular to the planet-sun
	// line so the terminator crosses the visible disc.
	glm::vec3 planetFocusEye(const glm::vec3& center, float distance, float sunSideBias)
	{
		const glm::vec3 towardSun = glm::normalize(-center);
		const glm::vec3 tangent{ -towardSun.z, 0.0f, towardSun.x };
		return center
			+ towardSun * sunSideBias
			+ tangent * distance
			+ glm::vec3{ 0.0f, distance * 0.25f, 0.0f };
	}
}

namespace GL_SOLAR
{
	SolarSystemBuildResult buildSolarSystem(
		GLframework::Renderer& renderer,
		GLframework::Scene& scene,
		SolarSystemBuildOptions options
	)
	{
		SolarSystemBuildResult result{};
		result.realScale = options.realScale;
		result.earthOrbitRadius = options.realScale
			? kRealEarthOrbitRadius
			: kEarthOrbitRadius;
		result.moonOrbitRadius = options.realScale
			? kRealMoonOrbitRadius
			: kMoonOrbitRadius;
		const float sunRadius = options.realScale ? kRealSunRadius : kSunRadius;

		{
			auto skyMaterial = makeUnlitMaterial(
				GLframework::Texture::createTexture("Texture/solar system/8k_stars_milky_way.jpg", 0),
				1.6f
			);
			// Seen from the inside: keep the back faces and skip depth writes so
			// the sphere never occludes real geometry.
			skyMaterial->setFaceCullingState(true);
			skyMaterial->setCullFace(GL_BACK);
			skyMaterial->setDepthWrite(false);

			auto skyGeometry = GLframework::Geometry::createSphere(
				renderer.getShader(GLframework::MaterialType::UnlitTexturedMaterial),
				kStarfieldRadius,
				32,
				16
			);
			auto sky = std::make_shared<GLframework::Mesh>(skyGeometry, skyMaterial);
			sky->setName("Starfield");
			scene.addChild(sky);
			result.starfield = sky;
			++result.meshCount;
		}

		{
			auto sunMaterial = makeUnlitMaterial(
				GLframework::Texture::createTexture("Texture/solar system/2k_sun.jpg", 0),
				1.35f
			);
			auto sunGeometry = GLframework::Geometry::createSphere(
				renderer.getShader(GLframework::MaterialType::UnlitTexturedMaterial),
				sunRadius,
				kSphereSectors,
				kSphereStacks
			);
			auto sun = std::make_shared<GLframework::Mesh>(sunGeometry, sunMaterial);
			sun->setName("Sun");
			// Celestial bodies never cast shadows on each other: the real Sun is an
			// extended source whose penumbra erases them at planetary distances, and a
			// point-light approximation would otherwise paint huge diverging umbras on
			// the belt. Rings still cast (see below).
			sun->setCastShadow(false);
			scene.addChild(sun);
			result.sun = sun;
			result.sunRadius = sunRadius;
			++result.meshCount;
		}

		for (const auto& entry : kBodyTable)
		{
			const float orbitRadius = options.realScale
				? realOrbitRadius(entry.aAU)
				: entry.orbitRadius;
			const float displayRadius = options.realScale
				? realDisplayRadius(entry.radiusEarth)
				: entry.displayRadius;

			SolarSystemBody body{};
			body.name = entry.name;
			body.orbitRadius = orbitRadius;
			body.orbitAngleRadians = glm::radians(entry.orbitAngleDegrees);
			body.displayRadius = displayRadius;
			body.orbitPeriodSeconds = orbitPeriodSeconds(orbitRadius, result.earthOrbitRadius);
			body.spinRadiansPerSecond = 2.0f * glm::pi<float>() / entry.spinPeriodSeconds;
			body.dayTexture = entry.dayTexture;
			body.nightTexture = entry.nightTexture;
			body.position = orbitPosition(body.orbitRadius, body.orbitAngleRadians);

			const bool isEarth = std::string(entry.name) == "Earth";
			auto dayGeometry = GLframework::Geometry::createSphere(
				renderer.getShader(
					isEarth
						? GLframework::MaterialType::PBRCelestialMaterial
						: GLframework::MaterialType::PBRMaterial
				),
				body.displayRadius,
				kSphereSectors,
				kSphereStacks
			);
			std::shared_ptr<GLframework::Material> dayMaterial = nullptr;
			if (isEarth)
			{
				// One PBR sphere carries both maps: the shader cross-fades day
				// and night by N.L, so there is no coincident-surface seam at
				// the terminator (ADR-002), and the day side gets the full PBR
				// lighting (point-light sun, specular response) instead of the
				// old flat Lambert model.
				auto celestialMaterial = std::make_shared<GLframework::PBRCelestialMaterial>();
				celestialMaterial->setAlbedoMap(GLframework::Texture::createTexture(entry.dayTexture, 0));
				celestialMaterial->setMetallic(0.0f);
				celestialMaterial->setRoughness(0.92f);
				celestialMaterial->setNightMap(GLframework::Texture::createTexture(entry.nightTexture, 1));
				celestialMaterial->setSunPosition(glm::vec3{ 0.0f });
				celestialMaterial->setNightIntensity(2.4f);
				celestialMaterial->setNightAmbient(0.015f);
				celestialMaterial->setTerminatorRange(-0.05f, 0.06f);
				dayMaterial = celestialMaterial;
			}
			else
			{
				dayMaterial = makePlanetMaterial(
					GLframework::Texture::createTexture(entry.dayTexture, 0),
					0.95f
				);
			}
			const PoleOrientation pole = poleOrientationFor(entry.name);
			body.tiltDegrees = pole.tiltDegrees;
			body.poleAzimuthDegrees = pole.azimuthDegrees;
			auto pivot = std::make_shared<GLframework::Object>(
				body.position, 0.0f, pole.azimuthDegrees, 0.0f, glm::vec3{ 1.0f }
			);
			pivot->setName(std::string(entry.name) + " Pivot");
			scene.addChild(pivot);
			body.pivot = pivot;

			body.daySphere = std::make_shared<GLframework::Mesh>(dayGeometry, dayMaterial);
			body.daySphere->setName(std::string(entry.name) + " Day");
			body.daySphere->setAngleX(pole.tiltDegrees);
			pivot->addChild(body.daySphere);
			body.daySphere->setCastShadow(false);
			++result.meshCount;

			if (std::string(entry.name) == "Saturn")
			{
				auto ringMaterial = makeUnlitMaterial(
					GLframework::Texture::createTexture("Texture/solar system/2k_saturn_ring_alpha.png", 0),
					0.85f
				);
				// The ring is a flat annulus seen from both sides: blend the
				// strip alpha, do not write depth (so it never fights with the
				// planet) and keep both faces.
				ringMaterial->setColorBlendState(true);
				ringMaterial->setDepthWrite(false);
				ringMaterial->setFaceCullingState(false);
				auto ringGeometry = GLframework::Geometry::createRing(
					renderer.getShader(GLframework::MaterialType::UnlitTexturedMaterial),
					body.displayRadius * kSaturnRingInnerRatio,
					body.displayRadius * kSaturnRingOuterRatio,
					192
				);
				auto ring = std::make_shared<GLframework::Mesh>(ringGeometry, ringMaterial);
				ring->setName("Saturn Ring");
				ring->setAngleX(pole.tiltDegrees);
				pivot->addChild(ring);
				result.saturnRing = ring;
				++result.meshCount;
			}

			if (std::string(entry.name) == "Earth")
			{
				// Atmospheric rim: a slightly larger shell rendered with inner
				// faces, additive blending and no depth writes. Everything the
				// planet covers fails the depth test, so only the halo outside
				// the silhouette survives.
				auto atmosphereMaterial = std::make_shared<GLframework::AtmosphereMaterial>();
				atmosphereMaterial->setColor(glm::vec3{ 0.25f, 0.50f, 1.0f });
				atmosphereMaterial->setIntensity(1.0f);
				atmosphereMaterial->setSunPosition(glm::vec3{ 0.0f });
				atmosphereMaterial->setRadii(body.displayRadius, body.displayRadius * 2.0f);
				atmosphereMaterial->setScaleHeight(body.displayRadius * 0.12f);
				auto atmosphereGeometry = GLframework::Geometry::createSphere(
					renderer.getShader(GLframework::MaterialType::AtmosphereMaterial),
					body.displayRadius * 2.0f,
					kSphereSectors,
					kSphereStacks
				);
				auto atmosphere = std::make_shared<GLframework::Mesh>(atmosphereGeometry, atmosphereMaterial);
				atmosphere->setName("Earth Atmosphere");
				pivot->addChild(atmosphere);
				++result.meshCount;
			}

			result.planets.push_back(body);
		}

		// Orbit guide lines: one thin blue torus per planet so the path reads
		// as a three-dimensional line from every viewpoint instead of a flat
		// band that disappears edge-on.
		auto orbitTexture = makeSolidTexture(30, 90, 255, 255);
		auto orbitMaterial = makeUnlitMaterial(orbitTexture, 1.0f);
		orbitMaterial->setOpacity(0.9f);
		orbitMaterial->setColorBlendState(true);
		orbitMaterial->setDepthWrite(false);
		orbitMaterial->setFaceCullingState(false);
		result.orbitMaterial = orbitMaterial;
		// One ring per planet, sized from the layout radius (real or compressed)
		// so the markers line up with the planets in both modes.
		for (std::size_t index = 0; index < std::size(kBodyTable); ++index)
		{
			const float baseRadius = result.planets[index].orbitRadius;
			// The compressed layout keeps its tuned 0.22 tube; the real layout
			// scales the thickness with the orbit so it stays visible.
			const float tubeRadius = options.realScale
				? std::max(0.08f, baseRadius * 0.008f)
				: 0.22f;
			auto orbitGeometry = GLframework::Geometry::createTorus(
				renderer.getShader(GLframework::MaterialType::UnlitTexturedMaterial),
				baseRadius,
				tubeRadius,
				320,
				5
			);
			auto orbitLine = std::make_shared<GLframework::Mesh>(orbitGeometry, orbitMaterial);
			orbitLine->setName(std::string(kBodyTable[index].name) + " Orbit");
			scene.addChild(orbitLine);
			result.orbitLines.push_back(orbitLine);
			++result.meshCount;
		}

		// Earth's moon.
		if (result.planets.size() > 2)
		{
			auto moonMaterial = makePlanetMaterial(
				GLframework::Texture::createTexture("Texture/solar system/moon1k.jpg", 0),
				0.95f
			);
			auto moonGeometry = GLframework::Geometry::createSphere(
				renderer.getShader(GLframework::MaterialType::PBRMaterial),
				options.realScale ? kRealMoonRadius : kMoonRadius,
				32,
				16
			);
			auto moon = std::make_shared<GLframework::Mesh>(moonGeometry, moonMaterial);
			moon->setName("Moon");
			const SolarSystemBody& earth = result.planets[2];
			moon->setPosition(earth.position + glm::vec3{ result.moonOrbitRadius, 0.0f, 0.0f });
			scene.addChild(moon);
		moon->setCastShadow(false);
			result.moon = moon;
			++result.meshCount;
		}

		// Asteroid belt: a ring of boulders just outside the outermost orbit.
		// Only three shared irregular geometries and three materials are built,
		// so the cost measured at high density is the per-object draw path.
		if (options.beltEnabled && options.beltDensity > 0.0f && !result.planets.empty())
		{
			float outermost = 0.0f;
			for (const auto& body : result.planets)
			{
				outermost = std::max(outermost, scaledOrbitRadius(result, body.orbitRadius));
			}

			const float innerRadius = outermost * options.beltRadiusFactor;
			const float outerRadius = innerRadius + outermost * options.beltWidthFactor;
			const float halfThickness = outermost * 0.02f;
			const float baseSize = std::max(0.25f, outermost * options.beltSizeFactor);
			const int count = std::max(
				0,
				std::min(6000, static_cast<int>(std::lround(options.beltDensity * 1200.0f)))
			);

			const auto rockShader = renderer.getShader(GLframework::MaterialType::PBRInstancedMaterial);
			std::vector<std::shared_ptr<GLframework::Geometry>> rockGeometries;
			for (int variant = 0; variant < 3; ++variant)
			{
				rockGeometries.push_back(GLframework::Geometry::createIrregularSphere(
					rockShader,
					1.0f,
					10,
					16,
					options.beltSeed + static_cast<unsigned int>(variant) * 977u,
					0.38f
				));
			}

			const glm::vec3 rockTones[3] = {
				{ 0.020f, 0.017f, 0.015f },
				{ 0.017f, 0.015f, 0.013f },
				{ 0.013f, 0.014f, 0.018f },
			};
			std::vector<std::shared_ptr<GLframework::PBRMaterial>> rockMaterials;
			for (int variant = 0; variant < 3; ++variant)
			{
				auto rockMaterial = std::make_shared<GLframework::PBRMaterial>(GLframework::MaterialType::PBRInstancedMaterial);
				rockMaterial->setAlbedo(rockTones[variant]);
				rockMaterial->setMetallic(0.05f);
				rockMaterial->setRoughness(0.92f);
				rockMaterial->setAo(1.0f);
				rockMaterial->setUseIbl(false);
				rockMaterials.push_back(rockMaterial);
			}

			// Distribute the rocks over the three variants first so each
			// InstancedMesh is allocated with its final instance count.
			std::vector<int> variantCounts(3, 0);
			for (int index = 0; index < count; ++index)
			{
				++variantCounts[static_cast<std::size_t>(index % 3)];
			}

			result.asteroidGroups.clear();
			result.asteroidGroups.resize(3);
			for (int variant = 0; variant < 3; ++variant)
			{
				auto& group = result.asteroidGroups[static_cast<std::size_t>(variant)];
				group.mesh = std::make_shared<GLframework::InstancedMesh>(
					rockGeometries[static_cast<std::size_t>(variant)],
					rockMaterials[static_cast<std::size_t>(variant)],
					static_cast<unsigned int>(variantCounts[static_cast<std::size_t>(variant)])
				);
				group.mesh->setName("AsteroidBelt");
				group.mesh->setCastShadow(options.beltCastShadows);
				group.positions.reserve(static_cast<std::size_t>(variantCounts[static_cast<std::size_t>(variant)]));
				group.sizes.reserve(static_cast<std::size_t>(variantCounts[static_cast<std::size_t>(variant)]));
				group.tiltX.reserve(static_cast<std::size_t>(variantCounts[static_cast<std::size_t>(variant)]));
				group.tiltZ.reserve(static_cast<std::size_t>(variantCounts[static_cast<std::size_t>(variant)]));
				group.spinBase.reserve(static_cast<std::size_t>(variantCounts[static_cast<std::size_t>(variant)]));
				group.spinRate.reserve(static_cast<std::size_t>(variantCounts[static_cast<std::size_t>(variant)]));
				scene.addChild(group.mesh);
			}

			std::mt19937 rng(options.beltSeed);
			std::uniform_real_distribution<float> unit(0.0f, 1.0f);
			std::vector<int> variantCursor(3, 0);
			for (int index = 0; index < count; ++index)
			{
				const float angle = unit(rng) * 2.0f * glm::pi<float>();
				const float radius = innerRadius + std::sqrt(unit(rng)) * (outerRadius - innerRadius);
				const float height = (unit(rng) * 2.0f - 1.0f) * halfThickness;
				const float size = baseSize * (0.6f + unit(rng) * 1.6f);
				const float tiltX = glm::degrees(unit(rng) * 360.0f);
				const float tiltZ = glm::degrees(unit(rng) * 360.0f);
				const float spinBase = unit(rng) * 360.0f;
				const float spinRate = 4.0f + unit(rng) * 10.0f;

				auto& group = result.asteroidGroups[static_cast<std::size_t>(index % 3)];
				group.positions.push_back(glm::vec3{ std::cos(angle) * radius, height, std::sin(angle) * radius });
				group.sizes.push_back(size);
				group.tiltX.push_back(tiltX);
				group.tiltZ.push_back(tiltZ);
				group.spinBase.push_back(spinBase);
				group.spinRate.push_back(spinRate);
				// Rock geometry is a unit sphere of radius ~1.35 after the
				// lumpiness displacement; the sphere bounds only need to be
				// conservative for culling.
				group.bounds.push_back(glm::vec4{
					glm::vec3{ std::cos(angle) * radius, height, std::sin(angle) * radius },
					size * 1.8f
				});
			}

			result.asteroidCount = count;
			result.beltInnerRadius = innerRadius;
			result.beltOuterRadius = outerRadius;
			result.meshCount += static_cast<int>(result.asteroidGroups.size());
		}

		// The overview camera has to sit outside the outermost orbit; the
		// compressed layout keeps its hand-tuned distance, while the real
		// layout scales with Neptune's orbit.
		if (!result.planets.empty())
		{
			float outermost = 0.0f;
			for (const auto& body : result.planets)
			{
				outermost = std::max(outermost, body.orbitRadius);
			}
			if (options.realScale)
			{
				result.overviewDistance = outermost * 2.0f;
			}
			if (result.beltOuterRadius > 0.0f)
			{
				// Keep the whole belt inside the framing.
				result.overviewDistance = std::max(result.overviewDistance, result.beltOuterRadius * 1.35f);
			}
		}

		return result;
	}

	void updateSolarSystem(SolarSystemBuildResult& build, float deltaSeconds, const Camera* camera)
	{
		if (deltaSeconds < 0.0f) return;
		advanceSolarBodies(build, deltaSeconds);
		prepareSolarBelt(build, camera);
	}

	void advanceSolarBodies(SolarSystemBuildResult& build, float deltaSeconds)
	{
		// Zero refreshes the pose at the restored clock before the first frame.
		if (deltaSeconds < 0.0f)
		{
			return;
		}

		const float scaledDelta = deltaSeconds * build.timeScale;
		float timeSeconds = 0.0f;
		if (build.deterministicTime)
		{
			// Frame-indexed clock: frame N always renders at N/60 s, so the
			// capture is independent of how many startup ticks preceded it.
			timeSeconds = build.deterministicTimeSeconds * build.timeScale;
			build.simulationTimeSeconds = timeSeconds;
		}
		else
		{
			build.simulationTimeSeconds += scaledDelta;
			timeSeconds = build.simulationTimeSeconds;
		}

		if (build.sun)
		{
			build.sun->setAngleY(timeSeconds * 0.15f);
		}

		if (build.starfield)
		{
			// setAngle* takes degrees (Object::buildLocalMatrix applies radians()).
			build.starfield->setAngleY(kStarfieldDriftDegreesPerSecond * timeSeconds);
		}

		for (auto& body : build.planets)
		{
			const float orbitAngle = body.orbitAngleRadians
				+ 2.0f * glm::pi<float>() * timeSeconds / body.orbitPeriodSeconds;
			body.position = orbitPosition(scaledOrbitRadius(build, body.orbitRadius), orbitAngle);
			body.spinPhaseRadians = body.spinRadiansPerSecond * timeSeconds;

			if (body.pivot)
			{
				body.pivot->setPosition(body.position);
			}
			const float spinDegrees = glm::degrees(body.spinPhaseRadians);
			if (body.daySphere)
			{
				body.daySphere->setAngleY(spinDegrees);
			}

		}

		// The moon follows the Earth, so it has to read the position updated by
		// the loop above instead of the previous frame's.
		if (build.moon && build.planets.size() > 2)
		{
			const SolarSystemBody& earth = build.planets[2];
			const float moonOrbitRadius = build.moonOrbitRadius * build.orbitRadiusScale;
			const float moonAngle = 2.0f * glm::pi<float>() * timeSeconds / kMoonOrbitPeriodSeconds;
			build.moon->setPosition(
				earth.position
					+ glm::vec3{
						std::cos(moonAngle) * moonOrbitRadius,
						0.0f,
						std::sin(moonAngle) * moonOrbitRadius
					}
			);
			// The orbit runs +X -> +Z, while a Y rotation maps local +X to
			// (cos, 0, -sin): the spin must be the negative of the orbital angle
			// so the same hemisphere keeps facing the Earth (1:1 tidal locking).
			build.moon->setAngleY(-glm::degrees(moonAngle));
			build.moon->setAngleX(6.0f);
		}

		// Keep the orbit markers aligned with the live radius controls; the
		// lines are built at the table radii, so a uniform scale maps them onto
		// the scaled orbits.
		const std::size_t orbitCount = std::min(build.orbitLines.size(), build.planets.size());
		for (std::size_t index = 0; index < orbitCount; ++index)
		{
			const float baseRadius = build.planets[index].orbitRadius;
			const float scale = scaledOrbitRadius(build, baseRadius) / baseRadius;
			build.orbitLines[index]->setScale(glm::vec3{ scale });
		}

	}

	void setSolarWorldTime(SolarSystemBuildResult& build, double worldTime)
	{
		// The derived clock already multiplied by timeScale: store the world
		// time as-is and re-evaluate at delta 0 (no accumulation, no second
		// timeScale application).
		build.deterministicTime = false;
		build.simulationTimeSeconds = static_cast<float>(worldTime);
		advanceSolarBodies(build, 0.0f);
	}

	void prepareSolarBeltInstances(SolarSystemBuildResult& build, const Camera* camera,
		std::vector<std::vector<std::size_t>>* submittedSourceIds)
	{
		if (submittedSourceIds)
		{
			submittedSourceIds->clear();
			submittedSourceIds->resize(build.asteroidGroups.size());
		}
		if (build.asteroidGroups.empty()) return;
		const float timeSeconds = build.simulationTimeSeconds;
		// M4: the pure-CPU half of the old prepareSolarBelt. It only decides
		// the visited stable instance indices and builds their matrices; the
		// device upload is the separate uploadSolarBeltInstances() step below.
		// No GL function is called here, so this function is safe to run while
		// building a view without a context.
		// The belt only spins in place: orbiting thousands of rocks is much
		// more CPU work than the render stress case needs, and a static ring
		// keeps consecutive captures comparable. Each variant is one
		// InstancedMesh, so the whole belt is three buffer updates instead of
		// one Object transform per rock.
		const glm::mat4 viewProjection = camera
			? camera->getProjectionMatrix() * camera->getViewMatrix()
			: glm::mat4(1.0f);
		// Reset the per-frame statistic: it is summed across the three groups.
		build.beltVisibleInstances = 0;
		for (std::size_t groupIndex = 0; groupIndex < build.asteroidGroups.size(); ++groupIndex)
		{
			auto& group = build.asteroidGroups[groupIndex];
			auto* groupIds = submittedSourceIds ? &(*submittedSourceIds)[groupIndex] : nullptr;
			group.prepared = false;
			group.preparedCompacted = false;
			group.preparedFullStream = false;
			group.preparedStableIndices.clear();
			group.preparedTested = 0;
			group.preparedCulled = 0;
			if (!group.mesh)
			{
				continue;
			}
			const std::size_t instanceCount = std::min(
				group.positions.size(),
				std::min(group.sizes.size(), std::min(group.spinBase.size(), group.spinRate.size()))
			);
			if (groupIds) groupIds->reserve(instanceCount);
			// P-646: cull with the static world bounding spheres FIRST and
			// build matrices only for the survivors. The visible list keeps
			// the ascending stable index order, so the uploaded slots and the
			// pixel output are identical to the old path. All views share this
			// instance stream: only compact to the camera when no shadow view
			// can require an offscreen instance. Unknown bounds (or missing
			// tilts) keep the entire stream by selecting fullStream.
			const bool boundsAvailable = group.tiltX.size() >= instanceCount
				&& group.tiltZ.size() >= instanceCount
				&& group.bounds.size() >= instanceCount;
			GL_RUNTIME::InstanceBatchSource source;
			source.timeSeconds = timeSeconds;
			source.castShadow = group.mesh->getCastShadow();
			source.hasCamera = camera != nullptr && boundsAvailable;
			source.viewProjection = viewProjection;
			source.values.reserve(instanceCount * GL_RUNTIME::kInstanceVec4PerInstance);
			for (std::size_t index = 0; index < instanceCount; ++index)
			{
				source.values.emplace_back(
					group.positions[index].x, group.positions[index].y, group.positions[index].z,
					group.sizes[index]);
				source.values.emplace_back(
					group.tiltX[index], group.tiltZ[index], group.spinBase[index], group.spinRate[index]);
				if (boundsAvailable)
				{
					source.values.push_back(group.bounds[index]);
				}
				else
				{
					source.values.emplace_back(0.0f, 0.0f, 0.0f, -1.0f);
				}
			}
			GL_RUNTIME::PreparedInstanceBatch prepared = GL_RUNTIME::prepareInstances(source);
			group.visibleMatrices.clear();
			if (!prepared.ok())
			{
				// The adapter always builds kInstanceVec4PerInstance values per
				// instance, so a malformed source is defensive only: leave the
				// group unprepared instead of uploading a partial stream.
				continue;
			}
			if (prepared.compacted)
			{
				group.visibleMatrices = std::move(prepared.visibleMatrices);
			}
			else
			{
				// Keep the entire stream for shadows or unknown visibility.
				group.matrices = std::move(prepared.visibleMatrices);
			}
			group.preparedStableIndices = std::move(prepared.visibleStableIndices);
			if (groupIds)
			{
				for (const std::uint32_t stableIndex : group.preparedStableIndices)
				{
					groupIds->push_back(static_cast<std::size_t>(stableIndex));
				}
			}
			group.preparedTested = prepared.tested;
			group.preparedCulled = prepared.culled;
			group.preparedCompacted = prepared.compacted;
			group.preparedFullStream = prepared.fullStream;
			group.prepared = true;
			build.beltVisibleInstances += static_cast<int>(group.preparedStableIndices.size());
		}
	}

	void uploadSolarBeltInstances(SolarSystemBuildResult& build)
	{
		for (auto& group : build.asteroidGroups)
		{
			if (!group.mesh || !group.prepared)
			{
				continue;
			}
			// Direct upload of the prepared list; an empty list means
			// "draw nothing" (clears the previously uploaded slots).
			group.mesh->uploadVisibleMatricesDirect(
				group.preparedCompacted ? group.visibleMatrices : group.matrices);
		}
	}

	void prepareSolarBelt(SolarSystemBuildResult& build, const Camera* camera,
		std::vector<std::vector<std::size_t>>* submittedSourceIds)
	{
		prepareSolarBeltInstances(build, camera, submittedSourceIds);
		uploadSolarBeltInstances(build);
	}

	void placeOverviewCamera(Camera& camera, float distance)
	{
		// The hand-tuned (0, 62, 92) eye sits 111 units out at 34 degrees above
		// the ecliptic; other distances keep that direction by scaling it.
		constexpr glm::vec3 kOverviewEye{ 0.0f, 62.0f, 92.0f };
		const float scale = distance / 111.0f;
		aimCameraAt(camera, kOverviewEye * scale, glm::vec3{ 0.0f, 0.0f, 0.0f });
	}

	void placeEarthFocusCamera(Camera& camera)
	{
		const glm::vec3 earthCenter = orbitPosition(kEarthOrbitRadius, glm::radians(200.0f));
		aimCameraAt(camera, planetFocusEye(earthCenter, 12.0f, 0.0f), earthCenter);
	}

	void placeJupiterFocusCamera(Camera& camera)
	{
		const glm::vec3 jupiterCenter = orbitPosition(45.0f, glm::radians(45.0f));
		aimCameraAt(camera, planetFocusEye(jupiterCenter, 24.0f, 6.0f), jupiterCenter);
	}

	void placeSaturnFocusCamera(Camera& camera)
	{
		// Slightly above the ring plane so the annulus reads as an ellipse.
		const glm::vec3 saturnCenter = orbitPosition(60.0f, glm::radians(160.0f));
		const glm::vec3 towardSun = glm::normalize(-saturnCenter);
		const glm::vec3 tangent{ -towardSun.z, 0.0f, towardSun.x };
		const glm::vec3 eye = saturnCenter
			+ towardSun * 6.0f
			+ tangent * 24.0f
			+ glm::vec3{ 0.0f, 14.0f, 0.0f };
		aimCameraAt(camera, eye, saturnCenter);
	}

	std::string formatSolarSystemStats(const SolarSystemBuildResult& build)
	{
		int nightMappedBodies = 0;
		for (const auto& planet : build.planets)
		{
			// One celestial sphere now carries both the day and the night maps
			// (ADR-002), so count the body itself.
			if (!planet.nightTexture.empty())
			{
				++nightMappedBodies;
			}
		}

		std::ostringstream stream;
		stream << "Solar system stats: realScale=" << (build.realScale ? "yes" : "no")
			<< " overviewDistance=" << build.overviewDistance
			<< " sun=" << (build.sun ? 1 : 0)
			<< " planets=" << build.planets.size()
			<< " meshes=" << build.meshCount
			<< " starfield=" << (build.starfield ? "yes" : "no")
			<< " dayNightSpheres=" << nightMappedBodies
			<< " rings=" << (build.saturnRing ? 1 : 0)
			<< " moon=" << (build.moon ? "yes" : "no")
			<< " orbitLines=" << build.orbitLines.size()
			<< " belt=" << build.asteroidCount
			<< " beltOuterRadius=" << build.beltOuterRadius
			<< " pointLights=1"
			<< " simulationTime=" << build.simulationTimeSeconds;
		return stream.str();
	}
}





















