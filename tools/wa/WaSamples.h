#pragma once

// W0 / W7: deterministic World Authority sample documents shared by the
// integration track and the write-path audit. Every sample is a plain
// SceneAsset built in memory so the same rows can be pushed through the text
// format, the binary archive, the world builder and the editor without any
// file on disk.
//
// Samples:
//   dualBall          - A and B, both Mesh/sphere, world-axis-aligned, no
//                       parent, different materials. The two-object batch case.
//   dualBallSameMat   - A and B sharing one material: a material-only or
//                       geometry-only change is the interesting batch edit.
//   dualBallSameName  - A and B both named "Ball": name-based identity must
//                       not be used to tell them apart.
//   hierarchy         - P (root, translated + rotated + non-uniform scale),
//                       A (child of P), A2 (child of A, rotated),
//                       B (independent root). Exercises descendant propagation
//                       and local/world separation.
//
// Object ids are fixed: dual-ball A = 1, B = 2; hierarchy P = 10, A = 11,
// A2 = 12, B = 13. Actor persistent ids are the preset-derived
// defaultSceneAssetActorPersistentId("object", id) because the samples leave
// the explicit identity fields empty, exactly like pre-E41 legacy documents.

#include <string>
#include <vector>

#include "../../engine/serialization/SceneAsset.h"

namespace WAIntegration
{
	struct WaSample
	{
		std::string key;
		std::string title;
		// What this document is meant to stress; printed next to the key.
		std::string intent;
		GLengine::Serialization::SceneAsset asset;
	};

	namespace WaSampleDetail
	{
		inline GLengine::Serialization::SceneAssetMaterial makePbrMaterial(
			int id,
			const std::string& name,
			const GLengine::Vector3& albedo,
			float metallic,
			float roughness
		)
		{
			GLengine::Serialization::SceneAssetMaterial material;
			material.id = id;
			material.className = "PBR";
			material.name = name;
			material.parameters.setVec3("albedo", albedo);
			material.parameters.setFloat("metallic", metallic);
			material.parameters.setFloat("roughness", roughness);
			material.parameters.setBool("useIbl", false);
			return material;
		}

		inline GLengine::Serialization::SceneAssetGeometry makeSphere(int id, float radius, int latitude, int longitude)
		{
			GLengine::Serialization::SceneAssetGeometry geometry;
			geometry.id = id;
			geometry.source = GLengine::Serialization::GeometrySource::sphere(radius, latitude, longitude);
			return geometry;
		}

		inline GLengine::Serialization::SceneAssetMaterial makeRedBall()
		{
			return makePbrMaterial(1, "WA Ball Red", GLengine::Vector3(0.80f, 0.20f, 0.20f), 0.10f, 0.50f);
		}

		inline GLengine::Serialization::SceneAssetMaterial makeBlueBall()
		{
			return makePbrMaterial(2, "WA Ball Blue", GLengine::Vector3(0.20f, 0.35f, 0.80f), 0.25f, 0.40f);
		}

		inline GLengine::Serialization::SceneAsset makeDualBall(bool sameMaterial, bool sameName)
		{
			GLengine::Serialization::SceneAsset asset;
			asset.id = "wa-dual-ball";
			GLengine::Serialization::SceneSettings settings;
			settings.writeTo(asset.settings);
			asset.geometries.push_back(makeSphere(1, 0.5f, 16, 24));
			asset.materials.push_back(makeRedBall());
			if (!sameMaterial)
			{
				asset.materials.push_back(makeBlueBall());
			}

			GLengine::Serialization::SceneAssetObject a;
			a.id = 1;
			a.className = "Mesh";
			a.name = sameName ? "Ball" : "Ball A";
			a.position = GLengine::Vector3(-1.5f, 0.0f, 0.0f);
			a.geometry = 1;
			a.material = 1;
			asset.objects.push_back(a);

			GLengine::Serialization::SceneAssetObject b;
			b.id = 2;
			b.className = "Mesh";
			b.name = sameName ? "Ball" : "Ball B";
			b.position = GLengine::Vector3(1.5f, 0.5f, 0.0f);
			b.geometry = 1;
			b.material = sameMaterial ? 1 : 2;
			asset.objects.push_back(b);
			return asset;
		}

		inline GLengine::Serialization::SceneAsset makeHierarchy()
		{
			GLengine::Serialization::SceneAsset asset;
			asset.id = "wa-hierarchy";
			GLengine::Serialization::SceneSettings settings;
			settings.writeTo(asset.settings);
			asset.geometries.push_back(makeSphere(1, 0.5f, 16, 24));
			asset.materials.push_back(makeRedBall());
			asset.materials.push_back(makeBlueBall());

			GLengine::Serialization::SceneAssetObject parent;
			parent.id = 10;
			parent.className = "Object";
			parent.name = "P";
			parent.position = GLengine::Vector3(3.0f, 0.0f, 0.0f);
			parent.rotation = GLengine::Vector3(0.0f, 0.0f, 90.0f);
			parent.scale = GLengine::Vector3(2.0f, 1.0f, 1.0f);
			asset.objects.push_back(parent);

			GLengine::Serialization::SceneAssetObject a;
			a.id = 11;
			a.className = "Mesh";
			a.name = "Ball A";
			a.parent = 10;
			a.position = GLengine::Vector3(1.0f, 0.0f, 0.0f);
			a.geometry = 1;
			a.material = 1;
			asset.objects.push_back(a);

			GLengine::Serialization::SceneAssetObject a2;
			a2.id = 12;
			a2.className = "Object";
			a2.name = "A2";
			a2.parent = 11;
			a2.rotation = GLengine::Vector3(0.0f, 90.0f, 0.0f);
			asset.objects.push_back(a2);

			GLengine::Serialization::SceneAssetObject b;
			b.id = 13;
			b.className = "Mesh";
			b.name = "Ball B";
			b.position = GLengine::Vector3(-2.0f, 0.5f, 0.0f);
			b.geometry = 1;
			b.material = 2;
			asset.objects.push_back(b);
			return asset;
		}
	}

	// Keys are stable so failures name the same document across runs.
	// "A"/"B" are objects 1/2 of the dual-ball samples; "P" is object 10.
	inline std::vector<WaSample> makeWaSampleCatalog()
	{
		std::vector<WaSample> samples;
		{
			WaSample sample;
			sample.key = "dual-ball";
			sample.title = "dual ball, different materials";
			sample.intent = "A/B batch edits, material + transform";
			sample.asset = WaSampleDetail::makeDualBall(false, false);
			samples.push_back(sample);
		}
		{
			WaSample sample;
			sample.key = "dual-ball-same-material";
			sample.title = "dual ball, shared material";
			sample.intent = "shared material row, per-object transform";
			sample.asset = WaSampleDetail::makeDualBall(true, false);
			samples.push_back(sample);
		}
		{
			WaSample sample;
			sample.key = "dual-ball-same-name";
			sample.title = "dual ball, identical names";
			sample.intent = "name collision must not alias identities";
			sample.asset = WaSampleDetail::makeDualBall(false, true);
			samples.push_back(sample);
		}
		{
			WaSample sample;
			sample.key = "hierarchy";
			sample.title = "P > A > A2, plus independent B";
			sample.intent = "descendant propagation, local/world, parent change";
			sample.asset = WaSampleDetail::makeHierarchy();
			samples.push_back(sample);
		}
		return samples;
	}

	struct WaSampleExpectation
	{
		bool passed{ false };
		std::string detail;
	};

	// Pure data checks of the catalog: catches a broken sample before any
	// system-under-test assertion blames the wrong layer.
	inline WaSampleExpectation checkWaSampleCatalog(const std::vector<WaSample>& samples)
	{
		using namespace GLengine;
		std::string problems;
		auto expect = [&problems](bool condition, const std::string& what)
		{
			if (!condition)
			{
				if (!problems.empty())
				{
					problems += "; ";
				}
				problems += what;
			}
		};

		expect(samples.size() == 4u, "catalog has 4 samples");
		const Serialization::SceneAsset* dual = nullptr;
		const Serialization::SceneAsset* sameMaterial = nullptr;
		const Serialization::SceneAsset* sameName = nullptr;
		const Serialization::SceneAsset* hierarchy = nullptr;
		for (const WaSample& sample : samples)
		{
			if (sample.key == "dual-ball")
			{
				dual = &sample.asset;
			}
			else if (sample.key == "dual-ball-same-material")
			{
				sameMaterial = &sample.asset;
			}
			else if (sample.key == "dual-ball-same-name")
			{
				sameName = &sample.asset;
			}
			else if (sample.key == "hierarchy")
			{
				hierarchy = &sample.asset;
			}
		}
		expect(dual != nullptr && sameMaterial != nullptr && sameName != nullptr && hierarchy != nullptr,
			"all four catalog keys present");

		if (dual != nullptr)
		{
			expect(dual->objects.size() == 2u && dual->geometries.size() == 1u && dual->materials.size() == 2u,
				"dual-ball is 2 objects / 1 geometry / 2 materials");
			expect(dual->objects[0].id == 1 && dual->objects[1].id == 2, "dual-ball ids are A=1, B=2");
			expect(dual->objects[0].parent == 0 && dual->objects[1].parent == 0, "dual-ball roots are parentless");
			expect(dual->objects[0].material == 1 && dual->objects[1].material == 2, "dual-ball uses two materials");
			expect(dual->objects[0].geometry == 1 && dual->objects[1].geometry == 1, "dual-ball shares geometry 1");
			expect(dual->objects[0].actorPersistentId.empty() && dual->objects[1].actorPersistentId.empty(),
				"dual-ball leaves identity to the legacy derivation");
			expect(dual->objects[0].position.x == -1.5f && dual->objects[1].position.x == 1.5f
					&& dual->objects[1].position.y == 0.5f,
				"dual-ball positions are (-1.5,0,0) and (1.5,0.5,0)");
			expect(dual->objects[0].rotation.x == 0.0f && dual->objects[0].rotation.y == 0.0f
					&& dual->objects[0].rotation.z == 0.0f,
				"dual-ball A is axis aligned");
		}
		if (sameMaterial != nullptr)
		{
			expect(sameMaterial->materials.size() == 1u, "same-material sample has one material");
			expect(sameMaterial->objects.size() == 2u && sameMaterial->objects[0].material == 1
					&& sameMaterial->objects[1].material == 1,
				"same-material sample binds both objects to material 1");
		}
		if (sameName != nullptr)
		{
			expect(sameName->objects.size() == 2u && sameName->objects[0].name == sameName->objects[1].name,
				"same-name sample has identical object names");
		}
		if (hierarchy != nullptr)
		{
			expect(hierarchy->objects.size() == 4u, "hierarchy sample has 4 objects");
			expect(hierarchy->objects[0].id == 10 && hierarchy->objects[0].parent == 0
					&& hierarchy->objects[0].className == "Object",
				"hierarchy P is object 10, parentless Object");
			expect(hierarchy->objects[1].id == 11 && hierarchy->objects[1].parent == 10
					&& hierarchy->objects[1].geometry == 1,
				"hierarchy A is object 11, child of P, Mesh with geometry");
			expect(hierarchy->objects[2].id == 12 && hierarchy->objects[2].parent == 11,
				"hierarchy A2 is object 12, child of A");
			expect(hierarchy->objects[3].id == 13 && hierarchy->objects[3].parent == 0
					&& hierarchy->objects[3].material == 2,
				"hierarchy B is object 13, independent root with material 2");
			const Vector3& rotation = hierarchy->objects[0].rotation;
			expect(rotation.x == 0.0f && rotation.y == 0.0f && rotation.z == 90.0f,
				"hierarchy P is rotated 90 deg about Z");
			const Vector3& scale = hierarchy->objects[0].scale;
			expect(scale.x == 2.0f && scale.y == 1.0f && scale.z == 1.0f, "hierarchy P has non-uniform scale");
			const Vector3& position = hierarchy->objects[1].position;
			expect(position.x == 1.0f && position.y == 0.0f && position.z == 0.0f,
				"hierarchy A has local position (1,0,0)");
		}

		WaSampleExpectation result;
		result.passed = problems.empty();
		result.detail = result.passed ? "4 samples match their structural contracts" : problems;
		return result;
	}
}
