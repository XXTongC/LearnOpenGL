#include "engine/serialization/SceneAssetMigration.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iomanip>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace
{
	std::string trimmed(const std::string& text)
	{
		std::size_t begin = 0;
		while (begin < text.size() && std::isspace(static_cast<unsigned char>(text[begin])) != 0)
		{
			++begin;
		}
		std::size_t end = text.size();
		while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1])) != 0)
		{
			--end;
		}
		return text.substr(begin, end - begin);
	}

	bool startsWith(const std::string& text, const std::string& prefix)
	{
		return text.size() >= prefix.size() && text.compare(0, prefix.size(), prefix) == 0;
	}

	bool parseInteger(const std::string& text, int* out)
	{
		if (text.empty() || out == nullptr)
		{
			return false;
		}
		try
		{
			std::size_t consumed = 0;
			const long value = std::stol(text, &consumed, 10);
			if (consumed != text.size())
			{
				return false;
			}
			*out = static_cast<int>(value);
			return true;
		}
		catch (...)
		{
			return false;
		}
	}

	bool parseFloat(const std::string& text, float* out)
	{
		if (text.empty() || out == nullptr)
		{
			return false;
		}
		try
		{
			std::size_t consumed = 0;
			const double value = std::stod(text, &consumed);
			if (consumed != text.size())
			{
				return false;
			}
			*out = static_cast<float>(value);
			return true;
		}
		catch (...)
		{
			return false;
		}
	}

	std::string numberText(float value)
	{
		std::ostringstream stream;
		stream << std::setprecision(9) << value;
		std::string text = stream.str();
		if (text.find('.') == std::string::npos
			&& text.find('e') == std::string::npos
			&& text != "nan" && text != "inf" && text != "-inf")
		{
			text += ".0";
		}
		return text;
	}

	std::string escapeText(const std::string& text)
	{
		std::string escaped;
		escaped.reserve(text.size());
		for (const char character : text)
		{
			switch (character)
			{
			case '\\': escaped += "\\\\"; break;
			case '"': escaped += "\\\""; break;
			case '\n': escaped += "\\n"; break;
			case '\r': escaped += "\\r"; break;
			case '\t': escaped += "\\t"; break;
			default: escaped += character; break;
			}
		}
		return escaped;
	}

	std::string quoteIfNeeded(const std::string& value)
	{
		const bool needsQuotes =
			value.empty()
			|| value.find_first_of(" \t\"=;[]") != std::string::npos;
		return needsQuotes ? "\"" + escapeText(value) + "\"" : value;
	}

	bool isRecognizedSceneSchema(const std::string& schema)
	{
		return schema == "engine.scene"
			|| schema == "engine.sceneAsset.v1"
			|| schema == "engine.sceneAsset.v2";
	}

	bool isPlainDigits(const std::string& text)
	{
		if (text.empty())
		{
			return false;
		}
		for (const char ch : text)
		{
			if (std::isdigit(static_cast<unsigned char>(ch)) == 0)
			{
				return false;
			}
		}
		return true;
	}

	std::string stripCr(std::string line)
	{
		if (!line.empty() && line.back() == '\r')
		{
			line.pop_back();
		}
		return line;
	}

	bool fail(std::string* error, const std::string& message)
	{
		if (error != nullptr)
		{
			*error = message;
		}
		return false;
	}

	float lookupFloat(const std::map<std::string, std::string>& kv, const std::string& key, float fallback)
	{
		const auto it = kv.find(key);
		if (it == kv.end())
		{
			return fallback;
		}
		float value = fallback;
		return parseFloat(it->second, &value) ? value : fallback;
	}

	std::string lookupString(const std::map<std::string, std::string>& kv, const std::string& key, const std::string& fallback = {})
	{
		const auto it = kv.find(key);
		return (it != kv.end() && !it->second.empty()) ? it->second : fallback;
	}
}

namespace GLengine
{
	namespace Serialization
	{
		bool SceneAssetMigration::detectFormatAndVersion(
			const std::string& text,
			std::string& formatOut,
			int& versionOut,
			std::string* error
		)
		{
			formatOut = "unknown";
			versionOut = 0;

			bool inSceneSection = false;
			bool sawSceneSection = false;
			bool hasSchema = false;
			bool hasVersion = false;
			std::string schema;
			int version = 0;

			std::istringstream lines(text);
			std::string line;
			while (std::getline(lines, line))
			{
				const std::string raw = trimmed(stripCr(line));
				if (raw.empty() || raw.front() == ';' || raw.front() == '#')
				{
					continue;
				}

				if (raw.front() == '[')
				{
					const std::size_t close = raw.find(']');
					if (close == std::string::npos)
					{
						return fail(error, "malformed section header while detecting scene version");
					}
					const std::string header = raw.substr(1, close - 1);
					if (header == "scene")
					{
						inSceneSection = true;
						sawSceneSection = true;
					}
					else
					{
						if (inSceneSection)
						{
							break;
						}
						inSceneSection = false;
					}
					continue;
				}

				const std::size_t sep = raw.find('=');
				if (sep == std::string::npos)
				{
					continue;
				}
				const std::string key = trimmed(raw.substr(0, sep));
				const std::string value = trimmed(raw.substr(sep + 1));

				if (!sawSceneSection && key == "schema" && value == "engine.world.scenePackage.v1")
				{
					formatOut = "scenePackage.v1";
					versionOut = 1;
					return true;
				}

				if (inSceneSection)
				{
					if (key == "schema")
					{
						schema = value;
						hasSchema = true;
					}
					else if (key == "version")
					{
						if (!parseInteger(value, &version) || version <= 0)
						{
							return fail(error, "invalid scene version '" + value + "'");
						}
						hasVersion = true;
					}
				}
			}

			if (!sawSceneSection)
			{
				return fail(error, "missing [scene] header and not a recognized ScenePackage v1 file");
			}
			if (!hasSchema || !isRecognizedSceneSchema(schema))
			{
				return fail(error, "missing or unrecognized scene schema '" + schema + "'");
			}
			if (!hasVersion)
			{
				return fail(error, "missing scene version in [scene] header");
			}

			formatOut = "scene.v" + std::to_string(version);
			versionOut = version;
			return true;
		}

		bool SceneAssetMigration::migrateScenePackageV1ToSceneV1(
			const std::string& input,
			std::string& output,
			std::vector<std::string>& warnings,
			std::string* error
		)
		{
			std::map<std::string, std::string> kv;
			std::istringstream lines(input);
			std::string line;
			while (std::getline(lines, line))
			{
				const std::string raw = trimmed(stripCr(line));
				if (raw.empty() || raw.front() == '#' || raw.front() == ';')
				{
					continue;
				}
				const std::size_t sep = raw.find('=');
				if (sep == std::string::npos)
				{
					continue;
				}
				kv[trimmed(raw.substr(0, sep))] = trimmed(raw.substr(sep + 1));
			}

			const std::string schema = lookupString(kv, "schema");
			if (schema != "engine.world.scenePackage.v1")
			{
				return fail(error, "expected schema=engine.world.scenePackage.v1, got '" + schema + "'");
			}

			int actorCount = 0;
			if (!parseInteger(lookupString(kv, "actorCount", "0"), &actorCount) || actorCount < 0)
			{
				return fail(error, "invalid actorCount in ScenePackage v1");
			}

			struct ExtractedNode
			{
				int id{ 0 };
				std::string kind{ "object" }; // object | light | camera
				std::string className{ "Object" };
				std::string name;
				std::string persistentId;
				std::string parentPersistentId;
				int parentId{ 0 };
				float px{ 0.0f }, py{ 0.0f }, pz{ 0.0f };
				float rx{ 0.0f }, ry{ 0.0f }, rz{ 0.0f };
				float sx{ 1.0f }, sy{ 1.0f }, sz{ 1.0f };
			};

			std::vector<ExtractedNode> nodes;
			std::map<std::string, int> objectIdByPersistentId;
			int nextObjectId = 1;
			int nextLightId = 1;
			int nextCameraId = 1;

			for (int actorIndex = 0; actorIndex < actorCount; ++actorIndex)
			{
				const std::string actorPrefix = "actor." + std::to_string(actorIndex) + ".";
				const std::string actorName = lookupString(kv, actorPrefix + "name", "Actor " + std::to_string(actorIndex));
				const std::string actorType = lookupString(kv, actorPrefix + "type", "Actor");
				int compCount = 0;
				parseInteger(lookupString(kv, actorPrefix + "sceneComponentCount", "0"), &compCount);
				int rootIndex = 0;
				parseInteger(lookupString(kv, actorPrefix + "rootSceneComponent", "0"), &rootIndex);
				if (rootIndex < 0 || rootIndex >= compCount)
				{
					rootIndex = 0;
				}

				const std::string compPrefix =
					actorPrefix + "sceneComponent." + std::to_string(rootIndex) + ".";
				const std::string compType = lookupString(kv, compPrefix + "componentType", "SceneComponent");
				const std::string objectType = lookupString(kv, compPrefix + "objectType");

				ExtractedNode node;
				node.name = actorName;
				node.persistentId = lookupString(kv, compPrefix + "persistentId");
				node.parentPersistentId = lookupString(kv, compPrefix + "parentPersistentId");
				node.px = lookupFloat(kv, compPrefix + "location.x", 0.0f);
				node.py = lookupFloat(kv, compPrefix + "location.y", 0.0f);
				node.pz = lookupFloat(kv, compPrefix + "location.z", 0.0f);
				node.rx = lookupFloat(kv, compPrefix + "rotation.x", 0.0f);
				node.ry = lookupFloat(kv, compPrefix + "rotation.y", 0.0f);
				node.rz = lookupFloat(kv, compPrefix + "rotation.z", 0.0f);
				node.sx = lookupFloat(kv, compPrefix + "scale.x", 1.0f);
				node.sy = lookupFloat(kv, compPrefix + "scale.y", 1.0f);
				node.sz = lookupFloat(kv, compPrefix + "scale.z", 1.0f);

				if (actorType == "LightActor" || compType == "LightComponent")
				{
					node.kind = "light";
					node.className = (objectType == "DirectionalLight") ? "DirectionalLight" : "PointLight";
					node.id = nextLightId++;
				}
				else if (actorType == "CameraActor" || compType == "CameraComponent")
				{
					node.kind = "camera";
					node.className = "PerspectiveCamera";
					node.id = nextCameraId++;
				}
				else
				{
					node.kind = "object";
					// ScenePackage v1 does not carry geometry recipes or material
					// parameters, so MeshActor migrates as an Object node unless
					// geometry/material sections exist, keeping transforms/hierarchy.
					node.className = "Object";
					if (actorType == "MeshActor" || compType == "MeshComponent")
					{
						warnings.push_back(
							"ScenePackage v1 MeshActor '" + actorName
							+ "' downgraded to Object (v1 has no geometry/material params)");
					}
					node.id = nextObjectId++;
					if (!node.persistentId.empty())
					{
						objectIdByPersistentId[node.persistentId] = node.id;
					}
				}
				nodes.push_back(node);
			}

			for (ExtractedNode& node : nodes)
			{
				if (node.parentPersistentId.empty())
				{
					continue;
				}
				const auto parentIt = objectIdByPersistentId.find(node.parentPersistentId);
				if (parentIt != objectIdByPersistentId.end())
				{
					node.parentId = parentIt->second;
				}
				else
				{
					warnings.push_back(
						"ScenePackage v1 node '" + node.name + "' had unresolved parentPersistentId "
						+ node.parentPersistentId + "; attached to root");
				}
			}

			std::ostringstream out;
			out << "[scene]\n";
			out << "schema=engine.scene\n";
			out << "version=1\n";
			out << "id=0\n";
			out << "mode=baked\n";
			out << "name=" << quoteIfNeeded(lookupString(kv, "world.name", "Migrated ScenePackage")) << "\n\n";

			int manifestCount = 0;
			parseInteger(lookupString(kv, "assetManifestCount", "0"), &manifestCount);
			for (int idx = 0; idx < manifestCount; ++idx)
			{
				const std::string prefix = "assetManifest." + std::to_string(idx) + ".";
				const std::string kind = lookupString(kv, prefix + "kind");
				const std::string path = lookupString(kv, prefix + "path");
				const std::string handle = lookupString(kv, prefix + "handle");
				if (kind.empty() && path.empty() && handle.empty())
				{
					continue;
				}
				out << "[scene.asset." << (idx + 1) << "]\n";
				out << "kind=" << quoteIfNeeded(kind) << "\n";
				out << "path=" << quoteIfNeeded(path) << "\n";
				out << "handle=" << quoteIfNeeded(handle) << "\n";
				out << "hash=\"\"\n\n";
			}

			for (const ExtractedNode& node : nodes)
			{
				if (node.kind == "light")
				{
					out << "[scene.light." << node.id << "]\n";
					out << "class=" << node.className << "\n";
					out << "name=" << quoteIfNeeded(node.name) << "\n";
					out << "parent=" << node.parentId << "\n";
					out << "location=" << numberText(node.px) << " " << numberText(node.py) << " " << numberText(node.pz) << "\n";
					out << "rotation=" << numberText(node.rx) << " " << numberText(node.ry) << " " << numberText(node.rz) << "\n";
					out << "color=1.0 1.0 1.0\n";
					out << "intensity=1.0\n\n";
				}
				else if (node.kind == "camera")
				{
					out << "[scene.camera." << node.id << "]\n";
					out << "class=" << node.className << "\n";
					out << "name=" << quoteIfNeeded(node.name) << "\n";
					out << "parent=" << node.parentId << "\n";
					out << "location=" << numberText(node.px) << " " << numberText(node.py) << " " << numberText(node.pz) << "\n";
					out << "fov=45.0\n\n";
				}
				else
				{
					out << "[scene.object." << node.id << "]\n";
					out << "class=" << node.className << "\n";
					out << "name=" << quoteIfNeeded(node.name) << "\n";
					out << "parent=" << node.parentId << "\n";
					out << "location=" << numberText(node.px) << " " << numberText(node.py) << " " << numberText(node.pz) << "\n";
					out << "rotation=" << numberText(node.rx) << " " << numberText(node.ry) << " " << numberText(node.rz) << "\n";
					out << "scale=" << numberText(node.sx) << " " << numberText(node.sy) << " " << numberText(node.sz) << "\n\n";
				}
			}

			output = out.str();
			return true;
		}

		bool SceneAssetMigration::migrate_1_2(
			const std::string& input,
			std::string& output,
			std::vector<std::string>& warnings,
			std::string* error
		)
		{
			std::string format;
			int version = 0;
			if (!detectFormatAndVersion(input, format, version, error))
			{
				return false;
			}
			if (format != "scene.v1" || version != 1)
			{
				return fail(error, "migrate_1_2 requires scene.v1 input, got " + format);
			}

			enum class SectionKind { None, Scene, Settings, Material, Object, Light, Camera, Other };
			SectionKind current = SectionKind::None;
			bool sawSettings = false;
			bool sceneHasId = false;
			bool sceneHasMode = false;
			bool objectHasCastShadow = false;

			std::vector<std::string> outLines;
			auto finishSection = [&]()
			{
				if (current == SectionKind::Scene)
				{
					if (!sceneHasId)
					{
						outLines.push_back("id=0");
					}
					if (!sceneHasMode)
					{
						outLines.push_back("mode=hybrid");
					}
				}
				else if (current == SectionKind::Object && !objectHasCastShadow)
				{
					outLines.push_back("castShadow=1");
				}
			};

			std::istringstream lines(input);
			std::string line;
			while (std::getline(lines, line))
			{
				const std::string clean = stripCr(line);
				const std::string raw = trimmed(clean);
				if (raw.empty() || raw.front() == ';')
				{
					outLines.push_back(clean);
					continue;
				}

				if (raw.front() == '[')
				{
					finishSection();
					const std::size_t close = raw.find(']');
					if (close == std::string::npos)
					{
						return fail(error, "malformed section header in v1 scene");
					}
					const std::string header = raw.substr(1, close - 1);
					if (header == "scene")
					{
						current = SectionKind::Scene;
						sceneHasId = false;
						sceneHasMode = false;
					}
					else if (header == "scene.settings")
					{
						current = SectionKind::Settings;
						sawSettings = true;
					}
					else if (startsWith(header, "scene.material."))
					{
						current = SectionKind::Material;
					}
					else if (startsWith(header, "scene.object."))
					{
						current = SectionKind::Object;
						objectHasCastShadow = false;
					}
					else if (startsWith(header, "scene.light."))
					{
						current = SectionKind::Light;
					}
					else if (startsWith(header, "scene.camera."))
					{
						current = SectionKind::Camera;
					}
					else
					{
						current = SectionKind::Other;
					}
					outLines.push_back(clean);
					continue;
				}

				const std::size_t sep = raw.find('=');
				if (sep == std::string::npos)
				{
					outLines.push_back(clean);
					continue;
				}

				std::string key = trimmed(raw.substr(0, sep));
				std::string value = trimmed(raw.substr(sep + 1));

				if (current == SectionKind::Scene)
				{
					if (key == "schema" && value != "engine.scene")
					{
						warnings.push_back("migrated schema '" + value + "' -> 'engine.scene'");
						value = "engine.scene";
					}
					else if (key == "version")
					{
						value = "2";
					}
					else if (key == "id")
					{
						sceneHasId = true;
					}
					else if (key == "mode")
					{
						sceneHasMode = true;
					}
					outLines.push_back(key + "=" + value);
					continue;
				}

				if (current == SectionKind::Settings)
				{
					if (key == "ambient")
					{
						key = "ambientColor";
						warnings.push_back("migrated settings key 'ambient' -> 'ambientColor'");
					}
					else if (key == "exposure")
					{
						key = "postExposure";
						warnings.push_back("migrated settings key 'exposure' -> 'postExposure'");
					}
					else if (key == "toneMapping")
					{
						key = "postToneMapping";
						warnings.push_back("migrated settings key 'toneMapping' -> 'postToneMapping'");
					}
					outLines.push_back(key + "=" + value);
					continue;
				}

				if (current == SectionKind::Material)
				{
					if (key == "type")
					{
						key = "class";
						warnings.push_back("migrated material key 'type' -> 'class'");
					}
					else if (key != "class" && key != "name" && !startsWith(key, "param.") && !startsWith(key, "texture."))
					{
						key = "param." + key;
					}
					outLines.push_back(key + "=" + value);
					continue;
				}

				if (current == SectionKind::Object)
				{
					if (key == "location")
					{
						key = "position";
					}
					else if (key == "geo")
					{
						key = "geometry";
					}
					else if (key == "mat")
					{
						key = "material";
					}
					else if (key == "castShadow")
					{
						objectHasCastShadow = true;
					}

					if (key == "geometry" && isPlainDigits(value))
					{
						value = "geo:" + value;
					}
					else if (key == "material" && isPlainDigits(value))
					{
						value = "mat:" + value;
					}
					outLines.push_back(key + "=" + value);
					continue;
				}

				if (current == SectionKind::Light || current == SectionKind::Camera)
				{
					if (key == "location")
					{
						key = "position";
					}
					outLines.push_back(key + "=" + value);
					continue;
				}

				outLines.push_back(clean);
			}
			finishSection();

			std::ostringstream stream;
			for (const std::string& outLine : outLines)
			{
				stream << outLine << '\n';
			}
			if (!sawSettings)
			{
				stream << "\n[scene.settings]\n";
				stream << "ambientColor=0.32 0.32 0.36\n";
				stream << "ambientIntensity=1.0\n";
				stream << "environment=default\n";
				stream << "postExposure=1.0\n";
				stream << "postToneMapping=0\n";
				stream << "background=starfield\n";
			}
			output = stream.str();
			return true;
		}

		std::vector<SceneAssetMigrationStep> SceneAssetMigration::defaultSteps()
		{
			return {
				SceneAssetMigrationStep{
					1,
					2,
					"engine.scene v1 -> v2",
					&SceneAssetMigration::migrate_1_2
				}
			};
		}

		SceneAssetMigrationResult SceneAssetMigration::migrateText(
			const std::string& text,
			int targetVersion
		)
		{
			return migrateTextWithChain(text, targetVersion, defaultSteps());
		}

		SceneAssetMigrationResult SceneAssetMigration::migrateTextWithChain(
			const std::string& text,
			int targetVersion,
			const std::vector<SceneAssetMigrationStep>& steps
		)
		{
			SceneAssetMigrationResult result;
			result.targetVersion = targetVersion;

			std::string detectError;
			if (!detectFormatAndVersion(text, result.sourceFormat, result.sourceVersion, &detectError))
			{
				result.error = detectError;
				return result;
			}

			std::string currentText = text;
			int currentVersion = result.sourceVersion;

			if (result.sourceFormat == "scenePackage.v1")
			{
				std::string v1Text;
				std::string stepError;
				if (!migrateScenePackageV1ToSceneV1(currentText, v1Text, result.warnings, &stepError))
				{
					result.error = stepError;
					return result;
				}
				currentText = std::move(v1Text);
				currentVersion = 1;
				result.migrated = true;
				result.steps.push_back(SceneAssetMigrationStepRecord{
					1,
					1,
					"engine.world.scenePackage.v1 -> engine.scene v1"
				});
			}

			if (currentVersion > targetVersion)
			{
				result.error = "scene version " + std::to_string(currentVersion)
					+ " is newer than supported version " + std::to_string(targetVersion);
				return result;
			}

			constexpr int kMaxSteps = 32;
			int hops = 0;
			while (currentVersion < targetVersion)
			{
				if (++hops > kMaxSteps)
				{
					result.error = "migration chain exceeded maximum step count";
					return result;
				}

				const SceneAssetMigrationStep* chosen = nullptr;
				for (const SceneAssetMigrationStep& step : steps)
				{
					if (step.fromVersion != currentVersion
						|| step.toVersion <= currentVersion
						|| step.toVersion > targetVersion
						|| !step.transform)
					{
						continue;
					}
					if (chosen == nullptr || step.toVersion < chosen->toVersion)
					{
						chosen = &step;
					}
				}

				if (chosen == nullptr)
				{
					result.error = "no migration step from version " + std::to_string(currentVersion)
						+ " toward version " + std::to_string(targetVersion);
					return result;
				}

				std::string nextText;
				std::string stepError;
				if (!chosen->transform(currentText, nextText, result.warnings, &stepError))
				{
					result.error = stepError.empty()
						? ("migration step " + std::to_string(chosen->fromVersion) + "->" + std::to_string(chosen->toVersion) + " failed")
						: stepError;
					return result;
				}

				currentText = std::move(nextText);
				currentVersion = chosen->toVersion;
				result.migrated = true;
				result.steps.push_back(SceneAssetMigrationStepRecord{
					chosen->fromVersion,
					chosen->toVersion,
					chosen->description
				});
			}

			result.ok = true;
			result.migratedText = std::move(currentText);
			return result;
		}

		bool SceneAssetMigration::loadAndMigrateText(
			const std::string& text,
			SceneAsset& out,
			SceneAssetMigrationResult* report,
			std::string* error
		)
		{
			SceneAssetMigrationResult migration = migrateText(text, SceneAsset::kVersion);
			if (!migration.ok)
			{
				if (error != nullptr)
				{
					*error = migration.error;
				}
				if (report != nullptr)
				{
					*report = std::move(migration);
				}
				return false;
			}

			std::string parseError;
			if (!SceneAsset::fromText(migration.migratedText, out, &parseError))
			{
				migration.ok = false;
				migration.error = "migrated scene failed to parse: " + parseError;
				if (error != nullptr)
				{
					*error = migration.error;
				}
				if (report != nullptr)
				{
					*report = std::move(migration);
				}
				return false;
			}

			if (report != nullptr)
			{
				*report = std::move(migration);
			}
			return true;
		}

		bool SceneAssetMigration::loadAndMigrateFile(
			const std::string& path,
			SceneAsset& out,
			SceneAssetMigrationResult* report,
			std::string* error
		)
		{
			std::ifstream stream(path, std::ios::binary);
			if (!stream)
			{
				const std::string message = "cannot open " + path + " for reading";
				if (error != nullptr)
				{
					*error = message;
				}
				if (report != nullptr)
				{
					SceneAssetMigrationResult failed;
					failed.ok = false;
					failed.error = message;
					*report = std::move(failed);
				}
				return false;
			}

			std::ostringstream buffer;
			buffer << stream.rdbuf();
			return loadAndMigrateText(buffer.str(), out, report, error);
		}
	}
}
