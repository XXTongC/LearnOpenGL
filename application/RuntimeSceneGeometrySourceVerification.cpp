#include "RuntimeSceneGeometrySourceVerification.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <vector>

#include "../camera/perspectivecamera.h"
#include "../camera/gamecameracontrol.h"
#include "../engine/ActorAdapters.h"
#include "../engine/AssetRegistry.h"
#include "../engine/AssetSubsystem.h"
#include "../engine/Engine.h"
#include "../engine/PersistentIdPolicy.h"
#include "../engine/Level.h"
#include "../engine/World.h"
#include "../engine/serialization/GeometrySource.h"
#include "../engine/serialization/SceneArchive.h"
#include "../engine/serialization/MaterialFieldRegistry.h"
#include "../engine/serialization/SceneAsset.h"
#include "../engine/serialization/SceneAssetBinaryArchive.h"
#include "../engine/serialization/SceneAssetMigration.h"
#include "../engine/serialization/SceneDocument.h"
#include "../engine/serialization/SceneAssetWorldBuilder.h"
#include "../framework/geometry.h"
#include "../framework/scene.h"
#include "../framework/texture.h"
#include "../light/directionalLight.h"
#include "../light/pointLight.h"
#include "../materials/MaterialTypes.h"
#include "../materials/pbrMaterial/PBRMaterial.h"
#include "../materials/phongMaterial.h"
#include "../mesh/mesh.h"
#include "../mesh/instancedMesh.h"
#include "../renderer/RenderQueue.h"
#include "../renderer/ShadowMeshDraw.h"
#include "../renderer/renderer.h"
#include "../renderer/VisibilityView.h"
#include "../renderer/Renderer.h"
#include "../renderer/PBRDeferredLightBuffer.h"
#include "../light/shadow/pointLightShadow/pointLightShadow.h"
#include "../scene/solar/SolarSceneAdapter.h"
#include "../scene/solar/SolarSystemScene.h"
#include "../tools/editor/EditCommand.h"
#include "../tools/editor/EditGesture.h"
#include "../tools/editor/DocumentGeneration.h"
#include "../tools/editor/EditorDocument.h"
#include "../tools/editor/EditorAutosave.h"
#include "../tools/editor/EditorFileMenu.h"
#include "../tools/editor/EditorSelectionState.h"
#include "../tools/editor/SelectionIdentity.h"
#include "../tools/editor/ObjectSelectionModel.h"
#include "../tools/editor/EditorInputRouter.h"
#include "../tools/editor/EditorPicking.h"
#include "../tools/editor/EditorSelectionOverlay.h"
#include "../tools/editor/EditorGizmo.h"
#include "../tools/editor/EditorPropertyCommands.h"
#include "../tools/editor/EditorBatchPropertyCommands.h"
#include "../tools/editor/EditorStructureCommands.h"
#include "../tools/editor/SceneTransformSnapshot.h"
#include "../tools/editor/WorldAuthority.h"
#include "../tools/wa/WaSamples.h"
#include "../tools/wa/WaStateCollector.h"
#include "../tools/Logger/LogManager.h"
#include "../tools/sceneSetup/WorldSceneBuilder.h"
#include "../tools/inspector/EngineWorldInspector.h"
#include "../tools/inspector/PropertySchema.h"
#include "../tools/inspector/SceneObjectInspector.h"
#include "../third_party/glm/glm.hpp"
#include "../third_party/glm/gtc/matrix_transform.hpp"
#include "AppRuntimeContext.h"
#include "RuntimeEditorLifecycleState.h"
#include "RuntimeEditorLifecycle.h"
#include "RuntimeWindowLifecycle.h"
#include "RuntimeFrameRunner.h"
#include "RuntimeVerificationArgs.h"
#include "RuntimeApplicationConfig.h"
#include "RuntimeContentConfigPolicy.h"
#include "RuntimeContentLifecycleConfig.h"
#include "RuntimeSceneAssetPreparation.h"
#include "RuntimeReloadTransaction.h"

#include "RuntimeSceneDocumentReload.h"
#include "RuntimeSolarSystemVerification.h"
#include "RuntimeVerificationConfig.h"
#include "RuntimeVerificationOutcome.h"

namespace
{
	void reportLine(const std::string& text)
	{
		LogInfo(text);
		std::cout << text << std::endl;
	}

	std::string yesNo(bool value)
	{
		return value ? "yes" : "no";
	}

	bool nearlyEqual(float left, float right, float tolerance = 1.0e-4f)
	{
		return std::fabs(left - right) <= tolerance;
	}

	bool boundsMatch(
		const std::shared_ptr<GLframework::Geometry>& left,
		const std::shared_ptr<GLframework::Geometry>& right
	)
	{
		if (!left || !right)
		{
			return false;
		}

		const auto leftMin = left->getBoundsMin();
		const auto leftMax = left->getBoundsMax();
		const auto rightMin = right->getBoundsMin();
		const auto rightMax = right->getBoundsMax();
		for (int axis = 0; axis < 3; ++axis)
		{
			if (!nearlyEqual(leftMin[axis], rightMin[axis]))
			{
				return false;
			}
			if (!nearlyEqual(leftMax[axis], rightMax[axis]))
			{
				return false;
			}
		}
		return true;
	}

	bool propertyValuesEqual(
		const GLengine::Serialization::PropertyValue& left,
		const GLengine::Serialization::PropertyValue& right)
	{
		using GLengine::Serialization::PropertyKind;
		if (left.kind != right.kind)
		{
			return false;
		}
		switch (left.kind)
		{
		case PropertyKind::Bool:
			return left.b == right.b;
		case PropertyKind::Int:
			return left.i == right.i;
		case PropertyKind::Float:
			return nearlyEqual(left.f, right.f);
		case PropertyKind::Vec3:
		case PropertyKind::Color3:
			return nearlyEqual(left.v.x, right.v.x)
				&& nearlyEqual(left.v.y, right.v.y)
				&& nearlyEqual(left.v.z, right.v.z);
		case PropertyKind::String:
		case PropertyKind::Enum:
		case PropertyKind::AssetRef:
			return left.s == right.s;
		case PropertyKind::ObjectRef:
			return left.ref == right.ref;
		case PropertyKind::StringList:
			return left.strings == right.strings;
		default:
			return false;
		}
	}

	// P2-1: a built material round-trips when every bound schema field is either
	// still at its class default (the document has no param.* entry for it) or
	// equal to the document value. The "name" field binds to
	// SceneAssetMaterial::name instead of param.*, hence expectedName.
	bool materialFieldsRoundTrip(
		const GLframework::Material& instance,
		const GLengine::Serialization::PropertyBag& source,
		const std::string& expectedName,
		std::string* detail)
	{
		using GLengine::Serialization::MaterialFieldRegistry;
		using GLengine::Serialization::MaterialTypeSchema;
		using GLengine::Serialization::PropertyBag;
		using GLengine::Serialization::PropertyKind;
		using GLengine::Serialization::PropertyValue;

		const MaterialTypeSchema* schema = MaterialFieldRegistry::instance().find(instance.getMaterialType());
		if (schema == nullptr || !schema->supported)
		{
			if (detail != nullptr)
			{
				*detail = "unbound material schema";
			}
			return false;
		}
		PropertyBag captured;
		if (!captureFields(instance, captured))
		{
			if (detail != nullptr)
			{
				*detail = "capture failed for " + schema->className;
			}
			return false;
		}
		for (const auto& field : schema->fields)
		{
			PropertyValue expected = field.defaultValue;
			if (field.name == "name")
			{
				expected = PropertyValue{};
				expected.kind = PropertyKind::String;
				expected.s = expectedName;
			}
			else if (const PropertyValue* sourceValue = source.find(field.name))
			{
				expected = *sourceValue;
			}
			const bool expectDefault = propertyValuesEqual(expected, field.defaultValue);
			const PropertyValue* capturedValue = captured.find(field.name);
			if (expectDefault)
			{
				if (capturedValue != nullptr)
				{
					if (detail != nullptr)
					{
						*detail = "unexpected field " + field.name;
					}
					return false;
				}
				continue;
			}
			if (capturedValue == nullptr)
			{
				if (detail != nullptr)
				{
					*detail = "missing field " + field.name;
				}
				return false;
			}
			if (!propertyValuesEqual(*capturedValue, expected))
			{
				if (detail != nullptr)
				{
					*detail = "field mismatch " + field.name;
				}
				return false;
			}
		}
		return true;
	}

	// P0-5 acceptance: a scene document built in memory must survive
	// toText -> fromText -> write -> read with every value, array and nested
	// component unchanged.
	void reportArchiveRoundTrip()
	{
		using GLengine::Serialization::ArchiveObject;
		using GLengine::Serialization::SceneArchive;

		SceneArchive original;
		original.sceneName = "P0 roundtrip \"probe\"";
		original.tags = { "solar", "probe", "a=b" };
		original.settings.setFloat("exposure", 1.25f);
		original.settings.setInt("frames", 42);
		original.settings.setBool("realScale", true);
		original.settings.setVec3("sunPosition", GLengine::Vector3{ 1.5f, -2.0f, 3.25f });
		original.settings.setColor3("ambient", GLengine::Vector3{ 0.1f, 0.2f, 0.3f });
		original.settings.setString("profile", "pbr");
		original.settings.setEnum("toneMapping", "Reinhard");
		original.settings.setAssetRef("environment", "texture/solar system/8k_stars.jpg#a1b2");
		original.settings.setObjectRef("focusedObject", 123456789ull);
		original.settings.setStringList("groups", { "planets", "moons" });

		ArchiveObject planet;
		planet.className = "MeshActor";
		planet.name = "Earth";
		planet.properties.setVec3("location", GLengine::Vector3{ 0.0f, 0.0f, 24.0f });
		planet.properties.setVec3("scale", GLengine::Vector3{ 1.2f, 1.2f, 1.2f });
		planet.properties.setBool("castShadow", false);

		ArchiveObject mesh;
		mesh.className = "MeshComponent";
		mesh.name = "Mesh Component";
		mesh.properties.setEnum("geometry", "sphere(1.2;64x32)");
		mesh.properties.setEnum("material", "pbrCelestial");
		mesh.properties.setAssetRef("albedo", "texture/solar system/2k_earth_daymap.jpg");
		planet.components.push_back(mesh);

		ArchiveObject moon;
		moon.className = "MeshActor";
		moon.name = "Moon";
		moon.properties.setString("parent", "Earth");
		original.objects.push_back(planet);
		original.objects.push_back(moon);

		std::string failure;
		SceneArchive fromTextArchive;
		bool textOk = SceneArchive::fromText(original.toText(), fromTextArchive, &failure);
		const bool textEqual = textOk && fromTextArchive == original;

		const std::string path = "out/scene_archive_roundtrip.ini";
		std::string writeError;
		const bool writeOk = original.write(path, &writeError);

		SceneArchive fromFileArchive;
		std::string readError;
		const bool readOk = SceneArchive::read(path, fromFileArchive, &readError);
		const bool fileEqual = readOk && fromFileArchive == original;

		const bool stableText = fileEqual && fromFileArchive.toText() == original.toText();
		const bool passed = textOk && textEqual && writeOk && readOk && fileEqual && stableText;

		std::string report = "Scene archive roundtrip stats: objects="
			+ std::to_string(original.objects.size())
			+ ", components=" + std::to_string(original.objects.empty() ? 0 : original.objects.front().components.size())
			+ ", settings=" + std::to_string(original.settings.size())
			+ ", tags=" + std::to_string(original.tags.size())
			+ ", textEqual=" + (textEqual ? "yes" : "no")
			+ ", fileEqual=" + (fileEqual ? "yes" : "no")
			+ ", stableText=" + (stableText ? "yes" : "no")
			+ ", passed=" + (passed ? "yes" : "no");
		if (!passed)
		{
			if (!textOk) report += ", textError=" + failure;
			if (!writeOk) report += ", writeError=" + writeError;
			if (!readOk) report += ", readError=" + readError;
		}
		reportLine(report);
	}

	// Negative cases: the reader must reject malformed input and the writer must
	// refuse values it cannot represent textually instead of dropping them.
	void reportArchiveNegativeCases()
	{
		using GLengine::Serialization::PropertyKind;
		using GLengine::Serialization::SceneArchive;

		std::string error;
		SceneArchive parsed;
		const bool versionRejected = !SceneArchive::fromText(
			"text2.scene\nversion abc\nscene \"x\"\n", parsed, &error);
		const bool headerRejected = !SceneArchive::fromText("version 2\n", parsed, &error);
		const bool kindRejected = !SceneArchive::fromText(
			"text2.scene\nversion 2\nscene \"x\"\n[settings]\n  q = quaternion 1 2 3 4\n",
			parsed, &error);
		const bool truncatedRejected = !SceneArchive::fromText(
			"text2.scene\nversion 2\nscene \"unterminated\n", parsed, &error);

		SceneArchive structArchive;
		structArchive.sceneName = "struct-reject";
		structArchive.settings.setFloat("payload", 0.0f);
		if (GLengine::Serialization::PropertyValue* value = structArchive.settings.find("payload"))
		{
			value->kind = PropertyKind::Struct;
		}
		const bool structRejected = structArchive.toText().empty()
			&& !structArchive.write("out/scene_archive_struct_reject.ini", &error);

		const bool passed = versionRejected && headerRejected && kindRejected
			&& truncatedRejected && structRejected;
		reportLine("Scene archive negative stats: versionRejected="
			+ std::string(versionRejected ? "yes" : "no")
			+ ", headerRejected=" + (headerRejected ? "yes" : "no")
			+ ", kindRejected=" + (kindRejected ? "yes" : "no")
			+ ", truncatedRejected=" + (truncatedRejected ? "yes" : "no")
			+ ", structRejected=" + (structRejected ? "yes" : "no")
			+ ", passed=" + (passed ? "yes" : "no"));
	}

	// P1-1: the SceneAsset document (design 6.4) must survive text -> parse ->
	// write -> read unchanged, and must preserve sections this build does not
	// model yet instead of dropping them.
	void reportSceneAssetRoundTrip()
	{
		using GLengine::Serialization::SceneAsset;
		using GLengine::Serialization::SceneAssetObject;

		SceneAsset asset;
		asset.id = "6f1c2a9e";
		asset.name = "Round Trip";
		asset.generator = "verification";
		asset.generatorVersion = "1";
		GLengine::Serialization::SceneSettings settings;
		settings.ambientColor = GLengine::Vector3(0.32f, 0.32f, 0.36f);
		settings.ambientIntensity = 1.0f;
		settings.environment = "default";
		settings.postExposure = 1.0f;
		settings.postToneMapping = 1;
		settings.background = "starfield";
		settings.writeTo(asset.settings);
		asset.settings.setFloat("timeScale", 1.0f);
		asset.settings.setBool("realScale", false);

		SceneAssetObject root;
		root.id = 1001;
		root.className = "Mesh";
		root.name = "Root";
		root.geometry = 1;
		root.material = 1;
		asset.objects.push_back(root);
		SceneAssetObject child;
		child.id = 1002;
		child.className = "Object";
		child.name = "Child";
		child.parent = 1001;
		child.position = GLengine::Vector3(1.5f, 0.25f, -2.0f);
		child.rotation = GLengine::Vector3(0.0f, 90.0f, 0.0f);
		child.scale = GLengine::Vector3(0.5f, 0.5f, 0.5f);
		child.castShadow = false;
		asset.objects.push_back(child);

		using GLengine::Serialization::SceneAssetGeometry;
		using GLengine::Serialization::SceneAssetMaterial;

		SceneAssetGeometry sphere;
		sphere.id = 1;
		sphere.source = GLengine::Serialization::GeometrySource::sphere(1.25f, 32, 64);
		asset.geometries.push_back(sphere);

		SceneAssetGeometry torus;
		torus.id = 2;
		torus.source = GLengine::Serialization::GeometrySource::torus(2.0f, 0.25f, 48, 16);
		asset.geometries.push_back(torus);

		SceneAssetMaterial pbrMaterial;
		pbrMaterial.id = 1;
		pbrMaterial.className = "PBR";
		pbrMaterial.name = "Rock";
		pbrMaterial.parameters.setVec3("albedo", GLengine::Vector3(0.42f, 0.38f, 0.33f));
		pbrMaterial.parameters.setFloat("metallic", 0.05f);
		pbrMaterial.parameters.setFloat("roughness", 0.92f);
		pbrMaterial.parameters.setBool("useIbl", false);
		asset.materials.push_back(pbrMaterial);

		SceneAssetMaterial phongMaterial;
		phongMaterial.id = 2;
		phongMaterial.className = "Phong";
		phongMaterial.name = "Hull";
		asset.materials.push_back(phongMaterial);

		asset.unknownSections.push_back("[scene.future.rig]\nmode=orbit\nfocus=3\n");

		std::string error;
		const std::string text = asset.toText();
		SceneAsset parsed;
		const bool parseOk = SceneAsset::fromText(text, parsed, &error);
		const bool textEqual = parseOk && parsed == asset;
		const bool unknownPreserved = parseOk
			&& parsed.unknownSections.size() == asset.unknownSections.size()
			&& parsed.unknownSections.front() == asset.unknownSections.front();

		const std::string path = "out/scene_asset_roundtrip.scene";
		bool fileEqual = false;
		if (parseOk)
		{
			SceneAsset reloaded;
			const bool writeOk = asset.write(path, &error);
			const bool readOk = writeOk && SceneAsset::read(path, reloaded, &error);
			fileEqual = readOk && reloaded == asset;
		}

		const GLengine::Serialization::SceneSettings parsedSettings =
			parseOk ? GLengine::Serialization::SceneSettings::readFrom(parsed.settings) : GLengine::Serialization::SceneSettings{};
		const bool settingsEqual = parseOk && parsedSettings == settings;
		const bool passed = parseOk && textEqual && fileEqual && unknownPreserved && settingsEqual;
		std::string report = "Scene asset round trip stats: objects="
			+ std::to_string(asset.objects.size())
			+ ", geometries=" + std::to_string(asset.geometries.size())
			+ ", materials=" + std::to_string(asset.materials.size())
			+ ", settings=" + std::to_string(asset.settings.size())
			+ ", unknownSections=" + std::to_string(asset.unknownSections.size())
			+ ", textEqual=" + (textEqual ? "yes" : "no")
			+ ", fileEqual=" + (fileEqual ? "yes" : "no")
			+ ", unknownPreserved=" + (unknownPreserved ? "yes" : "no")
			+ ", settingsEqual=" + (settingsEqual ? "yes" : "no")
			+ ", path=" + path
			+ ", passed=" + (passed ? "yes" : "no");
		if (!passed && !error.empty())
		{
			report += ", error=" + error;
		}
		reportLine(report);
	}

	// P1-5: the document must build a live engine world: four objects with a
	// two level parent chain, one point light parented into the graph and one
	// camera, all restored with their transforms and light/camera parameters.
	void reportSceneAssetBuild(GLframework::AppRuntimeContext& context)
	{
		using GLengine::AssetDescriptor;
		using GLengine::AssetHandle;
		using GLengine::AssetKind;
		using GLengine::AssetRegistry;
		using GLengine::makeAssetHandle;
		using GLengine::Serialization::SceneAsset;
		using GLengine::Serialization::SceneAssetBuildContext;
		using GLengine::Serialization::SceneAssetBuildStats;
		using GLengine::Serialization::SceneAssetCamera;
		using GLengine::Serialization::SceneAssetGeometry;
		using GLengine::Serialization::SceneAssetLight;
		using GLengine::Serialization::SceneAssetMaterial;
		using GLengine::Serialization::SceneAssetObject;
		using GLengine::Serialization::SceneAssetAssetManifest;
		using GLengine::Serialization::SceneAssetWorldBuilder;
		using GLengine::Serialization::SceneSettings;
		using GLengine::Serialization::applyFields;
		using GLengine::Serialization::captureFields;
		using GLengine::Serialization::MaterialFieldRegistry;
		using GLengine::Serialization::PropertyBag;

		const std::string path = "out/scene_asset_build.scene";

		SceneAsset asset;
		asset.id = "b17d0c44";
		asset.name = "Build Check";
		asset.generator = "verification";
		asset.generatorVersion = "1";
		SceneSettings settings;
		settings.writeTo(asset.settings);

		// P2-2: texture references. One handle resolves to a real repository
		// texture, one to a file that does not exist (must downgrade, not crash).
		AssetRegistry assetRegistry;
		const AssetHandle windowTexture = makeAssetHandle(
			AssetKind::Texture, "verify", { "window" });
		const AssetHandle missingTexture = makeAssetHandle(
			AssetKind::Texture, "verify", { "missing" });
		AssetDescriptor windowDescriptor;
		windowDescriptor.handle = windowTexture;
		windowDescriptor.kind = AssetKind::Texture;
		windowDescriptor.source = "verify";
		windowDescriptor.name = "window";
		windowDescriptor.path = "Texture/window.png";
		AssetDescriptor missingDescriptor;
		missingDescriptor.handle = missingTexture;
		missingDescriptor.kind = AssetKind::Texture;
		missingDescriptor.source = "verify";
		missingDescriptor.name = "missing";
		missingDescriptor.path = "Texture/missing_texture.png";
		// P2-3: loaded geometry references resolve through the same registry; a real
		// fbx model is registered so the build imports it through assimp.
		const AssetHandle grassMesh = makeAssetHandle(
			AssetKind::Mesh, "verify", { "grass" });
		AssetDescriptor grassDescriptor;
		grassDescriptor.handle = grassMesh;
		grassDescriptor.kind = AssetKind::Mesh;
		grassDescriptor.source = "verify";
		grassDescriptor.name = "grass";
		grassDescriptor.path = "fbx/grass.fbx";
		const bool textureRegistryOk = assetRegistry.registerAsset(windowDescriptor)
			&& assetRegistry.registerAsset(missingDescriptor)
			&& assetRegistry.registerAsset(grassDescriptor)
			&& assetRegistry.countByKind(AssetKind::Texture) == 2
			&& assetRegistry.countByKind(AssetKind::Mesh) == 1;

		SceneAssetGeometry sphere;
		sphere.id = 1;
		sphere.source = GLengine::Serialization::GeometrySource::sphere(0.75f, 16, 24);
		asset.geometries.push_back(sphere);

		// P2-3: one real loaded geometry (assimp import) and one missing file that
		// must downgrade to a plain actor without crashing the build.
		SceneAssetGeometry grassGeometry;
		grassGeometry.id = 2;
		grassGeometry.source = GLengine::Serialization::GeometrySource::loaded(grassMesh.value);
		asset.geometries.push_back(grassGeometry);

		SceneAssetGeometry missingGeometry;
		missingGeometry.id = 3;
		missingGeometry.source =
			GLengine::Serialization::GeometrySource::loaded("fbx/missing_model.fbx");
		asset.geometries.push_back(missingGeometry);

		SceneAssetMaterial material;
		material.id = 1;
		material.className = "PBR";
		material.name = "Build Rock";
		material.parameters.setVec3("albedo", GLengine::Vector3(0.2f, 0.6f, 0.4f));
		material.parameters.setFloat("metallic", 0.1f);
		material.parameters.setFloat("roughness", 0.35f);
		material.parameters.setBool("useIbl", false);
		material.parameters.setString("texture.albedo", windowTexture.value);
		material.parameters.setString("texture.normal", missingTexture.value);
		asset.materials.push_back(material);

		// P2-1 dispatch target: a Phong material with two non-default bound fields
		// (one from PhongMaterial, one from the shared Material base).
		SceneAssetMaterial phongMaterialAsset;
		phongMaterialAsset.id = 2;
		phongMaterialAsset.className = "Phong";
		phongMaterialAsset.name = "Hull";
		phongMaterialAsset.parameters.setFloat("shininess", 42.0f);
		phongMaterialAsset.parameters.setFloat("opacity", 0.75f);
		phongMaterialAsset.parameters.setString("texture.specularMask", windowTexture.value);
		asset.materials.push_back(phongMaterialAsset);

		// P2-1 downgrade target: no bound schema; the class must be counted and its
		// param.* must survive the build untouched.
		SceneAssetMaterial unboundMaterialAsset;
		unboundMaterialAsset.id = 3;
		unboundMaterialAsset.className = "Anisotropic";
		unboundMaterialAsset.name = "Anisotropic Unbound";
		unboundMaterialAsset.parameters.setFloat("anisotropy", 0.5f);
		asset.materials.push_back(unboundMaterialAsset);

		// P2-6: [scene.asset.N] manifest rows for every external file this
		// document references. The real files carry an FNV-1a content hash; the
		// intentionally missing texture keeps an empty hash (it was already gone
		// when the document was written).
		SceneAssetAssetManifest windowAsset;
		windowAsset.id = 1;
		windowAsset.kind = "texture";
		windowAsset.path = "Texture/window.png";
		windowAsset.handle = windowTexture.value;
		windowAsset.hash = SceneAsset::fileHash("Texture/window.png");
		asset.assets.push_back(windowAsset);

		SceneAssetAssetManifest missingAsset;
		missingAsset.id = 2;
		missingAsset.kind = "texture";
		missingAsset.path = "Texture/missing_texture.png";
		missingAsset.handle = missingTexture.value;
		asset.assets.push_back(missingAsset);

		SceneAssetAssetManifest grassAsset;
		grassAsset.id = 3;
		grassAsset.kind = "mesh";
		grassAsset.path = "fbx/grass.fbx";
		grassAsset.handle = grassMesh.value;
		grassAsset.hash = SceneAsset::fileHash("fbx/grass.fbx");
		asset.assets.push_back(grassAsset);

		SceneAssetObject root;
		root.id = 1;
		root.className = "Mesh";
		root.name = "Root";
		root.geometry = 1;
		root.material = 1;
		asset.objects.push_back(root);

		SceneAssetObject child;
		child.id = 2;
		child.className = "Object";
		child.name = "Child";
		child.parent = 1;
		child.position = GLengine::Vector3(2.0f, 0.0f, 0.0f);
		child.rotation = GLengine::Vector3(0.0f, 45.0f, 0.0f);
		child.scale = GLengine::Vector3(0.5f, 0.5f, 0.5f);
		asset.objects.push_back(child);

		SceneAssetObject grandchild;
		grandchild.id = 3;
		grandchild.className = "Object";
		grandchild.name = "Grandchild";
		grandchild.parent = 2;
		grandchild.position = GLengine::Vector3(0.0f, 1.0f, 0.0f);
		asset.objects.push_back(grandchild);

		SceneAssetObject sibling;
		sibling.id = 4;
		sibling.className = "Actor";
		sibling.name = "Sibling";
		sibling.position = GLengine::Vector3(-3.0f, 0.5f, 1.0f);
		asset.objects.push_back(sibling);

		// P2-1: second mesh, parented under Sibling, bound to the Phong material.
		SceneAssetObject hull;
		hull.id = 5;
		hull.className = "Mesh";
		hull.name = "Hull";
		hull.castShadow = false;
		hull.parent = 4;
		hull.geometry = 1;
		hull.material = 2;
		hull.position = GLengine::Vector3(0.0f, 0.0f, 2.0f);
		asset.objects.push_back(hull);

		// P2-3: two loaded-geometry meshes under Sibling. "Grass Patch" must import
		// the real fbx model; "Missing Model" must degrade to a plain actor.
		SceneAssetObject grassPatch;
		grassPatch.id = 6;
		grassPatch.className = "Mesh";
		grassPatch.name = "Grass Patch";
		grassPatch.castShadow = false;
		grassPatch.parent = 4;
		grassPatch.geometry = 2;
		grassPatch.material = 3;
		grassPatch.position = GLengine::Vector3(2.0f, 0.0f, 0.0f);
		asset.objects.push_back(grassPatch);

		SceneAssetObject missingModel;
		missingModel.id = 7;
		missingModel.className = "Mesh";
		missingModel.name = "Missing Model";
		missingModel.parent = 4;
		missingModel.geometry = 3;
		missingModel.material = 3;
		missingModel.position = GLengine::Vector3(-2.0f, 0.0f, 0.0f);
		asset.objects.push_back(missingModel);

		SceneAssetLight light;
		light.id = 1;
		light.className = "PointLight";
		light.name = "Key Light";
		light.parent = 1;
		light.position = GLengine::Vector3(0.0f, 1.5f, 0.0f);
		light.color = GLengine::Vector3(1.0f, 0.9f, 0.75f);
		light.intensity = 2.5f;
		light.specularIntensity = 0.75f;
		light.k0 = 1.0f;
		light.k1 = 0.2f;
		light.k2 = 0.05f;
		light.castShadow = false;
		asset.lights.push_back(light);

		SceneAssetCamera camera;
		camera.id = 1;
		camera.className = "PerspectiveCamera";
		camera.name = "Main Camera";
		camera.position = GLengine::Vector3(0.0f, 1.5f, 6.0f);
		camera.up = GLengine::Vector3(0.0f, 1.0f, 0.0f);
		camera.right = GLengine::Vector3(1.0f, 0.0f, 0.0f);
		camera.fov = 55.0f;
		camera.aspect = 16.0f / 9.0f;
		camera.nearClip = 0.25f;
		camera.farClip = 750.0f;
		asset.cameras.push_back(camera);

		std::string error;
		const std::string text = asset.toText();
		SceneAsset parsed;
		const bool parseOk = SceneAsset::fromText(text, parsed, &error);
		const bool textEqual = parseOk && parsed == asset;

		GLengine::World* world = context.engineAttachments.engineWorld;
		SceneAssetBuildStats stats{};
		SceneAsset reloaded;
		bool writeOk = false;
		bool readOk = false;
		bool buildOk = false;
		if (world == nullptr)
		{
			error = "no engine world";
		}
		else
		{
			writeOk = asset.write(path, &error);
			readOk = writeOk && SceneAsset::read(path, reloaded, &error);
			if (readOk)
			{
				SceneAssetBuildContext buildContext;
				buildContext.renderer = context.renderResources.renderer().get();
				buildContext.assets = &assetRegistry;
				buildOk = SceneAssetWorldBuilder::build(reloaded, *world, buildContext, &stats, &error);
			}
		}
		const bool fileEqual = readOk && reloaded == asset;

		SceneAssetBuildStats expected{};
		expected.actorsCreated = 9;
		expected.componentsCreated = 9;
		expected.roots = 3;
		expected.parentLinks = 6;
		expected.meshesCreated = 3;
		expected.materialsCreated = 3;
		expected.unsupportedMaterials = 1;
		expected.materialErrors = 0;
		expected.textureSlots = 8;
		expected.textureRefs = 2;
		expected.missingTextures = 1;
		expected.loadedMeshes = 1;
		// P2-5: the only unresolved references in the valid document are the two
		// intentionally dangling files (one texture, one loaded geometry).
		expected.unresolvedRefs = 2;
		expected.unresolvedMissingDeclarations = 0;
		expected.unresolvedMissingFiles = 2;
		expected.unresolvedMissingHandles = 0;
		expected.unresolvedDetails.push_back(
			"missing file: material id=1 texture.normal=Texture/missing_texture.png");
		expected.unresolvedDetails.push_back(
			"missing file: geometry id=3 path=fbx/missing_model.fbx");
		// P2-6: all three manifest rows register back into the build registry; the
		// missing texture is the only drift (its row has no hash to compare).
		expected.assetsRegistered = 3;
		expected.assetHashMismatches = 0;
		expected.assetMissingFiles = 1;
		expected.assetDiagnostics.push_back(
			"missing file: manifest asset id=2 path=Texture/missing_texture.png");
		expected.skippedMeshes = 1;
		expected.lightsCreated = 1;
		expected.camerasCreated = 1;
		// F2-5: every object, light and camera actor gets both a component and an
		// actor persistentId; the document has no [scene.ids], so the next free
		// ids are derived from the live maximum and reported as remapped.
		expected.idAssigned = 18;
		expected.idRemapped = 3;
		expected.idsNextAvailable = "object=8,light=2,camera=2";
		const bool statsOk = buildOk && stats == expected;

		const GLengine::Level* level = buildOk ? world->getPersistentLevel() : nullptr;
		const auto findActor = [level](const std::string& name) -> const GLengine::Actor*
		{
			if (level == nullptr)
			{
				return nullptr;
			}
			for (const auto& actor : level->getActors())
			{
				if (actor && actor->getName() == name)
				{
					return actor.get();
				}
			}
			return nullptr;
		};
		const GLengine::Actor* rootActor = findActor("Root");
		const GLengine::Actor* childActor = findActor("Child");
		const GLengine::Actor* grandchildActor = findActor("Grandchild");
		const GLengine::Actor* siblingActor = findActor("Sibling");
		const GLengine::Actor* hullActor = findActor("Hull");
		const GLengine::Actor* grassPatchActor = findActor("Grass Patch");
		const GLengine::Actor* missingModelActor = findActor("Missing Model");
		const GLengine::Actor* lightActor = findActor("Key Light");
		const GLengine::Actor* cameraActor = findActor("Main Camera");

		const auto componentOf = [](const GLengine::Actor* actor) -> const GLengine::SceneComponent*
		{
			return actor != nullptr ? actor->getRootComponent() : nullptr;
		};
		const GLengine::SceneComponent* rootComponent = componentOf(rootActor);
		const GLengine::SceneComponent* childComponent = componentOf(childActor);
		const GLengine::SceneComponent* grandchildComponent = componentOf(grandchildActor);
		const GLengine::SceneComponent* siblingComponent = componentOf(siblingActor);
		const GLengine::SceneComponent* hullComponent = componentOf(hullActor);
		const GLengine::SceneComponent* grassPatchComponent = componentOf(grassPatchActor);
		const GLengine::SceneComponent* missingModelComponent = componentOf(missingModelActor);
		const GLengine::SceneComponent* lightComponent = componentOf(lightActor);
		const GLengine::SceneComponent* cameraComponent = componentOf(cameraActor);

		const bool hierarchyOk = buildOk
			&& rootComponent != nullptr
			&& childComponent != nullptr
			&& childComponent->getParent() == rootComponent
			&& grandchildComponent != nullptr
			&& grandchildComponent->getParent() == childComponent
			&& siblingComponent != nullptr
			&& siblingComponent->getParent() == nullptr
			&& hullComponent != nullptr
			&& hullComponent->getParent() == siblingComponent
			&& grassPatchComponent != nullptr
			&& grassPatchComponent->getParent() == siblingComponent
			&& missingModelComponent != nullptr
			&& missingModelComponent->getParent() == siblingComponent
			&& siblingComponent->getChildren().size() == 3u
			&& lightComponent != nullptr
			&& lightComponent->getParent() == rootComponent
			&& cameraComponent != nullptr
			&& cameraComponent->getParent() == nullptr
			&& rootComponent->getChildren().size() == 2u;

		bool transformsOk = false;
		if (childComponent != nullptr && grandchildComponent != nullptr && siblingComponent != nullptr)
		{
			const GLengine::Transform& childTransform = childComponent->getRelativeTransform();
			const GLengine::Transform& grandchildTransform = grandchildComponent->getRelativeTransform();
			const GLengine::Transform& siblingTransform = siblingComponent->getRelativeTransform();
			transformsOk =
				nearlyEqual(childTransform.location.x, 2.0f)
				&& nearlyEqual(childTransform.rotation.y, 45.0f)
				&& nearlyEqual(childTransform.scale.x, 0.5f)
				&& nearlyEqual(grandchildTransform.location.y, 1.0f)
				&& nearlyEqual(siblingTransform.location.x, -3.0f)
				&& nearlyEqual(siblingTransform.location.y, 0.5f)
				&& nearlyEqual(lightComponent->getRelativeTransform().location.y, 1.5f)
				&& nearlyEqual(cameraComponent->getRelativeTransform().location.z, 6.0f);
		}

		bool lightFieldsOk = false;
		if (lightActor != nullptr && lightActor->getRootComponent() != nullptr)
		{
			const GLengine::LightActor* lightActorTyped = dynamic_cast<const GLengine::LightActor*>(lightActor);
			const std::shared_ptr<GLframework::Light> lightObject =
				lightActorTyped != nullptr ? lightActorTyped->getLightComponent()->getLight() : nullptr;
			const GLframework::PointLight* pointLight =
				dynamic_cast<const GLframework::PointLight*>(lightObject.get());
			lightFieldsOk = pointLight != nullptr
				&& nearlyEqual(pointLight->getColor().x, 1.0f)
				&& nearlyEqual(pointLight->getColor().y, 0.9f)
				&& nearlyEqual(pointLight->getColor().z, 0.75f)
				&& nearlyEqual(pointLight->getIntensity(), 2.5f)
				&& nearlyEqual(pointLight->getSpecularIntensity(), 0.75f)
				&& nearlyEqual(pointLight->getK0(), 1.0f)
				&& nearlyEqual(pointLight->getK1(), 0.2f)
				&& nearlyEqual(pointLight->getK2(), 0.05f)
				&& !pointLight->getCastShadow();
		}

		bool cameraFieldsOk = false;
		if (cameraActor != nullptr && cameraComponent != nullptr)
		{
			const GLengine::CameraActor* cameraActorTyped = dynamic_cast<const GLengine::CameraActor*>(cameraActor);
			const Camera* cameraObject =
				cameraActorTyped != nullptr ? cameraActorTyped->getCameraComponent()->getCamera() : nullptr;
			const PerspectiveCamera* perspectiveCamera = dynamic_cast<const PerspectiveCamera*>(cameraObject);
			cameraFieldsOk = perspectiveCamera != nullptr
				&& nearlyEqual(perspectiveCamera->mFovy, 55.0f)
				&& nearlyEqual(perspectiveCamera->mAspect, 16.0f / 9.0f)
				&& nearlyEqual(perspectiveCamera->mNear, 0.25f)
				&& nearlyEqual(perspectiveCamera->mFar, 750.0f)
				&& nearlyEqual(perspectiveCamera->mPosition.y, 1.5f)
				&& nearlyEqual(perspectiveCamera->mPosition.z, 6.0f);
		}

		// P2-1: one PBR and one Phong material must dispatch to the matching class,
		// apply param.* through the field registry and capture the same values back
		// from the built instances. The unbound third class is counted, not fatal, and
		// its param.* must still be in the document after the build.
		const auto shadowMatches = [&findActor](const char* name, bool expected)
		{
			const auto* actor = dynamic_cast<const GLengine::MeshActor*>(findActor(name));
			const auto* component = actor ? actor->getMeshComponent() : nullptr;
			return component && component->getMesh() && component->getMesh()->getCastShadow() == expected;
		};
		const bool meshCastShadowOk = shadowMatches("Root", true)
			&& shadowMatches("Hull", false) && shadowMatches("Grass Patch", false);
		const auto meshMaterialOf = [&findActor](const char* name) -> std::shared_ptr<GLframework::Material>
		{
			const GLengine::Actor* actor = findActor(name);
			const GLengine::MeshActor* meshActor = dynamic_cast<const GLengine::MeshActor*>(actor);
			if (meshActor == nullptr || meshActor->getMeshComponent() == nullptr)
			{
				return nullptr;
			}
			const std::shared_ptr<GLframework::Mesh>& mesh = meshActor->getMeshComponent()->getMesh();
			return mesh != nullptr ? mesh->getMaterial() : nullptr;
		};
		const std::shared_ptr<GLframework::Material> rootMaterial = meshMaterialOf("Root");
		const std::shared_ptr<GLframework::Material> hullMaterial = meshMaterialOf("Hull");
		const bool rootMaterialClassOk = rootMaterial != nullptr
			&& dynamic_pointer_cast<GLframework::PBRMaterial>(rootMaterial) != nullptr
			&& rootMaterial->getMaterialType() == GLframework::MaterialType::PBRMaterial;
		const bool hullMaterialClassOk = hullMaterial != nullptr
			&& dynamic_pointer_cast<GLframework::PhongMaterial>(hullMaterial) != nullptr
			&& hullMaterial->getMaterialType() == GLframework::MaterialType::PhongMaterial;

		std::set<int> builtMaterialTypes;
		if (level != nullptr)
		{
			for (const auto& actor : level->getActors())
			{
				const GLengine::MeshActor* meshActor = dynamic_cast<const GLengine::MeshActor*>(actor.get());
				if (meshActor == nullptr || meshActor->getMeshComponent() == nullptr)
				{
					continue;
				}
				const std::shared_ptr<GLframework::Mesh>& mesh = meshActor->getMeshComponent()->getMesh();
				if (mesh != nullptr && mesh->getMaterial() != nullptr)
				{
					builtMaterialTypes.insert(static_cast<int>(mesh->getMaterial()->getMaterialType()));
				}
			}
		}

		std::string materialDispatchDetail;
		const bool rootMaterialFieldsOk = rootMaterial != nullptr
			&& materialFieldsRoundTrip(
				*rootMaterial,
				asset.materials[0].parameters,
				asset.materials[0].name,
				&materialDispatchDetail);
		const bool hullMaterialFieldsOk = hullMaterial != nullptr
			&& materialFieldsRoundTrip(
				*hullMaterial,
				asset.materials[1].parameters,
				asset.materials[1].name,
				&materialDispatchDetail);
		const bool unboundParamsPreserved = readOk
			&& reloaded.materials.size() == 3u
			&& reloaded.materials[2].className == "Anisotropic"
			&& reloaded.materials[2].parameters.find("anisotropy") != nullptr;
		const bool materialDispatchOk = buildOk
			&& statsOk
			&& rootMaterialClassOk
			&& hullMaterialClassOk
			&& rootMaterialFieldsOk
			&& hullMaterialFieldsOk
			&& builtMaterialTypes.size() == 2u
			&& unboundParamsPreserved;

		// P2-2: the two bound classes expose eight texture slots (six PBR, two
		// Phong). The document fills three of them: PBR albedo (real asset handle),
		// PBR normal (handle to a missing file, downgraded) and Phong specularMask
		// (real handle). Texture::createTexture caches by path, so the shared window
		// texture must be the very same object in both materials.
		std::string textureDetail;
		bool textureRoundTripOk = false;
		if (rootMaterial != nullptr && hullMaterial != nullptr)
		{
			const std::shared_ptr<GLframework::PBRMaterial> rootPbr =
				dynamic_pointer_cast<GLframework::PBRMaterial>(rootMaterial);
			std::shared_ptr<GLframework::Texture> albedoTexture;
			std::shared_ptr<GLframework::Texture> normalTexture;
			if (rootPbr != nullptr)
			{
				const auto slots = rootPbr->getTextureSlots();
				if (slots[0].texture != nullptr)
				{
					albedoTexture = *slots[0].texture;
				}
				if (slots[4].texture != nullptr)
				{
					normalTexture = *slots[4].texture;
				}
			}
			const GLframework::PhongMaterial* hullPhong =
				dynamic_cast<const GLframework::PhongMaterial*>(hullMaterial.get());
			std::shared_ptr<GLframework::Texture> specularMask;
			if (hullPhong != nullptr)
			{
				const GLframework::PhongSurfaceRuntimeState surface = hullPhong->surfaceState();
				if (surface.specularMaskTexture != nullptr)
				{
					specularMask = *surface.specularMaskTexture;
				}
			}
			const bool albedoOk = albedoTexture != nullptr
				&& albedoTexture->getSourcePath() == "Texture/window.png";
			const bool missingSlotEmpty = normalTexture == nullptr;
			const bool specularMaskOk = specularMask != nullptr
				&& specularMask->getSourcePath() == "Texture/window.png";
			const bool cacheReused = albedoOk && specularMaskOk && albedoTexture == specularMask;
			textureRoundTripOk = buildOk
				&& statsOk
				&& textureRegistryOk
				&& albedoOk
				&& missingSlotEmpty
				&& specularMaskOk
				&& cacheReused;
			if (!textureRoundTripOk)
			{
				textureDetail = "texture registry="
					+ std::string(textureRegistryOk ? "ok" : "bad")
					+ ", albedo=" + (albedoOk ? "ok" : "bad")
					+ ", missingSlotEmpty=" + std::string(missingSlotEmpty ? "yes" : "no")
					+ ", specularMask=" + (specularMaskOk ? "ok" : "bad")
					+ ", cacheReused=" + std::string(cacheReused ? "yes" : "no")
					+ ", refs=" + std::to_string(stats.textureRefs)
					+ ", missing=" + std::to_string(stats.missingTextures);
			}
		}
		else
		{
			textureDetail = "bound materials missing";
		}

		// P2-3: a loaded geometry is imported through assimp once per resolved path
		// and reused; a missing file degrades to a plain actor instead of crashing.
		// The document keeps the loaded kind and the original reference, and a
		// second import of the same file must produce the same topology and bounds.
		std::string geometryDetail;
		bool geometryRoundTripOk = false;
		const auto meshGeometryOf = [&findActor](const char* name) -> std::shared_ptr<GLframework::Geometry>
		{
			const GLengine::Actor* actor = findActor(name);
			const GLengine::MeshActor* meshActor = dynamic_cast<const GLengine::MeshActor*>(actor);
			if (meshActor == nullptr || meshActor->getMeshComponent() == nullptr)
			{
				return nullptr;
			}
			const std::shared_ptr<GLframework::Mesh>& mesh = meshActor->getMeshComponent()->getMesh();
			return mesh != nullptr ? mesh->getGeometry() : nullptr;
		};
		const std::shared_ptr<GLframework::Geometry> grassBuiltGeometry =
			meshGeometryOf("Grass Patch");
		const bool grassObjectOk = grassPatchActor != nullptr
			&& dynamic_cast<const GLengine::MeshActor*>(grassPatchActor) != nullptr;
		const bool missingDowngraded = missingModelActor != nullptr
			&& dynamic_cast<const GLengine::MeshActor*>(missingModelActor) == nullptr;
		bool grassVerticesOk = false;
		bool grassBoundsOk = false;
		bool secondImportOk = false;
		bool loadedDocumentOk = false;
		if (grassBuiltGeometry != nullptr)
		{
			grassVerticesOk = grassBuiltGeometry->getVertexCount() > 0
				&& grassBuiltGeometry->getIndicesCount() > 0;
			const auto boundsMin = grassBuiltGeometry->getBoundsMin();
			const auto boundsMax = grassBuiltGeometry->getBoundsMax();
			const auto extent = boundsMax - boundsMin;
			const float diagonal = std::sqrt(
				extent.x * extent.x + extent.y * extent.y + extent.z * extent.z);
			grassBoundsOk = diagonal > 0.01f;
		}
		if (reloaded.geometries.size() == 3u)
		{
			loadedDocumentOk = reloaded.geometries[1].source.kind
					== GLengine::Serialization::GeometryKind::Loaded
				&& reloaded.geometries[1].source.path == grassMesh.value
				&& reloaded.geometries[2].source.kind
					== GLengine::Serialization::GeometryKind::Loaded
				&& reloaded.geometries[2].source.path == "fbx/missing_model.fbx";
		}
		if (grassBuiltGeometry != nullptr && grassBoundsOk)
		{
			std::string secondError;
			const std::shared_ptr<GLframework::Shader> pbrShader =
				context.renderResources.renderer() != nullptr
				? context.renderResources.renderer()->getShader(
					GLframework::MaterialType::PBRMaterial)
				: nullptr;
			GLengine::Serialization::GeometrySource secondSource =
				GLengine::Serialization::GeometrySource::loaded("fbx/grass.fbx");
			const std::shared_ptr<GLframework::Geometry> secondGeometry =
				pbrShader != nullptr ? secondSource.rebuild(pbrShader, &secondError) : nullptr;
			secondImportOk = secondGeometry != nullptr
				&& secondGeometry->getVertexCount() == grassBuiltGeometry->getVertexCount()
				&& secondGeometry->getIndicesCount() == grassBuiltGeometry->getIndicesCount()
				&& boundsMatch(secondGeometry, grassBuiltGeometry);
			if (!secondImportOk)
			{
				geometryDetail = "second import: " + secondError;
			}
		}
		geometryRoundTripOk = buildOk
			&& statsOk
			&& grassObjectOk
			&& missingDowngraded
			&& grassVerticesOk
			&& grassBoundsOk
			&& secondImportOk
			&& loadedDocumentOk
			&& stats.loadedMeshes == 1;
		if (!geometryRoundTripOk && geometryDetail.empty())
		{
			geometryDetail = "grass="
				+ std::string(grassBuiltGeometry != nullptr ? "ok" : "missing")
				+ ", vertices=" + std::string(grassVerticesOk ? "ok" : "bad")
				+ ", bounds=" + std::string(grassBoundsOk ? "ok" : "bad")
				+ ", secondImport=" + std::string(secondImportOk ? "ok" : "bad")
				+ ", loadedDoc=" + std::string(loadedDocumentOk ? "ok" : "bad")
				+ ", downgrade=" + std::string(missingDowngraded ? "ok" : "bad")
				+ ", skipped=" + std::to_string(stats.skippedMeshes)
				+ ", loaded=" + std::to_string(stats.loadedMeshes);
		}

		// P2-5: two-phase reference resolution. Phase one collects declaration
		// tables for the whole document, so a forward reference resolves exactly
		// like a backward one; phase two counts and records every reference that
		// cannot resolve (missing declaration / missing handle / missing file)
		// while keeping the nodes in the world.
		SceneAsset forwardAsset;
		forwardAsset.name = "Forward Reference";
		SceneAssetObject forwardObject;
		forwardObject.id = 1;
		forwardObject.className = "Mesh";
		forwardObject.name = "Forward Mesh";
		forwardObject.geometry = 1;
		forwardObject.material = 1;
		forwardAsset.objects.push_back(forwardObject);
		SceneAssetGeometry forwardGeometry;
		forwardGeometry.id = 1;
		forwardGeometry.source = GLengine::Serialization::GeometrySource::sphere(0.5f, 12, 16);
		forwardAsset.geometries.push_back(forwardGeometry);
		SceneAssetMaterial forwardMaterial;
		forwardMaterial.id = 1;
		forwardMaterial.className = "PBR";
		forwardMaterial.name = "Forward Material";
		forwardMaterial.parameters.setFloat("roughness", 0.4f);
		forwardAsset.materials.push_back(forwardMaterial);
		GLengine::World forwardWorld("Forward Ref Verification");
		SceneAssetBuildContext subContext;
		subContext.renderer = context.renderResources.renderer().get();
		subContext.assets = &assetRegistry;
		SceneAssetBuildStats forwardStats;
		std::string forwardError;
		const bool forwardBuildOk = SceneAssetWorldBuilder::build(
			forwardAsset, forwardWorld, subContext, &forwardStats, &forwardError);
		const bool forwardRefOk = forwardBuildOk
			&& forwardStats.meshesCreated == 1
			&& forwardStats.unresolvedRefs == 0;

		SceneAsset danglingAsset;
		danglingAsset.name = "Dangling References";
		SceneAssetObject danglingObject;
		danglingObject.id = 1;
		danglingObject.className = "Mesh";
		danglingObject.name = "Dangling Mesh";
		danglingObject.geometry = 99;
		danglingObject.material = 98;
		danglingAsset.objects.push_back(danglingObject);
		SceneAssetGeometry danglingGeometry;
		danglingGeometry.id = 2;
		danglingGeometry.source =
			GLengine::Serialization::GeometrySource::loaded("asset:mesh:verify:not-registered");
		danglingAsset.geometries.push_back(danglingGeometry);
		SceneAssetGeometry missingLoadedGeometry;
		missingLoadedGeometry.id = 3;
		missingLoadedGeometry.source =
			GLengine::Serialization::GeometrySource::loaded("fbx/also_missing.fbx");
		danglingAsset.geometries.push_back(missingLoadedGeometry);
		SceneAssetMaterial danglingMaterial;
		danglingMaterial.id = 1;
		danglingMaterial.className = "PBR";
		danglingMaterial.name = "Dangling Material";
		danglingMaterial.parameters.setString("texture.albedo", "asset:texture:verify:not-registered");
		danglingMaterial.parameters.setString("texture.roughness", "Texture/nope.png");
		danglingAsset.materials.push_back(danglingMaterial);
		GLengine::World danglingWorld("Dangling Ref Verification");
		SceneAssetBuildStats danglingStats;
		std::string danglingError;
		const bool danglingBuildOk = SceneAssetWorldBuilder::build(
			danglingAsset, danglingWorld, subContext, &danglingStats, &danglingError);
		// object->geometry 99 and object->material 98 are undeclared (2), the two
		// "asset:" handles are unknown (2) and the two raw paths are missing (2).
		const bool danglingRefOk = danglingBuildOk
			&& danglingStats.unresolvedRefs == 6
			&& danglingStats.unresolvedMissingDeclarations == 2
			&& danglingStats.unresolvedMissingHandles == 2
			&& danglingStats.unresolvedMissingFiles == 2
			&& danglingStats.unresolvedDetails.size() == 6u
			&& danglingStats.skippedMeshes == 1;

		// P2-6: manifest drift. A scratch copy of a real texture is written into a
		// fresh document with the hash of the ORIGINAL file, so the build must
		// report one hash mismatch; a second row points at a file that never
		// exists, adding one missing-file diagnostic. Neither is fatal.
		std::error_code copyError;
		const std::string tamperedCopyPath = "out/p2_6_tampered_window.png";
		bool tamperedCopyOk = std::filesystem::copy_file(
			"Texture/window.png",
			tamperedCopyPath,
			std::filesystem::copy_options::overwrite_existing,
			copyError);
		if (tamperedCopyOk)
		{
			// Append one byte: a plain copy keeps the same bytes and would pass the
			// hash check, which is exactly what the negative case must not do.
			std::ofstream tamperStream(tamperedCopyPath, std::ios::binary | std::ios::app);
			if (tamperStream)
			{
				tamperStream.put('P');
				tamperedCopyOk = tamperStream.good();
			}
			else
			{
				tamperedCopyOk = false;
			}
		}

		SceneAsset tamperAsset;
		tamperAsset.name = "Asset Manifest Tamper";
		SceneAssetAssetManifest tamperedRow;
		tamperedRow.id = 1;
		tamperedRow.kind = "texture";
		tamperedRow.path = tamperedCopyPath;
		tamperedRow.handle = makeAssetHandle(
			AssetKind::Texture, "verify", { "tampered" }).value;
		tamperedRow.hash = SceneAsset::fileHash("Texture/window.png");
		tamperAsset.assets.push_back(tamperedRow);
		SceneAssetAssetManifest tamperedMissingRow;
		tamperedMissingRow.id = 2;
		tamperedMissingRow.kind = "texture";
		tamperedMissingRow.path = "Texture/p2_6_never_exists.png";
		tamperedMissingRow.handle = makeAssetHandle(
			AssetKind::Texture, "verify", { "never" }).value;
		tamperAsset.assets.push_back(tamperedMissingRow);

		AssetRegistry tamperRegistry;
		SceneAssetBuildContext tamperContext;
		tamperContext.renderer = context.renderResources.renderer().get();
		tamperContext.assets = &tamperRegistry;
		GLengine::World tamperWorld("Asset Manifest Tamper Verification");
		SceneAssetBuildStats tamperStats;
		std::string tamperError;
		const bool tamperBuildOk = tamperedCopyOk
			&& SceneAssetWorldBuilder::build(
				tamperAsset, tamperWorld, tamperContext, &tamperStats, &tamperError);
		std::filesystem::remove(tamperedCopyPath, copyError);

		const bool assetManifestOk = buildOk
			&& statsOk
			&& stats.assetsRegistered == 3
			&& stats.assetHashMismatches == 0
			&& stats.assetMissingFiles == 1
			&& stats.assetDiagnostics.size() == 1u
			&& tamperBuildOk
			&& tamperStats.assetsRegistered == 2
			&& tamperStats.assetHashMismatches == 1
			&& tamperStats.assetMissingFiles == 1
			&& tamperStats.assetDiagnostics.size() == 2u
			&& tamperRegistry.countByKind(AssetKind::Texture) == 2;
		std::string assetManifestDetail;
		if (!assetManifestOk)
		{
			assetManifestDetail = "main=" + std::to_string(stats.assetsRegistered)
				+ "/" + std::to_string(stats.assetHashMismatches)
				+ "/" + std::to_string(stats.assetMissingFiles)
				+ ", tamper=" + std::to_string(tamperStats.assetsRegistered)
				+ "/" + std::to_string(tamperStats.assetHashMismatches)
				+ "/" + std::to_string(tamperStats.assetMissingFiles)
				+ ", tamperBuild=" + (tamperBuildOk ? "ok" : "bad")
				+ (tamperStats.assetDiagnostics.empty() ? std::string{}
					: ", tamperDiag=" + tamperStats.assetDiagnostics.front());
		}

		const bool unresolvedOk = buildOk
			&& statsOk
			&& stats.unresolvedRefs == 2
			&& stats.unresolvedMissingDeclarations == 0
			&& stats.unresolvedMissingFiles == 2
			&& stats.unresolvedMissingHandles == 0
			&& stats.unresolvedDetails.size() == 2u
			&& forwardRefOk
			&& danglingRefOk;
		std::string unresolvedDetail;
		if (!unresolvedOk)
		{
			unresolvedDetail = "main=" + std::to_string(stats.unresolvedRefs)
				+ "/" + std::to_string(stats.unresolvedMissingDeclarations)
				+ "/" + std::to_string(stats.unresolvedMissingHandles)
				+ "/" + std::to_string(stats.unresolvedMissingFiles)
				+ ", forward=" + (forwardRefOk ? "ok" : "bad")
				+ ", dangling=" + (danglingRefOk ? "ok" : "bad");
		}

		// P2-0: material type field registry round trip. Capture five non-default
		// fields of a PBRMaterial, apply them to a fresh instance and compare the
		// values field by field; no rendering behavior is involved.
		const MaterialFieldRegistry& materialFieldRegistry = MaterialFieldRegistry::instance();
		const bool materialTypesOk = materialFieldRegistry.typeCount() == 21u
			&& materialFieldRegistry.supportedTypeCount() == 2u
			&& materialFieldRegistry.unsupportedTypeCount() == 19u;

		GLframework::PBRMaterial materialSource;
		materialSource.setAlbedo(glm::vec3(0.25f, 0.5f, 0.75f));
		materialSource.setRoughness(0.35f);
		GLframework::PBRTextureChannelInput sourceChannels;
		sourceChannels.metallicMapChannel = 2;
		materialSource.setTextureChannels(sourceChannels);
		materialSource.setUseAlphaMask(true);
		materialSource.setAlphaCutoff(0.3f);

		PropertyBag materialFields;
		const bool materialCaptureOk = captureFields(materialSource, materialFields);

		GLframework::PBRMaterial materialTarget;
		std::string materialError;
		const bool materialApplyOk = applyFields(materialTarget, materialFields, &materialError);

		PropertyBag unknownMaterialField;
		unknownMaterialField.setFloat("notAField", 1.0f);
		const bool materialUnknownRejected = !applyFields(materialTarget, unknownMaterialField, &materialError);

		const GLframework::PBRSurfaceRuntimeState targetSurface = materialTarget.surfaceState();
		const GLframework::PBRTextureChannelRuntimeState targetChannels = materialTarget.textureChannelState();
		const GLframework::PBRAlphaMaskRuntimeState targetAlphaMask = materialTarget.alphaMaskState();
		const bool materialRoundTripOk = materialTypesOk
			&& materialCaptureOk
			&& materialApplyOk
			&& materialUnknownRejected
			&& materialFields.size() == 5u
			&& nearlyEqual(targetSurface.albedo.x, 0.25f)
			&& nearlyEqual(targetSurface.albedo.y, 0.5f)
			&& nearlyEqual(targetSurface.albedo.z, 0.75f)
			&& nearlyEqual(targetSurface.roughness, 0.35f)
			&& targetChannels.metallicMapChannel == 2
			&& targetAlphaMask.useAlphaMask
			&& nearlyEqual(targetAlphaMask.alphaCutoff, 0.3f);

		const bool passed = parseOk && textEqual && fileEqual && writeOk
			&& statsOk && hierarchyOk && transformsOk && lightFieldsOk && cameraFieldsOk
			&& meshCastShadowOk
			&& materialDispatchOk
			&& textureRoundTripOk
			&& geometryRoundTripOk
			&& unresolvedOk
			&& assetManifestOk
			&& materialRoundTripOk;

		std::string report = "Scene asset build stats: objects="
			+ std::to_string(asset.objects.size())
			+ ", lights=" + std::to_string(asset.lights.size())
			+ ", cameras=" + std::to_string(asset.cameras.size())
			+ ", actors=" + std::to_string(stats.actorsCreated)
			+ ", components=" + std::to_string(stats.componentsCreated)
			+ ", roots=" + std::to_string(stats.roots)
			+ ", parentLinks=" + std::to_string(stats.parentLinks)
			+ ", meshes=" + std::to_string(stats.meshesCreated)
			+ ", skippedMeshes=" + std::to_string(stats.skippedMeshes)
			+ ", unsupported=" + std::to_string(
				stats.unsupportedObjects + stats.unsupportedLights + stats.unsupportedCameras)
			+ ", textEqual=" + (textEqual ? "yes" : "no")
			+ ", fileEqual=" + (fileEqual ? "yes" : "no")
			+ ", hierarchy=" + (hierarchyOk ? "yes" : "no")
			+ ", transforms=" + (transformsOk ? "yes" : "no")
			+ ", lightFields=" + (lightFieldsOk ? "yes" : "no")
			+ ", cameraFields=" + (cameraFieldsOk ? "yes" : "no")
			+ ", materialTypes=" + std::to_string(materialFieldRegistry.supportedTypeCount())
			+ "/" + std::to_string(materialFieldRegistry.typeCount())
			+ ", materialFields=" + std::to_string(materialFields.size())
			+ ", materialRoundTrip=" + (materialRoundTripOk ? "yes" : "no")
			+ ", materialClasses=" + std::to_string(builtMaterialTypes.size())
			+ ", meshCastShadow=" + (meshCastShadowOk ? "yes" : "no")
			+ ", materialDispatchRoundTrip=" + (materialDispatchOk ? "yes" : "no")
			+ ", textureSlots=" + std::to_string(stats.textureSlots)
			+ ", textureRefs=" + std::to_string(stats.textureRefs)
			+ ", missingTextures=" + std::to_string(stats.missingTextures)
			+ ", textureRoundTrip=" + (textureRoundTripOk ? "yes" : "no")
			+ ", loadedMeshes=" + std::to_string(stats.loadedMeshes)
			+ ", geometryRoundTrip=" + (geometryRoundTripOk ? "yes" : "no")
			+ ", unresolvedRefs=" + std::to_string(stats.unresolvedRefs)
			+ ", unresolvedMissingDeclarations=" + std::to_string(stats.unresolvedMissingDeclarations)
			+ ", unresolvedMissingFiles=" + std::to_string(stats.unresolvedMissingFiles)
			+ ", unresolvedMissingHandles=" + std::to_string(stats.unresolvedMissingHandles)
			+ ", unresolvedForward=" + std::to_string(forwardStats.unresolvedRefs)
			+ ", unresolvedNegative=" + std::to_string(danglingStats.unresolvedRefs)
			+ ", assets=" + std::to_string(stats.assetsRegistered)
			+ ", assetHashMismatches=" + std::to_string(stats.assetHashMismatches)
			+ ", assetMissingFiles=" + std::to_string(stats.assetMissingFiles)
			+ ", assetTamperMismatches=" + std::to_string(tamperStats.assetHashMismatches)
			+ ", assetTamperMissing=" + std::to_string(tamperStats.assetMissingFiles)
			+ ", materials=" + std::to_string(stats.materialsCreated)
			+ ", unsupportedMaterials=" + std::to_string(stats.unsupportedMaterials)
			+ ", path=" + path
			+ ", passed=" + (passed ? "yes" : "no");
		if (!passed && !error.empty())
		{
			report += ", error=" + error;
		}
		if (!passed && !materialDispatchOk && !materialDispatchDetail.empty())
		{
			report += ", materialDetail=" + materialDispatchDetail;
		}
		if (!passed && !textureRoundTripOk && !textureDetail.empty())
		{
			report += ", textureDetail=" + textureDetail;
		}
		if (!passed && !geometryRoundTripOk && !geometryDetail.empty())
		{
			report += ", geometryDetail=" + geometryDetail;
		}
		if (!passed && !unresolvedOk && !unresolvedDetail.empty())
		{
			report += ", unresolvedDetail=" + unresolvedDetail;
		}
		if (!passed && !assetManifestOk && !assetManifestDetail.empty())
		{
			report += ", assetManifestDetail=" + assetManifestDetail;
		}
		reportLine(report);
		if (!passed)
		{
			GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
		}
	}

	// P2-4: a document-built engine World must map back to a render Scene with
	// the same mesh/light/camera counts the document declares and the build
	// stats report, so WorldSceneBuilder can replace the hand-assembled setup
	// scene. Cameras are counted only: the render camera stays a renderer
	// parameter and is not attached to the rendered Scene.
	void reportWorldSceneBuilder(GLframework::AppRuntimeContext& context)
	{
		using GLengine::Serialization::SceneAsset;
		using GLengine::Serialization::SceneAssetBuildContext;
		using GLengine::Serialization::SceneAssetBuildStats;
		using GLengine::Serialization::SceneAssetCamera;
		using GLengine::Serialization::SceneAssetGeometry;
		using GLengine::Serialization::SceneAssetLight;
		using GLengine::Serialization::SceneAssetMaterial;
		using GLengine::Serialization::SceneAssetObject;
		using GLengine::Serialization::SceneAssetAssetManifest;
		using GLengine::Serialization::SceneAssetWorldBuilder;
		using GLengine::Serialization::SceneSettings;

		const std::string path = "out/world_scene_builder.scene";

		SceneAsset asset;
		asset.id = "4e2b8d10";
		asset.name = "World Scene Builder Check";
		asset.generator = "verification";
		asset.generatorVersion = "1";
		SceneSettings settings;
		settings.writeTo(asset.settings);

		SceneAssetGeometry sphere;
		sphere.id = 1;
		sphere.source = GLengine::Serialization::GeometrySource::sphere(0.5f, 12, 18);
		asset.geometries.push_back(sphere);

		SceneAssetMaterial material;
		material.id = 1;
		material.className = "PBR";
		material.name = "World Mesh";
		material.parameters.setFloat("metallic", 0.25f);
		asset.materials.push_back(material);

		SceneAssetObject root;
		root.id = 1;
		root.className = "Mesh";
		root.name = "Root";
		root.geometry = 1;
		root.material = 1;
		asset.objects.push_back(root);

		SceneAssetObject peer;
		peer.id = 2;
		peer.className = "Mesh";
		peer.name = "Peer";
		peer.geometry = 1;
		peer.material = 1;
		peer.position = GLengine::Vector3(1.5f, 0.0f, -1.0f);
		asset.objects.push_back(peer);

		SceneAssetLight light;
		light.id = 1;
		light.className = "PointLight";
		light.name = "World Light";
		light.parent = 1;
		light.position = GLengine::Vector3(0.0f, 1.0f, 0.0f);
		light.color = GLengine::Vector3(1.0f, 0.9f, 0.8f);
		light.intensity = 2.0f;
		light.k0 = 1.0f;
		light.k1 = 0.2f;
		light.k2 = 0.05f;
		light.castShadow = false;
		asset.lights.push_back(light);

		SceneAssetCamera camera;
		camera.id = 1;
		camera.className = "PerspectiveCamera";
		camera.name = "World Camera";
		camera.position = GLengine::Vector3(0.0f, 1.0f, 5.0f);
		camera.up = GLengine::Vector3(0.0f, 1.0f, 0.0f);
		camera.right = GLengine::Vector3(1.0f, 0.0f, 0.0f);
		camera.fov = 60.0f;
		camera.aspect = 16.0f / 9.0f;
		camera.nearClip = 0.1f;
		camera.farClip = 500.0f;
		asset.cameras.push_back(camera);

		std::string error;
		const bool writeOk = asset.write(path, &error);
		SceneAsset reloaded;
		const bool readOk = writeOk && SceneAsset::read(path, reloaded, &error);

		GLengine::World world("World Scene Builder Verification");
		SceneAssetBuildStats buildStats{};
		bool buildOk = false;
		if (readOk)
		{
			SceneAssetBuildContext buildContext;
			buildContext.renderer = context.renderResources.renderer().get();
			buildOk = SceneAssetWorldBuilder::build(reloaded, world, buildContext, &buildStats, &error);
		}

		const std::shared_ptr<GLframework::Scene> scene =
			std::make_shared<GLframework::Scene>();
		scene->setName("World Scene Builder");
		GL_SCENE::WorldSceneBuildStats sceneStats{};
		if (buildOk)
		{
			sceneStats = GL_SCENE::WorldSceneBuilder::build(world, scene);
		}

		const int declaredMeshes = static_cast<int>(std::count_if(
			reloaded.objects.begin(),
			reloaded.objects.end(),
			[](const SceneAssetObject& object) { return object.className == "Mesh"; }));
		const int declaredLights = static_cast<int>(reloaded.lights.size());
		const int declaredCameras = static_cast<int>(reloaded.cameras.size());

		const bool declarationOk = buildOk
			&& sceneStats.meshObjects == declaredMeshes
			&& sceneStats.lightObjects == declaredLights
			&& sceneStats.cameraObjects == declaredCameras;
		const bool buildMatchOk = buildOk
			&& sceneStats.meshObjects == buildStats.meshesCreated
			&& sceneStats.lightObjects == buildStats.lightsCreated
			&& sceneStats.cameraObjects == buildStats.camerasCreated;
		const bool graphOk = buildOk
			&& scene != nullptr
			&& scene->getChildren().size() == 2u
			&& sceneStats.sceneObjects == 3
			&& sceneStats.rootObjects == 2
			&& sceneStats.attachedObjects == 1;
		const bool passed = writeOk && readOk && buildOk && declarationOk && buildMatchOk && graphOk;

		std::string report = "World scene builder stats: worldMeshes=" + std::to_string(sceneStats.meshObjects)
			+ ", worldLights=" + std::to_string(sceneStats.lightObjects)
			+ ", worldCameras=" + std::to_string(sceneStats.cameraObjects)
			+ ", declaredMeshes=" + std::to_string(declaredMeshes)
			+ ", declaredLights=" + std::to_string(declaredLights)
			+ ", declaredCameras=" + std::to_string(declaredCameras)
			+ ", sceneObjects=" + std::to_string(sceneStats.sceneObjects)
			+ ", roots=" + std::to_string(sceneStats.rootObjects)
			+ ", attached=" + std::to_string(sceneStats.attachedObjects)
			+ ", passed=" + (passed ? "yes" : "no");
		if (!passed && !error.empty())
		{
			report += ", error=" + error;
		}
		reportLine(report);
		if (!passed)
		{
			GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
		}
	}

	// P3-0: the SceneDocument wrapper tracks new/open/save and the dirty flag for
	// one SceneAsset. New documents are clean and have no path, edits mark them
	// dirty, a save clears the flag, and reopening the file reproduces the same
	// content without the document building or touching an engine World.
	void reportSceneDocument()
	{
		using GLengine::Serialization::SceneAsset;
		using GLengine::Serialization::SceneDocument;

		std::string error;
		SceneDocument document{};
		const bool newOk = document.newDocument("Document Probe", &error)
			&& !document.isDirty()
			&& !document.hasPath()
			&& document.asset().schema == "engine.scene"
			&& document.asset().version == SceneAsset::kVersion
			&& document.asset().name == "Document Probe";

		const bool noPathSaveRejectedOk = newOk
			&& !document.save(&error)
			&& document.lastError().find("no path") != std::string::npos;
		error.clear();

		bool dirtyAfterEditOk = false;
		if (newOk)
		{
			document.asset().name = "Document Probe Edited";
			document.asset().settings.setString("editor.documentProbe", "p3-0");
			document.markDirty();
			dirtyAfterEditOk = document.isDirty();
		}

		const std::string probePath = "out/scene_document_probe.scene";
		const bool saveOk = dirtyAfterEditOk
			&& document.save(probePath, &error)
			&& !document.isDirty()
			&& document.path() == probePath
			&& std::filesystem::is_regular_file(probePath);

		SceneDocument reopened{};
		const bool reopenOk = saveOk && reopened.open(probePath, &error) && !reopened.isDirty();
		const bool contentEqualOk = reopenOk && reopened.asset() == document.asset();
		bool reopenClearsDirtyOk = false;
		if (reopenOk)
		{
			reopened.markDirty();
			reopenClearsDirtyOk = reopened.isDirty()
				&& reopened.open(probePath, &error)
				&& !reopened.isDirty()
				&& reopened.asset() == document.asset();
		}

		const bool passed = newOk && noPathSaveRejectedOk && dirtyAfterEditOk
			&& saveOk && reopenOk && contentEqualOk && reopenClearsDirtyOk;

		std::string report = "Scene document stats: newClean=" + std::string(newOk ? "yes" : "no")
			+ ", noPathSaveRejected=" + (noPathSaveRejectedOk ? "yes" : "no")
			+ ", dirtyAfterEdit=" + (dirtyAfterEditOk ? "yes" : "no")
			+ ", savedClean=" + (saveOk ? "yes" : "no")
			+ ", reopened=" + (reopenOk ? "yes" : "no")
			+ ", contentEqual=" + (contentEqualOk ? "yes" : "no")
			+ ", reopenClearsDirty=" + (reopenClearsDirtyOk ? "yes" : "no")
			+ ", path=" + probePath
			+ ", passed=" + (passed ? "yes" : "no");
		if (!passed && !error.empty())
		{
			report += ", error=" + error;
		}
		reportLine(report);
		if (!passed)
		{
			GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
		}
	}

	// P3-1 acceptance: EditorDocument wraps SceneDocument, keeps the recent path
	// list and the autosave marker, and derives its dirty flag from the undo log
	// depth around the last save point. Undoing back to that point is clean
	// again, redo past it is dirty, and a save moves the clean point forward.
	void reportEditorDocument()
	{
		using GL_EDITOR::EditTransactionLog;
		using GL_EDITOR::EditorDocument;

		const std::string probePath = "out/editor_document_probe.scene";
		std::string error;
		EditTransactionLog transactions{};
		EditorDocument document(&transactions);

		const bool newOk = document.newDocument("Editor Document Probe", &error)
			&& !document.isDirty()
			&& !document.hasPath()
			&& transactions.getDepth() == 0u
			&& document.sceneAsset().name == "Editor Document Probe";

		bool dirtyAfterEditOk = false;
		if (newOk)
		{
			document.sceneAsset().name = "Editor Document Probe Edited";
			document.markDirty();
			transactions.recordVec3(
				"Probe Actor", "Actor", 1u, 0u, nullptr, "position",
				glm::vec3{ 0.0f }, glm::vec3{ 1.0f, 0.0f, 0.0f });
			transactions.recordVec3(
				"Probe Actor", "Actor", 1u, 0u, nullptr, "rotation",
				glm::vec3{ 0.0f }, glm::vec3{ 0.0f, 45.0f, 0.0f });
			dirtyAfterEditOk = document.isDirty() && transactions.getDepth() == 2u;
		}

		const bool savedOk = dirtyAfterEditOk
			&& document.save(probePath, &error)
			&& !document.isDirty()
			&& document.path() == probePath
			&& document.savedDepth() == 2u
			&& document.recentPaths().size() == 1u
			&& document.recentPaths().front() == probePath
			&& std::filesystem::is_regular_file(probePath);

		bool undoBackOk = false;
		bool undoPastOk = false;
		bool redoBackOk = false;
		bool dirtyAfterRedoEditOk = false;
		if (savedOk)
		{
			transactions.recordVec3(
				"Probe Actor", "Actor", 1u, 0u, nullptr, "scale",
				glm::vec3{ 1.0f }, glm::vec3{ 2.0f, 2.0f, 2.0f });
			undoBackOk = document.isDirty()
				&& document.undo()
				&& !document.isDirty()
				&& transactions.getDepth() == 2u;

			undoPastOk = undoBackOk
				&& document.undo()
				&& document.isDirty()
				&& transactions.getDepth() == 1u;

			redoBackOk = undoPastOk
				&& document.redo()
				&& !document.isDirty()
				&& transactions.getDepth() == 2u;

			dirtyAfterRedoEditOk = redoBackOk
				&& document.redo()
				&& document.isDirty()
				&& transactions.getDepth() == 3u;
		}

		bool autosavePendingOk = false;
		bool autosaveClearedOk = false;
		bool recentDedupOk = false;
		if (dirtyAfterRedoEditOk)
		{
			document.markAutosavePending();
			autosavePendingOk = document.isAutosavePending();
			autosaveClearedOk = document.save(&error)
				&& !document.isAutosavePending()
				&& !document.isDirty()
				&& document.savedDepth() == 3u
				&& document.save(&error)
				&& document.recentPaths().size() == 1u;
			recentDedupOk = document.recentPaths().size() == 1u
				&& document.recentPaths().front() == probePath;
		}

		EditTransactionLog reopenedTransactions{};
		EditorDocument reopened(&reopenedTransactions);
		const bool reopenedOk = autosaveClearedOk
			&& reopened.open(probePath, &error)
			&& !reopened.isDirty()
			&& reopened.sceneAsset() == document.sceneAsset()
			&& reopened.recentPaths().size() == 1u;

		// F1 acceptance: state identity + operation serial + save-keeps-history
		// + a real undo writeback, all on an isolated log so the P3-1 probe above
		// keeps its exact semantics.
		bool revisionRestoreOk = false;
		bool serialMonotonicOk = false;
		bool writebackOk = false;
		bool saveHistoryOk = false;
		{
			EditTransactionLog f1Log{};
			glm::vec3 boundValue{ 0.0f };
			auto writeback = [&boundValue](const glm::vec3& value)
			{
				boundValue = value;
			};
			f1Log.recordVec3(
				"F1 Actor", "Actor", 1u, 0u, nullptr, "position",
				glm::vec3{ 0.0f }, glm::vec3{ 1.0f, 2.0f, 3.0f }, writeback);
			const std::uint64_t revisionAfterFirst = f1Log.getStateRevision();
			const std::uint64_t serialAfterFirst = f1Log.getOperationSerial();
			f1Log.markSaved();
			const bool cleanAfterSave = !f1Log.isDirty();
			f1Log.recordVec3(
				"F1 Actor", "Actor", 1u, 0u, nullptr, "rotation",
				glm::vec3{ 0.0f }, glm::vec3{ 0.0f, 0.0f, 90.0f }, writeback);
			const bool dirtyAfterSecond = f1Log.isDirty()
				&& f1Log.getOperationSerial() > serialAfterFirst;

			const std::uint64_t revisionAtSave = revisionAfterFirst;
			f1Log.undoLatest();
			const bool undoWroteBefore = glm::length(boundValue - glm::vec3{ 0.0f }) < 1e-6f;
			const bool undoBackClean = !f1Log.isDirty()
				&& f1Log.getStateRevision() == revisionAtSave;
			f1Log.undoLatest();
			const bool undoPastSaved = f1Log.isDirty()
				&& glm::length(boundValue - glm::vec3{ 0.0f }) < 1e-6f;
			f1Log.redoLatest();
			const bool redoBackClean = !f1Log.isDirty()
				&& f1Log.getStateRevision() == revisionAtSave;
			f1Log.redoLatest();
			const bool redoWroteAfter = f1Log.isDirty()
				&& glm::length(boundValue - glm::vec3{ 0.0f, 0.0f, 90.0f }) < 1e-6f;
			writebackOk = cleanAfterSave && dirtyAfterSecond
				&& undoWroteBefore && redoWroteAfter
				&& undoBackClean && undoPastSaved && redoBackClean;

			const std::uint64_t serialBeforeThird = f1Log.getOperationSerial();
			f1Log.recordVec3(
				"F1 Actor", "Actor", 1u, 0u, nullptr, "scale",
				glm::vec3{ 1.0f }, glm::vec3{ 2.0f, 2.0f, 2.0f });
			serialMonotonicOk = serialBeforeThird > serialAfterFirst
				&& f1Log.getOperationSerial() > serialBeforeThird;
			revisionRestoreOk = undoBackClean && redoBackClean && undoPastSaved;

			// Saving keeps the undo history: the document can still undo after a
			// save because only the clean baseline moves, the stack does not.
			saveHistoryOk = document.canUndo()
				&& transactions.getDepth() == 3u
				&& transactions.getSavedStateRevision() == transactions.getStateRevision();
		}

		// F1 acceptance (command base): single-field apply/undo/redo, partial
		// composite rollback, transaction gate, retention limits and save-keeps-
		// history on the real command stack.
		bool commandStackOk = false;
		bool compositeRollbackOk = false;
		bool transactingBlockedOk = false;
		bool retentionOk = false;
		{
			GL_EDITOR::EditCommandStack stack{};
			glm::vec3 bound{ 0.0f };
			auto writer = [&bound](const glm::vec3& value)
			{
				bound = value;
			};
			const auto firstResult = stack.push(std::make_unique<GL_EDITOR::SetVec3Command>(
				"position",
				GL_EDITOR::SetVec3Command::Resolver{},
				writer,
				glm::vec3{ 0.0f },
				glm::vec3{ 1.0f, 2.0f, 3.0f }));
			const bool appliedOk = firstResult.ok
				&& glm::length(bound - glm::vec3{ 1.0f, 2.0f, 3.0f }) < 1e-6f
				&& stack.getDepth() == 1u
				&& stack.isDirty();
			const std::uint64_t revisionAfterPush = stack.getStateRevision();
			const std::uint64_t serialAfterPush = stack.getOperationSerial();

			commandStackOk = appliedOk
				&& stack.undo()
				&& glm::length(bound - glm::vec3{ 0.0f }) < 1e-6f
				&& stack.getStateRevision() == 1u
				&& !stack.isDirty()
				&& stack.redo()
				&& glm::length(bound - glm::vec3{ 1.0f, 2.0f, 3.0f }) < 1e-6f
				&& stack.getStateRevision() == revisionAfterPush
				&& stack.getOperationSerial() > serialAfterPush;

			// Composite: the second child fails, the first one must be rolled
			// back in reverse order and the stack must not record anything.
			GL_EDITOR::EditCommandStack compositeStack{};
			glm::vec3 first{ 0.0f };
			glm::vec3 second{ 0.0f };
			auto firstWriter = [&first](const glm::vec3& value) { first = value; };
			auto secondWriter = [&second](const glm::vec3& value) { second = value; };
			auto composite = std::make_unique<GL_EDITOR::CompositeCommand>();
			composite->add(std::make_unique<GL_EDITOR::SetVec3Command>(
				"a", GL_EDITOR::SetVec3Command::Resolver{}, firstWriter,
				glm::vec3{ 0.0f }, glm::vec3{ 5.0f }));
			composite->add(std::make_unique<GL_EDITOR::SetVec3Command>(
				"b",
				GL_EDITOR::SetVec3Command::Resolver{ []() -> GLengine::SceneComponent* { return nullptr; } },
				secondWriter,
				glm::vec3{ 0.0f },
				glm::vec3{ 5.0f }));
			const auto compositeResult = compositeStack.push(std::move(composite));
			compositeRollbackOk = !compositeResult.ok
				&& compositeResult.failedIndex == 1u
				&& compositeResult.rolledBack
				&& glm::length(first - glm::vec3{ 0.0f }) < 1e-6f
				&& compositeStack.getDepth() == 0u
				&& !compositeStack.isDirty();

			GL_EDITOR::EditCommandStack gatedStack{};
			gatedStack.beginTransaction();
			const auto blocked = gatedStack.push(std::make_unique<GL_EDITOR::SetVec3Command>(
				"c", GL_EDITOR::SetVec3Command::Resolver{}, writer,
				glm::vec3{ 0.0f }, glm::vec3{ 9.0f }));
			transactingBlockedOk = !blocked.ok
				&& blocked.reason == "transacting"
				&& gatedStack.getBlockedWhileTransactingCount() == 1u
				&& gatedStack.getDepth() == 0u
				&& glm::length(bound - glm::vec3{ 1.0f, 2.0f, 3.0f }) < 1e-6f;
			gatedStack.endTransaction();
			transactingBlockedOk = transactingBlockedOk
				&& gatedStack.push(std::make_unique<GL_EDITOR::SetVec3Command>(
					"c", GL_EDITOR::SetVec3Command::Resolver{}, writer,
					glm::vec3{ 1.0f, 2.0f, 3.0f }, glm::vec3{ 9.0f })).ok;

			GL_EDITOR::EditCommandStack limitedStack{};
			for (std::size_t index = 0; index < 205; ++index)
			{
				if (!limitedStack.push(std::make_unique<GL_EDITOR::SetVec3Command>(
					"bulk", GL_EDITOR::SetVec3Command::Resolver{}, writer,
					glm::vec3{ 0.0f }, glm::vec3{ static_cast<float>(index) })).ok)
				{
					break;
				}
			}
			retentionOk = limitedStack.getDepth() == GL_EDITOR::EditCommandStack::kMaxCommands
				&& limitedStack.trimmedCount() == 5u
				&& limitedStack.byteBudget() <= GL_EDITOR::EditCommandStack::kMaxBytes;
		}

		// F1-5 acceptance (gesture state machine): a multi-frame drag previews
		// the field every frame but commits exactly one command; cancel and a
		// refused commit restore the begin value without touching the stack; a
		// duplicate end is rejected; the event serial strictly increases and the
		// preview never reaches the stack (so it cannot reach autosave).
		bool gestureCommitOk = false;
		bool gestureCancelRollbackOk = false;
		bool duplicateEndRejectedOk = false;
		bool eventSerialMonotonicOk = false;
		bool previewNotCommittedOk = false;
		bool gestureFailureRollbackOk = false;
		bool gestureStateMachineOk = false;
		{
			GL_EDITOR::EditCommandStack gestureStack{};
			glm::vec3 gestureBound{ 0.0f };
			auto gestureWriter = [&gestureBound](const glm::vec3& value)
			{
				gestureBound = value;
			};
			GL_EDITOR::EditGesture gesture(gestureStack);
			std::vector<std::uint64_t> gestureSerials{};
			const auto recordSerial = [&gesture, &gestureSerials]()
			{
				gestureSerials.push_back(gesture.getEventSerial());
			};

			const auto beginResult = gesture.beginGesture(
				"gesture-position",
				GL_EDITOR::SetVec3Command::Resolver{},
				gestureWriter,
				glm::vec3{ 0.0f });
			recordSerial();
			const bool beginOk = beginResult.ok
				&& gesture.isActive()
				&& !gesture.isPreviewing()
				&& gesture.getState() == GL_EDITOR::EditGestureState::Dragging;

			bool updateOk = beginOk;
			for (int frame = 1; frame <= 3; ++frame)
			{
				const auto updateResult = gesture.updateGesture(
					glm::vec3{ static_cast<float>(frame) });
				recordSerial();
				updateOk = updateOk
					&& updateResult.ok
					&& glm::length(gestureBound - glm::vec3{ static_cast<float>(frame) }) < 1e-6f;
			}
			previewNotCommittedOk = updateOk
				&& gesture.isPreviewing()
				&& gesture.getUpdateCount() == 3u
				&& gestureStack.getDepth() == 0u
				&& !gestureStack.canUndo()
				&& !gestureStack.isDirty()
				&& gestureStack.getStateRevision() == 1u;

			const auto endResult = gesture.endGesture();
			recordSerial();
			gestureCommitOk = previewNotCommittedOk
				&& endResult.ok
				&& gesture.getState() == GL_EDITOR::EditGestureState::Committed
				&& gesture.getCommittedCount() == 1u
				&& gestureStack.getDepth() == 1u
				&& gestureStack.canUndo()
				&& gestureStack.isDirty()
				&& glm::length(gestureBound - glm::vec3{ 3.0f }) < 1e-6f;

			const std::uint64_t revisionAfterCommit = gestureStack.getStateRevision();
			const auto duplicateEnd = gesture.endGesture();
			recordSerial();
			duplicateEndRejectedOk = gestureCommitOk
				&& !duplicateEnd.ok
				&& duplicateEnd.reason == "no-active-gesture"
				&& gestureStack.getDepth() == 1u
				&& gestureStack.getStateRevision() == revisionAfterCommit
				&& gesture.getCommittedCount() == 1u;

			const auto cancelBegin = gesture.beginGesture(
				"gesture-position",
				GL_EDITOR::SetVec3Command::Resolver{},
				gestureWriter,
				gestureBound);
			recordSerial();
			const auto cancelUpdate = gesture.updateGesture(glm::vec3{ 7.0f });
			recordSerial();
			const auto cancelResult = gesture.cancelGesture();
			recordSerial();
			gestureCancelRollbackOk = duplicateEndRejectedOk
				&& cancelBegin.ok
				&& cancelUpdate.ok
				&& cancelResult.ok
				&& gesture.getState() == GL_EDITOR::EditGestureState::RolledBack
				&& !gesture.isActive()
				&& glm::length(gestureBound - glm::vec3{ 3.0f }) < 1e-6f
				&& gestureStack.getDepth() == 1u
				&& gestureStack.getStateRevision() == revisionAfterCommit;

			// A commit refused by a reload transaction must not leave the preview
			// value in the scene: the gesture restores the value captured at begin.
			const auto blockedBegin = gesture.beginGesture(
				"gesture-position",
				GL_EDITOR::SetVec3Command::Resolver{},
				gestureWriter,
				gestureBound);
			recordSerial();
			const auto blockedUpdate = gesture.updateGesture(glm::vec3{ 9.0f });
			recordSerial();
			gestureStack.beginTransaction();
			const auto blockedEnd = gesture.endGesture();
			recordSerial();
			gestureStack.endTransaction();
			gestureFailureRollbackOk = gestureCancelRollbackOk
				&& blockedBegin.ok
				&& blockedUpdate.ok
				&& !blockedEnd.ok
				&& blockedEnd.reason == "transacting"
				&& blockedEnd.rolledBack
				&& gesture.getState() == GL_EDITOR::EditGestureState::RolledBack
				&& glm::length(gestureBound - glm::vec3{ 3.0f }) < 1e-6f
				&& gestureStack.getDepth() == 1u
				&& gestureStack.getStateRevision() == revisionAfterCommit;

			eventSerialMonotonicOk = gestureFailureRollbackOk
				&& gestureSerials.size() >= 12u
				&& gestureSerials.front() > 0u;
			for (std::size_t index = 1; index < gestureSerials.size(); ++index)
			{
				eventSerialMonotonicOk = eventSerialMonotonicOk
					&& gestureSerials[index] > gestureSerials[index - 1];
			}

			gestureStateMachineOk = gestureCommitOk
				&& gestureCancelRollbackOk
				&& duplicateEndRejectedOk
				&& eventSerialMonotonicOk
				&& previewNotCommittedOk
				&& gestureFailureRollbackOk;
		}

		const bool passed = newOk && dirtyAfterEditOk && savedOk
			&& undoBackOk && undoPastOk && redoBackOk && dirtyAfterRedoEditOk
			&& autosavePendingOk && autosaveClearedOk && recentDedupOk && reopenedOk
			&& revisionRestoreOk && serialMonotonicOk && writebackOk && saveHistoryOk
			&& commandStackOk && compositeRollbackOk && transactingBlockedOk && retentionOk
			&& gestureStateMachineOk;

		std::string report = "Editor document stats: newClean=" + std::string(newOk ? "yes" : "no")
			+ ", dirtyAfterEdit=" + (dirtyAfterEditOk ? "yes" : "no")
			+ ", savedClean=" + (savedOk ? "yes" : "no")
			+ ", undoBackToSaved=" + (undoBackOk ? "yes" : "no")
			+ ", undoPastSaved=" + (undoPastOk ? "yes" : "no")
			+ ", redoBackToSaved=" + (redoBackOk ? "yes" : "no")
			+ ", dirtyAfterRedoEdit=" + (dirtyAfterRedoEditOk ? "yes" : "no")
			+ ", autosavePending=" + (autosavePendingOk ? "yes" : "no")
			+ ", autosaveClearedBySave=" + (autosaveClearedOk ? "yes" : "no")
			+ ", recentOk=" + (recentDedupOk ? "yes" : "no")
			+ ", stateRevisionRestore=" + (revisionRestoreOk ? "yes" : "no")
			+ ", operationSerial=" + (serialMonotonicOk ? "yes" : "no")
			+ ", saveKeepsHistory=" + (saveHistoryOk ? "yes" : "no")
			+ ", commandStack=" + (commandStackOk ? "yes" : "no")
			+ ", compositeRollback=" + (compositeRollbackOk ? "yes" : "no")
			+ ", transactingBlocked=" + (transactingBlockedOk ? "yes" : "no")
			+ ", retention=" + (retentionOk ? "yes" : "no")
			+ ", gestureCommit=" + (gestureCommitOk ? "yes" : "no")
			+ ", gestureCancelRollback=" + (gestureCancelRollbackOk ? "yes" : "no")
			+ ", duplicateEndRejected=" + (duplicateEndRejectedOk ? "yes" : "no")
			+ ", eventSerialMonotonic=" + (eventSerialMonotonicOk ? "yes" : "no")
			+ ", previewNotCommitted=" + (previewNotCommittedOk ? "yes" : "no")
			+ ", gestureFailureRollback=" + (gestureFailureRollbackOk ? "yes" : "no")
			+ ", gestureStateMachine=" + (gestureStateMachineOk ? "yes" : "no")
			+ ", reopened=" + (reopenedOk ? "yes" : "no")
			+ ", savedDepth=" + std::to_string(document.savedDepth())
			+ ", path=" + probePath
			+ ", passed=" + (passed ? "yes" : "no");
		if (!passed && !error.empty())
		{
			report += ", error=" + error;
		}
		reportLine(report);
		if (!passed)
		{
			GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
		}
	}

	// P3-2 acceptance: the File menu actions are plain functions, so the three
	// unsaved-changes decisions and the recent-list rules are verified without a
	// GUI. The menu itself calls the same functions; it is smoke-tested manually
	// (interactive run stays alive and logs no error).
	void reportEditorFileMenu()
	{
		using GL_EDITOR::EditTransactionLog;
		using GL_EDITOR::EditorDocument;
		using GL_EDITOR::EditorFileActionResult;
		using GL_EDITOR::EditorRecentFiles;
		using GL_EDITOR::UnsavedDecision;

		const std::string probePath = "out/editor_file_menu_probe.scene";
		const std::string recentPath = "config/editor_recent_probe.local.ini";
		std::string error;
		std::filesystem::remove(recentPath);

		EditTransactionLog transactions{};
		EditorDocument document(&transactions);
		EditorRecentFiles recents{};
		recents.setPath(recentPath);
		const bool newOk = document.newDocument("File Menu Probe", &error) && !document.isDirty();

		bool cancelOk = false;
		bool saveAsOk = false;
		bool recentFileRoundTripOk = false;
		if (newOk)
		{
			document.sceneAsset().name = "File Menu Probe Edited";
			document.markDirty();
			transactions.recordVec3(
				"Probe Actor", "Actor", 1u, 0u, nullptr, "position",
				glm::vec3{ 0.0f }, glm::vec3{ 1.0f, 0.0f, 0.0f });
			const EditorFileActionResult cancelResult = GL_EDITOR::performNewDocument(
				document,
				"Should Not Apply",
				UnsavedDecision::Cancel,
				&recents
			);
			cancelOk = !cancelResult.ok
				&& cancelResult.cancelled
				&& document.sceneAsset().name == "File Menu Probe Edited"
				&& document.isDirty();
			saveAsOk = cancelOk
				&& GL_EDITOR::performSaveAs(document, probePath, &recents).ok
				&& document.path() == probePath
				&& !document.isDirty()
				&& std::filesystem::is_regular_file(probePath)
				&& recents.entries().size() == 1u;

			// ISS-S31: the probe path is a real file on disk. A brand-new list
			// instance must read back exactly what the save wrote, which is what
			// the GUI relies on across restarts.
			EditorRecentFiles reloaded{};
			recentFileRoundTripOk = saveAsOk
				&& std::filesystem::is_regular_file(recentPath)
				&& reloaded.loadFromFile(recentPath, &error)
				&& reloaded.entries() == recents.entries()
				&& reloaded.entries().front() == probePath;
		}

		bool saveWithoutPathOk = false;
		if (saveAsOk)
		{
			EditTransactionLog pathlessTransactions{};
			EditorDocument pathless(&pathlessTransactions);
			const bool prepared = pathless.newDocument("Pathless", &error);
			pathless.sceneAsset().name = "Pathless Edited";
			pathless.markDirty();
			pathlessTransactions.recordVec3(
				"Pathless Actor", "Actor", 1u, 0u, nullptr, "position",
				glm::vec3{ 0.0f }, glm::vec3{ 0.0f, 1.0f, 0.0f });
			const EditorFileActionResult result = GL_EDITOR::performNewDocument(
				pathless,
				"Next",
				UnsavedDecision::SaveAndContinue,
				&recents
			);
			saveWithoutPathOk = prepared
				&& !result.ok
				&& !result.cancelled
				&& !result.savedBeforeAction
				&& !result.error.empty()
				&& pathless.sceneAsset().name == "Pathless Edited"
				&& pathless.isDirty();
		}

		bool saveAndContinueOk = false;
		if (saveWithoutPathOk)
		{
			document.sceneAsset().name = "File Menu Probe Edited";
			document.markDirty();
			transactions.recordVec3(
				"Probe Actor", "Actor", 1u, 0u, nullptr, "rotation",
				glm::vec3{ 0.0f }, glm::vec3{ 0.0f, 45.0f, 0.0f });
			const EditorFileActionResult result = GL_EDITOR::performNewDocument(
				document,
				"Brand New",
				UnsavedDecision::SaveAndContinue,
				&recents
			);
			saveAndContinueOk = result.ok
				&& result.savedBeforeAction
				&& document.sceneAsset().name == "Brand New"
				&& !document.hasPath()
				&& !document.isDirty();
		}

		bool discardOk = false;
		if (saveAndContinueOk)
		{
			document.sceneAsset().name = "Discarded Edit";
			document.markDirty();
			transactions.recordVec3(
				"Discard Actor", "Actor", 2u, 0u, nullptr, "scale",
				glm::vec3{ 1.0f }, glm::vec3{ 2.0f, 2.0f, 2.0f });
			const EditorFileActionResult result = GL_EDITOR::performOpenDocument(
				document,
				probePath,
				UnsavedDecision::Discard,
				&recents
			);
			discardOk = result.ok
				&& result.discardedChanges
				&& !document.isDirty()
				&& document.path() == probePath
				&& document.sceneAsset().name == "File Menu Probe Edited";
		}

		bool saveBeforeOpenOk = false;
		if (discardOk)
		{
			document.sceneAsset().name = "Saved Before Open";
			document.markDirty();
			transactions.recordVec3(
				"Open Actor", "Actor", 3u, 0u, nullptr, "position",
				glm::vec3{ 0.0f }, glm::vec3{ 0.0f, 0.0f, 3.0f });
			const EditorFileActionResult result = GL_EDITOR::performOpenDocument(
				document,
				probePath,
				UnsavedDecision::SaveAndContinue,
				&recents
			);
			saveBeforeOpenOk = result.ok
				&& result.savedBeforeAction
				&& document.path() == probePath
				&& document.sceneAsset().name == "Saved Before Open";
		}

		bool saveOk = false;
		bool dirtyMarkerOk = false;
		if (saveBeforeOpenOk)
		{
			saveOk = GL_EDITOR::performSave(document, &recents).ok && !document.isDirty();
			const std::string cleanTitle = GL_EDITOR::displayName(document);
			transactions.recordVec3(
				"Title Actor", "Actor", 4u, 0u, nullptr, "position",
				glm::vec3{ 0.0f }, glm::vec3{ 1.0f, 1.0f, 1.0f });
			const std::string dirtyTitle = GL_EDITOR::displayName(document);
			dirtyMarkerOk = cleanTitle == "Saved Before Open"
				&& dirtyTitle == "Saved Before Open*";
		}

		bool recentLimitOk = false;
		bool recentDedupeOk = false;
		bool recentPersistOk = false;
		if (dirtyMarkerOk)
		{
			recents.clear();
			for (int index = 0; index < 10; ++index)
			{
				recents.add("out/recent_" + std::to_string(index) + ".scene");
			}
			recentLimitOk = recents.entries().size() == EditorRecentFiles::kMaxEntries
				&& recents.entries().front() == "out/recent_9.scene"
				&& recents.entries().back() == "out/recent_2.scene";

			recents.add("out/recent_5.scene");
			bool unique = true;
			for (std::size_t lhs = 0; lhs < recents.entries().size(); ++lhs)
			{
				for (std::size_t rhs = lhs + 1; rhs < recents.entries().size(); ++rhs)
				{
					if (recents.entries()[lhs] == recents.entries()[rhs])
					{
						unique = false;
					}
				}
			}
			recentDedupeOk = recents.entries().size() == EditorRecentFiles::kMaxEntries
				&& recents.entries().front() == "out/recent_5.scene"
				&& unique;

			EditorRecentFiles loaded{};
			recentPersistOk = recents.saveToFile(recentPath, &error)
				&& loaded.loadFromFile(recentPath, &error)
				&& loaded.entries() == recents.entries();
			std::filesystem::remove(recentPath);
		}

		// ISS-S31 failure path: the list cannot be written because its parent
		// path is a regular file (no directory can be created there). Persisting
		// must report false with a diagnostic, keep the in-memory list intact,
		// and a document save must still succeed instead of being rolled back.
		bool recentPersistFailureOk = false;
		if (dirtyMarkerOk)
		{
			const std::string blockedParent = "out/editor_recent_blocked";
			const std::string blockedPath = blockedParent + "/recent.local.ini";
			std::error_code removeError;
			std::filesystem::remove(blockedParent, removeError);
			{
				std::ofstream blocker(blockedParent, std::ios::binary | std::ios::trunc);
				blocker << "not a directory";
			}

			EditorRecentFiles blockedRecents{};
			blockedRecents.setPath(blockedPath);
			blockedRecents.add("out/blocked_recent.scene");
			std::string blockedError;
			const bool persistRejected = !blockedRecents.persist(&blockedError)
				&& !blockedError.empty()
				&& blockedRecents.entries().size() == 1u
				&& blockedRecents.entries().front() == "out/blocked_recent.scene";

			const EditorRecentFiles previousRecents = recents;
			recents.setPath(blockedPath);
			const EditorFileActionResult saveWithBlockedRecent = GL_EDITOR::performSave(document, &recents);
			recents = previousRecents;
			recentPersistFailureOk = persistRejected
				&& saveWithBlockedRecent.ok
				&& !saveWithBlockedRecent.recentPersisted
				&& !saveWithBlockedRecent.recentError.empty()
				&& !document.isDirty();

			std::filesystem::remove(blockedParent, removeError);
		}

		const bool passed = newOk && cancelOk && saveAsOk && saveWithoutPathOk
			&& saveAndContinueOk && discardOk && saveBeforeOpenOk && saveOk
			&& dirtyMarkerOk && recentLimitOk && recentDedupeOk && recentPersistOk
			&& recentFileRoundTripOk && recentPersistFailureOk;

		std::string report = "Editor file menu stats: new=" + std::string(newOk ? "yes" : "no")
			+ ", saveAs=" + (saveAsOk ? "yes" : "no")
			+ ", save=" + (saveOk ? "yes" : "no")
			+ ", confirmCancel=" + (cancelOk ? "yes" : "no")
			+ ", confirmDiscard=" + (discardOk ? "yes" : "no")
			+ ", confirmSave=" + (saveAndContinueOk ? "yes" : "no")
			+ ", saveWithoutPath=" + (saveWithoutPathOk ? "yes" : "no")
			+ ", dirtyMarker=" + (dirtyMarkerOk ? "yes" : "no")
			+ ", recentLimit=" + (recentLimitOk ? "yes" : "no")
			+ ", recentDedupe=" + (recentDedupeOk ? "yes" : "no")
			+ ", recentPersist=" + (recentPersistOk ? "yes" : "no")
			+ ", recentFileRoundTrip=" + (recentFileRoundTripOk ? "yes" : "no")
			+ ", recentPersistFailure=" + (recentPersistFailureOk ? "yes" : "no")
			+ ", path=" + probePath
			+ ", passed=" + (passed ? "yes" : "no");
		if (!passed && !error.empty())
		{
			report += ", error=" + error;
		}
		reportLine(report);
		if (!passed)
		{
			GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
		}
	}

	// F2-4: document generation protocol and selection handle invalidation. The
	// failure cases AC-E2 cares about are exercised here: a handle minted in the
	// previous generation, a handle whose live target was destroyed, and a
	// handle whose stored pointer no longer matches the live object. Only
	// current generation + matching pointer + live target may resolve; every
	// other path must report stale and prune the selection.
	void reportEditorSelectionGeneration()
	{
		using GL_EDITOR::DocumentGeneration;
		using GL_EDITOR::DocumentGenerationTracker;
		using GL_EDITOR::ResolvedTarget;
		using GL_EDITOR::SelectionContext;
		using GL_EDITOR::SelectionHandle;
		using GL_EDITOR::SelectionKind;
		using GL_EDITOR::SelectionModel;

		const bool generationInitial = GL_EDITOR::kInitialDocumentGeneration == 1u;

		DocumentGenerationTracker tracker{};
		const DocumentGeneration first = tracker.current();
		const DocumentGeneration second = tracker.advance();
		const DocumentGeneration third = tracker.advance();
		const bool generationMonotonic = first == GL_EDITOR::kInitialDocumentGeneration
			&& second == first + 1u
			&& third == second + 1u
			&& GL_EDITOR::nextDocumentGeneration(0u) == GL_EDITOR::kInitialDocumentGeneration;

		const std::shared_ptr<GLframework::Object> objectA =
			std::make_shared<GLframework::Object>(glm::vec3{ 0.0f });
		const std::shared_ptr<GLframework::Object> objectB =
			std::make_shared<GLframework::Object>(glm::vec3{ 1.0f });

		SelectionModel model{};
		model.setGeneration(first);
		model.selectObject(objectA);
		const bool selectedOnce = model.selectionCount() == 1u;
		ResolvedTarget resolved{};
		const bool sameGenerationResolve =
			model.resolve(model.makeHandle(objectA), resolved)
			&& resolved.isValid()
			&& resolved.kind == SelectionKind::Object
			&& resolved.pointer == objectA.get();
		const SelectionHandle currentHandle = model.makeHandle(objectA);

		// Committing the next generation (new/open/reload) invalidates the old
		// handle and clears the selection.
		const DocumentGeneration committed = model.advanceGeneration();
		ResolvedTarget staleResolved{};
		const bool oldGenerationRejected =
			committed == first + 1u
			&& !model.resolve(currentHandle, staleResolved)
			&& !staleResolved.isValid();
		const bool staleSelectionCleared = model.selectionCount() == 0u;

		// Same current generation, but the stored pointer disagrees with the live
		// object: the pointer leg of the three-way comparison must fail.
		SelectionHandle mismatchedHandle{};
		mismatchedHandle.target = objectB.get();
		mismatchedHandle.targetRef = objectA;
		mismatchedHandle.documentGeneration = committed;
		ResolvedTarget mismatchResolved{};
		const bool pointerMismatchRejected =
			committed == model.generation()
			&& !model.resolve(mismatchedHandle, mismatchResolved)
			&& !mismatchResolved.isValid();

		// Destroyed target: the weak ref expires, so even a same-generation
		// handle fails and pruneExpired drops it from the selection.
		SelectionModel expiredModel{};
		expiredModel.setGeneration(third);
		SelectionHandle expiredHandle{};
		{
			const std::shared_ptr<GLframework::Object> doomed =
				std::make_shared<GLframework::Object>(glm::vec3{ 2.0f });
			expiredHandle = expiredModel.makeHandle(doomed);
			expiredModel.selectObject(doomed);
		}
		ResolvedTarget expiredResolved{};
		const bool expiredTargetRejected =
			!expiredModel.resolve(expiredHandle, expiredResolved)
			&& !expiredResolved.isValid();
		const bool expiredPruned =
			expiredModel.pruneExpired() == 1u
			&& expiredModel.selectionCount() == 0u;

		// resolveAndPrune: a selection handle from the previous generation is
		// removed from the selection instead of staying as a dead entry.
		SelectionModel pruneModel{};
		pruneModel.setGeneration(committed);
		pruneModel.selectObject(objectA);
		SelectionHandle pruneHandle = pruneModel.makeHandle(objectA);
		pruneHandle.documentGeneration = third;
		ResolvedTarget pruneResolved{};
		const bool resolveAndPruneOk =
			pruneModel.selectionCount() == 1u
			&& !pruneModel.resolveAndPrune(pruneHandle, pruneResolved)
			&& pruneModel.selectionCount() == 0u;

		// The legacy SelectionContext carries the same generation and must reject
		// (and clear) a selection made in an older document generation.
		SelectionContext selection{};
		GL_EDITOR::setSelectionGeneration(selection, second);
		GL_EDITOR::selectObject(selection, objectA);
		const bool contextMintedAtGeneration = GL_EDITOR::selectionGeneration(selection) == second;
		ResolvedTarget contextResolved{};
		const bool contextSameGeneration =
			contextMintedAtGeneration
			&& GL_EDITOR::resolveSelection(selection, second, contextResolved)
			&& contextResolved.isValid()
			&& contextResolved.pointer == objectA.get();
		GL_EDITOR::setSelectionGeneration(selection, third);
		ResolvedTarget contextStale{};
		const bool contextStaleRejected =
			selection.kind == SelectionKind::None
			&& GL_EDITOR::selectionGeneration(selection) == third
			&& !GL_EDITOR::resolveSelection(selection, third, contextStale);

		const bool passed = generationInitial
			&& generationMonotonic
			&& selectedOnce
			&& sameGenerationResolve
			&& oldGenerationRejected
			&& staleSelectionCleared
			&& pointerMismatchRejected
			&& expiredTargetRejected
			&& expiredPruned
			&& resolveAndPruneOk
			&& contextMintedAtGeneration
			&& contextSameGeneration
			&& contextStaleRejected;

		const std::string report = "Editor selection stats: generationInitial=" + yesNo(generationInitial)
			+ ", generationMonotonic=" + yesNo(generationMonotonic)
			+ ", selectedOnce=" + yesNo(selectedOnce)
			+ ", sameGenerationResolve=" + yesNo(sameGenerationResolve)
			+ ", oldGenerationRejected=" + yesNo(oldGenerationRejected)
			+ ", staleSelectionCleared=" + yesNo(staleSelectionCleared)
			+ ", pointerMismatchRejected=" + yesNo(pointerMismatchRejected)
			+ ", expiredTargetRejected=" + yesNo(expiredTargetRejected)
			+ ", expiredPruned=" + yesNo(expiredPruned)
			+ ", resolveAndPrune=" + yesNo(resolveAndPruneOk)
			+ ", contextMintedAtGeneration=" + yesNo(contextMintedAtGeneration)
			+ ", contextSameGeneration=" + yesNo(contextSameGeneration)
			+ ", contextStaleRejected=" + yesNo(contextStaleRejected)
			+ ", passed=" + yesNo(passed);
		reportLine(report);
		if (!passed)
		{
			GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
		}
	}

	// F5-3 (S3a of edit/selection-design.md): input arbitration and the
	// displayed-frame pick snapshot. Exercises the pending-click threshold, UI
	// capture, wheel/cancel swallowing and generation invalidation without a
	// window or a real GPU pick.
	void reportEditorInputRouter()
	{
		using GL_EDITOR::EditorInputCaptureState;
		using GL_EDITOR::EditorInputRouter;
		using GL_EDITOR::EditorInputRouterState;
		using GL_EDITOR::EditorCursorRouting;
		using GL_EDITOR::EditorMouseRouting;
		using GL_EDITOR::EditorPointerAction;
		using GL_EDITOR::EditorPointerButton;
		using GL_EDITOR::EditorRect;
		using GL_EDITOR::PickFrame;

		auto makeFrame = [](std::uint64_t frameId, std::uint64_t generation, float dpi)
		{
			PickFrame frame;
			frame.valid = true;
			frame.frameId = frameId;
			frame.documentGeneration = generation;
			frame.contentWidth = 1280;
			frame.contentHeight = 720;
			frame.dpiScale = dpi;
			frame.contentRect = EditorRect{ 260.0, 40.0, 1000.0, 700.0 };
			for (std::size_t index = 0; index < frame.viewMatrix.size(); ++index)
			{
				frame.viewMatrix[index] = static_cast<float>(index) + 0.5f;
				frame.projectionMatrix[index] = static_cast<float>(index) * 2.0f + 0.25f;
			}
			frame.contentKey = "content";
			return frame;
		};

		// 1) Press + tiny move + release is a click on the displayed frame.
		EditorInputRouter clickRouter;
		clickRouter.setCaptureState(EditorInputCaptureState{ false, true, true });
		const PickFrame clickFrame = makeFrame(17, 3, 1.0f);
		clickRouter.capturePickFrame(clickFrame);
		const EditorMouseRouting clickDown = clickRouter.onPointerDown(EditorPointerButton::Left, 500.0, 400.0, 0);
		clickRouter.onPointerMove(502.0, 401.0);
		const EditorMouseRouting clickUp = clickRouter.onPointerUp(EditorPointerButton::Left, 502.0, 401.0, 0);
		bool clickCompleted = false;
		std::uint64_t clickSerial = 0;
		for (const auto& event : clickUp.events)
		{
			if (event.action == EditorPointerAction::ClickCompleted)
			{
				clickCompleted = event.frameId == clickFrame.frameId;
				clickSerial = event.serial;
			}
		}
		const bool clickBelowThreshold = clickCompleted
			&& clickRouter.clickCount() == 1
			&& clickRouter.dragStartCount() == 0
			&& !clickDown.forwardToCamera
			&& !clickUp.forwardToCamera;
		const bool pickFrameKeepsMatrices = clickRouter.pickFrame().valid
			&& clickRouter.pickFrame().viewMatrix[3] == clickFrame.viewMatrix[3]
			&& clickRouter.pickFrame().projectionMatrix[7] == clickFrame.projectionMatrix[7]
			&& clickRouter.pickFrame().contentRect.width == 1000.0
			&& clickRouter.pickFrame().dpiScale == 1.0f;

		// 2) Crossing the 4 logical pixel threshold becomes a camera drag, and
		//    the release is not a click.
		EditorInputRouter dragRouter;
		dragRouter.setCaptureState(EditorInputCaptureState{ false, true, true });
		dragRouter.capturePickFrame(makeFrame(18, 3, 1.0f));
		dragRouter.onPointerDown(EditorPointerButton::Left, 500.0, 400.0, 0);
		const EditorCursorRouting dragMove = dragRouter.onPointerMove(505.0, 400.5);
		const EditorMouseRouting dragUp = dragRouter.onPointerUp(EditorPointerButton::Left, 505.0, 400.5, 0);
		const bool pendingBecomesCameraDrag = dragMove.forwardToCamera
			&& dragRouter.dragStartCount() == 1
			&& dragRouter.clickCount() == 0
			&& dragRouter.state() == EditorInputRouterState::Idle
			&& dragUp.forwardToCamera;

		// 3) High-DPI: 4 logical pixels scale to physical pixels.
		EditorInputRouter dpiRouter;
		dpiRouter.setCaptureState(EditorInputCaptureState{ false, true, true });
		dpiRouter.capturePickFrame(makeFrame(19, 3, 2.0f));
		dpiRouter.onPointerDown(EditorPointerButton::Left, 500.0, 400.0, 0);
		const EditorCursorRouting dpiMove = dpiRouter.onPointerMove(506.0, 400.0);
		const bool thresholdScalesWithDpi = !dpiMove.forwardToCamera
			&& dpiRouter.dragStartCount() == 0
			&& dpiRouter.state() == EditorInputRouterState::PendingClick;

		// 4) UI capture blocks the press and swallows the matching release.
		EditorInputRouter captureRouter;
		captureRouter.setCaptureState(EditorInputCaptureState{ true, true, true });
		captureRouter.capturePickFrame(makeFrame(20, 3, 1.0f));
		const EditorMouseRouting capturedDown = captureRouter.onPointerDown(EditorPointerButton::Left, 500.0, 400.0, 0);
		const EditorMouseRouting capturedUp = captureRouter.onPointerUp(EditorPointerButton::Left, 500.0, 400.0, 0);
		const bool uiCaptureBlocksClick = capturedDown.swallowed
			&& capturedUp.swallowed
			&& captureRouter.clickCount() == 0
			&& captureRouter.state() == EditorInputRouterState::Idle;

		// 5) Wheel cancels the pending click and swallows the release.
		EditorInputRouter wheelRouter;
		wheelRouter.setCaptureState(EditorInputCaptureState{ false, true, true });
		wheelRouter.capturePickFrame(makeFrame(21, 3, 1.0f));
		wheelRouter.onPointerDown(EditorPointerButton::Left, 500.0, 400.0, 0);
		wheelRouter.onWheel();
		const EditorMouseRouting wheelUp = wheelRouter.onPointerUp(EditorPointerButton::Left, 500.0, 400.0, 0);
		const bool wheelCancelsPending = wheelRouter.cancelCount() == 1
			&& wheelRouter.clickCount() == 0
			&& wheelUp.swallowed;

		// 6) UI opening mid-press cancels and swallows the release.
		EditorInputRouter cancelRouter;
		cancelRouter.setCaptureState(EditorInputCaptureState{ false, true, true });
		cancelRouter.capturePickFrame(makeFrame(22, 3, 1.0f));
		cancelRouter.onPointerDown(EditorPointerButton::Left, 500.0, 400.0, 0);
		cancelRouter.setCaptureState(EditorInputCaptureState{ true, true, true });
		const EditorMouseRouting cancelUp = cancelRouter.onPointerUp(EditorPointerButton::Left, 500.0, 400.0, 0);
		const bool cancelSwallowsRelease = cancelRouter.clickCount() == 0
			&& cancelRouter.cancelCount() == 1
			&& cancelUp.swallowed;

		// 7) A document swap invalidates the pick frame captured earlier.
		EditorInputRouter generationRouter;
		generationRouter.setCaptureState(EditorInputCaptureState{ false, true, true });
		generationRouter.capturePickFrame(makeFrame(23, 7, 1.0f));
		generationRouter.setDocumentGeneration(7);
		const bool sameGenerationKeepsFrame = generationRouter.pickFrame().valid;
		generationRouter.setDocumentGeneration(8);
		const bool generationChangeInvalidatesFrame = sameGenerationKeepsFrame
			&& !generationRouter.pickFrame().valid;

		// 8) Event serials strictly increase across routed events.
		bool serialStrictlyIncreasing = clickSerial > 0;
		std::uint64_t previousSerial = 0;
		auto checkSerials = [&](const std::vector<GL_EDITOR::EditorPointerEvent>& events)
		{
			for (const auto& event : events)
			{
				if (event.serial <= previousSerial)
				{
					serialStrictlyIncreasing = false;
				}
				previousSerial = event.serial;
			}
		};
		checkSerials(clickDown.events);
		checkSerials(clickUp.events);
		serialStrictlyIncreasing = serialStrictlyIncreasing
			&& clickDown.events.size() == 1
			&& clickUp.events.size() == 1;

		// 9) Release without a press is ignored.
		EditorInputRouter strayRouter;
		strayRouter.setCaptureState(EditorInputCaptureState{ false, true, true });
		const EditorMouseRouting strayUp = strayRouter.onPointerUp(EditorPointerButton::Left, 500.0, 400.0, 0);
		const bool releaseWithoutPressIgnored = strayUp.events.empty()
			&& strayRouter.clickCount() == 0
			&& !strayUp.swallowed;

		// 10) F5 camera navigation: bare WASD must not move the camera. Movement
		// requires a held navigation modifier: right mouse button (UE-style
		// viewport) or Alt (Maya-style viewport).
		PerspectiveCamera navCamera(
			glm::vec3{ 0.0f, 0.0f, 5.0f }, glm::vec3{ 0.0f, 1.0f, 0.0f }, glm::vec3{ 1.0f, 0.0f, 0.0f },
			60.0f, 1.0f, 0.1f, 100.0f);
		GameCameraControl navControl;
		navControl.setCamera(&navCamera);
		navControl.setMoveSpeed(1.0f);
		navControl.onKey(GLFW_KEY_W, GLFW_PRESS, 0);
		navControl.update();
		const bool bareWasdIgnored = glm::length(navCamera.mPosition - glm::vec3{ 0.0f, 0.0f, 5.0f }) < 1e-5f;
		navControl.onKey(GLFW_KEY_LEFT_ALT, GLFW_PRESS, 0);
		navControl.update();
		const glm::vec3 afterAlt = navCamera.mPosition;
		const bool altModifierMoves = glm::length(afterAlt - glm::vec3{ 0.0f, 0.0f, 4.0f }) < 1e-4f;
		navControl.onKey(GLFW_KEY_LEFT_ALT, GLFW_RELEASE, 0);
		navControl.update();
		const bool modifierReleaseStops = glm::length(navCamera.mPosition - afterAlt) < 1e-5f;
		navControl.onMouse(GLFW_MOUSE_BUTTON_RIGHT, GLFW_PRESS, 0.0, 0.0);
		navControl.update();
		const bool rmbModifierMoves = glm::length(navCamera.mPosition - (afterAlt + glm::vec3{ 0.0f, 0.0f, -1.0f })) < 1e-4f;
		navControl.onMouse(GLFW_MOUSE_BUTTON_RIGHT, GLFW_RELEASE, 0.0, 0.0);
		navControl.onKey(GLFW_KEY_W, GLFW_RELEASE, 0);
		navControl.update();
		const bool wasdRequiresModifier = bareWasdIgnored && altModifierMoves && modifierReleaseStops && rmbModifierMoves;

		const bool passed = clickBelowThreshold
			&& pickFrameKeepsMatrices
			&& pendingBecomesCameraDrag
			&& thresholdScalesWithDpi
			&& uiCaptureBlocksClick
			&& wheelCancelsPending
			&& cancelSwallowsRelease
			&& generationChangeInvalidatesFrame
			&& serialStrictlyIncreasing
			&& releaseWithoutPressIgnored
			&& wasdRequiresModifier;

		const std::string report = "Editor input router stats: clickBelowThreshold=" + yesNo(clickBelowThreshold)
			+ ", pickFrameKeepsMatrices=" + yesNo(pickFrameKeepsMatrices)
			+ ", pendingBecomesCameraDrag=" + yesNo(pendingBecomesCameraDrag)
			+ ", thresholdScalesWithDpi=" + yesNo(thresholdScalesWithDpi)
			+ ", uiCaptureBlocksClick=" + yesNo(uiCaptureBlocksClick)
			+ ", wheelCancelsPending=" + yesNo(wheelCancelsPending)
			+ ", cancelSwallowsRelease=" + yesNo(cancelSwallowsRelease)
			+ ", generationChangeInvalidatesFrame=" + yesNo(generationChangeInvalidatesFrame)
			+ ", serialStrictlyIncreasing=" + yesNo(serialStrictlyIncreasing)
			+ ", releaseWithoutPressIgnored=" + yesNo(releaseWithoutPressIgnored)
			+ ", wasdRequiresModifier=" + yesNo(wasdRequiresModifier)
			+ ", altModifierMoves=" + yesNo(altModifierMoves)
			+ ", rmbModifierMoves=" + yesNo(rmbModifierMoves)
			+ ", modifierReleaseStops=" + yesNo(modifierReleaseStops)
			+ ", passed=" + yesNo(passed);
		reportLine(report);
		if (!passed)
		{
			GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
		}
	}

	// F5-1 (S1 of edit/selection-design.md): ordered identity selection model.
	// This exercises S01–S04 plus the batch/net-zero/stale/label rules without
	// any window, panel or document dependency.
	void reportEditorPicking(GLframework::AppRuntimeContext& context)
	{
		using GL_EDITOR::EditorPickCandidate;
		using GL_EDITOR::EditorPickQuery;
		using GL_EDITOR::EditorPickRay;
		using GL_EDITOR::EditorRect;
		using GL_EDITOR::PickFrame;
		using GL_EDITOR::ResolveStatus;
		using GL_EDITOR::SelectionDomain;
		using GL_EDITOR::SelectionKey;
		using GL_EDITOR::SelectionTargetKind;

		PickFrame frame;
		frame.valid = true;
		frame.frameId = 42;
		frame.documentGeneration = 3;
		frame.contentWidth = 800;
		frame.contentHeight = 600;
		frame.dpiScale = 1.0f;
		frame.contentRect = EditorRect{ 0.0, 0.0, 800.0, 600.0 };
		frame.contentKey = "editor-scene";
		const glm::mat4 viewMatrix = glm::lookAt(
			glm::vec3(0.0f, 0.0f, 5.0f),
			glm::vec3(0.0f, 0.0f, 0.0f),
			glm::vec3(0.0f, 1.0f, 0.0f));
		const glm::mat4 projectionMatrix = glm::perspective(
			glm::radians(60.0f),
			800.0f / 600.0f,
			0.1f,
			100.0f);
		for (int row = 0; row < 4; ++row)
		{
			for (int column = 0; column < 4; ++column)
			{
				frame.viewMatrix[row * 4 + column] = viewMatrix[column][row];
				frame.projectionMatrix[row * 4 + column] = projectionMatrix[column][row];
			}
		}

		const auto makeKey = [](std::uint64_t serialId)
		{
			SelectionKey key{};
			key.domain = SelectionDomain::Scene;
			key.kind = SelectionTargetKind::Object;
			key.documentGeneration = 3;
			key.nameSpace = "primary";
			key.serialId = serialId;
			return key;
		};
		const auto makeCandidate = [&makeKey](std::uint64_t serialId, const glm::vec3& position, const glm::vec3& scale)
		{
			EditorPickCandidate candidate{};
			candidate.key = makeKey(serialId);
			candidate.worldMatrix = glm::translate(glm::mat4(1.0f), position)
				* glm::scale(glm::mat4(1.0f), scale);
			candidate.localBoundsMin = glm::vec3(-1.0f);
			candidate.localBoundsMax = glm::vec3(1.0f);
			return candidate;
		};

		bool centerHit = false;
		bool hitTStable = false;
		bool nearestWins = false;
		bool tieBreakCanonical = false;
		bool missEmpty = false;
		bool missOutside = false;
		bool invalidFrame = false;
		bool staleGeneration = false;
		bool singularInvalid = false;
		bool frustumCulled = false;
		bool instanceMapping = false;
		bool instanceOverflowRejected = false;
		bool instanceEpoch = false;
		bool instanceRevision = false;
		std::uint32_t candidateCount = 0;
		std::uint32_t frustumCulledCount = 0;
		double pickMicroseconds = 0.0;

		EditorPickRay centerRay;
		const bool centerRayOk = GL_EDITOR::buildPickRay(frame, 400.0f, 300.0f, centerRay);

		{
			const std::vector<EditorPickCandidate> candidates{
				makeCandidate(1, glm::vec3(0.0f), glm::vec3(1.0f)),
				makeCandidate(2, glm::vec3(0.0f, 0.0f, -2.0f), glm::vec3(1.0f)),
			};
			const auto result = GL_EDITOR::pickNearest(frame, centerRay, candidates, EditorPickQuery{ 3 });
			centerHit = centerRayOk && result.status == ResolveStatus::Hit
				&& result.hit.has_value() && result.hit->key.serialId == 1;
			// eye z=5, near 4.9, far -95, cube near face z=1 -> t=(4.9-1)/(4.9+95)
			hitTStable = result.hit.has_value() && std::fabs(result.hit->t - 0.03904f) < 2e-3f;
			candidateCount = result.candidateCount;
			pickMicroseconds = result.pickMicroseconds;

			const std::vector<EditorPickCandidate> farOnly{
				makeCandidate(2, glm::vec3(0.0f, 0.0f, -2.0f), glm::vec3(1.0f)),
			};
			const auto farResult = GL_EDITOR::pickNearest(frame, centerRay, farOnly, EditorPickQuery{ 3 });
			nearestWins = farResult.status == ResolveStatus::Hit
				&& farResult.hit.has_value() && farResult.hit->key.serialId == 2;
		}

		{
			// Same depth, serialId 7 minted before 3: canonical order must win.
			const std::vector<EditorPickCandidate> tied{
				makeCandidate(7, glm::vec3(0.0f), glm::vec3(1.0f)),
				makeCandidate(3, glm::vec3(0.0f), glm::vec3(1.0f)),
			};
			const auto result = GL_EDITOR::pickNearest(frame, centerRay, tied, EditorPickQuery{ 3 });
			tieBreakCanonical = result.status == ResolveStatus::Hit
				&& result.hit.has_value() && result.hit->key.serialId == 3;
		}

		{
			const std::vector<EditorPickCandidate> candidates{
				makeCandidate(1, glm::vec3(0.0f), glm::vec3(1.0f)),
			};
			const auto result = GL_EDITOR::pickNearest(frame, centerRay, {}, EditorPickQuery{ 3 });
			missEmpty = result.status == ResolveStatus::Miss;
			EditorPickRay outsideRay;
			const bool outsideOk = GL_EDITOR::buildPickRay(frame, 2.0f, 2.0f, outsideRay);
			const auto outsideResult = GL_EDITOR::pickNearest(frame, outsideRay, candidates, EditorPickQuery{ 3 });
			missOutside = outsideOk && outsideResult.status == ResolveStatus::Miss;
		}

		{
			PickFrame invalid = frame;
			invalid.valid = false;
			EditorPickRay invalidRay;
			const bool invalidRayOk = GL_EDITOR::buildPickRay(invalid, 400.0f, 300.0f, invalidRay);
			const auto invalidResult = GL_EDITOR::pickNearest(
				invalid,
				invalidRay,
				{ makeCandidate(1, glm::vec3(0.0f), glm::vec3(1.0f)) },
				EditorPickQuery{ 3 });
			invalidFrame = !invalidRayOk && invalidResult.status == ResolveStatus::Invalid;

			const auto staleResult = GL_EDITOR::pickNearest(
				frame,
				centerRay,
				{ makeCandidate(1, glm::vec3(0.0f), glm::vec3(1.0f)) },
				EditorPickQuery{ 4 });
			staleGeneration = staleResult.status == ResolveStatus::Stale;

			const auto singularResult = GL_EDITOR::pickNearest(
				frame,
				centerRay,
				{ makeCandidate(1, glm::vec3(0.0f), glm::vec3(0.0f)) },
				EditorPickQuery{ 3 });
			singularInvalid = singularResult.status == ResolveStatus::Invalid;

			// Behind the camera: conservative frustum cull, not a hit.
			const auto culledResult = GL_EDITOR::pickNearest(
				frame,
				centerRay,
				{ makeCandidate(9, glm::vec3(0.0f, 0.0f, 20.0f), glm::vec3(1.0f)) },
				EditorPickQuery{ 3 });
			frustumCulled = culledResult.status == ResolveStatus::Miss
				&& culledResult.frustumCulledCount > 0;
			frustumCulledCount = culledResult.frustumCulledCount;
		}

		{
			// FIX-1 instance mapping: build a temporary instanced host from a scene
			// geometry, compact the visible subset to {2,0} and aim at stable 2.
			std::shared_ptr<GLframework::Geometry> sharedGeometry;
			std::shared_ptr<GLframework::Material> sharedMaterial;
			std::function<void(const std::shared_ptr<GLframework::Object>&)> findMesh =
				[&findMesh, &sharedGeometry, &sharedMaterial](const std::shared_ptr<GLframework::Object>& object)
			{
				if (!object || sharedGeometry)
				{
					return;
				}
				if (object->getType() == GLframework::ObjectType::Mesh)
				{
					auto mesh = std::static_pointer_cast<GLframework::Mesh>(object);
					if (mesh->getGeometry() && mesh->getGeometry()->getShader())
					{
						sharedGeometry = mesh->getGeometry();
						sharedMaterial = mesh->getMaterial();
					}
				}
				for (const auto& child : object->getChildren())
				{
					findMesh(child);
				}
			};
			if (context.renderResources.sceneOffScreen())
			{
				findMesh(context.renderResources.sceneOffScreen());
			}

			if (sharedGeometry)
			{
				GLframework::InstancedMesh instanced(sharedGeometry, sharedMaterial, 3);
				const std::uint64_t baseEpoch = instanced.getInstanceSetEpoch();
				const std::uint64_t baseRevision = instanced.getInstanceRevision();
				const std::vector<glm::mat4> stable{
					glm::translate(glm::mat4(1.0f), glm::vec3(-3.0f, 0.0f, 0.0f)),
					glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, 0.0f)),
					glm::translate(glm::mat4(1.0f), glm::vec3(3.0f, 0.0f, 0.0f)),
				};
				const bool setOk = instanced.setInstanceSet(stable);
				const std::uint64_t afterSetEpoch = instanced.getInstanceSetEpoch();
				const std::uint64_t afterSetRevision = instanced.getInstanceRevision();
				const bool visibleOk = instanced.setVisibleInstances({ 2u, 0u });
				const std::uint64_t afterVisibleEpoch = instanced.getInstanceSetEpoch();
				const std::uint64_t afterVisibleRevision = instanced.getInstanceRevision();

				const float halfWidth = std::tan(glm::radians(30.0f)) * 5.0f * (800.0f / 600.0f);
				const float contentX = (3.0f / halfWidth + 1.0f) * 0.5f * 800.0f;
				EditorPickRay instancedRay;
				const bool instancedRayOk = GL_EDITOR::buildPickRay(frame, contentX, 300.0f, instancedRay);

				std::vector<EditorPickCandidate> instancedCandidates;
				for (std::uint32_t slot = 0; slot < instanced.getVisibleInstanceIndices().size(); ++slot)
				{
					std::uint32_t stableIndex = 0;
					if (!instanced.getStableIndexForVisibleSlot(slot, &stableIndex))
					{
						continue;
					}
					EditorPickCandidate candidate{};
					candidate.key = makeKey(50);
					candidate.key.hasInstance = true;
					candidate.key.stableInstanceIndex = stableIndex;
					candidate.key.instanceSetEpoch = instanced.getInstanceSetEpoch();
					candidate.worldMatrix = instanced.getCpuInstanceMatrices()[stableIndex];
					candidate.localBoundsMin = glm::vec3(-0.5f);
					candidate.localBoundsMax = glm::vec3(0.5f);
					instancedCandidates.push_back(candidate);
				}
				const auto instancedResult = GL_EDITOR::pickNearest(
					frame,
					instancedRay,
					instancedCandidates,
					EditorPickQuery{ 3 });
				instanceMapping = instancedRayOk
					&& instancedResult.status == ResolveStatus::Hit
					&& instancedResult.hit.has_value()
					&& instancedResult.hit->key.hasInstance
					&& instancedResult.hit->key.stableInstanceIndex == 2u
					&& instancedResult.hit->key.instanceSetEpoch == instanced.getInstanceSetEpoch();

				const std::vector<glm::mat4> overflow(4, glm::mat4(1.0f));
				instanceOverflowRejected = !instanced.setInstanceSet(overflow)
					&& instanced.getLastError().find("instance-overflow") != std::string::npos
					&& instanced.getStableInstanceCount() == 3u;
				instanceEpoch = setOk && visibleOk
					&& afterSetEpoch == baseEpoch + 1
					&& afterVisibleEpoch == afterSetEpoch;
				instanceRevision = afterSetRevision > baseRevision
					&& afterVisibleRevision >= afterSetRevision;

				// The constructor enabled the instance attributes on the shared
				// geometry VAO; restore the previous attribute state.
				if (auto shader = sharedGeometry->getShader())
				{
					for (const char* name : { "col0", "col1", "col2", "col3" })
					{
						const GLuint location = glGetAttribLocation(shader->getProgram(), name);
						if (location != static_cast<GLuint>(-1))
						{
							glDisableVertexAttribArray(location);
						}
					}
				}
			}
		}

		// ---- F5-4b: viewport click -> selection policy (design 2.1, S08-S10, S16) ----
		using GL_EDITOR::ObjectSelectionModel;
		using GL_EDITOR::SelectionSource;
		using GL_EDITOR::ViewportPickEffect;
		ObjectSelectionModel clickModel(3);
		const auto clickA = std::make_shared<GLframework::Object>(glm::vec3{ 0.0f });
		const auto clickB = std::make_shared<GLframework::Object>(glm::vec3{ 1.0f });
		const auto clickC = std::make_shared<GLframework::Object>(glm::vec3{ 2.0f });
		GL_EDITOR::EditorPickResult hitResult{};
		hitResult.status = ResolveStatus::Hit;
		hitResult.candidateCount = 2;
		GL_EDITOR::EditorPickResult missResult{};
		missResult.status = ResolveStatus::Miss;
		GL_EDITOR::EditorPickResult invalidResult{};
		invalidResult.status = ResolveStatus::Invalid;
		invalidResult.reason = "pick-frame-invalid";
		GL_EDITOR::EditorPickResult staleResult{};
		staleResult.status = ResolveStatus::Stale;
		staleResult.reason = "stale-generation";

		// clickReplace: a plain click replaces [A,B] with [C].
		const bool replaceA = clickModel.applyViewportPick(hitResult, clickA, false) == ViewportPickEffect::Replaced
			&& clickModel.selectionCount() == 1 && clickModel.primaryObject() == clickA;
		const bool replaceB = clickModel.applyViewportPick(hitResult, clickB, false) == ViewportPickEffect::Replaced
			&& clickModel.selectionCount() == 1 && clickModel.primaryObject() == clickB;
		const bool clickReplace = replaceA && replaceB
			&& clickModel.applyViewportPick(hitResult, clickC, false) == ViewportPickEffect::Replaced
			&& clickModel.selectionCount() == 1 && clickModel.primaryObject() == clickC;
		// ctrlToggle: add appends and makes primary; toggling the primary removes it
		// and promotes the last survivor; removing the last item empties.
		const bool toggleAdd = clickModel.applyViewportPick(hitResult, clickA, true) == ViewportPickEffect::Toggled
			&& clickModel.selectionCount() == 2 && clickModel.primaryObject() == clickA;
		const bool toggleAddSecond = clickModel.applyViewportPick(hitResult, clickB, true) == ViewportPickEffect::Toggled
			&& clickModel.selectionCount() == 3 && clickModel.primaryObject() == clickB;
		const bool toggleRemovePrimary = clickModel.applyViewportPick(hitResult, clickB, true) == ViewportPickEffect::Toggled
			&& clickModel.selectionCount() == 2 && clickModel.primaryObject() == clickA;
		const bool toggleRemoveSecondary = clickModel.applyViewportPick(hitResult, clickC, true) == ViewportPickEffect::Toggled
			&& clickModel.selectionCount() == 1 && clickModel.primaryObject() == clickA;
		const bool toggleRemoveLast = clickModel.applyViewportPick(hitResult, clickA, true) == ViewportPickEffect::Toggled
			&& clickModel.selectionCount() == 0 && clickModel.primaryObject() == nullptr;
		const bool ctrlToggle = toggleAdd && toggleAddSecond && toggleRemovePrimary && toggleRemoveSecondary && toggleRemoveLast;
		// A miss on empty space clears a plain selection; Ctrl+miss keeps it.
		clickModel.applyViewportPick(hitResult, clickA, false);
		const bool missClears = clickModel.applyViewportPick(missResult, nullptr, false) == ViewportPickEffect::Cleared
			&& clickModel.selectionCount() == 0;
		clickModel.applyViewportPick(hitResult, clickA, false);
		const bool ctrlMissKeeps = clickModel.applyViewportPick(missResult, nullptr, true) == ViewportPickEffect::Kept
			&& clickModel.selectionCount() == 1 && clickModel.primaryObject() == clickA;
		const bool invalidKeeps = clickModel.applyViewportPick(invalidResult, nullptr, false) == ViewportPickEffect::Kept
			&& clickModel.selectionCount() == 1 && clickModel.primaryObject() == clickA;
		const bool staleKeeps = clickModel.applyViewportPick(staleResult, nullptr, false) == ViewportPickEffect::Kept
			&& clickModel.selectionCount() == 1 && clickModel.primaryObject() == clickA;
		const bool hitWithoutObjectKeeps = clickModel.applyViewportPick(hitResult, nullptr, false) == ViewportPickEffect::Kept
			&& clickModel.selectionCount() == 1 && clickModel.primaryObject() == clickA;
		// Ctrl+miss on an already empty selection is a no-op, not a clear broadcast.
		clickModel.applyViewportPick(missResult, nullptr, false);
		const bool ctrlMissOnEmptyKeeps = clickModel.applyViewportPick(missResult, nullptr, true) == ViewportPickEffect::Kept
			&& clickModel.selectionCount() == 0;
		// pickSceneAt guards: invalid frame and clicks outside the content rect are
		// Invalid (never Miss, so they cannot clear the selection).
		const GL_EDITOR::EditorPickClickOutcome outsideOutcome = GL_EDITOR::pickSceneAt(frame, -3.0, 10.0, nullptr);
		const bool outsideContentInvalid = outsideOutcome.result.status == ResolveStatus::Invalid
			&& outsideOutcome.result.reason == "point-outside-content" && outsideOutcome.object == nullptr;
		PickFrame invalidPickFrame{};
		const GL_EDITOR::EditorPickClickOutcome invalidFrameOutcome = GL_EDITOR::pickSceneAt(invalidPickFrame, 400.0, 300.0, nullptr);
		const bool invalidPickFrameRejected = invalidFrameOutcome.result.status == ResolveStatus::Invalid
			&& invalidFrameOutcome.result.reason == "pick-frame-invalid";
		// Every live object receives a unique non-zero serial id from its
		// constructor; SelectionKey derives from it, so two distinct objects must
		// never collapse onto the same canonical key (otherwise every hit would
		// resolve to the first candidate).
		const std::shared_ptr<GLframework::Object> serialObjectA = std::make_shared<GLframework::Object>();
		const std::shared_ptr<GLframework::Object> serialObjectB = std::make_shared<GLframework::Object>();
		const bool serialIdsAssigned = serialObjectA->getSerialId() != 0
			&& serialObjectB->getSerialId() != 0
			&& serialObjectA->getSerialId() != serialObjectB->getSerialId();
		const bool clickPolicy = clickReplace && ctrlToggle && missClears && ctrlMissKeeps
			&& invalidKeeps && staleKeeps && hitWithoutObjectKeeps && ctrlMissOnEmptyKeeps
			&& outsideContentInvalid && invalidPickFrameRejected && serialIdsAssigned;

		const bool passed = centerHit && hitTStable && nearestWins && tieBreakCanonical
			&& missEmpty && missOutside && invalidFrame && staleGeneration
			&& singularInvalid && frustumCulled && instanceMapping
			&& instanceOverflowRejected && instanceEpoch && instanceRevision
			&& clickPolicy;

		std::cout << "Editor pick stats: centerHit=" << (centerHit ? "yes" : "no")
			<< ", hitTStable=" << (hitTStable ? "yes" : "no")
			<< ", nearestWins=" << (nearestWins ? "yes" : "no")
			<< ", tieBreakCanonical=" << (tieBreakCanonical ? "yes" : "no")
			<< ", missEmpty=" << (missEmpty ? "yes" : "no")
			<< ", missOutside=" << (missOutside ? "yes" : "no")
			<< ", invalidFrame=" << (invalidFrame ? "yes" : "no")
			<< ", staleGeneration=" << (staleGeneration ? "yes" : "no")
			<< ", singularInvalid=" << (singularInvalid ? "yes" : "no")
			<< ", frustumCulled=" << (frustumCulled ? "yes" : "no")
			<< ", instancedStableIndex=" << (instanceMapping ? "yes" : "no")
			<< ", instanceOverflowRejected=" << (instanceOverflowRejected ? "yes" : "no")
			<< ", instanceEpoch=" << (instanceEpoch ? "yes" : "no")
			<< ", instanceRevision=" << (instanceRevision ? "yes" : "no")
			<< ", clickReplace=" << (clickReplace ? "yes" : "no")
			<< ", ctrlToggle=" << (ctrlToggle ? "yes" : "no")
			<< ", missClears=" << (missClears ? "yes" : "no")
			<< ", ctrlMissKeeps=" << (ctrlMissKeeps ? "yes" : "no")
			<< ", invalidKeeps=" << (invalidKeeps ? "yes" : "no")
			<< ", staleKeeps=" << (staleKeeps ? "yes" : "no")
			<< ", outsideContentInvalid=" << (outsideContentInvalid ? "yes" : "no")
			<< ", clickPolicy=" << (clickPolicy ? "yes" : "no")
			<< ", serialIdsAssigned=" << (serialIdsAssigned ? "yes" : "no")
			<< ", candidateCount=" << candidateCount
			<< ", frustumCulledCount=" << frustumCulledCount
			<< ", pickUs=" << static_cast<long long>(pickMicroseconds)
			<< ", passed=" << (passed ? "yes" : "no")
			<< std::endl;
		reportLine("Editor pick stats");
		if (!passed)
		{
			GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
		}
	}
	// The light sees a box only when its instance translation cancels the
	// host translation. Query coverage without changing framebuffer contents.
	bool verifyInstanceShadow(GLframework::AppRuntimeContext& context, bool point)
	{
		using namespace GLframework;
		auto shader = context.renderResources.renderer()->getShader(MaterialType::PBRInstancedMaterial);
		auto geometry = Geometry::createBox(shader, 1, 1, 1);
		auto material = std::make_shared<Material>();
		material->setMaterialType(MaterialType::PBRInstancedMaterial);
		auto mesh = std::make_shared<InstancedMesh>(geometry, material, 1);
		mesh->setPosition({ 4, 0, 0 });
		Shader depth(point ? "shaders/shadowDistance/shadowDistance.vert" : "shaders/shadow/shadow.vert",
			point ? "shaders/shadowDistance/shadowDistance.frag" : "shaders/shadow/shadow.frag");
		GLboolean mask[4]{};
		glGetBooleanv(GL_COLOR_WRITEMASK, mask);
		const bool depthTest = glIsEnabled(GL_DEPTH_TEST);
		GLint previousProgram = 0;
		glGetIntegerv(GL_CURRENT_PROGRAM, &previousProgram);
		glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
		glDisable(GL_DEPTH_TEST);
		GLuint query = 0;
		glGenQueries(1, &query);
		depth.begin();
		depth.setMat4(point ? "lightSpaceMatrix" : "lightMatrix", glm::mat4(1));
		if (point) depth.setFloat("far_plane", 10.0f);
		auto covered = [&](float x)
		{
			mesh->uploadVisibleMatricesDirect({ glm::translate(glm::mat4(1), glm::vec3(x, 0, 0)) });
			glBeginQuery(GL_ANY_SAMPLES_PASSED, query);
			ShadowMeshDraw::drawOpaque(mesh, depth);
			glEndQuery(GL_ANY_SAMPLES_PASSED);
			GLuint result = 0;
			glGetQueryObjectuiv(query, GL_QUERY_RESULT, &result);
			return result != 0;
		};
		const bool inside = covered(-4);
		const bool outside = covered(0);
		depth.end();
		glUseProgram(previousProgram);
		glDeleteQueries(1, &query);
		if (depthTest) glEnable(GL_DEPTH_TEST);
		glColorMask(mask[0], mask[1], mask[2], mask[3]);
		std::cout << "Instance shadow " << (point ? "point" : "directional")
			<< " inside=" << inside << " outside=" << outside << std::endl;
		return inside && !outside;
	}

	// A rejected parent must not hide a visible child. Reuse one queue to
	// exercise cache invalidation, camera changes and unbounded views.
	bool verifyRenderVisibility(const std::shared_ptr<GLframework::Geometry>& source)
	{
		using namespace GLframework;
		auto scene = std::make_shared<Scene>();
		auto geometry = Geometry::createBox(source->getShader(), 2, 2, 2);
		auto pbr = std::make_shared<Material>();
		pbr->setMaterialType(MaterialType::PBRMaterial);
		auto parent = std::make_shared<Mesh>(geometry, pbr);
		auto child = std::make_shared<Mesh>(geometry, pbr);
		parent->setPosition({ 20, 0, -5 });
		child->setPosition({ -20, 0, 0 });
		parent->addChild(child);
		scene->addChild(parent);
		PerspectiveCamera camera({ 0, 0, 0 }, { 0, 1, 0 }, { 1, 0, 0 }, 90, 1, 1, 10);
		RenderQueue queue;
		bool ok = true;
		auto check = [&](bool condition, const char* name)
		{
			if (!condition) std::cout << "Visibility check failed: " << name << std::endl;
			ok &= condition;
		};
		queue.build(scene, &camera);
		const auto& opaque = queue.getOpacityObjects();
		check(opaque.size() == 1 && opaque.front() == child && queue.getPbrOpacityObjects() == opaque, "outside parent and inside child");
		const auto& casters = queue.getShadowCandidates();
		check(casters.size() == 2 && casters.front() == parent, "offscreen caster retained");
		const VisibilityView light(camera.getProjectionMatrix()
			* glm::lookAt(glm::vec3(20, 0, 0), glm::vec3(20, 0, -1), glm::vec3(0, 1, 0)));
		check(light.visible(*parent) && !light.visible(*child), "independent light view");
		check(queue.visibilityStats().rejected == 1 && queue.visibilityStats().tested == 2, "visibility counters");
		parent->setPosition({ 0, 0, 5 });
		queue.build(scene, &camera);
		check(opaque.empty(), "behind camera");
		parent->setPosition({ 0, 0, -11 });
		queue.build(scene, &camera);
		check(opaque.size() == 1 && opaque.front() == parent, "far plane contact");
		parent->setPosition({ 0, 0, -12 });
		queue.build(scene, &camera);
		check(opaque.empty(), "past far plane");
		parent->setScale({ 1, 1, -3 });
		queue.build(scene, &camera);
		check(opaque.size() == 1, "negative nonuniform scale");
		queue.build(scene, nullptr);
		check(opaque.size() == 2, "unbounded view");
		auto legacy = std::make_shared<Material>();
		legacy->setMaterialType(MaterialType::PhongMaterial);
		legacy->setColorBlendState(true);
		auto nearMesh = std::make_shared<Mesh>(geometry, legacy);
		auto farMesh = std::make_shared<Mesh>(geometry, legacy);
		auto hidden = std::make_shared<Mesh>(geometry, legacy);
		nearMesh->setPosition({ 0, 0, -2 });
		farMesh->setPosition({ 0, 0, -7 });
		hidden->setPosition({ 0, 0, 4 });
		scene->addChild(nearMesh);
		scene->addChild(farMesh);
		scene->addChild(hidden);
		queue.build(scene, &camera);
		const auto& alpha = queue.getTransparentObjects();
		check(alpha.size() == 2 && alpha[0] == farMesh && alpha[1] == nearMesh
			&& queue.getLegacyTransparentObjects() == alpha, "transparent cull before depth sort");
		camera.mRight.x = -1;
		queue.build(scene, &camera);
		check(alpha.size() == 1 && alpha.front() == hidden, "rotated camera");
		auto instanced = std::make_shared<InstancedMesh>(Geometry::createBox(source->getShader(), 1, 1, 1), pbr, 1);
		instanced->setPosition({ 80, 0, 0 });
		scene->addChild(instanced);
		auto unknown = std::make_shared<Mesh>(nullptr, pbr);
		unknown->setPosition({ 80, 0, 0 });
		scene->addChild(unknown);
		auto screen = std::make_shared<Material>();
		screen->setMaterialType(MaterialType::ScreenMaterial);
		auto overlay = std::make_shared<Mesh>(geometry, screen);
		overlay->setPosition({ 80, 0, 0 });
		scene->addChild(overlay);
		queue.build(scene, &camera);
		check(opaque.size() == 3 && opaque[0] == instanced && opaque[1] == unknown && opaque[2] == overlay
			&& queue.visibilityStats().unbounded == 3, "unbounded meshes survive");
		check(casters.size() == 5, "shadow list rebuilt without transparent meshes");
		screen->setMaterialType(MaterialType::AtmosphereMaterial);
		check(light.visible(*overlay), "shader overrides clip depth");
		queue.build(nullptr, nullptr);
		check(casters.empty() && opaque.empty() && alpha.empty() && queue.visibilityStats().tested == 0, "clear stale views");

		// A camera-compacted belt VBO is shared by all render passes. A hidden
		// instance can still cast a shadow into this camera.
		GL_SOLAR::SolarSystemBuildResult belt{};
		auto& group = belt.asteroidGroups.emplace_back();
		group.mesh = instanced;
		group.positions.emplace_back(0, 0, -4);
		group.bounds.emplace_back(0, 0, -4, 1);
		group.sizes.push_back(1);
		group.tiltX.push_back(0);
		group.tiltZ.push_back(0);
		group.spinBase.push_back(0);
		group.spinRate.push_back(1);
		instanced->setCastShadow(false);
		GL_SOLAR::updateSolarSystem(belt, 0, &camera);
		check(instanced->getInstanceCount() == 0, "noncasting belt camera compaction");
		instanced->setCastShadow(true);
		GL_SOLAR::updateSolarSystem(belt, 0, &camera);
		check(instanced->getInstanceCount() == 1, "retain offscreen belt caster");
		camera.mRight.x = 1;
		instanced->setCastShadow(false);
		GL_SOLAR::updateSolarSystem(belt, 0, &camera);
		check(instanced->getInstanceCount() == 1, "returning belt instance");
		return ok;
	}

	// F5-V (06 §1/§8.5, S11): instanced mesh contract. Exercises InstancedMesh
	// over the scene's shared geometry/material: VBO creation/upload/deletion,
	// stable vs visible CPU views, slot -> stable-index mapping, revision/epoch,
	// overflow and out-of-range rejection with state preservation, zero-visible
	// upload clearing, legacy uploadMatrices truncation and the kMaxInstances
	// guard.
	void reportInstancedMesh(GLframework::AppRuntimeContext& context)
	{
		bool sharedResources = false;
		bool vboCreated = false;
		bool vboUploadMatchesVisible = false;
		bool stableRoundTrip = false;
		bool epochBumpedOnSet = false;
		bool epochStableOnVisible = false;
		bool visibleReorderOk = false;
		bool slotMappingOk = false;
		bool revisionBumpsOnContentChange = false;
		bool revisionStableOnSameContent = false;
		bool markChangedBumpsRevision = false;
		bool setOverflowRejected = false;
		bool setOverflowStateUnchanged = false;
		bool visibleOverflowRejected = false;
		bool visibleBadIndexRejected = false;
		bool rejectedVisibleLeavesState = false;
		bool zeroVisibleAccepted = false;
		bool zeroVisibleClearsUpload = false;
		bool sortKeepsIdentity = false;
		bool legacyTruncatesToCapacity = false;
		bool legacyKeepsEpoch = false;
		bool legacyUpdatePath = false;
		bool kMaxInstancesRejected = false;
		bool vboDeletedAfterDestroy = false;
		// P-2 (task-32): uploadVisibleMatricesDirect fast path + legacy tail clear.
		bool directUploadMatchesLegacy = false;
		bool directEpochStable = false;
		bool directRevisionBumps = false;
		bool directMappingOk = false;
		bool directTruncatesToCapacity = false;
		bool directShrinkClearsTail = false;
		bool directEmptyClearsUpload = false;
		bool directUpdatePathOk = false;
		bool directRefillAfterEmptyOk = false;
		bool tailClearsStaleSlots = false;

		std::shared_ptr<GLframework::Geometry> sharedGeometry;
		std::shared_ptr<GLframework::Material> sharedMaterial;
		std::function<void(const std::shared_ptr<GLframework::Object>&)> findMesh =
			[&findMesh, &sharedGeometry, &sharedMaterial](const std::shared_ptr<GLframework::Object>& object)
		{
			if (!object || sharedGeometry)
			{
				return;
			}
			if (object->getType() == GLframework::ObjectType::Mesh)
			{
				auto mesh = std::static_pointer_cast<GLframework::Mesh>(object);
				if (mesh->getGeometry() && mesh->getGeometry()->getShader())
				{
					sharedGeometry = mesh->getGeometry();
					sharedMaterial = mesh->getMaterial();
				}
			}
			for (const auto& child : object->getChildren())
			{
				findMesh(child);
			}
		};
		if (context.renderResources.sceneOffScreen())
		{
			findMesh(context.renderResources.sceneOffScreen());
		}

		if (sharedGeometry && sharedMaterial)
		{
			sharedResources = true;
			constexpr unsigned int kCapacity = 4;
			unsigned int mainVbo = 0;
			{
				GLframework::InstancedMesh instanced(sharedGeometry, sharedMaterial, kCapacity);
				mainVbo = instanced.getMatrixVbo();
				vboCreated = mainVbo != 0 && glIsBuffer(mainVbo) == GL_TRUE;

				const std::uint64_t baseEpoch = instanced.getInstanceSetEpoch();
				const std::uint64_t baseRevision = instanced.getInstanceRevision();
				const std::uint64_t baseVisibleRevision = instanced.getVisibleRevision();

				const std::vector<glm::mat4> stable{
					glm::translate(glm::mat4(1.0f), glm::vec3(-3.0f, 0.0f, 0.0f)),
					glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, 0.0f)),
					glm::translate(glm::mat4(1.0f), glm::vec3(3.0f, 0.0f, 0.0f)),
					glm::translate(glm::mat4(1.0f), glm::vec3(6.0f, 0.0f, 0.0f)),
				};

				// Reads back the whole VBO allocation (capacity slots, row-major
				// column pairs just as the instance attributes consume them).
				const auto readMatrixVbo = [&instanced, kCapacity](std::vector<glm::mat4>& out) -> bool
				{
					const unsigned int vbo = instanced.getMatrixVbo();
					if (vbo == 0)
					{
						return false;
					}
					GLint previousBuffer = 0;
					glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &previousBuffer);
					out.assign(kCapacity, glm::mat4(0.0f));
					glBindBuffer(GL_ARRAY_BUFFER, vbo);
					glGetBufferSubData(GL_ARRAY_BUFFER, 0, static_cast<GLsizeiptr>(sizeof(glm::mat4) * kCapacity), out.data());
					glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(previousBuffer));
					return true;
				};

				// ---- setInstanceSet: stable view, upload, epoch/revision ----
				const bool setOk = instanced.setInstanceSet(stable);
				const std::uint64_t afterSetEpoch = instanced.getInstanceSetEpoch();
				const std::uint64_t afterSetRevision = instanced.getInstanceRevision();
				epochBumpedOnSet = setOk && afterSetEpoch == baseEpoch + 1 && afterSetRevision > baseRevision;
				stableRoundTrip = setOk
					&& instanced.getStableInstanceCount() == kCapacity
					&& instanced.getCpuInstanceMatrices() == stable
					&& instanced.getVisibleInstanceIndices() == std::vector<std::uint32_t>({ 0u, 1u, 2u, 3u })
					&& instanced.getVisibleMatrices() == stable
					&& instanced.getInstanceCount() == kCapacity
					&& instanced.getLastError().empty();
				std::vector<glm::mat4> identityUpload;
				const bool identityReadOk = readMatrixVbo(identityUpload);
				const bool identityUploadOk = identityReadOk
					&& identityUpload.size() == kCapacity
					&& identityUpload[0] == stable[0] && identityUpload[1] == stable[1]
					&& identityUpload[2] == stable[2] && identityUpload[3] == stable[3];

				// ---- visible subset {3,0}: no epoch bump, upload compacted ----
				const bool visibleOk = instanced.setVisibleInstances({ 3u, 0u });
				const std::uint64_t afterVisibleEpoch = instanced.getInstanceSetEpoch();
				const std::uint64_t afterVisibleRevision = instanced.getInstanceRevision();
				epochStableOnVisible = visibleOk && afterVisibleEpoch == afterSetEpoch;
				visibleReorderOk = visibleOk
					&& instanced.getInstanceCount() == 2u
					&& instanced.getVisibleInstanceIndices() == std::vector<std::uint32_t>({ 3u, 0u })
					&& instanced.getVisibleMatrices().size() == 2u
					&& instanced.getVisibleMatrices()[0] == stable[3]
					&& instanced.getVisibleMatrices()[1] == stable[0]
					&& instanced.getVisibleInstanceIndices().size() == 2u;
				std::uint32_t mapped = 0xFFFFFFFFu;
				const bool slot0Maps = instanced.getStableIndexForVisibleSlot(0u, &mapped) && mapped == 3u;
				const bool slot1Maps = instanced.getStableIndexForVisibleSlot(1u, &mapped) && mapped == 0u;
				const bool slot2Rejected = !instanced.getStableIndexForVisibleSlot(2u, &mapped);
				const bool nullOutputRejected = !instanced.getStableIndexForVisibleSlot(0u, nullptr);
				slotMappingOk = slot0Maps && slot1Maps && slot2Rejected && nullOutputRejected;
				// The uniform path draws straight from the CPU visible list
				// (getVisibleMatrices/getInstanceCount asserted above); the VBO
				// is the attrib path and is refreshed by updateMatrices(), which
				// also switches matricesUpdateState to 0 and compacts the
				// visible subset into the upload buffer.
				instanced.updateMatrices();
				std::vector<glm::mat4> visibleUpload;
				const bool visibleReadOk = readMatrixVbo(visibleUpload);
				vboUploadMatchesVisible = identityUploadOk && visibleReadOk
					&& instanced.getMatricesUpdateState() == 0
					&& visibleUpload.size() == kCapacity
					&& visibleUpload[0] == stable[3] && visibleUpload[1] == stable[0]
					&& visibleUpload[2] == glm::mat4(0.0f) && visibleUpload[3] == glm::mat4(0.0f);

				// ---- revision: content change bumps, identical re-set does not ----
				revisionBumpsOnContentChange = visibleOk
					&& afterVisibleRevision > afterSetRevision
					&& instanced.getVisibleRevision() > baseVisibleRevision;
				const std::uint64_t revisionBeforeSame = instanced.getInstanceRevision();
				const std::uint64_t epochBeforeSame = instanced.getInstanceSetEpoch();
				const bool sameContentOk = instanced.setVisibleInstances({ 3u, 0u });
				revisionStableOnSameContent = sameContentOk
					&& instanced.getInstanceRevision() == revisionBeforeSame
					&& instanced.getInstanceSetEpoch() == epochBeforeSame;
				const std::uint64_t revisionBeforeMark = instanced.getInstanceRevision();
				instanced.markInstanceMatricesChanged();
				markChangedBumpsRevision = instanced.getInstanceRevision() == revisionBeforeMark + 1;

				// ---- setInstanceSet overflow: rejected, state preserved ----
				const std::uint64_t revisionBeforeSetOverflow = instanced.getInstanceRevision();
				const std::uint64_t epochBeforeSetOverflow = instanced.getInstanceSetEpoch();
				const std::vector<glm::mat4> setOverflow(5, glm::mat4(1.0f));
				const bool setOverflowCallRejected = !instanced.setInstanceSet(setOverflow);
				setOverflowRejected = setOverflowCallRejected
					&& instanced.getLastError().find("instance-overflow") != std::string::npos;
				setOverflowStateUnchanged = setOverflowRejected
					&& instanced.getStableInstanceCount() == kCapacity
					&& instanced.getCpuInstanceMatrices() == stable
					&& instanced.getInstanceSetEpoch() == epochBeforeSetOverflow
					&& instanced.getInstanceRevision() == revisionBeforeSetOverflow
					&& instanced.getVisibleInstanceIndices() == std::vector<std::uint32_t>({ 3u, 0u })
					&& instanced.getVisibleMatrices().size() == 2u
					&& instanced.getInstanceCount() == 2u;

				// ---- setVisibleInstances: overflow / out-of-range rejected ----
				const std::uint64_t revisionBeforeVisibleReject = instanced.getInstanceRevision();
				const std::uint64_t epochBeforeVisibleReject = instanced.getInstanceSetEpoch();
				const bool visibleOverflowCallRejected = !instanced.setVisibleInstances({ 0u, 1u, 2u, 3u, 0u });
				const bool visibleOverflowError = instanced.getLastError().find("instance-overflow") != std::string::npos;
				visibleOverflowRejected = visibleOverflowCallRejected && visibleOverflowError;
				const bool visibleBadIndexCallRejected = !instanced.setVisibleInstances({ 0u, 99u });
				const bool visibleBadIndexError = instanced.getLastError().find("instance-index-out-of-range") != std::string::npos;
				visibleBadIndexRejected = visibleBadIndexCallRejected && visibleBadIndexError;
				rejectedVisibleLeavesState = visibleOverflowCallRejected && visibleOverflowError
					&& visibleBadIndexCallRejected && visibleBadIndexError
					&& instanced.getInstanceRevision() == revisionBeforeVisibleReject
					&& instanced.getInstanceSetEpoch() == epochBeforeVisibleReject
					&& instanced.getVisibleInstanceIndices() == std::vector<std::uint32_t>({ 3u, 0u })
					&& instanced.getVisibleMatrices().size() == 2u
					&& instanced.getInstanceCount() == 2u;

				// ---- zero visible list: accepted, upload cleared (no stale box) ----
				const std::uint64_t revisionBeforeZero = instanced.getInstanceRevision();
				const bool zeroOk = instanced.setVisibleInstances({});
				zeroVisibleAccepted = zeroOk
					&& instanced.getInstanceCount() == 0u
					&& instanced.getVisibleInstanceIndices().empty()
					&& instanced.getVisibleMatrices().empty()
					&& instanced.getInstanceSetEpoch() == epochBeforeVisibleReject
					&& instanced.getInstanceRevision() > revisionBeforeZero;
				instanced.updateMatrices();
				std::vector<glm::mat4> zeroUpload;
				const bool zeroReadOk = readMatrixVbo(zeroUpload);
				bool allZero = zeroReadOk && zeroUpload.size() == kCapacity;
				for (const auto& matrix : zeroUpload)
				{
					if (matrix != glm::mat4(0.0f))
					{
						allZero = false;
					}
				}
				zeroVisibleClearsUpload = allZero;

				// ---- sortMatrix reorders the visible upload only ----
				instanced.setVisibleInstances({ 3u, 0u });
				const std::uint64_t sortEpochBefore = instanced.getInstanceSetEpoch();
				// Eye on +X: camera-space depth grows with x, so far(-3) sorts
				// before near(6) and visible {3,0} becomes {0,3}.
				const glm::mat4 sortView = glm::lookAt(
					glm::vec3(15.0f, 0.0f, 0.0f), glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
				instanced.sortMatrix(sortView);
				std::uint32_t sortSlot0 = 0xFFFFFFFFu;
				std::uint32_t sortSlot1 = 0xFFFFFFFFu;
				sortKeepsIdentity = instanced.getVisibleInstanceIndices() == std::vector<std::uint32_t>({ 0u, 3u })
					&& instanced.getVisibleMatrices().size() == 2u
					&& instanced.getVisibleMatrices()[0] == stable[0]
					&& instanced.getVisibleMatrices()[1] == stable[3]
					&& instanced.getStableIndexForVisibleSlot(0u, &sortSlot0) && sortSlot0 == 0u
					&& instanced.getStableIndexForVisibleSlot(1u, &sortSlot1) && sortSlot1 == 3u
					&& instanced.getInstanceCount() == 2u
					&& instanced.getInstanceSetEpoch() == sortEpochBefore;
			}
			vboDeletedAfterDestroy = mainVbo != 0 && glIsBuffer(mainVbo) == GL_FALSE;

			// ---- legacy uploadMatrices: silent truncation to capacity, identity
			// mapping, and epoch kept (legacy callers never rebuilt the set) ----
			{
				GLframework::InstancedMesh legacy(sharedGeometry, sharedMaterial, 2);
				const std::uint64_t legacyBaseEpoch = legacy.getInstanceSetEpoch();
				const std::vector<glm::mat4> legacyMatrices{
					glm::translate(glm::mat4(1.0f), glm::vec3(-1.0f, 0.0f, 0.0f)),
					glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, 0.0f)),
					glm::translate(glm::mat4(1.0f), glm::vec3(1.0f, 0.0f, 0.0f)),
				};
				legacy.uploadMatrices(legacyMatrices);
				const std::vector<glm::mat4> legacyStable{ legacyMatrices[0], legacyMatrices[1] };
				legacyTruncatesToCapacity = legacy.getStableInstanceCount() == 2u
					&& legacy.getCpuInstanceMatrices() == legacyStable
					&& legacy.getVisibleMatrices() == legacyStable
					&& legacy.getVisibleInstanceIndices() == std::vector<std::uint32_t>({ 0u, 1u })
					&& legacy.getInstanceCount() == 2u;
				legacyKeepsEpoch = legacy.getInstanceSetEpoch() == legacyBaseEpoch;
				legacy.updateMatrices();
				legacyUpdatePath = legacy.getVisibleMatrices() == legacyStable
					&& legacy.getMatricesUpdateState() == 0
					&& legacy.getInstanceCount() == 2u;
			}

			// ---- P-2: uploadVisibleMatricesDirect must be observably identical
			// to the legacy uploadMatrices(visible) path, without its extra
			// copies, and shrink must clear only the stale VBO tail ----
			{
				// Reads the whole VBO allocation of an arbitrary capacity.
				const auto readVboOf = [](GLframework::InstancedMesh& mesh, unsigned int capacity, std::vector<glm::mat4>& out) -> bool
				{
					const unsigned int vbo = mesh.getMatrixVbo();
					if (vbo == 0)
					{
						return false;
					}
					GLint previousBuffer = 0;
					glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &previousBuffer);
					out.assign(capacity, glm::mat4(0.0f));
					glBindBuffer(GL_ARRAY_BUFFER, vbo);
					glGetBufferSubData(GL_ARRAY_BUFFER, 0, static_cast<GLsizeiptr>(sizeof(glm::mat4) * capacity), out.data());
					glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(previousBuffer));
					return true;
				};
				const auto allZeroFrom = [](const std::vector<glm::mat4>& upload, std::size_t first) -> bool
				{
					for (std::size_t index = first; index < upload.size(); ++index)
					{
						if (upload[index] != glm::mat4(0.0f))
						{
							return false;
						}
					}
					return true;
				};
				constexpr unsigned int kDirectCapacity = 4;
				const std::vector<glm::mat4> visibleA{
					glm::translate(glm::mat4(1.0f), glm::vec3(-3.0f, 0.0f, 0.0f)),
					glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, 0.0f)),
					glm::translate(glm::mat4(1.0f), glm::vec3(3.0f, 0.0f, 0.0f)),
				};
				const std::vector<glm::mat4> visibleB{
					glm::translate(glm::mat4(1.0f), glm::vec3(6.0f, 0.0f, 0.0f)),
					glm::translate(glm::mat4(1.0f), glm::vec3(9.0f, 0.0f, 0.0f)),
				};

				GLframework::InstancedMesh legacy(sharedGeometry, sharedMaterial, kDirectCapacity);
				GLframework::InstancedMesh direct(sharedGeometry, sharedMaterial, kDirectCapacity);
				legacy.uploadMatrices(visibleA);
				const std::uint64_t directBaseEpoch = direct.getInstanceSetEpoch();
				const std::uint64_t directBaseRevision = direct.getInstanceRevision();
				const std::uint64_t directBaseVisibleRevision = direct.getVisibleRevision();
				direct.uploadVisibleMatricesDirect(visibleA);
				std::vector<glm::mat4> legacyUploadA;
				std::vector<glm::mat4> directUploadA;
				const bool readA = readVboOf(legacy, kDirectCapacity, legacyUploadA)
					&& readVboOf(direct, kDirectCapacity, directUploadA);
				directUploadMatchesLegacy = readA
					&& direct.getCpuInstanceMatrices() == legacy.getCpuInstanceMatrices()
					&& direct.getVisibleMatrices() == legacy.getVisibleMatrices()
					&& direct.getVisibleInstanceIndices() == legacy.getVisibleInstanceIndices()
					&& direct.getInstanceCount() == legacy.getInstanceCount()
					&& direct.getStableInstanceCount() == legacy.getStableInstanceCount()
					&& direct.getLastError().empty()
					&& direct.getMatricesUpdateState() == legacy.getMatricesUpdateState()
					&& directUploadA == legacyUploadA
					&& directUploadA.size() == kDirectCapacity
					&& directUploadA[0] == visibleA[0] && directUploadA[1] == visibleA[1]
					&& directUploadA[2] == visibleA[2] && directUploadA[3] == glm::mat4(0.0f);
				directEpochStable = direct.getInstanceSetEpoch() == directBaseEpoch;
				directRevisionBumps = direct.getInstanceRevision() > directBaseRevision
					&& direct.getVisibleRevision() > directBaseVisibleRevision;
				std::uint32_t directMapped = 0xFFFFFFFFu;
				const bool map0 = direct.getStableIndexForVisibleSlot(0u, &directMapped) && directMapped == 0u;
				const bool map1 = direct.getStableIndexForVisibleSlot(1u, &directMapped) && directMapped == 1u;
				const bool map2 = direct.getStableIndexForVisibleSlot(2u, &directMapped) && directMapped == 2u;
				const bool map3Rejected = !direct.getStableIndexForVisibleSlot(3u, &directMapped);
				directMappingOk = map0 && map1 && map2 && map3Rejected;

				// Shrink 3 -> 2: front slots replaced, the old slot 2 zeroed.
				const std::uint64_t revisionBeforeShrink = direct.getInstanceRevision();
				direct.uploadVisibleMatricesDirect(visibleB);
				std::vector<glm::mat4> directUploadB;
				const bool readB = readVboOf(direct, kDirectCapacity, directUploadB);
				directShrinkClearsTail = readB
					&& direct.getInstanceCount() == 2u
					&& direct.getVisibleMatrices() == visibleB
					&& direct.getCpuInstanceMatrices() == visibleB
					&& direct.getVisibleInstanceIndices() == std::vector<std::uint32_t>({ 0u, 1u })
					&& direct.getInstanceRevision() > revisionBeforeShrink
					&& direct.getInstanceSetEpoch() == directBaseEpoch
					&& directUploadB.size() == kDirectCapacity
					&& directUploadB[0] == visibleB[0] && directUploadB[1] == visibleB[1]
					&& directUploadB[2] == glm::mat4(0.0f) && directUploadB[3] == glm::mat4(0.0f);

				// Empty list (n == 0): accepted as "draw nothing" -- empty
				// stable/visible lists, instanceCount 0, revision bump, epoch
				// kept, error cleared, and the whole VBO zeroed (the previous
				// visible prefix is cleared, the tail was already zero).
				const std::uint64_t revisionBeforeEmpty = direct.getInstanceRevision();
				direct.uploadVisibleMatricesDirect({});
				std::vector<glm::mat4> directUploadEmpty;
				const bool readEmpty = readVboOf(direct, kDirectCapacity, directUploadEmpty);
				directEmptyClearsUpload = readEmpty
					&& direct.getInstanceCount() == 0u
					&& direct.getStableInstanceCount() == 0u
					&& direct.getCpuInstanceMatrices().empty()
					&& direct.getVisibleMatrices().empty()
					&& direct.getVisibleInstanceIndices().empty()
					&& direct.getInstanceRevision() > revisionBeforeEmpty
					&& direct.getInstanceSetEpoch() == directBaseEpoch
					&& direct.getLastError().empty()
					&& directUploadEmpty.size() == kDirectCapacity
					&& allZeroFrom(directUploadEmpty, 0u)
					&& !direct.getStableIndexForVisibleSlot(0u, &directMapped);

				// Refill after empty {1,0}: a fresh identity set (stable = list).
				const std::vector<glm::mat4> visibleC{ visibleA[2], visibleA[0] };
				direct.uploadVisibleMatricesDirect(visibleC);
				std::vector<glm::mat4> directUploadC;
				const bool readC = readVboOf(direct, kDirectCapacity, directUploadC);
				directRefillAfterEmptyOk = readC
					&& direct.getInstanceCount() == 2u
					&& direct.getCpuInstanceMatrices() == visibleC
					&& direct.getVisibleMatrices() == visibleC
					&& direct.getVisibleInstanceIndices() == std::vector<std::uint32_t>({ 0u, 1u })
					&& direct.getInstanceSetEpoch() == directBaseEpoch
					&& directUploadC.size() == kDirectCapacity
					&& directUploadC[0] == visibleC[0] && directUploadC[1] == visibleC[1]
					&& directUploadC[2] == glm::mat4(0.0f) && directUploadC[3] == glm::mat4(0.0f);

				// updateMatrices() after a direct upload: uniform path (state 0)
				// keeps the same visible list; attrib path keeps the same VBO.
				direct.updateMatrices();
				std::vector<glm::mat4> directUploadUpdated;
				const bool readUpdated = readVboOf(direct, kDirectCapacity, directUploadUpdated);
				directUpdatePathOk = direct.getMatricesUpdateState() == 0
					&& direct.getInstanceCount() == 2u
					&& direct.getVisibleMatrices() == visibleC
					&& direct.getVisibleInstanceIndices() == std::vector<std::uint32_t>({ 0u, 1u })
					&& readUpdated && directUploadUpdated == directUploadC;

				// Over-capacity list: truncated to capacity, identity mapping.
				const std::vector<glm::mat4> visibleOver{
					visibleA[0], visibleA[1], visibleA[2], visibleA[0], visibleA[1], visibleA[2],
				};
				direct.uploadVisibleMatricesDirect(visibleOver);
				const std::vector<glm::mat4> truncated{ visibleOver[0], visibleOver[1], visibleOver[2], visibleOver[3] };
				std::vector<glm::mat4> directUploadOver;
				const bool readOver = readVboOf(direct, kDirectCapacity, directUploadOver);
				directTruncatesToCapacity = readOver
					&& direct.getStableInstanceCount() == kDirectCapacity
					&& direct.getCpuInstanceMatrices() == truncated
					&& direct.getVisibleMatrices() == truncated
					&& direct.getVisibleInstanceIndices() == std::vector<std::uint32_t>({ 0u, 1u, 2u, 3u })
					&& direct.getInstanceCount() == kDirectCapacity
					&& direct.getInstanceSetEpoch() == directBaseEpoch
					&& direct.getLastError().empty()
					&& directUploadOver == truncated;

				// Legacy tail clear: grow/shrink/refill/re-upload paths must
				// leave the VBO element-wise equal to the old full-capacity fill.
				GLframework::InstancedMesh tail(sharedGeometry, sharedMaterial, kDirectCapacity);
				std::vector<glm::mat4> tailUpload;
				bool tailOk = true;
				tail.uploadMatrices(visibleA);
				tailOk = tailOk && readVboOf(tail, kDirectCapacity, tailUpload)
					&& tailUpload[0] == visibleA[0] && tailUpload[1] == visibleA[1]
					&& tailUpload[2] == visibleA[2] && allZeroFrom(tailUpload, 3u);
				tail.uploadMatrices(visibleB); // shrink 3 -> 2: slot 2 must be zeroed
				tailOk = tailOk && readVboOf(tail, kDirectCapacity, tailUpload)
					&& tailUpload[0] == visibleB[0] && tailUpload[1] == visibleB[1]
					&& allZeroFrom(tailUpload, 2u);
				tail.uploadMatrices(visibleA); // grow 2 -> 3
				tailOk = tailOk && readVboOf(tail, kDirectCapacity, tailUpload)
					&& tailUpload[0] == visibleA[0] && tailUpload[1] == visibleA[1]
					&& tailUpload[2] == visibleA[2] && allZeroFrom(tailUpload, 3u);
				tail.uploadMatrices(visibleA); // identical re-upload
				tailOk = tailOk && readVboOf(tail, kDirectCapacity, tailUpload)
					&& tailUpload[0] == visibleA[0] && tailUpload[1] == visibleA[1]
					&& tailUpload[2] == visibleA[2] && allZeroFrom(tailUpload, 3u);
				tail.setVisibleInstances({ 1u, 0u });
				tail.updateMatrices(); // compacted 2 slots, old slot 2 zeroed
				tailOk = tailOk && readVboOf(tail, kDirectCapacity, tailUpload)
					&& tailUpload[0] == visibleA[1] && tailUpload[1] == visibleA[0]
					&& allZeroFrom(tailUpload, 2u);
				tail.setVisibleInstances({});
				tail.updateMatrices(); // zero visible: whole VBO zeroed
				tailOk = tailOk && readVboOf(tail, kDirectCapacity, tailUpload)
					&& allZeroFrom(tailUpload, 0u);
				const std::vector<glm::mat4> tailGrow{
					visibleB[0], visibleB[1], visibleA[2], visibleA[0],
				};
				tail.uploadMatrices(tailGrow); // grow 0 -> 4 after empty
				tailOk = tailOk && readVboOf(tail, kDirectCapacity, tailUpload)
					&& tailUpload == tailGrow;
				tailOk = tailOk && tail.getInstanceCount() == kDirectCapacity
					&& tail.getVisibleMatrices() == tailGrow;
				tailClearsStaleSlots = tailOk;
			}

			// ---- kMaxInstances guard: capacity large enough, count still capped ----
			{
				const unsigned int bigCapacity = GLframework::InstancedMesh::kMaxInstances + 1u;
				unsigned int bigVbo = 0;
				{
					GLframework::InstancedMesh big(sharedGeometry, sharedMaterial, bigCapacity);
					bigVbo = big.getMatrixVbo();
					const std::uint64_t bigBaseEpoch = big.getInstanceSetEpoch();
					const std::uint64_t bigBaseRevision = big.getInstanceRevision();
					const std::vector<glm::mat4> tooMany(bigCapacity, glm::mat4(1.0f));
					const bool rejected = !big.setInstanceSet(tooMany);
					kMaxInstancesRejected = rejected
						&& big.getLastError().find("instance-overflow") != std::string::npos
						&& big.getInstanceSetEpoch() == bigBaseEpoch
						&& big.getInstanceRevision() == bigBaseRevision
						&& big.getStableInstanceCount() == bigCapacity;
				}
				vboDeletedAfterDestroy = vboDeletedAfterDestroy
					&& bigVbo != 0 && glIsBuffer(bigVbo) == GL_FALSE;
			}

			// The constructor enabled the instance attributes on the shared
			// geometry VAO; restore them (and the previous VAO binding).
			if (auto shader = sharedGeometry->getShader())
			{
				GLint previousVao = 0;
				glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &previousVao);
				glBindVertexArray(sharedGeometry->getVao());
				for (const char* name : { "col0", "col1", "col2", "col3" })
				{
					const GLuint location = glGetAttribLocation(shader->getProgram(), name);
					if (location != static_cast<GLuint>(-1))
					{
						glDisableVertexAttribArray(location);
					}
				}
				glBindVertexArray(static_cast<GLuint>(previousVao));
			}
		}

		const bool directionalInstance = sharedResources && verifyInstanceShadow(context, false);
		const bool pointInstance = sharedResources && verifyInstanceShadow(context, true);
		const bool passed = sharedResources && verifyRenderVisibility(sharedGeometry)
			&& directionalInstance && pointInstance && vboCreated && vboUploadMatchesVisible
			&& stableRoundTrip && epochBumpedOnSet && epochStableOnVisible
			&& visibleReorderOk && slotMappingOk
			&& revisionBumpsOnContentChange && revisionStableOnSameContent
			&& markChangedBumpsRevision
			&& setOverflowRejected && setOverflowStateUnchanged
			&& visibleOverflowRejected && visibleBadIndexRejected
			&& rejectedVisibleLeavesState && zeroVisibleAccepted
			&& zeroVisibleClearsUpload && sortKeepsIdentity
			&& legacyTruncatesToCapacity && legacyKeepsEpoch && legacyUpdatePath
			&& kMaxInstancesRejected && vboDeletedAfterDestroy
			&& directUploadMatchesLegacy && directEpochStable && directRevisionBumps
			&& directMappingOk && directTruncatesToCapacity && directShrinkClearsTail
			&& directEmptyClearsUpload && directUpdatePathOk && directRefillAfterEmptyOk
			&& tailClearsStaleSlots;

		std::cout << "Instanced mesh stats: sharedResources=" << (sharedResources ? "yes" : "no")
			<< ", vboCreated=" << (vboCreated ? "yes" : "no")
			<< ", vboUploadMatchesVisible=" << (vboUploadMatchesVisible ? "yes" : "no")
			<< ", stableRoundTrip=" << (stableRoundTrip ? "yes" : "no")
			<< ", epochBumpedOnSet=" << (epochBumpedOnSet ? "yes" : "no")
			<< ", epochStableOnVisible=" << (epochStableOnVisible ? "yes" : "no")
			<< ", visibleReorderOk=" << (visibleReorderOk ? "yes" : "no")
			<< ", slotMappingOk=" << (slotMappingOk ? "yes" : "no")
			<< ", revisionBumpsOnContentChange=" << (revisionBumpsOnContentChange ? "yes" : "no")
			<< ", revisionStableOnSameContent=" << (revisionStableOnSameContent ? "yes" : "no")
			<< ", markChangedBumpsRevision=" << (markChangedBumpsRevision ? "yes" : "no")
			<< ", setOverflowRejected=" << (setOverflowRejected ? "yes" : "no")
			<< ", setOverflowStateUnchanged=" << (setOverflowStateUnchanged ? "yes" : "no")
			<< ", visibleOverflowRejected=" << (visibleOverflowRejected ? "yes" : "no")
			<< ", visibleBadIndexRejected=" << (visibleBadIndexRejected ? "yes" : "no")
			<< ", rejectedVisibleLeavesState=" << (rejectedVisibleLeavesState ? "yes" : "no")
			<< ", zeroVisibleAccepted=" << (zeroVisibleAccepted ? "yes" : "no")
			<< ", zeroVisibleClearsUpload=" << (zeroVisibleClearsUpload ? "yes" : "no")
			<< ", sortKeepsIdentity=" << (sortKeepsIdentity ? "yes" : "no")
			<< ", legacyTruncatesToCapacity=" << (legacyTruncatesToCapacity ? "yes" : "no")
			<< ", legacyKeepsEpoch=" << (legacyKeepsEpoch ? "yes" : "no")
			<< ", legacyUpdatePath=" << (legacyUpdatePath ? "yes" : "no")
			<< ", kMaxInstancesRejected=" << (kMaxInstancesRejected ? "yes" : "no")
			<< ", vboDeletedAfterDestroy=" << (vboDeletedAfterDestroy ? "yes" : "no")
			<< ", directUploadMatchesLegacy=" << (directUploadMatchesLegacy ? "yes" : "no")
			<< ", directEpochStable=" << (directEpochStable ? "yes" : "no")
			<< ", directRevisionBumps=" << (directRevisionBumps ? "yes" : "no")
			<< ", directMappingOk=" << (directMappingOk ? "yes" : "no")
			<< ", directTruncatesToCapacity=" << (directTruncatesToCapacity ? "yes" : "no")
			<< ", directShrinkClearsTail=" << (directShrinkClearsTail ? "yes" : "no")
			<< ", directEmptyClearsUpload=" << (directEmptyClearsUpload ? "yes" : "no")
			<< ", directUpdatePathOk=" << (directUpdatePathOk ? "yes" : "no")
			<< ", directRefillAfterEmptyOk=" << (directRefillAfterEmptyOk ? "yes" : "no")
			<< ", tailClearsStaleSlots=" << (tailClearsStaleSlots ? "yes" : "no")
			<< ", passed=" << (passed ? "yes" : "no")
			<< std::endl;
		reportLine("Instanced mesh stats");
		if (!passed)
		{
			GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
		}
	}
	void reportEditorOverlay()
	{
		const GL_EDITOR::EditorOverlaySelfCheck check = GL_EDITOR::runEditorSelectionOverlaySelfCheck();
		const bool passed = check.passed && check.identityBoxEdges && check.nearClip
			&& check.fullyBehindRejected && check.screenClip && check.nanRejected
			&& check.primaryOrdering && check.emptyNoDraw && check.screenMapping;

		std::cout << "Editor overlay stats: identityBoxEdges=" << (check.identityBoxEdges ? "yes" : "no")
			<< ", nearClip=" << (check.nearClip ? "yes" : "no")
			<< ", fullyBehindRejected=" << (check.fullyBehindRejected ? "yes" : "no")
			<< ", screenClip=" << (check.screenClip ? "yes" : "no")
			<< ", nanRejected=" << (check.nanRejected ? "yes" : "no")
			<< ", primaryOrdering=" << (check.primaryOrdering ? "yes" : "no")
			<< ", emptyNoDraw=" << (check.emptyNoDraw ? "yes" : "no")
			<< ", screenMapping=" << (check.screenMapping ? "yes" : "no")
			<< ", segments=" << check.segmentCount
			<< ", clipped=" << check.clippedCount
			<< ", passed=" << (passed ? "yes" : "no")
			<< std::endl;
		reportLine("Editor overlay stats");
		if (!passed)
		{
			GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
		}
	}

	void reportEditorSelectionModel()
	{
		using namespace GL_EDITOR;

		struct VerificationResolver final : SelectionResolver
		{
			ResolveResult resolve(const SelectionKey& key, std::uint64_t) const override
			{
				ResolveResult result{};
				if (key.persistentId == "invalid")
				{
					result.status = ResolveStatus::Invalid;
					result.reason = "verification: invalid key";
					return result;
				}
				if (key.docId == 0u || key.docId > 100u)
				{
					result.status = ResolveStatus::Miss;
					result.reason = "verification: miss";
					return result;
				}
				result.status = ResolveStatus::Hit;
				return result;
			}
		};

		const VerificationResolver resolver{};
		const auto makeKey = [](std::uint64_t docId, const std::string& persistentId,
			std::uint64_t generation, const std::string& label)
		{
			SelectionKey key{};
			key.domain = SelectionDomain::Scene;
			key.kind = SelectionTargetKind::SceneComponent;
			key.documentGeneration = generation;
			key.nameSpace = "primary";
			key.docId = docId;
			key.persistentId = persistentId;
			key.label = label;
			return key;
		};
		const auto makeIntent = [](SelectionOperation operation, const SelectionKey& key, std::uint64_t generation)
		{
			SelectionIntent intent{};
			intent.operation = operation;
			intent.source = SelectionSource::Viewport;
			intent.generation = generation;
			intent.key = key;
			return intent;
		};
		const auto primaryId = [](const SelectionSetModel& model)
		{
			const SelectionKey* primary = model.snapshot().primary();
			return primary == nullptr ? std::string{} : primary->persistentId;
		};
		const auto orderIds = [](const SelectionSetModel& model)
		{
			std::string ids{};
			for (const SelectionKey& key : model.snapshot().orderedKeys)
			{
				if (!ids.empty())
				{
					ids += ",";
				}
				ids += key.persistentId;
			}
			return ids;
		};

		const std::uint64_t generation = 7u;
		const SelectionKey keyA = makeKey(1u, "A", generation, "A");
		const SelectionKey keyB = makeKey(2u, "B", generation, "B");
		const SelectionKey keyC = makeKey(3u, "C", generation, "C");

		// S01: order A -> A,B -> A,B,C -> A,B (remove non-primary C) -> B.
		SelectionSetModel orderModel{ generation };
		bool s01Ok = true;
		s01Ok = s01Ok && orderModel.apply(makeIntent(SelectionOperation::Replace, keyA, generation), resolver);
		s01Ok = s01Ok && orderIds(orderModel) == "A" && primaryId(orderModel) == "A";
		s01Ok = s01Ok && orderModel.apply(makeIntent(SelectionOperation::Toggle, keyB, generation), resolver);
		s01Ok = s01Ok && orderIds(orderModel) == "A,B" && primaryId(orderModel) == "B";
		s01Ok = s01Ok && orderModel.apply(makeIntent(SelectionOperation::Toggle, keyC, generation), resolver);
		s01Ok = s01Ok && orderIds(orderModel) == "A,B,C" && primaryId(orderModel) == "C";
		s01Ok = s01Ok && orderModel.apply(makeIntent(SelectionOperation::Toggle, keyC, generation), resolver);
		s01Ok = s01Ok && orderIds(orderModel) == "A,B" && primaryId(orderModel) == "B";
		s01Ok = s01Ok && orderModel.apply(makeIntent(SelectionOperation::Toggle, keyA, generation), resolver);
		s01Ok = s01Ok && orderIds(orderModel) == "B" && primaryId(orderModel) == "B";
		s01Ok = s01Ok && orderModel.snapshot().selectionVersion == 5u;
		const bool ctrlRemoveKeepsPrimary = s01Ok;

		// S01 tail: removing the last item leaves an empty selection with no primary.
		const bool removeLastEmpty = orderModel.apply(makeIntent(SelectionOperation::Toggle, keyB, generation), resolver)
			&& orderIds(orderModel).empty()
			&& primaryId(orderModel).empty()
			&& orderModel.snapshot().primary() == nullptr;

		// S01: a plain click always converges to a single item (S01/S02 rule).
		SelectionSetModel replaceModel{ generation };
		replaceModel.apply(makeIntent(SelectionOperation::Replace, keyA, generation), resolver);
		const bool replaceConverges = replaceModel.apply(makeIntent(SelectionOperation::Replace, keyB, generation), resolver)
			&& orderIds(replaceModel) == "B";

		// S02: Ctrl+click on empty space / invalid resolve keeps the selection.
		const SelectionKey missKey = makeKey(101u, "miss", generation, "miss");
		const SelectionKey invalidKey = makeKey(4u, "invalid", generation, "invalid");
		const bool ctrlMissKeepsSelection =
			!replaceModel.apply(makeIntent(SelectionOperation::Toggle, missKey, generation), resolver)
			&& orderIds(replaceModel) == "B";
		const bool invalidKeepsSelection =
			!replaceModel.apply(makeIntent(SelectionOperation::Replace, invalidKey, generation), resolver)
			&& orderIds(replaceModel) == "B";

		// Stale intent (minted in another generation) is dropped whole.
		const bool staleIntentDropped =
			!replaceModel.apply(makeIntent(SelectionOperation::Replace, keyA, generation + 1u), resolver)
			&& orderIds(replaceModel) == "B";

		// S03: one outer batch publishes exactly one change, net zero publishes none.
		SelectionSetModel batchModel{ generation };
		std::size_t batchNotifications = 0u;
		batchModel.addChangeListener([&batchNotifications](const SelectionChanged&) { batchNotifications += 1u; });
		batchModel.beginBatch();
		batchModel.apply(makeIntent(SelectionOperation::Toggle, keyA, generation), resolver);
		batchModel.apply(makeIntent(SelectionOperation::Toggle, keyB, generation), resolver);
		batchModel.apply(makeIntent(SelectionOperation::Toggle, keyA, generation), resolver);
		const std::size_t inBatchNotifications = batchNotifications;
		batchModel.endBatch();
		const bool batchCoalesced = inBatchNotifications == 0u
			&& batchNotifications == 1u
			&& orderIds(batchModel) == "B";

		SelectionSetModel netZeroModel{ generation };
		std::size_t netZeroNotifications = 0u;
		netZeroModel.addChangeListener([&netZeroNotifications](const SelectionChanged&) { netZeroNotifications += 1u; });
		netZeroModel.beginBatch();
		netZeroModel.apply(makeIntent(SelectionOperation::Toggle, keyA, generation), resolver);
		netZeroModel.apply(makeIntent(SelectionOperation::Toggle, keyA, generation), resolver);
		netZeroModel.endBatch();
		const bool netZeroSilent = netZeroNotifications == 0u && netZeroModel.snapshot().empty();

		// Label is display data: same identity with a new label is not a change.
		SelectionSetModel labelModel{ generation };
		labelModel.addChangeListener([](const SelectionChanged&) {});
		labelModel.apply(makeIntent(SelectionOperation::Replace, keyA, generation), resolver);
		const std::size_t labelNotificationsBefore = labelModel.notificationCount();
		const SelectionKey relabeled = makeKey(1u, "A", generation, "A (renamed)");
		const bool labelIsNotChange = !labelModel.apply(makeIntent(SelectionOperation::Replace, relabeled, generation), resolver);
		const bool labelRefreshed = labelModel.notificationCount() == labelNotificationsBefore
			&& labelModel.snapshot().orderedKeys.size() == 1u
			&& labelModel.snapshot().orderedKeys.front().label == "A (renamed)";
		const bool labelNotIdentity = labelIsNotChange
			&& labelRefreshed
			&& sameSelectionIdentity(keyA, relabeled);

		// Prune removes exactly the requested key and keeps the order otherwise.
		SelectionSetModel pruneModel{ generation };
		pruneModel.apply(makeIntent(SelectionOperation::Toggle, keyA, generation), resolver);
		pruneModel.apply(makeIntent(SelectionOperation::Toggle, keyB, generation), resolver);
		const bool pruneOrdered = pruneModel.apply(makeIntent(SelectionOperation::Prune, keyA, generation), resolver)
			&& orderIds(pruneModel) == "B";

		// Commit path: adopting a new generation clears and notifies once.
		SelectionSetModel commitModel{ generation };
		commitModel.apply(makeIntent(SelectionOperation::Toggle, keyA, generation), resolver);
		const std::size_t beforeCommit = commitModel.notificationCount();
		const bool generationClears = commitModel.setGeneration(generation + 1u, SelectionSource::Reload)
			&& commitModel.snapshot().empty()
			&& commitModel.notificationCount() == beforeCommit + 1u
			&& !commitModel.setGeneration(generation + 1u, SelectionSource::Reload);

		// Canonical tie-break: same t picks by key order, never by insertion.
		const SelectionKey instanceTen = [&]
		{
			SelectionKey key = makeKey(2u, "B", generation, "B");
			key.hasInstance = true;
			key.stableInstanceIndex = 10u;
			return key;
		}();
		const SelectionKey instanceTwo = [&]
		{
			SelectionKey key = makeKey(2u, "B", generation, "B");
			key.hasInstance = true;
			key.stableInstanceIndex = 2u;
			return key;
		}();
		const bool canonicalTieBreak = canonicalLess(instanceTwo, instanceTen)
			&& !canonicalLess(instanceTen, instanceTwo)
			&& !canonicalLess(keyA, relabeled)
			&& !canonicalLess(relabeled, keyA);

		// removeStale drops keys minted in other generations.
		SelectionSetModel staleModel{ generation };
		staleModel.apply(makeIntent(SelectionOperation::Toggle, makeKey(1u, "A", generation, "A"), generation), resolver);
		staleModel.apply(makeIntent(SelectionOperation::Toggle, makeKey(2u, "B", generation - 1u, "B"), generation), resolver);
		const bool staleRemoved = staleModel.removeStale(generation) == 1u
			&& orderIds(staleModel) == "A";

		const bool passed = ctrlRemoveKeepsPrimary
			&& removeLastEmpty
			&& replaceConverges
			&& ctrlMissKeepsSelection
			&& invalidKeepsSelection
			&& staleIntentDropped
			&& batchCoalesced
			&& netZeroSilent
			&& labelNotIdentity
			&& pruneOrdered
			&& generationClears
			&& canonicalTieBreak
			&& staleRemoved;

		const std::string report = "Editor selection model stats: orderPrimary=" + yesNo(ctrlRemoveKeepsPrimary)
			+ ", ctrlRemoveKeepsPrimary=" + yesNo(ctrlRemoveKeepsPrimary)
			+ ", removeLastEmpty=" + yesNo(removeLastEmpty)
			+ ", replaceConverges=" + yesNo(replaceConverges)
			+ ", ctrlMissKeepsSelection=" + yesNo(ctrlMissKeepsSelection)
			+ ", invalidKeepsSelection=" + yesNo(invalidKeepsSelection)
			+ ", staleIntentDropped=" + yesNo(staleIntentDropped)
			+ ", batchCoalesced=" + yesNo(batchCoalesced)
			+ ", netZeroSilent=" + yesNo(netZeroSilent)
			+ ", labelNotIdentity=" + yesNo(labelNotIdentity)
			+ ", pruneOrdered=" + yesNo(pruneOrdered)
			+ ", generationClears=" + yesNo(generationClears)
			+ ", canonicalTieBreak=" + yesNo(canonicalTieBreak)
			+ ", staleRemoved=" + yesNo(staleRemoved)
			+ ", passed=" + yesNo(passed);
		reportLine(report);
		if (!passed)
		{
			GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
		}
	}

	// F5-2 (S2): panel-facing object selection backed by the ordered model.
	// The panels keep their single-object API; this asserts the adapter keeps
	// order, primary and convergence identical to the design rules.
	void reportEditorPanelSelection()
	{
		using GL_EDITOR::ObjectSelectionModel;

		const std::shared_ptr<GLframework::Object> objectA =
			std::make_shared<GLframework::Object>(glm::vec3{ 0.0f });
		const std::shared_ptr<GLframework::Object> objectB =
			std::make_shared<GLframework::Object>(glm::vec3{ 1.0f });
		const std::shared_ptr<GLframework::Object> objectC =
			std::make_shared<GLframework::Object>(glm::vec3{ 2.0f });

		const auto primaryIs = [](const ObjectSelectionModel& model, const std::shared_ptr<GLframework::Object>& object)
		{
			return model.primaryObject() == object;
		};
		const auto orderedIs = [](const ObjectSelectionModel& model,
			const std::vector<std::shared_ptr<GLframework::Object>>& expected)
		{
			const std::vector<std::shared_ptr<GLframework::Object>> actual = model.orderedObjects();
			if (actual.size() != expected.size())
			{
				return false;
			}
			for (std::size_t index = 0; index < actual.size(); ++index)
			{
				if (actual[index] != expected[index])
				{
					return false;
				}
			}
			return true;
		};

		// Click convergence: two plain clicks keep exactly one object selected.
		ObjectSelectionModel clickModel{ 1u };
		clickModel.selectObject(objectA);
		clickModel.selectObject(objectB);
		const bool clickConverges = clickModel.selectionCount() == 1u && primaryIs(clickModel, objectB);

		// Ctrl+click builds an ordered set, the last added is the primary.
		ObjectSelectionModel toggleModel{ 1u };
		toggleModel.toggleObject(objectA);
		toggleModel.toggleObject(objectB);
		toggleModel.toggleObject(objectC);
		const bool ctrlBuildsOrder = orderedIs(toggleModel, { objectA, objectB, objectC })
			&& primaryIs(toggleModel, objectC)
			&& toggleModel.contains(objectA)
			&& !toggleModel.contains(std::make_shared<GLframework::Object>());

		// Removing a non-primary keeps the primary; removing the last empties.
		toggleModel.toggleObject(objectA);
		const bool ctrlRemoveKeepsPrimary = orderedIs(toggleModel, { objectB, objectC })
			&& primaryIs(toggleModel, objectC);
		toggleModel.toggleObject(objectC);
		toggleModel.toggleObject(objectB);
		const bool removeLastEmpty = toggleModel.selectionCount() == 0u
			&& toggleModel.primaryObject() == nullptr
			&& toggleModel.orderedObjects().empty();

		// Explicit remove only touches the requested object.
		ObjectSelectionModel removeModel{ 1u };
		removeModel.toggleObject(objectA);
		removeModel.toggleObject(objectB);
		const bool removeKeepsOrder = removeModel.removeObject(objectA)
			&& orderedIs(removeModel, { objectB })
			&& primaryIs(removeModel, objectB);

		// A destroyed target is pruned without touching the survivors.
		ObjectSelectionModel pruneModel{ 1u };
		{
			std::shared_ptr<GLframework::Object> doomed =
				std::make_shared<GLframework::Object>(glm::vec3{ 3.0f });
			pruneModel.toggleObject(doomed);
			pruneModel.toggleObject(objectA);
		}
		const bool expiredPruned = pruneModel.pruneExpired() == 1u
			&& pruneModel.selectionCount() == 1u
			&& primaryIs(pruneModel, objectA);

		// New generation drops the whole object selection (reload semantics).
		ObjectSelectionModel generationModel{ 1u };
		std::size_t generationNotifications = 0u;
		generationModel.addChangeListener([&generationNotifications](const GL_EDITOR::SelectionChanged&) {
			generationNotifications += 1u;
		});
		generationModel.toggleObject(objectA);
		const std::size_t beforeGeneration = generationNotifications;
		generationModel.setGeneration(2u);
		const bool generationClears = generationModel.selectionCount() == 0u
			&& generationModel.generation() == 2u
			&& generationNotifications == beforeGeneration + 1u
			&& !generationModel.setGeneration(2u);

		// Non-object targets clear the object selection so panels show one kind.
		const bool clearSilentWhenEmpty = !generationModel.clear();

		// Selection-inspector path: the primary survives order changes.
		ObjectSelectionModel inspectorModel{ 1u };
		inspectorModel.toggleObject(objectA);
		inspectorModel.toggleObject(objectB);
		const bool inspectorSeesPrimary = primaryIs(inspectorModel, objectB)
			&& inspectorModel.orderedObjects().size() == 2u
			&& inspectorModel.selectionVersion() == inspectorModel.snapshot().selectionVersion;

		const bool passed = clickConverges
			&& ctrlBuildsOrder
			&& ctrlRemoveKeepsPrimary
			&& removeLastEmpty
			&& removeKeepsOrder
			&& expiredPruned
			&& generationClears
			&& clearSilentWhenEmpty
			&& inspectorSeesPrimary;

		const std::string report = "Editor panel selection stats: clickConverges=" + yesNo(clickConverges)
			+ ", ctrlBuildsOrder=" + yesNo(ctrlBuildsOrder)
			+ ", ctrlRemoveKeepsPrimary=" + yesNo(ctrlRemoveKeepsPrimary)
			+ ", removeLastEmpty=" + yesNo(removeLastEmpty)
			+ ", removeKeepsOrder=" + yesNo(removeKeepsOrder)
			+ ", expiredPruned=" + yesNo(expiredPruned)
			+ ", generationClears=" + yesNo(generationClears)
			+ ", clearSilentWhenEmpty=" + yesNo(clearSilentWhenEmpty)
			+ ", inspectorSeesPrimary=" + yesNo(inspectorSeesPrimary)
			+ ", passed=" + yesNo(passed);
		reportLine(report);
		if (!passed)
		{
			GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
		}
	}

	void reportEditorAutosave()
	{
		using GL_EDITOR::EditTransactionLog;
		using GL_EDITOR::EditorAutosave;
		using GL_EDITOR::EditorAutosaveConfig;
		using GL_EDITOR::EditorDocument;

		const std::string probeRoot = "out/editor_autosave_probe";
		const std::string probePath = probeRoot + "/scene_file.scene";
		std::error_code code{};
		std::filesystem::remove_all(probeRoot);
		std::filesystem::create_directories(probeRoot);

		EditorAutosaveConfig config{};
		config.autosaveDirectory = probeRoot + "/autosave";
		config.sessionMarkerPath = probeRoot + "/session.local.ini";
		config.editsBeforeAutosave = 2;
		config.secondsBetweenAutosaves = 1.0;

		std::string error{};
		EditTransactionLog transactions{};
		EditorDocument document(&transactions);
		EditorAutosave autosave(config);
		autosave.beginSession(1000.0, &error);
		const bool sessionOk = autosave.previousSessionWasUnclean() && !autosave.offersRecovery();

		bool prepared = document.newDocument("Autosave Probe", &error)
			&& document.save(probePath, &error)
			&& !document.isDirty();

		bool editTriggerOk = false;
		bool timeTriggerOk = false;
		bool readBackOk = false;
		std::string firstWriteName{};
		if (prepared)
		{
			document.sceneAsset().name = "Autosave Probe Edited";
			document.markDirty();
			transactions.recordVec3(
				"Autosave Actor", "Actor", 1u, 0u, nullptr, "position",
				glm::vec3{ 0.0f }, glm::vec3{ 1.0f, 0.0f, 0.0f });
			transactions.recordVec3(
				"Autosave Actor", "Actor", 1u, 0u, nullptr, "scale",
				glm::vec3{ 1.0f }, glm::vec3{ 2.0f, 2.0f, 2.0f });
			autosave.tick(document, transactions, 1005.0, &error);

			GLengine::Serialization::SceneAsset readBack{};
			const std::string autosavePath = autosave.autosavePathFor(document);
			readBackOk = autosave.hasAutosave(document)
				&& GLengine::Serialization::SceneAsset::read(autosavePath, readBack, &error);
			firstWriteName = readBack.name;
			editTriggerOk = readBackOk && firstWriteName == "Autosave Probe Edited";

			document.sceneAsset().name = "Autosave Probe Second";
			transactions.recordVec3(
				"Autosave Actor", "Actor", 1u, 0u, nullptr, "angleY",
				glm::vec3{ 0.0f }, glm::vec3{ 0.0f, 45.0f, 0.0f });
			autosave.tick(document, transactions, 1005.5, &error);
			GLengine::Serialization::SceneAsset halfTimeRead{};
			const bool halfTimeUnchanged = GLengine::Serialization::SceneAsset::read(
				autosavePath, halfTimeRead, &error) && halfTimeRead.name == firstWriteName;

			autosave.tick(document, transactions, 1006.5, &error);
			GLengine::Serialization::SceneAsset timeRead{};
			timeTriggerOk = halfTimeUnchanged
				&& GLengine::Serialization::SceneAsset::read(autosavePath, timeRead, &error)
				&& timeRead.name == "Autosave Probe Second";
		}

		bool saveClearsOk = false;
		if (timeTriggerOk)
		{
			saveClearsOk = document.save(&error)
				&& !document.isDirty()
				&& (autosave.tick(document, transactions, 1007.0, &error), !autosave.hasAutosave(document));
		}

		bool recoveryOfferedOk = false;
		bool recoveryKeepsDirtyOk = false;
		bool cleanShutdownOk = false;
		if (saveClearsOk)
		{
			document.sceneAsset().name = "Recovery Candidate";
			document.markDirty();
			transactions.recordVec3(
				"Recovery Actor", "Actor", 2u, 0u, nullptr, "position",
				glm::vec3{ 0.0f }, glm::vec3{ 0.0f, 0.0f, 3.0f });
			autosave.tick(document, transactions, 1010.0, &error);
			const bool autosavePresent = autosave.hasAutosave(document);

			EditorAutosave crashSession(config);
			crashSession.beginSession(2000.0, &error);
			recoveryOfferedOk = autosavePresent && crashSession.offersRecovery();

			EditTransactionLog recoveredTransactions{};
			EditorDocument recovered(&recoveredTransactions);
			const bool recoveredOk = recoveryOfferedOk && crashSession.recover(recovered, &error);
			recoveryKeepsDirtyOk = recoveredOk
				&& recovered.isDirty()
				&& recovered.sceneAsset().name == "Recovery Candidate";

			crashSession.markCleanShutdown(2100.0, &error);
			EditorAutosave cleanSession(config);
			cleanShutdownOk = !cleanSession.offersRecovery()
				&& !cleanSession.previousSessionWasUnclean();
		}

		std::filesystem::remove_all(probeRoot, code);

		const bool passed = sessionOk && prepared && editTriggerOk && timeTriggerOk
			&& saveClearsOk && recoveryOfferedOk && recoveryKeepsDirtyOk && cleanShutdownOk;

		std::string report = "Editor autosave stats: sessionMarker=" + std::string(sessionOk ? "yes" : "no")
			+ ", prepared=" + (prepared ? "yes" : "no")
			+ ", editTrigger=" + (editTriggerOk ? "yes" : "no")
			+ ", timeTrigger=" + (timeTriggerOk ? "yes" : "no")
			+ ", readBack=" + (readBackOk ? "yes" : "no")
			+ ", saveClearsAutosave=" + (saveClearsOk ? "yes" : "no")
			+ ", recoveryOffered=" + (recoveryOfferedOk ? "yes" : "no")
			+ ", recoveryKeepsDirty=" + (recoveryKeepsDirtyOk ? "yes" : "no")
			+ ", cleanShutdown=" + (cleanShutdownOk ? "yes" : "no")
			+ ", path=" + probePath
			+ ", passed=" + (passed ? "yes" : "no");
		if (!passed && !error.empty())
		{
			report += ", error=" + error;
		}
		reportLine(report);
		if (!passed)
		{
			GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
		}
	}

	// P3-4 / AC-3: save -> reopen -> rebuild World + render Scene -> compare the
	// document (objects/transforms/lights/camera) with the saved state, then
	// apply the saved camera pose and fall back to the default overview pose for
	// documents that carry no camera section.
	void reportSceneDocumentReload(GLframework::AppRuntimeContext& context)
	{
		using GLengine::Serialization::GeometrySource;
		using GLengine::Serialization::SceneAsset;
		using GLengine::Serialization::SceneAssetCamera;
		using GLengine::Serialization::SceneAssetGeometry;
		using GLengine::Serialization::SceneAssetLight;
		using GLengine::Serialization::SceneAssetMaterial;
		using GLengine::Serialization::SceneAssetObject;
		using GLengine::Serialization::SceneDocument;
		using GL_RUNTIME::SceneDocumentReloadStats;

		const std::string path = "out/scene_document_reload.scene";
		std::string error{};

		SceneAsset documentA{};
		documentA.id = "scene-document-reload";
		documentA.name = "Scene Document Reload";
		documentA.generator = "scene-document-reload-verification";
		documentA.generatorVersion = "1";

		SceneAssetGeometry geometryA{};
		geometryA.id = 1;
		geometryA.source = GeometrySource::sphere(0.75f, 16, 24);
		documentA.geometries.push_back(geometryA);

		SceneAssetMaterial materialA{};
		materialA.id = 1;
		materialA.className = "PBR";
		materialA.name = "Reload Rock";
		materialA.parameters.setFloat("roughness", 0.3f);
		documentA.materials.push_back(materialA);

		SceneAssetObject rootObject{};
		rootObject.id = 1;
		rootObject.className = "Mesh";
		rootObject.name = "Reload Root";
		rootObject.geometry = 1;
		rootObject.material = 1;
		documentA.objects.push_back(rootObject);

		SceneAssetObject childObject{};
		childObject.id = 2;
		childObject.className = "Mesh";
		childObject.name = "Reload Child";
		childObject.parent = 1;
		childObject.position = { 1.5f, 0.5f, -1.0f };
		childObject.rotation = { 0.0f, 30.0f, 0.0f };
		childObject.scale = { 0.5f, 0.5f, 0.5f };
		childObject.geometry = 1;
		childObject.material = 1;
		documentA.objects.push_back(childObject);

		SceneAssetLight lightA{};
		lightA.id = 1;
		lightA.className = "PointLight";
		lightA.name = "Reload Light";
		lightA.parent = 1;
		lightA.position = { 0.0f, 1.5f, 0.0f };
		lightA.color = { 1.0f, 0.9f, 0.8f };
		lightA.intensity = 2.5f;
		lightA.k0 = 1.0f;
		lightA.k1 = 0.2f;
		lightA.k2 = 0.05f;
		lightA.castShadow = false;
		documentA.lights.push_back(lightA);

		SceneAssetCamera cameraA{};
		cameraA.id = 1;
		cameraA.name = "Reload Camera";
		cameraA.position = { 4.0f, 3.0f, 8.0f };
		cameraA.up = { 0.0f, 1.0f, 0.0f };
		cameraA.right = { 1.0f, 0.0f, 0.0f };
		cameraA.fov = 55.0f;
		cameraA.aspect = 1.777778f;
		cameraA.nearClip = 0.1f;
		cameraA.farClip = 900.0f;
		documentA.cameras.push_back(cameraA);

		const bool saveAOk = documentA.write(path, &error);
		SceneDocument openedA{};
		const bool openAOk = saveAOk && openedA.open(path, &error);
		const bool documentEqualOk = openAOk && openedA.asset() == documentA;

		const SceneDocumentReloadStats reloadA = openAOk
			? GL_RUNTIME::reloadSceneFromDocument(context, openedA.asset(), true, GL_RUNTIME::LoadPolicy::VerificationCompat)
			: SceneDocumentReloadStats{};
		const bool buildAOk = reloadA.ok
			&& reloadA.worldMeshes == 2
			&& reloadA.worldLights == 1
			&& reloadA.worldCameras == 1;
		const bool sceneAOk = reloadA.renderSceneRebuilt
			&& reloadA.sceneObjects == 3
			&& reloadA.sceneRoots == 1;

		Camera* camera = context.cameraLights.camera;
		PerspectiveCamera* perspective = dynamic_cast<PerspectiveCamera*>(camera);
		const bool cameraFieldsOk = camera != nullptr && perspective != nullptr
			&& nearlyEqual(camera->mPosition.x, 4.0f)
			&& nearlyEqual(camera->mPosition.y, 3.0f)
			&& nearlyEqual(camera->mPosition.z, 8.0f)
			&& nearlyEqual(camera->mUp.y, 1.0f)
			&& nearlyEqual(camera->mRight.x, 1.0f)
			&& nearlyEqual(perspective->getFovy(), 55.0f)
			&& nearlyEqual(perspective->mAspect, 1.777778f)
			&& nearlyEqual(perspective->mNear, 0.1f)
			&& nearlyEqual(perspective->mFar, 900.0f);

		bool saveBOk = false;
		bool openBOk = false;
		bool contentEqualOk = false;
		bool cameraRecordOk = false;
		bool transformsOk = false;
		bool reloadBOk = false;
		bool defaultCameraOk = false;
		bool lifecycleBOk = false;
		bool tickAdvancesOk = false;
		bool beginPlayIdempotentOk = false;
		if (cameraFieldsOk)
		{
			GLengine::World* previousWorldForLifecycle =
				context.engineAttachments.engineWorld;
			// Simulate editor edits (camera + child transform), sync the camera
			// into the document and save, then reopen like the File menu would.
			camera->mPosition = glm::vec3(9.0f, 4.0f, 12.0f);
			perspective->setFovy(65.0f);
			perspective->mAspect = 1.6f;
			perspective->mNear = 0.05f;
			perspective->mFar = 1500.0f;

			SceneAsset edited = openedA.asset();
			edited.name = "Scene Document Reload Edited";
			edited.objects[1].position = { 2.5f, 1.0f, -2.0f };
			edited.objects[1].rotation = { 0.0f, 45.0f, 0.0f };
			edited.objects[1].scale = { 2.0f, 2.0f, 2.0f };
			const bool captureOk = GL_RUNTIME::captureCameraIntoDocument(context, edited);
			saveBOk = captureOk && edited.write(path, &error);

			SceneDocument openedB{};
			openBOk = saveBOk && openedB.open(path, &error);
			const SceneAsset& reopened = openedB.asset();
			contentEqualOk = openBOk && reopened == edited;
			cameraRecordOk = openBOk && !reopened.cameras.empty()
				&& nearlyEqual(reopened.cameras[0].position.x, 9.0f)
				&& nearlyEqual(reopened.cameras[0].position.y, 4.0f)
				&& nearlyEqual(reopened.cameras[0].position.z, 12.0f)
				&& nearlyEqual(reopened.cameras[0].fov, 65.0f)
				&& nearlyEqual(reopened.cameras[0].nearClip, 0.05f)
				&& nearlyEqual(reopened.cameras[0].farClip, 1500.0f);

			const GL_EDITOR::DocumentGeneration generationBeforeReloadB =
				GL_EDITOR::sharedDocumentGeneration();
			const SceneDocumentReloadStats reloadB = openBOk
				? GL_RUNTIME::reloadSceneFromDocument(context, reopened, true, GL_RUNTIME::LoadPolicy::VerificationCompat)
				: SceneDocumentReloadStats{};
			reloadBOk = reloadB.ok
				&& reloadB.worldMeshes == 2
				&& reloadB.worldLights == 1
				&& reloadB.worldCameras == 1
				&& reloadB.renderSceneRebuilt
				&& reloadB.sceneObjects == 3
				&& reloadB.sceneRoots == 1
				&& reloadB.cameraApplied
				&& nearlyEqual(camera->mPosition.x, 9.0f)
				&& nearlyEqual(perspective->getFovy(), 65.0f);

			// F2-8: post-commit lifecycle (design 02 §9.1 C). The previous world
			// must be ended and released before the adopted world starts playing;
			// the generation advances exactly once per successful commit, the
			// adopted world ticks, and a redundant beginPlay is idempotent.
			const GL_RUNTIME::SceneDocumentReloadStats* reloadBForLifecycle = &reloadB;
			lifecycleBOk = reloadBForLifecycle->ok
				&& reloadBForLifecycle->previousWorldEnded
				&& reloadBForLifecycle->newWorldPlaying
				&& reloadBForLifecycle->oldWorldReleased
				&& reloadBForLifecycle->generation == generationBeforeReloadB + 1
				&& reloadBForLifecycle->generation == GL_EDITOR::sharedDocumentGeneration();
			if (lifecycleBOk)
			{
				GLengine::World* adoptedWorld = context.engineAttachments.engineWorld;
				if (adoptedWorld == nullptr || context.engineAttachments.engine == nullptr
					|| context.engineAttachments.engine->activeWorld() != adoptedWorld)
				{
					lifecycleBOk = false;
				}
				else
				{
					GLengine::World* previousWorld = previousWorldForLifecycle;
					lifecycleBOk = previousWorld != nullptr && previousWorld != adoptedWorld;
					const int tickBefore = adoptedWorld->getTickCount();
					adoptedWorld->tick(0.016f);
					adoptedWorld->tick(0.016f);
					const bool tickAdvanced = adoptedWorld->getTickCount() == tickBefore + 2;
					const int tickAfter = adoptedWorld->getTickCount();
					adoptedWorld->beginPlay();
					const bool beginPlayIdempotent =
						adoptedWorld->isPlaying() && adoptedWorld->getTickCount() == tickAfter;
					lifecycleBOk = lifecycleBOk && tickAdvanced && beginPlayIdempotent;
					tickAdvancesOk = tickAdvanced;
					beginPlayIdempotentOk = beginPlayIdempotent;
				}
			}

			// Hierarchy/transform read-back from the rebuilt engine world.
			GLengine::World* world = context.engineAttachments.engineWorld;
			GLengine::Level* level = world != nullptr ? world->getPersistentLevel() : nullptr;
			if (level != nullptr)
			{
				transformsOk = true;
				bool foundChild = false;
				for (const std::unique_ptr<GLengine::Actor>& actor : level->getActors())
				{
					if (actor == nullptr || actor->getRootComponent() == nullptr)
					{
						continue;
					}
					const GLengine::Transform& transform =
						actor->getRootComponent()->getRelativeTransform();
					if (actor->getName() == "Reload Child")
					{
						foundChild = true;
						if (!nearlyEqual(transform.location.x, 2.5f)
							|| !nearlyEqual(transform.location.y, 1.0f)
							|| !nearlyEqual(transform.location.z, -2.0f)
							|| !nearlyEqual(transform.rotation.y, 45.0f)
							|| !nearlyEqual(transform.scale.x, 2.0f)
							|| !nearlyEqual(transform.scale.y, 2.0f)
							|| !nearlyEqual(transform.scale.z, 2.0f))
						{
							transformsOk = false;
						}
					}
				}
				transformsOk = transformsOk && foundChild;
			}

			// Document without a camera section: the reload falls back to the
			// default overview pose instead of keeping the previous camera.
			SceneAsset noCamera = reopened;
			noCamera.cameras.clear();
			camera->mPosition = glm::vec3(1.0f, 2.0f, 3.0f);
			perspective->setFovy(30.0f);
			const bool applied = GL_RUNTIME::applyDocumentCamera(noCamera, context);
			defaultCameraOk = !applied
				&& nearlyEqual(camera->mPosition.x, 0.0f)
				&& nearlyEqual(camera->mPosition.y, 0.0f)
				&& nearlyEqual(camera->mPosition.z, 5.0f)
				&& nearlyEqual(perspective->getFovy(), 60.0f)
				&& nearlyEqual(perspective->mNear, 0.1f)
				&& nearlyEqual(perspective->mFar, 1000.0f);
		}

		const bool passed = saveAOk && openAOk && documentEqualOk && buildAOk && sceneAOk
			&& cameraFieldsOk && saveBOk && openBOk && contentEqualOk && cameraRecordOk
			&& reloadBOk && transformsOk && defaultCameraOk
			&& lifecycleBOk && tickAdvancesOk && beginPlayIdempotentOk;

		std::string report = "Scene document reload stats: save=" + std::string(saveAOk ? "yes" : "no")
			+ ", open=" + (openAOk ? "yes" : "no")
			+ ", documentEqual=" + (documentEqualOk ? "yes" : "no")
			+ ", worldMeshes=" + std::to_string(reloadA.worldMeshes)
			+ ", worldLights=" + std::to_string(reloadA.worldLights)
			+ ", worldCameras=" + std::to_string(reloadA.worldCameras)
			+ ", sceneObjects=" + std::to_string(reloadA.sceneObjects)
			+ ", sceneRoots=" + std::to_string(reloadA.sceneRoots)
			+ ", cameraApplied=" + (reloadA.cameraApplied ? "yes" : "no")
			+ ", cameraFields=" + (cameraFieldsOk ? "yes" : "no")
			+ ", reopened=" + (openBOk ? "yes" : "no")
			+ ", transforms=" + (transformsOk ? "yes" : "no")
			+ ", rebuilt=" + (reloadBOk ? "yes" : "no")
			+ ", defaultCamera=" + (defaultCameraOk ? "yes" : "no")
			+ ", previousWorldEnded=" + (lifecycleBOk ? "yes" : "no")
			+ ", newWorldPlaying=" + (lifecycleBOk ? "yes" : "no")
			+ ", oldWorldReleased=" + (lifecycleBOk ? "yes" : "no")
			+ ", generationAdvanced=" + (lifecycleBOk ? "yes" : "no")
			+ ", tickAdvances=" + (tickAdvancesOk ? "yes" : "no")
			+ ", beginPlayIdempotent=" + (beginPlayIdempotentOk ? "yes" : "no")
			+ ", path=" + path
			+ ", passed=" + (passed ? "yes" : "no");
		if (!passed)
		{
			report += error.empty() ? std::string(", error=assertion-failed") : ", error=" + error;
			report += ", reloadError=" + (lifecycleBOk ? std::string("none") : std::string("lifecycle"));
		}
		reportLine(report);
		if (!passed)
		{
			GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
		}
	}

	// F2-3 (AC-E5): six failure classes must be rejected in zone A, and a
	// rejected preparation must leave the running document — World, render
	// Scene, AssetRegistry and document generation — byte-for-byte untouched.
	// One positive control proves the lenient runtime policy still degrades
	// (missing resources do not fail a normal load before F2-9 LoadPolicy).
	void reportSceneReloadFailure(GLframework::AppRuntimeContext& context)
	{
		using GLengine::AssetDescriptor;
		using GLengine::AssetHandle;
		using GLengine::AssetKind;
		using GLengine::Serialization::GeometrySource;
		using GLengine::Serialization::SceneAsset;
		using GLengine::Serialization::SceneAssetAssetManifest;
		using GLengine::Serialization::SceneAssetGeometry;
		using GLengine::Serialization::SceneAssetLight;
		using GLengine::Serialization::SceneAssetMaterial;
		using GLengine::Serialization::SceneAssetObject;
		using GL_RUNTIME::ReloadTransaction;

		GLengine::Engine* engine = context.engineAttachments.engine;
		GLengine::AssetRegistry* liveRegistry =
			context.engineAttachments.assetSubsystem != nullptr
			? &context.engineAttachments.assetSubsystem->getRegistry()
			: nullptr;
		if (engine == nullptr)
		{
			reportLine("Scene reload failure stats: passed=no, error=engine-missing");
			GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
			return;
		}

		auto makeDocument = []()
		{
			SceneAsset document{};
			document.id = "scene-reload-failure";
			document.name = "Scene Reload Failure";

			SceneAssetGeometry geometry{};
			geometry.id = 1;
			geometry.source = GeometrySource::sphere(0.5f, 8, 12);
			document.geometries.push_back(geometry);

			SceneAssetMaterial material{};
			material.id = 1;
			material.className = "PBR";
			material.name = "Failure Probe Material";
			material.parameters.setFloat("roughness", 0.4f);
			document.materials.push_back(material);

			SceneAssetObject object{};
			object.id = 1;
			object.className = "Mesh";
			object.name = "Failure Probe Mesh";
			object.geometry = 1;
			object.material = 1;
			document.objects.push_back(object);

			SceneAssetLight light{};
			light.id = 1;
			light.className = "PointLight";
			light.name = "Failure Probe Light";
			light.position = { 0.0f, 1.0f, 0.0f };
			light.color = { 1.0f, 1.0f, 1.0f };
			light.intensity = 1.0f;
			document.lights.push_back(light);
			return document;
		};

		const GLengine::World* liveWorld = engine->activeWorld();
		const std::shared_ptr<GLframework::Scene> liveScene =
			context.renderResources.sceneOffScreen();
		const int liveAssets = liveRegistry != nullptr ? liveRegistry->count() : 0;

		// Pre-register a live descriptor that the failing staged document tries to
		// replace with the same handle but a new path (design 02 §9.2).
		const AssetHandle overrideHandle =
			GLengine::makeAssetHandle(AssetKind::Mesh, "verify", { "reload-failure-override" });
		bool overrideRegistered = false;
		if (liveRegistry != nullptr && overrideHandle.isValid())
		{
			AssetDescriptor descriptor{};
			descriptor.handle = overrideHandle;
			descriptor.kind = AssetKind::Mesh;
			descriptor.source = "verify";
			descriptor.name = "Override Old";
			descriptor.path = "old/path.fbx";
			overrideRegistered = liveRegistry->registerAsset(descriptor);
		}
		const int liveAssetsWithOverride = liveRegistry != nullptr ? liveRegistry->count() : 0;
		const GL_EDITOR::DocumentGeneration generationBefore =
			GL_EDITOR::sharedDocumentGeneration();

		struct Attempt
		{
			bool rejected{ false };
			bool preserved{ false };
			std::string error{};
		};

		auto attempt = [&](const SceneAsset& document, bool strict) -> Attempt
		{
			Attempt result{};
			const auto sceneBefore = context.renderResources.sceneOffScreen();
			const int assetsBefore = liveRegistry != nullptr ? liveRegistry->count() : 0;
			ReloadTransaction transaction(context, strict ? GL_RUNTIME::LoadPolicy::EditorStrict
				: GL_RUNTIME::LoadPolicy::VerificationCompat);
			const bool prepared = transaction.prepare(document, true);
			if (prepared)
			{
				// A successful preparation must never be committed here: drop the
				// staging containers and keep the live document.
				result.rejected = false;
				result.error = "prepare unexpectedly succeeded";
			}
			else
			{
				result.rejected = true;
				result.error = transaction.stats().error;
			}
			result.preserved =
				engine->activeWorld() == liveWorld
				&& context.renderResources.sceneOffScreen() == sceneBefore
				&& (liveRegistry == nullptr || liveRegistry->count() == assetsBefore)
				&& GL_EDITOR::sharedDocumentGeneration() == generationBefore;
			return result;
		};

		std::string corruptError{};
		SceneAsset corruptProbe{};
		const bool corruptRejected = !SceneAsset::fromText(
			"this is not a scene document\n=broken",
			corruptProbe,
			&corruptError);

		SceneAsset duplicateDocument = makeDocument();
		SceneAssetObject duplicateObject{};
		duplicateObject.id = 1;
		duplicateObject.className = "Mesh";
		duplicateObject.name = "Duplicate Id";
		duplicateDocument.objects.push_back(duplicateObject);
		const Attempt duplicate = attempt(duplicateDocument, false);

		SceneAsset missingParentDocument = makeDocument();
		missingParentDocument.objects[0].parent = 999;
		const Attempt missingParent = attempt(missingParentDocument, false);

		SceneAsset cycleDocument = makeDocument();
		cycleDocument.objects[0].parent = 2;
		SceneAssetObject cycleChild{};
		cycleChild.id = 2;
		cycleChild.className = "Mesh";
		cycleChild.name = "Cycle Child";
		cycleChild.parent = 1;
		cycleDocument.objects.push_back(cycleChild);
		const Attempt cycle = attempt(cycleDocument, false);

		SceneAsset missingResourceDocument = makeDocument();
		missingResourceDocument.geometries[0].source =
			GeometrySource::loaded("out/missing_reload_failure_geometry.obj");
		const Attempt missingResource = attempt(missingResourceDocument, true);
		const Attempt lenientDegrade = attempt(missingResourceDocument, false);

		SceneAsset unsupportedMaterialDocument = makeDocument();
		unsupportedMaterialDocument.materials[0].className = "NotAMaterial";
		const Attempt unsupportedMaterial = attempt(unsupportedMaterialDocument, true);

		// Same handle, new path, and a later forced failure: the staged registry
		// must never overwrite the descriptor the running scene references.
		SceneAsset registryOverrideDocument = makeDocument();
		registryOverrideDocument.materials[0].className = "NotAMaterial";
		SceneAssetAssetManifest manifest{};
		manifest.id = 1;
		manifest.kind = "mesh";
		manifest.path = "new/path.fbx";
		manifest.handle = overrideHandle.value;
		registryOverrideDocument.assets.push_back(manifest);
		const Attempt registryOverride = attempt(registryOverrideDocument, true);
		bool registryPreserved = overrideRegistered;
		if (overrideRegistered && liveRegistry != nullptr)
		{
			const AssetDescriptor* descriptor = liveRegistry->find(overrideHandle);
			registryPreserved = descriptor != nullptr
				&& descriptor->path == "old/path.fbx"
				&& liveRegistry->count() == liveAssetsWithOverride;
		}

		const bool passed = corruptRejected
			&& duplicate.rejected && duplicate.preserved
			&& missingParent.rejected && missingParent.preserved
			&& cycle.rejected && cycle.preserved
			&& missingResource.rejected && missingResource.preserved
			&& lenientDegrade.rejected == false
			&& unsupportedMaterial.rejected && unsupportedMaterial.preserved
			&& registryOverride.rejected && registryOverride.preserved
			&& registryPreserved;

		std::string report = "Scene reload failure stats: corrupt="
			+ std::string(corruptRejected ? "yes" : "no")
			+ ", duplicateId=" + (duplicate.rejected && duplicate.preserved ? "yes" : "no")
			+ ", missingParent=" + (missingParent.rejected && missingParent.preserved ? "yes" : "no")
			+ ", cycle=" + (cycle.rejected && cycle.preserved ? "yes" : "no")
			+ ", missingResource=" + (missingResource.rejected && missingResource.preserved ? "yes" : "no")
			+ ", unsupportedMaterial=" + (unsupportedMaterial.rejected && unsupportedMaterial.preserved ? "yes" : "no")
			+ ", lenientDegradeAccepted=" + (lenientDegrade.rejected ? "no" : "yes")
			+ ", registryPreserved=" + (registryPreserved ? "yes" : "no")
			+ ", preserved=" + (liveWorld == engine->activeWorld()
				&& context.renderResources.sceneOffScreen() == liveScene
				&& (liveRegistry == nullptr || liveRegistry->count() == liveAssetsWithOverride)
				&& GL_EDITOR::sharedDocumentGeneration() == generationBefore ? "yes" : "no")
			+ ", generation=" + std::to_string(generationBefore)
			+ ", liveAssets=" + std::to_string(liveAssets)
			+ ", passed=" + (passed ? "yes" : "no");
		if (!passed)
		{
			report += ", error=assertion-failed";
			for (const Attempt* item : { &duplicate, &missingParent, &cycle,
				&missingResource, &unsupportedMaterial, &registryOverride })
			{
				if (!item->error.empty())
				{
					report += "; " + item->error;
				}
			}
		}
		reportLine(report);
		if (!passed)
		{
			GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
		}
	}

	std::string resolveSampleScenePath(const std::string& relativePath)
	{
		namespace fs = std::filesystem;
		const std::vector<fs::path> candidates = {
			fs::path(relativePath),
			fs::path("..") / relativePath,
			fs::path("..") / ".." / relativePath
		};
		for (const fs::path& candidate : candidates)
		{
			std::error_code ec;
			if (fs::exists(candidate, ec) && !ec)
			{
				return candidate.generic_string();
			}
		}
		return relativePath;
	}

	// P4-1 (FR-9 / AC-4): verify scene.v1 -> v2 and scenePackage.v1 -> v1 -> v2
	// migration chain, multi-hop extensibility (1->2->3), non-destructive disk
	// behavior, and clean failure diagnostics.
	void reportSceneAssetMigration(GLframework::AppRuntimeContext& context)
	{
		using GLengine::Serialization::SceneAsset;
		using GLengine::Serialization::SceneAssetBuildContext;
		using GLengine::Serialization::SceneAssetBuildStats;
		using GLengine::Serialization::SceneAssetMigration;
		using GLengine::Serialization::SceneAssetMigrationResult;
		using GLengine::Serialization::SceneAssetMigrationStep;
		using GLengine::Serialization::SceneAssetWorldBuilder;
		using GLengine::Serialization::SceneSettings;

		const std::string v1SamplePath = resolveSampleScenePath("scene/samples/legacy_scene_v1.scene");
		const std::string pkgSamplePath = resolveSampleScenePath("scene/samples/legacy_scene_package_v1.scene");

		const std::string v1HashBefore = SceneAsset::fileHash(v1SamplePath);
		const std::string pkgHashBefore = SceneAsset::fileHash(pkgSamplePath);

		SceneAsset v1Asset;
		SceneAssetMigrationResult v1Report;
		std::string v1Error;
		const bool v1Loaded = SceneAssetMigration::loadAndMigrateFile(v1SamplePath, v1Asset, &v1Report, &v1Error);
		const SceneSettings v1Settings = SceneSettings::readFrom(v1Asset.settings);

		float v1Roughness = 0.0f;
		float v1Metallic = 0.0f;
		const bool v1MaterialParamsOk = !v1Asset.materials.empty()
			&& v1Asset.materials[0].className == "PBR"
			&& v1Asset.materials[0].parameters.getFloat("roughness", &v1Roughness)
			&& v1Asset.materials[0].parameters.getFloat("metallic", &v1Metallic)
			&& nearlyEqual(v1Roughness, 0.35f)
			&& nearlyEqual(v1Metallic, 0.85f);

		const bool v1FieldsOk = v1Loaded
			&& v1Report.ok
			&& v1Report.migrated
			&& v1Report.sourceFormat == "scene.v1"
			&& v1Report.sourceVersion == 1
			&& v1Report.steps.size() == 1u
			&& v1Asset.schema == "engine.scene"
			&& v1Asset.version == SceneAsset::kVersion
			&& v1Asset.name == "Legacy Scene V1 Sample"
			&& nearlyEqual(v1Settings.ambientColor.x, 0.25f)
			&& nearlyEqual(v1Settings.postExposure, 1.25f)
			&& v1Settings.postToneMapping == 1
			&& v1Asset.geometries.size() == 1u
			&& v1MaterialParamsOk
			&& v1Asset.lights.size() == 1u
			&& v1Asset.cameras.size() == 1u
			&& v1Asset.objects.size() == 1u
			&& v1Asset.objects[0].geometry == 1
			&& v1Asset.objects[0].material == 1
			&& v1Asset.objects[0].castShadow
			&& nearlyEqual(v1Asset.objects[0].position.x, 1.0f)
			&& nearlyEqual(v1Asset.objects[0].position.y, 2.0f)
			&& nearlyEqual(v1Asset.objects[0].position.z, 3.0f);

		GLengine::World v1World("Migrated V1 World");
		GLengine::AssetRegistry v1Assets;
		SceneAssetBuildContext buildContext;
		buildContext.renderer = context.renderResources.renderer().get();
		buildContext.assets = &v1Assets;
		SceneAssetBuildStats v1Stats;
		std::string v1BuildError;
		const bool v1BuildOk = v1Loaded
			&& SceneAssetWorldBuilder::build(v1Asset, v1World, buildContext, &v1Stats, &v1BuildError)
			&& v1Stats.meshesCreated == 1
			&& v1Stats.lightsCreated == 1
			&& v1Stats.camerasCreated == 1;

		SceneAsset pkgAsset;
		SceneAssetMigrationResult pkgReport;
		std::string pkgError;
		const bool pkgLoaded = SceneAssetMigration::loadAndMigrateFile(pkgSamplePath, pkgAsset, &pkgReport, &pkgError);
		const bool pkgFieldsOk = pkgLoaded
			&& pkgReport.ok
			&& pkgReport.migrated
			&& pkgReport.sourceFormat == "scenePackage.v1"
			&& pkgReport.steps.size() == 2u
			&& pkgAsset.version == SceneAsset::kVersion
			&& pkgAsset.name == "Legacy Package World"
			&& pkgAsset.objects.size() == 2u
			&& pkgAsset.objects[0].parent == 0
			&& pkgAsset.objects[1].parent == 1
			&& pkgAsset.lights.size() == 1u
			&& pkgAsset.cameras.size() == 1u
			&& pkgAsset.assets.size() == 1u;

		GLengine::World pkgWorld("Migrated Package World");
		GLengine::AssetRegistry pkgAssets;
		buildContext.assets = &pkgAssets;
		SceneAssetBuildStats pkgStats;
		std::string pkgBuildError;
		const bool pkgBuildOk = pkgLoaded
			&& SceneAssetWorldBuilder::build(pkgAsset, pkgWorld, buildContext, &pkgStats, &pkgBuildError)
			&& pkgStats.actorsCreated == 4
			&& pkgStats.parentLinks == 1
			&& pkgStats.lightsCreated == 1
			&& pkgStats.camerasCreated == 1;

		const bool nonDestructiveOk = !v1HashBefore.empty()
			&& v1HashBefore == SceneAsset::fileHash(v1SamplePath)
			&& !pkgHashBefore.empty()
			&& pkgHashBefore == SceneAsset::fileHash(pkgSamplePath);

		// Verify multi-hop chain extensibility (1 -> 2 -> 3) with a synthetic 2 -> 3 step.
		std::vector<SceneAssetMigrationStep> extendedSteps = SceneAssetMigration::defaultSteps();
		extendedSteps.push_back(SceneAssetMigrationStep{
			2,
			3,
			"synthetic engine.scene v2 -> v3",
			[](const std::string& input, std::string& output, std::vector<std::string>&, std::string*) -> bool
			{
				output = input;
				const std::size_t pos = output.find("version=2");
				if (pos == std::string::npos) { return false; }
				output.replace(pos, std::string("version=2").size(), "version=3");
				return true;
			}
		});
		const SceneAssetMigrationResult multiHop = SceneAssetMigration::migrateTextWithChain(
			"[scene]\nschema=engine.scene\nversion=1\nname=\"MultiHop\"\n", 3, extendedSteps);
		const bool multiHopOk = multiHop.ok
			&& multiHop.migrated
			&& multiHop.steps.size() == 2u
			&& multiHop.migratedText.find("version=3") != std::string::npos;

		// Failure cases must report clear errors and return ok=false.
		const SceneAssetMigrationResult futureRejected = SceneAssetMigration::migrateText(
			"[scene]\nschema=engine.scene\nversion=99\nname=\"Future\"\n", SceneAsset::kVersion);
		const SceneAssetMigrationResult corruptRejected = SceneAssetMigration::migrateText(
			"not a scene file at all\n", SceneAsset::kVersion);
		const bool failureCasesOk = !futureRejected.ok && !futureRejected.error.empty()
			&& !corruptRejected.ok && !corruptRejected.error.empty();

		const bool passed = v1FieldsOk && v1BuildOk && pkgFieldsOk && pkgBuildOk
			&& nonDestructiveOk && multiHopOk && failureCasesOk;

		std::string report = "Scene asset migration stats: v1=" + std::string(v1FieldsOk ? "yes" : "no")
			+ ", v1Build=" + (v1BuildOk ? "yes" : "no")
			+ ", pkgV1=" + (pkgFieldsOk ? "yes" : "no")
			+ ", pkgBuild=" + (pkgBuildOk ? "yes" : "no")
			+ ", nonDestructive=" + (nonDestructiveOk ? "yes" : "no")
			+ ", multiHop=" + (multiHopOk ? "yes" : "no")
			+ ", failureRejected=" + (failureCasesOk ? "yes" : "no")
			+ ", passed=" + (passed ? "yes" : "no");
		if (!passed)
		{
			const std::string detail = !v1Error.empty() ? v1Error
				: (!v1BuildError.empty() ? v1BuildError
				: (!pkgError.empty() ? pkgError : pkgBuildError));
			report += ", error=" + (detail.empty() ? std::string("assertion-failed") : detail);
		}
		reportLine(report);
		if (!passed)
		{
			GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
		}
	}

	// P1-4 (AC-3): procedural generator + camera rig persistence. The document
	// carries the exact build options (belt seed and layout factors included),
	// round-trips through text/file unchanged, and rebuilds the same scene and
	// the same orbit rig through the runtime entry point.
	void reportSceneGeneratorSolar(GLframework::AppRuntimeContext& context)
	{
		using GLengine::Serialization::SceneAsset;
		using GLengine::Serialization::SceneAssetCameraRig;
		using GLengine::Serialization::SceneAssetSolarGenerator;

		SceneAsset document;
		document.id = "0";
		document.mode = "recipe";
		document.name = "Solar Generator Probe";
		document.generator = "solar";
		document.hasSolarGenerator = true;
		SceneAssetSolarGenerator& generator = document.solarGenerator;
		generator.realScale = false;
		generator.timeScale = 2.5f;
		generator.orbitSpacing = 1.35f;
		generator.orbitRadiusScale = 0.8f;
		generator.simTime = 42.5f;
		generator.beltEnabled = true;
		generator.beltDensity = 0.6f;
		generator.beltRadiusFactor = 1.22f;
		generator.beltWidthFactor = 0.12f;
		generator.beltSeed = 20240607u;
		generator.beltSizeFactor = 0.012f;
		generator.beltCastShadows = true;
		document.hasCameraRig = true;
		SceneAssetCameraRig& rig = document.cameraRig;
		rig.focus = 3;
		rig.focusYawOffset = 95.0f;
		rig.yaw = 210.0f;
		rig.pitch = 15.0f;
		rig.distance = 7.5f;
		rig.fov = 50.0f;
		rig.nearClip = 0.2f;
		rig.farClip = 5000.0f;

		const std::string text = document.toText();
		const bool textSectionsOk =
			text.find("[scene.generator.solar]") != std::string::npos
			&& text.find("[scene.camera]") != std::string::npos;

		SceneAsset parsed;
		std::string parseError;
		const bool textRoundTrip =
			SceneAsset::fromText(text, parsed, &parseError)
			&& parsed.hasSolarGenerator
			&& parsed.solarGenerator == generator
			&& parsed.hasCameraRig
			&& parsed.cameraRig == rig
			&& parsed.toText() == text;

		const std::string path = "out/scene_generator_solar.scene";
		SceneAsset fromFile;
		std::string fileError;
		const bool fileRoundTrip =
			document.write(path, &fileError)
			&& SceneAsset::read(path, fromFile, &fileError)
			&& fromFile == document;

		SceneAsset plain;
		plain.name = "Plain";
		const std::string plainText = plain.toText();
		const bool untouchedOk =
			plainText.find("[scene.generator.solar]") == std::string::npos
			&& plainText.find("[scene.camera]") == std::string::npos;

		std::string applyError;
		bool applied = false;
		bool captureOk = false;
		bool focusedBodyOk = false;
		bool distanceOk = false;
		bool asteroidMatch = false;
		bool determinismOk = false;
		SceneAsset captured;
		if (fileRoundTrip)
		{
			applied = GL_RUNTIME::RuntimeSolarSystemVerification::applySceneState(
				fromFile,
				context,
				&applyError);
		}
		if (applied)
		{
			captureOk = GL_RUNTIME::RuntimeSolarSystemVerification::captureSceneState(
				captured,
				&applyError);
			focusedBodyOk =
				GL_RUNTIME::RuntimeSolarSystemVerification::focusedBody() == 3;
			distanceOk = std::abs(
				GL_RUNTIME::RuntimeSolarSystemVerification::focusedDistance() - 7.5f) < 1e-4f;
			asteroidMatch =
				GL_RUNTIME::RuntimeSolarSystemVerification::asteroidCount() > 0;

			const GL_SOLAR::SolarSystemBuildOptions options =
				GL_SOLAR::buildOptionsFromDocument(generator);
			auto directScene = std::make_shared<GLframework::Scene>();
			const GL_SOLAR::SolarSystemBuildResult directBuild =
				GL_SOLAR::buildSolarSystem(
					*context.renderResources.renderer(),
					*directScene,
					options);
			asteroidMatch = asteroidMatch
				&& directBuild.asteroidCount
				== GL_RUNTIME::RuntimeSolarSystemVerification::asteroidCount();

			SceneAsset recaptured;
			const bool reapplied =
				GL_RUNTIME::RuntimeSolarSystemVerification::applySceneState(
					fromFile,
					context,
					&applyError);
			determinismOk = reapplied
				&& GL_RUNTIME::RuntimeSolarSystemVerification::captureSceneState(
					recaptured,
					&applyError)
				&& recaptured == captured;
		}
		const bool captureMatches =
			captureOk
			&& captured.hasSolarGenerator
			&& captured.solarGenerator == generator
			&& captured.hasCameraRig
			&& captured.cameraRig == rig;

		// A scene loaded through --scene must animate without --solar-system.
		using Solar = GL_RUNTIME::RuntimeSolarSystemVerification;
		const int probeFocus = Solar::focusedBody();
		const int probeAsteroids = Solar::asteroidCount();
		GL_RUNTIME::RuntimeVerificationConfig interactive{};
		Solar::advanceFrame(context, interactive, 0.1f, 1);
		SceneAsset moving;
		const bool animated = applied && Solar::captureSceneState(moving, &applyError)
			&& moving.solarGenerator.simTime > generator.simTime;
		Solar::setExposure(1.75f);
		Solar::setToneMappingMode(0);
		Solar::setMaxTransitionSeconds(4.0f);
		SceneAsset edited;
		const bool controls = Solar::captureSceneState(edited, &applyError)
			&& Solar::applySceneState(fromFile, context, &applyError)
			&& Solar::maxTransitionSeconds() == 3.0f && Solar::exposure() == 1.0f
			&& Solar::applySceneState(edited, context, &applyError)
			&& Solar::maxTransitionSeconds() == 4.0f && Solar::exposure() == 1.75f && Solar::toneMappingMode() == 0;
		const auto previousScene = context.renderResources.sceneOffScreen();
		auto invalid = fromFile;
		invalid.cameraRig.mode = "broken";
		const bool rejected = !Solar::applySceneState(invalid, context, &applyError)
			&& previousScene == context.renderResources.sceneOffScreen();

		const auto& project = GLengine::Serialization::ProjectPaths::instance();
		const std::string sample = project.isInitialized() ? project.root() + "/scene/samples/solar_system.scene"
			: std::filesystem::exists("scene/samples/solar_system.scene") ? "scene/samples/solar_system.scene"
			: "../../scene/samples/solar_system.scene";
		GL_EDITOR::EditorDocument example;
		GL_EDITOR::EditorExportCandidate protectedCandidate{};
		const bool protectedSample = example.open(sample, &applyError) && example.sceneAsset().hasSolarGenerator
			&& !example.exportCommitted(sample, &protectedCandidate, &applyError)
			&& applyError.find("Save As") != std::string::npos;

		bool savedCopy = false, restored = false;
		if (protectedSample && Solar::applySceneState(example.sceneAsset(), context, &applyError))
		{
			const SceneAsset initial = example.sceneAsset();
			example.setRuntimeHooks({}, [&](SceneAsset& candidate, std::string* why)
			{
				return Solar::applySceneState(candidate, context, why);
			}, {});
			example.setCommittedStateProvider(Solar::captureSceneState);
			Solar::setSimulationTimeScale(3.0f);
			Solar::setTransitionTravelSecondsPerRatio(0.8f);
			Solar::advanceFrame(context, interactive, 0.2f, 2);
			example.markDirty();
			const std::string copy = "out/solar_generator_copy.scene";
			SceneAsset disk{};
			savedCopy = example.save(copy, &applyError) && SceneAsset::read(copy, disk, &applyError)
				&& disk.solarGenerator.timeScale == 3.0f && disk.solarGenerator.simTime > 0
				&& disk.hasCameraRig && disk.settings.find("solarTravelSeconds");
			SceneAsset reset{}, original{};
			restored = example.restoreInitialSolarScene(&applyError) && example.path() == sample && !example.isDirty()
				&& Solar::captureSceneState(reset, &applyError) && reset.solarGenerator == initial.solarGenerator
				&& reset.cameraRig == initial.cameraRig && Solar::transitionTravelSecondsPerRatio() == 0.35f
				&& SceneAsset::read(sample, original, &applyError) && original == initial;
		}

		bool passed = savedCopy && restored && animated && controls && rejected && protectedSample && textSectionsOk
			&& textRoundTrip
			&& fileRoundTrip
			&& untouchedOk
			&& applied
			&& captureMatches
			&& focusedBodyOk
			&& distanceOk
			&& asteroidMatch
			&& determinismOk;

		std::string report = "Scene generator solar stats: realScale=no";
		report += ", savedCopy=" + yesNo(savedCopy) + ", restored=" + yesNo(restored);
		report += ", animated=" + yesNo(animated) + ", controls=" + yesNo(controls)
			+ ", rejected=" + yesNo(rejected) + ", protectedSample=" + yesNo(protectedSample);
		report += ", textSections=" + yesNo(textSectionsOk);
		report += ", textRoundTrip=" + yesNo(textRoundTrip);
		report += ", fileRoundTrip=" + yesNo(fileRoundTrip);
		report += ", untouched=" + yesNo(untouchedOk);
		report += ", applied=" + yesNo(applied);
		report += ", capture=" + yesNo(captureMatches);
		report += ", focusedBody=" + std::to_string(probeFocus);
		report += ", asteroids=" + std::to_string(probeAsteroids);
		report += ", asteroidMatch=" + yesNo(asteroidMatch);
		report += ", deterministic=" + yesNo(determinismOk);
		report += ", path=" + path;
		if (!passed)
		{
			std::string detail = applyError;
			if (detail.empty())
			{
				detail = parseError.empty() ? fileError : parseError;
			}
			report += ", error=" + (detail.empty() ? std::string("assertion-failed") : detail);
		}
		report += ", passed=" + yesNo(passed);
		reportLine(report);
		if (!passed)
		{
			GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
		}
	}

	// P4-2 (AC-5): strict negative tests for bad schema, bad version, missing
	// header, duplicate section ids, malformed syntax, dangling parent, parent
	// cycle, and missing/tampered assets.
	void reportSceneAssetNegative(GLframework::AppRuntimeContext& context)
	{
		using GLengine::Serialization::SceneAsset;
		using GLengine::Serialization::SceneAssetAssetManifest;
		using GLengine::Serialization::SceneAssetBuildContext;
		using GLengine::Serialization::SceneAssetBuildStats;
		using GLengine::Serialization::SceneAssetObject;
		using GLengine::Serialization::SceneAssetWorldBuilder;

		SceneAsset parsed;
		std::string error;

		const bool missingHeaderRejected = !SceneAsset::fromText(
			"[scene.object.1]\nclass=Object\nname=Orphan\n", parsed, &error) && !error.empty();

		error.clear();
		const bool badSchemaRejected = !SceneAsset::fromText(
			"[scene]\nschema=bad.schema\nversion=2\nname=Bad\n", parsed, &error) && !error.empty();

		error.clear();
		const bool badVersionRejected = !SceneAsset::fromText(
			"[scene]\nschema=engine.scene\nversion=99\nname=Future\n", parsed, &error) && !error.empty();

		error.clear();
		const bool dupObjectRejected = !SceneAsset::fromText(
			"[scene]\nschema=engine.scene\nversion=2\nname=Dup\n"
			"[scene.object.1]\nclass=Object\nname=A\n"
			"[scene.object.1]\nclass=Object\nname=B\n",
			parsed, &error) && error.find("duplicate object id") != std::string::npos;

		error.clear();
		const bool dupGeoRejected = !SceneAsset::fromText(
			"[scene]\nschema=engine.scene\nversion=2\nname=DupGeo\n"
			"[scene.geometry.1]\nkind=box\n"
			"[scene.geometry.1]\nkind=sphere\n",
			parsed, &error) && error.find("duplicate geometry id") != std::string::npos;

		error.clear();
		const bool dupMatRejected = !SceneAsset::fromText(
			"[scene]\nschema=engine.scene\nversion=2\nname=DupMat\n"
			"[scene.material.1]\nclass=PBR\n"
			"[scene.material.1]\nclass=Phong\n",
			parsed, &error) && error.find("duplicate material id") != std::string::npos;

		error.clear();
		const bool malformedRefRejected = !SceneAsset::fromText(
			"[scene]\nschema=engine.scene\nversion=2\nname=BadRef\n"
			"[scene.object.1]\nclass=Mesh\nname=X\ngeometry=badref\n",
			parsed, &error) && !error.empty();

		// Dangling parent -> build must reject with clear error.
		SceneAsset danglingParent;
		danglingParent.name = "Dangling Parent";
		SceneAssetObject orphan;
		orphan.id = 1;
		orphan.className = "Object";
		orphan.name = "Orphan";
		orphan.parent = 999;
		danglingParent.objects.push_back(orphan);
		GLengine::World danglingParentWorld("Dangling Parent World");
		SceneAssetBuildStats danglingParentStats;
		std::string danglingParentError;
		const bool danglingParentRejected = !SceneAssetWorldBuilder::build(
			danglingParent, danglingParentWorld, &danglingParentStats, &danglingParentError)
			&& !danglingParentError.empty();

		// Parent cycle -> build must reject with clear error.
		SceneAsset cycleAsset;
		cycleAsset.name = "Cycle";
		SceneAssetObject cycleA;
		cycleA.id = 1;
		cycleA.className = "Object";
		cycleA.name = "A";
		cycleA.parent = 2;
		SceneAssetObject cycleB;
		cycleB.id = 2;
		cycleB.className = "Object";
		cycleB.name = "B";
		cycleB.parent = 1;
		cycleAsset.objects.push_back(cycleA);
		cycleAsset.objects.push_back(cycleB);
		GLengine::World cycleWorld("Cycle World");
		SceneAssetBuildStats cycleStats;
		std::string cycleError;
		const bool parentCycleRejected = !SceneAssetWorldBuilder::build(
			cycleAsset, cycleWorld, &cycleStats, &cycleError)
			&& !cycleError.empty();

		// Missing asset & tampered manifest hash -> build degrades cleanly with diagnostics.
		SceneAsset missingAssetDoc;
		missingAssetDoc.name = "Missing Asset";
		SceneAssetObject meshObj;
		meshObj.id = 1;
		meshObj.className = "Mesh";
		meshObj.name = "Missing Mesh";
		meshObj.geometry = 77;
		meshObj.material = 88;
		missingAssetDoc.objects.push_back(meshObj);
		SceneAssetAssetManifest missingManifest;
		missingManifest.id = 1;
		missingManifest.kind = "texture";
		missingManifest.path = "Texture/does_not_exist_p4.png";
		missingManifest.handle = "asset:texture:p4:missing";
		missingManifest.hash = "0000000000000000";
		missingAssetDoc.assets.push_back(missingManifest);

		GLengine::World missingWorld("Missing Asset World");
		GLengine::AssetRegistry missingRegistry;
		SceneAssetBuildContext ctx;
		ctx.renderer = context.renderResources.renderer().get();
		ctx.assets = &missingRegistry;
		SceneAssetBuildStats missingStats;
		std::string missingError;
		const bool missingAssetDegraded = SceneAssetWorldBuilder::build(
			missingAssetDoc, missingWorld, ctx, &missingStats, &missingError)
			&& missingStats.unresolvedMissingDeclarations == 2
			&& missingStats.assetMissingFiles == 1
			&& missingStats.skippedMeshes == 1;

		// ISS-S33: a UTF-8 BOM at the very start of the text must be tolerated.
		// Prepend exactly EF BB BF to the canonical text, parse it back, and require
		// full field equality plus identical canonical re-serialization.
		const char bomBytes[3] = { static_cast<char>(0xEF), static_cast<char>(0xBB), static_cast<char>(0xBF) };
		const std::string bomPrefix(bomBytes, 3);

		SceneAsset bomSource;
		bomSource.name = "Bom Tolerant";
		// A non-empty id keeps the probe clear of the known default-id asymmetry
		// (empty id serializes as "0", ISS-S24).
		bomSource.id = "bom-probe";
		SceneAssetObject bomObject;
		bomObject.id = 1;
		bomObject.className = "Object";
		bomObject.name = "Bom Object";
		bomSource.objects.push_back(bomObject);
		const std::string plainBomText = bomSource.toText();
		const std::string bomText = bomPrefix + plainBomText;

		SceneAsset bomParsed;
		std::string bomError;
		const bool bomTextTolerated = SceneAsset::fromText(bomText, bomParsed, &bomError)
			&& bomParsed == bomSource
			&& bomParsed.toText() == plainBomText;

		// Same bytes through the real file reader (SceneAsset::read -> fromText).
		const std::string bomPath = "out/scene_asset_bom_probe.scene";
		SceneAsset bomFromFile;
		bool bomFileRoundTrip = false;
		{
			std::ofstream bomStream(bomPath, std::ios::binary | std::ios::trunc);
			bomStream.write(bomText.data(), static_cast<std::streamsize>(bomText.size()));
			bomStream.close();
			std::string bomReadError;
			bomFileRoundTrip = SceneAsset::read(bomPath, bomFromFile, &bomReadError)
				&& bomFromFile == bomSource
				&& bomFromFile.toText() == plainBomText;
		}

		// A garbage first line (with a BOM) must fail on line 1 with a diagnostic
		// that points at BOM/section syntax instead of the misleading generic text.
		// The probe deliberately contains no '=' so it cannot be mistaken for a
		// key=value line.
		std::string bomGarbageError;
		const bool bomGarbageDiagnostic = !SceneAsset::fromText(
			bomPrefix + "this line is neither a section nor a key value pair\n", parsed, &bomGarbageError)
			&& bomGarbageError.find("line 1") != std::string::npos
			&& bomGarbageError.find("BOM") != std::string::npos;

		// The BOM is stripped only at the origin: an interior BOM must still be
		// rejected (line 5 below) and never silently swallowed.
		std::string interiorBomError;
		const std::string interiorBomText = std::string("[scene]\nschema=engine.scene\nversion=2\nname=InteriorBom\n")
			+ bomPrefix + "[scene.object.1]\nclass=Object\nname=X\n";
		const bool interiorBomRejected = !SceneAsset::fromText(interiorBomText, parsed, &interiorBomError)
			&& interiorBomError.find("line 5") != std::string::npos;

		const bool passed = missingHeaderRejected && badSchemaRejected && badVersionRejected
			&& dupObjectRejected && dupGeoRejected && dupMatRejected && malformedRefRejected
			&& danglingParentRejected && parentCycleRejected && missingAssetDegraded
			&& bomTextTolerated && bomFileRoundTrip && bomGarbageDiagnostic && interiorBomRejected;

		reportLine("Scene asset negative stats: missingHeader=" + std::string(missingHeaderRejected ? "yes" : "no")
			+ ", badSchema=" + (badSchemaRejected ? "yes" : "no")
			+ ", badVersion=" + (badVersionRejected ? "yes" : "no")
			+ ", dupObject=" + (dupObjectRejected ? "yes" : "no")
			+ ", dupGeo=" + (dupGeoRejected ? "yes" : "no")
			+ ", dupMat=" + (dupMatRejected ? "yes" : "no")
			+ ", malformedRef=" + (malformedRefRejected ? "yes" : "no")
			+ ", danglingParent=" + (danglingParentRejected ? "yes" : "no")
			+ ", parentCycle=" + (parentCycleRejected ? "yes" : "no")
			+ ", missingAssetDegraded=" + (missingAssetDegraded ? "yes" : "no")
			+ ", bomTolerated=" + (bomTextTolerated ? "yes" : "no")
			+ ", bomFileRoundTrip=" + (bomFileRoundTrip ? "yes" : "no")
			+ ", bomGarbageDiagnostic=" + (bomGarbageDiagnostic ? "yes" : "no")
			+ ", interiorBomRejected=" + (interiorBomRejected ? "yes" : "no")
			+ ", passed=" + (passed ? "yes" : "no"));
		if (!passed)
		{
			GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
		}
	}

	// P4-3: binary SceneAsset archive round-trip, corruption rejection, and
	// 1,000-object large scene performance benchmark (< 500ms budget).
	void reportSceneAssetBinary()
	{
		using GLengine::Serialization::GeometrySource;
		using GLengine::Serialization::SceneAsset;
		using GLengine::Serialization::SceneAssetAssetManifest;
		using GLengine::Serialization::SceneAssetBinaryArchive;
		using GLengine::Serialization::SceneAssetCamera;
		using GLengine::Serialization::SceneAssetGeometry;
		using GLengine::Serialization::SceneAssetLight;
		using GLengine::Serialization::SceneAssetMaterial;
		using GLengine::Serialization::SceneAssetObject;
		using GLengine::Serialization::SceneSettings;

		// 1) Rich small scene round-trip + corruption rejection.
		SceneAsset smallAsset;
		smallAsset.id = "p4-binary-small";
		smallAsset.name = "Binary Roundtrip Scene";
		smallAsset.generator = "text2-refactor";
		smallAsset.generatorVersion = "1.0";
		SceneSettings settings;
		settings.ambientColor = GLengine::Vector3(0.2f, 0.3f, 0.4f);
		settings.ambientIntensity = 1.25f;
		settings.postExposure = 1.1f;
		settings.postToneMapping = 1;
		settings.writeTo(smallAsset.settings);

		SceneAssetGeometry geo1;
		geo1.id = 1;
		geo1.source = GeometrySource::irregularSphere(1.5f, 16, 24, 42u, 0.35f);
		smallAsset.geometries.push_back(geo1);

		SceneAssetMaterial mat1;
		mat1.id = 1;
		mat1.className = "PBR";
		mat1.name = "Alloy";
		mat1.parameters.setFloat("roughness", 0.25f);
		mat1.parameters.setFloat("metallic", 0.9f);
		mat1.parameters.setColor3("albedo", GLengine::Vector3(0.8f, 0.7f, 0.6f));
		mat1.parameters.setString("texture.albedo", "asset:texture:alloy");
		smallAsset.materials.push_back(mat1);

		SceneAssetLight light1;
		light1.id = 1;
		light1.name = "Key";
		light1.position = GLengine::Vector3(2.0f, 5.0f, 3.0f);
		smallAsset.lights.push_back(light1);

		SceneAssetCamera cam1;
		cam1.id = 1;
		cam1.name = "MainCam";
		cam1.fov = 55.0f;
		smallAsset.cameras.push_back(cam1);

		SceneAssetAssetManifest man1;
		man1.id = 1;
		man1.kind = "texture";
		man1.path = "Texture/earth/earth_daymap.jpg";
		man1.handle = "asset:texture:alloy";
		man1.hash = "0123456789abcdef";
		smallAsset.assets.push_back(man1);

		SceneAssetObject obj1;
		obj1.id = 1;
		obj1.className = "Mesh";
		obj1.name = "Hero";
		obj1.position = GLengine::Vector3(1.0f, 2.0f, 3.0f);
		obj1.geometry = 1;
		obj1.material = 1;
		smallAsset.objects.push_back(obj1);
		smallAsset.unknownSections.push_back("[scene.future.1]\nflag=1\n");

		std::vector<uint8_t> smallBytes;
		SceneAsset smallFromBytes;
		std::string binError;
		const bool memRoundTripOk = SceneAssetBinaryArchive::toBytes(smallAsset, smallBytes, &binError)
			&& SceneAssetBinaryArchive::fromBytes(smallBytes, smallFromBytes, &binError)
			&& smallFromBytes == smallAsset;

		const std::string smallBinPath = "out/scene_asset_binary_small.sbin";
		SceneAsset smallFromFile;
		const bool fileRoundTripOk = SceneAssetBinaryArchive::writeFile(smallAsset, smallBinPath, &binError)
			&& SceneAssetBinaryArchive::isBinaryFile(smallBinPath)
			&& SceneAssetBinaryArchive::readFile(smallBinPath, smallFromFile, &binError)
			&& smallFromFile == smallAsset;

		// Corruption rejection: bad magic, truncated buffer, payload bit-flip.
		std::vector<uint8_t> badMagic = smallBytes;
		if (!badMagic.empty()) { badMagic[0] = 'X'; }
		std::vector<uint8_t> truncated(smallBytes.begin(), smallBytes.begin() + std::min<std::size_t>(smallBytes.size() / 2u, smallBytes.size()));
		std::vector<uint8_t> bitFlipped = smallBytes;
		if (bitFlipped.size() > 40u) { bitFlipped.back() ^= 0x5Au; }

		SceneAsset dummy;
		std::string errA, errB, errC;
		const bool corruptRejected = !SceneAssetBinaryArchive::fromBytes(badMagic, dummy, &errA) && !errA.empty()
			&& !SceneAssetBinaryArchive::fromBytes(truncated, dummy, &errB) && !errB.empty()
			&& !SceneAssetBinaryArchive::fromBytes(bitFlipped, dummy, &errC) && !errC.empty();

		// 2) 1,000-object large scene benchmark (text vs binary).
		constexpr int kLargeObjectCount = 1000;
		SceneAsset largeAsset;
		largeAsset.id = "p4-bench-1k";
		largeAsset.name = "Large Scene 1000 Objects";
		settings.writeTo(largeAsset.settings);
		for (int g = 1; g <= 8; ++g)
		{
			SceneAssetGeometry geo;
			geo.id = g;
			geo.source = GeometrySource::box(1.0f * g, 1.0f, 1.0f);
			largeAsset.geometries.push_back(geo);
		}
		for (int m = 1; m <= 8; ++m)
		{
			SceneAssetMaterial mat;
			mat.id = m;
			mat.className = "PBR";
			mat.name = "Mat_" + std::to_string(m);
			mat.parameters.setFloat("roughness", 0.1f * m);
			mat.parameters.setFloat("metallic", 0.5f);
			largeAsset.materials.push_back(mat);
		}
		for (int i = 1; i <= kLargeObjectCount; ++i)
		{
			SceneAssetObject obj;
			obj.id = i;
			obj.className = "Mesh";
			obj.name = "Object_" + std::to_string(i);
			obj.parent = (i > 1 && (i % 10 != 1)) ? (i - 1) : 0;
			obj.position = GLengine::Vector3(static_cast<float>(i % 32) * 2.0f, 0.0f, static_cast<float>(i / 32) * 2.0f);
			obj.rotation = GLengine::Vector3(0.0f, static_cast<float>((i * 17) % 360), 0.0f);
			obj.scale = GLengine::Vector3(1.0f, 1.0f, 1.0f);
			obj.geometry = ((i - 1) % 8) + 1;
			obj.material = ((i - 1) % 8) + 1;
			largeAsset.objects.push_back(obj);
		}

		const std::string largeTextPath = "out/scene_asset_bench_1k.scene";
		const std::string largeBinPath = "out/scene_asset_bench_1k.sbin";

		using Clock = std::chrono::steady_clock;
		auto elapsedMs = [](Clock::time_point start, Clock::time_point end) -> double
		{
			return std::chrono::duration<double, std::milli>(end - start).count();
		};

		const auto t0 = Clock::now();
		const bool textWriteOk = largeAsset.write(largeTextPath, &binError);
		const auto t1 = Clock::now();
		SceneAsset largeFromText;
		const bool textReadOk = textWriteOk && SceneAsset::read(largeTextPath, largeFromText, &binError);
		const auto t2 = Clock::now();

		const bool binWriteOk = SceneAssetBinaryArchive::writeFile(largeAsset, largeBinPath, &binError);
		const auto t3 = Clock::now();
		SceneAsset largeFromBin;
		const bool binReadOk = binWriteOk && SceneAssetBinaryArchive::readFile(largeBinPath, largeFromBin, &binError);
		const auto t4 = Clock::now();

		const double textWriteMs = elapsedMs(t0, t1);
		const double textReadMs = elapsedMs(t1, t2);
		const double binWriteMs = elapsedMs(t2, t3);
		const double binReadMs = elapsedMs(t3, t4);

		std::error_code sizeEc;
		const auto textBytes = std::filesystem::file_size(largeTextPath, sizeEc);
		const auto binBytes = std::filesystem::file_size(largeBinPath, sizeEc);

		const bool largeEqualOk = textReadOk && binReadOk
			&& largeFromBin == largeAsset
			&& largeFromText.objects.size() == static_cast<std::size_t>(kLargeObjectCount);
		const bool perfBudgetOk = binWriteMs < 500.0 && binReadMs < 500.0 && binBytes > 0 && binBytes < textBytes;

		const bool passed = memRoundTripOk && fileRoundTripOk && corruptRejected && largeEqualOk && perfBudgetOk;

		reportLine("Scene asset binary stats: memRoundTrip=" + std::string(memRoundTripOk ? "yes" : "no")
			+ ", fileRoundTrip=" + (fileRoundTripOk ? "yes" : "no")
			+ ", corruptRejected=" + (corruptRejected ? "yes" : "no")
			+ ", objects=" + std::to_string(kLargeObjectCount)
			+ ", largeEqual=" + (largeEqualOk ? "yes" : "no")
			+ ", textBytes=" + std::to_string(textBytes)
			+ ", binBytes=" + std::to_string(binBytes)
			+ ", textWriteMs=" + std::to_string(static_cast<int>(textWriteMs))
			+ ", textReadMs=" + std::to_string(static_cast<int>(textReadMs))
			+ ", binWriteMs=" + std::to_string(static_cast<int>(binWriteMs))
			+ ", binReadMs=" + std::to_string(static_cast<int>(binReadMs))
			+ ", perfBudget=" + (perfBudgetOk ? "yes" : "no")
			+ ", passed=" + (passed ? "yes" : "no"));
		if (!passed)
		{
			GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
		}
	}

	void reportSceneWorldMatrix()
	{
		using GLframework::Object;
		using GLframework::ObjectType;
		using GLframework::Scene;

		const auto makeTransform = [](
			float lx, float ly, float lz,
			float rx, float ry, float rz,
			float sx, float sy, float sz)
		{
			GLengine::Transform transform{};
			transform.location = { lx, ly, lz };
			transform.rotation = { rx, ry, rz };
			transform.scale = { sx, sy, sz };
			return transform;
		};

		const auto positionsMatch = [](const glm::vec3& left, const glm::vec3& right)
		{
			return nearlyEqual(left.x, right.x, 1.0e-5f)
				&& nearlyEqual(left.y, right.y, 1.0e-5f)
				&& nearlyEqual(left.z, right.z, 1.0e-5f);
		};

		// F2-7 (ADR-E020): the render mirror must receive the component's
		// absolute world matrix; the comparison tolerance is the documented 1e-5.
		const auto matricesMatch = [](const glm::mat4& left, const glm::mat4& right)
		{
			for (int column = 0; column < 4; ++column)
			{
				for (int row = 0; row < 4; ++row)
				{
					if (!nearlyEqual(left[column][row], right[column][row], 1.0e-5f))
					{
						return false;
					}
				}
			}
			return true;
		};

		bool emptyParentOk = false;
		bool nestedChainOk = false;
		bool rotatedParentOk = false;
		bool nonUniformScaleOk = false;
		bool shearPreservedOk = false;
		bool mirrorMatchesWorld = false;

		GLengine::World world("Scene World Matrix Probe");
		GLengine::Level* level = world.getPersistentLevel();
		if (level != nullptr)
		{
			const auto spawnLegacyObject = [level](
				const char* name,
				const GLengine::Transform& transform) -> GLengine::SceneComponent*
			{
				std::shared_ptr<Object> object = std::make_shared<Object>();
				object->setType(ObjectType::Object);
				object->setName(name);
				GLengine::Actor& actor = level->spawnActor<GLengine::Actor>(name);
				GLengine::LegacyObjectComponent& component =
					actor.createComponent<GLengine::LegacyObjectComponent>(object, name);
				component.setRelativeTransform(transform);
				return &component;
			};

			const auto spawnEmptyComponent = [level](
				const char* name,
				const GLengine::Transform& transform) -> GLengine::SceneComponent*
			{
				GLengine::Actor& actor = level->spawnActor<GLengine::Actor>(name);
				GLengine::SceneComponent& component =
					actor.createComponent<GLengine::SceneComponent>(name);
				component.setRelativeTransform(transform);
				return &component;
			};

			// An empty parent (no render object) must not swallow its subtree's
			// transform: the child's absolute matrix contains it already.
			GLengine::SceneComponent* emptyRoot = spawnEmptyComponent(
				"Matrix Empty Root",
				makeTransform(10.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f));
			GLengine::SceneComponent* emptyChild = spawnLegacyObject(
				"Matrix Empty Child",
				makeTransform(1.0f, 2.0f, 3.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f));
			emptyChild->attachTo(emptyRoot);
			emptyParentOk =
				positionsMatch(emptyChild->getWorldPosition(), glm::vec3(11.0f, 2.0f, 3.0f))
				&& matricesMatch(
					emptyChild->getWorldMatrix(),
					glm::translate(glm::mat4(1.0f), glm::vec3(11.0f, 2.0f, 3.0f)));

			// Nested chain: translations accumulate parent -> child -> grandchild.
			GLengine::SceneComponent* chainRoot = spawnLegacyObject(
				"Matrix Chain Root",
				makeTransform(0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f));
			GLengine::SceneComponent* chainChild = spawnLegacyObject(
				"Matrix Chain Child",
				makeTransform(0.0f, 5.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f));
			GLengine::SceneComponent* chainGrand = spawnLegacyObject(
				"Matrix Chain Grandchild",
				makeTransform(0.0f, 0.0f, 7.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f));
			chainChild->attachTo(chainRoot);
			chainGrand->attachTo(chainChild);
			nestedChainOk =
				positionsMatch(chainRoot->getWorldPosition(), glm::vec3(0.0f, 0.0f, 0.0f))
				&& positionsMatch(chainChild->getWorldPosition(), glm::vec3(0.0f, 5.0f, 0.0f))
				&& positionsMatch(chainGrand->getWorldPosition(), glm::vec3(0.0f, 5.0f, 7.0f))
				&& matricesMatch(
					chainGrand->getWorldMatrix(),
					glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 5.0f, 7.0f)));

			// Rotated parent: the child's offset rotates with the parent.
			GLengine::SceneComponent* rotatedRoot = spawnLegacyObject(
				"Matrix Rotated Root",
				makeTransform(0.0f, 0.0f, 0.0f, 0.0f, 90.0f, 0.0f, 1.0f, 1.0f, 1.0f));
			GLengine::SceneComponent* rotatedChild = spawnLegacyObject(
				"Matrix Rotated Child",
				makeTransform(1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f));
			rotatedChild->attachTo(rotatedRoot);
			rotatedParentOk =
				positionsMatch(rotatedChild->getWorldPosition(), glm::vec3(0.0f, 0.0f, -1.0f))
				&& matricesMatch(
					rotatedChild->getWorldMatrix(),
					glm::rotate(
						glm::mat4(1.0f),
						glm::radians(90.0f),
						glm::vec3(0.0f, 1.0f, 0.0f))
						* glm::translate(glm::mat4(1.0f), glm::vec3(1.0f, 0.0f, 0.0f)));

			// Non-uniform parent scale: the child offset is scaled per axis.
			GLengine::SceneComponent* scaledRoot = spawnLegacyObject(
				"Matrix Scaled Root",
				makeTransform(0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 2.0f, 1.0f, 0.5f));
			GLengine::SceneComponent* scaledChild = spawnLegacyObject(
				"Matrix Scaled Child",
				makeTransform(1.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f));
			scaledChild->attachTo(scaledRoot);
			nonUniformScaleOk =
				positionsMatch(scaledChild->getWorldPosition(), glm::vec3(2.0f, 1.0f, 0.5f))
				&& matricesMatch(
					scaledChild->getWorldMatrix(),
					glm::scale(glm::mat4(1.0f), glm::vec3(2.0f, 1.0f, 0.5f))
						* glm::translate(glm::mat4(1.0f), glm::vec3(1.0f, 1.0f, 1.0f)));

			// Shear: a non-uniformly scaled parent with a rotated child yields a
			// matrix whose basis is not orthogonal. The matrix must survive
			// verbatim (no TRS re-decomposition), which the element check and the
			// negative column dot product prove.
			GLengine::SceneComponent* shearRoot = spawnLegacyObject(
				"Matrix Shear Root",
				makeTransform(0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 2.0f, 1.0f, 1.0f));
			GLengine::SceneComponent* shearChild = spawnLegacyObject(
				"Matrix Shear Child",
				makeTransform(0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 45.0f, 1.0f, 1.0f, 1.0f));
			shearChild->attachTo(shearRoot);
			const glm::mat4 shearWorld = shearChild->getWorldMatrix();
			const glm::mat3 shearBasis(shearWorld);
			const glm::mat3 shearExpected =
				glm::mat3(glm::scale(glm::mat4(1.0f), glm::vec3(2.0f, 1.0f, 1.0f))
					* glm::rotate(
						glm::mat4(1.0f),
						glm::radians(45.0f),
						glm::vec3(0.0f, 0.0f, 1.0f)));
			const float shearDot = glm::dot(
				glm::vec3(shearBasis[0]),
				glm::vec3(shearBasis[1]));
			shearPreservedOk =
				nearlyEqual(shearBasis[0][0], 1.4142135f, 1.0e-5f)
				&& nearlyEqual(shearBasis[0][1], 0.70710678f, 1.0e-5f)
				&& nearlyEqual(shearBasis[1][0], -1.4142135f, 1.0e-5f)
				&& nearlyEqual(shearBasis[1][1], 0.70710678f, 1.0e-5f)
				&& nearlyEqual(shearDot, -1.5f, 1.0e-5f)
				&& matricesMatch(shearWorld, glm::mat4(shearExpected))
				&& matricesMatch(
					shearChild->getWorldMatrix(),
					glm::scale(glm::mat4(1.0f), glm::vec3(2.0f, 1.0f, 1.0f))
						* glm::rotate(
							glm::mat4(1.0f),
							glm::radians(45.0f),
							glm::vec3(0.0f, 0.0f, 1.0f)));

			// Mirror check: every render object built from the engine hierarchy
			// must equal the component's matrix element by element.
			std::shared_ptr<Scene> scene = std::make_shared<Scene>();
			const GL_SCENE::WorldSceneBuildStats stats =
				GL_SCENE::WorldSceneBuilder::build(world, scene);
			bool statsOk = stats.visitedActors == 11
				&& stats.sceneObjects == 10
				&& stats.rootObjects == 5
				&& stats.attachedObjects == 5
				&& stats.cameraObjects == 0;
			if (statsOk)
			{
				int comparedObjects = 0;
				bool matricesEqual = true;
				const auto walk = [&](auto&& self, const GLengine::SceneComponent& component)
					-> void
				{
					if (const auto* legacyObject =
						dynamic_cast<const GLengine::LegacyObjectComponent*>(&component))
					{
						const std::shared_ptr<Object> object = legacyObject->getObject();
						if (object)
						{
							++comparedObjects;
							if (!matricesMatch(object->getModelMatrix(), component.getWorldMatrix()))
							{
								matricesEqual = false;
							}
						}
					}
					for (const GLengine::SceneComponent* child : component.getChildren())
					{
						if (child != nullptr)
						{
							self(self, *child);
						}
					}
				};
				for (const std::unique_ptr<GLengine::Actor>& actor : level->getActors())
				{
					if (actor && actor->getRootComponent() != nullptr
						&& actor->getRootComponent()->getParent() == nullptr)
					{
						walk(walk, *actor->getRootComponent());
					}
				}
				mirrorMatchesWorld = matricesEqual && comparedObjects == 10;
			}
		}

		const bool passed = emptyParentOk
			&& nestedChainOk
			&& rotatedParentOk
			&& nonUniformScaleOk
			&& shearPreservedOk
			&& mirrorMatchesWorld;
		reportLine("Scene world matrix stats: emptyParent=" + yesNo(emptyParentOk)
			+ ", nestedChain=" + yesNo(nestedChainOk)
			+ ", rotatedParent=" + yesNo(rotatedParentOk)
			+ ", nonUniformScale=" + yesNo(nonUniformScaleOk)
			+ ", shearPreserved=" + yesNo(shearPreservedOk)
			+ ", mirrorMatchesWorld=" + yesNo(mirrorMatchesWorld)
			+ ", passed=" + yesNo(passed));
		if (!passed)
		{
			GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
		}
	}

	// FIX-3 (edit/selection-design.md §6 "高亮绘制与性能"): CPU pick latency
	// benchmark in the Debug|x64 / MSVC / C++20 configuration.
	//
	// Dataset: 50 ordinary meshes plus 1200 visible instances (a single
	// InstancedMesh with every instance inside the frustum), fixed camera and
	// fixed PRNG seed. 100 warm-up queries, then 1000 recorded queries
	// (500 hits / 500 empty points). The recorded latency wraps the whole
	// `pickSceneAt` call (coordinate conversion, candidate walk, ray/AABB,
	// nearest sort and key mapping). Gates: warm-cache p95 <= 2 ms, all hit
	// queries hit, all miss queries miss, candidate count equals 1250.
	// A second, densely overlapping layout (all objects and instances clustered
	// near the view centre) is measured and reported without a gate.
	void reportEditorPickPerf(GLframework::AppRuntimeContext& context)
	{
		using GL_EDITOR::EditorPickCandidate;
		using GL_EDITOR::EditorPickClickOutcome;
		using GL_EDITOR::EditorRect;
		using GL_EDITOR::PickFrame;
		using GL_EDITOR::ResolveStatus;

		constexpr int kObjectCount = 50;
		constexpr int kInstanceCount = 1200;
		constexpr int kRecordedQueries = 1000;
		constexpr int kWarmupQueries = 100;
		constexpr int kDenseRecordedQueries = 300;
		constexpr int kContentWidth = 1280;
		constexpr int kContentHeight = 720;
		constexpr double kBudgetP95Microseconds = 2000.0;
		constexpr std::uint64_t kSeed = 0x9E3779B97F4A7C15ull;

		struct Region
		{
			double x0{ 0.0 };
			double y0{ 0.0 };
			double x1{ 0.0 };
			double y1{ 0.0 };
		};
		const Region wholeScreen{ 0.0, 0.0, static_cast<double>(kContentWidth), static_cast<double>(kContentHeight) };

		struct Measurement
		{
			std::uint32_t candidates{ 0 };
			std::uint32_t tested{ 0 };
			std::uint32_t culled{ 0 };
			std::uint32_t visibleInstances{ 0 };
			int hitQueries{ 0 };
			int missQueries{ 0 };
			int recorded{ 0 };
			double p50Us{ 0.0 };
			double p95Us{ 0.0 };
			double p99Us{ 0.0 };
			double avgUs{ 0.0 };
			double maxUs{ 0.0 };
			double coldUs{ 0.0 };
			double boundsPrewarmUs{ 0.0 };
			bool hitAllHit{ false };
			bool missAllMiss{ false };
		};

		// Template geometry/material borrowed from the prepared scene so the
		// benchmark never has to invent a material that the renderer rejects.
		std::shared_ptr<GLframework::Geometry> templateGeometry;
		std::shared_ptr<GLframework::Material> templateMaterial;
		const auto findTemplate = [&](const auto& self, const std::shared_ptr<GLframework::Object>& object) -> void
		{
			if (!object || templateGeometry)
			{
				return;
			}
			if (object->getType() == GLframework::ObjectType::Mesh
				|| object->getType() == GLframework::ObjectType::InstancedMesh)
			{
				auto mesh = std::static_pointer_cast<GLframework::Mesh>(object);
				if (mesh->getGeometry() && mesh->getGeometry()->getShader() && mesh->getMaterial())
				{
					templateGeometry = mesh->getGeometry();
					templateMaterial = mesh->getMaterial();
					return;
				}
			}
			for (const auto& child : object->getChildren())
			{
				self(self, child);
			}
		};
		if (context.renderResources.sceneOffScreen())
		{
			findTemplate(findTemplate, context.renderResources.sceneOffScreen());
		}
		if (!templateGeometry || !templateMaterial)
		{
			reportLine("Editor pick perf stats: templateReady=no, passed=no");
			GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
			return;
		}

		const auto objectGeometry = GLframework::Geometry::createBox(templateGeometry->getShader(), 1.0f, 1.0f, 1.0f);
		const auto instanceGeometry = GLframework::Geometry::createBox(templateGeometry->getShader(), 1.0f, 1.0f, 1.0f);
		if (!objectGeometry || !instanceGeometry)
		{
			reportLine("Editor pick perf stats: geometryReady=no, passed=no");
			GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
			return;
		}

		// Fixed camera looking at the origin from z = +14 (fov 60, 16:9).
		PickFrame frame;
		frame.valid = true;
		frame.frameId = 1;
		frame.documentGeneration = 7;
		frame.contentWidth = kContentWidth;
		frame.contentHeight = kContentHeight;
		frame.dpiScale = 1.0f;
		frame.contentRect = EditorRect{ 0.0, 0.0, static_cast<double>(kContentWidth), static_cast<double>(kContentHeight) };
		frame.contentKey = "editor-scene";
		const glm::mat4 viewMatrix = glm::lookAt(
			glm::vec3(0.0f, 1.5f, 14.0f),
			glm::vec3(0.0f, 0.0f, 0.0f),
			glm::vec3(0.0f, 1.0f, 0.0f));
		const glm::mat4 projectionMatrix = glm::perspective(
			glm::radians(60.0f),
			static_cast<float>(kContentWidth) / static_cast<float>(kContentHeight),
			0.1f,
			200.0f);
		for (int row = 0; row < 4; ++row)
		{
			for (int column = 0; column < 4; ++column)
			{
				frame.viewMatrix[row * 4 + column] = viewMatrix[column][row];
				frame.projectionMatrix[row * 4 + column] = projectionMatrix[column][row];
			}
		}
		const glm::mat4 viewProjection = projectionMatrix * viewMatrix;

		struct Scenario
		{
			std::shared_ptr<GLframework::Scene> scene{};
			std::uint32_t visibleInstances{ 0 };
		};

		const auto buildScenario = [&](bool dense) -> Scenario
		{
			Scenario scenario;
			scenario.scene = std::make_shared<GLframework::Scene>();
			std::uint64_t rng = kSeed;
			const auto next01 = [&rng]()
			{
				rng = rng * 6364136223846793005ull + 1442695040888963407ull;
				return static_cast<float>((rng >> 33) & 0xFFFFFFu) / static_cast<float>(0x1000000u);
			};
			for (int index = 0; index < kObjectCount; ++index)
			{
				auto mesh = std::make_shared<GLframework::Mesh>(objectGeometry, templateMaterial);
				if (dense)
				{
					mesh->setPosition(glm::vec3((next01() - 0.5f) * 0.6f, (next01() - 0.5f) * 0.6f, -1.0f - next01() * 1.5f));
				}
				else
				{
					const int column = index % 10;
					const int row = index / 10;
					mesh->setPosition(glm::vec3(
						(static_cast<float>(column) - 4.5f) * 1.6f,
						(static_cast<float>(row) - 2.0f) * 1.5f + 0.5f,
						-1.0f));
				}
				mesh->setScale(glm::vec3(0.9f));
				mesh->setSerialId(GLframework::Object::allocateSerialId());
				scenario.scene->addChild(mesh);
			}
			std::vector<glm::mat4> matrices;
			matrices.reserve(static_cast<std::size_t>(kInstanceCount));
			for (int index = 0; index < kInstanceCount; ++index)
			{
				glm::vec3 position;
				float scale = 0.25f;
				if (dense)
				{
					position = glm::vec3((next01() - 0.5f) * 0.5f, (next01() - 0.5f) * 0.5f, -2.5f - next01() * 2.0f);
					scale = 0.3f;
				}
				else
				{
					const int column = index % 40;
					const int row = index / 40;
					position = glm::vec3(
						(static_cast<float>(column) - 19.5f) * 0.28f,
						(static_cast<float>(row) - 14.5f) * 0.28f + 0.5f,
						-3.0f - static_cast<float>((index * 13) % 5) * 0.05f);
				}
				matrices.push_back(glm::translate(glm::mat4(1.0f), position) * glm::scale(glm::mat4(1.0f), glm::vec3(scale)));
			}
			auto host = std::make_shared<GLframework::InstancedMesh>(instanceGeometry, templateMaterial, static_cast<unsigned int>(kInstanceCount));
			host->setSerialId(GLframework::Object::allocateSerialId());
			host->setInstanceSet(matrices);
			scenario.scene->addChild(host);
			scenario.visibleInstances = static_cast<std::uint32_t>(host->getVisibleInstanceIndices().size());
			return scenario;
		};

		const auto percentile = [](const std::vector<double>& sorted, double fraction) -> double
		{
			if (sorted.empty())
			{
				return 0.0;
			}
			std::size_t index = static_cast<std::size_t>(std::ceil(fraction * static_cast<double>(sorted.size())));
			if (index == 0)
			{
				return sorted.front();
			}
			return sorted[std::min(index - 1, sorted.size() - 1)];
		};

		const auto measure = [&](Scenario& scenario, const Region& hitRegion, int recorded, Measurement& out) -> bool
		{
			out = Measurement{};
			out.recorded = recorded;
			out.visibleInstances = scenario.visibleInstances;
			const int halfHits = recorded / 2;
			const int halfMisses = recorded - halfHits;
			std::uint64_t rng = kSeed ^ 0x5DEECE66Dull;
			const auto nextU32 = [&rng]()
			{
				rng = rng * 6364136223846793005ull + 1442695040888963407ull;
				return static_cast<std::uint32_t>(rng >> 32);
			};
			std::vector<std::pair<double, double>> hitPoints;
			std::vector<std::pair<double, double>> missPoints;
			hitPoints.reserve(static_cast<std::size_t>(halfHits));
			missPoints.reserve(static_cast<std::size_t>(halfMisses));
			bool coldCaptured = false;
			const int kMaxHitAttempts = 30000;
			const int kMaxMissAttempts = 20000;
			int hitAttempts = 0;
			int missAttempts = 0;
			while (static_cast<int>(hitPoints.size()) < halfHits && hitAttempts < kMaxHitAttempts)
			{
				++hitAttempts;
				const double x = hitRegion.x0 + (hitRegion.x1 - hitRegion.x0) * static_cast<double>(nextU32() % 100000u) / 100000.0;
				const double y = hitRegion.y0 + (hitRegion.y1 - hitRegion.y0) * static_cast<double>(nextU32() % 100000u) / 100000.0;
				const auto started = std::chrono::steady_clock::now();
				const EditorPickClickOutcome outcome = GL_EDITOR::pickSceneAt(frame, x, y, scenario.scene);
				const double elapsed = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - started).count();
				if (!coldCaptured)
				{
					out.coldUs = elapsed;
					coldCaptured = true;
				}
				if (outcome.result.status == ResolveStatus::Hit)
				{
					hitPoints.emplace_back(x, y);
				}
			}
			while (static_cast<int>(missPoints.size()) < halfMisses && missAttempts < kMaxMissAttempts)
			{
				++missAttempts;
				const double x = static_cast<double>(nextU32() % static_cast<std::uint32_t>(kContentWidth));
				const double y = static_cast<double>(nextU32() % static_cast<std::uint32_t>(kContentHeight));
				const auto started = std::chrono::steady_clock::now();
				const EditorPickClickOutcome outcome = GL_EDITOR::pickSceneAt(frame, x, y, scenario.scene);
				const double elapsed = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - started).count();
				if (!coldCaptured)
				{
					out.coldUs = elapsed;
					coldCaptured = true;
				}
				if (outcome.result.status == ResolveStatus::Miss)
				{
					missPoints.emplace_back(x, y);
				}
			}
			if (static_cast<int>(hitPoints.size()) < halfHits || static_cast<int>(missPoints.size()) < halfMisses)
			{
				return false;
			}

			// Warm-up: alternate hit and empty points, excluded from statistics.
			for (int index = 0; index < kWarmupQueries; ++index)
			{
				const bool wantHit = (index % 2) == 0;
				const auto& point = wantHit
					? hitPoints[static_cast<std::size_t>(index / 2) % hitPoints.size()]
					: missPoints[static_cast<std::size_t>(index / 2) % missPoints.size()];
				(void)GL_EDITOR::pickSceneAt(frame, point.first, point.second, scenario.scene);
			}

			std::vector<double> samples;
			samples.reserve(static_cast<std::size_t>(recorded));
			bool allHit = true;
			bool allMiss = true;
			bool capturedCounts = false;
			for (int index = 0; index < recorded; ++index)
			{
				const bool wantHit = (index % 2) == 0;
				const auto& point = wantHit
					? hitPoints[static_cast<std::size_t>(index / 2) % hitPoints.size()]
					: missPoints[static_cast<std::size_t>(index / 2) % missPoints.size()];
				const auto started = std::chrono::steady_clock::now();
				const EditorPickClickOutcome outcome = GL_EDITOR::pickSceneAt(frame, point.first, point.second, scenario.scene);
				const double elapsed = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - started).count();
				samples.push_back(elapsed);
				if (!capturedCounts)
				{
					capturedCounts = true;
					out.candidates = outcome.result.candidateCount;
					out.tested = outcome.result.testedCount;
					out.culled = outcome.result.frustumCulledCount;
				}
				if (wantHit)
				{
					++out.hitQueries;
					if (outcome.result.status != ResolveStatus::Hit)
					{
						allHit = false;
					}
				}
				else
				{
					++out.missQueries;
					if (outcome.result.status != ResolveStatus::Miss)
					{
						allMiss = false;
					}
				}
			}
			std::sort(samples.begin(), samples.end());
			out.p50Us = percentile(samples, 0.50);
			out.p95Us = percentile(samples, 0.95);
			out.p99Us = percentile(samples, 0.99);
			double sum = 0.0;
			for (const double value : samples)
			{
				sum += value;
			}
			out.avgUs = sum / static_cast<double>(samples.size());
			out.maxUs = samples.back();
			out.hitAllHit = allHit;
			out.missAllMiss = allMiss;
			return true;
		};

		Scenario mainScenario = buildScenario(false);
		Scenario denseScenario = buildScenario(true);
		// FIX-3 / selection-design §6.4: geometry bounds are warmed at the
		// resource-ready point (here: right after the scenario is built), never
		// lazily inside the click. The prewarm cost is reported separately so
		// coldUs measures only the first pick's cache build.
		double mainBoundsPrewarmUs = 0.0;
		{
			const auto started = std::chrono::steady_clock::now();
			(void)GL_EDITOR::prewarmScenePickBounds(mainScenario.scene);
			mainBoundsPrewarmUs = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - started).count();
		}
		double denseBoundsPrewarmUs = 0.0;
		{
			const auto started = std::chrono::steady_clock::now();
			(void)GL_EDITOR::prewarmScenePickBounds(denseScenario.scene);
			denseBoundsPrewarmUs = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - started).count();
		}
		Measurement main{};
		Measurement dense{};
		main.boundsPrewarmUs = mainBoundsPrewarmUs;
		dense.boundsPrewarmUs = denseBoundsPrewarmUs;
		const bool mainOk = measure(mainScenario, wholeScreen, kRecordedQueries, main);
		// Dense layout: objects and instances overlap near the view centre; hits
		// are sampled from a small centre region, misses from the whole screen.
		const bool denseOk = measure(denseScenario, Region{ 600.0, 310.0, 680.0, 390.0 }, kDenseRecordedQueries, dense);

		// Candidate collection / index walk cost, averaged over 50 runs on the
		// warm main scenario.
		double collectUs = 0.0;
		{
			constexpr int kCollectRuns = 50;
			std::vector<EditorPickCandidate> candidates;
			std::string collectError;
			const auto started = std::chrono::steady_clock::now();
			for (int index = 0; index < kCollectRuns; ++index)
			{
				GL_EDITOR::collectScenePickCandidates(mainScenario.scene, frame.documentGeneration, candidates, &collectError);
			}
			collectUs = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - started).count() / static_cast<double>(kCollectRuns);
		}

		// Overlay segment build cost (CPU half of "overlay draw"; the ImGui
		// submission half needs a UI context and is not available headless).
		double overlayUs = 0.0;
		{
			constexpr int kOverlayRuns = 100;
			std::vector<GL_EDITOR::EditorOverlayBox> boxes;
			GL_EDITOR::EditorOverlayBox box;
			box.localMin = objectGeometry->getBoundsMin();
			box.localMax = objectGeometry->getBoundsMax();
			box.worldMatrix = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.5f, -1.0f)) * glm::scale(glm::mat4(1.0f), glm::vec3(0.9f));
			box.primary = true;
			boxes.push_back(box);
			const auto started = std::chrono::steady_clock::now();
			for (int index = 0; index < kOverlayRuns; ++index)
			{
				(void)GL_EDITOR::buildSelectionOverlaySegments(viewProjection, frame.contentRect, boxes);
			}
			overlayUs = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - started).count() / static_cast<double>(kOverlayRuns);
		}

		// Snapshot build cost: copying the displayed frame's matrices is the
		// whole headless part of PickFrame capture.
		double snapshotUs = 0.0;
		{
			constexpr int kSnapshotRuns = 1000;
			PickFrame copy = frame;
			const auto started = std::chrono::steady_clock::now();
			for (int index = 0; index < kSnapshotRuns; ++index)
			{
				copy = frame;
			}
			snapshotUs = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - started).count() / static_cast<double>(kSnapshotRuns);
		}

		const auto usText = [](double value) -> std::string
		{
			return std::to_string(static_cast<long long>(std::llround(value)));
		};

		const bool mainGate = mainOk
			&& main.hitAllHit
			&& main.missAllMiss
			&& main.candidates == static_cast<std::uint32_t>(kObjectCount + kInstanceCount)
			&& main.tested > 0
			&& main.visibleInstances == static_cast<std::uint32_t>(kInstanceCount)
			&& main.p95Us <= kBudgetP95Microseconds;
		const bool passed = mainGate;

		std::string buildText =
#ifdef NDEBUG
			"Release";
#else
			"Debug";
#endif
		buildText +=
#ifdef _WIN64
			"|x64";
#else
			"|x86";
#endif
		// MSVC keeps __cplusplus at 199711 unless /Zc:__cplusplus is passed; use
		// _MSVC_LANG for the real language level of this translation unit.
#ifdef _MSVC_LANG
		const long languageLevel = _MSVC_LANG;
#else
		const long languageLevel = __cplusplus;
#endif
		buildText += "|MSVC" + std::to_string(_MSC_VER) + "|C++" + std::to_string(languageLevel / 100 % 100);

		reportLine("Editor pick perf stats: build=" + buildText
			+ ", layout=50 meshes + 1200 instances (1 InstancedMesh, all visible), treeDepth=2, cache=warm"
			+ ", objects=" + std::to_string(kObjectCount)
			+ ", instances=" + std::to_string(kInstanceCount)
			+ ", visibleInstances=" + std::to_string(main.visibleInstances)
			+ ", candidates=" + std::to_string(main.candidates)
			+ ", tested=" + std::to_string(main.tested)
			+ ", culled=" + std::to_string(main.culled)
			+ ", hitQueries=" + std::to_string(main.hitQueries)
			+ ", missQueries=" + std::to_string(main.missQueries)
			+ ", warmupQueries=" + std::to_string(kWarmupQueries)
			+ ", recordedQueries=" + std::to_string(main.recorded)
			+ ", p50Us=" + usText(main.p50Us)
			+ ", p95Us=" + usText(main.p95Us)
			+ ", p99Us=" + usText(main.p99Us)
			+ ", avgUs=" + usText(main.avgUs)
			+ ", maxUs=" + usText(main.maxUs)
			+ ", coldUs=" + usText(main.coldUs)
			+ ", boundsPrewarmUs=" + usText(main.boundsPrewarmUs)
			+ ", collectUs=" + usText(collectUs)
			+ ", snapshotUs=" + usText(snapshotUs)
			+ ", overlaySegmentUs=" + usText(overlayUs)
			+ ", denseQueries=" + std::to_string(dense.recorded)
			+ ", denseCandidates=" + std::to_string(dense.candidates)
			+ ", denseP50Us=" + usText(dense.p50Us)
			+ ", denseP95Us=" + usText(dense.p95Us)
			+ ", denseP99Us=" + usText(dense.p99Us)
			+ ", denseMaxUs=" + usText(dense.maxUs)
			+ ", denseColdUs=" + usText(dense.coldUs)
			+ ", denseBoundsPrewarmUs=" + usText(dense.boundsPrewarmUs)
			+ ", denseHitAllHit=" + yesNo(dense.hitAllHit)
			+ ", budgetP95Us=" + usText(kBudgetP95Microseconds)
			+ ", hitAllHit=" + yesNo(main.hitAllHit)
			+ ", missAllMiss=" + yesNo(main.missAllMiss)
			+ ", mainMeasured=" + yesNo(mainOk)
			+ ", denseMeasured=" + yesNo(denseOk)
			+ ", snapshotBuild=measured, queue=N/A(headless), selectionNotify=N/A(headless), overlayDraw=N/A(headless; GUI status bar measured 237-312 us in Debug), releaseToPresent=N/A(headless)"
			+ ", passed=" + yesNo(passed));
		if (!passed)
		{
			GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
		}
	}
}

namespace
{
	// F2-6 (ADR-E011 / 02-design §9.3): the render mirror must not own itself.
	// Object parents are weak observers, children own their subtrees, Scene owns
	// its roots, and engine components only observe each other. This probe keeps
	// the assertion self-contained (no renderer, no World build) so it can run on
	// any backend.
	void reportSceneOwnership()
	{
		using GLframework::Object;
		using GLframework::ObjectType;
		using GLframework::Scene;

		bool objectParentWeak = false;
		bool childOwnedByParent = false;
		bool orphanAfterParentReset = false;
		bool sceneOwnsChain = false;
		bool sceneReleaseFreesChain = false;
		bool componentHierarchyAttached = false;
		bool componentChildDestructionDetaches = false;
		bool componentCycleRejected = false;
		bool componentReparentMovesChild = false;
		bool worldReleaseFreesMirror = false;

		{
			std::shared_ptr<Object> parent = std::make_shared<Object>();
			std::shared_ptr<Object> child = std::make_shared<Object>();
			parent->addChild(child);
			const std::weak_ptr<Object> parentWeak = parent;

			// The weak parent link must not raise the parent's strong count, and
			// the parent's child list must own the child.
			objectParentWeak = parent.use_count() == 1
				&& child.use_count() == 2
				&& child->getParent() == parent;
			childOwnedByParent = parent->getChildren().size() == 1
				&& parent->getChildren().front() == child;

			parent.reset();
			orphanAfterParentReset = parentWeak.expired()
				&& child.use_count() == 1
				&& child->getParent() == nullptr;
		}

		{
			std::shared_ptr<Scene> scene = std::make_shared<Scene>();
			std::shared_ptr<Object> root = std::make_shared<Object>();
			root->setType(ObjectType::Object);
			std::shared_ptr<Object> leaf = std::make_shared<Object>();
			leaf->setType(ObjectType::Object);
			scene->addChild(root);
			root->addChild(leaf);
			const std::weak_ptr<Object> rootWeak = root;
			const std::weak_ptr<Object> leafWeak = leaf;

			sceneOwnsChain = scene.use_count() == 1
				&& root.use_count() == 2
				&& leaf.use_count() == 2
				&& root->getParent() == scene
				&& leaf->getParent() == root;

			// Drop the external handles: only the Scene owns the chain now.
			root.reset();
			leaf.reset();
			scene.reset();
			sceneReleaseFreesChain = rootWeak.expired() && leafWeak.expired();
		}

		{
			auto parentComponent = std::make_unique<GLengine::SceneComponent>("parent");
			auto childComponent = std::make_unique<GLengine::SceneComponent>("child");
			auto siblingComponent = std::make_unique<GLengine::SceneComponent>("sibling");

			childComponent->attachTo(parentComponent.get());
			componentHierarchyAttached = childComponent->getParent() == parentComponent.get()
				&& parentComponent->getChildren().size() == 1
				&& parentComponent->getChildren().front() == childComponent.get();

			childComponent->attachTo(siblingComponent.get());
			componentReparentMovesChild = parentComponent->getChildren().empty()
				&& siblingComponent->getChildren().size() == 1
				&& childComponent->getParent() == siblingComponent.get();

			// Self and descendant attachment must be rejected; the hierarchy has
			// to stay a tree even though the links are non-owning.
			childComponent->attachTo(childComponent.get());
			childComponent->attachTo(parentComponent.get());
			parentComponent->attachTo(childComponent.get());
			componentCycleRejected = childComponent->getParent() == parentComponent.get()
				&& childComponent->getChildren().empty()
				&& parentComponent->getParent() == nullptr;

			// Destroying a child detaches it from the parent's raw child list.
			childComponent.reset();
			componentChildDestructionDetaches = parentComponent->getChildren().empty();
		}

		{
			std::shared_ptr<Object> mirror = std::make_shared<Object>();
			mirror->setType(ObjectType::Object);
			const std::weak_ptr<Object> mirrorWeak = mirror;
			std::unique_ptr<GLengine::World> world =
				std::make_unique<GLengine::World>("Ownership Probe");
			GLengine::Level* level = world->getPersistentLevel();
			if (level != nullptr)
			{
				GLengine::Actor& actor = level->spawnActor<GLengine::Actor>("Ownership Actor");
				actor.createComponent<GLengine::LegacyObjectComponent>(mirror, "Mirror");
				mirror.reset();
				const bool ownedByComponentOnly = !mirrorWeak.expired();
				world.reset();
				worldReleaseFreesMirror = ownedByComponentOnly && mirrorWeak.expired();
			}
		}

		// Adapter resources are owned by their actors, with no owning back edge.
		std::weak_ptr<Camera> cameraWeak;
		std::weak_ptr<GLframework::PointLight> lightWeak;
		bool retained = false;
		{
			auto camera = std::make_shared<PerspectiveCamera>(glm::vec3(0, 0, 5));
			auto light = std::make_shared<GLframework::PointLight>();
			cameraWeak = camera;
			lightWeak = light;
			GLengine::CameraActor cameraActor(camera);
			GLengine::LightActor lightActor(light);
			camera.reset();
			light.reset();
			retained = !cameraWeak.expired() && !lightWeak.expired();
		}
		const bool adapterLifetime = retained && cameraWeak.expired() && lightWeak.expired();
		const bool passed = adapterLifetime && objectParentWeak
			&& childOwnedByParent
			&& orphanAfterParentReset
			&& sceneOwnsChain
			&& sceneReleaseFreesChain
			&& componentHierarchyAttached
			&& componentChildDestructionDetaches
			&& componentCycleRejected
			&& componentReparentMovesChild
			&& worldReleaseFreesMirror;
		reportLine("Scene ownership stats: objectParentWeak=" + yesNo(objectParentWeak)
			+ ", childOwnedByParent=" + yesNo(childOwnedByParent)
			+ ", orphanAfterParentReset=" + yesNo(orphanAfterParentReset)
			+ ", sceneOwnsChain=" + yesNo(sceneOwnsChain)
			+ ", sceneReleaseFreesChain=" + yesNo(sceneReleaseFreesChain)
			+ ", componentHierarchyAttached=" + yesNo(componentHierarchyAttached)
			+ ", componentChildDestructionDetaches=" + yesNo(componentChildDestructionDetaches)
			+ ", componentCycleRejected=" + yesNo(componentCycleRejected)
			+ ", componentReparentMovesChild=" + yesNo(componentReparentMovesChild)
			+ ", adapterLifetime=" + yesNo(adapterLifetime)
			+ ", worldReleaseFreesMirror=" + yesNo(worldReleaseFreesMirror)
			+ ", passed=" + yesNo(passed));
		if (!passed)
		{
			GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
		}
	}
}

namespace
{
	// F2-5 (ADR-E015 / 02-design 8.2): [scene.ids] keeps a per-namespace
	// high-water mark in the document, the builder writes persistentIds back
	// onto the engine objects so a save can recover every document id, and a
	// legacy v1 document that already carries [scene.ids] must migrate without
	// duplicating the section.
	void reportSceneIds()
	{
		using GLengine::Actor;
		using GLengine::Level;
		using GLengine::SceneComponent;
		using GLengine::Serialization::SceneAsset;
		using GLengine::Serialization::SceneAssetCamera;
		using GLengine::Serialization::SceneAssetLight;
		using GLengine::Serialization::SceneAssetMigration;
		using GLengine::Serialization::SceneAssetMigrationResult;
		using GLengine::Serialization::SceneAssetObject;
		using GLengine::Serialization::SceneAssetBuildStats;
		using GLengine::Serialization::SceneAssetWorldBuilder;

		const auto makeObject = [](int id, int parent, float x)
		{
			SceneAssetObject object;
			object.id = id;
			object.className = "Actor";
			object.name = "Ids Object " + std::to_string(id);
			object.parent = parent;
			object.position = GLengine::Vector3(x, 0.0f, 0.0f);
			return object;
		};

		const auto countOccurrences = [](const std::string& text, const std::string& needle)
		{
			std::size_t count = 0;
			std::size_t position = text.find(needle);
			while (position != std::string::npos)
			{
				++count;
				position = text.find(needle, position + needle.size());
			}
			return count;
		};

		const auto endswith = [](const std::string& text, const std::string& suffix)
		{
			return text.size() >= suffix.size()
				&& text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0;
		};

		SceneAsset asset;
		asset.id = "scene-ids-probe";
		asset.name = "Scene IDs Probe";
		asset.objects.push_back(makeObject(3, 0, 0.0f));
		asset.objects.push_back(makeObject(7, 3, 2.0f));

		SceneAssetLight light;
		light.id = 2;
		light.className = "PointLight";
		light.name = "Ids Light";
		light.parent = 7;
		light.position = GLengine::Vector3(0.0f, 1.0f, 0.0f);
		asset.lights.push_back(light);

		SceneAssetCamera camera;
		camera.id = 9;
		camera.className = "Camera";
		camera.name = "Ids Camera";
		camera.parent = 3;
		camera.position = GLengine::Vector3(0.0f, 1.0f, 5.0f);
		asset.cameras.push_back(camera);

		asset.hasIds = true;
		asset.ids.nextObject = 8;
		asset.ids.nextLight = 3;
		asset.ids.nextCamera = 10;
		asset.ids.unknownEntries = { { "next.material", "2" }, { "futureFlag", "1" } };

		const std::string path = (std::filesystem::temp_directory_path()
			/ "text2_scene_ids_verification.scene").string();
		std::string error;
		const bool writeOk = asset.write(path, &error);
		SceneAsset parsed;
		const bool readOk = writeOk && SceneAsset::read(path, parsed, &error);
		const std::string text = readOk ? parsed.toText() : std::string{};
		const bool idsRoundTrip = readOk && parsed == asset;
		const bool idsSectionWritten = countOccurrences(text, "[scene.ids]") == 1;
		const bool unknownIdsKeysPreserved = parsed.ids.unknownEntries.size() == 2
			&& parsed.ids.unknownEntries[0].first == "next.material"
			&& parsed.ids.unknownEntries[0].second == "2"
			&& parsed.ids.unknownEntries[1].first == "futureFlag"
			&& parsed.ids.unknownEntries[1].second == "1";

		GLengine::World world("Scene IDs Probe");
		SceneAssetBuildStats stats;
		const bool buildOk = idsRoundTrip
			&& SceneAssetWorldBuilder::build(parsed, world, &stats, &error);
		const Level* level = buildOk ? world.getPersistentLevel() : nullptr;
		const auto rootWithSuffix = [level, &endswith](const std::string& suffix) -> const SceneComponent*
		{
			if (level == nullptr)
			{
				return nullptr;
			}
			for (const auto& actor : level->getActors())
			{
				if (!actor)
				{
					continue;
				}
				SceneComponent* root = actor->getRootComponent();
				if (root != nullptr && endswith(root->getPersistentId(), suffix))
				{
					return root;
				}
			}
			return nullptr;
		};
		const SceneComponent* objectRoot3 = rootWithSuffix(":object:3");
		const SceneComponent* objectRoot7 = rootWithSuffix(":object:7");
		const SceneComponent* lightRoot = rootWithSuffix(":light:2");
		const SceneComponent* cameraRoot = rootWithSuffix(":camera:9");

		const bool parentChainOk = objectRoot3 != nullptr
			&& objectRoot7 != nullptr
			&& lightRoot != nullptr
			&& cameraRoot != nullptr
			&& objectRoot7->getParent() == objectRoot3
			&& lightRoot->getParent() == objectRoot7
			&& cameraRoot->getParent() == objectRoot3
			&& stats.actorsCreated == 4
			&& stats.componentsCreated == 4
			&& stats.roots == 1
			&& stats.parentLinks == 3;
		const bool transformOk = objectRoot7 != nullptr
			&& nearlyEqual(objectRoot7->getRelativeTransform().location.x, 2.0f, 1.0e-5f);

		const auto actorWithRootSuffix = [level, &endswith](const std::string& suffix) -> const Actor*
		{
			if (level == nullptr)
			{
				return nullptr;
			}
			for (const auto& actor : level->getActors())
			{
				if (!actor || actor->getRootComponent() == nullptr)
				{
					continue;
				}
				if (endswith(actor->getRootComponent()->getPersistentId(), suffix))
				{
					return actor.get();
				}
			}
			return nullptr;
		};
		const Actor* object3Actor = actorWithRootSuffix(":object:3");
		const bool persistentIdWriteBack = buildOk
			&& object3Actor != nullptr
			&& object3Actor->getPersistentId() == "actor:preset:scene-asset:object:3"
			&& objectRoot7 != nullptr
			&& objectRoot7->getPersistentId() == "component:preset:scene-asset:object:7"
			&& stats.idAssigned == 8
			&& stats.idRemapped == 0
			&& stats.idsNextAvailable == "object=8,light=3,camera=10";

		SceneAsset trimmed;
		trimmed.id = "scene-ids-trimmed";
		trimmed.name = "Scene IDs Trimmed";
		trimmed.objects.push_back(makeObject(3, 0, 0.0f));
		trimmed.hasIds = true;
		trimmed.ids.nextObject = 8;
		trimmed.ids.nextLight = 3;
		trimmed.ids.nextCamera = 10;
		GLengine::World trimmedWorld("Scene IDs Trimmed");
		SceneAssetBuildStats trimmedStats;
		const bool trimmedOk = SceneAssetWorldBuilder::build(trimmed, trimmedWorld, &trimmedStats, &error);
		const bool nextAvailableMonotonic = trimmedOk
			&& trimmedStats.idsNextAvailable == "object=8,light=3,camera=10"
			&& trimmedStats.actorsCreated == 1
			&& trimmedStats.idRemapped == 0
			&& trimmedStats.idAssigned == 2;

		SceneAsset derived;
		derived.id = "scene-ids-derived";
		derived.name = "Scene IDs Derived";
		derived.objects.push_back(makeObject(5, 0, 0.0f));
		GLengine::World derivedWorld("Scene IDs Derived");
		SceneAssetBuildStats derivedStats;
		const bool derivedOk = SceneAssetWorldBuilder::build(derived, derivedWorld, &derivedStats, &error);
		const bool derivedNextAvailable = derivedOk
			&& derivedStats.idsNextAvailable == "object=6,light=0,camera=0"
			&& derivedStats.idRemapped == 1;

		SceneAsset duplicate = asset;
		duplicate.objects.push_back(makeObject(7, 3, 1.0f));
		GLengine::World duplicateWorld("Scene IDs Duplicate");
		SceneAssetBuildStats duplicateStats;
		std::string duplicateError;
		const bool duplicateRejected = !SceneAssetWorldBuilder::build(
			duplicate, duplicateWorld, &duplicateStats, &duplicateError)
			&& duplicateError.find("duplicate object id 7") != std::string::npos;

		SceneAsset outOfRange = asset;
		outOfRange.ids.nextObject = 7;
		GLengine::World rangeWorld("Scene IDs Range");
		SceneAssetBuildStats rangeStats;
		std::string rangeError;
		const bool outOfRangeRejected = !SceneAssetWorldBuilder::build(
			outOfRange, rangeWorld, &rangeStats, &rangeError)
			&& rangeError.find("must be greater than the maximum live object id 7") != std::string::npos;

		std::string zeroText = asset.toText();
		const std::size_t nextObjectPosition = zeroText.find("next.object=8");
		if (nextObjectPosition != std::string::npos)
		{
			zeroText.replace(nextObjectPosition, std::string("next.object=8").size(), "next.object=0");
		}
		SceneAsset zeroAsset;
		std::string zeroError;
		const bool invalidZeroRejected = nextObjectPosition != std::string::npos
			&& !SceneAsset::fromText(zeroText, zeroAsset, &zeroError)
			&& zeroError.find("invalid next.object") != std::string::npos;

		// The v1 worker passthrough preserves any [scene.ids] section it sees, so
		// the input must carry exactly one copy. Build the v1 text from a hasIds
		// source (no ids section written) and inject the legacy section once.
		SceneAsset v1Document = asset;
		v1Document.hasIds = false;
		std::string v1Text = v1Document.toText();
		const std::size_t versionPosition = v1Text.find("version=2");
		if (versionPosition != std::string::npos)
		{
			v1Text.replace(versionPosition, std::string("version=2").size(), "version=1");
		}
		v1Text += "\n[scene.ids]\nnext.material=2\nnext.object=8\nnext.light=3\nnext.camera=10\n";
		const SceneAssetMigrationResult migration = SceneAssetMigration::migrateText(v1Text);
		SceneAsset migrated;
		std::string migrationError;
		const bool migratedParseOk = migration.ok
			&& migration.migrated
			&& SceneAsset::fromText(migration.migratedText, migrated, &migrationError);
		const std::string migratedText = migratedParseOk ? migrated.toText() : std::string{};
		const bool migrationNoDoubleWrite = migratedParseOk
			&& migrated.hasIds
			&& migrated.unknownSections.empty()
			&& countOccurrences(migratedText, "[scene.ids]") == 1
			&& migrated.ids.nextObject == 8;

		const bool passed = idsRoundTrip
			&& idsSectionWritten
			&& unknownIdsKeysPreserved
			&& parentChainOk
			&& transformOk
			&& persistentIdWriteBack
			&& nextAvailableMonotonic
			&& derivedNextAvailable
			&& duplicateRejected
			&& outOfRangeRejected
			&& invalidZeroRejected
			&& migrationNoDoubleWrite;
		reportLine("Scene ids stats: idsRoundTrip=" + yesNo(idsRoundTrip)
			+ ", idsSectionWritten=" + yesNo(idsSectionWritten)
			+ ", unknownIdsKeysPreserved=" + yesNo(unknownIdsKeysPreserved)
			+ ", parentChain=" + yesNo(parentChainOk)
			+ ", transform=" + yesNo(transformOk)
			+ ", persistentIdWriteBack=" + yesNo(persistentIdWriteBack)
			+ ", nextAvailableMonotonic=" + yesNo(nextAvailableMonotonic)
			+ ", derivedNextAvailable=" + yesNo(derivedNextAvailable)
			+ ", duplicateIdRejected=" + yesNo(duplicateRejected)
			+ ", outOfRangeRejected=" + yesNo(outOfRangeRejected)
			+ ", invalidZeroRejected=" + yesNo(invalidZeroRejected)
			+ ", migrationNoDoubleWrite=" + yesNo(migrationNoDoubleWrite)
			+ ", passed=" + yesNo(passed));
		if (!passed)
		{
			GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
		}
	}

	// F5-G: translate/rotate/scale gizmo controller, driven by synthetic pointer
	// coordinates against a real writable GLengine::World. No GL context or
	// window is required: the handle layout, hit testing, drag math and the
	// EditGesture/EditCommandStack round trip are all deterministic.
	void reportEditorGizmo()
	{
		using namespace GL_EDITOR;

		bool layoutOk = false;
		bool handleHitPriority = false;
		bool readonlyNoHandle = false;
		bool instancedNoHandle = false;
		bool emptyTargetNoHandle = false;
		bool axisTranslate = false;
		bool planeTranslate = false;
		bool rotateOk = false;
		bool scaleAxis = false;
		bool scaleUniform = false;
		bool cameraDragSuppressed = false;
		bool escapeRollsBack = false;
		bool focusLossRollsBack = false;
		bool duplicateEndRejected = false;
		bool undoOnce = false;
		bool redoRestores = false;
		bool generationInvalidates = false;
		bool staleTargetRejected = false;
		bool nestedMirror = false;

		GLengine::World world("Editor Gizmo Probe");
		GLengine::Level* level = world.getPersistentLevel();
		if (level != nullptr)
		{
			std::shared_ptr<GLframework::Object> object = std::make_shared<GLframework::Object>();
			object->setType(GLframework::ObjectType::Object);
			object->setName("Gizmo Probe Object");
			GLengine::Actor& actor = level->spawnActor<GLengine::Actor>("Gizmo Probe Actor");
			GLengine::LegacyObjectComponent& component =
				actor.createComponent<GLengine::LegacyObjectComponent>(object, "Gizmo Probe Component");

			const glm::mat4 viewMatrix = glm::lookAt(
				glm::vec3(0.0f, 4.0f, 10.0f),
				glm::vec3(0.0f),
				glm::vec3(0.0f, 1.0f, 0.0f)
			);
			const glm::mat4 projectionMatrix = glm::perspective(
				glm::radians(60.0f),
				800.0f / 600.0f,
				0.1f,
				100.0f
			);
			EditorRect contentRect{};
			contentRect.x = 0.0;
			contentRect.y = 0.0;
			contentRect.width = 800.0;
			contentRect.height = 600.0;

			EditorGizmoView view{};
			view.valid = true;
			view.documentGeneration = sharedDocumentGeneration();
			view.contentRect = contentRect;
			view.view = viewMatrix;
			view.projection = projectionMatrix;

			const auto projectWorld = [&viewMatrix, &projectionMatrix, &contentRect](
				const glm::vec3& worldPoint, glm::vec2& outScreen) -> bool
			{
				const glm::vec4 clip = projectionMatrix * viewMatrix * glm::vec4(worldPoint, 1.0f);
				if (!(clip.w > 1.0e-6f))
				{
					return false;
				}
				const glm::vec3 ndc = glm::vec3(clip) / clip.w;
				outScreen.x = static_cast<float>(contentRect.x + (ndc.x * 0.5 + 0.5) * contentRect.width);
				outScreen.y = static_cast<float>(contentRect.y + (0.5 - ndc.y * 0.5) * contentRect.height);
				return std::isfinite(outScreen.x) && std::isfinite(outScreen.y);
			};

			EditorGizmoTarget target{};
			const bool resolved = resolveEditorGizmoTarget(&world, true, object, &target);
			EditorGizmoScreenLayout layout{};
			const bool layoutValid = resolved
				&& computeEditorGizmoScreenLayout(view, target.worldPosition, &layout);
			const glm::vec2 pivot = layout.pivot;
			const glm::vec2 tipX = layout.axisTip[0];
			const glm::vec2 tipY = layout.axisTip[1];
			const glm::vec2 tipZ = layout.axisTip[2];

			layoutOk = layoutValid
				&& nearlyEqual(pivot.x, 400.0f, 1.0e-2f)
				&& nearlyEqual(pivot.y, 300.0f, 1.0e-2f)
				&& nearlyEqual(tipX.x - pivot.x, kEditorGizmoAxisLogicalPixels, 0.05f)
				&& nearlyEqual(tipX.y, pivot.y, 0.05f)
				&& tipY.y < pivot.y - 40.0f
				&& tipZ.y > pivot.y + 10.0f
				&& layout.axisWorldLength > 0.5f
				&& layout.ringRadiusWorld > 0.5f
				&& nearlyEqual(layout.pixelsPerWorldUnit * layout.axisWorldLength, kEditorGizmoAxisLogicalPixels, 1.0e-2f);

			EditCommandStack stack;
			EditorGizmoController controller(stack);
			const auto resetTarget = [&]()
			{
				component.setRelativeTransform(GLengine::Transform{});
				stack.clear();
				resolveEditorGizmoTarget(&world, true, object, &target);
			};
			const auto readBack = [&](EditorGizmoTarget& fresh) -> bool
			{
				return resolveEditorGizmoTarget(&world, true, object, &fresh);
			};

			const glm::vec2 planeCenterXY = pivot
				+ ((tipX - pivot) + (tipY - pivot)) * 0.43f;
			const float ringRadius = layout.ringRadiusWorld;
			const glm::vec3 ringPointZ(
				std::cos(glm::radians(45.0f)) * ringRadius,
				std::sin(glm::radians(45.0f)) * ringRadius,
				0.0f
			);
			glm::vec2 ringScreenZ(0.0f);
			const bool ringProjected = projectWorld(ringPointZ, ringScreenZ);

			const EditorGizmoHit hitX = pickEditorGizmoHandle(
				view, EditorGizmoMode::Translate, target.worldPosition, tipX.x, tipX.y);
			const EditorGizmoHit hitXY = pickEditorGizmoHandle(
				view, EditorGizmoMode::Translate, target.worldPosition, planeCenterXY.x, planeCenterXY.y);
			const EditorGizmoHit hitRing = pickEditorGizmoHandle(
				view, EditorGizmoMode::Rotate, target.worldPosition, ringScreenZ.x, ringScreenZ.y);
			const EditorGizmoHit hitCenter = pickEditorGizmoHandle(
				view, EditorGizmoMode::Scale, target.worldPosition, pivot.x, pivot.y);
			const EditorGizmoHit hitFar = pickEditorGizmoHandle(
				view, EditorGizmoMode::Translate, target.worldPosition, 30.0f, 30.0f);
			const EditorGizmoHit hitZero = pickEditorGizmoHandle(
				view, EditorGizmoMode::Translate, target.worldPosition, 20.0f, 20.0f);

			handleHitPriority = layoutOk
				&& hitX.handle == EditorGizmoHandle::TranslateX
				&& hitXY.handle == EditorGizmoHandle::TranslateXY
				&& ringProjected && hitRing.handle == EditorGizmoHandle::RotateZ
				&& hitCenter.handle == EditorGizmoHandle::ScaleUniform
				&& !hitFar.hit()
				&& !hitZero.hit();

			// Read-only mirror: the gate rejects both hit testing and drag start.
			EditorGizmoTarget readonlyTarget{};
			const bool readonlyResolved = resolveEditorGizmoTarget(&world, false, object, &readonlyTarget);
			std::string readonlyError;
			const bool readonlyBegan = controller.beginDrag(
				view, readonlyTarget, EditorGizmoHandle::TranslateX, tipX.x, tipX.y, &readonlyError);
			const EditorGizmoHit readonlyHit = controller.hitTest(view, readonlyTarget, tipX.x, tipX.y);
			readonlyNoHandle = readonlyResolved && !readonlyTarget.writable && !readonlyBegan
				&& readonlyError == "target-readonly" && !readonlyHit.hit();

			// Instanced meshes (real GPU instances) are never gizmo targets.
			std::shared_ptr<GLframework::Object> instancedObject = std::make_shared<GLframework::Object>();
			instancedObject->setType(GLframework::ObjectType::InstancedMesh);
			instancedObject->setName("Gizmo Probe Instanced");
			GLengine::Actor& instancedActor = level->spawnActor<GLengine::Actor>("Gizmo Probe Instanced Actor");
			instancedActor.createComponent<GLengine::LegacyObjectComponent>(instancedObject, "Gizmo Probe Instanced Component");
			EditorGizmoTarget instancedTarget{};
			const bool instancedResolved = resolveEditorGizmoTarget(&world, true, instancedObject, &instancedTarget);
			const EditorGizmoHit instancedHit = controller.hitTest(view, instancedTarget, tipX.x, tipX.y);
			instancedNoHandle = instancedResolved && !instancedTarget.writable && !instancedHit.hit();

			// No selection / no target: hit testing and drag start both refuse.
			EditorGizmoTarget emptyTarget{};
			const EditorGizmoHit emptyHit = controller.hitTest(view, emptyTarget, pivot.x, pivot.y);
			std::string emptyError;
			const bool emptyBegan = controller.beginDrag(
				view, emptyTarget, EditorGizmoHandle::TranslateX, tipX.x, tipX.y, &emptyError);
			emptyTargetNoHandle = !emptyHit.hit() && !emptyBegan && emptyError == "target-readonly";

			// Translate along X: dragging half the projected axis length moves
			// the object half the axis' world length, along world X only.
			{
				resetTarget();
				const std::size_t depthBefore = stack.getDepth();
				const glm::vec2 release = tipX + (tipX - pivot) * 0.5f;
				std::string error;
				const bool began = controller.beginDrag(
					view, target, EditorGizmoHandle::TranslateX, tipX.x, tipX.y, &error);
				const EditorGizmoDragResult moved = controller.updateDrag(release.x, release.y);
				EditorGizmoTarget fresh{};
				const float expectedX = 0.5f * layout.axisWorldLength;
				const glm::vec3 expectedDelta(expectedX, 0.0f, 0.0f);
				const bool previewOk = began && moved.ok && readBack(fresh) && controller.active()
					&& glm::length(fresh.relativeLocation - expectedDelta) < 1.0e-3f
					&& glm::length(fresh.worldPosition - expectedDelta) < 1.0e-3f
					&& glm::length(controller.lastWorldDelta() - expectedDelta) < 1.0e-3f;
				const EditorGizmoDragResult ended = controller.endDrag();
				const bool committed = ended.ok && ended.changed && stack.getDepth() == depthBefore + 1;
				const bool undone = stack.undo() && readBack(fresh)
					&& glm::length(fresh.relativeLocation) < 1.0e-4f
					&& glm::length(fresh.worldPosition) < 1.0e-4f;
				axisTranslate = previewOk && committed && undone;
			}

			// Translate on the XY plane: the drag follows the cursor on the
			// plane through the object, with no Z component.
			{
				resetTarget();
				const std::size_t depthBefore = stack.getDepth();
				const glm::vec2 release = planeCenterXY + glm::vec2(30.0f, 20.0f);
				std::string error;
				const bool began = controller.beginDrag(
					view, target, EditorGizmoHandle::TranslateXY, planeCenterXY.x, planeCenterXY.y, &error);
				const EditorGizmoDragResult moved = controller.updateDrag(release.x, release.y);
				EditorGizmoTarget fresh{};
				const bool refreshed = readBack(fresh);
				const glm::vec3 delta = fresh.relativeLocation;
				const float worldPerPixel = 1.0f / layout.pixelsPerWorldUnit;
				const bool previewOk = began && moved.ok && refreshed
					&& std::fabs(delta.z) < 1.0e-4f
					&& delta.x > 0.0f && delta.y < 0.0f
					&& std::fabs(delta.x - 30.0f * worldPerPixel) < 0.12f
					&& std::fabs(delta.y + 20.0f * worldPerPixel) < 0.12f
					&& glm::length(fresh.worldPosition - delta) < 1.0e-3f
					&& glm::length(controller.lastWorldDelta() - delta) < 1.0e-3f;
				const EditorGizmoDragResult ended = controller.endDrag();
				const bool committed = ended.ok && ended.changed && stack.getDepth() == depthBefore + 1;
				const bool undone = stack.undo() && stack.getDepth() == depthBefore;
				planeTranslate = previewOk && committed && undone;
			}

			// Rotate around world Z: a +90 degree screen sweep is a -90 degree
			// world rotation (camera in front, +Z axis pointing at the viewer).
			controller.setMode(EditorGizmoMode::Rotate);
			{
				resetTarget();
				const std::size_t depthBefore = stack.getDepth();
				const glm::vec2 rel = ringScreenZ - pivot;
				const glm::vec2 release = pivot + glm::vec2(-rel.y, rel.x);
				std::string error;
				const bool began = controller.beginDrag(
					view, target, EditorGizmoHandle::RotateZ, ringScreenZ.x, ringScreenZ.y, &error);
				const EditorGizmoDragResult moved = controller.updateDrag(release.x, release.y);
				EditorGizmoTarget fresh{};
				const bool previewOk = began && moved.ok && ringProjected && readBack(fresh)
					&& std::fabs(fresh.relativeRotation.z + 90.0f) < 0.05f
					&& std::fabs(fresh.relativeRotation.x) < 1.0e-3f
					&& std::fabs(fresh.relativeRotation.y) < 1.0e-3f
					&& std::fabs(object->getModelMatrix()[0][0]) < 0.05f
					&& std::fabs(object->getModelMatrix()[0][1] + 1.0f) < 0.05f
					&& std::fabs(object->getModelMatrix()[1][0] - 1.0f) < 0.05f
					&& std::fabs(object->getModelMatrix()[1][1]) < 0.05f;
				const EditorGizmoDragResult ended = controller.endDrag();
				const bool committed = ended.ok && ended.changed && stack.getDepth() == depthBefore + 1;
				const bool undone = stack.undo() && readBack(fresh)
					&& std::fabs(fresh.relativeRotation.z) < 1.0e-3f;
				rotateOk = previewOk && committed && undone;
			}

			// Scale along X: half the projected axis doubles half of it -> 1.5.
			controller.setMode(EditorGizmoMode::Scale);
			{
				resetTarget();
				const std::size_t depthBefore = stack.getDepth();
				const glm::vec2 release = tipX + (tipX - pivot) * 0.5f;
				std::string error;
				const bool began = controller.beginDrag(
					view, target, EditorGizmoHandle::ScaleX, tipX.x, tipX.y, &error);
				const EditorGizmoDragResult moved = controller.updateDrag(release.x, release.y);
				EditorGizmoTarget fresh{};
				const bool previewOk = began && moved.ok && readBack(fresh)
					&& std::fabs(fresh.relativeScale.x - 1.5f) < 1.0e-3f
					&& std::fabs(fresh.relativeScale.y - 1.0f) < 1.0e-3f
					&& std::fabs(fresh.relativeScale.z - 1.0f) < 1.0e-3f;
				const EditorGizmoDragResult ended = controller.endDrag();
				const bool committed = ended.ok && ended.changed && stack.getDepth() == depthBefore + 1;
				const bool undone = stack.undo() && readBack(fresh)
					&& std::fabs(fresh.relativeScale.x - 1.0f) < 1.0e-3f;
				scaleAxis = previewOk && committed && undone;
			}

			// Uniform scale: dragging 42 logical pixels up from the centre is
			// half of the 84 pixel axis length -> factor 1.5 on every axis.
			{
				resetTarget();
				const std::size_t depthBefore = stack.getDepth();
				std::string error;
				const bool began = controller.beginDrag(
					view, target, EditorGizmoHandle::ScaleUniform, pivot.x, pivot.y, &error);
				const EditorGizmoDragResult moved = controller.updateDrag(pivot.x, pivot.y - 42.0f);
				EditorGizmoTarget fresh{};
				const bool previewOk = began && moved.ok && readBack(fresh)
					&& std::fabs(fresh.relativeScale.x - 1.5f) < 1.0e-3f
					&& std::fabs(fresh.relativeScale.y - 1.5f) < 1.0e-3f
					&& std::fabs(fresh.relativeScale.z - 1.5f) < 1.0e-3f;
				const EditorGizmoDragResult ended = controller.endDrag();
				const bool committed = ended.ok && ended.changed && stack.getDepth() == depthBefore + 1;
				const bool undone = stack.undo() && readBack(fresh)
					&& std::fabs(fresh.relativeScale.x - 1.0f) < 1.0e-3f;
				scaleUniform = previewOk && committed && undone;
			}

			// Many preview frames, one command: one undo restores the start and
			// one redo restores the final value.
			controller.setMode(EditorGizmoMode::Translate);
			{
				resetTarget();
				const std::size_t depthBefore = stack.getDepth();
				const glm::vec2 deltaPx = (tipX - pivot) * 0.5f;
				std::string error;
				bool movedAll = controller.beginDrag(
					view, target, EditorGizmoHandle::TranslateX, tipX.x, tipX.y, &error);
				for (int step = 1; step <= 6; ++step)
				{
					const float t = static_cast<float>(step) / 6.0f;
					movedAll = movedAll && controller.updateDrag(tipX.x + deltaPx.x * t, tipX.y + deltaPx.y * t).ok;
				}
				const EditorGizmoDragResult ended = controller.endDrag();
				const bool singleCommand = movedAll && ended.ok && ended.changed
					&& stack.getDepth() == depthBefore + 1;
				const float expectedX = 0.5f * layout.axisWorldLength;
				EditorGizmoTarget fresh{};
				const bool undone = stack.undo() && stack.getDepth() == depthBefore
					&& readBack(fresh) && std::fabs(fresh.relativeLocation.x) < 1.0e-4f;
				const bool redone = stack.redo() && stack.getDepth() == depthBefore + 1
					&& readBack(fresh) && std::fabs(fresh.relativeLocation.x - expectedX) < 1.0e-3f;
				undoOnce = singleCommand && undone;
				redoRestores = redone;
				stack.undo();
			}

			// Escape: the preview is rolled back, no command is pushed.
			{
				resetTarget();
				const std::size_t depthBefore = stack.getDepth();
				std::string error;
				const bool began = controller.beginDrag(
					view, target, EditorGizmoHandle::TranslateX, tipX.x, tipX.y, &error);
				const EditorGizmoDragResult moved = controller.updateDrag(tipX.x + 24.0f, tipX.y);
				EditorGizmoTarget fresh{};
				const bool previewMoved = moved.ok && readBack(fresh) && fresh.relativeLocation.x > 0.1f;
				const bool cancelled = controller.cancelDrag("escape");
				const bool rolledBack = readBack(fresh)
					&& glm::length(fresh.relativeLocation) < 1.0e-4f
					&& glm::length(fresh.worldPosition) < 1.0e-4f;
				escapeRollsBack = began && previewMoved && cancelled && rolledBack
					&& !controller.active() && stack.getDepth() == depthBefore
					&& controller.lastCancelReason() == "escape";
			}

			// Focus loss: same rollback contract with the focus-loss reason.
			{
				resetTarget();
				const std::size_t depthBefore = stack.getDepth();
				std::string error;
				const bool began = controller.beginDrag(
					view, target, EditorGizmoHandle::TranslateX, tipX.x, tipX.y, &error);
				const EditorGizmoDragResult moved = controller.updateDrag(tipX.x + 24.0f, tipX.y);
				EditorGizmoTarget fresh{};
				const bool previewMoved = moved.ok && readBack(fresh) && fresh.relativeLocation.x > 0.1f;
				const bool cancelled = controller.cancelDrag("window-focus-lost");
				const bool rolledBack = readBack(fresh)
					&& glm::length(fresh.relativeLocation) < 1.0e-4f;
				focusLossRollsBack = began && previewMoved && cancelled && rolledBack
					&& !controller.active() && stack.getDepth() == depthBefore
					&& controller.lastCancelReason() == "window-focus-lost";
			}

			// Duplicate end / update after end: rejected without a second push.
			{
				resetTarget();
				const std::size_t depthBefore = stack.getDepth();
				std::string error;
				const bool began = controller.beginDrag(
					view, target, EditorGizmoHandle::TranslateX, tipX.x, tipX.y, &error);
				const EditorGizmoDragResult moved = controller.updateDrag(tipX.x + 24.0f, tipX.y);
				const EditorGizmoDragResult firstEnd = controller.endDrag();
				const EditorGizmoDragResult secondEnd = controller.endDrag();
				const EditorGizmoDragResult lateUpdate = controller.updateDrag(tipX.x + 30.0f, tipX.y);
				duplicateEndRejected = began && moved.ok && firstEnd.ok && firstEnd.changed
					&& !secondEnd.ok && secondEnd.reason == "no-active-drag"
					&& !lateUpdate.ok && lateUpdate.reason == "no-active-drag"
					&& stack.getDepth() == depthBefore + 1 && !controller.active();
				stack.undo();
			}

			// Document generation change: cancel + rollback, no command pushed.
			{
				resetTarget();
				const std::uint64_t generation = view.documentGeneration;
				const std::size_t depthBefore = stack.getDepth();
				std::string error;
				const bool began = controller.beginDrag(
					view, target, EditorGizmoHandle::TranslateX, tipX.x, tipX.y, &error);
				const EditorGizmoDragResult moved = controller.updateDrag(tipX.x + 24.0f, tipX.y);
				EditorGizmoTarget fresh{};
				const bool previewMoved = moved.ok && readBack(fresh) && fresh.relativeLocation.x > 0.1f;
				const bool invalidated = controller.onDocumentGeneration(generation + 1);
				const bool rolledBack = readBack(fresh)
					&& glm::length(fresh.relativeLocation) < 1.0e-4f;
				generationInvalidates = began && previewMoved && invalidated && rolledBack
					&& !controller.active() && stack.getDepth() == depthBefore
					&& controller.lastCancelReason() == "document-generation-changed";
			}

			// A stale view generation can never start a drag.
			{
				resetTarget();
				EditorGizmoView staleView = view;
				staleView.documentGeneration = view.documentGeneration + 1;
				std::string error;
				const bool began = controller.beginDrag(
					staleView, target, EditorGizmoHandle::TranslateX, tipX.x, tipX.y, &error);
				staleTargetRejected = !began && error == "stale-target" && !controller.active();
			}

			// Nested under a parent component without a render mirror: the mirror
			// object stays at the scene root with a world override (builder
			// behaviour), so the gizmo write must keep the absolute world
			// transform instead of collapsing to the relative TRS.
			{
				resetTarget();
				const std::size_t depthBefore = stack.getDepth();
				GLengine::Actor& parentActor = level->spawnActor<GLengine::Actor>("Gizmo Probe Nested Parent");
				GLengine::SceneComponent& parentComponent =
					parentActor.createComponent<GLengine::SceneComponent>("Gizmo Probe Nested Parent Component");
				GLengine::Transform parentTransform{};
				parentTransform.location = GLengine::Vector3{ 10.0f, 0.0f, 0.0f };
				parentComponent.setRelativeTransform(parentTransform);

				std::shared_ptr<GLframework::Object> nestedObject = std::make_shared<GLframework::Object>();
				nestedObject->setType(GLframework::ObjectType::Object);
				nestedObject->setName("Gizmo Probe Nested Object");
				GLengine::Actor& nestedActor = level->spawnActor<GLengine::Actor>("Gizmo Probe Nested Actor");
				GLengine::LegacyObjectComponent& nestedComponent =
					nestedActor.createComponent<GLengine::LegacyObjectComponent>(nestedObject, "Gizmo Probe Nested Component");
				nestedComponent.attachTo(&parentComponent);
				GLengine::Transform nestedTransform{};
				nestedTransform.location = GLengine::Vector3{ 2.0f, 0.0f, 0.0f };
				nestedComponent.setRelativeTransform(nestedTransform);
				nestedObject->setWorldMatrix(nestedComponent.getWorldMatrix());

				EditorGizmoTarget nestedTarget{};
				const bool resolvedNested = resolveEditorGizmoTarget(&world, true, nestedObject, &nestedTarget);
				EditorGizmoScreenLayout nestedLayout{};
				const bool nestedLayoutOk = resolvedNested
					&& computeEditorGizmoScreenLayout(view, nestedTarget.worldPosition, &nestedLayout);
				const glm::vec2 nestedTip = nestedLayout.axisTip[0];
				const glm::vec2 nestedRelease = nestedTip + (nestedTip - nestedLayout.pivot) * 0.5f;
				std::string nestedError;
				const bool nestedBegan = nestedLayoutOk
					&& controller.beginDrag(view, nestedTarget, EditorGizmoHandle::TranslateX,
						nestedTip.x, nestedTip.y, &nestedError);
				const EditorGizmoDragResult nestedMoved =
					nestedBegan ? controller.updateDrag(nestedRelease.x, nestedRelease.y) : EditorGizmoDragResult{};
				const float expectedDeltaX = 0.5f * nestedLayout.axisWorldLength;
				const bool mirrorFollows = nestedMoved.ok
					&& std::fabs(nestedObject->getModelMatrix()[3].x - (12.0f + expectedDeltaX)) < 1.0e-3f
					&& std::fabs(nestedObject->getModelMatrix()[3].y) < 1.0e-3f
					&& std::fabs(nestedObject->getModelMatrix()[3].z) < 1.0e-3f
					&& nestedObject->getParent() == nullptr
					&& std::fabs(nestedComponent.getWorldPosition().x - (12.0f + expectedDeltaX)) < 1.0e-3f;
				const EditorGizmoDragResult nestedEnded = controller.endDrag();
				const bool nestedCommitted = nestedEnded.ok && nestedEnded.changed
					&& stack.getDepth() == depthBefore + 1;
				const bool nestedUndone = stack.undo()
					&& std::fabs(nestedObject->getModelMatrix()[3].x - 12.0f) < 1.0e-3f
					&& std::fabs(nestedComponent.getWorldPosition().x - 12.0f) < 1.0e-3f;
				stack.clear();
				parentComponent.detachFromParent();
				nestedComponent.detachFromParent();
				nestedMirror = nestedBegan && mirrorFollows && nestedCommitted && nestedUndone;
			}

			// Router contract while a gizmo drag is active: moves stay in
			// GizmoDrag with no camera events, and press/release/wheel never
			// complete a click or start a camera drag.
			{
				EditorInputRouter router;
				EditorInputCaptureState capture{};
				capture.uiCaptured = false;
				capture.windowFocused = true;
				capture.contentValid = true;
				router.setCaptureState(capture);
				const std::uint64_t clicksBefore = router.clickCount();
				const std::uint64_t dragsBefore = router.dragStartCount();
				router.beginGizmoDrag("gizmo-handle");
				const bool started = router.state() == EditorInputRouterState::GizmoDrag;
				const EditorCursorRouting moved = router.onPointerMove(tipX.x + 120.0f, tipY.y + 70.0f);
				const bool moveOk = router.state() == EditorInputRouterState::GizmoDrag
					&& moved.events.empty()
					&& router.clickCount() == clicksBefore && router.dragStartCount() == dragsBefore;
				const EditorMouseRouting pressed = router.onPointerDown(
					EditorPointerButton::Left, tipX.x + 120.0f, tipY.y + 70.0f, 0);
				const bool pressOk = router.state() == EditorInputRouterState::GizmoDrag
					&& pressed.events.empty() && !pressed.forwardToCamera
					&& router.clickCount() == clicksBefore;
				const EditorMouseRouting released = router.onPointerUp(
					EditorPointerButton::Left, tipX.x + 140.0f, tipY.y + 80.0f, 0);
				const bool releaseOk = router.state() == EditorInputRouterState::GizmoDrag
					&& released.events.empty() && !released.forwardToCamera
					&& router.clickCount() == clicksBefore && router.dragStartCount() == dragsBefore;
				router.onWheel();
				const bool wheelOk = router.state() == EditorInputRouterState::GizmoDrag;
				router.endGizmoDrag();
				cameraDragSuppressed = started && moveOk && pressOk && releaseOk && wheelOk
					&& router.state() == EditorInputRouterState::Idle
					&& router.clickCount() == clicksBefore && router.dragStartCount() == dragsBefore;
			}
		}

		const bool passed = layoutOk && handleHitPriority && readonlyNoHandle
			&& instancedNoHandle && emptyTargetNoHandle && axisTranslate && planeTranslate
			&& rotateOk && scaleAxis && scaleUniform && cameraDragSuppressed
			&& escapeRollsBack && focusLossRollsBack && duplicateEndRejected
			&& undoOnce && redoRestores && generationInvalidates && staleTargetRejected
			&& nestedMirror;
		reportLine("Editor gizmo stats: layout=" + yesNo(layoutOk)
			+ ", handleHitPriority=" + yesNo(handleHitPriority)
			+ ", readonlyNoHandle=" + yesNo(readonlyNoHandle)
			+ ", instancedNoHandle=" + yesNo(instancedNoHandle)
			+ ", emptyTargetNoHandle=" + yesNo(emptyTargetNoHandle)
			+ ", axisTranslate=" + yesNo(axisTranslate)
			+ ", planeTranslate=" + yesNo(planeTranslate)
			+ ", rotate=" + yesNo(rotateOk)
			+ ", scaleAxis=" + yesNo(scaleAxis)
			+ ", scaleUniform=" + yesNo(scaleUniform)
			+ ", cameraDragSuppressed=" + yesNo(cameraDragSuppressed)
			+ ", escapeRollsBack=" + yesNo(escapeRollsBack)
			+ ", focusLossRollsBack=" + yesNo(focusLossRollsBack)
			+ ", duplicateEndRejected=" + yesNo(duplicateEndRejected)
			+ ", undoOnce=" + yesNo(undoOnce)
			+ ", redoRestores=" + yesNo(redoRestores)
			+ ", generationInvalidates=" + yesNo(generationInvalidates)
      + ", staleTargetRejected=" + yesNo(staleTargetRejected)
      + ", nestedMirror=" + yesNo(nestedMirror)
      + ", passed=" + yesNo(passed));
    if (!passed)
    {
      GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
    }
  }

  // F4-1/F4-2/F4-7: relative transform commands for the World inspector. The
  // World SceneComponent is the single authority; the legacy render mirror is
  // kept in sync on every apply/undo/redo; the document asset is the persisted
  // projection written back at save time. No renderer or GUI is required.
  void reportEditorTransformEdit()
  {
    using GLengine::Actor;
    using GLengine::LegacyObjectComponent;
    using GLengine::SceneComponent;
    using GLengine::Transform;
    using GLengine::Vector3;
    using GLframework::Object;

    const float eps = 1.0e-5f;
    const auto near = [eps](float lhs, float rhs) { return std::fabs(lhs - rhs) <= eps; };
    const auto vecNear = [&near](const auto& value, float x, float y, float z) {
      return near(value.x, x) && near(value.y, y) && near(value.z, z);
    };
    // Independent reference implementation of the SceneComponent composition
    // (translation, scale, rotation X/Y/Z) used to cross-check the engine's
    // cached world matrix and the sheared non-uniform-scale cases.
    const auto localMatrix = [](const Transform& transform) {
      glm::mat4 matrix = glm::translate(
        glm::mat4(1.0f),
        glm::vec3(transform.location.x, transform.location.y, transform.location.z));
      matrix = glm::scale(
        matrix,
        glm::vec3(transform.scale.x, transform.scale.y, transform.scale.z));
      matrix = glm::rotate(matrix, glm::radians(transform.rotation.x), glm::vec3(1.0f, 0.0f, 0.0f));
      matrix = glm::rotate(matrix, glm::radians(transform.rotation.y), glm::vec3(0.0f, 1.0f, 0.0f));
      matrix = glm::rotate(matrix, glm::radians(transform.rotation.z), glm::vec3(0.0f, 0.0f, 1.0f));
      return matrix;
    };
    const auto matricesNear = [&near](const glm::mat4& lhs, const glm::mat4& rhs) {
      for (int column = 0; column < 4; ++column)
      {
        for (int row = 0; row < 4; ++row)
        {
          if (!near(lhs[column][row], rhs[column][row]))
          {
            return false;
          }
        }
      }
      return true;
    };
    const auto mirrorMatches = [&matricesNear](const std::shared_ptr<Object>& object, const SceneComponent& target) {
      // The render mirror is the absolute world projection (same convention as
      // the WorldSceneBuilder): compare its model matrix, not local TRS.
      return object != nullptr && matricesNear(object->getModelMatrix(), target.getWorldMatrix());
    };

    bool commandApplyOk = false;
    bool commandUndoOk = false;
    bool commandRedoOk = false;
    bool mirrorSyncedOk = false;
    bool revisionTrackingOk = false;
    bool dirtyTrackingOk = false;
    bool fieldMaskOk = false;
    bool gestureMergeOk = false;
    bool gestureCancelOk = false;
    bool gesturePreviewOk = false;
    bool emptyParentOk = false;
    bool nestedChainOk = false;
    bool rotatedParentOk = false;
    bool shearPreservedOk = false;
    bool readOnlyGateOk = false;
    bool editableGateOk = false;
    bool draftNoDirtyOk = false;
    bool stagedCommitOk = false;
    bool saveWriteBackOk = false;
    bool reopenedFieldsOk = false;
    bool undoAfterSaveOk = false;
    bool redoAfterSaveOk = false;
    bool staleCommandRejected = false;
    bool stalePendingDiscarded = false;
    bool oldUndoIgnored = false;
    bool writeFailureRollbackOk = false;
    bool mirrorFailureRollbackOk = false;
    bool plainNodeReadOnlyOk = false;

    std::unique_ptr<GLengine::World> world =
      std::make_unique<GLengine::World>("Editor Transform Probe");
    GLengine::Level* level = world->getPersistentLevel();
    std::shared_ptr<Object> mirror = std::make_shared<Object>();
    SceneComponent* component = nullptr;
    GL_EDITOR::EditCommandStack stack{};
    const GL_EDITOR::DocumentGeneration generation = GL_EDITOR::sharedDocumentGeneration();

    // ---- command apply / undo / redo, authority + mirror, revision ----
    if (level != nullptr)
    {
      Actor& actor = level->spawnActor<GLengine::Actor>("Transform Command Probe");
      LegacyObjectComponent& legacy =
        actor.createComponent<LegacyObjectComponent>(mirror, "Transform Command Root");
      component = &legacy;

      const Transform before = legacy.getRelativeTransform();
      Transform after = before;
      after.location = Vector3{ 1.0f, 2.0f, 3.0f };
      after.rotation = Vector3{ 10.0f, 20.0f, 30.0f };
      after.scale = Vector3{ 2.0f, 2.0f, 2.0f };

      std::unique_ptr<GL_EDITOR::SetRelativeTransformCommand> command =
        GL_EDITOR::makeSetRelativeTransformCommand(
          legacy,
          generation,
          GL_EDITOR::RelativeTransformField::Location,
          before,
          after);
      fieldMaskOk = command && command->changedFieldMask() == 0x7u
        && command->beforeTransform().location.x == before.location.x
        && command->afterTransform().rotation.y == after.rotation.y;

      const GL_EDITOR::CommandApplyResult applied = stack.push(std::move(command));
      commandApplyOk = applied.ok
        && GL_EDITOR::relativeTransformsEqual(legacy.getRelativeTransform(), after, eps)
        && stack.getDepth() == 1;
      mirrorSyncedOk = mirrorMatches(mirror, legacy);
      revisionTrackingOk = stack.getStateRevision() == 2u && stack.getOperationSerial() == 2u;
      dirtyTrackingOk = stack.isDirty();

      const bool undone = stack.undo();
      commandUndoOk = undone
        && GL_EDITOR::relativeTransformsEqual(legacy.getRelativeTransform(), before, eps)
        && mirrorMatches(mirror, legacy)
        && !stack.isDirty()
        && stack.getStateRevision() == 1u
        && stack.getOperationSerial() == 3u;

      const bool redone = stack.redo();
      commandRedoOk = redone
        && GL_EDITOR::relativeTransformsEqual(legacy.getRelativeTransform(), after, eps)
        && mirrorMatches(mirror, legacy)
        && stack.isDirty()
        && stack.getStateRevision() == 2u
        && stack.getOperationSerial() == 4u;
      revisionTrackingOk = revisionTrackingOk
        && stack.getStateRevision() == 2u
        && stack.getOperationSerial() == 4u;
      dirtyTrackingOk = dirtyTrackingOk && stack.isDirty();

      // ---- gesture merge: one continuous drag -> previews -> one command ----
      const Transform base = legacy.getRelativeTransform();
      const std::size_t depthBeforeGesture = stack.getDepth();
      GL_EDITOR::RelativeTransformGesture gesture(stack, GL_EDITOR::RelativeTransformField::Rotation);
      const GL_EDITOR::CommandApplyResult begun = gesture.begin(
        legacy,
        [component, generation](const GLengine::SceneComponent* candidate) {
          return candidate == component && GL_EDITOR::sharedDocumentGeneration() == generation;
        });
      bool updateOk = begun.ok && gesture.isActive();
      Transform expected = base;
      const float rotationValues[3] = { 15.0f, 45.0f, 90.0f };
      for (float value : rotationValues)
      {
        expected.rotation.y = value;
        const GL_EDITOR::CommandApplyResult updated =
          gesture.update(glm::vec3{ expected.rotation.x, value, expected.rotation.z });
        updateOk = updateOk
          && updated.ok
          && GL_EDITOR::relativeTransformsEqual(legacy.getRelativeTransform(), expected, eps)
          && mirrorMatches(mirror, legacy)
          && stack.getDepth() == depthBeforeGesture;
      }
      gesturePreviewOk = updateOk && gesture.getUpdateCount() == 3u;

      const GL_EDITOR::CommandApplyResult ended = gesture.end();
      gestureMergeOk = ended.ok
        && gesture.getState() == GL_EDITOR::EditGestureState::Committed
        && stack.getDepth() == depthBeforeGesture + 1u
        && GL_EDITOR::relativeTransformsEqual(legacy.getRelativeTransform(), expected, eps)
        && mirrorMatches(mirror, legacy)
        && stack.undo()
        && GL_EDITOR::relativeTransformsEqual(legacy.getRelativeTransform(), base, eps)
        && mirrorMatches(mirror, legacy)
        && stack.redo()
        && GL_EDITOR::relativeTransformsEqual(legacy.getRelativeTransform(), expected, eps)
        && mirrorMatches(mirror, legacy);

      // cancel path: previews are rolled back, no command is pushed
      const Transform cancelBase = legacy.getRelativeTransform();
      const std::size_t depthBeforeCancel = stack.getDepth();
      GL_EDITOR::RelativeTransformGesture cancelGesture(stack, GL_EDITOR::RelativeTransformField::Location);
      const GL_EDITOR::CommandApplyResult cancelBegin = cancelGesture.begin(legacy);
      const GL_EDITOR::CommandApplyResult cancelUpdate = cancelGesture.update(
        glm::vec3{ cancelBase.location.x + 4.0f, cancelBase.location.y, cancelBase.location.z });
      const GL_EDITOR::CommandApplyResult cancelled = cancelGesture.cancel();
      gestureCancelOk = cancelBegin.ok && cancelUpdate.ok && cancelled.ok
        && cancelled.rolledBack
        && cancelGesture.getState() == GL_EDITOR::EditGestureState::RolledBack
        && stack.getDepth() == depthBeforeCancel
        && GL_EDITOR::relativeTransformsEqual(legacy.getRelativeTransform(), cancelBase, eps)
        && mirrorMatches(mirror, legacy);

      // ---- empty parent: child is the render mirror, parent is a plain node ----
      {
        Actor& parentActor = level->spawnActor<GLengine::Actor>("Empty Parent Probe");
        SceneComponent& emptyParent = parentActor.createComponent<SceneComponent>("Empty Parent Node");
        std::shared_ptr<Object> childMirror = std::make_shared<Object>();
        LegacyObjectComponent& emptyChild =
          parentActor.createComponent<LegacyObjectComponent>(childMirror, "Empty Parent Child");
        emptyChild.attachTo(&emptyParent);
        Transform parentTransform = emptyParent.getRelativeTransform();
        parentTransform.location = Vector3{ 10.0f, 0.0f, 0.0f };
        emptyParent.setRelativeTransform(parentTransform);
        Transform childTransform = emptyChild.getRelativeTransform();
        childTransform.location = Vector3{ 1.0f, 2.0f, 3.0f };
        emptyChild.setRelativeTransform(childTransform);
        GL_EDITOR::syncLegacyRenderMirror(emptyChild, childTransform);

        const glm::vec3 worldPosition = emptyChild.getWorldPosition();
        const bool beforeCommand = vecNear(worldPosition, 11.0f, 2.0f, 3.0f)
          && mirrorMatches(childMirror, emptyChild);

        // Moving the child through a command must accumulate the empty
        // parent's translation and keep the mirror at the local transform.
        GL_EDITOR::EditCommandStack childStack{};
        Transform movedTransform = childTransform;
        movedTransform.location = Vector3{ 3.0f, 4.0f, 5.0f };
        std::unique_ptr<GL_EDITOR::SetRelativeTransformCommand> childCommand =
          GL_EDITOR::makeSetRelativeTransformCommand(
            emptyChild,
            generation,
            GL_EDITOR::RelativeTransformField::Location,
            childTransform,
            movedTransform);
        const GL_EDITOR::CommandApplyResult childApplied = childStack.push(std::move(childCommand));
        const glm::vec3 movedWorld = emptyChild.getWorldPosition();
        emptyParentOk = beforeCommand
          && childApplied.ok
          && vecNear(movedWorld, 13.0f, 4.0f, 5.0f)
          && mirrorMatches(childMirror, emptyChild)
          && childStack.undo()
          && vecNear(emptyChild.getWorldPosition(), 11.0f, 2.0f, 3.0f)
          && mirrorMatches(childMirror, emptyChild);
      }

      // ---- nested chain: root -> mid -> leaf accumulates every level ----
      {
        Actor& chainActor = level->spawnActor<GLengine::Actor>("Nested Chain Probe");
        SceneComponent& chainRoot = chainActor.createComponent<SceneComponent>("Chain Root");
        SceneComponent& chainMid = chainActor.createComponent<SceneComponent>("Chain Mid");
        std::shared_ptr<Object> chainMirror = std::make_shared<Object>();
        LegacyObjectComponent& chainLeaf =
          chainActor.createComponent<LegacyObjectComponent>(chainMirror, "Chain Leaf");
        chainMid.attachTo(&chainRoot);
        chainLeaf.attachTo(&chainMid);
        Transform rootTransform = chainRoot.getRelativeTransform();
        rootTransform.location = Vector3{ 0.0f, 5.0f, 0.0f };
        chainRoot.setRelativeTransform(rootTransform);
        Transform midTransform = chainMid.getRelativeTransform();
        midTransform.location = Vector3{ 0.0f, 0.0f, 7.0f };
        chainMid.setRelativeTransform(midTransform);
        Transform leafTransform = chainLeaf.getRelativeTransform();
        leafTransform.location = Vector3{ 1.0f, 1.0f, 1.0f };
        chainLeaf.setRelativeTransform(leafTransform);
        GL_EDITOR::syncLegacyRenderMirror(chainLeaf, leafTransform);

        const glm::mat4 expectedLeaf =
          localMatrix(rootTransform) * localMatrix(midTransform) * localMatrix(leafTransform);
        const glm::vec3 leafWorld = chainLeaf.getWorldPosition();
        nestedChainOk = matricesNear(chainLeaf.getWorldMatrix(), expectedLeaf)
          && vecNear(leafWorld, 1.0f, 6.0f, 8.0f)
          && mirrorMatches(chainMirror, chainLeaf);
      }

      // ---- rotated parent + non-uniform scale: shear survives, error <= 1e-5 ----
      {
        Actor& shearActor = level->spawnActor<GLengine::Actor>("Shear Probe");
        SceneComponent& shearParent = shearActor.createComponent<SceneComponent>("Shear Parent");
        std::shared_ptr<Object> shearMirror = std::make_shared<Object>();
        LegacyObjectComponent& shearChild =
          shearActor.createComponent<LegacyObjectComponent>(shearMirror, "Shear Child");
        shearChild.attachTo(&shearParent);
        Transform parentTransform = shearParent.getRelativeTransform();
        parentTransform.location = Vector3{ 1.0f, 0.0f, 0.0f };
        parentTransform.rotation = Vector3{ 0.0f, 45.0f, 0.0f };
        parentTransform.scale = Vector3{ 2.0f, 1.0f, 1.0f };
        shearParent.setRelativeTransform(parentTransform);
        Transform childTransform = shearChild.getRelativeTransform();
        childTransform.location = Vector3{ 1.0f, 0.0f, 0.0f };
        childTransform.rotation = Vector3{ 0.0f, 0.0f, 30.0f };
        childTransform.scale = Vector3{ 1.0f, 1.0f, 1.0f };
        shearChild.setRelativeTransform(childTransform);
        GL_EDITOR::syncLegacyRenderMirror(shearChild, childTransform);

        const glm::mat4 expectedWorld = localMatrix(parentTransform) * localMatrix(childTransform);
        const glm::mat4 actualWorld = shearChild.getWorldMatrix();
        const glm::vec3 columnX = glm::vec3(actualWorld[0]);
        const glm::vec3 columnY = glm::vec3(actualWorld[1]);
        const glm::vec3 columnZ = glm::vec3(actualWorld[2]);
        const float nonOrthogonality = std::fabs(glm::dot(columnX, columnY))
          + std::fabs(glm::dot(columnX, columnZ))
          + std::fabs(glm::dot(columnY, columnZ));
        // A non-uniform parent scale times a child rotation is a shear: the
        // basis is not orthogonal, so a translation/rotation/scale triple
        // cannot represent it. The cached matrix must equal the reference
        // product within 1e-5 AND expose that shear.
        shearPreservedOk = matricesNear(actualWorld, expectedWorld)
          && nonOrthogonality > 0.05f
          && mirrorMatches(shearMirror, shearChild);
      }

      // ---- rotated parent: child world position/rotation follow the parent ----
      {
        Actor& rotatedActor = level->spawnActor<GLengine::Actor>("Rotated Parent Probe");
        SceneComponent& rotatedParent =
          rotatedActor.createComponent<SceneComponent>("Rotated Parent");
        std::shared_ptr<Object> rotatedMirror = std::make_shared<Object>();
        LegacyObjectComponent& rotatedChild =
          rotatedActor.createComponent<LegacyObjectComponent>(rotatedMirror, "Rotated Child");
        rotatedChild.attachTo(&rotatedParent);
        Transform parentTransform = rotatedParent.getRelativeTransform();
        parentTransform.location = Vector3{ 2.0f, 0.0f, 0.0f };
        parentTransform.rotation = Vector3{ 0.0f, 90.0f, 0.0f };
        rotatedParent.setRelativeTransform(parentTransform);
        Transform childTransform = rotatedChild.getRelativeTransform();
        childTransform.location = Vector3{ 1.0f, 0.0f, 0.0f };
        childTransform.rotation = Vector3{ 0.0f, 0.0f, 30.0f };
        rotatedChild.setRelativeTransform(childTransform);
        GL_EDITOR::syncLegacyRenderMirror(rotatedChild, childTransform);

        // rotateY(90) maps the parent's local +X onto world -Z, so the child
        // one unit along local X lands at (2, 0, -1). The child's own Z rotation
        // is inherited on top of the parent's Y rotation; a TRS mirror that
        // re-decomposed a world transform could not keep both.
        const glm::mat4 expectedRotated =
          localMatrix(parentTransform) * localMatrix(childTransform);
        const glm::vec3 rotatedWorld = rotatedChild.getWorldPosition();
        rotatedParentOk = matricesNear(rotatedChild.getWorldMatrix(), expectedRotated)
          && vecNear(rotatedWorld, 2.0f, 0.0f, -1.0f)
          && mirrorMatches(rotatedMirror, rotatedChild);

        // Moving the parent through the command must carry the child's cached
        // world matrix AND its absolute render mirror along.
        GL_EDITOR::EditCommandStack parentStack{};
        Transform parentMoved = parentTransform;
        parentMoved.location = Vector3{ 4.0f, 0.0f, 0.0f };
        std::unique_ptr<GL_EDITOR::SetRelativeTransformCommand> parentCommand =
          GL_EDITOR::makeSetRelativeTransformCommand(
            rotatedParent,
            generation,
            GL_EDITOR::RelativeTransformField::Location,
            parentTransform,
            parentMoved);
        const GL_EDITOR::CommandApplyResult parentApplied = parentStack.push(std::move(parentCommand));
        const glm::vec3 movedChildWorld = rotatedChild.getWorldPosition();
        rotatedParentOk = rotatedParentOk
          && parentApplied.ok
          && vecNear(movedChildWorld, 4.0f, 0.0f, -1.0f)
          && mirrorMatches(rotatedMirror, rotatedChild)
          && parentStack.undo()
          && vecNear(rotatedChild.getWorldPosition(), 2.0f, 0.0f, -1.0f)
          && mirrorMatches(rotatedMirror, rotatedChild);
      }

      // ---- read-only gate: engineWorldEditable == false keeps fields read-only ----
      {
        GL_EDITOR::EditCommandStack gateStack{};
        GL_EDITOR::PendingRelativeTransformEdit gatePending{};
        const Transform gateBefore = legacy.getRelativeTransform();
        const GL_EDITOR::PropertyBuilder readOnlySchema =
          GL_EDITOR::buildComponentPropertySchema(legacy, false, nullptr, &gateStack, &gatePending);
        int readOnlyVec3 = 0;
        bool readOnlyAll = true;
        for (const GL_EDITOR::PropertyDescriptor& property : readOnlySchema.getProperties())
        {
          if (property.kind != GL_EDITOR::PropertyKind::Vec3)
          {
            continue;
          }
          if (property.label != "Relative Location"
            && property.label != "Relative Rotation"
            && property.label != "Relative Scale")
          {
            continue;
          }
          ++readOnlyVec3;
          readOnlyAll = readOnlyAll && property.readOnly;
          // The no-op setter of a read-only field must not reach the
          // authority, the mirror, the pending edit or the command stack.
          if (property.setVec3)
          {
            property.setVec3(glm::vec3{ 9.0f, 9.0f, 9.0f });
          }
        }
        readOnlyGateOk = readOnlyVec3 == 3
          && readOnlyAll
          && gateStack.getDepth() == 0
          && gateStack.getStateRevision() == 1u
          && !gatePending.active
          && GL_EDITOR::relativeTransformsEqual(legacy.getRelativeTransform(), gateBefore, eps)
          && mirrorMatches(mirror, legacy);

        // Editable gate: the same component with engineWorldEditable == true
        // and a command stack exposes three editable Vec3 fields whose setter
        // stages a prompt-style pending edit (no write until settle).
        GL_EDITOR::EditCommandStack editableStack{};
        GL_EDITOR::PendingRelativeTransformEdit editablePending{};
        const GL_EDITOR::PropertyBuilder editableSchema =
          GL_EDITOR::buildComponentPropertySchema(legacy, true, nullptr, &editableStack, &editablePending);
        const GL_EDITOR::PropertyDescriptor* locationProperty = nullptr;
        for (const GL_EDITOR::PropertyDescriptor& property : editableSchema.getProperties())
        {
          if (property.kind == GL_EDITOR::PropertyKind::Vec3 && property.label == "Relative Location")
          {
            locationProperty = &property;
          }
        }
        editableGateOk = locationProperty != nullptr
          && !locationProperty->readOnly
          && locationProperty->setVec3 != nullptr
          && locationProperty->getVec3 != nullptr;
        if (editableGateOk)
        {
          const Transform authorityBefore = legacy.getRelativeTransform();
          const glm::vec3 currentValue = locationProperty->getVec3();
          locationProperty->setVec3(glm::vec3{ authorityBefore.location.x + 5.0f, authorityBefore.location.y, authorityBefore.location.z });
          draftNoDirtyOk = editablePending.active
            && editableStack.getDepth() == 0
            && editableStack.getStateRevision() == 1u
            && !editableStack.isDirty()
            && GL_EDITOR::relativeTransformsEqual(legacy.getRelativeTransform(), authorityBefore, eps)
            && mirrorMatches(mirror, legacy);
          const glm::vec3 previewValue = locationProperty->getVec3();
          const bool previewOk = near(previewValue.x, currentValue.x + 5.0f)
            && near(previewValue.y, currentValue.y)
            && near(previewValue.z, currentValue.z);
          const std::size_t depthBeforeCommit = editableStack.getDepth();
          const bool committed = GL_EDITOR::commitPendingRelativeTransformEdit(
            GL_EDITOR::RelativeTransformEditBridge{ &editableStack, &editablePending });
          Transform expectedAfter = authorityBefore;
          expectedAfter.location.x += 5.0f;
          stagedCommitOk = previewOk
            && committed
            && !editablePending.active
            && GL_EDITOR::relativeTransformsEqual(legacy.getRelativeTransform(), expectedAfter, eps)
            && mirrorMatches(mirror, legacy)
            && editableStack.getDepth() == depthBeforeCommit + 1u
            && editableStack.getStateRevision() == 2u
            && editableStack.getOperationSerial() == 2u
            && editableStack.isDirty()
            && editableStack.undo()
            && GL_EDITOR::relativeTransformsEqual(legacy.getRelativeTransform(), authorityBefore, eps)
            && mirrorMatches(mirror, legacy);
        }
      }

      // ---- plain SceneComponent (Object node) has no render mirror: read-only ----
      {
        Actor& plainActor = level->spawnActor<GLengine::Actor>("Plain Node Probe");
        SceneComponent& plainRoot = plainActor.createComponent<SceneComponent>("Plain Root");
        const GL_EDITOR::PropertyBuilder plainSchema =
          GL_EDITOR::buildComponentPropertySchema(plainRoot, true, nullptr, nullptr, nullptr);
        int plainVec3 = 0;
        bool plainReadOnly = true;
        for (const GL_EDITOR::PropertyDescriptor& property : plainSchema.getProperties())
        {
          if (property.kind == GL_EDITOR::PropertyKind::Vec3
            && (property.label == "Relative Location"
              || property.label == "Relative Rotation"
              || property.label == "Relative Scale"))
          {
            ++plainVec3;
            plainReadOnly = plainReadOnly && property.readOnly;
          }
        }
        plainNodeReadOnlyOk = plainVec3 == 3 && plainReadOnly;
      }

      // ---- write-failure rollback: bad writer and missing mirror ----
      {
        GL_EDITOR::EditCommandStack failStack{};
        const Transform failBefore = legacy.getRelativeTransform();
        Transform failAfter = failBefore;
        failAfter.location = Vector3{ 7.0f, 8.0f, 9.0f };
        GL_EDITOR::SetRelativeTransformCommand::Writer rejectingWriter =
          [](GLengine::SceneComponent&, const GLengine::Transform&) { return false; };
        std::unique_ptr<GL_EDITOR::SetRelativeTransformCommand> rejectingCommand =
          std::make_unique<GL_EDITOR::SetRelativeTransformCommand>(
            "Transform Location",
            [component]() -> SceneComponent* { return component; },
            rejectingWriter,
            failBefore,
            failAfter);
        const GL_EDITOR::CommandApplyResult rejected = failStack.push(std::move(rejectingCommand));
        writeFailureRollbackOk = !rejected.ok
          && rejected.reason == "write-failed"
          && failStack.getDepth() == 0
          && failStack.getStateRevision() == 1u
          && !failStack.isDirty()
          && GL_EDITOR::relativeTransformsEqual(legacy.getRelativeTransform(), failBefore, eps)
          && mirrorMatches(mirror, legacy);

        // Missing mirror: the adapter exists but owns no render object, so
        // the sync fails and the authority is restored to its previous value.
        Actor& brokenActor = level->spawnActor<GLengine::Actor>("Broken Mirror Probe");
        std::shared_ptr<Object> noObject{};
        LegacyObjectComponent& broken =
          brokenActor.createComponent<LegacyObjectComponent>(noObject, "Broken Mirror Root");
        const Transform brokenBefore = broken.getRelativeTransform();
        Transform brokenTarget = brokenBefore;
        brokenTarget.location = Vector3{ 3.0f, 0.0f, 0.0f };
        const bool directWrite = GL_EDITOR::applySceneComponentRelativeTransform(broken, brokenTarget);
        const bool directRolledBack = GL_EDITOR::relativeTransformsEqual(broken.getRelativeTransform(), brokenBefore, eps);
        GL_EDITOR::EditCommandStack brokenStack{};
        std::unique_ptr<GL_EDITOR::SetRelativeTransformCommand> brokenCommand =
          GL_EDITOR::makeSetRelativeTransformCommand(
            broken,
            GL_EDITOR::sharedDocumentGeneration(),
            GL_EDITOR::RelativeTransformField::Location,
            brokenBefore,
            brokenTarget);
        const GL_EDITOR::CommandApplyResult brokenApplied = brokenStack.push(std::move(brokenCommand));
        mirrorFailureRollbackOk = !directWrite
          && directRolledBack
          && !brokenApplied.ok
          && brokenApplied.reason == "write-failed"
          && brokenStack.getDepth() == 0
          && brokenStack.getStateRevision() == 1u
          && !brokenStack.isDirty()
          && GL_EDITOR::relativeTransformsEqual(broken.getRelativeTransform(), brokenBefore, eps);
      }

      // ---- edit -> dirty -> save -> reopen; undo/redo after save ----
      {
        GL_EDITOR::EditTransactionLog transactions{};
        GL_EDITOR::EditorDocument document(&transactions);
        std::string documentError;
        const bool documentReady = document.newDocument("Transform Probe", &documentError);
        GLengine::Serialization::SceneAssetObject assetObject{};
        assetObject.id = 7;
        assetObject.className = "Object";
        assetObject.name = "Transform Probe Object";
        document.sceneAsset().objects.push_back(assetObject);
        legacy.setPersistentId(GLengine::makePersistentId(
          "component",
          GLengine::PersistentIdSource::PresetAssigned,
          "scene-asset",
          { "object", "7" }));

        const auto syncDirty = [&]() {
          const bool commandsClean = !stack.isDirty();
          const bool noPendingRecords = transactions.getDepth() == document.savedDepth();
          if (commandsClean && noPendingRecords)
          {
            if (transactions.isDirty())
            {
              transactions.markSaved();
            }
          }
          else if (!transactions.isDirty())
          {
            transactions.markDirty();
          }
        };

        const Transform beforeSave = legacy.getRelativeTransform();
        Transform edited = beforeSave;
        edited.location = Vector3{ 4.0f, 5.0f, 6.0f };
        edited.rotation = Vector3{ 0.0f, 90.0f, 0.0f };
        edited.scale = Vector3{ 1.5f, 1.5f, 1.5f };
        const std::size_t depthBeforeEdit = stack.getDepth();
        std::unique_ptr<GL_EDITOR::SetRelativeTransformCommand> editCommand =
          GL_EDITOR::makeSetRelativeTransformCommand(
            legacy,
            GL_EDITOR::sharedDocumentGeneration(),
            GL_EDITOR::RelativeTransformField::Rotation,
            beforeSave,
            edited);
        const GL_EDITOR::CommandApplyResult editApplied = stack.push(std::move(editCommand));
        if (editApplied.ok)
        {
          document.markDirty();
        }
        const bool editedOk = documentReady
          && editApplied.ok
          && stack.getDepth() == depthBeforeEdit + 1u
          && stack.isDirty()
          && document.isDirty();
        if (editedOk)
        {
          // Save-time writeback: World component is authoritative, asset is
          // the projection, then mark the command stack clean point and save.
          const GL_EDITOR::WorldTransformWriteBackStats stats =
            GL_EDITOR::captureWorldTransformsIntoDocument(*world, document.sceneAsset());
          stack.markSaved();
          const std::string probePath = "out/editor_transform_edit_probe.scene";
          std::string saveError;
          const bool saved = document.save(probePath, &saveError);
          const GLengine::Serialization::SceneAsset& savedAsset = document.sceneAsset();
          saveWriteBackOk = saved
            && !document.isDirty()
            && !stack.isDirty()
            && stats.objectsSynced == 1
            && stats.objectsMissing == 0
            && stats.lightsSynced == 0
            && stats.camerasSkipped == 0
            && savedAsset.objects.size() == 1
            && GL_EDITOR::relativeTransformFieldEquals(savedAsset.objects[0].position, edited.location, eps)
            && GL_EDITOR::relativeTransformFieldEquals(savedAsset.objects[0].rotation, edited.rotation, eps)
            && GL_EDITOR::relativeTransformFieldEquals(savedAsset.objects[0].scale, edited.scale, eps);
          if (saved)
          {
            const std::size_t savedRevision = stack.getStateRevision();
            // Saving keeps history: undo after save reverts the component
            // (and marks the document dirty again), redo restores the clean
            // save point.
            const bool undone = stack.undo();
            syncDirty();
            undoAfterSaveOk = undone
              && GL_EDITOR::relativeTransformsEqual(legacy.getRelativeTransform(), beforeSave, eps)
              && mirrorMatches(mirror, legacy)
              && stack.getStateRevision() + 1u == savedRevision
              && stack.isDirty()
              && document.isDirty();
            const bool redone = stack.redo();
            syncDirty();
            redoAfterSaveOk = redone
              && GL_EDITOR::relativeTransformsEqual(legacy.getRelativeTransform(), edited, eps)
              && mirrorMatches(mirror, legacy)
              && stack.getStateRevision() == savedRevision
              && !stack.isDirty()
              && !document.isDirty();

            // Reopen: every persisted field equals the edited authority.
            GL_EDITOR::EditTransactionLog reopenedTransactions{};
            GL_EDITOR::EditorDocument reopened(&reopenedTransactions);
            std::string openError;
            const bool reopenedOk = reopened.open(probePath, &openError);
            reopenedFieldsOk = reopenedOk
              && !reopened.isDirty()
              && reopened.sceneAsset().objects.size() == 1
              && GL_EDITOR::relativeTransformFieldEquals(reopened.sceneAsset().objects[0].position, edited.location, eps)
              && GL_EDITOR::relativeTransformFieldEquals(reopened.sceneAsset().objects[0].rotation, edited.rotation, eps)
              && GL_EDITOR::relativeTransformFieldEquals(reopened.sceneAsset().objects[0].scale, edited.scale, eps)
              && reopened.sceneAsset().objects[0].position.x == edited.location.x
              && reopened.sceneAsset().objects[0].rotation.y == edited.rotation.y
              && reopened.sceneAsset().objects[0].scale.z == edited.scale.z;
          }
        }
      }

      // ---- reload: old commands and staged edits stop writing ----
      {
        const GL_EDITOR::DocumentGeneration oldGeneration = GL_EDITOR::sharedDocumentGeneration();
        const Transform frozen = legacy.getRelativeTransform();
        Transform staleTarget = frozen;
        staleTarget.location = Vector3{ 40.0f, 50.0f, 60.0f };

        // A command already recorded in history under the old generation:
        // after the reload its undo must not touch the (possibly released)
        // storage.
        GL_EDITOR::EditCommandStack oldStack{};
        std::unique_ptr<GL_EDITOR::SetRelativeTransformCommand> oldCommand =
          GL_EDITOR::makeSetRelativeTransformCommand(
            legacy,
            oldGeneration,
            GL_EDITOR::RelativeTransformField::Location,
            frozen,
            staleTarget);
        const bool oldPushed = oldStack.push(std::move(oldCommand)).ok;
        const Transform staleBaseline = legacy.getRelativeTransform();
        const bool oldPushOk = oldPushed
          && GL_EDITOR::relativeTransformsEqual(staleBaseline, staleTarget, eps)
          && mirrorMatches(mirror, legacy);

        GL_EDITOR::PendingRelativeTransformEdit stalePending{};
        GL_EDITOR::RelativeTransformEditBridge staleBridge{ &stack, &stalePending };
        const bool staged = GL_EDITOR::stagePendingRelativeTransformField(
          staleBridge,
          legacy,
          GL_EDITOR::RelativeTransformField::Location,
          glm::vec3{ 40.0f, 50.0f, 60.0f });
        const std::size_t depthBeforeStale = stack.getDepth();
        const std::size_t revisionBeforeStale = stack.getStateRevision();
        std::unique_ptr<GL_EDITOR::SetRelativeTransformCommand> staleCommand =
          GL_EDITOR::makeSetRelativeTransformCommand(
            legacy,
            oldGeneration,
            GL_EDITOR::RelativeTransformField::Location,
            frozen,
            staleTarget);

        const GL_EDITOR::DocumentGeneration advanced = GL_EDITOR::advanceSharedDocumentGeneration();
        const bool advancedOk = advanced > oldGeneration
          && GL_EDITOR::sharedDocumentGeneration() == advanced;
        const GL_EDITOR::CommandApplyResult staleApplied = stack.push(std::move(staleCommand));
        staleCommandRejected = oldPushOk
          && advancedOk
          && staged
          && !staleApplied.ok
          && staleApplied.reason == "target-unavailable"
          && stack.getDepth() == depthBeforeStale
          && stack.getStateRevision() == revisionBeforeStale
          && GL_EDITOR::relativeTransformsEqual(legacy.getRelativeTransform(), staleBaseline, eps)
          && mirrorMatches(mirror, legacy);
        const bool staleCommit = GL_EDITOR::commitPendingRelativeTransformEdit(staleBridge);
        stalePendingDiscarded = staleCommit
          && !stalePending.active
          && stack.getDepth() == depthBeforeStale
          && stack.getStateRevision() == revisionBeforeStale
          && GL_EDITOR::relativeTransformsEqual(legacy.getRelativeTransform(), staleBaseline, eps)
          && mirrorMatches(mirror, legacy);
        const bool oldUndoReturned = oldStack.undo();
        oldUndoIgnored = oldUndoReturned
          && GL_EDITOR::relativeTransformsEqual(legacy.getRelativeTransform(), staleBaseline, eps)
          && mirrorMatches(mirror, legacy);
      }
    }

    const bool passed = commandApplyOk && commandUndoOk && commandRedoOk
      && mirrorSyncedOk && revisionTrackingOk && dirtyTrackingOk && fieldMaskOk
      && gestureMergeOk && gestureCancelOk && gesturePreviewOk
      && emptyParentOk && nestedChainOk && rotatedParentOk && shearPreservedOk
      && readOnlyGateOk && editableGateOk && draftNoDirtyOk && stagedCommitOk
      && saveWriteBackOk && reopenedFieldsOk && undoAfterSaveOk && redoAfterSaveOk
      && staleCommandRejected && stalePendingDiscarded && oldUndoIgnored
      && writeFailureRollbackOk && mirrorFailureRollbackOk && plainNodeReadOnlyOk;
    reportLine("Editor transform edit stats: commandApply=" + yesNo(commandApplyOk)
      + ", commandUndo=" + yesNo(commandUndoOk)
      + ", commandRedo=" + yesNo(commandRedoOk)
      + ", mirrorSynced=" + yesNo(mirrorSyncedOk)
      + ", revisionTracking=" + yesNo(revisionTrackingOk)
      + ", dirtyTracking=" + yesNo(dirtyTrackingOk)
      + ", fieldMask=" + yesNo(fieldMaskOk)
      + ", gestureMerge=" + yesNo(gestureMergeOk)
      + ", gestureCancel=" + yesNo(gestureCancelOk)
      + ", gesturePreview=" + yesNo(gesturePreviewOk)
      + ", emptyParent=" + yesNo(emptyParentOk)
      + ", nestedChain=" + yesNo(nestedChainOk)
      + ", rotatedParent=" + yesNo(rotatedParentOk)
      + ", shearPreserved=" + yesNo(shearPreservedOk)
      + ", readOnlyGate=" + yesNo(readOnlyGateOk)
      + ", editableGate=" + yesNo(editableGateOk)
      + ", draftNoDirty=" + yesNo(draftNoDirtyOk)
      + ", stagedCommit=" + yesNo(stagedCommitOk)
      + ", saveWriteBack=" + yesNo(saveWriteBackOk)
      + ", reopenedFields=" + yesNo(reopenedFieldsOk)
      + ", undoAfterSave=" + yesNo(undoAfterSaveOk)
      + ", redoAfterSave=" + yesNo(redoAfterSaveOk)
      + ", staleCommandRejected=" + yesNo(staleCommandRejected)
      + ", stalePendingDiscarded=" + yesNo(stalePendingDiscarded)
      + ", oldUndoIgnored=" + yesNo(oldUndoIgnored)
      + ", writeFailureRollback=" + yesNo(writeFailureRollbackOk)
      + ", mirrorFailureRollback=" + yesNo(mirrorFailureRollbackOk)
      + ", plainNodeReadOnly=" + yesNo(plainNodeReadOnlyOk)
      + ", passed=" + yesNo(passed));
    if (!passed)
    {
      GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
    }
  }
	// F6-2: structure editing (create / duplicate / rename / delete / reparent)
	// drives a real GLengine::World through EditCommandStack while the render
	// mirrors live in a real GLframework::Scene. No GUI and no GL calls.
	void reportEditorStructure()
	{
		using namespace GL_EDITOR;

		const auto vecNear = [](const GLengine::Vector3& value, float x, float y, float z, float tolerance = 1.0e-3f)
		{
			return std::fabs(value.x - x) <= tolerance
				&& std::fabs(value.y - y) <= tolerance
				&& std::fabs(value.z - z) <= tolerance;
		};
		const auto matricesNear = [](const glm::mat4& lhs, const glm::mat4& rhs, float tolerance = 1.0e-3f)
		{
			for (int column = 0; column < 4; ++column)
			{
				for (int row = 0; row < 4; ++row)
				{
					if (!nearlyEqual(lhs[column][row], rhs[column][row], tolerance))
					{
						return false;
					}
				}
			}
			return true;
		};
		const auto glmVecNear = [](const glm::vec3& value, float x, float y, float z, float tolerance = 1.0e-3f)
		{
			return std::fabs(value.x - x) <= tolerance
				&& std::fabs(value.y - y) <= tolerance
				&& std::fabs(value.z - z) <= tolerance;
		};
		const auto localMatrix = [](const GLengine::Transform& transform)
		{
			glm::mat4 matrix = glm::translate(
				glm::mat4(1.0f),
				glm::vec3(transform.location.x, transform.location.y, transform.location.z));
			matrix = glm::scale(
				matrix,
				glm::vec3(transform.scale.x, transform.scale.y, transform.scale.z));
			matrix = glm::rotate(matrix, glm::radians(transform.rotation.x), glm::vec3(1.0f, 0.0f, 0.0f));
			matrix = glm::rotate(matrix, glm::radians(transform.rotation.y), glm::vec3(0.0f, 1.0f, 0.0f));
			matrix = glm::rotate(matrix, glm::radians(transform.rotation.z), glm::vec3(0.0f, 0.0f, 1.0f));
			return matrix;
		};
		const auto countLevelActors = [](const GLengine::World& world) -> std::size_t
		{
			const GLengine::Level* level = world.getPersistentLevel();
			return level != nullptr ? level->getActors().size() : 0;
		};
		const auto findActorByName = [](GLengine::World& world, const std::string& name) -> GLengine::Actor*
		{
			GLengine::Level* level = world.getPersistentLevel();
			if (level == nullptr)
			{
				return nullptr;
			}
			for (const auto& actor : level->getActors())
			{
				if (actor != nullptr && actor->getName() == name)
				{
					return actor.get();
				}
			}
			return nullptr;
		};
		const auto findComponentByPersistentId = [](GLengine::World& world, const std::string& persistentId) -> GLengine::SceneComponent*
		{
			GLengine::Level* level = world.getPersistentLevel();
			if (level == nullptr || persistentId.empty())
			{
				return nullptr;
			}
			for (const auto& actor : level->getActors())
			{
				if (actor == nullptr)
				{
					continue;
				}
				for (const auto& component : actor->getComponents())
				{
					if (auto* sceneComponent = dynamic_cast<GLengine::SceneComponent*>(component.get()))
					{
						if (sceneComponent->getPersistentId() == persistentId)
						{
							return sceneComponent;
						}
					}
				}
			}
			return nullptr;
		};
		const auto findMeshComponent = [](GLengine::Actor& actor) -> GLengine::MeshComponent*
		{
			for (const auto& component : actor.getComponents())
			{
				if (auto* mesh = dynamic_cast<GLengine::MeshComponent*>(component.get()))
				{
					return mesh;
				}
			}
			return nullptr;
		};
		const auto findLegacyComponent = [](GLengine::Actor& actor) -> GLengine::LegacyObjectComponent*
		{
			for (const auto& component : actor.getComponents())
			{
				if (auto* legacy = dynamic_cast<GLengine::LegacyObjectComponent*>(component.get()))
				{
					return legacy;
				}
			}
			return nullptr;
		};
		const auto allPersistentIdsUnique = [](GLengine::World& world) -> bool
		{
			GLengine::Level* level = world.getPersistentLevel();
			if (level == nullptr)
			{
				return true;
			}
			std::unordered_set<std::string> seen{};
			for (const auto& actor : level->getActors())
			{
				if (actor == nullptr)
				{
					continue;
				}
				const std::string actorId = actor->getPersistentId();
				if (actorId.empty() || !seen.insert(actorId).second)
				{
					return false;
				}
				for (const auto& component : actor->getComponents())
				{
					if (component == nullptr)
					{
						continue;
					}
					const std::string componentId = component->getPersistentId();
					if (componentId.empty() || !seen.insert(componentId).second)
					{
						return false;
					}
				}
			}
			return true;
		};
		const auto sceneContains = [](GLframework::Scene& scene, const GLframework::Object* object) -> bool
		{
			for (const auto& child : scene.getChildren())
			{
				if (child.get() == object)
				{
					return true;
				}
			}
			return false;
		};

		bool createOk = false;
		bool renameOk = false;
		bool duplicateOk = false;
		bool deleteRestoreOk = false;
		bool reparentOk = false;
		bool undoAfterDeleteOk = false;
		bool selectionPrunedOk = false;
		bool mirrorClonedOk = false;
		bool cycleRejectedOk = false;
		bool missingParentRejectedOk = false;
		bool invalidNameRejectedOk = false;
		bool noSelectionRejectedOk = false;
		bool readOnlyRejectedOk = false;
		bool duplicateIdRejectedOk = false;
		bool staleGenerationRejectedOk = false;
		bool failedKeepsStackOk = true;
		bool emptyWorldCreateOk = false;

		const DocumentGeneration generation = sharedDocumentGeneration();
		GLengine::World world("Editor Structure Probe");
		GLengine::Level* level = world.getPersistentLevel();
		if (level == nullptr)
		{
			level = &world.createPersistentLevel();
		}
		const std::shared_ptr<GLframework::Scene> scene = std::make_shared<GLframework::Scene>();
		EditCommandStack stack{};

		const std::shared_ptr<GLframework::Mesh> hullMesh = std::make_shared<GLframework::Mesh>(nullptr, std::make_shared<GLframework::Material>());
		hullMesh->setName("Hull Mirror");
		scene->addChild(hullMesh);
		const std::shared_ptr<GLframework::Object> childMirror = std::make_shared<GLframework::Object>();
		childMirror->setName("Child Mirror");
		scene->addChild(childMirror);
		const std::shared_ptr<GLframework::Mesh> probeMesh = std::make_shared<GLframework::Mesh>(nullptr, std::make_shared<GLframework::Material>());
		probeMesh->setName("Reparent Mirror");
		scene->addChild(probeMesh);

		const std::string rootActorId = GLengine::makePersistentId("actor", GLengine::PersistentIdSource::PresetAssigned, "editor-structure", { "seed", "a" });
		const std::string rootComponentId = GLengine::makePersistentId("component", GLengine::PersistentIdSource::PresetAssigned, "editor-structure", { "seed", "a-root" });
		const std::string hullId = GLengine::makePersistentId("component", GLengine::PersistentIdSource::PresetAssigned, "editor-structure", { "seed", "a-hull" });
		const std::string childActorId = GLengine::makePersistentId("actor", GLengine::PersistentIdSource::PresetAssigned, "editor-structure", { "seed", "b" });
		const std::string childRootId = GLengine::makePersistentId("component", GLengine::PersistentIdSource::PresetAssigned, "editor-structure", { "seed", "b-root" });
		const std::string childBodyId = GLengine::makePersistentId("component", GLengine::PersistentIdSource::PresetAssigned, "editor-structure", { "seed", "b-body" });
		const std::string peerActorId = GLengine::makePersistentId("actor", GLengine::PersistentIdSource::PresetAssigned, "editor-structure", { "seed", "peer" });
		const std::string peerRootId = GLengine::makePersistentId("component", GLengine::PersistentIdSource::PresetAssigned, "editor-structure", { "seed", "peer-root" });
		const std::string probeActorId = GLengine::makePersistentId("actor", GLengine::PersistentIdSource::PresetAssigned, "editor-structure", { "seed", "probe" });
		const std::string probeRootId = GLengine::makePersistentId("component", GLengine::PersistentIdSource::PresetAssigned, "editor-structure", { "seed", "probe-root" });

		GLengine::Actor* rootActor = nullptr;
		GLengine::Actor* childActor = nullptr;
		GLengine::Actor* peerActor = nullptr;
		GLengine::Actor* probeActor = nullptr;
		GLengine::SceneComponent* rootComponent = nullptr;
		GLengine::MeshComponent* hullComponent = nullptr;
		GLengine::SceneComponent* childRoot = nullptr;
		GLengine::SceneComponent* peerRoot = nullptr;
		GLengine::MeshComponent* probeRoot = nullptr;
		if (level != nullptr)
		{
			GLengine::Actor& root = level->spawnActor<GLengine::Actor>("Root Actor");
			root.setPersistentId(rootActorId);
			GLengine::SceneComponent& rootComponentRef = root.createComponent<GLengine::SceneComponent>("Root Actor Root");
			rootComponentRef.setPersistentId(rootComponentId);
			root.setRootComponent(&rootComponentRef);
			GLengine::MeshComponent& hull = root.createComponent<GLengine::MeshComponent>(hullMesh, "Hull");
			hull.setPersistentId(hullId);
			hull.attachTo(&rootComponentRef);
			GLengine::Transform hullTransform = hull.getRelativeTransform();
			hullTransform.location = GLengine::Vector3{ 1.5f, 0.5f, 0.0f };
			hull.setRelativeTransform(hullTransform);
			hullMesh->setWorldMatrix(hull.getWorldMatrix());
			rootActor = &root;
			rootComponent = &rootComponentRef;
			hullComponent = &hull;

			GLengine::Actor& child = level->spawnActor<GLengine::Actor>("Child Actor");
			child.setPersistentId(childActorId);
			GLengine::SceneComponent& childRootRef = child.createComponent<GLengine::SceneComponent>("Child Actor Root");
			childRootRef.setPersistentId(childRootId);
			child.setRootComponent(&childRootRef);
			childRootRef.attachTo(&rootComponentRef);
			GLengine::Transform childRootTransform = childRootRef.getRelativeTransform();
			childRootTransform.location = GLengine::Vector3{ 0.0f, 1.0f, 0.0f };
			childRootRef.setRelativeTransform(childRootTransform);
			GLengine::LegacyObjectComponent& body = child.createComponent<GLengine::LegacyObjectComponent>(childMirror, "Child Body");
			body.setPersistentId(childBodyId);
			body.attachTo(&childRootRef);
			GLengine::Transform bodyTransform = body.getRelativeTransform();
			bodyTransform.location = GLengine::Vector3{ 0.25f, 0.0f, 0.0f };
			body.setRelativeTransform(bodyTransform);
			childMirror->setWorldMatrix(body.getWorldMatrix());
			childActor = &child;
			childRoot = &childRootRef;

			GLengine::Actor& peer = level->spawnActor<GLengine::Actor>("Peer Actor");
			peer.setPersistentId(peerActorId);
			GLengine::SceneComponent& peerRootRef = peer.createComponent<GLengine::SceneComponent>("Peer Actor Root");
			peerRootRef.setPersistentId(peerRootId);
			peer.setRootComponent(&peerRootRef);
			GLengine::Transform peerTransform = peerRootRef.getRelativeTransform();
			peerTransform.location = GLengine::Vector3{ 0.0f, 0.0f, 2.0f };
			peerRootRef.setRelativeTransform(peerTransform);
			peerActor = &peer;
			peerRoot = &peerRootRef;

			GLengine::Actor& probe = level->spawnActor<GLengine::Actor>("Reparent Probe");
			probe.setPersistentId(probeActorId);
			GLengine::MeshComponent& probeRootRef = probe.createComponent<GLengine::MeshComponent>(probeMesh, "Reparent Probe Root");
			probeRootRef.setPersistentId(probeRootId);
			probe.setRootComponent(&probeRootRef);
			GLengine::Transform probeTransform = probeRootRef.getRelativeTransform();
			probeTransform.location = GLengine::Vector3{ 0.0f, -2.0f, 0.0f };
			probeRootRef.setRelativeTransform(probeTransform);
			probeMesh->setWorldMatrix(probeRootRef.getWorldMatrix());
			probeActor = &probe;
			probeRoot = &probeRootRef;
		}

		// 1) Create: trimmed naming, generated persistent ids, undo / redo.
		GLengine::Actor* createdActor = nullptr;
		{
			const std::size_t before = countLevelActors(world);
			stack.markSaved();
			std::string error;
			std::unique_ptr<EditCommand> command = makeCreateEditorActorCommand(world, generation, "  Created Actor  ", &error);
			const CommandApplyResult applied = stack.push(std::move(command));
			createdActor = findActorByName(world, "Created Actor");
			const bool namingOk = applied.ok && createdActor != nullptr && createdActor->getRootComponent() != nullptr
				&& createdActor->getRootComponent()->getName() == "Created Actor Root"
				&& createdActor->getPersistentId().find("actor:editor-created:editor-structure:actor-") == 0
				&& createdActor->getRootComponent()->getPersistentId().find("component:editor-created:editor-structure:actor-") == 0
				&& createdActor->getRootComponent()->getPersistentId().find(":root") != std::string::npos;
			const bool countOk = countLevelActors(world) == before + 1 && stack.getDepth() == 1 && stack.isDirty();
			const std::string createdId = createdActor != nullptr ? createdActor->getPersistentId() : std::string{};
			const bool undoOk = stack.undo() && countLevelActors(world) == before
				&& findEditorActorByPersistentId(world, createdId) == nullptr && findActorByName(world, "Created Actor") == nullptr;
			const bool redoOk = stack.redo() && countLevelActors(world) == before + 1
				&& findEditorActorByPersistentId(world, createdId) != nullptr;
			createdActor = findActorByName(world, "Created Actor");
			createOk = namingOk && countOk && undoOk && redoOk;
		}

		// 2) Rename: actor, "<old> Root" root component and legacy mirror follow.
		{
			const std::size_t depthBefore = stack.getDepth();
			std::string error;
			std::unique_ptr<EditCommand> command = makeRenameEditorActorCommand(world, generation, *createdActor, "Renamed Actor", &error);
			const CommandApplyResult applied = stack.push(std::move(command));
			GLengine::Actor* renamed = createdActor != nullptr ? findEditorActorByPersistentId(world, createdActor->getPersistentId()) : nullptr;
			const bool appliedOk = applied.ok && renamed != nullptr && renamed->getName() == "Renamed Actor"
				&& renamed->getRootComponent() != nullptr && renamed->getRootComponent()->getName() == "Renamed Actor Root"
				&& stack.getDepth() == depthBefore + 1;
			const bool undoOk = stack.undo() && renamed->getName() == "Created Actor"
				&& renamed->getRootComponent()->getName() == "Created Actor Root";
			const bool redoOk = stack.redo() && renamed->getName() == "Renamed Actor"
				&& renamed->getRootComponent()->getName() == "Renamed Actor Root";
			std::string emptyError;
			const std::unique_ptr<EditCommand> emptyName = makeRenameEditorActorCommand(world, generation, *renamed, "   ", &emptyError);
			const bool emptyRejected = emptyName == nullptr && emptyError == "empty-name";
			std::string sameError;
			const std::unique_ptr<EditCommand> sameName = makeRenameEditorActorCommand(world, generation, *renamed, "Renamed Actor", &sameError);
			const bool sameRejected = sameName == nullptr && sameError == "no-change";
			renameOk = appliedOk && undoOk && redoOk && emptyRejected && sameRejected;
			invalidNameRejectedOk = emptyRejected;
			createdActor = renamed;
		}

		// 3) Duplicate: deep copy of Root Actor + Child Actor, fresh ids, cloned
		//    render mirrors keeping the hierarchy; undo removes the copies, redo
		//    restores them with the same persistent ids.
		{
			const std::size_t actorsBefore = countLevelActors(world);
			const std::size_t sceneBefore = scene->getChildren().size();
			const std::size_t depthBefore = stack.getDepth();
			std::string error;
			std::unique_ptr<EditCommand> command = makeDuplicateEditorActorCommand(world, generation, *rootActor, scene.get(), &error);
			const CommandApplyResult applied = stack.push(std::move(command));
			GLengine::Actor* rootCopy = findActorByName(world, "Root Actor Copy");
			GLengine::Actor* childCopy = findActorByName(world, "Child Actor Copy");
			GLengine::MeshComponent* hullCopy = rootCopy != nullptr ? findMeshComponent(*rootCopy) : nullptr;
			GLengine::LegacyObjectComponent* bodyCopy = childCopy != nullptr ? findLegacyComponent(*childCopy) : nullptr;
			const bool structureOk = applied.ok && rootCopy != nullptr && childCopy != nullptr
				&& countLevelActors(world) == actorsBefore + 2 && stack.getDepth() == depthBefore + 1
				&& rootCopy->getPersistentId() != rootActor->getPersistentId() && childCopy->getPersistentId() != childActor->getPersistentId()
				&& rootCopy->getPersistentId().find("actor:editor-created:editor-structure:dup-") == 0
				&& childCopy->getPersistentId().find("actor:editor-created:editor-structure:dup-") == 0
				&& allPersistentIdsUnique(world);
			const bool hierarchyOk = structureOk && rootCopy->getRootComponent() != nullptr && childCopy->getRootComponent() != nullptr
				&& rootCopy->getRootComponent()->getName() == "Root Actor Copy Root"
				&& childCopy->getRootComponent()->getName() == "Child Actor Copy Root"
				&& childCopy->getRootComponent()->getParent() == rootCopy->getRootComponent();
			const bool meshCloneOk = hullCopy != nullptr && hullCopy->getMesh() != nullptr
				&& hullCopy->getMesh().get() != hullMesh.get()
				&& hullCopy->getMesh()->getMaterial() == hullMesh->getMaterial()
				&& hullCopy->getMesh()->getGeometry() == hullMesh->getGeometry()
				&& hullCopy->getMesh()->getCastShadow() == hullMesh->getCastShadow()
				&& hullCopy->getMesh()->getName() == "Hull Mirror Copy";
			const bool legacyCloneOk = bodyCopy != nullptr && bodyCopy->getObject() != nullptr
				&& bodyCopy->getObject().get() != childMirror.get()
				&& bodyCopy->getObject()->getName() == "Child Mirror Copy";
			const bool mirrorOk = structureOk && scene->getChildren().size() == sceneBefore + 2
				&& hullCopy != nullptr && sceneContains(*scene, hullCopy->getMesh().get())
				&& bodyCopy != nullptr && sceneContains(*scene, bodyCopy->getObject().get())
				&& bodyCopy->getObject()->getParent().get() == scene.get();
			const std::string rootCopyId = rootCopy != nullptr ? rootCopy->getPersistentId() : std::string{};
			const std::string childCopyId = childCopy != nullptr ? childCopy->getPersistentId() : std::string{};
			const bool undoOk = stack.undo() && countLevelActors(world) == actorsBefore && scene->getChildren().size() == sceneBefore
				&& findEditorActorByPersistentId(world, rootCopyId) == nullptr && findEditorActorByPersistentId(world, childCopyId) == nullptr
				&& findActorByName(world, "Root Actor Copy") == nullptr;
			const bool redoOk = stack.redo() && countLevelActors(world) == actorsBefore + 2 && scene->getChildren().size() == sceneBefore + 2
				&& findEditorActorByPersistentId(world, rootCopyId) != nullptr && findEditorActorByPersistentId(world, childCopyId) != nullptr;
			duplicateOk = structureOk && hierarchyOk && meshCloneOk && legacyCloneOk && mirrorOk && undoOk && redoOk;
			mirrorClonedOk = meshCloneOk && legacyCloneOk && mirrorOk;
		}

		// 4) Delete subtree with selection pruning before removal; undo restores
		//    the same persistent ids, hierarchy, transforms and render mirrors.
		{
			const std::size_t actorsBefore = countLevelActors(world);
			const std::size_t sceneBefore = scene->getChildren().size();
			const std::size_t depthBefore = stack.getDepth();
			const glm::mat4 hullWorldBefore = hullComponent->getWorldMatrix();
			GL_EDITOR::SelectionContext selection{};
			selection.kind = GL_EDITOR::SelectionKind::Actor;
			selection.selectedActor = rootActor;
			selection.selectedComponent = hullComponent;
			selection.label = "Root Actor";
			selection.objectSelection.selectObject(childMirror, GL_EDITOR::SelectionSource::Hierarchy);
			const std::vector<GLengine::Actor*> removed = collectEditorActorSubtree(world, *rootActor);
			pruneEditorStructureSelectionForRemovedActors(selection, removed);
			const bool pruneOk = !selection.objectSelection.primaryObject() && selection.objectSelection.selectionCount() == 0
				&& selection.kind == GL_EDITOR::SelectionKind::None
				&& selection.selectedActor == nullptr && selection.selectedComponent == nullptr
				&& selection.selectedObject.expired() && selection.label.empty();
			std::string error;
			std::unique_ptr<EditCommand> command = makeDeleteEditorActorCommand(world, generation, *rootActor, scene.get(), &error);
			const CommandApplyResult applied = stack.push(std::move(command));
			const bool removedOk = applied.ok && countLevelActors(world) == actorsBefore - 2
				&& scene->getChildren().size() == sceneBefore - 2
				&& findEditorActorByPersistentId(world, rootActorId) == nullptr && findEditorActorByPersistentId(world, childActorId) == nullptr
				&& findActorByName(world, "Root Actor") == nullptr && findActorByName(world, "Child Actor") == nullptr
				&& !sceneContains(*scene, hullMesh.get()) && !sceneContains(*scene, childMirror.get())
				&& hullMesh->getParent().get() == nullptr && childMirror->getParent().get() == nullptr
				&& stack.getDepth() == depthBefore + 1;
			const bool undoOk = stack.undo() && countLevelActors(world) == actorsBefore && scene->getChildren().size() == sceneBefore;
			GLengine::Actor* restoredRoot = findEditorActorByPersistentId(world, rootActorId);
			GLengine::Actor* restoredChild = findEditorActorByPersistentId(world, childActorId);
			GLengine::MeshComponent* restoredHull = findComponentByPersistentId(world, hullId) != nullptr
				? dynamic_cast<GLengine::MeshComponent*>(findComponentByPersistentId(world, hullId)) : nullptr;
			GLengine::LegacyObjectComponent* restoredBody = findComponentByPersistentId(world, childBodyId) != nullptr
				? dynamic_cast<GLengine::LegacyObjectComponent*>(findComponentByPersistentId(world, childBodyId)) : nullptr;
			const bool restoredOk = undoOk && restoredRoot != nullptr && restoredChild != nullptr && restoredHull != nullptr && restoredBody != nullptr
				&& restoredRoot->getRootComponent() != nullptr
				&& restoredChild->getRootComponent() != nullptr
				&& restoredChild->getRootComponent()->getParent() == restoredRoot->getRootComponent()
				&& restoredHull->getMesh().get() == hullMesh.get()
				&& restoredBody->getObject().get() == childMirror.get()
				&& hullMesh->getParent().get() == scene.get() && childMirror->getParent().get() == scene.get()
				&& vecNear(restoredHull->getRelativeTransform().location, 1.5f, 0.5f, 0.0f)
				&& vecNear(restoredBody->getRelativeTransform().location, 0.25f, 0.0f, 0.0f)
				&& matricesNear(hullMesh->getModelMatrix(), hullWorldBefore)
				&& matricesNear(hullMesh->getModelMatrix(), restoredHull->getWorldMatrix());
			const bool redoOk = stack.redo() && countLevelActors(world) == actorsBefore - 2
				&& scene->getChildren().size() == sceneBefore - 2 && findActorByName(world, "Root Actor") == nullptr;
			const bool undoAgainOk = stack.undo() && countLevelActors(world) == actorsBefore
				&& findEditorActorByPersistentId(world, rootActorId) != nullptr && findEditorActorByPersistentId(world, childActorId) != nullptr
				&& scene->getChildren().size() == sceneBefore;
			deleteRestoreOk = removedOk && undoOk && restoredOk && redoOk && undoAgainOk;
			selectionPrunedOk = pruneOk;

			rootActor = findEditorActorByPersistentId(world, rootActorId);
			childActor = findEditorActorByPersistentId(world, childActorId);
			rootComponent = findComponentByPersistentId(world, rootComponentId);
			hullComponent = findComponentByPersistentId(world, hullId) != nullptr
				? dynamic_cast<GLengine::MeshComponent*>(findComponentByPersistentId(world, hullId)) : nullptr;
			childRoot = findComponentByPersistentId(world, childRootId);
			peerActor = findEditorActorByPersistentId(world, peerActorId);
			peerRoot = findComponentByPersistentId(world, peerRootId);
			probeActor = findEditorActorByPersistentId(world, probeActorId);
			probeRoot = findComponentByPersistentId(world, probeRootId) != nullptr
				? dynamic_cast<GLengine::MeshComponent*>(findComponentByPersistentId(world, probeRootId)) : nullptr;
		}

		// 5) Reparent: world-space mirror follows the new engine parent; undo
		//    returns the actor to the scene root; redo re-attaches it.
		{
			const std::size_t depthBefore = stack.getDepth();
			std::string error;
			std::unique_ptr<EditCommand> command = makeReparentEditorActorCommand(world, generation, *probeActor, hullComponent, scene.get(), &error);
			const CommandApplyResult applied = stack.push(std::move(command));
			glm::mat4 expectedWorld{ 1.0f };
			if (hullComponent != nullptr && probeRoot != nullptr)
			{
				expectedWorld = hullComponent->getWorldMatrix() * localMatrix(probeRoot->getRelativeTransform());
			}
			const bool appliedOk = applied.ok && depthBefore == stack.getDepth() - 1
				&& probeRoot != nullptr && probeRoot->getParent() == hullComponent
				&& probeMesh->getParent().get() == hullMesh.get()
				&& matricesNear(probeMesh->getModelMatrix(), expectedWorld)
				&& glmVecNear(probeRoot->getWorldPosition(), 1.5f, -1.5f, 0.0f);
			const bool undoOk = stack.undo() && probeRoot != nullptr && probeRoot->getParent() == nullptr
				&& probeMesh->getParent().get() == scene.get()
				&& matricesNear(probeMesh->getModelMatrix(), probeMesh->getParent().get() != nullptr ? probeRoot->getWorldMatrix() : glm::mat4{ 0.0f })
				&& glmVecNear(probeRoot->getWorldPosition(), 0.0f, -2.0f, 0.0f);
			const bool redoOk = stack.redo() && probeRoot != nullptr && probeRoot->getParent() == hullComponent
				&& probeMesh->getParent().get() == hullMesh.get()
				&& matricesNear(probeMesh->getModelMatrix(), expectedWorld);
			reparentOk = appliedOk && undoOk && redoOk;
		}

		// 6) Rejections: cycle, self, already attached, missing parent, empty
		//    name, no selection, read-only world. Rejected calls never touch the
		//    world, the stack or the dirty flag.
		stack.markSaved();
		const std::size_t frozenDepth = stack.getDepth();
		const bool dirtyBeforeRejections = stack.isDirty();
		{
			std::string error;
			const std::unique_ptr<EditCommand> cycle = makeReparentEditorActorCommand(world, generation, *rootActor, probeRoot, scene.get(), &error);
			cycleRejectedOk = cycle == nullptr && error == "reparent-cycle";
			std::string selfError;
			const std::unique_ptr<EditCommand> self = makeReparentEditorActorCommand(world, generation, *rootActor, rootComponent, scene.get(), &selfError);
			cycleRejectedOk = cycleRejectedOk && self == nullptr && selfError == "reparent-cycle";
			std::string alreadyError;
			const std::unique_ptr<EditCommand> already = makeReparentEditorActorCommand(world, generation, *probeActor, hullComponent, scene.get(), &alreadyError);
			cycleRejectedOk = cycleRejectedOk && already == nullptr && alreadyError == "already-attached-to-parent";
			GLengine::SceneComponent detached("Detached Parent");
			std::string missingError;
			const std::unique_ptr<EditCommand> missing = makeReparentEditorActorCommand(world, generation, *peerActor, &detached, scene.get(), &missingError);
			missingParentRejectedOk = missing == nullptr && missingError == "parent-not-in-world";
		}

		// 7) Read-only world and empty selection are rejected before any command.
		{
			GL_EDITOR::SelectionContext emptySelection{};
			EditorStructureTarget target{};
			std::string error;
			const bool emptyRejected = !resolveEditableEditorStructureTarget(emptySelection, world, true, &target, &error) && error == "no-selection";
			noSelectionRejectedOk = emptyRejected;

			GL_EDITOR::SelectionContext actorSelection{};
			actorSelection.kind = GL_EDITOR::SelectionKind::Actor;
			actorSelection.selectedActor = peerActor;
			actorSelection.label = "Peer Actor";
			target = EditorStructureTarget{};
			std::string readOnlyError;
			const bool readOnly = !resolveEditableEditorStructureTarget(actorSelection, world, false, &target, &readOnlyError) && readOnlyError == "world-read-only";
			readOnlyRejectedOk = readOnly;

			EditorStructureTarget resolved{};
			std::string resolvedError;
			const bool resolvedOk = resolveEditableEditorStructureTarget(actorSelection, world, true, &resolved, &resolvedError)
				&& resolved.actor == peerActor && resolved.persistentId == peerActorId && resolved.displayName == "Peer Actor";
			if (peerActor != nullptr && !resolvedOk)
			{
				readOnlyRejectedOk = false;
			}

			GL_EDITOR::SelectionContext componentSelection{};
			componentSelection.kind = GL_EDITOR::SelectionKind::Component;
			componentSelection.selectedActor = peerActor;
			componentSelection.selectedComponent = peerRoot;
			EditorStructureTarget componentTarget{};
			std::string componentError;
			const bool componentOk = resolveEditableEditorStructureTarget(componentSelection, world, true, &componentTarget, &componentError)
				&& componentTarget.actor == peerActor && componentTarget.persistentId == peerActorId;

			GL_EDITOR::SelectionContext objectSelection{};
			objectSelection.kind = GL_EDITOR::SelectionKind::Object;
			objectSelection.objectSelection.selectObject(childMirror, GL_EDITOR::SelectionSource::Viewport);
			EditorStructureTarget objectTarget{};
			std::string objectError;
			const bool objectOk = resolveEditableEditorStructureTarget(objectSelection, world, true, &objectTarget, &objectError)
				&& objectTarget.actor == childActor && objectTarget.persistentId == childActorId;

			GL_EDITOR::SelectionContext instancedSelection{};
			objectSelection.kind = GL_EDITOR::SelectionKind::None;
			objectSelection.objectSelection.clear(GL_EDITOR::SelectionSource::Script);
			const bool consistency = resolvedOk && componentOk && objectOk;
			if (!consistency)
			{
				readOnlyRejectedOk = false;
			}
		}

		// 8) Restoring a snapshot whose persistent ids already exist must fail
		//    without touching the world (no partial actors).
		{
			const std::size_t actorsBefore = countLevelActors(world);
			EditorStructureSnapshot existing{};
			std::string captureError;
			const bool captured = captureEditorActorSubtreeSnapshot(world, *peerActor, &existing, &captureError);
			std::string restoreError;
			const bool restored = restoreEditorStructureSnapshot(world, existing, scene.get(), &restoreError);
			duplicateIdRejectedOk = captured && !restored && restoreError == "persistent-id-collision"
				&& countLevelActors(world) == actorsBefore;
		}

		// 9) A command created under an old document generation is rejected on
		//    push and leaves the stack untouched.
		{
			GLengine::World staleWorld("Editor Structure Stale Probe");
			GLengine::Level* staleLevel = staleWorld.getPersistentLevel();
			if (staleLevel == nullptr)
			{
				staleLevel = &staleWorld.createPersistentLevel();
			}
			EditCommandStack staleStack{};
			const DocumentGeneration oldGeneration = sharedDocumentGeneration();
			std::unique_ptr<EditCommand> staleCommand = makeCreateEditorActorCommand(staleWorld, oldGeneration, "Stale Actor", nullptr);
			sharedDocumentGeneration() = nextDocumentGeneration(oldGeneration);
			const CommandApplyResult pushed = staleStack.push(std::move(staleCommand));
			staleGenerationRejectedOk = staleCommand == nullptr && !pushed.ok && pushed.reason == "stale-generation"
				&& staleStack.getDepth() == 0 && !staleStack.isDirty()
				&& staleLevel != nullptr && staleLevel->getActors().empty();
			sharedDocumentGeneration() = oldGeneration;
		}

		// 10) Every rejected call above kept the command stack and dirty flag as
		//     they were (markSaved happened before the rejection block).
		failedKeepsStackOk = stack.getDepth() == frozenDepth && stack.isDirty() == dirtyBeforeRejections && !stack.isDirty();

		// 11) P2-3: transform -> delete -> undo delete -> undo transform must
		//     still find the restored component (resolver by persistent id) and
		//     roll the transform back; redo re-applies both.
		{
			GLengine::World p23World("Editor Structure P2-3 Probe");
			GLengine::Level* p23Level = p23World.getPersistentLevel();
			if (p23Level == nullptr)
			{
				p23Level = &p23World.createPersistentLevel();
			}
			const std::shared_ptr<GLframework::Scene> p23Scene = std::make_shared<GLframework::Scene>();
			EditCommandStack p23Stack{};
			const std::shared_ptr<GLframework::Object> p23Mirror = std::make_shared<GLframework::Object>();
			p23Mirror->setName("P2-3 Mirror");
			p23Scene->addChild(p23Mirror);
			GLengine::Actor* p23Actor = nullptr;
			GLengine::LegacyObjectComponent* p23Component = nullptr;
			if (p23Level != nullptr)
			{
				GLengine::Actor& actor = p23Level->spawnActor<GLengine::Actor>("P2-3 Actor");
				actor.setPersistentId("actor:preset:editor-structure:p23:actor");
				GLengine::LegacyObjectComponent& component = actor.createComponent<GLengine::LegacyObjectComponent>(p23Mirror, "P2-3 Root");
				component.setPersistentId("component:preset:editor-structure:p23:root");
				actor.setRootComponent(&component);
				p23Mirror->setWorldMatrix(component.getWorldMatrix());
				p23Actor = &actor;
				p23Component = &component;
			}
			const GLengine::Transform p23Base = p23Component != nullptr ? p23Component->getRelativeTransform() : GLengine::Transform{};
			GLengine::Transform p23After = p23Base;
			p23After.location = GLengine::Vector3{ 3.0f, 4.0f, 5.0f };
			std::unique_ptr<EditCommand> transformCommand = p23Component != nullptr
				? makeSetRelativeTransformCommand(*p23Component, generation, RelativeTransformField::Location, p23Base, p23After) : nullptr;
			const CommandApplyResult transformApplied = p23Stack.push(std::move(transformCommand));
			const bool movedOk = transformApplied.ok && p23Component != nullptr
				&& vecNear(p23Component->getRelativeTransform().location, 3.0f, 4.0f, 5.0f)
				&& matricesNear(p23Mirror->getModelMatrix(), p23Component->getWorldMatrix());
			std::string deleteError;
			std::unique_ptr<EditCommand> deleteCommand = p23Actor != nullptr
				? makeDeleteEditorActorCommand(p23World, generation, *p23Actor, p23Scene.get(), &deleteError) : nullptr;
			const CommandApplyResult deleteApplied = p23Stack.push(std::move(deleteCommand));
			const bool deletedOk = deleteApplied.ok && p23Level != nullptr && p23Level->getActors().empty()
				&& p23Scene->getChildren().empty();
			const bool undoDeleteOk = p23Stack.undo() && p23Level != nullptr && p23Level->getActors().size() == 1
				&& p23Scene->getChildren().size() == 1;
			GLengine::Actor* p23RestoredActor = findEditorActorByPersistentId(p23World, "actor:preset:editor-structure:p23:actor");
			GLengine::SceneComponent* p23RestoredComponent = findComponentByPersistentId(p23World, "component:preset:editor-structure:p23:root");
			const bool restoredOk = p23RestoredActor != nullptr && p23RestoredComponent != nullptr
				&& p23RestoredComponent->getPersistentId() == "component:preset:editor-structure:p23:root"
				&& vecNear(static_cast<GLengine::LegacyObjectComponent*>(p23RestoredComponent)->getRelativeTransform().location, 3.0f, 4.0f, 5.0f);
			const bool undoTransformOk = p23Stack.undo() && p23RestoredComponent != nullptr
				&& vecNear(p23RestoredComponent->getRelativeTransform().location, p23Base.location.x, p23Base.location.y, p23Base.location.z)
				&& p23RestoredComponent->getWorldPosition().x == 0.0f && p23RestoredComponent->getWorldPosition().y == 0.0f && p23RestoredComponent->getWorldPosition().z == 0.0f;
			const bool redoTransformOk = p23Stack.redo() && p23RestoredComponent != nullptr
				&& vecNear(p23RestoredComponent->getRelativeTransform().location, 3.0f, 4.0f, 5.0f);
			const bool redoDeleteOk = p23Stack.redo() && p23Level != nullptr && p23Level->getActors().empty()
				&& p23Scene->getChildren().empty();
			const bool undoFinalOk = p23Stack.undo() && p23Level != nullptr && p23Level->getActors().size() == 1;
			undoAfterDeleteOk = movedOk && deletedOk && undoDeleteOk && restoredOk && undoTransformOk && redoTransformOk && redoDeleteOk && undoFinalOk;
		}

		// 12) Creating in an empty world: blank name falls back to a default and
		//     undo empties the world again.
		{
			GLengine::World emptyWorld("Editor Structure Empty Probe");
			GLengine::Level* emptyLevel = emptyWorld.getPersistentLevel();
			if (emptyLevel == nullptr)
			{
				emptyLevel = &emptyWorld.createPersistentLevel();
			}
			EditCommandStack emptyStack{};
			std::string error;
			std::unique_ptr<EditCommand> command = makeCreateEditorActorCommand(emptyWorld, generation, "   ", &error);
			const CommandApplyResult applied = emptyStack.push(std::move(command));
			GLengine::Actor* actor = findActorByName(emptyWorld, "Editor Actor");
			const bool createdOk = applied.ok && actor != nullptr && actor->getRootComponent() != nullptr
				&& actor->getRootComponent()->getName() == "Editor Actor Root"
				&& emptyLevel != nullptr && emptyLevel->getActors().size() == 1;
			const std::string actorId = actor != nullptr ? actor->getPersistentId() : std::string{};
			const bool undoOk = emptyStack.undo() && emptyLevel != nullptr && emptyLevel->getActors().empty();
			const bool redoOk = emptyStack.redo() && findActorByName(emptyWorld, "Editor Actor") != nullptr
				&& findEditorActorByPersistentId(emptyWorld, actorId) != nullptr;
			emptyWorldCreateOk = createdOk && undoOk && redoOk;
		}

		// 13) ISS-E40: structure commands count their deep EditorStructureSnapshot
		//     payload in byteSize() and are refused *before* apply() when the push
		//     would exceed the configured retention limits. A refused push must not
		//     apply, not push, not trim, and leave revisions / dirty / selection /
		//     world / mirrors untouched; the accepted history keeps working.
		bool budgetCountedOk = false;
		bool budgetRejectedOk = false;
		bool budgetNoStateChangeOk = false;
		bool budgetCommandLimitOk = false;
		bool budgetUndoStillWorksOk = false;
		{
			const std::size_t originalBudget = stack.byteBudgetLimit();
			const std::size_t originalCommandLimit = stack.commandLimit();
			std::string error;

			// 13a) byteSize reflects the deep payload: the Root subtree snapshot
			//      (Root + Child + the reparented Probe; names, persistentIds,
			//      retained mesh + legacy mirrors) is larger than its flat vector
			//      headers and larger than the 1-actor / 1-component Peer snapshot;
			//      Delete / Duplicate commands fold it in.
			EditorStructureSnapshot rootSnapshot{};
			std::string snapshotError;
			const bool rootSnapshotOk = captureEditorActorSubtreeSnapshot(world, *rootActor, &rootSnapshot, &snapshotError);
			EditorStructureSnapshot peerSnapshot{};
			const bool peerSnapshotOk = captureEditorActorSubtreeSnapshot(world, *peerActor, &peerSnapshot, &snapshotError);
			const std::size_t rootDeepBytes = editorStructureSnapshotByteSize(rootSnapshot);
			const std::size_t peerDeepBytes = editorStructureSnapshotByteSize(peerSnapshot);
			std::size_t flatBytes = sizeof(EditorStructureSnapshot) + rootSnapshot.actors.capacity() * sizeof(EditorStructureActorSnapshot);
			for (const EditorStructureActorSnapshot& actorSnapshot : rootSnapshot.actors)
			{
				flatBytes += actorSnapshot.components.capacity() * sizeof(EditorStructureComponentSnapshot);
			}
			const std::unique_ptr<EditCommand> deleteProbe = makeDeleteEditorActorCommand(world, generation, *rootActor, scene.get(), &error);
			const std::size_t deleteBytes = deleteProbe ? deleteProbe->byteSize() : 0;
			const std::unique_ptr<EditCommand> duplicateProbe = makeDuplicateEditorActorCommand(world, generation, *rootActor, scene.get(), &error);
			const std::size_t duplicateBytes = duplicateProbe ? duplicateProbe->byteSize() : 0;
			const std::unique_ptr<EditCommand> renameProbe = makeRenameEditorActorCommand(world, generation, *rootActor, "Root Actor Budget", &error);
			const std::size_t renameBytes = renameProbe ? renameProbe->byteSize() : 0;
			budgetCountedOk = rootSnapshotOk && peerSnapshotOk
				&& rootSnapshot.actors.size() >= 2 && rootSnapshot.actors.size() > peerSnapshot.actors.size()
				&& rootSnapshot.totalComponentCount >= 4 && rootSnapshot.totalComponentCount > peerSnapshot.totalComponentCount
				&& rootDeepBytes > flatBytes
				&& rootDeepBytes > peerDeepBytes
				&& deleteBytes >= rootDeepBytes + sizeof(void*)
				&& duplicateBytes >= rootDeepBytes + sizeof(void*)
				&& renameBytes > 0 && renameBytes < deleteBytes;

			// 13b) Small budget: every structure command is refused before apply.
			GL_EDITOR::SelectionContext budgetSelection{};
			budgetSelection.kind = GL_EDITOR::SelectionKind::Actor;
			budgetSelection.selectedActor = rootActor;
			budgetSelection.selectedComponent = hullComponent;
			budgetSelection.label = "Root Actor";
			(void)budgetSelection.objectSelection.selectObject(childMirror, GL_EDITOR::SelectionSource::Viewport);
			const std::size_t actorsBeforeBudget = countLevelActors(world);
			const std::size_t sceneBeforeBudget = scene->getChildren().size();
			const std::size_t depthBeforeBudget = stack.getDepth();
			const std::size_t redoBeforeBudget = stack.getRedoDepth();
			const std::uint64_t revisionBeforeBudget = stack.getStateRevision();
			const std::uint64_t serialBeforeBudget = stack.getOperationSerial();
			const bool dirtyBeforeBudget = stack.isDirty();
			const std::size_t trimmedBeforeBudget = stack.trimmedCount();
			const std::size_t bytesBeforeBudget = stack.byteBudget();
			const std::string rootNameBeforeBudget = rootActor != nullptr ? rootActor->getName() : std::string{};
			const GLengine::SceneComponent* probeParentBeforeBudget = probeRoot != nullptr ? probeRoot->getParent() : nullptr;
			const std::shared_ptr<GLframework::Object> hullParentBeforeBudget = hullMesh->getParent();
			stack.setByteBudget(64);
			const bool budgetSet = stack.byteBudgetLimit() == 64;
			const auto pushRejected = [&stack](std::unique_ptr<EditCommand> command, const char* expectedReason, std::string* observedReason) -> bool
			{
				if (!command)
				{
					return false;
				}
				const CommandApplyResult refused = stack.push(std::move(command));
				if (observedReason != nullptr)
				{
					*observedReason = refused.reason;
				}
				return !refused.ok && refused.reason == expectedReason;
			};
			std::string reasonCreate;
			std::string reasonDuplicate;
			std::string reasonRename;
			std::string reasonDelete;
			std::string reasonReparent;
			bool rejectedAll = budgetSet;
			rejectedAll = pushRejected(makeCreateEditorActorCommand(world, generation, "Budget Probe", &error), "structure-budget-exceeded", &reasonCreate) && rejectedAll;
			rejectedAll = pushRejected(makeDuplicateEditorActorCommand(world, generation, *rootActor, scene.get(), &error), "structure-budget-exceeded", &reasonDuplicate) && rejectedAll;
			rejectedAll = pushRejected(makeRenameEditorActorCommand(world, generation, *rootActor, "Budget Renamed", &error), "structure-budget-exceeded", &reasonRename) && rejectedAll;
			rejectedAll = pushRejected(makeDeleteEditorActorCommand(world, generation, *rootActor, scene.get(), &error), "structure-budget-exceeded", &reasonDelete) && rejectedAll;
			rejectedAll = pushRejected(makeReparentEditorActorCommand(world, generation, *probeActor, peerRoot, scene.get(), &error), "structure-budget-exceeded", &reasonReparent) && rejectedAll;

			// Command count limit: restore the byte budget, cap the count at the
			// current depth, and check the structured count refusal.
			stack.setByteBudget(originalBudget);
			stack.setCommandLimit(depthBeforeBudget);
			std::string reasonCount;
			const bool countRefused = pushRejected(makeCreateEditorActorCommand(world, generation, "Budget Count Probe", &error), "structure-command-limit-exceeded", &reasonCount)
				&& stack.commandLimit() == depthBeforeBudget && stack.byteBudgetLimit() == originalBudget
				&& countLevelActors(world) == actorsBeforeBudget && stack.getDepth() == depthBeforeBudget;
			budgetCommandLimitOk = countRefused;
			stack.setCommandLimit(originalCommandLimit);
			stack.setByteBudget(originalBudget);

			const bool limitsRestored = stack.byteBudgetLimit() == originalBudget && stack.commandLimit() == originalCommandLimit;
			const bool stackSame = stack.getDepth() == depthBeforeBudget && stack.getRedoDepth() == redoBeforeBudget
				&& stack.getStateRevision() == revisionBeforeBudget && stack.getOperationSerial() == serialBeforeBudget
				&& stack.isDirty() == dirtyBeforeBudget && stack.trimmedCount() == trimmedBeforeBudget
				&& stack.byteBudget() == bytesBeforeBudget;
			const bool worldSame = countLevelActors(world) == actorsBeforeBudget && scene->getChildren().size() == sceneBeforeBudget
				&& rootActor != nullptr && rootActor->getName() == rootNameBeforeBudget
				&& findActorByName(world, "Budget Probe") == nullptr && findActorByName(world, "Budget Count Probe") == nullptr
				&& findActorByName(world, "Root Actor Budget") == nullptr && findActorByName(world, "Budget Renamed") == nullptr
				&& probeRoot != nullptr && probeRoot->getParent() == probeParentBeforeBudget
				&& hullMesh->getParent().get() == hullParentBeforeBudget.get()
				&& allPersistentIdsUnique(world);
			const bool selectionSame = budgetSelection.kind == GL_EDITOR::SelectionKind::Actor
				&& budgetSelection.selectedActor == rootActor && budgetSelection.selectedComponent == hullComponent
				&& budgetSelection.label == "Root Actor"
				&& budgetSelection.objectSelection.primaryObject().get() == childMirror.get()
				&& budgetSelection.objectSelection.selectionCount() == 1;
			budgetRejectedOk = rejectedAll && budgetCommandLimitOk;
			budgetNoStateChangeOk = stackSame && worldSame && selectionSame && limitsRestored;

			// 13c) After the refused pushes the accepted history still undoes and
			//      redoes (limits restored): the top entry is the reparent command.
			const bool undoOk = stack.undo() && probeRoot != nullptr && probeRoot->getParent() == nullptr
				&& stack.getDepth() == depthBeforeBudget - 1 && stack.isDirty();
			const bool redoOk = stack.redo() && probeRoot != nullptr && probeRoot->getParent() == probeParentBeforeBudget
				&& stack.getDepth() == depthBeforeBudget && stack.getStateRevision() == revisionBeforeBudget
				&& !stack.isDirty() && stack.getOperationSerial() == serialBeforeBudget + 2;
			budgetUndoStillWorksOk = undoOk && redoOk && stack.trimmedCount() == trimmedBeforeBudget;
		}

		// 14) ISS-E41 / F6-6: F6 structure commands (create / duplicate / rename /
		//     reparent / delete) survive a real text save + reopen and a full
		//     SceneAssetWorldBuilder rebuild. F6 only touches the World, so
		//     captureWorldTransformsIntoDocument has to write the new rows, the
		//     explicit persistent ids and the [scene.ids] high-water marks; this
		//     probe drives the same EditorDocument / EditCommandStack path the
		//     editor uses and then reopens through a second EditorDocument.
		bool createdSavedReopenedOk = false;
		bool duplicatedSavedReopenedOk = false;
		bool renamedSavedReopenedOk = false;
		bool reparentSavedReopenedOk = false;
		bool deletedStaysDeletedOk = false;
		bool reopenIdsMonotonicOk = false;
		bool reopenPropertyUndoOk = false;
		bool legacyRowsStableOk = false;
		{
			using GLengine::Actor;
			using GLengine::SceneComponent;
			using GLengine::Serialization::SceneAsset;
			using GLengine::Serialization::SceneAssetBinaryArchive;
			using GLengine::Serialization::SceneAssetBuildStats;
			using GLengine::Serialization::SceneAssetComponent;
			using GLengine::Serialization::SceneAssetLight;
			using GLengine::Serialization::SceneAssetObject;
			using GLengine::Serialization::SceneAssetWorldBuilder;
			using GLengine::World;

			const std::string saveProbePath = "out/editor_structure_save_probe.scene";
			const std::string growProbePath = "out/editor_structure_save_probe_grow.scene";

			const std::string f66AnchorId = GLengine::makePersistentId("component", GLengine::PersistentIdSource::EditorCreatedGenerated, "editor-structure", { "probe", "legacy-anchor" });
			const std::string f66TipId = GLengine::makePersistentId("component", GLengine::PersistentIdSource::EditorCreatedGenerated, "editor-structure", { "probe", "legacy-tip" });
			const std::string f66DeleteAnchorId = GLengine::makePersistentId("component", GLengine::PersistentIdSource::EditorCreatedGenerated, "editor-structure", { "probe", "legacy-delete-anchor" });
			const std::string f66CreatedAnchorId = GLengine::makePersistentId("component", GLengine::PersistentIdSource::EditorCreatedGenerated, "editor-structure", { "probe", "created-anchor" });

			const auto rowById = [](const SceneAsset& asset, int id) -> const SceneAssetObject*
			{
				for (const SceneAssetObject& row : asset.objects)
				{
					if (row.id == id)
					{
						return &row;
					}
				}
				return nullptr;
			};
			const auto rowByActorId = [](const SceneAsset& asset, const std::string& actorPersistentId) -> const SceneAssetObject*
			{
				if (actorPersistentId.empty())
				{
					return nullptr;
				}
				for (const SceneAssetObject& row : asset.objects)
				{
					if (row.actorPersistentId == actorPersistentId)
					{
						return &row;
					}
				}
				return nullptr;
			};
			const auto componentRowById = [](const SceneAsset& asset, const std::string& persistentId) -> const SceneAssetComponent*
			{
				if (persistentId.empty())
				{
					return nullptr;
				}
				for (const SceneAssetComponent& row : asset.components)
				{
					if (row.persistentId == persistentId)
					{
						return &row;
					}
				}
				return nullptr;
			};
			const auto countRowsOwnedBy = [](const SceneAsset& asset, int ownerId) -> int
			{
				int count = 0;
				for (const SceneAssetComponent& row : asset.components)
				{
					if (row.ownerId == ownerId)
					{
						++count;
					}
				}
				return count;
			};

			// --- Probe A: a legacy document (no explicit id fields) goes through
			//     every F6 structure edit before being saved and reopened.
			EditTransactionLog saveTx{};
			EditorDocument saveDoc(&saveTx);
			std::string saveError;
			const bool saveDocReady = saveDoc.newDocument("Editor Structure Save Probe", &saveError);
			SceneAsset& saveAsset = saveDoc.sceneAsset();
			if (saveDocReady)
			{
				SceneAssetObject legacyRootRow{};
				legacyRootRow.id = 1;
				legacyRootRow.className = "Object";
				legacyRootRow.name = "Legacy Root";
				legacyRootRow.position = GLengine::Vector3{ 2.0f, 0.0f, -1.0f };
				legacyRootRow.rotation = GLengine::Vector3{ 0.0f, 15.0f, 0.0f };
				saveAsset.objects.push_back(legacyRootRow);

				SceneAssetObject legacyChildRow{};
				legacyChildRow.id = 2;
				legacyChildRow.className = "Object";
				legacyChildRow.name = "Legacy Child";
				legacyChildRow.parent = 1;
				legacyChildRow.position = GLengine::Vector3{ 0.0f, 1.0f, 0.0f };
				saveAsset.objects.push_back(legacyChildRow);

				SceneAssetObject legacyDeleteRow{};
				legacyDeleteRow.id = 3;
				legacyDeleteRow.className = "Object";
				legacyDeleteRow.name = "Legacy Delete Me";
				legacyDeleteRow.position = GLengine::Vector3{ 5.0f, 0.0f, 0.0f };
				saveAsset.objects.push_back(legacyDeleteRow);

				SceneAssetObject legacyReparentRow{};
				legacyReparentRow.id = 4;
				legacyReparentRow.className = "Object";
				legacyReparentRow.name = "Legacy Reparent Me";
				legacyReparentRow.position = GLengine::Vector3{ 0.0f, 0.0f, 3.0f };
				saveAsset.objects.push_back(legacyReparentRow);

				SceneAssetComponent legacyAnchorRow{};
				legacyAnchorRow.index = 1;
				legacyAnchorRow.ownerKind = "object";
				legacyAnchorRow.ownerId = 1;
				legacyAnchorRow.persistentId = f66AnchorId;
				legacyAnchorRow.name = "Legacy Anchor";
				legacyAnchorRow.position = GLengine::Vector3{ 0.5f, 0.0f, 0.0f };
				saveAsset.components.push_back(legacyAnchorRow);

				SceneAssetComponent legacyTipRow{};
				legacyTipRow.index = 2;
				legacyTipRow.ownerKind = "object";
				legacyTipRow.ownerId = 1;
				legacyTipRow.persistentId = f66TipId;
				legacyTipRow.parentPersistentId = f66AnchorId;
				legacyTipRow.name = "Legacy Tip";
				legacyTipRow.position = GLengine::Vector3{ 0.0f, 0.25f, 0.0f };
				saveAsset.components.push_back(legacyTipRow);

				SceneAssetComponent legacyDeleteAnchorRow{};
				legacyDeleteAnchorRow.index = 3;
				legacyDeleteAnchorRow.ownerKind = "object";
				legacyDeleteAnchorRow.ownerId = 3;
				legacyDeleteAnchorRow.persistentId = f66DeleteAnchorId;
				legacyDeleteAnchorRow.name = "Legacy Delete Anchor";
				legacyDeleteAnchorRow.position = GLengine::Vector3{ 0.0f, 1.0f, 0.0f };
				saveAsset.components.push_back(legacyDeleteAnchorRow);

				saveAsset.hasIds = true;
				saveAsset.ids.nextObject = 5;
				saveAsset.ids.nextLight = 1;
				saveAsset.ids.nextCamera = 1;
			}

			World saveWorld("Editor Structure Save Probe World");
			SceneAssetBuildStats saveBuildStats{};
			std::string saveBuildError;
			const bool saveBuilt = saveDocReady && SceneAssetWorldBuilder::build(saveAsset, saveWorld, &saveBuildStats, &saveBuildError);
			Actor* legacyRoot = saveBuilt ? findActorByName(saveWorld, "Legacy Root") : nullptr;
			Actor* legacyDeleteMe = saveBuilt ? findActorByName(saveWorld, "Legacy Delete Me") : nullptr;
			Actor* legacyReparentMe = saveBuilt ? findActorByName(saveWorld, "Legacy Reparent Me") : nullptr;
			const std::string legacyRootActorId = legacyRoot != nullptr ? legacyRoot->getPersistentId() : std::string{};
			const std::string legacyReparentActorId = legacyReparentMe != nullptr ? legacyReparentMe->getPersistentId() : std::string{};
			const std::string legacyDeleteActorId = legacyDeleteMe != nullptr ? legacyDeleteMe->getPersistentId() : std::string{};

			EditCommandStack saveStack{};
			const DocumentGeneration f66Generation = sharedDocumentGeneration();
			Actor* created = nullptr;
			Actor* dup = nullptr;
			Actor* persisted = nullptr;
			std::string createdActorId{};
			std::string createdRootId{};
			std::string dupActorId{};
			std::string dupRootId{};
			std::string dupAnchorId{};
			std::string persistedActorId{};
			bool saveCommandsOk = false;
			if (saveBuilt && legacyRoot != nullptr && legacyDeleteMe != nullptr && legacyReparentMe != nullptr)
			{
				std::string error;
				saveCommandsOk = true;

				// Create "Created Actor" with a non-root plain SceneComponent and a
				// root transform that differs from its presets.
				{
					const CommandApplyResult pushed = saveStack.push(makeCreateEditorActorCommand(saveWorld, f66Generation, "Created Actor", &error));
					saveCommandsOk = saveCommandsOk && pushed.ok;
				}
				created = findActorByName(saveWorld, "Created Actor");
				if (created != nullptr && created->getRootComponent() != nullptr)
				{
					createdActorId = created->getPersistentId();
					createdRootId = created->getRootComponent()->getPersistentId();
					SceneComponent& createdAnchor = created->createComponent<SceneComponent>("Created Anchor");
					createdAnchor.setPersistentId(f66CreatedAnchorId);
					createdAnchor.attachTo(created->getRootComponent());
					GLengine::Transform anchorTransform = createdAnchor.getRelativeTransform();
					anchorTransform.location = GLengine::Vector3{ 0.0f, 0.5f, 0.0f };
					createdAnchor.setRelativeTransform(anchorTransform);
					GLengine::Transform createdRootTransform = created->getRootComponent()->getRelativeTransform();
					createdRootTransform.location = GLengine::Vector3{ 1.5f, 0.25f, 2.5f };
					createdRootTransform.rotation = GLengine::Vector3{ 0.0f, 45.0f, 0.0f };
					createdRootTransform.scale = GLengine::Vector3{ 1.0f, 1.0f, 1.0f };
					created->getRootComponent()->setRelativeTransform(createdRootTransform);
				}

				// Rename the freshly created actor, reparent a legacy actor under
				// the legacy root, then duplicate the renamed actor.
				if (created != nullptr)
				{
					{
						const CommandApplyResult pushed = saveStack.push(makeRenameEditorActorCommand(saveWorld, f66Generation, *created, "Renamed Created Actor", &error));
						saveCommandsOk = saveCommandsOk && pushed.ok;
					}
					if (legacyRoot->getRootComponent() != nullptr)
					{
						const CommandApplyResult pushed = saveStack.push(makeReparentEditorActorCommand(saveWorld, f66Generation, *legacyReparentMe, legacyRoot->getRootComponent(), scene.get(), &error));
						saveCommandsOk = saveCommandsOk && pushed.ok;
					}
					{
						const CommandApplyResult pushed = saveStack.push(makeDuplicateEditorActorCommand(saveWorld, f66Generation, *created, scene.get(), &error));
						saveCommandsOk = saveCommandsOk && pushed.ok;
					}
				}
				dup = findActorByName(saveWorld, "Renamed Created Actor Copy");
				if (dup != nullptr && dup->getRootComponent() != nullptr)
				{
					dupActorId = dup->getPersistentId();
					dupRootId = dup->getRootComponent()->getPersistentId();
					for (const auto& component : dup->getComponents())
					{
						auto* sceneComponent = dynamic_cast<SceneComponent*>(component.get());
						if (sceneComponent != nullptr && sceneComponent != dup->getRootComponent())
						{
							dupAnchorId = sceneComponent->getPersistentId();
							break;
						}
					}
					GLengine::Transform dupRootTransform = dup->getRootComponent()->getRelativeTransform();
					dupRootTransform.location = GLengine::Vector3{ 1.5f, 1.25f, 2.5f };
					dup->getRootComponent()->setRelativeTransform(dupRootTransform);
				}

				// An F6-created actor that stays persisted for the reopen, used
				// below to prove deleting the highest persisted id never recycles it.
				{
					const CommandApplyResult pushed = saveStack.push(makeCreateEditorActorCommand(saveWorld, f66Generation, "Persisted To Delete", &error));
					saveCommandsOk = saveCommandsOk && pushed.ok;
				}
				persisted = findActorByName(saveWorld, "Persisted To Delete");
				if (persisted != nullptr)
				{
					persistedActorId = persisted->getPersistentId();
				}

				// Create + delete before capture: never written. Delete a legacy
				// actor that is already persisted: its row and component row go.
				{
					const CommandApplyResult pushed = saveStack.push(makeCreateEditorActorCommand(saveWorld, f66Generation, "Deleted Created Actor", &error));
					saveCommandsOk = saveCommandsOk && pushed.ok;
				}
				Actor* deletedCreated = findActorByName(saveWorld, "Deleted Created Actor");
				if (deletedCreated != nullptr)
				{
					const CommandApplyResult pushed = saveStack.push(makeDeleteEditorActorCommand(saveWorld, f66Generation, *deletedCreated, scene.get(), &error));
					saveCommandsOk = saveCommandsOk && pushed.ok;
				}
				{
					const CommandApplyResult pushed = saveStack.push(makeDeleteEditorActorCommand(saveWorld, f66Generation, *legacyDeleteMe, scene.get(), &error));
					saveCommandsOk = saveCommandsOk && pushed.ok;
				}
				saveCommandsOk = saveCommandsOk
					&& findActorByName(saveWorld, "Deleted Created Actor") == nullptr
					&& findEditorActorByPersistentId(saveWorld, legacyDeleteActorId) == nullptr;
			}

			WorldTransformWriteBackStats saveStats{};
			bool saveCaptured = false;
			if (saveBuilt && saveCommandsOk)
			{
				saveStats = captureWorldTransformsIntoDocument(saveWorld, saveAsset);
				saveCaptured = true;
			}
			const std::string savedText = saveAsset.toText();

			bool savedBinaryOk = false;
			if (saveCaptured)
			{
				std::vector<uint8_t> bytes{};
				std::string binaryError;
				SceneAsset binaryAsset{};
				savedBinaryOk = SceneAssetBinaryArchive::toBytes(saveAsset, bytes, &binaryError)
					&& SceneAssetBinaryArchive::fromBytes(bytes, binaryAsset, &binaryError)
					&& binaryAsset == saveAsset;
			}

			saveDoc.markDirty();
			const bool saved = saveCaptured && saveDoc.save(saveProbePath, &saveError);

			EditTransactionLog reopenTx{};
			EditorDocument reopenDoc(&reopenTx);
			std::string reopenError;
			const bool reopened = saved && reopenDoc.open(saveProbePath, &reopenError);
			const SceneAsset& loadedAsset = reopenDoc.sceneAsset();
			const bool loadedEquals = reopened && loadedAsset == saveAsset;
			World reopenWorld("Editor Structure Save Probe Reopened");
			SceneAssetBuildStats reopenStats{};
			std::string reopenBuildError;
			const bool reopenedBuilt = loadedEquals && SceneAssetWorldBuilder::build(loadedAsset, reopenWorld, &reopenStats, &reopenBuildError);

			const SceneAssetObject* row1 = rowById(saveAsset, 1);
			const SceneAssetObject* row2 = rowById(saveAsset, 2);
			const SceneAssetObject* row3 = rowById(saveAsset, 3);
			const SceneAssetObject* row4 = rowById(saveAsset, 4);
			const SceneAssetObject* row5 = rowById(saveAsset, 5);
			const SceneAssetObject* row6 = rowById(saveAsset, 6);
			const SceneAssetObject* row7 = rowById(saveAsset, 7);
			const SceneAssetComponent* anchorRow = componentRowById(saveAsset, f66AnchorId);
			const SceneAssetComponent* tipRow = componentRowById(saveAsset, f66TipId);
			const SceneAssetComponent* createdAnchorRow = componentRowById(saveAsset, f66CreatedAnchorId);
			const SceneAssetComponent* dupAnchorRow = componentRowById(saveAsset, dupAnchorId);

			const bool saveRowsOk = saveCaptured
				&& saveAsset.objects.size() == 6u
				&& row1 != nullptr && row1->id == 1 && row1->name == "Legacy Root" && row1->parent == 0
				&& row1->actorPersistentId.empty() && row1->rootPersistentId.empty()
				&& row2 != nullptr && row2->id == 2 && row2->name == "Legacy Child" && row2->parent == 1
				&& row2->actorPersistentId.empty() && row2->rootPersistentId.empty()
				&& row3 == nullptr
				&& row4 != nullptr && row4->id == 4 && row4->name == "Legacy Reparent Me" && row4->parent == 1
				&& row4->actorPersistentId.empty() && row4->rootPersistentId.empty()
				&& saveAsset.hasIds && saveAsset.ids.nextObject == 8
				&& saveAsset.ids.nextLight == 1 && saveAsset.ids.nextCamera == 1
				&& saveStats.objectsSynced == 3 && saveStats.objectsRemoved == 1 && saveStats.objectsAdded == 3
				&& saveStats.componentsSynced == 4 && saveStats.componentsMissing == 1
				&& saveStats.lightsSynced == 0 && saveStats.lightsMissing == 0 && saveStats.camerasSkipped == 0
				&& saveAsset.components.size() == 4u
				&& countRowsOwnedBy(saveAsset, 1) == 2 && countRowsOwnedBy(saveAsset, 3) == 0
				&& countRowsOwnedBy(saveAsset, 5) == 1 && countRowsOwnedBy(saveAsset, 6) == 1
				&& anchorRow != nullptr && anchorRow->index == 1 && anchorRow->ownerKind == "object" && anchorRow->ownerId == 1
				&& anchorRow->parentPersistentId.empty() && anchorRow->name == "Legacy Anchor"
				&& tipRow != nullptr && tipRow->index == 2 && tipRow->ownerKind == "object" && tipRow->ownerId == 1
				&& tipRow->parentPersistentId == f66AnchorId && tipRow->name == "Legacy Tip"
				&& componentRowById(saveAsset, f66DeleteAnchorId) == nullptr
				&& createdAnchorRow != nullptr && createdAnchorRow->ownerKind == "object" && createdAnchorRow->ownerId == 5
				&& createdAnchorRow->parentPersistentId.empty() && createdAnchorRow->name == "Created Anchor"
				&& vecNear(createdAnchorRow->position, 0.0f, 0.5f, 0.0f)
				&& dupAnchorRow != nullptr && dupAnchorRow->ownerKind == "object" && dupAnchorRow->ownerId == 6
				&& dupAnchorRow->parentPersistentId.empty() && dupAnchorRow->name == "Created Anchor"
				&& vecNear(dupAnchorRow->position, 0.0f, 0.5f, 0.0f);

			const bool createdRowOk = row5 != nullptr && row5->id == 5 && row5->className == "Object"
				&& row5->name == "Renamed Created Actor" && row5->parent == 0
				&& vecNear(row5->position, 1.5f, 0.25f, 2.5f)
				&& vecNear(row5->rotation, 0.0f, 45.0f, 0.0f)
				&& !createdActorId.empty() && row5->actorPersistentId == createdActorId
				&& !createdRootId.empty() && row5->rootPersistentId == createdRootId;
			const bool dupRowOk = row6 != nullptr && row6->id == 6 && row6->className == "Object"
				&& row6->name == "Renamed Created Actor Copy" && row6->parent == 0
				&& vecNear(row6->position, 1.5f, 1.25f, 2.5f)
				&& !dupActorId.empty() && row6->actorPersistentId == dupActorId
				&& !dupRootId.empty() && row6->rootPersistentId == dupRootId
				&& dupActorId != createdActorId && dupRootId != createdRootId
				&& !dupAnchorId.empty() && dupAnchorId != f66CreatedAnchorId;
			const bool persistedRowOk = row7 != nullptr && row7->id == 7 && row7->name == "Persisted To Delete"
				&& row7->parent == 0 && !persistedActorId.empty() && row7->actorPersistentId == persistedActorId;
			const bool savedTextOk = savedText.find(std::string("actorPersistentId=") + createdActorId) != std::string::npos
				&& savedText.find(std::string("rootPersistentId=") + createdRootId) != std::string::npos
				&& savedText.find(std::string("actorPersistentId=") + dupActorId) != std::string::npos
				&& savedText.find("[scene.ids]") != std::string::npos
				&& savedText.find("next.object=8") != std::string::npos
				&& savedText.find("Legacy Delete Me") == std::string::npos
				&& savedText.find("Legacy Delete Anchor") == std::string::npos
				&& savedText.find("Deleted Created Actor") == std::string::npos;
			const bool savedOk = saveBuilt && saveCommandsOk && saveRowsOk && createdRowOk && dupRowOk && persistedRowOk
				&& savedTextOk && savedBinaryOk && saved && loadedEquals && reopenedBuilt
				&& reopenStats.idsNextAvailable == "object=8,light=1,camera=1";

			// Reopen: every actor, component, transform, parent link and explicit
			// persistent id has to be rebuilt from the text document.
			Actor* reopenedCreated = reopenedBuilt && !createdActorId.empty() ? findEditorActorByPersistentId(reopenWorld, createdActorId) : nullptr;
			SceneComponent* reopenedCreatedRoot = reopenedCreated != nullptr ? reopenedCreated->getRootComponent() : nullptr;
			SceneComponent* reopenedCreatedAnchor = reopenedBuilt ? findComponentByPersistentId(reopenWorld, f66CreatedAnchorId) : nullptr;
			Actor* reopenedDup = reopenedBuilt && !dupActorId.empty() ? findEditorActorByPersistentId(reopenWorld, dupActorId) : nullptr;
			SceneComponent* reopenedDupRoot = reopenedDup != nullptr ? reopenedDup->getRootComponent() : nullptr;
			SceneComponent* reopenedDupAnchor = reopenedBuilt && !dupAnchorId.empty() ? findComponentByPersistentId(reopenWorld, dupAnchorId) : nullptr;
			Actor* reopenedReparent = reopenedBuilt && !legacyReparentActorId.empty() ? findEditorActorByPersistentId(reopenWorld, legacyReparentActorId) : nullptr;
			Actor* reopenedLegacyRoot = reopenedBuilt && !legacyRootActorId.empty() ? findEditorActorByPersistentId(reopenWorld, legacyRootActorId) : nullptr;

			createdSavedReopenedOk = savedOk
				&& reopenedCreated != nullptr && reopenedCreatedRoot != nullptr
				&& reopenedCreated->getName() == "Renamed Created Actor"
				&& reopenedCreatedRoot->getPersistentId() == createdRootId
				&& reopenedCreatedRoot->getParent() == nullptr
				&& vecNear(reopenedCreatedRoot->getRelativeTransform().location, 1.5f, 0.25f, 2.5f)
				&& vecNear(reopenedCreatedRoot->getRelativeTransform().rotation, 0.0f, 45.0f, 0.0f)
				&& vecNear(reopenedCreatedRoot->getRelativeTransform().scale, 1.0f, 1.0f, 1.0f)
				&& reopenedCreatedAnchor != nullptr
				&& reopenedCreatedAnchor->getOwner() == reopenedCreated
				&& reopenedCreatedAnchor->getParent() == reopenedCreatedRoot
				&& reopenedCreatedAnchor->getName() == "Created Anchor"
				&& vecNear(reopenedCreatedAnchor->getRelativeTransform().location, 0.0f, 0.5f, 0.0f);

			renamedSavedReopenedOk = savedOk
				&& reopenedCreated != nullptr && reopenedCreated->getName() == "Renamed Created Actor"
				&& row5 != nullptr && row5->name == "Renamed Created Actor"
				&& reopenedCreated->getPersistentId() == createdActorId;

			reparentSavedReopenedOk = savedOk
				&& row4 != nullptr && row4->parent == 1
				&& reopenedReparent != nullptr && reopenedLegacyRoot != nullptr
				&& reopenedReparent->getRootComponent() != nullptr
				&& reopenedLegacyRoot->getRootComponent() != nullptr
				&& reopenedReparent->getRootComponent()->getParent() == reopenedLegacyRoot->getRootComponent()
				&& vecNear(reopenedReparent->getRootComponent()->getRelativeTransform().location, 0.0f, 0.0f, 3.0f)
				&& vecNear(reopenedLegacyRoot->getRootComponent()->getRelativeTransform().location, 2.0f, 0.0f, -1.0f);

			deletedStaysDeletedOk = savedOk
				&& row3 == nullptr
				&& rowByActorId(saveAsset, legacyDeleteActorId) == nullptr
				&& componentRowById(saveAsset, f66DeleteAnchorId) == nullptr
				&& saveStats.objectsRemoved == 1
				&& reopened
				&& findEditorActorByPersistentId(reopenWorld, legacyDeleteActorId) == nullptr
				&& findActorByName(reopenWorld, "Legacy Delete Me") == nullptr
				&& findComponentByPersistentId(reopenWorld, f66DeleteAnchorId) == nullptr
				&& findActorByName(reopenWorld, "Deleted Created Actor") == nullptr
				&& savedText.find("Legacy Delete Me") == std::string::npos;

			// Duplicate reopen: actor, root, cloned non-root component, source link.
			duplicatedSavedReopenedOk = savedOk
				&& reopenedDup != nullptr && reopenedDupRoot != nullptr
				&& reopenedDup->getName() == "Renamed Created Actor Copy"
				&& reopenedDupRoot->getPersistentId() == dupRootId
				&& reopenedDupRoot->getParent() == nullptr
				&& vecNear(reopenedDupRoot->getRelativeTransform().location, 1.5f, 1.25f, 2.5f)
				&& vecNear(reopenedDupRoot->getRelativeTransform().rotation, 0.0f, 45.0f, 0.0f)
				&& reopenedDupAnchor != nullptr
				&& reopenedDupAnchor->getOwner() == reopenedDup
				&& reopenedDupAnchor->getParent() == reopenedDupRoot
				&& reopenedDupAnchor->getName() == "Created Anchor"
				&& vecNear(reopenedDupAnchor->getRelativeTransform().location, 0.0f, 0.5f, 0.0f)
				&& allPersistentIdsUnique(reopenWorld);

			// Reopen property commands: SetRelativeTransform resolves the rebuilt
			// created and duplicated roots by persistentId and undo/redo through
			// an empty stack.
			{
				bool propertyUndoOk = false;
				if (reopenedBuilt && reopenedCreatedRoot != nullptr && reopenedDupRoot != nullptr)
				{
					EditCommandStack propStack{};
					const DocumentGeneration propGeneration = sharedDocumentGeneration();
					bool ok = true;
					{
						const GLengine::Transform beforeTransform = reopenedCreatedRoot->getRelativeTransform();
						GLengine::Transform afterTransform = beforeTransform;
						afterTransform.location = GLengine::Vector3{ 2.0f, 0.75f, 3.5f };
						const CommandApplyResult pushed = propStack.push(makeSetRelativeTransformCommand(
							*reopenedCreatedRoot, propGeneration, RelativeTransformField::Location, beforeTransform, afterTransform));
						ok = ok && pushed.ok && propStack.getDepth() == 1u && propStack.isDirty()
							&& vecNear(reopenedCreatedRoot->getRelativeTransform().location, 2.0f, 0.75f, 3.5f);
						ok = ok && propStack.undo() && propStack.getDepth() == 0u && !propStack.isDirty()
							&& vecNear(reopenedCreatedRoot->getRelativeTransform().location, 1.5f, 0.25f, 2.5f);
						ok = ok && propStack.redo() && propStack.getDepth() == 1u
							&& vecNear(reopenedCreatedRoot->getRelativeTransform().location, 2.0f, 0.75f, 3.5f);
					}
					{
						const GLengine::Transform beforeTransform = reopenedDupRoot->getRelativeTransform();
						GLengine::Transform afterTransform = beforeTransform;
						afterTransform.location = GLengine::Vector3{ 2.0f, 1.25f, 3.5f };
						const CommandApplyResult pushed = propStack.push(makeSetRelativeTransformCommand(
							*reopenedDupRoot, propGeneration, RelativeTransformField::Location, beforeTransform, afterTransform));
						ok = ok && pushed.ok && propStack.getDepth() == 2u && propStack.isDirty()
							&& vecNear(reopenedDupRoot->getRelativeTransform().location, 2.0f, 1.25f, 3.5f);
						ok = ok && propStack.undo() && propStack.getDepth() == 1u && propStack.isDirty()
							&& vecNear(reopenedDupRoot->getRelativeTransform().location, 1.5f, 1.25f, 2.5f);
						ok = ok && propStack.redo() && propStack.getDepth() == 2u
							&& vecNear(reopenedDupRoot->getRelativeTransform().location, 2.0f, 1.25f, 3.5f);
					}
					propertyUndoOk = ok;
				}
				reopenPropertyUndoOk = propertyUndoOk;
			}

			// Reopen ids stay monotonic: a new actor gets the loaded [scene.ids]
			// high-water mark, a duplicate the next one, and deleting the highest
			// persisted id does not recycle it into a later capture.
			{
				bool monotonicOk = false;
				if (reopenedBuilt && loadedEquals)
				{
					EditCommandStack growStack{};
					std::string growError;
					bool growOk = loadedAsset.hasIds && loadedAsset.ids.nextObject == 8;
					{
						const CommandApplyResult pushed = growStack.push(makeCreateEditorActorCommand(reopenWorld, f66Generation, "Reopen Created Actor", &growError));
						growOk = growOk && pushed.ok;
					}
					Actor* growActor = findActorByName(reopenWorld, "Reopen Created Actor");
					growOk = growOk && growActor != nullptr && growActor->getRootComponent() != nullptr;
					const std::string growActorId = growActor != nullptr ? growActor->getPersistentId() : std::string{};
					const std::string growRootId = growActor != nullptr && growActor->getRootComponent() != nullptr ? growActor->getRootComponent()->getPersistentId() : std::string{};
					growOk = growOk
						&& growActorId.find("actor:editor-created:editor-structure:actor-") == 0
						&& growRootId.find("component:editor-created:editor-structure:actor-") == 0
						&& growRootId.find(":root") != std::string::npos;
					if (growActor != nullptr)
					{
						const CommandApplyResult pushed = growStack.push(makeDuplicateEditorActorCommand(reopenWorld, f66Generation, *growActor, scene.get(), &growError));
						growOk = growOk && pushed.ok;
					}
					Actor* growDup = findActorByName(reopenWorld, "Reopen Created Actor Copy");
					growOk = growOk && growDup != nullptr && growDup->getRootComponent() != nullptr;
					const std::string growDupActorId = growDup != nullptr ? growDup->getPersistentId() : std::string{};
					const std::string growDupRootId = growDup != nullptr && growDup->getRootComponent() != nullptr ? growDup->getRootComponent()->getPersistentId() : std::string{};

					SceneAsset growAsset = loadedAsset;
					WorldTransformWriteBackStats growStats{};
					if (growOk)
					{
						growStats = captureWorldTransformsIntoDocument(reopenWorld, growAsset);
					}
					const SceneAssetObject* growRow = rowByActorId(growAsset, growActorId);
					const SceneAssetObject* growDupRow = rowByActorId(growAsset, growDupActorId);
					std::unordered_set<int> growIds{};
					for (const SceneAssetObject& row : growAsset.objects)
					{
						growIds.insert(row.id);
					}
					growOk = growOk
						&& growStats.objectsAdded == 2
						&& growRow != nullptr && growRow->id == 8 && growRow->name == "Reopen Created Actor"
						&& growRow->actorPersistentId == growActorId && growRow->rootPersistentId == growRootId
						&& growDupRow != nullptr && growDupRow->id == 9 && growDupRow->name == "Reopen Created Actor Copy"
						&& growDupRow->actorPersistentId == growDupActorId && growDupRow->rootPersistentId == growDupRootId
						&& growAsset.hasIds && growAsset.ids.nextObject == 10
						&& growIds.size() == growAsset.objects.size();

					World growWorld("Editor Structure Save Probe Grow World");
					SceneAssetBuildStats growBuildStats{};
					std::string growBuildError;
					const bool growBuilt = growOk && SceneAssetWorldBuilder::build(growAsset, growWorld, &growBuildStats, &growBuildError);
					growOk = growOk && growBuilt && growBuildStats.idsNextAvailable.find("object=10,") == 0;

					// Delete the highest persisted row (id 9, the duplicate) and
					// capture again: next.object stays 10, so id 9 is not recycled.
					if (growOk && growDup != nullptr)
					{
						std::string deleteError;
						const CommandApplyResult pushed = growStack.push(makeDeleteEditorActorCommand(reopenWorld, f66Generation, *growDup, scene.get(), &deleteError));
						growOk = growOk && pushed.ok && findActorByName(reopenWorld, "Reopen Created Actor Copy") == nullptr;
					}
					WorldTransformWriteBackStats shrinkStats{};
					if (growOk)
					{
						shrinkStats = captureWorldTransformsIntoDocument(reopenWorld, growAsset);
					}
					growOk = growOk
						&& shrinkStats.objectsRemoved == 1
						&& rowByActorId(growAsset, growDupActorId) == nullptr
						&& rowByActorId(growAsset, growActorId) != nullptr
						&& growAsset.ids.nextObject == 10;

					// Write the second document to disk, read it back and build it.
					bool growWritten = false;
					{
						std::ofstream growOut(growProbePath, std::ios::binary | std::ios::trunc);
						growOut << growAsset.toText();
						growOut.close();
						growWritten = !growOut.fail();
					}
					SceneAsset growLoaded{};
					std::string growReadError;
					const bool growRead = growWritten && SceneAsset::read(growProbePath, growLoaded, &growReadError);
					growOk = growOk && growRead && growLoaded == growAsset
						&& growLoaded.hasIds && growLoaded.ids.nextObject == 10;
					World growLoadedWorld("Editor Structure Save Probe Grow Loaded World");
					SceneAssetBuildStats growLoadedBuildStats{};
					std::string growLoadedBuildError;
					const bool growLoadedBuilt = growOk && SceneAssetWorldBuilder::build(growLoaded, growLoadedWorld, &growLoadedBuildStats, &growLoadedBuildError);
					growOk = growOk && growLoadedBuilt;

					// After reopen the next created actor takes the persisted
					// high-water mark (10), never the deleted id 9.
					Actor* afterActor = nullptr;
					if (growOk)
					{
						EditCommandStack afterStack{};
						std::string afterError;
						const CommandApplyResult pushed = afterStack.push(makeCreateEditorActorCommand(growLoadedWorld, f66Generation, "After Delete Actor", &afterError));
						growOk = growOk && pushed.ok;
						afterActor = findActorByName(growLoadedWorld, "After Delete Actor");
					}
					growOk = growOk && afterActor != nullptr;
					const std::string afterActorId = afterActor != nullptr ? afterActor->getPersistentId() : std::string{};
					SceneAsset afterAsset = growLoaded;
					if (growOk)
					{
						captureWorldTransformsIntoDocument(growLoadedWorld, afterAsset);
					}
					const SceneAssetObject* afterRow = rowByActorId(afterAsset, afterActorId);
					growOk = growOk
						&& afterRow != nullptr && afterRow->id == 10 && afterRow->name == "After Delete Actor"
						&& afterRow->actorPersistentId == afterActorId
						&& afterAsset.hasIds && afterAsset.ids.nextObject == 11;
					World afterWorld("Editor Structure Save Probe After Delete World");
					SceneAssetBuildStats afterBuildStats{};
					std::string afterBuildError;
					growOk = growOk && SceneAssetWorldBuilder::build(afterAsset, afterWorld, &afterBuildStats, &afterBuildError);

					monotonicOk = growOk;
				}
				reopenIdsMonotonicOk = monotonicOk;
			}

			// --- Probe C: duplicated Mesh actors keep referencing the source row's
			//     geometry/material ids and the explicit ids survive a rebuild.
			bool meshProbeOk = false;
			{
				EditTransactionLog meshTx{};
				EditorDocument meshDoc(&meshTx);
				std::string meshError;
				const bool meshDocReady = meshDoc.newDocument("Editor Structure Mesh Save Probe", &meshError);
				SceneAsset& meshAsset = meshDoc.sceneAsset();
				if (meshDocReady)
				{
					SceneAssetObject meshSourceRow{};
					meshSourceRow.id = 1;
					meshSourceRow.className = "Mesh";
					meshSourceRow.name = "Mesh Source";
					meshSourceRow.geometry = 7;
					meshSourceRow.material = 9;
					meshSourceRow.castShadow = true;
					meshAsset.objects.push_back(meshSourceRow);
				}
				World meshWorld("Editor Structure Mesh Save Probe World");
				GLengine::Level* meshLevel = meshWorld.getPersistentLevel();
				if (meshLevel == nullptr)
				{
					meshLevel = &meshWorld.createPersistentLevel();
				}
				const std::shared_ptr<GLframework::Material> sharedMaterial = std::make_shared<GLframework::Material>();
				const std::shared_ptr<GLframework::Mesh> sourceMesh = std::make_shared<GLframework::Mesh>(nullptr, sharedMaterial);
				sourceMesh->setName("Mesh Source Mirror");
				const std::shared_ptr<GLframework::Mesh> copyMesh = std::make_shared<GLframework::Mesh>(nullptr, sharedMaterial);
				copyMesh->setName("Mesh Source Copy Mirror");
				const std::string meshDupActorId = GLengine::makePersistentId("actor", GLengine::PersistentIdSource::EditorCreatedGenerated, "editor-structure", { "probe", "mesh-copy" });
				const std::string meshDupRootId = GLengine::makePersistentId("component", GLengine::PersistentIdSource::EditorCreatedGenerated, "editor-structure", { "probe", "mesh-copy", "root" });
				const std::string meshSourceActorId = GLengine::Serialization::defaultSceneAssetActorPersistentId("object", 1);
				const std::string meshSourceRootId = GLengine::Serialization::defaultSceneAssetRootPersistentId("object", 1);
				bool meshSpawned = false;
				if (meshDocReady && meshLevel != nullptr)
				{
					Actor& meshSource = meshLevel->spawnActor<Actor>("Mesh Source");
					meshSource.setPersistentId(meshSourceActorId);
					GLengine::MeshComponent& meshSourceRoot = meshSource.createComponent<GLengine::MeshComponent>(sourceMesh, "Mesh Source Root");
					meshSourceRoot.setAssetBinding({ 7, 9 });
					meshSourceRoot.setPersistentId(meshSourceRootId);
					meshSource.setRootComponent(&meshSourceRoot);

					Actor& meshDup = meshLevel->spawnActor<Actor>("Mesh Source Copy");
					meshDup.setPersistentId(meshDupActorId);
					GLengine::MeshComponent& meshDupRoot = meshDup.createComponent<GLengine::MeshComponent>(copyMesh, "Mesh Source Copy Root");
					meshDupRoot.setAssetBinding({ 7, 9 });
					meshDupRoot.setPersistentId(meshDupRootId);
					meshDup.setRootComponent(&meshDupRoot);
					meshDupRoot.attachTo(&meshSourceRoot);
					meshSpawned = true;
				}
				WorldTransformWriteBackStats meshStats{};
				if (meshSpawned)
				{
					meshStats = captureWorldTransformsIntoDocument(meshWorld, meshAsset);
				}
				const std::string meshText = meshAsset.toText();
				SceneAsset meshParsed{};
				std::string meshParseError;
				const bool meshTextOk = meshSpawned && SceneAsset::fromText(meshText, meshParsed, &meshParseError) && meshParsed == meshAsset;
				bool meshBinaryOk = false;
				{
					std::vector<uint8_t> bytes{};
					std::string binaryError;
					SceneAsset roundtrip{};
					meshBinaryOk = meshTextOk && SceneAssetBinaryArchive::toBytes(meshAsset, bytes, &binaryError)
						&& SceneAssetBinaryArchive::fromBytes(bytes, roundtrip, &binaryError)
						&& roundtrip == meshAsset;
				}
				World meshReopenedWorld("Editor Structure Mesh Save Probe World Reopened");
				SceneAssetBuildStats meshBuildStats{};
				std::string meshBuildError;
				const bool meshBuilt = meshTextOk && SceneAssetWorldBuilder::build(meshParsed, meshReopenedWorld, &meshBuildStats, &meshBuildError);
				Actor* reopenedMeshDup = meshBuilt ? findEditorActorByPersistentId(meshReopenedWorld, meshDupActorId) : nullptr;
				Actor* reopenedMeshSource = meshBuilt ? findEditorActorByPersistentId(meshReopenedWorld, meshSourceActorId) : nullptr;
				const SceneAssetObject* meshRowSource = rowById(meshAsset, 1);
				const SceneAssetObject* meshRowDup = rowById(meshAsset, 2);
				meshProbeOk = meshSpawned && meshBuilt
					&& meshStats.objectsSynced == 1 && meshStats.objectsAdded == 1 && meshStats.objectsRemoved == 0
					&& meshRowSource != nullptr && meshRowSource->name == "Mesh Source"
					&& meshRowSource->actorPersistentId.empty() && meshRowSource->rootPersistentId.empty()
					&& meshRowSource->geometry == 7 && meshRowSource->material == 9
					&& meshRowDup != nullptr && meshRowDup->id == 2 && meshRowDup->className == "Mesh"
					&& meshRowDup->name == "Mesh Source Copy" && meshRowDup->parent == 1
					&& meshRowDup->actorPersistentId == meshDupActorId && meshRowDup->rootPersistentId == meshDupRootId
					&& meshRowDup->geometry == 7 && meshRowDup->material == 9
					&& meshAsset.hasIds && meshAsset.ids.nextObject == 3
					&& meshTextOk && meshBinaryOk && meshBuildStats.skippedMeshes == 2
					&& reopenedMeshDup != nullptr && reopenedMeshSource != nullptr
					&& reopenedMeshDup->getRootComponent() != nullptr && reopenedMeshSource->getRootComponent() != nullptr
					&& reopenedMeshDup->getName() == "Mesh Source Copy"
					&& reopenedMeshDup->getRootComponent()->getPersistentId() == meshDupRootId
					&& reopenedMeshDup->getRootComponent()->getParent() == reopenedMeshSource->getRootComponent();
			}
			duplicatedSavedReopenedOk = duplicatedSavedReopenedOk && meshProbeOk;

			// --- Probe B: a document without any explicit id field must keep its
			//     exact text and binary bytes through capture when its [scene.ids]
			//     high-water marks already cover the live rows.
			bool legacyStableLocal = false;
			{
				EditTransactionLog stableTx{};
				EditorDocument stableDoc(&stableTx);
				std::string stableError;
				const bool stableDocReady = stableDoc.newDocument("Editor Structure Legacy Stable Probe", &stableError);
				SceneAsset& stableAsset = stableDoc.sceneAsset();
				if (stableDocReady)
				{
					SceneAssetObject stableRootRow{};
					stableRootRow.id = 1;
					stableRootRow.className = "Object";
					stableRootRow.name = "Legacy Stable Root";
					stableRootRow.position = GLengine::Vector3{ 3.0f, 0.0f, 1.0f };
					stableAsset.objects.push_back(stableRootRow);

					SceneAssetObject stableChildRow{};
					stableChildRow.id = 2;
					stableChildRow.className = "Object";
					stableChildRow.name = "Legacy Stable Child";
					stableChildRow.parent = 1;
					stableChildRow.position = GLengine::Vector3{ 0.0f, 2.0f, 0.0f };
					stableAsset.objects.push_back(stableChildRow);

					SceneAssetLight stableLight{};
					stableLight.id = 1;
					stableLight.className = "PointLight";
					stableLight.name = "Legacy Stable Light";
					stableLight.position = GLengine::Vector3{ 1.0f, 1.0f, 1.0f };
					stableAsset.lights.push_back(stableLight);

					SceneAssetComponent stableCompRow{};
					stableCompRow.index = 1;
					stableCompRow.ownerKind = "object";
					stableCompRow.ownerId = 1;
					stableCompRow.persistentId = f66AnchorId;
					stableCompRow.name = "Legacy Stable Child Component";
					stableCompRow.position = GLengine::Vector3{ 0.0f, 0.5f, 0.0f };
					stableAsset.components.push_back(stableCompRow);

					stableAsset.hasIds = true;
					stableAsset.ids.nextObject = 3;
					stableAsset.ids.nextLight = 2;
					stableAsset.ids.nextCamera = 1;
				}
				const std::string stableBefore = stableAsset.toText();
				World stableWorld("Editor Structure Legacy Stable Probe World");
				SceneAssetBuildStats stableBuildStats{};
				std::string stableBuildError;
				const bool stableBuilt = stableDocReady && SceneAssetWorldBuilder::build(stableAsset, stableWorld, &stableBuildStats, &stableBuildError);
				WorldTransformWriteBackStats stableStats{};
				bool stableCaptured = false;
				if (stableBuilt)
				{
					stableStats = captureWorldTransformsIntoDocument(stableWorld, stableAsset);
					stableCaptured = true;
				}
				const std::string stableAfter = stableAsset.toText();
				const bool stableTextSame = stableBefore == stableAfter;
				bool stableBinaryOk = false;
				{
					std::vector<uint8_t> bytes{};
					std::string binaryError;
					SceneAsset roundtrip{};
					stableBinaryOk = stableCaptured
						&& SceneAssetBinaryArchive::toBytes(stableAsset, bytes, &binaryError)
						&& SceneAssetBinaryArchive::fromBytes(bytes, roundtrip, &binaryError)
						&& roundtrip == stableAsset;
				}
				SceneAsset stableParsed{};
				std::string stableParseError;
				const bool stableParsedOk = stableCaptured
					&& SceneAsset::fromText(stableBefore, stableParsed, &stableParseError)
					&& stableParsed == stableAsset;
				const bool stableNoIdentity = stableAfter.find("actorPersistentId") == std::string::npos
					&& stableAfter.find("rootPersistentId") == std::string::npos;
				legacyStableLocal = stableCaptured && stableTextSame && stableBinaryOk && stableParsedOk && stableNoIdentity
					&& stableStats.objectsSynced == 2 && stableStats.lightsSynced == 1
					&& stableStats.objectsAdded == 0 && stableStats.objectsRemoved == 0
					&& stableStats.componentsSynced == 1 && stableStats.componentsMissing == 0
					&& stableStats.lightsMissing == 0;
			}
			legacyRowsStableOk = legacyStableLocal;
		}

		const bool passed = createOk && renameOk && duplicateOk && deleteRestoreOk && reparentOk
			&& undoAfterDeleteOk && selectionPrunedOk && mirrorClonedOk
			&& cycleRejectedOk && missingParentRejectedOk && invalidNameRejectedOk
			&& noSelectionRejectedOk && readOnlyRejectedOk && duplicateIdRejectedOk
			&& staleGenerationRejectedOk && failedKeepsStackOk && emptyWorldCreateOk
			&& budgetCountedOk && budgetRejectedOk && budgetNoStateChangeOk
			&& budgetCommandLimitOk && budgetUndoStillWorksOk
			&& createdSavedReopenedOk && duplicatedSavedReopenedOk && renamedSavedReopenedOk
			&& reparentSavedReopenedOk && deletedStaysDeletedOk && reopenIdsMonotonicOk
			&& reopenPropertyUndoOk && legacyRowsStableOk;
		reportLine(std::string("Editor structure stats: create=") + yesNo(createOk)
			+ ", rename=" + yesNo(renameOk)
			+ ", duplicate=" + yesNo(duplicateOk)
			+ ", deleteRestore=" + yesNo(deleteRestoreOk)
			+ ", reparent=" + yesNo(reparentOk)
			+ ", undoAfterDelete=" + yesNo(undoAfterDeleteOk)
			+ ", selectionPruned=" + yesNo(selectionPrunedOk)
			+ ", mirrorCloned=" + yesNo(mirrorClonedOk)
			+ ", cycleRejected=" + yesNo(cycleRejectedOk)
			+ ", missingParentRejected=" + yesNo(missingParentRejectedOk)
			+ ", invalidNameRejected=" + yesNo(invalidNameRejectedOk)
			+ ", noSelectionRejected=" + yesNo(noSelectionRejectedOk)
			+ ", readOnlyRejected=" + yesNo(readOnlyRejectedOk)
			+ ", duplicateIdRejected=" + yesNo(duplicateIdRejectedOk)
			+ ", staleGenerationRejected=" + yesNo(staleGenerationRejectedOk)
			+ ", failedKeepsStack=" + yesNo(failedKeepsStackOk)
			+ ", emptyWorldCreate=" + yesNo(emptyWorldCreateOk)
			+ ", budgetCounted=" + yesNo(budgetCountedOk)
			+ ", budgetRejected=" + yesNo(budgetRejectedOk)
			+ ", budgetNoStateChange=" + yesNo(budgetNoStateChangeOk)
			+ ", budgetCommandLimit=" + yesNo(budgetCommandLimitOk)
			+ ", budgetUndoStillWorks=" + yesNo(budgetUndoStillWorksOk)
			+ ", createdSavedReopened=" + yesNo(createdSavedReopenedOk)
			+ ", duplicatedSavedReopened=" + yesNo(duplicatedSavedReopenedOk)
			+ ", renamedSavedReopened=" + yesNo(renamedSavedReopenedOk)
			+ ", reparentSavedReopened=" + yesNo(reparentSavedReopenedOk)
			+ ", deletedStaysDeleted=" + yesNo(deletedStaysDeletedOk)
			+ ", reopenIdsMonotonic=" + yesNo(reopenIdsMonotonicOk)
			+ ", reopenPropertyUndo=" + yesNo(reopenPropertyUndoOk)
			+ ", legacyRowsStable=" + yesNo(legacyRowsStableOk)
			+ ", passed=" + yesNo(passed));
		if (!passed)
		{
			GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
		}
	}
  // F4-4/F4-5/F4-6/F4-7: Light and Camera full-field property closure through
  // the same Inspector schema -> pending staging -> Set*FieldCommand ->
  // save-time writeback -> reopen path the panels use. Headless: no GL context,
  // and the runtime viewport camera is never written except by the explicit
  // one-way applyDocumentCamera sync assertion at the end.
  void reportEditorProperties()
  {
    using GLframework::DirectionalLight;
    using GLframework::PointLight;
    using GLengine::Actor;
    using GLengine::CameraComponent;
    using GLengine::LightComponent;
    using GLengine::SceneComponent;
    using GLengine::Serialization::SceneAsset;
    using GLengine::Serialization::SceneAssetCamera;
    using GLengine::Serialization::SceneAssetLight;
    using GLengine::Serialization::SceneAssetWorldBuilder;

    const float eps = 1.0e-4f;
    const auto near = [eps](float lhs, float rhs) { return std::fabs(lhs - rhs) <= eps; };
    const auto nearVec = [eps](const glm::vec3& lhs, const glm::vec3& rhs)
    {
      return std::fabs(lhs.x - rhs.x) <= eps && std::fabs(lhs.y - rhs.y) <= eps &&
        std::fabs(lhs.z - rhs.z) <= eps;
    };
    const auto nearAssetVec = [eps](const GLengine::Vector3& lhs, const glm::vec3& rhs)
    {
      return std::fabs(lhs.x - rhs.x) <= eps && std::fabs(lhs.y - rhs.y) <= eps &&
        std::fabs(lhs.z - rhs.z) <= eps;
    };

    bool propertyFieldsExposedOk = false;
    bool fieldMatrixOk = false;
    bool readOnlyGateOk = false;
    bool lightStagedOk = false;
    bool lightAppliedOk = false;
    bool cameraStagedOk = false;
    bool cameraAppliedOk = false;
    bool directionalLightOk = false;
    bool writeBackOk = false;
    bool savedCleanOk = false;
    bool reopenedFieldsOk = false;
    bool undoAfterSaveOk = false;
    bool redoAfterSaveOk = false;
    bool undoFailureRollbackOk = false;
    bool stalePendingDiscardedOk = false;
    bool staleCommandRejectedOk = false;
    bool invalidValueRejectedOk = false;
    bool writeFailureRollbackOk = false;
    bool runtimeCameraSyncedOk = false;

    GL_EDITOR::EditCommandStack stack{};
    GL_EDITOR::EditTransactionLog transactions{};
    GL_EDITOR::EditorDocument document(&transactions);
    std::string documentError;
    const bool documentReady = document.newDocument("Editor Properties Probe", &documentError);
    SceneAsset& asset = document.sceneAsset();

    SceneAssetLight pointEntry{};
    pointEntry.id = 11;
    pointEntry.className = "PointLight";
    pointEntry.name = "Warm Key Light";
    pointEntry.position = GLengine::Vector3{ 1.0f, 2.0f, 3.0f };
    pointEntry.color = GLengine::Vector3{ 1.0f, 0.9f, 0.8f };
    pointEntry.intensity = 1.0f;
    pointEntry.specularIntensity = 1.0f;
    pointEntry.k0 = 0.0f;
    pointEntry.k1 = 0.0f;
    pointEntry.k2 = 1.0f;
    pointEntry.castShadow = true;
    asset.lights.push_back(pointEntry);

    SceneAssetLight directionalEntry{};
    directionalEntry.id = 12;
    directionalEntry.className = "DirectionalLight";
    directionalEntry.name = "Key Sun";
    directionalEntry.position = GLengine::Vector3{ 0.0f, 5.0f, 0.0f };
    directionalEntry.color = GLengine::Vector3{ 0.9f, 0.95f, 1.0f };
    directionalEntry.intensity = 1.2f;
    directionalEntry.specularIntensity = 0.5f;
    directionalEntry.castShadow = true;
    asset.lights.push_back(directionalEntry);

    SceneAssetCamera cameraEntry{};
    cameraEntry.id = 21;
    cameraEntry.className = "PerspectiveCamera";
    cameraEntry.name = "Main Camera";
    cameraEntry.position = GLengine::Vector3{ 0.0f, 2.0f, 8.0f };
    cameraEntry.up = GLengine::Vector3{ 0.0f, 1.0f, 0.0f };
    cameraEntry.right = GLengine::Vector3{ 1.0f, 0.0f, 0.0f };
    cameraEntry.fov = 50.0f;
    cameraEntry.aspect = 1.6f;
    cameraEntry.nearClip = 0.2f;
    cameraEntry.farClip = 500.0f;
    asset.cameras.push_back(cameraEntry);

    GLengine::World world("Editor Properties Probe World");
    GLengine::Serialization::SceneAssetBuildStats buildStats{};
    std::string buildError;
    const bool built = SceneAssetWorldBuilder::build(asset, world, &buildStats, &buildError);
    LightComponent* pointComponent = nullptr;
    LightComponent* directionalComponent = nullptr;
    CameraComponent* cameraComponent = nullptr;
    if (built && world.getPersistentLevel() != nullptr)
    {
      for (const std::unique_ptr<Actor>& actor : world.getPersistentLevel()->getActors())
      {
        if (!actor)
        {
          continue;
        }
        SceneComponent* root = actor->getRootComponent();
        if (auto* lightComponent = dynamic_cast<LightComponent*>(root))
        {
          if (dynamic_cast<PointLight*>(lightComponent->getLight().get()) != nullptr)
          {
            pointComponent = lightComponent;
          }
          else if (dynamic_cast<DirectionalLight*>(lightComponent->getLight().get()) != nullptr)
          {
            directionalComponent = lightComponent;
          }
        }
        else if (auto* camera = dynamic_cast<CameraComponent*>(root))
        {
          cameraComponent = camera;
        }
      }
    }
    if (!documentReady || !built || pointComponent == nullptr || directionalComponent == nullptr ||
        cameraComponent == nullptr || cameraComponent->getCamera() == nullptr)
    {
      reportLine(std::string("Editor properties stats: documentReady=") + yesNo(documentReady)
        + ", worldBuilt=" + yesNo(built)
        + ", pointLight=" + yesNo(pointComponent != nullptr)
        + ", directionalLight=" + yesNo(directionalComponent != nullptr)
        + ", camera=" + yesNo(cameraComponent != nullptr && cameraComponent->getCamera() != nullptr)
        + ", passed=no");
      GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
      return;
    }

    GL_EDITOR::PendingRelativeTransformEdit pendingTransform{};
    GL_EDITOR::PendingLightEdit pendingLight{};
    GL_EDITOR::PendingCameraEdit pendingCamera{};
    const auto buildSchema = [&](GLengine::ActorComponent& component, bool editable, GL_EDITOR::EditCommandStack* commands)
    {
      return GL_EDITOR::buildComponentPropertySchema(
        component, editable, nullptr, commands, &pendingTransform, &pendingLight, &pendingCamera);
    };
    const auto findEditable = [](const GL_EDITOR::PropertyBuilder& builder, const char* label) -> const GL_EDITOR::PropertyDescriptor*
    {
      for (const GL_EDITOR::PropertyDescriptor& property : builder.getProperties())
      {
        if (property.kind != GL_EDITOR::PropertyKind::Section && !property.readOnly && property.label == label)
        {
          return &property;
        }
      }
      return nullptr;
    };
    const auto findAny = [](const GL_EDITOR::PropertyBuilder& builder, const char* label) -> const GL_EDITOR::PropertyDescriptor*
    {
      for (const GL_EDITOR::PropertyDescriptor& property : builder.getProperties())
      {
        if (property.kind != GL_EDITOR::PropertyKind::Section && property.label == label)
        {
          return &property;
        }
      }
      return nullptr;
    };
    const auto allEditable = [&findEditable](const GL_EDITOR::PropertyBuilder& builder, std::initializer_list<const char*> labels)
    {
      for (const char* label : labels)
      {
        if (findEditable(builder, label) == nullptr)
        {
          return false;
        }
      }
      return true;
    };
    const auto allReadOnly = [&findAny](const GL_EDITOR::PropertyBuilder& builder, std::initializer_list<const char*> labels)
    {
      for (const char* label : labels)
      {
        const GL_EDITOR::PropertyDescriptor* property = findAny(builder, label);
        if (property == nullptr || !property->readOnly)
        {
          return false;
        }
      }
      return true;
    };
    const auto noEditable = [&findEditable](const GL_EDITOR::PropertyBuilder& builder, std::initializer_list<const char*> labels)
    {
      for (const char* label : labels)
      {
        if (findEditable(builder, label) != nullptr)
        {
          return false;
        }
      }
      return true;
    };

    const std::initializer_list<const char*> pointLabels = { "Name", "Color", "Intensity", "Specular Intensity", "k0", "k1", "k2", "Cast Shadow" };
    const std::initializer_list<const char*> directionalLabels = { "Name", "Color", "Intensity", "Specular Intensity", "Cast Shadow" };
    const std::initializer_list<const char*> cameraLabels = { "Name", "Position", "Up", "Right", "Fov", "Aspect", "Near", "Far" };

    // ---- schema: editable field matrix + read-only gate ----
    {
      const GL_EDITOR::PropertyBuilder pointEditable = buildSchema(*pointComponent, true, &stack);
      const GL_EDITOR::PropertyBuilder directionalEditable = buildSchema(*directionalComponent, true, &stack);
      const GL_EDITOR::PropertyBuilder cameraEditable = buildSchema(*cameraComponent, true, &stack);
      propertyFieldsExposedOk = allEditable(pointEditable, pointLabels)
        && allEditable(directionalEditable, directionalLabels)
        && allEditable(cameraEditable, cameraLabels);
      fieldMatrixOk = propertyFieldsExposedOk
        && findEditable(directionalEditable, "k0") == nullptr
        && findEditable(directionalEditable, "k2") == nullptr;

      const GL_EDITOR::PropertyBuilder pointReadOnly = buildSchema(*pointComponent, false, &stack);
      const GL_EDITOR::PropertyBuilder directionalReadOnly = buildSchema(*directionalComponent, false, &stack);
      const GL_EDITOR::PropertyBuilder cameraReadOnly = buildSchema(*cameraComponent, false, &stack);
      const GL_EDITOR::PropertyBuilder pointNoStack = buildSchema(*pointComponent, true, nullptr);
      const GL_EDITOR::PropertyBuilder cameraNoStack = buildSchema(*cameraComponent, true, nullptr);
      readOnlyGateOk = allReadOnly(pointReadOnly, pointLabels)
        && allReadOnly(directionalReadOnly, directionalLabels)
        && allReadOnly(cameraReadOnly, cameraLabels)
        && noEditable(pointReadOnly, pointLabels)
        && noEditable(cameraReadOnly, cameraLabels)
        && noEditable(pointNoStack, pointLabels)
        && noEditable(cameraNoStack, cameraLabels);
    }

    const GL_EDITOR::LightFieldSnapshot pointBefore = GL_EDITOR::readLightFieldSnapshot(*pointComponent);
    const GL_EDITOR::LightFieldSnapshot directionalBefore = GL_EDITOR::readLightFieldSnapshot(*directionalComponent);
    const GL_EDITOR::CameraFieldSnapshot cameraBefore = GL_EDITOR::readCameraFieldSnapshot(*cameraComponent);
    const std::uint64_t revisionStart = stack.getStateRevision();
    const std::uint64_t serialStart = stack.getOperationSerial();

    // ---- PointLight: stage all 8 fields, commit exactly one command ----
    {
      const GL_EDITOR::PropertyBuilder pointSchema = buildSchema(*pointComponent, true, &stack);
      const GL_EDITOR::PropertyDescriptor* name = findEditable(pointSchema, "Name");
      const GL_EDITOR::PropertyDescriptor* color = findEditable(pointSchema, "Color");
      const GL_EDITOR::PropertyDescriptor* intensity = findEditable(pointSchema, "Intensity");
      const GL_EDITOR::PropertyDescriptor* specular = findEditable(pointSchema, "Specular Intensity");
      const GL_EDITOR::PropertyDescriptor* k0 = findEditable(pointSchema, "k0");
      const GL_EDITOR::PropertyDescriptor* k1 = findEditable(pointSchema, "k1");
      const GL_EDITOR::PropertyDescriptor* k2 = findEditable(pointSchema, "k2");
      const GL_EDITOR::PropertyDescriptor* castShadow = findEditable(pointSchema, "Cast Shadow");
      const bool propsReady = name && color && intensity && specular && k0 && k1 && k2 && castShadow;
      if (propsReady)
      {
        name->setText("Warm Key Light A");
        color->setVec3(glm::vec3(1.0f, 0.8f, 0.6f));
        intensity->setFloat(3.5f);
        specular->setFloat(0.75f);
        k0->setFloat(0.25f);
        k1->setFloat(0.5f);
        k2->setFloat(2.0f);
        castShadow->setBool(false);
      }
      const GL_EDITOR::LightFieldSnapshot preview = GL_EDITOR::previewPendingLightSnapshot(
        &pendingLight, *pointComponent, GL_EDITOR::readLightFieldSnapshot(*pointComponent));
      lightStagedOk = propsReady && pendingLight.active
        && stack.getDepth() == 0u && stack.getStateRevision() == revisionStart && stack.getOperationSerial() == serialStart
        && !stack.isDirty() && !document.isDirty()
        && GL_EDITOR::lightFieldSnapshotsEqual(GL_EDITOR::readLightFieldSnapshot(*pointComponent), pointBefore, eps)
        && preview.actorName == "Warm Key Light A"
        && nearVec(preview.color, glm::vec3(1.0f, 0.8f, 0.6f))
        && near(preview.intensity, 3.5f) && near(preview.specularIntensity, 0.75f)
        && near(preview.k0, 0.25f) && near(preview.k1, 0.5f) && near(preview.k2, 2.0f)
        && !preview.castShadow;
    }
    {
      GL_EDITOR::LightEditBridge bridge{ &stack, &pendingLight };
      const bool committed = GL_EDITOR::commitPendingLightEdit(bridge);
      if (committed)
      {
        document.markDirty();
      }
      const GL_EDITOR::LightFieldSnapshot after = GL_EDITOR::readLightFieldSnapshot(*pointComponent);
      lightAppliedOk = committed && !pendingLight.active
        && stack.getDepth() == 1u
        && stack.getStateRevision() == revisionStart + 1u
        && stack.getOperationSerial() == serialStart + 1u
        && stack.isDirty() && document.isDirty()
        && after.actorName == "Warm Key Light A"
        && nearVec(after.color, glm::vec3(1.0f, 0.8f, 0.6f))
        && near(after.intensity, 3.5f) && near(after.specularIntensity, 0.75f)
        && near(after.k0, 0.25f) && near(after.k1, 0.5f) && near(after.k2, 2.0f)
        && !after.castShadow;
    }

    // ---- Camera: stage all 8 fields, commit exactly one command ----
    {
      const GL_EDITOR::PropertyBuilder cameraSchema = buildSchema(*cameraComponent, true, &stack);
      const GL_EDITOR::PropertyDescriptor* name = findEditable(cameraSchema, "Name");
      const GL_EDITOR::PropertyDescriptor* position = findEditable(cameraSchema, "Position");
      const GL_EDITOR::PropertyDescriptor* up = findEditable(cameraSchema, "Up");
      const GL_EDITOR::PropertyDescriptor* right = findEditable(cameraSchema, "Right");
      const GL_EDITOR::PropertyDescriptor* fov = findEditable(cameraSchema, "Fov");
      const GL_EDITOR::PropertyDescriptor* aspect = findEditable(cameraSchema, "Aspect");
      const GL_EDITOR::PropertyDescriptor* nearClip = findEditable(cameraSchema, "Near");
      const GL_EDITOR::PropertyDescriptor* farClip = findEditable(cameraSchema, "Far");
      const bool propsReady = name && position && up && right && fov && aspect && nearClip && farClip;
      if (propsReady)
      {
        name->setText("Main Camera A");
        position->setVec3(glm::vec3(0.5f, 1.5f, 9.0f));
        up->setVec3(glm::vec3(0.0f, 1.0f, 0.0f));
        right->setVec3(glm::vec3(1.0f, 0.0f, 0.0f));
        fov->setFloat(60.0f);
        aspect->setFloat(1.5f);
        nearClip->setFloat(0.25f);
        farClip->setFloat(400.0f);
      }
      const GL_EDITOR::CameraFieldSnapshot preview = GL_EDITOR::previewPendingCameraSnapshot(
        &pendingCamera, *cameraComponent, GL_EDITOR::readCameraFieldSnapshot(*cameraComponent));
      cameraStagedOk = propsReady && pendingCamera.active
        && stack.getDepth() == 1u && stack.getStateRevision() == revisionStart + 1u
        && GL_EDITOR::cameraFieldSnapshotsEqual(GL_EDITOR::readCameraFieldSnapshot(*cameraComponent), cameraBefore, eps)
        && preview.actorName == "Main Camera A"
        && nearVec(preview.position, glm::vec3(0.5f, 1.5f, 9.0f))
        && nearVec(preview.up, glm::vec3(0.0f, 1.0f, 0.0f))
        && nearVec(preview.right, glm::vec3(1.0f, 0.0f, 0.0f))
        && near(preview.fov, 60.0f) && near(preview.aspect, 1.5f)
        && near(preview.nearClip, 0.25f) && near(preview.farClip, 400.0f);
    }
    {
      GL_EDITOR::CameraEditBridge bridge{ &stack, &pendingCamera };
      const bool committed = GL_EDITOR::commitPendingCameraEdit(bridge);
      if (committed)
      {
        document.markDirty();
      }
      const GL_EDITOR::CameraFieldSnapshot after = GL_EDITOR::readCameraFieldSnapshot(*cameraComponent);
      cameraAppliedOk = committed && !pendingCamera.active
        && stack.getDepth() == 2u
        && stack.getStateRevision() == revisionStart + 2u
        && stack.getOperationSerial() == serialStart + 2u
        && after.actorName == "Main Camera A"
        && nearVec(after.position, glm::vec3(0.5f, 1.5f, 9.0f))
        && nearVec(after.up, glm::vec3(0.0f, 1.0f, 0.0f))
        && nearVec(after.right, glm::vec3(1.0f, 0.0f, 0.0f))
        && near(after.fov, 60.0f) && near(after.aspect, 1.5f)
        && near(after.nearClip, 0.25f) && near(after.farClip, 400.0f);
    }

    // ---- DirectionalLight: no k0/k1/k2 fields but the same command path ----
    {
      const GL_EDITOR::PropertyBuilder directionalSchema = buildSchema(*directionalComponent, true, &stack);
      const GL_EDITOR::PropertyDescriptor* name = findEditable(directionalSchema, "Name");
      const GL_EDITOR::PropertyDescriptor* color = findEditable(directionalSchema, "Color");
      const GL_EDITOR::PropertyDescriptor* intensity = findEditable(directionalSchema, "Intensity");
      const GL_EDITOR::PropertyDescriptor* specular = findEditable(directionalSchema, "Specular Intensity");
      const GL_EDITOR::PropertyDescriptor* castShadow = findEditable(directionalSchema, "Cast Shadow");
      const bool propsReady = name && color && intensity && specular && castShadow;
      if (propsReady)
      {
        name->setText("Key Sun A");
        color->setVec3(glm::vec3(0.85f, 0.9f, 1.0f));
        intensity->setFloat(2.5f);
        specular->setFloat(0.4f);
        castShadow->setBool(false);
      }
      GL_EDITOR::LightEditBridge bridge{ &stack, &pendingLight };
      const bool committed = propsReady && GL_EDITOR::commitPendingLightEdit(bridge);
      if (committed)
      {
        document.markDirty();
      }
      const GL_EDITOR::LightFieldSnapshot after = GL_EDITOR::readLightFieldSnapshot(*directionalComponent);
      directionalLightOk = committed && !pendingLight.active
        && stack.getDepth() == 3u
        && stack.getStateRevision() == revisionStart + 3u
        && after.actorName == "Key Sun A"
        && nearVec(after.color, glm::vec3(0.85f, 0.9f, 1.0f))
        && near(after.intensity, 2.5f) && near(after.specularIntensity, 0.4f)
        && !after.castShadow;
    }

    // ---- save-time writeback: World components -> [scene.light.N] / [scene.camera.N] ----
    const std::string probePath = "out/editor_properties_probe.scene";
    std::string saveError;
    std::uint64_t savedRevision = 0;
    {
      const GL_EDITOR::WorldPropertyWriteBackStats stats =
        GL_EDITOR::captureLightAndCameraFieldsIntoDocument(world, document.sceneAsset());
      const SceneAsset& written = document.sceneAsset();
      bool assetOk = false;
      bool assetPointOk = false;
      bool assetDirectionalOk = false;
      bool assetCameraOk = false;
      if (written.lights.size() == 2u && written.cameras.size() == 1u)
      {
        const SceneAssetLight& point = written.lights[0];
        assetPointOk = point.name == "Warm Key Light A"
          && nearAssetVec(point.color, glm::vec3(1.0f, 0.8f, 0.6f))
          && near(point.intensity, 3.5f) && near(point.specularIntensity, 0.75f)
          && near(point.k0, 0.25f) && near(point.k1, 0.5f) && near(point.k2, 2.0f)
          && !point.castShadow;
        const SceneAssetLight& directional = written.lights[1];
        assetDirectionalOk = directional.name == "Key Sun A"
          && nearAssetVec(directional.color, glm::vec3(0.85f, 0.9f, 1.0f))
          && near(directional.intensity, 2.5f) && near(directional.specularIntensity, 0.4f)
          && !directional.castShadow;
        const SceneAssetCamera& camera = written.cameras[0];
        assetCameraOk = camera.name == "Main Camera A"
          && nearAssetVec(camera.position, glm::vec3(0.5f, 1.5f, 9.0f))
          && nearAssetVec(camera.up, glm::vec3(0.0f, 1.0f, 0.0f))
          && nearAssetVec(camera.right, glm::vec3(1.0f, 0.0f, 0.0f))
          && near(camera.fov, 60.0f) && near(camera.aspect, 1.5f)
          && near(camera.nearClip, 0.25f) && near(camera.farClip, 400.0f);
      }
      assetOk = assetPointOk && assetDirectionalOk && assetCameraOk;
      writeBackOk = stats.lightsSynced == 2 && stats.lightsMissing == 0 && stats.camerasSynced == 1 &&
        stats.camerasMissing == 0 && assetOk;
      stack.markSaved();
      const bool saved = document.save(probePath, &saveError);
      savedRevision = stack.getStateRevision();
      savedCleanOk = saved && !stack.isDirty() && !document.isDirty()
        && stack.getSavedStateRevision() == savedRevision && stack.getStateRevision() == savedRevision;
    }

    // ---- reopen: every edited field survives the text roundtrip ----
    {
      GL_EDITOR::EditTransactionLog reopenedTransactions{};
      GL_EDITOR::EditorDocument reopened(&reopenedTransactions);
      std::string openError;
      const bool opened = reopened.open(probePath, &openError);
      const SceneAsset& loaded = reopened.sceneAsset();
      bool pointOk = false;
      bool directionalOk = false;
      bool cameraOk = false;
      if (opened && loaded.lights.size() == 2u && loaded.cameras.size() == 1u)
      {
        const SceneAssetLight& point = loaded.lights[0];
        pointOk = point.className == "PointLight" && point.name == "Warm Key Light A"
          && nearAssetVec(point.color, glm::vec3(1.0f, 0.8f, 0.6f))
          && near(point.intensity, 3.5f) && near(point.specularIntensity, 0.75f)
          && near(point.k0, 0.25f) && near(point.k1, 0.5f) && near(point.k2, 2.0f)
          && !point.castShadow;
        const SceneAssetLight& directional = loaded.lights[1];
        directionalOk = directional.className == "DirectionalLight" && directional.name == "Key Sun A"
          && nearAssetVec(directional.color, glm::vec3(0.85f, 0.9f, 1.0f))
          && near(directional.intensity, 2.5f) && near(directional.specularIntensity, 0.4f)
          && !directional.castShadow;
        const SceneAssetCamera& camera = loaded.cameras[0];
        cameraOk = camera.className == "PerspectiveCamera" && camera.name == "Main Camera A"
          && nearAssetVec(camera.position, glm::vec3(0.5f, 1.5f, 9.0f))
          && nearAssetVec(camera.up, glm::vec3(0.0f, 1.0f, 0.0f))
          && nearAssetVec(camera.right, glm::vec3(1.0f, 0.0f, 0.0f))
          && near(camera.fov, 60.0f) && near(camera.aspect, 1.5f)
          && near(camera.nearClip, 0.25f) && near(camera.farClip, 400.0f);
      }
      reopenedFieldsOk = opened && pointOk && directionalOk && cameraOk;
    }

    // ---- undo / redo after save keep history; the saved revision is clean again ----
    {
      const bool undone = stack.undo();
      const GL_EDITOR::LightFieldSnapshot afterUndo = GL_EDITOR::readLightFieldSnapshot(*directionalComponent);
      undoAfterSaveOk = undone && stack.isDirty() && stack.getDepth() == 2u
        && GL_EDITOR::lightFieldSnapshotsEqual(afterUndo, directionalBefore, eps);
      const bool redone = stack.redo();
      const GL_EDITOR::LightFieldSnapshot afterRedo = GL_EDITOR::readLightFieldSnapshot(*directionalComponent);
      redoAfterSaveOk = redone && !stack.isDirty() && stack.getDepth() == 3u
        && afterRedo.actorName == "Key Sun A"
        && near(afterRedo.intensity, 2.5f) && near(afterRedo.specularIntensity, 0.4f)
        && !afterRedo.castShadow && stack.getStateRevision() == savedRevision;
    }

    // ---- stale pending edit (document generation moved on) is discarded, not applied ----
    {
      const GL_EDITOR::CameraFieldSnapshot current = GL_EDITOR::readCameraFieldSnapshot(*cameraComponent);
      GL_EDITOR::CameraFieldSnapshot staged = current;
      staged.fov = 70.0f;
      const bool stagedOk = GL_EDITOR::stagePendingCameraSnapshot(
        GL_EDITOR::CameraEditBridge{ &stack, &pendingCamera }, *cameraComponent, staged);
      if (stagedOk)
      {
        pendingCamera.documentGeneration = GL_EDITOR::sharedDocumentGeneration() + 1u;
      }
      const std::size_t depthBefore = stack.getDepth();
      const bool committed = GL_EDITOR::commitPendingCameraEdit(GL_EDITOR::CameraEditBridge{ &stack, &pendingCamera });
      stalePendingDiscardedOk = stagedOk && committed && !pendingCamera.active && stack.getDepth() == depthBefore
        && GL_EDITOR::cameraFieldSnapshotsEqual(GL_EDITOR::readCameraFieldSnapshot(*cameraComponent), current, eps);
    }

    // ---- stale command (generation moved on) is rejected with a structured reason ----
    {
      const GL_EDITOR::CameraFieldSnapshot before = GL_EDITOR::readCameraFieldSnapshot(*cameraComponent);
      GL_EDITOR::CameraFieldSnapshot after = before;
      after.farClip = 450.0f;
      GL_EDITOR::EditCommandStack staleStack{};
      std::unique_ptr<GL_EDITOR::SetCameraFieldCommand> command = GL_EDITOR::makeSetCameraFieldCommand(
        *cameraComponent, GL_EDITOR::sharedDocumentGeneration() + 1u, before, after);
      const GL_EDITOR::CommandApplyResult rejected = staleStack.push(std::move(command));
      staleCommandRejectedOk = !rejected.ok && rejected.reason == "target-unavailable"
        && staleStack.getDepth() == 0u && !staleStack.isDirty()
        && GL_EDITOR::cameraFieldSnapshotsEqual(GL_EDITOR::readCameraFieldSnapshot(*cameraComponent), before, eps);
    }

    // ---- invalid field value (fov 200) never reaches the authority or the stack ----
    {
      const GL_EDITOR::CameraFieldSnapshot before = GL_EDITOR::readCameraFieldSnapshot(*cameraComponent);
      GL_EDITOR::CameraFieldSnapshot invalid = before;
      invalid.fov = 200.0f;
      const bool staged = GL_EDITOR::stagePendingCameraSnapshot(
        GL_EDITOR::CameraEditBridge{ &stack, &pendingCamera }, *cameraComponent, invalid);
      const std::size_t depthBefore = stack.getDepth();
      const std::uint64_t revisionBefore = stack.getStateRevision();
      const bool committed = GL_EDITOR::commitPendingCameraEdit(GL_EDITOR::CameraEditBridge{ &stack, &pendingCamera });
      invalidValueRejectedOk = staged && !committed && !pendingCamera.active
        && stack.getDepth() == depthBefore && stack.getStateRevision() == revisionBefore
        && GL_EDITOR::cameraFieldSnapshotsEqual(GL_EDITOR::readCameraFieldSnapshot(*cameraComponent), before, eps);
    }

    // ---- F4-6: a writer that mutates then fails is rolled back to the before snapshot ----
    {
      GL_EDITOR::EditCommandStack failingStack{};
      const GL_EDITOR::CameraFieldSnapshot before = GL_EDITOR::readCameraFieldSnapshot(*cameraComponent);
      GL_EDITOR::CameraFieldSnapshot after = before;
      after.farClip = 450.0f;
      const GL_EDITOR::DocumentGeneration generation = GL_EDITOR::sharedDocumentGeneration();
      GL_EDITOR::SetCameraFieldCommand::Writer mutatingRejectingWriter =
        [](GLengine::CameraComponent& component, const GL_EDITOR::CameraFieldSnapshot& snapshot)
        {
          if (Camera* camera = component.getCamera())
          {
            camera->mFar = snapshot.farClip + 1.0f;
          }
          return false;
        };
      std::unique_ptr<GL_EDITOR::SetCameraFieldCommand> command = std::make_unique<GL_EDITOR::SetCameraFieldCommand>(
        std::string("Camera Far"),
        [cameraComponent, generation]() -> GLengine::CameraComponent*
        {
          return GL_EDITOR::sharedDocumentGeneration() == generation ? cameraComponent : nullptr;
        },
        mutatingRejectingWriter,
        before,
        after);
      const GL_EDITOR::CommandApplyResult result = failingStack.push(std::move(command));
      writeFailureRollbackOk = !result.ok && result.reason == "write-failed"
        && failingStack.getDepth() == 0u && failingStack.getStateRevision() == 1u && !failingStack.isDirty()
        && GL_EDITOR::cameraFieldSnapshotsEqual(GL_EDITOR::readCameraFieldSnapshot(*cameraComponent), before, eps);
    }

    // ---- undo that the writer refuses leaves the stack, revision and serial untouched ----
    {
      GL_EDITOR::EditCommandStack undoFailingStack{};
      const GL_EDITOR::CameraFieldSnapshot before = GL_EDITOR::readCameraFieldSnapshot(*cameraComponent);
      GL_EDITOR::CameraFieldSnapshot after = before;
      after.farClip = 460.0f;
      const GL_EDITOR::DocumentGeneration generation = GL_EDITOR::sharedDocumentGeneration();
      int writerCalls = 0;
      GL_EDITOR::SetCameraFieldCommand::Writer secondCallFails =
        [&writerCalls](GLengine::CameraComponent& component, const GL_EDITOR::CameraFieldSnapshot& snapshot)
        {
          ++writerCalls;
          if (writerCalls >= 2)
          {
            return false;
          }
          return GL_EDITOR::writeCameraFieldSnapshot(component, snapshot);
        };
      std::unique_ptr<GL_EDITOR::SetCameraFieldCommand> command = std::make_unique<GL_EDITOR::SetCameraFieldCommand>(
        std::string("Camera Far"),
        [cameraComponent, generation]() -> GLengine::CameraComponent*
        {
          return GL_EDITOR::sharedDocumentGeneration() == generation ? cameraComponent : nullptr;
        },
        secondCallFails,
        before,
        after);
      const GL_EDITOR::CommandApplyResult applied = undoFailingStack.push(std::move(command));
      const std::size_t depthAfterApply = undoFailingStack.getDepth();
      const std::uint64_t revisionAfterApply = undoFailingStack.getStateRevision();
      const std::uint64_t serialAfterApply = undoFailingStack.getOperationSerial();
      const bool undone = undoFailingStack.undo();
      const GL_EDITOR::CameraFieldSnapshot afterUndo = GL_EDITOR::readCameraFieldSnapshot(*cameraComponent);
      undoFailureRollbackOk = applied.ok && depthAfterApply == 1u && revisionAfterApply == 2u && serialAfterApply == 2u
        && !undone && undoFailingStack.getDepth() == 1u
        && undoFailingStack.getStateRevision() == revisionAfterApply
        && undoFailingStack.getOperationSerial() == serialAfterApply
        && GL_EDITOR::cameraFieldSnapshotsEqual(afterUndo, after, eps);
    }

    // ---- runtime camera is synced one way from the document (never edited by Inspector) ----
    {
      PerspectiveCamera runtimeCamera(glm::vec3(0.0f, 0.0f, 5.0f), glm::vec3(0.0f, 1.0f, 0.0f),
        glm::vec3(1.0f, 0.0f, 0.0f), 30.0f, 1.0f, 0.5f, 100.0f);
      GLframework::AppRuntimeContext runtimeContext{};
      runtimeContext.cameraLights.camera = &runtimeCamera;
      const bool applied = GL_RUNTIME::applyDocumentCamera(document.sceneAsset(), runtimeContext);
      runtimeCameraSyncedOk = applied
        && runtimeCamera.mPosition.x == 0.5f && runtimeCamera.mPosition.y == 1.5f && runtimeCamera.mPosition.z == 9.0f
        && runtimeCamera.mUp.x == 0.0f && runtimeCamera.mUp.y == 1.0f && runtimeCamera.mUp.z == 0.0f
        && runtimeCamera.mRight.x == 1.0f && runtimeCamera.mRight.y == 0.0f && runtimeCamera.mRight.z == 0.0f
        && runtimeCamera.getFovy() == 60.0f && runtimeCamera.getAspect() == 1.5f
        && runtimeCamera.mNear == 0.25f && runtimeCamera.mFar == 400.0f;
    }

    // ---- ISS-E39: non-root SceneComponents under document-owned actors ----
    bool componentSectionRoundTripOk = false;
    bool nonRootComponentSavedOk = false;
    bool nonRootComponentReopenedOk = false;
    bool nonRootComponentChainOk = false;
    bool nonRootComponentWorldMatrixOk = false;
    bool nonRootComponentUndoAfterReopenOk = false;
    bool nonRootComponentInvalidRejectedOk = false;
    bool nonRootComponentBinaryOk = false;
    {
      const auto e39NearVec3 = [eps](const GLengine::Vector3& lhs, const glm::vec3& rhs)
      {
        return std::fabs(lhs.x - rhs.x) <= eps && std::fabs(lhs.y - rhs.y) <= eps && std::fabs(lhs.z - rhs.z) <= eps;
      };
      const auto e39TransformNear = [&e39NearVec3](const GLengine::Transform& transform, const glm::vec3& location,
        const glm::vec3& rotation, const glm::vec3& scale)
      {
        return e39NearVec3(transform.location, location) && e39NearVec3(transform.rotation, rotation)
          && e39NearVec3(transform.scale, scale);
      };
      const auto e39LocalMatrix = [](const GLengine::Transform& transform)
      {
        glm::mat4 matrix = glm::translate(glm::mat4(1.0f),
          glm::vec3(transform.location.x, transform.location.y, transform.location.z));
        matrix = glm::scale(matrix, glm::vec3(transform.scale.x, transform.scale.y, transform.scale.z));
        matrix = glm::rotate(matrix, glm::radians(transform.rotation.x), glm::vec3(1.0f, 0.0f, 0.0f));
        matrix = glm::rotate(matrix, glm::radians(transform.rotation.y), glm::vec3(0.0f, 1.0f, 0.0f));
        matrix = glm::rotate(matrix, glm::radians(transform.rotation.z), glm::vec3(0.0f, 0.0f, 1.0f));
        return matrix;
      };
      const auto e39MatricesNear = [eps](const glm::mat4& lhs, const glm::mat4& rhs)
      {
        for (int column = 0; column < 4; ++column)
        {
          for (int row = 0; row < 4; ++row)
          {
            if (std::fabs(lhs[column][row] - rhs[column][row]) > eps)
            {
              return false;
            }
          }
        }
        return true;
      };
      const auto e39FindComponent = [](GLengine::World& world, const std::string& persistentId) -> SceneComponent*
      {
        GLengine::Level* level = world.getPersistentLevel();
        if (level == nullptr)
        {
          return nullptr;
        }
        for (const std::unique_ptr<Actor>& actor : level->getActors())
        {
          if (!actor)
          {
            continue;
          }
          for (const std::unique_ptr<GLengine::ActorComponent>& candidate : actor->getComponents())
          {
            auto* sceneComponent = dynamic_cast<SceneComponent*>(candidate.get());
            if (sceneComponent != nullptr && sceneComponent->getPersistentId() == persistentId)
            {
              return sceneComponent;
            }
          }
        }
        return nullptr;
      };

      GL_EDITOR::EditTransactionLog e39Transactions{};
      GL_EDITOR::EditorDocument e39Document(&e39Transactions);
      std::string e39Error;
      const bool e39DocumentReady = e39Document.newDocument("Editor Properties Components Probe", &e39Error);
      GLengine::Serialization::SceneAsset& e39Asset = e39Document.sceneAsset();

      GLengine::Serialization::SceneAssetObject e39Owner{};
      e39Owner.id = 31;
      e39Owner.className = "Object";
      e39Owner.name = "Props Root Actor";
      e39Owner.position = GLengine::Vector3{ 4.0f, 0.0f, -2.0f };
      e39Owner.rotation = GLengine::Vector3{ 0.0f, 30.0f, 0.0f };
      e39Owner.scale = GLengine::Vector3{ 2.0f, 2.0f, 2.0f };
      e39Asset.objects.push_back(e39Owner);

      SceneAssetLight e39Light{};
      e39Light.id = 11;
      e39Light.className = "PointLight";
      e39Light.name = "Props Key Light";
      e39Light.position = GLengine::Vector3{ 1.0f, 2.0f, 3.0f };
      e39Asset.lights.push_back(e39Light);

      GLengine::World e39World("Editor Properties Components World");
      GLengine::Serialization::SceneAssetBuildStats e39BuildStats{};
      std::string e39BuildError;
      const bool e39Built = SceneAssetWorldBuilder::build(e39Asset, e39World, &e39BuildStats, &e39BuildError);

      const std::string e39RootId = GLengine::makePersistentId("component", GLengine::PersistentIdSource::PresetAssigned,
        "scene-asset", { "object", "31" });
      const std::string e39LightRootId = GLengine::makePersistentId("component", GLengine::PersistentIdSource::PresetAssigned,
        "scene-asset", { "light", "11" });
      const std::string e39ChildAId = GLengine::makePersistentId("component", GLengine::PersistentIdSource::EditorCreatedGenerated,
        "editor-properties", { "child", "a" });
      const std::string e39ChildBId = GLengine::makePersistentId("component", GLengine::PersistentIdSource::EditorCreatedGenerated,
        "editor-properties", { "child", "b" });
      const std::string e39LightChildId = GLengine::makePersistentId("component", GLengine::PersistentIdSource::EditorCreatedGenerated,
        "editor-properties", { "light-child", "c" });

      SceneComponent* e39Root = e39Built ? e39FindComponent(e39World, e39RootId) : nullptr;
      SceneComponent* e39LightRoot = e39Built ? e39FindComponent(e39World, e39LightRootId) : nullptr;
      SceneComponent* e39A = nullptr;
      SceneComponent* e39B = nullptr;
      SceneComponent* e39LightChild = nullptr;
      bool e39Created = false;
      if (e39Built && e39Root != nullptr && e39LightRoot != nullptr && e39Root->getOwner() != nullptr
        && e39LightRoot->getOwner() != nullptr)
      {
        // Two levels below the object root (root -> A -> B) and one child below the light root.
        e39A = &e39Root->getOwner()->createComponent<SceneComponent>("Props Child A");
        e39A->setPersistentId(e39ChildAId);
        e39A->setRelativeTransform(GLengine::Transform{ GLengine::Vector3{ 0.5f, 1.0f, -2.0f },
          GLengine::Vector3{ 10.0f, 20.0f, 30.0f }, GLengine::Vector3{ 1.0f, 2.0f, 0.5f } });
        e39B = &e39Root->getOwner()->createComponent<SceneComponent>("Props Child B");
        e39B->setPersistentId(e39ChildBId);
        e39B->setRelativeTransform(GLengine::Transform{ GLengine::Vector3{ 0.25f, -0.5f, 1.5f },
          GLengine::Vector3{ 0.0f, 60.0f, 0.0f }, GLengine::Vector3{ 2.0f, 1.0f, 1.0f } });
        e39LightChild = &e39LightRoot->getOwner()->createComponent<SceneComponent>("Props Light Child");
        e39LightChild->setPersistentId(e39LightChildId);
        e39LightChild->setRelativeTransform(GLengine::Transform{ GLengine::Vector3{ 0.0f, 1.0f, 0.0f },
          GLengine::Vector3{ 0.0f }, GLengine::Vector3{ 1.0f, 1.0f, 1.0f } });
        e39Created = e39A->attachTo(e39Root) && e39B->attachTo(e39A) && e39LightChild->attachTo(e39LightRoot);
      }

      // Move B through the same relative-transform command the Inspector uses.
      GL_EDITOR::EditCommandStack e39Stack{};
      const GLengine::Transform e39BeforeB = e39B != nullptr ? e39B->getRelativeTransform() : GLengine::Transform{};
      GLengine::Transform e39AfterB = e39BeforeB;
      e39AfterB.location = GLengine::Vector3{ 0.25f, 0.75f, 1.5f };
      bool e39Edited = false;
      if (e39B != nullptr)
      {
        const GL_EDITOR::CommandApplyResult e39Applied = e39Stack.push(GL_EDITOR::makeSetRelativeTransformCommand(
          *e39B, GL_EDITOR::sharedDocumentGeneration(), GL_EDITOR::RelativeTransformField::Location, e39BeforeB, e39AfterB));
        e39Edited = e39Applied.ok && e39Stack.getDepth() == 1u && e39Stack.getStateRevision() == 2u;
        e39Document.markDirty();
      }

      const std::string e39ProbePath = "out/editor_properties_components_probe.scene";
      const GL_EDITOR::WorldTransformWriteBackStats e39Stats = e39Created
        ? GL_EDITOR::captureWorldTransformsIntoDocument(e39World, e39Asset)
        : GL_EDITOR::WorldTransformWriteBackStats{};
      const bool e39Saved = e39Document.save(e39ProbePath, &e39Error);
      const std::string e39Text = e39Asset.toText();
      const bool e39RowsOk = e39Asset.components.size() == 3u
        && e39Asset.components[0].index == 1 && e39Asset.components[0].ownerKind == "object"
        && e39Asset.components[0].ownerId == 31
        && e39Asset.components[0].persistentId == e39ChildAId && e39Asset.components[0].parentPersistentId.empty()
        && e39Asset.components[0].name == "Props Child A"
        && e39NearVec3(e39Asset.components[0].position, glm::vec3(0.5f, 1.0f, -2.0f))
        && e39NearVec3(e39Asset.components[0].rotation, glm::vec3(10.0f, 20.0f, 30.0f))
        && e39NearVec3(e39Asset.components[0].scale, glm::vec3(1.0f, 2.0f, 0.5f))
        && e39Asset.components[1].index == 2 && e39Asset.components[1].ownerKind == "object"
        && e39Asset.components[1].ownerId == 31
        && e39Asset.components[1].persistentId == e39ChildBId && e39Asset.components[1].parentPersistentId == e39ChildAId
        && e39Asset.components[1].name == "Props Child B"
        && e39NearVec3(e39Asset.components[1].position, glm::vec3(0.25f, 0.75f, 1.5f))
        && e39NearVec3(e39Asset.components[1].rotation, glm::vec3(0.0f, 60.0f, 0.0f))
        && e39NearVec3(e39Asset.components[1].scale, glm::vec3(2.0f, 1.0f, 1.0f))
        && e39Asset.components[2].index == 3 && e39Asset.components[2].ownerKind == "light"
        && e39Asset.components[2].ownerId == 11
        && e39Asset.components[2].persistentId == e39LightChildId && e39Asset.components[2].parentPersistentId.empty()
        && e39Asset.components[2].name == "Props Light Child"
        && e39NearVec3(e39Asset.components[2].position, glm::vec3(0.0f, 1.0f, 0.0f));
      const bool e39TextOk = e39Text.find("[scene.component.1]") != std::string::npos
        && e39Text.find("[scene.component.2]") != std::string::npos
        && e39Text.find("[scene.component.3]") != std::string::npos
        && e39Text.find("owner=object:31") != std::string::npos
        && e39Text.find("owner=light:11") != std::string::npos;
      nonRootComponentSavedOk = e39DocumentReady && e39Built && e39Created && e39Edited && e39Saved && e39RowsOk
        && e39TextOk && e39Stats.objectsSynced == 1 && e39Stats.lightsSynced == 1
        && e39Stats.componentsSynced == 3 && e39Stats.componentsMissing == 0;

      // Reopen the saved document and rebuild the World from the loaded document.
      GL_EDITOR::EditTransactionLog e39ReopenTransactions{};
      GL_EDITOR::EditorDocument e39Reopened(&e39ReopenTransactions);
      std::string e39OpenError;
      const bool e39Opened = e39Reopened.open(e39ProbePath, &e39OpenError);
      const GLengine::Serialization::SceneAsset& e39Loaded = e39Reopened.sceneAsset();
      const bool e39LoadedOk = e39Opened && e39Loaded.components == e39Asset.components;

      GLengine::World e39ReopenedWorld("Editor Properties Components World Reopened");
      GLengine::Serialization::SceneAssetBuildStats e39ReopenedStats{};
      std::string e39ReopenedError;
      const bool e39Rebuilt = e39LoadedOk
        && SceneAssetWorldBuilder::build(e39Loaded, e39ReopenedWorld, &e39ReopenedStats, &e39ReopenedError);
      SceneComponent* e39RebuiltRoot = e39Rebuilt ? e39FindComponent(e39ReopenedWorld, e39RootId) : nullptr;
      SceneComponent* e39RebuiltLightRoot = e39Rebuilt ? e39FindComponent(e39ReopenedWorld, e39LightRootId) : nullptr;
      SceneComponent* e39RebuiltA = e39Rebuilt ? e39FindComponent(e39ReopenedWorld, e39ChildAId) : nullptr;
      SceneComponent* e39RebuiltB = e39Rebuilt ? e39FindComponent(e39ReopenedWorld, e39ChildBId) : nullptr;
      SceneComponent* e39RebuiltLightChild = e39Rebuilt ? e39FindComponent(e39ReopenedWorld, e39LightChildId) : nullptr;

      nonRootComponentReopenedOk = e39LoadedOk && e39Rebuilt && e39ReopenedStats.nestedComponentsCreated == 3
        && e39ReopenedStats.nestedComponentLinks == 3
        && e39RebuiltRoot != nullptr && e39RebuiltA != nullptr && e39RebuiltB != nullptr
        && e39RebuiltLightRoot != nullptr && e39RebuiltLightChild != nullptr
        && e39RebuiltA->getOwner() == e39RebuiltRoot->getOwner()
        && e39RebuiltB->getOwner() == e39RebuiltRoot->getOwner()
        && e39RebuiltLightChild->getOwner() == e39RebuiltLightRoot->getOwner()
        && e39RebuiltA->getName() == "Props Child A" && e39RebuiltB->getName() == "Props Child B"
        && e39RebuiltLightChild->getName() == "Props Light Child"
        && e39TransformNear(e39RebuiltA->getRelativeTransform(), glm::vec3(0.5f, 1.0f, -2.0f),
          glm::vec3(10.0f, 20.0f, 30.0f), glm::vec3(1.0f, 2.0f, 0.5f))
        && e39TransformNear(e39RebuiltB->getRelativeTransform(), glm::vec3(0.25f, 0.75f, 1.5f),
          glm::vec3(0.0f, 60.0f, 0.0f), glm::vec3(2.0f, 1.0f, 1.0f))
        && e39TransformNear(e39RebuiltLightChild->getRelativeTransform(), glm::vec3(0.0f, 1.0f, 0.0f),
          glm::vec3(0.0f), glm::vec3(1.0f, 1.0f, 1.0f));

      nonRootComponentChainOk = e39Rebuilt && e39RebuiltRoot != nullptr && e39RebuiltA != nullptr
        && e39RebuiltB != nullptr && e39RebuiltLightRoot != nullptr && e39RebuiltLightChild != nullptr
        && e39RebuiltA->getParent() == e39RebuiltRoot
        && e39RebuiltB->getParent() == e39RebuiltA
        && e39RebuiltLightChild->getParent() == e39RebuiltLightRoot
        && e39RebuiltB->getParent()->getParent() == e39RebuiltRoot;

      if (e39Rebuilt && e39RebuiltRoot != nullptr && e39RebuiltA != nullptr && e39RebuiltB != nullptr)
      {
        const glm::mat4 e39ExpectedA = e39LocalMatrix(e39RebuiltRoot->getRelativeTransform())
          * e39LocalMatrix(e39RebuiltA->getRelativeTransform());
        const glm::mat4 e39ExpectedB = e39ExpectedA * e39LocalMatrix(e39RebuiltB->getRelativeTransform());
        nonRootComponentWorldMatrixOk = e39MatricesNear(e39RebuiltA->getWorldMatrix(), e39ExpectedA)
          && e39MatricesNear(e39RebuiltB->getWorldMatrix(), e39ExpectedB)
          && e39MatricesNear(e39RebuiltB->getWorldMatrix(),
            e39RebuiltA->getWorldMatrix() * e39LocalMatrix(e39RebuiltB->getRelativeTransform()));
      }

      // Undo / redo after reopen: the command resolver finds the rebuilt child by persistentId.
      {
        bool e39UndoRedoOk = false;
        if (e39Rebuilt && e39RebuiltB != nullptr)
        {
          GL_EDITOR::EditCommandStack e39ReopenedStack{};
          const GL_EDITOR::DocumentGeneration e39Generation = GL_EDITOR::sharedDocumentGeneration();
          const GLengine::Transform e39Before = e39RebuiltB->getRelativeTransform();
          GLengine::Transform e39After = e39Before;
          e39After.location = GLengine::Vector3{ 0.5f, 0.75f, 1.5f };
          const GL_EDITOR::CommandApplyResult e39Pushed = e39ReopenedStack.push(
            GL_EDITOR::makeSetRelativeTransformCommand(*e39RebuiltB, e39Generation,
              GL_EDITOR::RelativeTransformField::Location, e39Before, e39After));
          const bool e39PushOk = e39Pushed.ok && e39ReopenedStack.getDepth() == 1u
            && e39NearVec3(e39RebuiltB->getRelativeTransform().location, glm::vec3(0.5f, 0.75f, 1.5f))
            && e39ReopenedStack.isDirty();
          const bool e39Undone = e39ReopenedStack.undo();
          const bool e39UndoOk = e39Undone && e39ReopenedStack.getDepth() == 0u
            && e39NearVec3(e39RebuiltB->getRelativeTransform().location, glm::vec3(0.25f, 0.75f, 1.5f))
            && !e39ReopenedStack.isDirty();
          const bool e39Redone = e39ReopenedStack.redo();
          const bool e39RedoOk = e39Redone && e39ReopenedStack.getDepth() == 1u
            && e39NearVec3(e39RebuiltB->getRelativeTransform().location, glm::vec3(0.5f, 0.75f, 1.5f));
          e39UndoRedoOk = e39PushOk && e39UndoOk && e39RedoOk;
        }
        nonRootComponentUndoAfterReopenOk = e39UndoRedoOk;
      }

      // Invalid rows are rejected: missing parent (builder), parent cycle (builder), unknown owner (parser).
      {
        bool e39BadParentRejected = false;
        bool e39BadOwnerRejected = false;
        bool e39CycleRejected = false;
        if (e39LoadedOk && e39Loaded.components.size() == 3u)
        {
          GLengine::Serialization::SceneAsset e39BadParent = e39Loaded;
          e39BadParent.components[1].parentPersistentId = "component:missing:parent";
          GLengine::World e39BadWorld("Editor Properties Bad Component World");
          std::string e39BadError;
          e39BadParentRejected = !SceneAssetWorldBuilder::build(e39BadParent, e39BadWorld, nullptr, &e39BadError)
            && e39BadError.find("missing parent component") != std::string::npos;

          GLengine::Serialization::SceneAsset e39Cycle = e39Loaded;
          e39Cycle.components[0].parentPersistentId = e39ChildBId;
          GLengine::World e39CycleWorld("Editor Properties Cycle Component World");
          std::string e39CycleError;
          e39CycleRejected = !SceneAssetWorldBuilder::build(e39Cycle, e39CycleWorld, nullptr, &e39CycleError)
            && e39CycleError.find("cycle") != std::string::npos;

          std::string e39BadText = e39Text;
          const std::string e39OwnerToken = "owner=object:31";
          const std::size_t e39OwnerAt = e39BadText.find(e39OwnerToken);
          if (e39OwnerAt != std::string::npos)
          {
            e39BadText.replace(e39OwnerAt, e39OwnerToken.size(), "owner=object:999");
          }
          GLengine::Serialization::SceneAsset e39Parsed;
          std::string e39ParseError;
          e39BadOwnerRejected = !GLengine::Serialization::SceneAsset::fromText(e39BadText, e39Parsed, &e39ParseError)
            && e39ParseError.find("does not exist") != std::string::npos;
        }
        nonRootComponentInvalidRejectedOk = e39BadParentRejected && e39BadOwnerRejected && e39CycleRejected;
      }

      // Binary archive stores and restores the optional component block.
      {
        bool e39BinaryOk = false;
        if (e39DocumentReady)
        {
          std::vector<uint8_t> e39Bytes{};
          std::string e39BinaryError;
          GLengine::Serialization::SceneAsset e39BinaryAsset;
          const bool e39BinaryLoaded = GLengine::Serialization::SceneAssetBinaryArchive::toBytes(
              e39Asset, e39Bytes, &e39BinaryError)
            && GLengine::Serialization::SceneAssetBinaryArchive::fromBytes(
              e39Bytes, e39BinaryAsset, &e39BinaryError);
          e39BinaryOk = e39BinaryLoaded && e39BinaryAsset == e39Asset
            && e39BinaryAsset.components.size() == 3u
            && e39BinaryAsset.components[1].parentPersistentId == e39ChildAId;
        }
        nonRootComponentBinaryOk = e39BinaryOk;
      }
      componentSectionRoundTripOk = nonRootComponentSavedOk && nonRootComponentReopenedOk;
    }

    const bool passed = propertyFieldsExposedOk && fieldMatrixOk && readOnlyGateOk
      && lightStagedOk && lightAppliedOk && cameraStagedOk && cameraAppliedOk && directionalLightOk
      && writeBackOk && savedCleanOk && reopenedFieldsOk
      && undoAfterSaveOk && redoAfterSaveOk && undoFailureRollbackOk
      && stalePendingDiscardedOk && staleCommandRejectedOk && invalidValueRejectedOk
      && writeFailureRollbackOk && runtimeCameraSyncedOk
      && componentSectionRoundTripOk && nonRootComponentSavedOk && nonRootComponentReopenedOk
      && nonRootComponentChainOk && nonRootComponentWorldMatrixOk
      && nonRootComponentUndoAfterReopenOk && nonRootComponentInvalidRejectedOk
      && nonRootComponentBinaryOk;
    reportLine(std::string("Editor properties stats: propertyFieldsExposed=") + yesNo(propertyFieldsExposedOk)
      + ", fieldMatrix=" + yesNo(fieldMatrixOk)
      + ", readOnlyGate=" + yesNo(readOnlyGateOk)
      + ", lightStaged=" + yesNo(lightStagedOk)
      + ", lightApplied=" + yesNo(lightAppliedOk)
      + ", cameraStaged=" + yesNo(cameraStagedOk)
      + ", cameraApplied=" + yesNo(cameraAppliedOk)
      + ", directionalLight=" + yesNo(directionalLightOk)
      + ", writeBack=" + yesNo(writeBackOk)
      + ", savedClean=" + yesNo(savedCleanOk)
      + ", reopenedFields=" + yesNo(reopenedFieldsOk)
      + ", undoAfterSave=" + yesNo(undoAfterSaveOk)
      + ", redoAfterSave=" + yesNo(redoAfterSaveOk)
      + ", undoFailureRollback=" + yesNo(undoFailureRollbackOk)
      + ", stalePendingDiscarded=" + yesNo(stalePendingDiscardedOk)
      + ", staleCommandRejected=" + yesNo(staleCommandRejectedOk)
      + ", invalidValueRejected=" + yesNo(invalidValueRejectedOk)
      + ", writeFailureRollback=" + yesNo(writeFailureRollbackOk)
      + ", runtimeCameraSynced=" + yesNo(runtimeCameraSyncedOk)
      + ", componentSectionRoundTrip=" + yesNo(componentSectionRoundTripOk)
      + ", nonRootComponentSaved=" + yesNo(nonRootComponentSavedOk)
      + ", nonRootComponentReopened=" + yesNo(nonRootComponentReopenedOk)
      + ", nonRootComponentChain=" + yesNo(nonRootComponentChainOk)
      + ", nonRootComponentWorldMatrix=" + yesNo(nonRootComponentWorldMatrixOk)
      + ", nonRootComponentUndoAfterReopen=" + yesNo(nonRootComponentUndoAfterReopenOk)
      + ", nonRootComponentInvalidRejected=" + yesNo(nonRootComponentInvalidRejectedOk)
      + ", nonRootComponentBinary=" + yesNo(nonRootComponentBinaryOk)
      + ", passed=" + yesNo(passed));
    if (!passed)
    {
      GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
    }
  }
}

namespace
{
	// F5-6 (S14 / S15): multi-selection batch property editing. Headless: one
	// batch command = one undo step + one state revision; one transaction Batch
	// record; per-type field groups; read-only gate; invalid input keeps the
	// frozen selection; stale callbacks are rejected; a failing target rolls the
	// already written targets back; Escape discards without history; save/reopen
	// persists the batch edits through the document projection.
	void reportEditorBatchEdit(GLframework::AppRuntimeContext& context)
	{
		using GLengine::Actor;
		using GLengine::ActorComponent;
		using GLengine::CameraComponent;
		using GLengine::LightComponent;
		using GLengine::MeshComponent;
		using GLengine::SceneComponent;
		using GLengine::Transform;
		using GLengine::Vector3;
		using GLframework::Material;
		using GLframework::Mesh;
		using GLframework::Object;
		using GLframework::PointLight;
		using GLengine::Serialization::SceneAsset;
		using GLengine::Serialization::SceneAssetBuildContext;
		using GLengine::Serialization::SceneAssetBuildStats;
		using GLengine::Serialization::SceneAssetCamera;
		using GLengine::Serialization::SceneAssetGeometry;
		using GLengine::Serialization::SceneAssetLight;
		using GLengine::Serialization::SceneAssetMaterial;
		using GLengine::Serialization::SceneAssetObject;
		using GLengine::Serialization::SceneAssetWorldBuilder;

		const float eps = 1.0e-4f;
		const auto near = [eps](float lhs, float rhs) { return std::fabs(lhs - rhs) <= eps; };
		const auto vecNear = [eps](const glm::vec3& lhs, const glm::vec3& rhs)
		{
			return std::fabs(lhs.x - rhs.x) <= eps && std::fabs(lhs.y - rhs.y) <= eps && std::fabs(lhs.z - rhs.z) <= eps;
		};
		const auto engineVecNear = [&vecNear](const Vector3& lhs, const glm::vec3& rhs)
		{
			return vecNear(glm::vec3(lhs.x, lhs.y, lhs.z), rhs);
		};
		const auto matricesNear = [eps](const glm::mat4& lhs, const glm::mat4& rhs)
		{
			for (int column = 0; column < 4; ++column)
			{
				for (int row = 0; row < 4; ++row)
				{
					if (std::fabs(lhs[column][row] - rhs[column][row]) > 1.0e-3f)
					{
						return false;
					}
				}
			}
			return true;
		};
		const auto mirrorMatches = [&matricesNear](const std::shared_ptr<Object>& mirror, const SceneComponent& component)
		{
			return mirror != nullptr && matricesNear(mirror->getModelMatrix(), component.getWorldMatrix());
		};
		const auto findFieldView = [](const std::vector<GL_EDITOR::BatchFieldView>& fields, GL_EDITOR::BatchEditField field) -> const GL_EDITOR::BatchFieldView*
		{
			for (const GL_EDITOR::BatchFieldView& view : fields)
			{
				if (view.field == field)
				{
					return &view;
				}
			}
			return nullptr;
		};

		bool batchTargetsOk = false;
		std::size_t batchTargetCount = 0;
		bool batchTransformAppliedOk = false;
		bool batchUndoRedoOk = false;
		bool singleUndoStepOk = false;
		bool batchDirtyClearedByUndoOk = false;
		bool syncFinalizeMatchesLegacyOk = false;
		bool transactionBatchOk = false;
		bool batchLightAppliedOk = false;
		bool batchCameraAppliedOk = false;
		bool mixedTypeGroupsOk = false;
		bool readonlyBatchDisabledOk = false;
		bool invalidKeepsValueOk = false;
		bool staleCallbackRejectedOk = false;
		bool failureRollbackOk = false;
		bool batchEscapeRollbackOk = false;
		bool historyCleanAfterEscapeOk = false;
		bool unchangedNoCommandOk = false;
		bool batchAxisEditOk = false;
		bool batchBinaryReopenOk = false;
		bool batchUndoRedoAfterSaveOk = false;
		bool batchReleaseDuringUndoOk = false;
		bool batchStaleDuringEditOk = false;
		bool batchPersistReopenOk = false;
		std::string persistDebug;
		double perfBatchMs = 0.0;

		// ---- probe world: 2 meshes, 2 point lights, 2 perspective cameras, a
		// plain SceneComponent (no mirror) and an unmapped legacy object ----
		GLengine::World world("Editor Batch Edit Probe World");
		GLengine::Level* level = world.getPersistentLevel();
		if (level == nullptr)
		{
			level = &world.createPersistentLevel();
		}
		const GL_EDITOR::DocumentGeneration generation = GL_EDITOR::sharedDocumentGeneration();

		std::shared_ptr<Mesh> meshMirrorA = std::make_shared<Mesh>(nullptr, std::make_shared<Material>());
		meshMirrorA->setName("Mesh Mirror A");
		std::shared_ptr<Mesh> meshMirrorB = std::make_shared<Mesh>(nullptr, std::make_shared<Material>());
		meshMirrorB->setName("Mesh Mirror B");
		std::shared_ptr<PointLight> lightMirrorA = std::make_shared<PointLight>();
		lightMirrorA->setName("Light Mirror A");
		lightMirrorA->setColor(glm::vec3(1.0f, 0.8f, 0.6f));
		lightMirrorA->setIntensity(2.0f);
		lightMirrorA->setSpecularIntensity(0.5f);
		lightMirrorA->setK(1.0f, 0.0f, 0.0f);
		lightMirrorA->setCastShadow(true);
		std::shared_ptr<PointLight> lightMirrorB = std::make_shared<PointLight>();
		lightMirrorB->setName("Light Mirror B");
		lightMirrorB->setColor(glm::vec3(0.6f, 0.8f, 1.0f));
		lightMirrorB->setIntensity(3.0f);
		lightMirrorB->setSpecularIntensity(0.75f);
		lightMirrorB->setK(1.5f, 0.25f, 0.5f);
		lightMirrorB->setCastShadow(false);
		std::shared_ptr<PerspectiveCamera> cameraMirrorA = std::make_shared<PerspectiveCamera>(
			glm::vec3(0.0f, 1.0f, 8.0f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(1.0f, 0.0f, 0.0f),
			45.0f, 1.5f, 0.1f, 100.0f);
		std::shared_ptr<PerspectiveCamera> cameraMirrorB = std::make_shared<PerspectiveCamera>(
			glm::vec3(2.0f, 1.0f, 9.0f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(1.0f, 0.0f, 0.0f),
			60.0f, 1.5f, 0.1f, 200.0f);
		std::shared_ptr<Object> unmappedObject = std::make_shared<Object>();
		unmappedObject->setName("Unmapped Object");

		MeshComponent* meshCompA = nullptr;
		MeshComponent* meshCompB = nullptr;
		LightComponent* lightCompA = nullptr;
		LightComponent* lightCompB = nullptr;
		CameraComponent* cameraCompA = nullptr;
		CameraComponent* cameraCompB = nullptr;
		SceneComponent* plainComp = nullptr;

		if (level != nullptr)
		{
			{
				Actor& actor = level->spawnActor<Actor>("Mesh A");
				actor.setPersistentId("batch:actor:mesh:a");
				MeshComponent& component = actor.createComponent<MeshComponent>(meshMirrorA, "Mesh A");
				component.setPersistentId("batch:mesh:a");
				actor.setRootComponent(&component);
				Transform transform = component.getRelativeTransform();
				transform.location = Vector3{ 0.0f, 0.0f, 0.0f };
				transform.scale = Vector3{ 1.0f, 1.0f, 1.0f };
				component.setRelativeTransform(transform);
				meshCompA = &component;
			}
			{
				Actor& actor = level->spawnActor<Actor>("Mesh B");
				actor.setPersistentId("batch:actor:mesh:b");
				MeshComponent& component = actor.createComponent<MeshComponent>(meshMirrorB, "Mesh B");
				component.setPersistentId("batch:mesh:b");
				actor.setRootComponent(&component);
				Transform transform = component.getRelativeTransform();
				transform.location = Vector3{ 5.0f, 0.0f, 0.0f };
				transform.scale = Vector3{ 1.0f, 1.0f, 1.0f };
				component.setRelativeTransform(transform);
				meshCompB = &component;
			}
			{
				Actor& actor = level->spawnActor<Actor>("Light A");
				actor.setPersistentId("batch:actor:light:a");
				LightComponent& component = actor.createComponent<LightComponent>(lightMirrorA, "Light A");
				component.setPersistentId("batch:light:a");
				actor.setRootComponent(&component);
				Transform transform = component.getRelativeTransform();
				transform.location = Vector3{ 0.0f, 1.0f, 0.0f };
				component.setRelativeTransform(transform);
				lightCompA = &component;
			}
			{
				Actor& actor = level->spawnActor<Actor>("Light B");
				actor.setPersistentId("batch:actor:light:b");
				LightComponent& component = actor.createComponent<LightComponent>(lightMirrorB, "Light B");
				component.setPersistentId("batch:light:b");
				actor.setRootComponent(&component);
				Transform transform = component.getRelativeTransform();
				transform.location = Vector3{ 2.0f, 1.0f, 0.0f };
				component.setRelativeTransform(transform);
				lightCompB = &component;
			}
			{
				Actor& actor = level->spawnActor<Actor>("Camera A");
				actor.setPersistentId("batch:actor:camera:a");
				CameraComponent& component = actor.createComponent<CameraComponent>(cameraMirrorA.get(), "Camera A");
				component.setPersistentId("batch:camera:a");
				actor.setRootComponent(&component);
				cameraCompA = &component;
			}
			{
				Actor& actor = level->spawnActor<Actor>("Camera B");
				actor.setPersistentId("batch:actor:camera:b");
				CameraComponent& component = actor.createComponent<CameraComponent>(cameraMirrorB.get(), "Camera B");
				component.setPersistentId("batch:camera:b");
				actor.setRootComponent(&component);
				cameraCompB = &component;
			}
			{
				Actor& actor = level->spawnActor<Actor>("Plain Actor");
				actor.setPersistentId("batch:actor:plain");
				SceneComponent& component = actor.createComponent<SceneComponent>("Plain Node");
				component.setPersistentId("batch:plain");
				actor.setRootComponent(&component);
				plainComp = &component;
			}
			if (meshCompA != nullptr) meshMirrorA->setWorldMatrix(meshCompA->getWorldMatrix());
			if (meshCompB != nullptr) meshMirrorB->setWorldMatrix(meshCompB->getWorldMatrix());
			if (lightCompA != nullptr) lightMirrorA->setWorldMatrix(lightCompA->getWorldMatrix());
			if (lightCompB != nullptr) lightMirrorB->setWorldMatrix(lightCompB->getWorldMatrix());
		}

		if (level == nullptr || meshCompA == nullptr || meshCompB == nullptr || lightCompA == nullptr ||
			lightCompB == nullptr || cameraCompA == nullptr || cameraCompB == nullptr || plainComp == nullptr)
		{
			reportLine(std::string("Editor batch edit stats: probeWorld=no, passed=no"));
			GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
			return;
		}

		GL_EDITOR::EditCommandStack stack{};
		GL_EDITOR::EditTransactionLog transactions{};
		GL_EDITOR::PendingBatchEdit pending{};
		GL_EDITOR::BatchEditBridge bridge{ &stack, &transactions, &pending };

		const auto resetSession = [&]()
		{
			stack.clear();
			transactions.clear();
			pending = GL_EDITOR::PendingBatchEdit{};
		};
		const auto collectFor = [&](const GL_EDITOR::SelectionContext& selection)
		{
			return GL_EDITOR::collectBatchEditTargets(selection, &world, &stack, true, generation);
		};
		const auto stageFor = [&](GL_EDITOR::SelectionContext& selection, GL_EDITOR::BatchEditField field, const glm::vec3& value)
		{
			return GL_EDITOR::stagePendingBatchField(bridge, selection, &world, true, field, value);
		};
		const auto setComponentSelection = [&](GL_EDITOR::SelectionContext& selection, std::initializer_list<ActorComponent*> components)
		{
			selection.kind = GL_EDITOR::SelectionKind::Component;
			selection.selectedComponents.assign(components.begin(), components.end());
			selection.selectedComponent = selection.selectedComponents.empty() ? nullptr : selection.selectedComponents.back();
			selection.label = selection.selectedComponent != nullptr ? selection.selectedComponent->getName() : std::string{};
			selection.documentGeneration = generation;
			selection.selectionVersion += 1u;
		};

		// ---- 1. object multi-selection: Location batch = one command / one undo step ----
		resetSession();
		{
			GL_EDITOR::SelectionContext selection{};
			selection.documentGeneration = generation;
			GL_EDITOR::selectObject(selection, meshMirrorA);
			GL_EDITOR::toggleObjectSelection(selection, meshMirrorB);
			const GL_EDITOR::BatchEditTargetSet targets = collectFor(selection);
			batchTargetCount = targets.targets.size();
			batchTargetsOk = targets.targets.size() == 2u && !targets.hasReadOnly
				&& targets.transformScope == 2u && targets.lightScope == 0u && targets.cameraScope == 0u;
			const std::vector<GL_EDITOR::BatchFieldView> fields = GL_EDITOR::buildBatchEditFields(targets);
			const GL_EDITOR::BatchFieldView* locationView = findFieldView(fields, GL_EDITOR::BatchEditField::Location);
			const bool mixedLocationOk = locationView != nullptr && locationView->available && locationView->mixed
				&& locationView->applicableCount == 2u && vecNear(locationView->value, glm::vec3(0.0f, 0.0f, 0.0f));

			const Transform meshABefore = meshCompA->getRelativeTransform();
			const Transform meshBBefore = meshCompB->getRelativeTransform();
			const std::size_t depthBefore = stack.getDepth();
			const std::uint64_t revisionBefore = stack.getStateRevision();
			const std::uint64_t serialBefore = stack.getOperationSerial();
			const std::size_t txBefore = transactions.getDepth();

			const GL_EDITOR::BatchEditOutcome staged = stageFor(selection, GL_EDITOR::BatchEditField::Location, glm::vec3(1.0f, 2.0f, 3.0f));
			const bool stagedOk = staged == GL_EDITOR::BatchEditOutcome::Staged && pending.active && pending.valid && pending.changed
				&& pending.targets.size() == 2u && pending.selectionVersion == selection.selectionVersion;
			const bool notWrittenWhilePending =
				GL_EDITOR::relativeTransformsEqual(meshCompA->getRelativeTransform(), meshABefore, eps)
				&& GL_EDITOR::relativeTransformsEqual(meshCompB->getRelativeTransform(), meshBBefore, eps)
				&& stack.getDepth() == depthBefore && transactions.getDepth() == txBefore;

			const std::uint64_t commitEpoch = pending.fieldEpoch;
			const GL_EDITOR::BatchEditOutcome committed = GL_EDITOR::finishPendingBatchField(bridge, commitEpoch);
			const bool applied = committed == GL_EDITOR::BatchEditOutcome::Committed && !pending.active
				&& pending.committedCount == 1 && pending.lastOutcome == GL_EDITOR::BatchEditOutcome::Committed
				&& engineVecNear(meshCompA->getRelativeTransform().location, glm::vec3(1.0f, 2.0f, 3.0f))
				&& engineVecNear(meshCompB->getRelativeTransform().location, glm::vec3(1.0f, 2.0f, 3.0f))
				&& mirrorMatches(meshMirrorA, *meshCompA) && mirrorMatches(meshMirrorB, *meshCompB);
			syncFinalizeMatchesLegacyOk = mirrorMatches(meshMirrorA, *meshCompA) && mirrorMatches(meshMirrorB, *meshCompB);
			batchTransformAppliedOk = mixedLocationOk && stagedOk && notWrittenWhilePending && applied;
			singleUndoStepOk = stack.getDepth() == depthBefore + 1u && stack.getRedoDepth() == 0u;

			const GL_EDITOR::EditTransactionRecord* latest = transactions.getLatestRecord();
			const bool closedLoopOk = latest != nullptr && latest->kind == GL_EDITOR::EditTransactionRecordKind::Batch
				&& latest->batchEntries.size() == 2u && latest->targetLabel == "Batch (2 edits)"
				&& latest->batchEntries[0].field == "Transform.Location"
				&& latest->batchEntries[1].field == "Transform.Location"
				&& near(latest->batchEntries[0].beforeValue.x, 0.0f)
				&& near(latest->batchEntries[1].beforeValue.x, 5.0f)
				&& near(latest->batchEntries[0].afterValue.x, 1.0f)
				&& near(latest->batchEntries[1].afterValue.x, 1.0f)
				&& transactions.getDepth() == txBefore + 1u
				&& transactions.getStateRevision() == revisionBefore + 1u
				&& stack.getStateRevision() == revisionBefore + 1u
				&& stack.getOperationSerial() == serialBefore + 1u && stack.isDirty();

			// Transaction log writebacks replay all targets of the Batch record.
			const bool txUndoOk = transactions.undoLatest().kind == GL_EDITOR::EditTransactionRecordKind::Batch
				&& GL_EDITOR::relativeTransformsEqual(meshCompA->getRelativeTransform(), meshABefore, eps)
				&& GL_EDITOR::relativeTransformsEqual(meshCompB->getRelativeTransform(), meshBBefore, eps)
				&& mirrorMatches(meshMirrorA, *meshCompA) && mirrorMatches(meshMirrorB, *meshCompB);
			const bool txRedoOk = transactions.redoLatest().kind == GL_EDITOR::EditTransactionRecordKind::Batch
				&& engineVecNear(meshCompA->getRelativeTransform().location, glm::vec3(1.0f, 2.0f, 3.0f))
				&& engineVecNear(meshCompB->getRelativeTransform().location, glm::vec3(1.0f, 2.0f, 3.0f))
				&& mirrorMatches(meshMirrorA, *meshCompA) && mirrorMatches(meshMirrorB, *meshCompB);
			transactionBatchOk = closedLoopOk && txUndoOk && txRedoOk;

			// One stack undo restores every target, the mirror and the clean revision.
			const bool undone = stack.undo();
			const bool undoOk = undone && stack.getDepth() == depthBefore && stack.getStateRevision() == revisionBefore
				&& !stack.isDirty() && stack.getSavedStateRevision() == revisionBefore
				&& GL_EDITOR::relativeTransformsEqual(meshCompA->getRelativeTransform(), meshABefore, eps)
				&& GL_EDITOR::relativeTransformsEqual(meshCompB->getRelativeTransform(), meshBBefore, eps)
				&& mirrorMatches(meshMirrorA, *meshCompA) && mirrorMatches(meshMirrorB, *meshCompB);
			const bool dirtyClearedByUndoOk = undoOk && !stack.isDirty();
			const bool redone = stack.redo();
			const bool redoOk = redone && stack.getDepth() == depthBefore + 1u && stack.getStateRevision() == revisionBefore + 1u
				&& stack.isDirty()
				&& engineVecNear(meshCompA->getRelativeTransform().location, glm::vec3(1.0f, 2.0f, 3.0f))
				&& engineVecNear(meshCompB->getRelativeTransform().location, glm::vec3(1.0f, 2.0f, 3.0f))
				&& mirrorMatches(meshMirrorA, *meshCompA) && mirrorMatches(meshMirrorB, *meshCompB);
			batchUndoRedoOk = undoOk && redoOk;
			batchDirtyClearedByUndoOk = dirtyClearedByUndoOk;
			syncFinalizeMatchesLegacyOk = syncFinalizeMatchesLegacyOk && redoOk;

			// Back to the baseline: the transaction log and the stack each undo once.
			(void)transactions.undoLatest();
			(void)stack.undo();
		}

		// ---- 2. light multi-selection: Light.Intensity batch ----
		resetSession();
		{
			GL_EDITOR::SelectionContext selection{};
			setComponentSelection(selection, { lightCompA, lightCompB });
			const GL_EDITOR::BatchEditTargetSet targets = collectFor(selection);
			const std::vector<GL_EDITOR::BatchFieldView> fields = GL_EDITOR::buildBatchEditFields(targets);
			const GL_EDITOR::BatchFieldView* intensityView = findFieldView(fields, GL_EDITOR::BatchEditField::LightIntensity);
			const GL_EDITOR::BatchFieldView* locationView = findFieldView(fields, GL_EDITOR::BatchEditField::Location);
			const bool fieldsOk = targets.targets.size() == 2u && targets.lightScope == 2u && targets.transformScope == 2u
				&& targets.allLightAttenuated && !targets.hasReadOnly
				&& intensityView != nullptr && intensityView->available && intensityView->mixed
				&& locationView != nullptr && locationView->available;
			const std::size_t depthBefore = stack.getDepth();
			const std::uint64_t revisionBefore = stack.getStateRevision();
			const GL_EDITOR::BatchEditOutcome staged = stageFor(selection, GL_EDITOR::BatchEditField::LightIntensity, glm::vec3(7.5f, 0.0f, 0.0f));
			const bool stagedOk = staged == GL_EDITOR::BatchEditOutcome::Staged && pending.active && pending.targets.size() == 2u
				&& pending.selectedCount == 2u;
			const bool notWritten = near(lightMirrorA->getIntensity(), 2.0f) && near(lightMirrorB->getIntensity(), 3.0f);
			const GL_EDITOR::BatchEditOutcome committed = GL_EDITOR::finishPendingBatchField(bridge, pending.fieldEpoch);
			const GL_EDITOR::EditTransactionRecord* latest = transactions.getLatestRecord();
			const bool lightFieldsWritten = near(lightMirrorA->getIntensity(), 7.5f) && near(lightMirrorB->getIntensity(), 7.5f)
				&& near(GL_EDITOR::readLightFieldSnapshot(*lightCompA).intensity, 7.5f)
				&& near(GL_EDITOR::readLightFieldSnapshot(*lightCompB).intensity, 7.5f)
				&& near(lightMirrorA->getSpecularIntensity(), 0.5f) && near(lightMirrorB->getSpecularIntensity(), 0.75f)
				&& lightMirrorA->getCastShadow() == true && lightMirrorB->getCastShadow() == false;
			const bool batchRecordOk = latest != nullptr && latest->kind == GL_EDITOR::EditTransactionRecordKind::Batch
				&& latest->batchEntries.size() == 2u && latest->batchEntries[0].field == "Light.Intensity"
				&& near(latest->batchEntries[0].beforeValue.x, 2.0f) && near(latest->batchEntries[1].beforeValue.x, 3.0f)
				&& near(latest->batchEntries[0].afterValue.x, 7.5f) && near(latest->batchEntries[1].afterValue.x, 7.5f);
			const bool stackOk = committed == GL_EDITOR::BatchEditOutcome::Committed && stack.getDepth() == depthBefore + 1u
				&& stack.getStateRevision() == revisionBefore + 1u && stack.isDirty();
			const bool undoOk = stack.undo()
				&& near(lightMirrorA->getIntensity(), 2.0f) && near(lightMirrorB->getIntensity(), 3.0f)
				&& near(GL_EDITOR::readLightFieldSnapshot(*lightCompA).intensity, 2.0f)
				&& near(GL_EDITOR::readLightFieldSnapshot(*lightCompB).intensity, 3.0f)
				&& stack.getStateRevision() == revisionBefore && !stack.isDirty();
			const bool redoOk = stack.redo()
				&& near(lightMirrorA->getIntensity(), 7.5f) && near(lightMirrorB->getIntensity(), 7.5f)
				&& stack.getDepth() == depthBefore + 1u;
			(void)stack.undo();
			batchLightAppliedOk = fieldsOk && stagedOk && notWritten && lightFieldsWritten && batchRecordOk && stackOk && undoOk && redoOk;
		}

		// ---- 3. camera multi-selection: Camera.Fov batch ----
		resetSession();
		{
			GL_EDITOR::SelectionContext selection{};
			setComponentSelection(selection, { cameraCompA, cameraCompB });
			const GL_EDITOR::BatchEditTargetSet targets = collectFor(selection);
			const std::vector<GL_EDITOR::BatchFieldView> fields = GL_EDITOR::buildBatchEditFields(targets);
			const GL_EDITOR::BatchFieldView* fovView = findFieldView(fields, GL_EDITOR::BatchEditField::CameraFov);
			const GL_EDITOR::BatchFieldView* locationView = findFieldView(fields, GL_EDITOR::BatchEditField::Location);
			const bool fieldsOk = targets.targets.size() == 2u && !targets.hasReadOnly && targets.cameraScope == 2u
				&& targets.transformScope == 0u && targets.allCamerasPerspective
				&& fovView != nullptr && fovView->available && fovView->mixed
				&& locationView != nullptr && !locationView->available;
			const std::size_t depthBefore = stack.getDepth();
			const std::uint64_t revisionBefore = stack.getStateRevision();
			const GL_EDITOR::BatchEditOutcome staged = stageFor(selection, GL_EDITOR::BatchEditField::CameraFov, glm::vec3(72.0f, 0.0f, 0.0f));
			const bool stagedOk = staged == GL_EDITOR::BatchEditOutcome::Staged && pending.targets.size() == 2u;
			const bool notWritten = near(cameraMirrorA->getFovy(), 45.0f) && near(cameraMirrorB->getFovy(), 60.0f);
			const GL_EDITOR::BatchEditOutcome committed = GL_EDITOR::finishPendingBatchField(bridge, pending.fieldEpoch);
			const GL_EDITOR::EditTransactionRecord* latest = transactions.getLatestRecord();
			const bool cameraFieldsWritten = near(cameraMirrorA->getFovy(), 72.0f) && near(cameraMirrorB->getFovy(), 72.0f)
				&& near(cameraMirrorA->getAspect(), 1.5f) && near(cameraMirrorB->getAspect(), 1.5f)
				&& near(cameraMirrorA->mNear, 0.1f) && near(cameraMirrorB->mNear, 0.1f)
				&& near(cameraMirrorA->mFar, 100.0f) && near(cameraMirrorB->mFar, 200.0f)
				&& near(GL_EDITOR::readCameraFieldSnapshot(*cameraCompA).fov, 72.0f)
				&& near(GL_EDITOR::readCameraFieldSnapshot(*cameraCompB).fov, 72.0f);
			const bool batchRecordOk = latest != nullptr && latest->kind == GL_EDITOR::EditTransactionRecordKind::Batch
				&& latest->batchEntries.size() == 2u && latest->batchEntries[0].field == "Camera.Fov"
				&& near(latest->batchEntries[0].beforeValue.x, 45.0f) && near(latest->batchEntries[1].beforeValue.x, 60.0f)
				&& near(latest->batchEntries[0].afterValue.x, 72.0f) && near(latest->batchEntries[1].afterValue.x, 72.0f);
			const bool stackOk = committed == GL_EDITOR::BatchEditOutcome::Committed && stack.getDepth() == depthBefore + 1u
				&& stack.getStateRevision() == revisionBefore + 1u && stack.isDirty();
			const bool undoOk = stack.undo()
				&& near(cameraMirrorA->getFovy(), 45.0f) && near(cameraMirrorB->getFovy(), 60.0f)
				&& near(GL_EDITOR::readCameraFieldSnapshot(*cameraCompA).fov, 45.0f)
				&& near(GL_EDITOR::readCameraFieldSnapshot(*cameraCompB).fov, 60.0f)
				&& stack.getStateRevision() == revisionBefore && !stack.isDirty();
			const bool redoOk = stack.redo()
				&& near(cameraMirrorA->getFovy(), 72.0f) && near(cameraMirrorB->getFovy(), 72.0f)
				&& stack.getDepth() == depthBefore + 1u;
			(void)stack.undo();
			batchCameraAppliedOk = fieldsOk && stagedOk && notWritten && cameraFieldsWritten && batchRecordOk && stackOk && undoOk && redoOk;
		}

		// ---- 4. mixed-type selection: per-group scope; each group writes only its targets ----
		resetSession();
		{
			GL_EDITOR::SelectionContext mixed{};
			setComponentSelection(mixed, { meshCompA, meshCompB, lightCompA, lightCompB, cameraCompA, cameraCompB });
			const GL_EDITOR::BatchEditTargetSet targets = collectFor(mixed);
			const std::vector<GL_EDITOR::BatchFieldView> fields = GL_EDITOR::buildBatchEditFields(targets);
			const GL_EDITOR::BatchFieldView* locationView = findFieldView(fields, GL_EDITOR::BatchEditField::Location);
			const GL_EDITOR::BatchFieldView* intensityView = findFieldView(fields, GL_EDITOR::BatchEditField::LightIntensity);
			const GL_EDITOR::BatchFieldView* fovView = findFieldView(fields, GL_EDITOR::BatchEditField::CameraFov);
			const bool fieldsOk = targets.targets.size() == 6u && !targets.hasReadOnly
				&& targets.transformScope == 4u && targets.lightScope == 2u && targets.cameraScope == 2u
				&& locationView != nullptr && locationView->available && locationView->applicableCount == 4u
				&& intensityView != nullptr && intensityView->available && intensityView->applicableCount == 2u
				&& fovView != nullptr && fovView->available && fovView->applicableCount == 2u;
			const Transform meshABefore = meshCompA->getRelativeTransform();
			const Transform meshBBefore = meshCompB->getRelativeTransform();
			const Transform lightABefore = lightCompA->getRelativeTransform();
			const Transform lightBBefore = lightCompB->getRelativeTransform();
			const Transform cameraABefore = cameraCompA->getRelativeTransform();
			const Transform cameraBBefore = cameraCompB->getRelativeTransform();
			const float intensityABefore = lightMirrorA->getIntensity();
			const float intensityBBefore = lightMirrorB->getIntensity();
			const float fovABefore = cameraMirrorA->getFovy();
			const float fovBBefore = cameraMirrorB->getFovy();

			// Transform group: the four mirror-bearing targets (meshes + lights), never cameras.
			const GL_EDITOR::BatchEditOutcome locStaged = stageFor(mixed, GL_EDITOR::BatchEditField::Location, glm::vec3(9.0f, 8.0f, 7.0f));
			const bool locPendingOk = locStaged == GL_EDITOR::BatchEditOutcome::Staged && pending.targets.size() == 4u;
			const GL_EDITOR::BatchEditOutcome locCommitted = GL_EDITOR::finishPendingBatchField(bridge, pending.fieldEpoch);
			const GL_EDITOR::EditTransactionRecord* locRecord = transactions.getLatestRecord();
			const bool locOk = locPendingOk && locCommitted == GL_EDITOR::BatchEditOutcome::Committed
				&& engineVecNear(meshCompA->getRelativeTransform().location, glm::vec3(9.0f, 8.0f, 7.0f))
				&& engineVecNear(meshCompB->getRelativeTransform().location, glm::vec3(9.0f, 8.0f, 7.0f))
				&& engineVecNear(lightCompA->getRelativeTransform().location, glm::vec3(9.0f, 8.0f, 7.0f))
				&& engineVecNear(lightCompB->getRelativeTransform().location, glm::vec3(9.0f, 8.0f, 7.0f))
				&& GL_EDITOR::relativeTransformsEqual(cameraCompA->getRelativeTransform(), cameraABefore, eps)
				&& GL_EDITOR::relativeTransformsEqual(cameraCompB->getRelativeTransform(), cameraBBefore, eps)
				&& locRecord != nullptr && locRecord->batchEntries.size() == 4u;

			// Light group: only the two lights.
			const GL_EDITOR::BatchEditOutcome intStaged = stageFor(mixed, GL_EDITOR::BatchEditField::LightIntensity, glm::vec3(4.25f, 0.0f, 0.0f));
			const bool intPendingOk = intStaged == GL_EDITOR::BatchEditOutcome::Staged && pending.targets.size() == 2u;
			const GL_EDITOR::BatchEditOutcome intCommitted = GL_EDITOR::finishPendingBatchField(bridge, pending.fieldEpoch);
			const GL_EDITOR::EditTransactionRecord* intRecord = transactions.getLatestRecord();
			const bool intOk = intPendingOk && intCommitted == GL_EDITOR::BatchEditOutcome::Committed
				&& near(lightMirrorA->getIntensity(), 4.25f) && near(lightMirrorB->getIntensity(), 4.25f)
				&& GL_EDITOR::relativeTransformsEqual(meshCompA->getRelativeTransform(), Transform{ Vector3{ 9.0f, 8.0f, 7.0f }, meshABefore.rotation, meshABefore.scale }, eps)
				&& intRecord != nullptr && intRecord->batchEntries.size() == 2u;

			// Camera group: only the two cameras.
			const GL_EDITOR::BatchEditOutcome fovStaged = stageFor(mixed, GL_EDITOR::BatchEditField::CameraFov, glm::vec3(66.0f, 0.0f, 0.0f));
			const bool fovPendingOk = fovStaged == GL_EDITOR::BatchEditOutcome::Staged && pending.targets.size() == 2u;
			const GL_EDITOR::BatchEditOutcome fovCommitted = GL_EDITOR::finishPendingBatchField(bridge, pending.fieldEpoch);
			const GL_EDITOR::EditTransactionRecord* fovRecord = transactions.getLatestRecord();
			const bool fovOk = fovPendingOk && fovCommitted == GL_EDITOR::BatchEditOutcome::Committed
				&& near(cameraMirrorA->getFovy(), 66.0f) && near(cameraMirrorB->getFovy(), 66.0f)
				&& near(lightMirrorA->getIntensity(), 4.25f)
				&& fovRecord != nullptr && fovRecord->batchEntries.size() == 2u;
			const bool depthOk = stack.getDepth() == 3u;

			// Undo all three: every group is restored and the history is clean again.
			const bool undoOk = stack.undo() && stack.undo() && stack.undo()
				&& GL_EDITOR::relativeTransformsEqual(meshCompA->getRelativeTransform(), meshABefore, eps)
				&& GL_EDITOR::relativeTransformsEqual(meshCompB->getRelativeTransform(), meshBBefore, eps)
				&& GL_EDITOR::relativeTransformsEqual(lightCompA->getRelativeTransform(), lightABefore, eps)
				&& GL_EDITOR::relativeTransformsEqual(lightCompB->getRelativeTransform(), lightBBefore, eps)
				&& near(lightMirrorA->getIntensity(), intensityABefore) && near(lightMirrorB->getIntensity(), intensityBBefore)
				&& near(cameraMirrorA->getFovy(), fovABefore) && near(cameraMirrorB->getFovy(), fovBBefore)
				&& stack.getDepth() == 0u && stack.getStateRevision() == 1u && !stack.isDirty();
			mixedTypeGroupsOk = fieldsOk && locOk && intOk && fovOk && depthOk && undoOk;
		}

		// ---- 5. read-only target disables the whole batch with an explicit reason ----
		resetSession();
		{
			// (a) component selection: writable mesh + plain SceneComponent (no mirror)
			GL_EDITOR::SelectionContext combined{};
			setComponentSelection(combined, { meshCompA, plainComp });
			const GL_EDITOR::BatchEditTargetSet targets = collectFor(combined);
			const std::vector<GL_EDITOR::BatchFieldView> fields = GL_EDITOR::buildBatchEditFields(targets);
			bool allUnavailable = !fields.empty();
			bool mentionsReadOnly = false;
			for (const GL_EDITOR::BatchFieldView& view : fields)
			{
				allUnavailable = allUnavailable && !view.available;
				if (view.unavailableReason.find("read-only targets") != std::string::npos)
				{
					mentionsReadOnly = true;
				}
			}
			bool mentionsPlain = false;
			for (const std::string& reason : targets.readOnlyReasons)
			{
				if (reason.find("Plain Node") != std::string::npos)
				{
					mentionsPlain = true;
				}
			}
			const Transform meshBefore = meshCompA->getRelativeTransform();
			const std::size_t depthBefore = stack.getDepth();
			const GL_EDITOR::BatchEditOutcome staged = stageFor(combined, GL_EDITOR::BatchEditField::Location, glm::vec3(3.0f, 3.0f, 3.0f));
			const bool rejected = staged == GL_EDITOR::BatchEditOutcome::Invalid && !pending.active
				&& GL_EDITOR::relativeTransformsEqual(meshCompA->getRelativeTransform(), meshBefore, eps)
				&& stack.getDepth() == depthBefore;

			// (b) object selection: mapped mesh + unmapped legacy object
			GL_EDITOR::SelectionContext partial{};
			partial.documentGeneration = generation;
			GL_EDITOR::selectObject(partial, meshMirrorA);
			GL_EDITOR::toggleObjectSelection(partial, unmappedObject);
			const GL_EDITOR::BatchEditTargetSet objectTargets = collectFor(partial);
			const std::vector<GL_EDITOR::BatchFieldView> objectFields = GL_EDITOR::buildBatchEditFields(objectTargets);
			bool objectAllUnavailable = !objectFields.empty();
			for (const GL_EDITOR::BatchFieldView& view : objectFields)
			{
				objectAllUnavailable = objectAllUnavailable && !view.available;
			}
			const bool objectReadOnly = objectTargets.hasReadOnly && objectTargets.targets.size() == 2u
				&& objectTargets.readOnlyLabels.size() == 1u && objectTargets.readOnlyLabels[0] == "Unmapped Object"
				&& !objectTargets.readOnlyReasons.empty()
				&& objectTargets.readOnlyReasons[0].find("not mapped to a SceneComponent") != std::string::npos;
			const GL_EDITOR::BatchEditOutcome objectStaged = stageFor(partial, GL_EDITOR::BatchEditField::Location, glm::vec3(3.5f, 0.0f, 0.0f));
			const bool objectRejected = objectStaged == GL_EDITOR::BatchEditOutcome::Invalid && !pending.active
				&& GL_EDITOR::relativeTransformsEqual(meshCompA->getRelativeTransform(), meshBefore, eps);

			// (c) read-only World: every target is read-only
			const GL_EDITOR::BatchEditTargetSet readOnlyTargets = GL_EDITOR::collectBatchEditTargets(combined, &world, &stack, false, generation);
			const std::vector<GL_EDITOR::BatchFieldView> readOnlyFields = GL_EDITOR::buildBatchEditFields(readOnlyTargets);
			bool worldReadOnlyRejected = readOnlyTargets.hasReadOnly && readOnlyTargets.targets.size() == 2u
				&& !readOnlyFields.empty();
			for (const GL_EDITOR::BatchFieldView& view : readOnlyFields)
			{
				worldReadOnlyRejected = worldReadOnlyRejected && !view.available;
			}
			readonlyBatchDisabledOk = allUnavailable && mentionsReadOnly && mentionsPlain && rejected
				&& objectAllUnavailable && objectReadOnly && objectRejected && worldReadOnlyRejected;
		}

		// ---- 6. invalid input keeps the value, the error and the frozen selection ----
		resetSession();
		{
			GL_EDITOR::SelectionContext selection{};
			setComponentSelection(selection, { lightCompA, lightCompB });
			const float intensityABefore = lightMirrorA->getIntensity();
			const float intensityBBefore = lightMirrorB->getIntensity();
			const std::uint64_t frozenVersion = selection.selectionVersion;
			const GL_EDITOR::BatchEditOutcome invalidStage = stageFor(selection, GL_EDITOR::BatchEditField::LightIntensity, glm::vec3(-1.0f, 0.0f, 0.0f));
			const bool invalidOk = invalidStage == GL_EDITOR::BatchEditOutcome::Invalid && pending.active && !pending.valid
				&& !pending.changed
				&& pending.error.find("invalid-value") != std::string::npos
				&& pending.error.find("Intensity") != std::string::npos
				&& near(lightMirrorA->getIntensity(), intensityABefore) && near(lightMirrorB->getIntensity(), intensityBBefore)
				&& stack.getDepth() == 0u && !stack.isDirty() && transactions.getDepth() == 0u;
			// The user clicks another target while the pending input is invalid: the
			// frozen selection and the error are kept.
			GL_EDITOR::selectComponent(selection, cameraCompA, "Camera A");
			const bool selectionMoved = selection.kind == GL_EDITOR::SelectionKind::Component
				&& selection.selectedComponents.size() == 1u && selection.selectedComponents[0] == cameraCompA
				&& selection.selectionVersion != frozenVersion;
			const GL_EDITOR::BatchEditOutcome gateOutcome = GL_EDITOR::handleBatchSelectionChange(bridge, selection, &world, true);
			const bool selectionRestored = gateOutcome == GL_EDITOR::BatchEditOutcome::Invalid && pending.active && !pending.valid
				&& selection.kind == GL_EDITOR::SelectionKind::Component
				&& selection.selectedComponents.size() == 2u
				&& selection.selectedComponents[0] == lightCompA && selection.selectedComponents[1] == lightCompB
				&& selection.selectedComponent == lightCompB && selection.selectionVersion == frozenVersion
				&& near(lightMirrorA->getIntensity(), intensityABefore) && near(lightMirrorB->getIntensity(), intensityBBefore);
			// Correcting the value on the same pending edit stages and commits normally.
			const GL_EDITOR::BatchEditOutcome corrected = stageFor(selection, GL_EDITOR::BatchEditField::LightIntensity, glm::vec3(5.0f, 0.0f, 0.0f));
			const bool correctedStaged = corrected == GL_EDITOR::BatchEditOutcome::Staged && pending.active && pending.valid
				&& pending.changed && pending.error.empty();
			const GL_EDITOR::BatchEditOutcome committed = GL_EDITOR::finishPendingBatchField(bridge, pending.fieldEpoch);
			const bool correctedCommitted = committed == GL_EDITOR::BatchEditOutcome::Committed
				&& near(lightMirrorA->getIntensity(), 5.0f) && near(lightMirrorB->getIntensity(), 5.0f)
				&& stack.getDepth() == 1u && stack.isDirty();
			(void)stack.undo();
			invalidKeepsValueOk = invalidOk && selectionMoved && selectionRestored && correctedStaged && correctedCommitted
				&& near(lightMirrorA->getIntensity(), intensityABefore) && near(lightMirrorB->getIntensity(), intensityBBefore);
		}

		// ---- 7. late field callbacks are rejected by epoch and never write the current selection ----
		resetSession();
		{
			// (a) callback from the previous field epoch after a commit
			GL_EDITOR::SelectionContext lights{};
			setComponentSelection(lights, { lightCompA, lightCompB });
			const GL_EDITOR::BatchEditOutcome firstStaged = stageFor(lights, GL_EDITOR::BatchEditField::LightIntensity, glm::vec3(6.0f, 0.0f, 0.0f));
			const std::uint64_t firstEpoch = pending.fieldEpoch;
			const GL_EDITOR::BatchEditOutcome firstCommitted = GL_EDITOR::finishPendingBatchField(bridge, firstEpoch);
			const bool firstOk = firstStaged == GL_EDITOR::BatchEditOutcome::Staged && firstCommitted == GL_EDITOR::BatchEditOutcome::Committed
				&& near(lightMirrorA->getIntensity(), 6.0f) && near(lightMirrorB->getIntensity(), 6.0f);
			const int staleBefore = pending.staleCallbackCount;
			const std::size_t depthBefore = stack.getDepth();
			const GL_EDITOR::BatchEditOutcome lateAfterCommit = GL_EDITOR::finishPendingBatchField(bridge, firstEpoch);
			const bool lateOk = lateAfterCommit == GL_EDITOR::BatchEditOutcome::Stale
				&& pending.staleCallbackCount == staleBefore + 1
				&& stack.getDepth() == depthBefore && !pending.active
				&& near(lightMirrorA->getIntensity(), 6.0f) && near(lightMirrorB->getIntensity(), 6.0f);
			(void)stack.undo();

			// (b) selection gate commits the frozen targets; a late callback for the old
			// field arrives while the new camera selection is current: rejected, and it
			// must not write into the new selection's targets.
			GL_EDITOR::SelectionContext secondLights{};
			setComponentSelection(secondLights, { lightCompA, lightCompB });
			const GL_EDITOR::BatchEditOutcome secondStaged = stageFor(secondLights, GL_EDITOR::BatchEditField::LightIntensity, glm::vec3(9.0f, 0.0f, 0.0f));
			const std::uint64_t secondEpoch = pending.fieldEpoch;
			const float cameraFovBefore = cameraMirrorA->getFovy();
			const float cameraFovBBefore = cameraMirrorB->getFovy();
			GL_EDITOR::selectComponent(secondLights, cameraCompA, "Camera A");
			GL_EDITOR::toggleComponentSelection(secondLights, cameraCompB, "Camera B");
			const bool nowCameras = secondLights.kind == GL_EDITOR::SelectionKind::Component
				&& secondLights.selectedComponents.size() == 2u && secondLights.selectedComponents[0] == cameraCompA
				&& secondLights.selectedComponents[1] == cameraCompB;
			const GL_EDITOR::BatchEditOutcome gate = GL_EDITOR::handleBatchSelectionChange(bridge, secondLights, &world, true);
			const bool gateOk = gate == GL_EDITOR::BatchEditOutcome::Committed && nowCameras && !pending.active
				&& near(lightMirrorA->getIntensity(), 9.0f) && near(lightMirrorB->getIntensity(), 9.0f)
				&& near(cameraMirrorA->getFovy(), cameraFovBefore) && near(cameraMirrorB->getFovy(), cameraFovBBefore);
			const int staleBeforeLate = pending.staleCallbackCount;
			const std::size_t depthAfterGate = stack.getDepth();
			const GL_EDITOR::BatchEditOutcome lateAfterGate = GL_EDITOR::finishPendingBatchField(bridge, secondEpoch);
			const bool lateGateOk = lateAfterGate == GL_EDITOR::BatchEditOutcome::Stale
				&& pending.staleCallbackCount == staleBeforeLate + 1
				&& stack.getDepth() == depthAfterGate
				&& near(cameraMirrorA->getFovy(), cameraFovBefore) && near(cameraMirrorB->getFovy(), cameraFovBBefore)
				&& near(lightMirrorA->getIntensity(), 9.0f) && near(lightMirrorB->getIntensity(), 9.0f);
			(void)stack.undo();
			staleCallbackRejectedOk = firstOk && lateOk && secondStaged == GL_EDITOR::BatchEditOutcome::Staged && gateOk && lateGateOk;
		}

		// ---- 8. failing target: already written targets roll back; nothing is recorded ----
		resetSession();
		{
			const Transform meshABefore = meshCompA->getRelativeTransform();
			const Transform meshBBefore = meshCompB->getRelativeTransform();
			const std::size_t depthBefore = stack.getDepth();
			const std::uint64_t revisionBefore = stack.getStateRevision();
			const std::uint64_t serialBefore = stack.getOperationSerial();
			GL_EDITOR::BatchTransformTarget first{};
			first.label = "Mesh A";
			first.persistentId = meshCompA->getPersistentId();
			first.fallback = meshCompA;
			first.before = meshABefore;
			first.after = meshABefore;
			first.after.location = Vector3{ 4.0f, 4.0f, 4.0f };
			GL_EDITOR::BatchTransformTarget second{};
			second.label = "Mesh B";
			second.persistentId = meshCompB->getPersistentId();
			second.fallback = meshCompB;
			second.before = meshBBefore;
			second.after = meshBBefore;
			second.after.location = Vector3{ 5.0f, 5.0f, 5.0f };
			const std::string failingId = meshCompB->getPersistentId();
			const auto failingWriter = [failingId](GLengine::SceneComponent& component, const Transform& transform)
			{
				if (component.getPersistentId() == failingId)
				{
					return false;
				}
				return GL_EDITOR::applySceneComponentRelativeTransform(component, transform);
			};
			GL_EDITOR::EditorBatchSetRelativeTransformCommand command(
				"Batch failing probe", &world, generation, { first, second }, failingWriter);
			const GL_EDITOR::CommandApplyResult applied = command.apply();
			const bool appliedOk = !applied.ok && applied.failedIndex == 1u && applied.rolledBack
				&& applied.reason.find("write-failed: Mesh B") != std::string::npos
				&& command.failedTargetLabel() == "Mesh B"
				&& GL_EDITOR::relativeTransformsEqual(meshCompA->getRelativeTransform(), meshABefore, eps)
				&& GL_EDITOR::relativeTransformsEqual(meshCompB->getRelativeTransform(), meshBBefore, eps)
				&& mirrorMatches(meshMirrorA, *meshCompA) && mirrorMatches(meshMirrorB, *meshCompB);
			auto failingCommand = std::make_unique<GL_EDITOR::EditorBatchSetRelativeTransformCommand>(
				"Batch failing probe", &world, generation,
				std::vector<GL_EDITOR::BatchTransformTarget>{ first, second }, failingWriter);
			const GL_EDITOR::CommandApplyResult pushed = stack.push(std::move(failingCommand));
			const bool pushOk = !pushed.ok && stack.getDepth() == depthBefore
				&& stack.getStateRevision() == revisionBefore && stack.getOperationSerial() == serialBefore
				&& !stack.isDirty() && transactions.getDepth() == 0u && !transactions.isDirty()
				&& GL_EDITOR::relativeTransformsEqual(meshCompA->getRelativeTransform(), meshABefore, eps)
				&& GL_EDITOR::relativeTransformsEqual(meshCompB->getRelativeTransform(), meshBBefore, eps);

			// A refused undo keeps the entry, the state revision and the operation serial.
			bool failUndo = false;
			const auto guardedWriter = [&failUndo](GLengine::SceneComponent& component, const Transform& transform)
			{
				if (failUndo)
				{
					return false;
				}
				return GL_EDITOR::applySceneComponentRelativeTransform(component, transform);
			};
			auto undoProbe = std::make_unique<GL_EDITOR::EditorBatchSetRelativeTransformCommand>(
				"Batch undo failure probe", &world, generation,
				std::vector<GL_EDITOR::BatchTransformTarget>{ first, second }, guardedWriter);
			const GL_EDITOR::CommandApplyResult undoProbePushed = stack.push(std::move(undoProbe));
			const std::uint64_t revisionAfterPush = stack.getStateRevision();
			const std::uint64_t serialAfterPush = stack.getOperationSerial();
			failUndo = true;
			const bool undoRefused = stack.undo();
			const bool undoRefusedOk = undoProbePushed.ok && !undoRefused
				&& stack.getDepth() == depthBefore + 1u && stack.getStateRevision() == revisionAfterPush
				&& stack.getOperationSerial() == serialAfterPush;
			failUndo = false;
			const bool undoRetry = stack.undo();
			const bool undoRetryOk = undoRetry && stack.getDepth() == depthBefore
				&& GL_EDITOR::relativeTransformsEqual(meshCompA->getRelativeTransform(), meshABefore, eps)
				&& GL_EDITOR::relativeTransformsEqual(meshCompB->getRelativeTransform(), meshBBefore, eps);
			failureRollbackOk = appliedOk && pushOk && undoRefusedOk && undoRetryOk;
		}

		// ---- 9. Escape discards without writing; unchanged input pushes nothing ----
		resetSession();
		{
			GL_EDITOR::SelectionContext selection{};
			selection.documentGeneration = generation;
			GL_EDITOR::selectObject(selection, meshMirrorA);
			GL_EDITOR::toggleObjectSelection(selection, meshMirrorB);
			const Transform meshABefore = meshCompA->getRelativeTransform();
			const Transform meshBBefore = meshCompB->getRelativeTransform();
			const std::uint64_t versionBefore = selection.selectionVersion;
			const std::size_t depthBefore = stack.getDepth();
			const std::uint64_t revisionBefore = stack.getStateRevision();
			const std::uint64_t serialBefore = stack.getOperationSerial();
			const GL_EDITOR::BatchEditOutcome staged = stageFor(selection, GL_EDITOR::BatchEditField::Location, glm::vec3(7.0f, 7.0f, 7.0f));
			const bool stagedOk = staged == GL_EDITOR::BatchEditOutcome::Staged && pending.active && pending.changed;
			// Escape: copy the frozen selection, discard the pending value, restore the selection.
			const GL_EDITOR::BatchFrozenSelection frozen = pending.frozenSelection;
			const bool discarded = GL_EDITOR::discardPendingBatchEdit(bridge);
			GL_EDITOR::restoreBatchFrozenSelection(selection, frozen);
			const bool escapeOk = stagedOk && discarded && !pending.active
				&& pending.lastOutcome == GL_EDITOR::BatchEditOutcome::Discarded
				&& GL_EDITOR::relativeTransformsEqual(meshCompA->getRelativeTransform(), meshABefore, eps)
				&& GL_EDITOR::relativeTransformsEqual(meshCompB->getRelativeTransform(), meshBBefore, eps)
				&& mirrorMatches(meshMirrorA, *meshCompA) && mirrorMatches(meshMirrorB, *meshCompB)
				&& selection.kind == GL_EDITOR::SelectionKind::Object && selection.selectionVersion == versionBefore
				&& GL_EDITOR::getSelectedObjects(selection).size() == 2u;
			const bool historyClean = stack.getDepth() == depthBefore && stack.getRedoDepth() == 0u
				&& stack.getStateRevision() == revisionBefore && stack.getOperationSerial() == serialBefore
				&& !stack.isDirty() && stack.getSavedStateRevision() == revisionBefore
				&& transactions.getDepth() == 0u && !transactions.isDirty() && transactions.getRedoDepth() == 0u;
			batchEscapeRollbackOk = escapeOk;
			historyCleanAfterEscapeOk = escapeOk && historyClean;

			// A late callback after Escape is stale and stages nothing.
			const GL_EDITOR::BatchEditOutcome late = GL_EDITOR::finishPendingBatchField(bridge, pending.fieldEpoch - 1u);
			const bool lateStale = late == GL_EDITOR::BatchEditOutcome::Stale && !pending.active
				&& GL_EDITOR::relativeTransformsEqual(meshCompA->getRelativeTransform(), meshABefore, eps);

			// Unchanged value: no command, no transaction, no dirty transition.
			GL_EDITOR::SelectionContext equalCameras{};
			setComponentSelection(equalCameras, { cameraCompA, cameraCompB });
			const float aspectA = cameraMirrorA->getAspect();
			const float aspectB = cameraMirrorB->getAspect();
			bool unchangedOk = false;
			if (near(aspectA, aspectB))
			{
				const GL_EDITOR::BatchEditOutcome unchangedStaged = stageFor(equalCameras, GL_EDITOR::BatchEditField::CameraAspect, glm::vec3(aspectA, 0.0f, 0.0f));
				const bool unchangedPending = unchangedStaged == GL_EDITOR::BatchEditOutcome::Staged && pending.active && !pending.changed;
				const GL_EDITOR::BatchEditOutcome unchangedFinish = GL_EDITOR::finishPendingBatchField(bridge, pending.fieldEpoch);
				unchangedOk = unchangedPending && unchangedFinish == GL_EDITOR::BatchEditOutcome::Unchanged && !pending.active
					&& stack.getDepth() == depthBefore && !stack.isDirty() && transactions.getDepth() == 0u;
			}
			unchangedNoCommandOk = unchangedOk && lateStale;
		}

		// ---- 10. EditTransactionLog batch switch: abort drops staged entries, nesting commits once ----
		resetSession();
		{
			transactions.beginBatch();
			transactions.recordLifecycle("Batch Abort A", "Mesh", 1, 0, "Lifecycle");
			const bool depthWhileOpen = transactions.getBatchDepth() == 1u && transactions.getDepth() == 0u && !transactions.isDirty();
			transactions.abortBatch();
			const bool abortOk = depthWhileOpen && transactions.getBatchDepth() == 0u && transactions.getDepth() == 0u
				&& !transactions.isDirty() && transactions.getRedoDepth() == 0u;
			transactions.beginBatch();
			transactions.recordLifecycle("Batch Nested A", "Mesh", 1, 0, "Lifecycle");
			transactions.beginBatch();
			transactions.recordLifecycle("Batch Nested B", "Light", 2, 0, "Lifecycle");
			const bool innerEnd = transactions.endBatch();
			const bool outerEnd = transactions.endBatch();
			const GL_EDITOR::EditTransactionRecord* nested = transactions.getLatestRecord();
			const bool nestedOk = !innerEnd && outerEnd && nested != nullptr
				&& nested->kind == GL_EDITOR::EditTransactionRecordKind::Batch
				&& nested->batchEntries.size() == 2u
				&& transactions.getDepth() == 1u && transactions.getBatchDepth() == 0u && transactions.isDirty()
				&& nested->stateRevisionAfter == nested->stateRevisionBefore + 1u;
			transactionBatchOk = transactionBatchOk && abortOk && nestedOk;
		}

		// ---- 11. batch stage/commit/undo throughput (2 targets, 200 commits + undos) ----
		resetSession();
		{
			GL_EDITOR::SelectionContext selection{};
			selection.documentGeneration = generation;
			GL_EDITOR::selectObject(selection, meshMirrorA);
			GL_EDITOR::toggleObjectSelection(selection, meshMirrorB);
			const int iterations = 200;
			const auto started = std::chrono::steady_clock::now();
			for (int index = 0; index < iterations; ++index)
			{
				const float x = 0.25f * static_cast<float>(index % 7);
				if (stageFor(selection, GL_EDITOR::BatchEditField::Location, glm::vec3(x, 0.0f, 0.0f)) != GL_EDITOR::BatchEditOutcome::Staged)
				{
					break;
				}
				if (GL_EDITOR::finishPendingBatchField(bridge, pending.fieldEpoch) != GL_EDITOR::BatchEditOutcome::Committed)
				{
					break;
				}
				if (!stack.undo())
				{
					break;
				}
			}
			const auto finished = std::chrono::steady_clock::now();
			perfBatchMs = std::chrono::duration<double, std::milli>(finished - started).count();
			if (perfBatchMs < 0.0)
			{
				perfBatchMs = 0.0;
			}
		}
		resetSession();

		// ---- 12. save -> reopen: batch edits persist through the document projection ----
		{
			const std::string probePath = "out/editor_batch_edit_probe.scene";
			GL_RUNTIME::RuntimeEditorLifecycleState persistState{};
			auto& persistStack = persistState.editCommands();
			auto& persistTransactions = persistState.editTransactions();
			GL_EDITOR::PendingBatchEdit persistPending{};
			GL_EDITOR::BatchEditBridge persistBridge{ &persistStack, &persistTransactions, &persistPending };
			auto& document = persistState.editorDocument();
			std::string documentError;
			const bool documentReady = document.newDocument("Editor Batch Edit Persist Probe", &documentError);
			SceneAsset& asset = document.sceneAsset();
			asset.id = "b7c1e4a2";
			asset.name = "Batch Edit Persist";
			asset.generator = "verification";
			asset.generatorVersion = "1";
			SceneAssetGeometry sphere{};
			sphere.id = 1;
			sphere.source = GLengine::Serialization::GeometrySource::sphere(1.0f, 16, 24);
			asset.geometries.push_back(sphere);
			SceneAssetMaterial material{};
			material.id = 1;
			material.className = "Phong";
			material.name = "Batch Probe Material";
			asset.materials.push_back(material);
			SceneAssetObject objectA{};
			objectA.id = 101;
			objectA.className = "Mesh";
			objectA.name = "Persist Mesh A";
			objectA.geometry = 1;
			objectA.material = 1;
			asset.objects.push_back(objectA);
			SceneAssetObject objectB{};
			objectB.id = 102;
			objectB.className = "Mesh";
			objectB.name = "Persist Mesh B";
			objectB.geometry = 1;
			objectB.material = 1;
			objectB.position = Vector3{ 5.0f, 0.0f, 0.0f };
			asset.objects.push_back(objectB);
			SceneAssetLight lightA{};
			lightA.id = 201;
			lightA.className = "PointLight";
			lightA.name = "Persist Light A";
			lightA.intensity = 2.0f;
			asset.lights.push_back(lightA);
			SceneAssetLight lightB{};
			lightB.id = 202;
			lightB.className = "PointLight";
			lightB.name = "Persist Light B";
			lightB.intensity = 3.0f;
			lightB.position = Vector3{ 2.0f, 1.0f, 0.0f };
			asset.lights.push_back(lightB);
			SceneAssetCamera cameraA{};
			cameraA.id = 301;
			cameraA.className = "PerspectiveCamera";
			cameraA.name = "Persist Camera A";
			cameraA.fov = 45.0f;
			cameraA.aspect = 1.5f;
			cameraA.nearClip = 0.1f;
			cameraA.farClip = 100.0f;
			asset.cameras.push_back(cameraA);
			SceneAssetCamera cameraB{};
			cameraB.id = 302;
			cameraB.className = "PerspectiveCamera";
			cameraB.name = "Persist Camera B";
			cameraB.fov = 60.0f;
			cameraB.aspect = 1.5f;
			cameraB.nearClip = 0.1f;
			cameraB.farClip = 200.0f;
			cameraB.position = Vector3{ 2.0f, 1.0f, 9.0f };
			asset.cameras.push_back(cameraB);

			GLengine::World persistWorld("Editor Batch Edit Persist World");
			SceneAssetBuildContext persistBuildContext{};
			persistBuildContext.renderer = context.renderResources.renderer().get();
			SceneAssetBuildStats persistBuildStats{};
			std::string persistBuildError;
			const bool built = documentReady && SceneAssetWorldBuilder::build(asset, persistWorld, persistBuildContext, &persistBuildStats, &persistBuildError);

			const auto findComponent = [](GLengine::World& targetWorld, const std::string& actorName, auto* typeTag) -> decltype(typeTag)
			{
				GLengine::Level* targetLevel = targetWorld.getPersistentLevel();
				if (targetLevel == nullptr)
				{
					return nullptr;
				}
				for (const std::unique_ptr<Actor>& actor : targetLevel->getActors())
				{
					if (!actor || actor->getName() != actorName)
					{
						continue;
					}
					for (const std::unique_ptr<ActorComponent>& component : actor->getComponents())
					{
						if (auto* typed = dynamic_cast<decltype(typeTag)>(component.get()))
						{
							return typed;
						}
					}
				}
				return static_cast<decltype(typeTag)>(nullptr);
			};

			MeshComponent* persistMeshA = built ? findComponent(persistWorld, "Persist Mesh A", static_cast<MeshComponent*>(nullptr)) : nullptr;
			MeshComponent* persistMeshB = built ? findComponent(persistWorld, "Persist Mesh B", static_cast<MeshComponent*>(nullptr)) : nullptr;
			LightComponent* persistLightA = built ? findComponent(persistWorld, "Persist Light A", static_cast<LightComponent*>(nullptr)) : nullptr;
			LightComponent* persistLightB = built ? findComponent(persistWorld, "Persist Light B", static_cast<LightComponent*>(nullptr)) : nullptr;
			CameraComponent* persistCameraA = built ? findComponent(persistWorld, "Persist Camera A", static_cast<CameraComponent*>(nullptr)) : nullptr;
			CameraComponent* persistCameraB = built ? findComponent(persistWorld, "Persist Camera B", static_cast<CameraComponent*>(nullptr)) : nullptr;
			std::shared_ptr<Object> persistMirrorA = persistMeshA != nullptr ? std::static_pointer_cast<Object>(persistMeshA->getMesh()) : nullptr;
			std::shared_ptr<Object> persistMirrorB = persistMeshB != nullptr ? std::static_pointer_cast<Object>(persistMeshB->getMesh()) : nullptr;

			if (built && persistMeshA != nullptr && persistMeshB != nullptr && persistMirrorA != nullptr && persistMirrorB != nullptr
				&& persistLightA != nullptr && persistLightB != nullptr && persistCameraA != nullptr && persistCameraB != nullptr)
			{
				const GL_EDITOR::DocumentGeneration persistGeneration = GL_EDITOR::sharedDocumentGeneration();
				GL_EDITOR::SelectionContext meshSelection{};
				meshSelection.documentGeneration = persistGeneration;
				GL_EDITOR::selectObject(meshSelection, persistMirrorA);
				GL_EDITOR::toggleObjectSelection(meshSelection, persistMirrorB);
				const bool locStaged = GL_EDITOR::stagePendingBatchField(persistBridge, meshSelection, &persistWorld, true, GL_EDITOR::BatchEditField::Location, glm::vec3(1.5f, 2.5f, 3.5f)) == GL_EDITOR::BatchEditOutcome::Staged;
				const bool locCommitted = locStaged && GL_EDITOR::finishPendingBatchField(persistBridge, persistPending.fieldEpoch) == GL_EDITOR::BatchEditOutcome::Committed;

				GL_EDITOR::SelectionContext lightSelection{};
				lightSelection.kind = GL_EDITOR::SelectionKind::Component;
				lightSelection.selectedComponents = { persistLightA, persistLightB };
				lightSelection.selectedComponent = persistLightB;
				lightSelection.documentGeneration = persistGeneration;
				lightSelection.selectionVersion = 1;
				const bool lightStaged = GL_EDITOR::stagePendingBatchField(persistBridge, lightSelection, &persistWorld, true, GL_EDITOR::BatchEditField::LightIntensity, glm::vec3(4.5f, 0.0f, 0.0f)) == GL_EDITOR::BatchEditOutcome::Staged;
				const bool lightCommitted = lightStaged && GL_EDITOR::finishPendingBatchField(persistBridge, persistPending.fieldEpoch) == GL_EDITOR::BatchEditOutcome::Committed;

				GL_EDITOR::SelectionContext cameraSelection{};
				cameraSelection.kind = GL_EDITOR::SelectionKind::Component;
				cameraSelection.selectedComponents = { persistCameraA, persistCameraB };
				cameraSelection.selectedComponent = persistCameraB;
				cameraSelection.documentGeneration = persistGeneration;
				cameraSelection.selectionVersion = 1;
				const bool fovStaged = GL_EDITOR::stagePendingBatchField(persistBridge, cameraSelection, &persistWorld, true, GL_EDITOR::BatchEditField::CameraFov, glm::vec3(70.0f, 0.0f, 0.0f)) == GL_EDITOR::BatchEditOutcome::Staged;
				const bool fovCommitted = fovStaged && GL_EDITOR::finishPendingBatchField(persistBridge, persistPending.fieldEpoch) == GL_EDITOR::BatchEditOutcome::Committed;

				const GL_EDITOR::WorldTransformWriteBackStats transformStats =
					GL_EDITOR::captureWorldTransformsIntoDocument(persistWorld, document.sceneAsset());
				const GL_EDITOR::WorldPropertyWriteBackStats propertyStats =
					GL_EDITOR::captureLightAndCameraFieldsIntoDocument(persistWorld, document.sceneAsset());
				std::string saveError;
				const bool saved = document.save(probePath, &saveError);
#include "EditorBatchBoundaryVerification.inl"

				GL_EDITOR::EditTransactionLog reopenedTransactions{};
				GL_EDITOR::EditorDocument reopened(&reopenedTransactions);
				std::string openError;
				const bool opened = reopened.open(probePath, &openError);
				const SceneAsset& loaded = reopened.sceneAsset();
				bool assetOk = false;
				if (opened && loaded.objects.size() == 2u && loaded.lights.size() == 2u && loaded.cameras.size() == 2u)
				{
					assetOk = loaded.objects[0].name == "Persist Mesh A" && loaded.objects[1].name == "Persist Mesh B"
						&& engineVecNear(loaded.objects[0].position, glm::vec3(1.5f, 2.5f, 3.5f))
						&& engineVecNear(loaded.objects[1].position, glm::vec3(1.5f, 2.5f, 3.5f))
						&& near(loaded.lights[0].intensity, 4.5f) && near(loaded.lights[1].intensity, 4.5f)
						&& near(loaded.cameras[0].fov, 70.0f) && near(loaded.cameras[1].fov, 70.0f);
				}

				GLengine::World reopenedWorld("Editor Batch Edit Reopened World");
				SceneAssetBuildContext reopenedBuildContext{};
				reopenedBuildContext.renderer = context.renderResources.renderer().get();
				SceneAssetBuildStats reopenedBuildStats{};
				std::string reopenedBuildError;
				const bool rebuilt = opened && SceneAssetWorldBuilder::build(loaded, reopenedWorld, reopenedBuildContext, &reopenedBuildStats, &reopenedBuildError);
				MeshComponent* reopenedMeshA = rebuilt ? findComponent(reopenedWorld, "Persist Mesh A", static_cast<MeshComponent*>(nullptr)) : nullptr;
				MeshComponent* reopenedMeshB = rebuilt ? findComponent(reopenedWorld, "Persist Mesh B", static_cast<MeshComponent*>(nullptr)) : nullptr;
				LightComponent* reopenedLightA = rebuilt ? findComponent(reopenedWorld, "Persist Light A", static_cast<LightComponent*>(nullptr)) : nullptr;
				LightComponent* reopenedLightB = rebuilt ? findComponent(reopenedWorld, "Persist Light B", static_cast<LightComponent*>(nullptr)) : nullptr;
				CameraComponent* reopenedCameraA = rebuilt ? findComponent(reopenedWorld, "Persist Camera A", static_cast<CameraComponent*>(nullptr)) : nullptr;
				CameraComponent* reopenedCameraB = rebuilt ? findComponent(reopenedWorld, "Persist Camera B", static_cast<CameraComponent*>(nullptr)) : nullptr;
				bool reopenedLiveOk = false;
				if (rebuilt && reopenedMeshA != nullptr && reopenedMeshB != nullptr && reopenedLightA != nullptr &&
					reopenedLightB != nullptr && reopenedCameraA != nullptr && reopenedCameraB != nullptr)
				{
					const std::shared_ptr<Object> reopenedMirrorA = std::static_pointer_cast<Object>(reopenedMeshA->getMesh());
					const std::shared_ptr<Object> reopenedMirrorB = std::static_pointer_cast<Object>(reopenedMeshB->getMesh());
					if (reopenedMirrorA != nullptr) (void)GL_EDITOR::syncLegacyRenderMirror(*reopenedMeshA, reopenedMeshA->getRelativeTransform());
					if (reopenedMirrorB != nullptr) (void)GL_EDITOR::syncLegacyRenderMirror(*reopenedMeshB, reopenedMeshB->getRelativeTransform());
					reopenedLiveOk = engineVecNear(reopenedMeshA->getRelativeTransform().location, glm::vec3(1.5f, 2.5f, 3.5f))
						&& engineVecNear(reopenedMeshB->getRelativeTransform().location, glm::vec3(1.5f, 2.5f, 3.5f))
						&& mirrorMatches(reopenedMirrorA, *reopenedMeshA) && mirrorMatches(reopenedMirrorB, *reopenedMeshB)
						&& near(GL_EDITOR::readLightFieldSnapshot(*reopenedLightA).intensity, 4.5f)
						&& near(GL_EDITOR::readLightFieldSnapshot(*reopenedLightB).intensity, 4.5f)
						&& near(GL_EDITOR::readCameraFieldSnapshot(*reopenedCameraA).fov, 70.0f)
						&& near(GL_EDITOR::readCameraFieldSnapshot(*reopenedCameraB).fov, 70.0f);
				}
				persistDebug = std::string("documentReady=") + yesNo(documentReady)
					+ " built=" + yesNo(built)
					+ " locCommitted=" + yesNo(locCommitted) + " lightCommitted=" + yesNo(lightCommitted) + " fovCommitted=" + yesNo(fovCommitted)
					+ " saved=" + yesNo(saved) + " opened=" + yesNo(opened) + " assetOk=" + yesNo(assetOk) + " reopenedLiveOk=" + yesNo(reopenedLiveOk)
					+ " objectsSynced=" + std::to_string(transformStats.objectsSynced) + " lightsSynced=" + std::to_string(transformStats.lightsSynced)
					+ " camerasSkipped=" + std::to_string(transformStats.camerasSkipped) + " componentsSynced=" + std::to_string(transformStats.componentsSynced)
					+ " objectsSyncedProp=" + std::to_string(propertyStats.lightsSynced) + "/" + std::to_string(propertyStats.camerasSynced)
					+ " buildError=[" + persistBuildError + "] saveError=[" + saveError + "] openError=[" + openError + "] reopenedBuildError=[" + reopenedBuildError + "]"
					+ " loadedCounts=" + std::to_string(loaded.objects.size()) + "/" + std::to_string(loaded.lights.size()) + "/" + std::to_string(loaded.cameras.size());
				batchPersistReopenOk = locCommitted && lightCommitted && fovCommitted && saved && opened && assetOk && reopenedLiveOk
					&& transformStats.objectsSynced == 2 && transformStats.lightsSynced == 2 && transformStats.camerasSkipped == 2
					&& propertyStats.lightsSynced == 2 && propertyStats.camerasSynced == 2;
			}
			else
			{
				persistDebug = std::string("not-built documentReady=") + yesNo(documentReady) + " built=" + yesNo(built)
					+ " meshA=" + yesNo(persistMeshA != nullptr) + " meshB=" + yesNo(persistMeshB != nullptr)
					+ " lightA=" + yesNo(persistLightA != nullptr) + " lightB=" + yesNo(persistLightB != nullptr)
					+ " cameraA=" + yesNo(persistCameraA != nullptr) + " cameraB=" + yesNo(persistCameraB != nullptr)
					+ " mirrorA=" + yesNo(persistMirrorA != nullptr) + " mirrorB=" + yesNo(persistMirrorB != nullptr)
					+ " buildError=[" + persistBuildError + "] documentError=[" + documentError + "]";
			}
		}

		const bool passed = batchTargetsOk && batchTransformAppliedOk && batchUndoRedoOk && singleUndoStepOk
			&& batchDirtyClearedByUndoOk && syncFinalizeMatchesLegacyOk && transactionBatchOk
			&& batchLightAppliedOk && batchCameraAppliedOk && mixedTypeGroupsOk && readonlyBatchDisabledOk
			&& invalidKeepsValueOk && staleCallbackRejectedOk && failureRollbackOk
			&& batchEscapeRollbackOk && historyCleanAfterEscapeOk && unchangedNoCommandOk
			&& batchAxisEditOk && batchBinaryReopenOk && batchUndoRedoAfterSaveOk
			&& batchReleaseDuringUndoOk && batchStaleDuringEditOk && batchPersistReopenOk;
		reportLine(std::string("Editor batch edit persist detail: ") + persistDebug);
		reportLine(std::string("Editor batch edit stats: batchTargets=") + std::to_string(batchTargetCount)
			+ ", batchTransformApplied=" + yesNo(batchTransformAppliedOk)
			+ ", batchUndoRedo=" + yesNo(batchUndoRedoOk)
			+ ", singleUndoStep=" + yesNo(singleUndoStepOk)
			+ ", batchDirtyClearedByUndo=" + yesNo(batchDirtyClearedByUndoOk)
			+ ", syncFinalizeMatchesLegacy=" + yesNo(syncFinalizeMatchesLegacyOk)
			+ ", transactionBatch=" + yesNo(transactionBatchOk)
			+ ", batchLightApplied=" + yesNo(batchLightAppliedOk)
			+ ", batchCameraApplied=" + yesNo(batchCameraAppliedOk)
			+ ", mixedTypeGroups=" + yesNo(mixedTypeGroupsOk)
			+ ", readonlyBatchDisabled=" + yesNo(readonlyBatchDisabledOk)
			+ ", invalidKeepsValue=" + yesNo(invalidKeepsValueOk)
			+ ", staleCallbackRejected=" + yesNo(staleCallbackRejectedOk)
			+ ", failureRollback=" + yesNo(failureRollbackOk)
			+ ", batchEscapeRollback=" + yesNo(batchEscapeRollbackOk)
			+ ", historyCleanAfterEscape=" + yesNo(historyCleanAfterEscapeOk)
			+ ", unchangedNoCommand=" + yesNo(unchangedNoCommandOk)
			+ ", batchAxisEdit=" + yesNo(batchAxisEditOk)
			+ ", batchBinaryReopen=" + yesNo(batchBinaryReopenOk)
			+ ", batchUndoRedoAfterSave=" + yesNo(batchUndoRedoAfterSaveOk)
			+ ", batchReleaseDuringUndo=" + yesNo(batchReleaseDuringUndoOk)
			+ ", batchStaleDuringEdit=" + yesNo(batchStaleDuringEditOk)
			+ ", batchPersistReopen=" + yesNo(batchPersistReopenOk)
			+ ", perfBatchMs=" + std::to_string(perfBatchMs)
			+ ", passed=" + yesNo(passed));
		if (!passed)
		{
			GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
		}
	}
}

namespace
{
#include "EditorLoadPolicyVerification.inl"
#include "EditorDocumentVerification.inl"
#include "EditorBoxSelectionVerification.inl"
#include "WorldAuthorityVerification.inl"
#include "WAPerfVerification.inl"
}
namespace GL_RUNTIME
{
	void RuntimeSceneGeometrySourceVerification::reportPreparedScene(
		GLframework::AppRuntimeContext& context,
		const RuntimeVerificationConfig& config
	)
	{
		if (config.scene.enableEditorBoxSelection) reportEditorBoxSelection(context);
		if (config.scene.enableAssetExport) reportSceneAssetExport();
		if (config.scene.enableEditorCommands) reportEditorCommands();
		if (config.scene.enableWorldAuthority) reportWorldAuthority(context);
		if (config.scene.enableWorldAuthorityPerf) reportWAPerf(context);
		if (config.scene.enableAssetLoadPolicy) reportSceneAssetLoadPolicy(context);
		if (config.scene.enableAssetRoundTrip)
		{
			reportSceneAssetRoundTrip();
		}

		if (config.scene.enableAssetBuild)
		{
			reportSceneAssetBuild(context);
		}

		if (config.scene.enableWorldSceneBuilder)
		{
			reportWorldSceneBuilder(context);
		}

		if (config.scene.enableSceneDocument)
		{
			reportSceneDocument();
		}

		if (config.scene.enableEditorDocument)
		{
			reportEditorDocument();
		}

		if (config.scene.enableEditorFileMenu)
		{
			reportEditorFileMenu();
		}

		if (config.scene.enableEditorAutosave)
		{
			reportEditorAutosave();
		}

		if (config.scene.enableEditorSelection)
		{
			reportEditorSelectionGeneration();
			reportEditorSelectionModel();
			reportEditorPanelSelection();
		}

		if (config.scene.enableEditorPicking)
		{
			reportEditorPicking(context);
		}
		if (config.scene.enableInstancedMesh)
		{
			reportInstancedMesh(context);
		}
		if (config.scene.enableEditorInput)
		{
			reportEditorInputRouter();
		}
		if (config.scene.enableEditorOverlay)
		{
			reportEditorOverlay();
		}
		if (config.scene.enableEditorPickPerf)
		{
			reportEditorPickPerf(context);
		}

		if (config.scene.enableSceneDocumentReload)
		{
	reportSceneDocumentReload(context);
		}

		if (config.scene.enableSceneReloadFailure)
		{
			reportSceneReloadFailure(context);
		}

		if (config.scene.enableAssetMigration)
		{
			reportSceneAssetMigration(context);
		}

		if (config.scene.enableAssetNegative)
		{
			reportSceneAssetNegative(context);
		}

		if (config.scene.enableAssetBinary)
		{
			reportSceneAssetBinary();
		}

		if (config.scene.enableSceneOwnership)
		{
			reportSceneOwnership();
		}

		if (config.scene.enableSceneWorldMatrix)
		{
			reportSceneWorldMatrix();
		}

		if (config.scene.enableSceneIds)
		{
			reportSceneIds();
		}

    if (config.scene.enableEditorGizmo)
    {
      reportEditorGizmo();
    }

    if (config.scene.enableEditorTransformEdit)
    {
      reportEditorTransformEdit();
    }

    if (config.scene.enableEditorStructure)
    {
      reportEditorStructure();
    }

    if (config.scene.enableEditorProperties)
    {
      reportEditorProperties();
    }

    if (config.scene.enableEditorBatchEdit)
    {
			reportEditorBatchEdit(context);
    }

    if (config.scene.enableGeneratorSolar)
		{
			reportSceneGeneratorSolar(context);
		}

		if (!config.scene.enableGeometrySource)
		{
			return;
		}

		const std::shared_ptr<GLframework::Shader> shader =
			context.renderResources.renderer()->getShader(GLframework::MaterialType::PBRMaterial);
		if (!shader)
		{
			reportLine("Scene geometry source stats: passed=no, reason=no-pbr-shader");
			return;
		}

		struct Case
		{
			const char* name{ nullptr };
			GLengine::Serialization::GeometrySource source{};
			std::shared_ptr<GLframework::Geometry> direct{};
		};

		std::vector<Case> cases;
		cases.push_back({ "box", GLengine::Serialization::GeometrySource::box(1.0f, 2.0f, 3.0f), {} });
		cases.push_back({ "sphere", GLengine::Serialization::GeometrySource::sphere(2.5f, 24, 48), {} });
		cases.push_back({ "irregularSphere",
			GLengine::Serialization::GeometrySource::irregularSphere(1.5f, 16, 24, 1234u, 0.4f), {} });
		cases.push_back({ "torus", GLengine::Serialization::GeometrySource::torus(4.0f, 0.05f, 64, 6), {} });
		cases.push_back({ "ring", GLengine::Serialization::GeometrySource::ring(1.2f, 2.4f, 96), {} });
		cases.push_back({ "plane", GLengine::Serialization::GeometrySource::plane(2.0f, 1.0f), {} });
		cases.push_back({ "screenPlane", GLengine::Serialization::GeometrySource::screenPlane(), {} });

		// Build the "direct" geometry with the factory call the source describes,
		// then rebuild through the record and compare the result.
		cases[0].direct = GLframework::Geometry::createBox(shader, 1.0f, 2.0f, 3.0f);
		cases[1].direct = GLframework::Geometry::createSphere(shader, 2.5f, 24, 48);
		cases[2].direct = GLframework::Geometry::createIrregularSphere(shader, 1.5f, 16, 24, 1234u, 0.4f);
		cases[3].direct = GLframework::Geometry::createTorus(shader, 4.0f, 0.05f, 64, 6);
		cases[4].direct = GLframework::Geometry::createRing(shader, 1.2f, 2.4f, 96);
		cases[5].direct = GLframework::Geometry::createPlane(shader, 2.0f, 1.0f);
		cases[6].direct = GLframework::Geometry::createScreenPlane(shader);

		int rebuilt = 0;
		int indicesMatched = 0;
		int boundsMatched = 0;
		int kindNamesMatched = 0;
		int recipesMatched = 0;
		std::string firstFailure;

		for (const Case& item : cases)
		{
			const std::shared_ptr<GLframework::Geometry> rebuiltGeometry =
				item.source.rebuild(shader);
			if (rebuiltGeometry)
			{
				++rebuilt;
			}
			else if (firstFailure.empty())
			{
				firstFailure = std::string("rebuild-null:") + item.name;
			}

			if (rebuiltGeometry && item.direct
				&& rebuiltGeometry->getIndicesCount() == item.direct->getIndicesCount())
			{
				++indicesMatched;
			}
			else if (firstFailure.empty())
			{
				firstFailure = std::string("indices-mismatch:") + item.name;
			}

			if (boundsMatch(item.direct, rebuiltGeometry))
			{
				++boundsMatched;
			}
			else if (firstFailure.empty())
			{
				firstFailure = std::string("bounds-mismatch:") + item.name;
			}

			if (rebuiltGeometry
				&& rebuiltGeometry->getSourceRecipe() == item.source.describe())
			{
				++recipesMatched;
			}
			else if (firstFailure.empty())
			{
				firstFailure = std::string("recipe-mismatch:") + item.name;
			}

			const auto parsed = GLengine::Serialization::GeometrySource::kindFromName(
				item.source.kindName());
			if (parsed == item.source.kind)
			{
				++kindNamesMatched;
			}
			else if (firstFailure.empty())
			{
				firstFailure = std::string("kind-name-mismatch:") + item.name;
			}
		}

		const int total = static_cast<int>(cases.size());
		const bool passed = rebuilt == total
			&& indicesMatched == total
			&& boundsMatched == total
			&& kindNamesMatched == total
			&& recipesMatched == total;

		std::string report = "Scene geometry source stats: kinds=" + std::to_string(total)
			+ ", rebuilt=" + std::to_string(rebuilt)
			+ ", indicesMatched=" + std::to_string(indicesMatched)
			+ ", boundsMatched=" + std::to_string(boundsMatched)
			+ ", kindNamesMatched=" + std::to_string(kindNamesMatched)
			+ ", recipesMatched=" + std::to_string(recipesMatched)
			+ ", passed=" + (passed ? "yes" : "no");
		if (!firstFailure.empty())
		{
			report += ", firstFailure=" + firstFailure;
		}
		reportLine(report);

		reportArchiveRoundTrip();

		reportArchiveNegativeCases();
	}
}
