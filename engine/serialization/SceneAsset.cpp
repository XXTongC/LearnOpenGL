#include "SceneAsset.h"
#include "ProjectPaths.h"

#include "engine/PersistentIdPolicy.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iomanip>
#include <set>
#include <sstream>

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

	// ISS-S33: a UTF-8 BOM is only tolerated at the very start of the text. It is
	// stripped before line parsing so hand-edited files (editors that prepend a
	// BOM) load exactly like files produced by toText(); bytes inside the body are
	// never rewritten.
	bool startsWithUtf8Bom(const std::string& text)
	{
		return text.size() >= 3
			&& static_cast<unsigned char>(text[0]) == 0xEF
			&& static_cast<unsigned char>(text[1]) == 0xBB
			&& static_cast<unsigned char>(text[2]) == 0xBF;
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

	std::string unescapeText(const std::string& text)
	{
		std::string unescaped;
		unescaped.reserve(text.size());
		for (std::size_t index = 0; index < text.size(); ++index)
		{
			if (text[index] != '\\' || index + 1 >= text.size())
			{
				unescaped += text[index];
				continue;
			}
			switch (text[++index])
			{
			case 'n': unescaped += '\n'; break;
			case 'r': unescaped += '\r'; break;
			case 't': unescaped += '\t'; break;
			case '\\': unescaped += '\\'; break;
			case '"': unescaped += '"'; break;
			default: unescaped += text[index]; break;
			}
		}
		return unescaped;
	}

	std::string numberText(float value)
	{
		std::ostringstream stream;
		stream << std::setprecision(9) << value;
		std::string text = stream.str();
		// A float must stay a float on the way back: "1" would parse as an int.
		if (text.find('.') == std::string::npos
			&& text.find('e') == std::string::npos
			&& text != "nan" && text != "inf" && text != "-inf")
		{
			text += ".0";
		}
		return text;
	}

	std::string vec3Text(const GLengine::Vector3& value)
	{
		return numberText(value.x) + " " + numberText(value.y) + " " + numberText(value.z);
	}

	// Strings stay readable unless they would be ambiguous (spaces, quotes or a
	// leading digit would make the line unparsable without quotes).
	std::string stringText(const std::string& value)
	{
		const bool needsQuotes =
			value.empty()
			|| value.find_first_of(" \t\"=;[]") != std::string::npos;
		return needsQuotes ? "\"" + escapeText(value) + "\"" : value;
	}

	std::string valueText(const std::string& text)
	{
		const std::string value = trimmed(text);
		if (value.size() >= 2 && value.front() == '"' && value.back() == '"')
		{
			return unescapeText(value.substr(1, value.size() - 2));
		}
		return value;
	}

	bool parseNumber(const std::string& text, double* out)
	{
		try
		{
			std::size_t consumed = 0;
			const double value = std::stod(text, &consumed);
			if (consumed != text.size())
			{
				return false;
			}
			*out = value;
			return true;
		}
		catch (...)
		{
			return false;
		}
	}

	bool parseFloat(const std::string& text, float* out)
	{
		double value = 0.0;
		if (!parseNumber(text, &value))
		{
			return false;
		}
		*out = static_cast<float>(value);
		return true;
	}

	bool parseInteger(const std::string& text, int* out)
	{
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

	bool parseVec3(const std::string& text, GLengine::Vector3& out)
	{
		std::istringstream stream(text);
		double x = 0.0;
		double y = 0.0;
		double z = 0.0;
		if (!(stream >> x >> y >> z))
		{
			return false;
		}
		std::string rest;
		if (stream >> rest)
		{
			return false;
		}
		out = GLengine::Vector3(static_cast<float>(x), static_cast<float>(y), static_cast<float>(z));
		return true;
	}

	bool parseBool(const std::string& text, bool* out)
	{		if (text == "1" || text == "true" || text == "yes" || text == "on")
		{
			*out = true;
			return true;
		}
		if (text == "0" || text == "false" || text == "no" || text == "off")
		{
			*out = false;
			return true;
		}
		return false;
	}

	bool sameVector(const GLengine::Vector3& left, const GLengine::Vector3& right)
	{
		return left.x == right.x && left.y == right.y && left.z == right.z;
	}

	bool sameValue(
		const GLengine::Serialization::PropertyValue& left,
		const GLengine::Serialization::PropertyValue& right)
	{
		// The text format writes booleans as 0/1, so a bag read back from text
		// cannot tell Bool from Int. Compare those two kinds by value.
		using GLengine::Serialization::PropertyKind;
		if (left.kind == PropertyKind::Bool && right.kind == PropertyKind::Int)
		{
			return (left.b ? 1 : 0) == right.i;
		}
		if (left.kind == PropertyKind::Int && right.kind == PropertyKind::Bool)
		{
			return (right.b ? 1 : 0) == left.i;
		}
		if (left.kind != right.kind)
		{
			return false;
		}
		switch (left.kind)
		{
		case GLengine::Serialization::PropertyKind::Bool: return left.b == right.b;
		case GLengine::Serialization::PropertyKind::Int: return left.i == right.i;
		case GLengine::Serialization::PropertyKind::Float: return left.f == right.f;
		case GLengine::Serialization::PropertyKind::Vec3:
		case GLengine::Serialization::PropertyKind::Color3: return sameVector(left.v, right.v);
		case GLengine::Serialization::PropertyKind::ObjectRef: return left.ref == right.ref;
		case GLengine::Serialization::PropertyKind::StringList: return left.strings == right.strings;
		default: return left.s == right.s;
		}
	}

	bool sameProperties(
		const GLengine::Serialization::PropertyBag& left,
		const GLengine::Serialization::PropertyBag& right)
	{
		const auto& leftEntries = left.entries();
		const auto& rightEntries = right.entries();
		if (leftEntries.size() != rightEntries.size())
		{
			return false;
		}
		for (std::size_t index = 0; index < leftEntries.size(); ++index)
		{
			if (leftEntries[index].first != rightEntries[index].first
				|| !sameValue(leftEntries[index].second, rightEntries[index].second))
			{
				return false;
			}
		}
		return true;
	}

	void writeGeometryFields(
		std::ostringstream& stream,
		const GLengine::Serialization::GeometrySource& source)
	{
		using GLengine::Serialization::GeometryKind;
		switch (source.kind)
		{
		case GeometryKind::Box:
			stream << "length=" << numberText(source.a) << '\n';
			stream << "width=" << numberText(source.b) << '\n';
			stream << "height=" << numberText(source.c) << '\n';
			break;
		case GeometryKind::Sphere:
			stream << "radius=" << numberText(source.a) << '\n';
			stream << "latitude=" << source.intA << '\n';
			stream << "longitude=" << source.intB << '\n';
			break;
		case GeometryKind::IrregularSphere:
			stream << "radius=" << numberText(source.a) << '\n';
			stream << "latitude=" << source.intA << '\n';
			stream << "longitude=" << source.intB << '\n';
			stream << "seed=" << source.seed << '\n';
			stream << "lumpiness=" << numberText(source.lumpiness) << '\n';
			break;
		case GeometryKind::Torus:
			stream << "ringRadius=" << numberText(source.a) << '\n';
			stream << "tubeRadius=" << numberText(source.b) << '\n';
			stream << "ringSegments=" << source.intA << '\n';
			stream << "tubeSegments=" << source.intB << '\n';
			break;
		case GeometryKind::Ring:
			stream << "innerRadius=" << numberText(source.a) << '\n';
			stream << "outerRadius=" << numberText(source.b) << '\n';
			stream << "segments=" << source.intA << '\n';
			break;
		case GeometryKind::Plane:
			stream << "width=" << numberText(source.a) << '\n';
			stream << "height=" << numberText(source.b) << '\n';
			break;
		case GeometryKind::Loaded:
			stream << "path=" << stringText(source.path) << '\n';
			break;
		case GeometryKind::ScreenPlane:
		case GeometryKind::Unknown:
		default:
			break;
		}
	}

	bool readGeometryField(
		const std::string& key,
		const std::string& value,
		GLengine::Serialization::GeometrySource& source)
	{
		using GLengine::Serialization::GeometryKind;
		const auto readFloat = [&value](float* out)
		{
			double number = 0.0;
			if (!parseNumber(value, &number))
			{
				return false;
			}
			*out = static_cast<float>(number);
			return true;
		};
		switch (source.kind)
		{
		case GeometryKind::Box:
			if (key == "length") { return readFloat(&source.a); }
			if (key == "width") { return readFloat(&source.b); }
			if (key == "height") { return readFloat(&source.c); }
			break;
		case GeometryKind::Sphere:
			if (key == "radius") { return readFloat(&source.a); }
			if (key == "latitude") { return parseInteger(value, &source.intA); }
			if (key == "longitude") { return parseInteger(value, &source.intB); }
			break;
		case GeometryKind::IrregularSphere:
			if (key == "radius") { return readFloat(&source.a); }
			if (key == "latitude") { return parseInteger(value, &source.intA); }
			if (key == "longitude") { return parseInteger(value, &source.intB); }
			if (key == "seed")
			{
				int seed = 0;
				if (!parseInteger(value, &seed) || seed < 0)
				{
					return false;
				}
				source.seed = static_cast<unsigned int>(seed);
				return true;
			}
			if (key == "lumpiness") { return readFloat(&source.lumpiness); }
			break;
		case GeometryKind::Torus:
			if (key == "ringRadius") { return readFloat(&source.a); }
			if (key == "tubeRadius") { return readFloat(&source.b); }
			if (key == "ringSegments") { return parseInteger(value, &source.intA); }
			if (key == "tubeSegments") { return parseInteger(value, &source.intB); }
			break;
		case GeometryKind::Ring:
			if (key == "innerRadius") { return readFloat(&source.a); }
			if (key == "outerRadius") { return readFloat(&source.b); }
			if (key == "segments") { return parseInteger(value, &source.intA); }
			break;
		case GeometryKind::Plane:
			if (key == "width") { return readFloat(&source.a); }
			if (key == "height") { return readFloat(&source.b); }
			break;
		case GeometryKind::Loaded:
			if (key == "path")
			{
				source.path = valueText(value);
				return true;
			}
			break;
		default:
			break;
		}
		return true; // unknown keys are ignored, not fatal
	}

	// "geo:3" / "mat:2" / plain "3" are all accepted on read.
	int parseReference(const std::string& text, const std::string& prefix)
	{
		std::string value = text;
		if (!prefix.empty() && startsWith(value, prefix))
		{
			value = value.substr(prefix.size());
		}
		int id = 0;
		if (!parseInteger(value, &id))
		{
			return -1;
		}
		return id;
	}

	// VFX settings round-trip: `readSetting` infers the kind of an unquoted
	// value from its text (0/1 -> Bool, integer -> Int, triple -> Vec3,
	// number -> Float). A String whose content looks like one of those must
	// therefore be written quoted, otherwise e.g. the canonical decimal tick
	// strings (`ejectEpochTick="31422"`) would come back as Int after saving.
	std::string settingStringText(const std::string& value)
	{
		if (value == "0" || value == "1")
		{
			return "\"" + escapeText(value) + "\"";
		}
		int integer = 0;
		if (parseInteger(value, &integer))
		{
			return "\"" + escapeText(value) + "\"";
		}
		GLengine::Vector3 vector{ 0.0f };
		if (parseVec3(value, vector))
		{
			return "\"" + escapeText(value) + "\"";
		}
		double number = 0.0;
		if (parseNumber(value, &number))
		{
			return "\"" + escapeText(value) + "\"";
		}
		return stringText(value);
	}

	void writeSetting(std::ostringstream& stream, const GLengine::Serialization::PropertyValue& value)
	{
		using GLengine::Serialization::PropertyKind;
		switch (value.kind)
		{
		case PropertyKind::Bool:
			stream << (value.b ? 1 : 0);
			break;
		case PropertyKind::Int:
			stream << value.i;
			break;
		case PropertyKind::Float:
			stream << numberText(value.f);
			break;
		case PropertyKind::Vec3:
		case PropertyKind::Color3:
			stream << vec3Text(value.v);
			break;
		case PropertyKind::ObjectRef:
			stream << value.ref;
			break;
		case PropertyKind::StringList:
			stream << '[';
			for (std::size_t index = 0; index < value.strings.size(); ++index)
			{
				if (index > 0)
				{
					stream << ", ";
				}
				stream << '"' << escapeText(value.strings[index]) << '"';
			}
			stream << ']';
			break;
		case PropertyKind::String:
		case PropertyKind::Enum:
		case PropertyKind::AssetRef:
		default:
			stream << stringText(value.s);
			break;
		}
	}

	void readSetting(
		const std::string& key,
		const std::string& text,
		GLengine::Serialization::PropertyBag& bag)
	{
		using GLengine::Serialization::PropertyBag;
		// VFX settings round-trip: an explicitly quoted token is always a
		// String. `valueText` unquotes it, so the quote test must look at the
		// raw token first; otherwise `"10726"` would still be sniffed as Int.
		const std::string rawValue = trimmed(text);
		if (rawValue.size() >= 2 && rawValue.front() == '"' && rawValue.back() == '"')
		{
			bag.setString(key, valueText(rawValue));
			return;
		}
		const std::string value = rawValue;

		bool boolean = false;
		if (parseBool(value, &boolean) && (value == "0" || value == "1"))
		{
			bag.setBool(key, boolean);
			return;
		}

		int integer = 0;
		if (parseInteger(value, &integer))
		{
			bag.setInt(key, integer);
			return;
		}

		GLengine::Vector3 vector{ 0.0f };
		if (parseVec3(value, vector))
		{
			bag.setVec3(key, vector);
			return;
		}

		double number = 0.0;
		if (parseNumber(value, &number))
		{
			bag.setFloat(key, static_cast<float>(number));
			return;
		}

		bag.setString(key, value);
	}
}

namespace GLengine
{
	namespace Serialization
	{
		// ISS-E41 / F6-6: optional explicit persistent ids on actor rows.
		std::string defaultSceneAssetActorPersistentId(const std::string& ownerKind, int id)
		{
			const std::string idText = std::to_string(id);
			return makePersistentId(
				"actor",
				PersistentIdSource::PresetAssigned,
				"scene-asset",
				{ ownerKind, idText });
		}

		std::string defaultSceneAssetRootPersistentId(const std::string& ownerKind, int id)
		{
			const std::string idText = std::to_string(id);
			return makePersistentId(
				"component",
				PersistentIdSource::PresetAssigned,
				"scene-asset",
				{ ownerKind, idText });
		}

		namespace
		{
			bool hasExplicitPersistentIds(const SceneAssetObject& object)
			{
				return (!object.actorPersistentId.empty()
						&& object.actorPersistentId != defaultSceneAssetActorPersistentId("object", object.id))
					|| (!object.rootPersistentId.empty()
						&& object.rootPersistentId != defaultSceneAssetRootPersistentId("object", object.id));
			}

			bool hasExplicitPersistentIds(const SceneAssetLight& light)
			{
				return (!light.actorPersistentId.empty()
						&& light.actorPersistentId != defaultSceneAssetActorPersistentId("light", light.id))
					|| (!light.rootPersistentId.empty()
						&& light.rootPersistentId != defaultSceneAssetRootPersistentId("light", light.id));
			}

			bool hasExplicitPersistentIds(const SceneAssetCamera& camera)
			{
				return (!camera.actorPersistentId.empty()
						&& camera.actorPersistentId != defaultSceneAssetActorPersistentId("camera", camera.id))
					|| (!camera.rootPersistentId.empty()
						&& camera.rootPersistentId != defaultSceneAssetRootPersistentId("camera", camera.id));
			}

			std::string explicitPersistentIdText(const std::string& value, const std::string& derived)
			{
				return value.empty() || value == derived ? std::string{} : value;
			}
		}

		void normalizeSceneAssetPersistentIds(SceneAsset& asset)
		{
			for (SceneAssetObject& object : asset.objects)
			{
				object.actorPersistentId = explicitPersistentIdText(
					object.actorPersistentId, defaultSceneAssetActorPersistentId("object", object.id));
				object.rootPersistentId = explicitPersistentIdText(
					object.rootPersistentId, defaultSceneAssetRootPersistentId("object", object.id));
			}
			for (SceneAssetLight& light : asset.lights)
			{
				light.actorPersistentId = explicitPersistentIdText(
					light.actorPersistentId, defaultSceneAssetActorPersistentId("light", light.id));
				light.rootPersistentId = explicitPersistentIdText(
					light.rootPersistentId, defaultSceneAssetRootPersistentId("light", light.id));
			}
			for (SceneAssetCamera& camera : asset.cameras)
			{
				camera.actorPersistentId = explicitPersistentIdText(
					camera.actorPersistentId, defaultSceneAssetActorPersistentId("camera", camera.id));
				camera.rootPersistentId = explicitPersistentIdText(
					camera.rootPersistentId, defaultSceneAssetRootPersistentId("camera", camera.id));
			}
		}

		bool SceneSettings::operator==(const SceneSettings& other) const
		{
			return sameVector(ambientColor, other.ambientColor)
				&& ambientIntensity == other.ambientIntensity
				&& environment == other.environment
				&& postExposure == other.postExposure
				&& postToneMapping == other.postToneMapping
				&& background == other.background;
		}

		void SceneSettings::writeTo(PropertyBag& bag) const
		{
			bag.setVec3("ambientColor", ambientColor);
			bag.setFloat("ambientIntensity", ambientIntensity);
			bag.setString("environment", environment);
			bag.setFloat("postExposure", postExposure);
			bag.setInt("postToneMapping", postToneMapping);
			bag.setString("background", background);
		}

		SceneSettings SceneSettings::readFrom(const PropertyBag& bag)
		{
			SceneSettings settings;
			if (const PropertyValue* value = bag.find("ambientColor"))
			{
				if (value->kind == PropertyKind::Vec3)
				{
					settings.ambientColor = value->v;
				}
			}
			if (const PropertyValue* value = bag.find("ambientIntensity"))
			{
				if (value->kind == PropertyKind::Float) { settings.ambientIntensity = value->f; }
				else if (value->kind == PropertyKind::Int) { settings.ambientIntensity = static_cast<float>(value->i); }
			}
			if (const PropertyValue* value = bag.find("environment"))
			{
				if (value->kind == PropertyKind::String) { settings.environment = value->s; }
			}
			if (const PropertyValue* value = bag.find("postExposure"))
			{
				if (value->kind == PropertyKind::Float) { settings.postExposure = value->f; }
				else if (value->kind == PropertyKind::Int) { settings.postExposure = static_cast<float>(value->i); }
			}
			if (const PropertyValue* value = bag.find("postToneMapping"))
			{
				if (value->kind == PropertyKind::Int) { settings.postToneMapping = value->i; }
				// "1"/"0" written on disk is parsed back as Bool.
				else if (value->kind == PropertyKind::Bool) { settings.postToneMapping = value->b ? 1 : 0; }
			}
			if (const PropertyValue* value = bag.find("background"))
			{
				if (value->kind == PropertyKind::String) { settings.background = value->s; }
			}
			return settings;
		}

		bool SceneAssetGeometry::operator==(const SceneAssetGeometry& other) const
		{
			return id == other.id
				&& source.kind == other.source.kind
				&& source.a == other.source.a
				&& source.b == other.source.b
				&& source.c == other.source.c
				&& source.intA == other.source.intA
				&& source.intB == other.source.intB
				&& source.seed == other.source.seed
				&& source.lumpiness == other.source.lumpiness
				&& source.path == other.source.path;
		}

		bool SceneAssetMaterial::operator==(const SceneAssetMaterial& other) const
		{
			return id == other.id
				&& className == other.className
				&& name == other.name
				&& sameProperties(parameters, other.parameters);
		}

		bool SceneAssetObject::operator==(const SceneAssetObject& other) const
		{
			return id == other.id
				&& className == other.className
				&& name == other.name
				&& parent == other.parent
				&& sameVector(position, other.position)
				&& sameVector(rotation, other.rotation)
				&& sameVector(scale, other.scale)
				&& castShadow == other.castShadow
				&& geometry == other.geometry
				&& material == other.material
				&& actorPersistentId == other.actorPersistentId
				&& rootPersistentId == other.rootPersistentId;
		}

		bool SceneAssetLight::operator==(const SceneAssetLight& other) const
		{
			return id == other.id
				&& className == other.className
				&& name == other.name
				&& parent == other.parent
				&& sameVector(position, other.position)
				&& sameVector(rotation, other.rotation)
				&& sameVector(color, other.color)
				&& intensity == other.intensity
				&& specularIntensity == other.specularIntensity
				&& k0 == other.k0
				&& k1 == other.k1
				&& k2 == other.k2
				&& castShadow == other.castShadow
				&& actorPersistentId == other.actorPersistentId
				&& rootPersistentId == other.rootPersistentId;
		}

		bool SceneAssetCamera::operator==(const SceneAssetCamera& other) const
		{
			return id == other.id
				&& className == other.className
				&& name == other.name
				&& parent == other.parent
				&& sameVector(position, other.position)
				&& sameVector(up, other.up)
				&& sameVector(right, other.right)
				&& fov == other.fov
				&& aspect == other.aspect
				&& nearClip == other.nearClip
				&& farClip == other.farClip
				&& actorPersistentId == other.actorPersistentId
				&& rootPersistentId == other.rootPersistentId;
		}

		bool SceneAssetSolarGenerator::operator==(const SceneAssetSolarGenerator& other) const
		{
			return realScale == other.realScale
				&& timeScale == other.timeScale
				&& orbitSpacing == other.orbitSpacing
				&& orbitRadiusScale == other.orbitRadiusScale
				&& simTime == other.simTime
				&& beltEnabled == other.beltEnabled
				&& beltDensity == other.beltDensity
				&& beltRadiusFactor == other.beltRadiusFactor
				&& beltWidthFactor == other.beltWidthFactor
				&& beltSeed == other.beltSeed
				&& beltSizeFactor == other.beltSizeFactor
				&& beltCastShadows == other.beltCastShadows;
		}

		bool SceneAssetCameraRig::operator==(const SceneAssetCameraRig& other) const
		{
			return mode == other.mode
				&& targetNode == other.targetNode
				&& focus == other.focus
				&& focusYawOffset == other.focusYawOffset
				&& yaw == other.yaw
				&& pitch == other.pitch
				&& distance == other.distance
				&& fov == other.fov
				&& nearClip == other.nearClip
				&& farClip == other.farClip;
		}

		bool SceneAssetIds::operator==(const SceneAssetIds& other) const
		{
			return nextObject == other.nextObject
				&& nextLight == other.nextLight
				&& nextCamera == other.nextCamera
				&& unknownEntries == other.unknownEntries;
		}

		std::string SceneAsset::fileHash(const std::string& path, std::string* error)
		{
			std::ifstream file(path, std::ios::binary);
			if (!file)
			{
				if (error != nullptr)
				{
					*error = "cannot open " + path;
				}
				return std::string{};
			}

			// FNV-1a 64-bit: cheap, dependency free and stable across runs, which is
			// all a drift check needs (the document stores it as 16 hex digits).
			unsigned long long hash = 1469598103934665603ULL;
			char buffer[4096];
			while (file)
			{
				file.read(buffer, static_cast<std::streamsize>(sizeof(buffer)));
				const std::streamsize count = file.gcount();
				for (std::streamsize index = 0; index < count; ++index)
				{
					hash ^= static_cast<unsigned char>(buffer[index]);
					hash *= 1099511628211ULL;
				}
			}
			if (file.bad())
			{
				if (error != nullptr)
				{
					*error = "read error " + path;
				}
				return std::string{};
			}

			static const char* const digits = "0123456789abcdef";
			std::string text(16, '0');
			for (int index = 15; index >= 0; --index)
			{
				text[static_cast<std::size_t>(index)] = digits[hash & 0x0FULL];
				hash >>= 4;
			}
			return text;
		}

		std::string SceneAsset::toText() const
		{
			std::ostringstream stream;
			stream << "[scene]\n";
			stream << "schema=" << schema << '\n';
			stream << "version=" << version << '\n';
			stream << "id=" << (id.empty() ? std::string("0") : id) << '\n';
			stream << "mode=" << mode << '\n';
			stream << "name=" << stringText(name) << '\n';
			if (!generator.empty())
			{
				stream << "generator=" << generator << '\n';
			}
			if (!generatorVersion.empty())
			{
				stream << "generatorVersion=" << generatorVersion << '\n';
			}
			stream << '\n';

			stream << "[scene.settings]\n";
			for (const std::pair<std::string, PropertyValue>& entry : settings.entries())
			{
				stream << entry.first << '=';
				// Canonical string settings (e.g. the VFX decimal tick keys) keep
				// their kind across a save/open round trip: numeric-looking
				// strings must be quoted or readSetting would infer Int/Float.
				if (entry.second.kind == PropertyKind::String || entry.second.kind == PropertyKind::Enum
					|| entry.second.kind == PropertyKind::AssetRef)
				{
					stream << settingStringText(entry.second.s);
				}
				else
				{
					writeSetting(stream, entry.second);
				}
				stream << '\n';
			}
			stream << '\n';

			if (hasSolarGenerator)
			{
				const SceneAssetSolarGenerator& generatorParams = solarGenerator;
				stream << "[scene.generator.solar]\n";
				stream << "realScale=" << (generatorParams.realScale ? 1 : 0) << '\n';
				stream << "timeScale=" << numberText(generatorParams.timeScale) << '\n';
				stream << "orbitSpacing=" << numberText(generatorParams.orbitSpacing) << '\n';
				stream << "orbitRadiusScale=" << numberText(generatorParams.orbitRadiusScale) << '\n';
				stream << "simTime=" << numberText(generatorParams.simTime) << '\n';
				stream << "beltEnabled=" << (generatorParams.beltEnabled ? 1 : 0) << '\n';
				stream << "beltDensity=" << numberText(generatorParams.beltDensity) << '\n';
				stream << "beltRadiusFactor=" << numberText(generatorParams.beltRadiusFactor) << '\n';
				stream << "beltWidthFactor=" << numberText(generatorParams.beltWidthFactor) << '\n';
				stream << "beltSeed=" << generatorParams.beltSeed << '\n';
				stream << "beltSizeFactor=" << numberText(generatorParams.beltSizeFactor) << '\n';
				stream << "beltCastShadows=" << (generatorParams.beltCastShadows ? 1 : 0) << '\n';
				stream << '\n';
			}

			if (hasCameraRig)
			{
				const SceneAssetCameraRig& rig = cameraRig;
				stream << "[scene.camera]\n";
				stream << "mode=" << stringText(rig.mode) << '\n';
				if (!rig.targetNode.empty())
				{
					stream << "targetNode=" << stringText(rig.targetNode) << '\n';
				}
				stream << "focus=" << rig.focus << '\n';
				stream << "focusYawOffset=" << numberText(rig.focusYawOffset) << '\n';
				stream << "yaw=" << numberText(rig.yaw) << '\n';
				stream << "pitch=" << numberText(rig.pitch) << '\n';
				stream << "distance=" << numberText(rig.distance) << '\n';
				stream << "fov=" << numberText(rig.fov) << '\n';
				stream << "near=" << numberText(rig.nearClip) << '\n';
				stream << "far=" << numberText(rig.farClip) << '\n';
				stream << '\n';
			}

			if (hasIds)
			{
				stream << "[scene.ids]\n";
				if (ids.nextObject > 0)
				{
					stream << "next.object=" << ids.nextObject << '\n';
				}
				if (ids.nextLight > 0)
				{
					stream << "next.light=" << ids.nextLight << '\n';
				}
				if (ids.nextCamera > 0)
				{
					stream << "next.camera=" << ids.nextCamera << '\n';
				}
				for (const std::pair<std::string, std::string>& entry : ids.unknownEntries)
				{
					stream << entry.first << '=' << entry.second << '\n';
				}
				stream << '\n';
			}

			std::vector<SceneAssetGeometry> orderedGeometries = geometries;
			std::sort(
				orderedGeometries.begin(),
				orderedGeometries.end(),
				[](const SceneAssetGeometry& left, const SceneAssetGeometry& right)
				{
					return left.id < right.id;
				});
			for (const SceneAssetGeometry& geometry : orderedGeometries)
			{
				stream << "[scene.geometry." << geometry.id << "]\n";
				stream << "kind=" << geometry.source.kindName() << '\n';
				writeGeometryFields(stream, geometry.source);
				stream << '\n';
			}

			std::vector<SceneAssetMaterial> orderedMaterials = materials;
			std::sort(
				orderedMaterials.begin(),
				orderedMaterials.end(),
				[](const SceneAssetMaterial& left, const SceneAssetMaterial& right)
				{
					return left.id < right.id;
				});
			for (const SceneAssetMaterial& material : orderedMaterials)
			{
				stream << "[scene.material." << material.id << "]\n";
				stream << "class=" << material.className << '\n';
				stream << "name=" << stringText(material.name) << '\n';
				for (const std::pair<std::string, PropertyValue>& entry : material.parameters.entries())
				{
					// P2-2: "texture.<slot>" references keep their own key space so
					// they can never collide with a param.* value field of the same
					// material type.
					if (startsWith(entry.first, "texture."))
					{
						stream << entry.first << '=';
					}
					else
					{
						stream << "param." << entry.first << '=';
					}
					writeSetting(stream, entry.second);
					stream << '\n';
				}
				stream << '\n';
			}

			std::vector<SceneAssetAssetManifest> orderedAssets = assets;
			std::sort(
				orderedAssets.begin(),
				orderedAssets.end(),
				[](const SceneAssetAssetManifest& left, const SceneAssetAssetManifest& right)
				{
					return left.id < right.id;
				});
			for (const SceneAssetAssetManifest& entry : orderedAssets)
			{
				stream << "[scene.asset." << entry.id << "]\n";
				stream << "kind=" << stringText(entry.kind) << '\n';
				stream << "path=" << stringText(entry.path) << '\n';
				stream << "handle=" << stringText(entry.handle) << '\n';
				stream << "hash=" << stringText(entry.hash) << '\n';
				stream << '\n';
			}

			std::vector<SceneAssetLight> orderedLights = lights;
			std::sort(
				orderedLights.begin(),
				orderedLights.end(),
				[](const SceneAssetLight& left, const SceneAssetLight& right)
				{
					return left.id < right.id;
				});
			for (const SceneAssetLight& light : orderedLights)
			{
				stream << "[scene.light." << light.id << "]\n";
				stream << "class=" << light.className << '\n';
				stream << "name=" << stringText(light.name) << '\n';
				// ISS-E41 / F6-6: optional explicit identity; legacy rows keep
				// their exact bytes because the keys are only written when set.
				if (!light.actorPersistentId.empty()
					&& light.actorPersistentId != defaultSceneAssetActorPersistentId("light", light.id))
				{
					stream << "actorPersistentId=" << stringText(light.actorPersistentId) << '\n';
				}
				if (!light.rootPersistentId.empty()
					&& light.rootPersistentId != defaultSceneAssetRootPersistentId("light", light.id))
				{
					stream << "rootPersistentId=" << stringText(light.rootPersistentId) << '\n';
				}
				stream << "parent=" << light.parent << '\n';
				stream << "position=" << vec3Text(light.position) << '\n';
				stream << "rotation=" << vec3Text(light.rotation) << '\n';
				stream << "color=" << vec3Text(light.color) << '\n';
				stream << "intensity=" << numberText(light.intensity) << '\n';
				stream << "specularIntensity=" << numberText(light.specularIntensity) << '\n';
				if (light.className != "DirectionalLight")
				{
					stream << "k0=" << numberText(light.k0) << '\n';
					stream << "k1=" << numberText(light.k1) << '\n';
					stream << "k2=" << numberText(light.k2) << '\n';
				}
				stream << "castShadow=" << (light.castShadow ? 1 : 0) << '\n';
				stream << '\n';
			}

			std::vector<SceneAssetCamera> orderedCameras = cameras;
			std::sort(
				orderedCameras.begin(),
				orderedCameras.end(),
				[](const SceneAssetCamera& left, const SceneAssetCamera& right)
				{
					return left.id < right.id;
				});
			for (const SceneAssetCamera& camera : orderedCameras)
			{
				stream << "[scene.camera." << camera.id << "]\n";
				stream << "class=" << camera.className << '\n';
				stream << "name=" << stringText(camera.name) << '\n';
				if (!camera.actorPersistentId.empty()
					&& camera.actorPersistentId != defaultSceneAssetActorPersistentId("camera", camera.id))
				{
					stream << "actorPersistentId=" << stringText(camera.actorPersistentId) << '\n';
				}
				if (!camera.rootPersistentId.empty()
					&& camera.rootPersistentId != defaultSceneAssetRootPersistentId("camera", camera.id))
				{
					stream << "rootPersistentId=" << stringText(camera.rootPersistentId) << '\n';
				}
				stream << "parent=" << camera.parent << '\n';
				stream << "position=" << vec3Text(camera.position) << '\n';
				stream << "up=" << vec3Text(camera.up) << '\n';
				stream << "right=" << vec3Text(camera.right) << '\n';
				stream << "fov=" << numberText(camera.fov) << '\n';
				stream << "aspect=" << numberText(camera.aspect) << '\n';
				stream << "near=" << numberText(camera.nearClip) << '\n';
				stream << "far=" << numberText(camera.farClip) << '\n';
				stream << '\n';
			}

			std::vector<SceneAssetObject> ordered = objects;
			std::sort(ordered.begin(), ordered.end(), [](const SceneAssetObject& left, const SceneAssetObject& right)
			{
				return left.id < right.id;
			});
			for (const SceneAssetObject& object : ordered)
			{
				stream << "[scene.object." << object.id << "]\n";
				stream << "class=" << object.className << '\n';
				stream << "name=" << stringText(object.name) << '\n';
				if (!object.actorPersistentId.empty()
					&& object.actorPersistentId != defaultSceneAssetActorPersistentId("object", object.id))
				{
					stream << "actorPersistentId=" << stringText(object.actorPersistentId) << '\n';
				}
				if (!object.rootPersistentId.empty()
					&& object.rootPersistentId != defaultSceneAssetRootPersistentId("object", object.id))
				{
					stream << "rootPersistentId=" << stringText(object.rootPersistentId) << '\n';
				}
				stream << "parent=" << object.parent << '\n';
				stream << "position=" << vec3Text(object.position) << '\n';
				stream << "rotation=" << vec3Text(object.rotation) << '\n';
				stream << "scale=" << vec3Text(object.scale) << '\n';
				stream << "castShadow=" << (object.castShadow ? 1 : 0) << '\n';
				if (object.geometry != 0)
				{
					stream << "geometry=geo:" << object.geometry << '\n';
				}
				if (object.material != 0)
				{
					stream << "material=mat:" << object.material << '\n';
				}
				stream << '\n';
			}

			// ISS-E39: non-root SceneComponents travel after the owner rows they
			// belong to. Ordered by section index so a save is deterministic.
			std::vector<SceneAssetComponent> orderedComponents = components;
			std::sort(orderedComponents.begin(), orderedComponents.end(), [](const SceneAssetComponent& left, const SceneAssetComponent& right)
			{
				return left.index < right.index;
			});
			for (const SceneAssetComponent& component : orderedComponents)
			{
				stream << "[scene.component." << component.index << "]\n";
				stream << "owner=" << component.ownerKind << ':' << component.ownerId << '\n';
				stream << "persistentId=" << stringText(component.persistentId) << '\n';
				stream << "parent=" << stringText(component.parentPersistentId) << '\n';
				stream << "name=" << stringText(component.name) << '\n';
				stream << "position=" << vec3Text(component.position) << '\n';
				stream << "rotation=" << vec3Text(component.rotation) << '\n';
				stream << "scale=" << vec3Text(component.scale) << '\n';
				stream << '\n';
			}

			for (const std::string& section : unknownSections)
			{
				stream << section;
				if (section.empty() || section.back() != '\n')
				{
					stream << '\n';
				}
			}
			return stream.str();
		}

		bool SceneAsset::fromText(const std::string& text, SceneAsset& out, std::string* error)
		{
			enum class Target { None, Scene, Settings, SolarGenerator, CameraRig, Ids, Geometry, Material, AssetManifest, Light, Camera, Object, Component, Unknown };

			SceneAsset asset;
			asset.schema.clear();
			asset.version = 0;
			Target target = Target::None;
			bool sawSceneSection = false;
			bool hasSchema = false;
			bool hasVersion = false;
			std::set<int> seenGeometryIds;
			std::set<int> seenMaterialIds;
			std::set<int> seenAssetIds;
			std::set<int> seenLightIds;
			std::set<int> seenCameraIds;
			std::set<int> seenObjectIds;
			std::set<int> seenComponentIndices;
			bool seenNextObject = false;
			bool seenNextLight = false;
			bool seenNextCamera = false;
			SceneAssetObject* currentObject = nullptr;
			SceneAssetGeometry* currentGeometry = nullptr;
			SceneAssetMaterial* currentMaterial = nullptr;
			SceneAssetAssetManifest* currentAssetManifest = nullptr;
			SceneAssetLight* currentLight = nullptr;
			SceneAssetCamera* currentCamera = nullptr;
			SceneAssetComponent* currentComponent = nullptr;
			int lineNumber = 0;

			// ISS-S33: strip a single leading UTF-8 BOM (exactly EF BB BF) before
			// parsing. Line numbers and unknown-section round-trip stay anchored to
			// the file bytes after the BOM.
			std::string bomStrippedText;
			const std::string* parseText = &text;
			if (startsWithUtf8Bom(text))
			{
				bomStrippedText.assign(text, 3, std::string::npos);
				parseText = &bomStrippedText;
			}

			std::istringstream lines(*parseText);
			std::string line;
			while (std::getline(lines, line))
			{
				++lineNumber;
				if (!line.empty() && line.back() == '\r')
				{
					line.pop_back();
				}
				const std::string raw = trimmed(line);
				if (raw.empty() || raw.front() == ';')
				{
					if (target == Target::Unknown)
					{
						asset.unknownSections.back() += line + "\n";
					}
					continue;
				}

				if (raw.front() == '[')
				{
					const std::size_t close = raw.find(']');
					if (close == std::string::npos)
					{
						if (error != nullptr)
						{
							*error = "line " + std::to_string(lineNumber) + ": malformed section header";
						}
						return false;
					}
					const std::string header = raw.substr(1, close - 1);
					// ISS-E39: every section header closes the previous component row.
					currentComponent = nullptr;
					if (header == "scene")
					{
						sawSceneSection = true;
						target = Target::Scene;
						currentObject = nullptr;
					}
					else if (header == "scene.settings")
					{
						target = Target::Settings;
						currentObject = nullptr;
					}
					else if (header == "scene.ids")
					{
						target = Target::Ids;
						currentObject = nullptr;
						if (asset.hasIds)
						{
							if (error != nullptr)
							{
								*error = "line " + std::to_string(lineNumber) + ": duplicate scene.ids section";
							}
							return false;
						}
						asset.hasIds = true;
					}
					else if (header == "scene.generator.solar")
					{
						target = Target::SolarGenerator;
						currentObject = nullptr;
						if (asset.hasSolarGenerator)
						{
							if (error != nullptr)
							{
								*error = "line " + std::to_string(lineNumber) + ": duplicate scene.generator.solar section";
							}
							return false;
						}
						asset.hasSolarGenerator = true;
					}
					else if (header == "scene.camera")
					{
						// The rig section has no id, so it must be matched before
						// the [scene.camera.N] object sections below.
						target = Target::CameraRig;
						currentObject = nullptr;
						if (asset.hasCameraRig)
						{
							if (error != nullptr)
							{
								*error = "line " + std::to_string(lineNumber) + ": duplicate scene.camera section";
							}
							return false;
						}
						asset.hasCameraRig = true;
					}
					else if (startsWith(header, "scene.geometry."))
					{
						int id = 0;
						if (!parseInteger(header.substr(std::string("scene.geometry.").size()), &id) || id <= 0)
						{
							if (error != nullptr)
							{
								*error = "line " + std::to_string(lineNumber) + ": bad geometry id in section header";
							}
							return false;
						}
						if (!seenGeometryIds.insert(id).second)
						{
							if (error != nullptr)
							{
								*error = "line " + std::to_string(lineNumber) + ": duplicate geometry id " + std::to_string(id);
							}
							return false;
						}
						SceneAssetGeometry geometry;
						geometry.id = id;
						asset.geometries.push_back(geometry);
						currentGeometry = &asset.geometries.back();
						currentMaterial = nullptr;
						currentObject = nullptr;
						target = Target::Geometry;
					}
					else if (startsWith(header, "scene.material."))
					{
						int id = 0;
						if (!parseInteger(header.substr(std::string("scene.material.").size()), &id) || id <= 0)
						{
							if (error != nullptr)
							{
								*error = "line " + std::to_string(lineNumber) + ": bad material id in section header";
							}
							return false;
						}
						if (!seenMaterialIds.insert(id).second)
						{
							if (error != nullptr)
							{
								*error = "line " + std::to_string(lineNumber) + ": duplicate material id " + std::to_string(id);
							}
							return false;
						}
						SceneAssetMaterial material;
						material.id = id;
						asset.materials.push_back(material);
						currentMaterial = &asset.materials.back();
						currentGeometry = nullptr;
						currentObject = nullptr;
						target = Target::Material;
					}
					else if (startsWith(header, "scene.asset."))
					{
						int id = 0;
						if (!parseInteger(header.substr(std::string("scene.asset.").size()), &id) || id <= 0)
						{
							if (error != nullptr)
							{
								*error = "line " + std::to_string(lineNumber) + ": bad asset id in section header";
							}
							return false;
						}
						if (!seenAssetIds.insert(id).second)
						{
							if (error != nullptr)
							{
								*error = "line " + std::to_string(lineNumber) + ": duplicate asset id " + std::to_string(id);
							}
							return false;
						}
						SceneAssetAssetManifest entry;
						entry.id = id;
						asset.assets.push_back(entry);
						currentAssetManifest = &asset.assets.back();
						currentMaterial = nullptr;
						currentGeometry = nullptr;
						currentObject = nullptr;
						target = Target::AssetManifest;
					}
					else if (startsWith(header, "scene.light."))
					{
						int id = 0;
						if (!parseInteger(header.substr(std::string("scene.light.").size()), &id) || id <= 0)
						{
							if (error != nullptr)
							{
								*error = "line " + std::to_string(lineNumber) + ": bad light id in section header";
							}
							return false;
						}
						if (!seenLightIds.insert(id).second)
						{
							if (error != nullptr)
							{
								*error = "line " + std::to_string(lineNumber) + ": duplicate light id " + std::to_string(id);
							}
							return false;
						}
						SceneAssetLight light;
						light.id = id;
						asset.lights.push_back(light);
						currentLight = &asset.lights.back();
						currentCamera = nullptr;
						currentObject = nullptr;
						target = Target::Light;
					}
					else if (startsWith(header, "scene.camera."))
					{
						int id = 0;
						if (!parseInteger(header.substr(std::string("scene.camera.").size()), &id) || id <= 0)
						{
							if (error != nullptr)
							{
								*error = "line " + std::to_string(lineNumber) + ": bad camera id in section header";
							}
							return false;
						}
						if (!seenCameraIds.insert(id).second)
						{
							if (error != nullptr)
							{
								*error = "line " + std::to_string(lineNumber) + ": duplicate camera id " + std::to_string(id);
							}
							return false;
						}
						SceneAssetCamera camera;
						camera.id = id;
						asset.cameras.push_back(camera);
						currentCamera = &asset.cameras.back();
						currentLight = nullptr;
						currentObject = nullptr;
						target = Target::Camera;
					}
					else if (startsWith(header, "scene.object."))
					{
						int id = 0;
						if (!parseInteger(header.substr(std::string("scene.object.").size()), &id) || id <= 0)
						{
							if (error != nullptr)
							{
								*error = "line " + std::to_string(lineNumber) + ": bad object id in section header";
							}
							return false;
						}
						if (!seenObjectIds.insert(id).second)
						{
							if (error != nullptr)
							{
								*error = "line " + std::to_string(lineNumber) + ": duplicate object id " + std::to_string(id);
							}
							return false;
						}
						SceneAssetObject object;
						object.id = id;
						asset.objects.push_back(object);
						currentObject = &asset.objects.back();
						target = Target::Object;
					}
					else if (startsWith(header, "scene.component."))
					{
						int index = 0;
						if (!parseInteger(header.substr(std::string("scene.component.").size()), &index) || index <= 0)
						{
							if (error != nullptr)
							{
								*error = "line " + std::to_string(lineNumber) + ": bad component index in section header";
							}
							return false;
						}
						if (!seenComponentIndices.insert(index).second)
						{
							if (error != nullptr)
							{
								*error = "line " + std::to_string(lineNumber) + ": duplicate component index " + std::to_string(index);
							}
							return false;
						}
						SceneAssetComponent component;
						component.index = index;
						asset.components.push_back(component);
						currentComponent = &asset.components.back();
						target = Target::Component;
					}
					else
					{
						target = Target::Unknown;
						currentObject = nullptr;
						asset.unknownSections.push_back(line + "\n");
					}
					continue;
				}

				if (target == Target::Unknown)
				{
					asset.unknownSections.back() += line + "\n";
					continue;
				}

				const std::size_t separator = raw.find('=');
				if (separator == std::string::npos)
				{
					if (error != nullptr)
					{
						if (lineNumber == 1)
						{
							*error = "line 1: expected key=value or [section]; the first line is neither a [section] header nor a key=value pair "
								"(the file may start with a UTF-8 BOM or other stray bytes)";
						}
						else
						{
							*error = "line " + std::to_string(lineNumber) + ": expected key=value";
						}
					}
					return false;
				}
				const std::string key = trimmed(raw.substr(0, separator));
				const std::string value = trimmed(raw.substr(separator + 1));

				if (target == Target::Scene)
				{
					if (key == "schema") { asset.schema = value; hasSchema = true; }
					else if (key == "version")
					{
						if (!parseInteger(value, &asset.version))
						{
							if (error != nullptr) { *error = "line " + std::to_string(lineNumber) + ": invalid scene version '" + value + "'"; }
							return false;
						}
						hasVersion = true;
					}
					else if (key == "id") { asset.id = value; }
					else if (key == "mode") { asset.mode = value; }
					else if (key == "name") { asset.name = valueText(value); }
					else if (key == "generator") { asset.generator = value; }
					else if (key == "generatorVersion") { asset.generatorVersion = value; }
					continue;
				}

				if (target == Target::Settings)
				{
					readSetting(key, value, asset.settings);
					continue;
				}

				if (target == Target::Ids)
				{
					// Canonical spelling is "next.<namespace>"; the design draft
					// wrote "nextAvailable.<namespace>", so both parse.
					const std::string canonicalKey = key == "nextAvailable.object" ? "next.object"
						: key == "nextAvailable.light" ? "next.light"
						: key == "nextAvailable.camera" ? "next.camera"
						: key;
					int* field = nullptr;
					bool* seen = nullptr;
					if (canonicalKey == "next.object") { field = &asset.ids.nextObject; seen = &seenNextObject; }
					else if (canonicalKey == "next.light") { field = &asset.ids.nextLight; seen = &seenNextLight; }
					else if (canonicalKey == "next.camera") { field = &asset.ids.nextCamera; seen = &seenNextCamera; }
					if (field != nullptr)
					{
						if (*seen)
						{
							if (error != nullptr)
							{
								*error = "line " + std::to_string(lineNumber) + ": duplicate scene.ids key " + canonicalKey;
							}
							return false;
						}
						int parsedValue = 0;
						if (!parseInteger(value, &parsedValue) || parsedValue <= 0)
						{
							if (error != nullptr)
							{
								*error = "line " + std::to_string(lineNumber) + ": invalid " + canonicalKey + " '" + value + "'";
							}
							return false;
						}
						*field = parsedValue;
						*seen = true;
					}
					else
					{
						// Unknown keys survive the round trip so a newer writer's
						// fields are never silently dropped by this build.
						asset.ids.unknownEntries.emplace_back(key, value);
					}
					continue;
				}

				if (target == Target::SolarGenerator)
				{
					SceneAssetSolarGenerator& generatorParams = asset.solarGenerator;
					auto badField = [&]()
					{
						if (error != nullptr)
						{
							*error = "line " + std::to_string(lineNumber) + ": bad solar generator field " + key + "='" + value + "'";
						}
						return false;
					};
					if (key == "realScale") { if (!parseBool(value, &generatorParams.realScale)) { return badField(); } }
					else if (key == "timeScale") { if (!parseFloat(value, &generatorParams.timeScale)) { return badField(); } }
					else if (key == "orbitSpacing") { if (!parseFloat(value, &generatorParams.orbitSpacing)) { return badField(); } }
					else if (key == "orbitRadiusScale") { if (!parseFloat(value, &generatorParams.orbitRadiusScale)) { return badField(); } }
					else if (key == "simTime") { if (!parseFloat(value, &generatorParams.simTime)) { return badField(); } }
					else if (key == "beltEnabled") { if (!parseBool(value, &generatorParams.beltEnabled)) { return badField(); } }
					else if (key == "beltDensity") { if (!parseFloat(value, &generatorParams.beltDensity)) { return badField(); } }
					else if (key == "beltRadiusFactor") { if (!parseFloat(value, &generatorParams.beltRadiusFactor)) { return badField(); } }
					else if (key == "beltWidthFactor") { if (!parseFloat(value, &generatorParams.beltWidthFactor)) { return badField(); } }
					else if (key == "beltSeed")
					{
						int seed = 0;
						if (!parseInteger(value, &seed) || seed < 0)
						{
							return badField();
						}
						generatorParams.beltSeed = static_cast<unsigned int>(seed);
					}
					else if (key == "beltSizeFactor") { if (!parseFloat(value, &generatorParams.beltSizeFactor)) { return badField(); } }
					else if (key == "beltCastShadows") { if (!parseBool(value, &generatorParams.beltCastShadows)) { return badField(); } }
					continue;
				}

				if (target == Target::CameraRig)
				{
					SceneAssetCameraRig& rig = asset.cameraRig;
					auto badField = [&]()
					{
						if (error != nullptr)
						{
							*error = "line " + std::to_string(lineNumber) + ": bad camera rig field " + key + "='" + value + "'";
						}
						return false;
					};
					if (key == "mode") { rig.mode = valueText(value); }
					else if (key == "targetNode") { rig.targetNode = valueText(value); }
					else if (key == "focus") { if (!parseInteger(value, &rig.focus)) { return badField(); } }
					else if (key == "focusYawOffset") { if (!parseFloat(value, &rig.focusYawOffset)) { return badField(); } }
					else if (key == "yaw") { if (!parseFloat(value, &rig.yaw)) { return badField(); } }
					else if (key == "pitch") { if (!parseFloat(value, &rig.pitch)) { return badField(); } }
					else if (key == "distance") { if (!parseFloat(value, &rig.distance)) { return badField(); } }
					else if (key == "fov") { if (!parseFloat(value, &rig.fov)) { return badField(); } }
					else if (key == "near") { if (!parseFloat(value, &rig.nearClip)) { return badField(); } }
					else if (key == "far") { if (!parseFloat(value, &rig.farClip)) { return badField(); } }
					continue;
				}

				if (target == Target::Geometry && currentGeometry != nullptr)
				{
					if (key == "kind")
					{
						currentGeometry->source.kind = GeometrySource::kindFromName(value);
					}
					else if (!readGeometryField(key, value, currentGeometry->source))
					{
						if (error != nullptr)
						{
							*error = "line " + std::to_string(lineNumber) + ": bad geometry field " + key;
						}
						return false;
					}
					continue;
				}

				if (target == Target::Material && currentMaterial != nullptr)
				{
					if (key == "class") { currentMaterial->className = value; }
					else if (key == "name") { currentMaterial->name = valueText(value); }
					else if (startsWith(key, "texture."))
					{
						// P2-2: keep the "texture." prefix in the bag key so the
						// builder and the serializer agree on the category.
						readSetting(key, value, currentMaterial->parameters);
					}
					else if (startsWith(key, "param."))
					{
						readSetting(key.substr(std::string("param.").size()), value, currentMaterial->parameters);
					}
					continue;
				}

				if (target == Target::AssetManifest && currentAssetManifest != nullptr)
				{
					if (key == "kind") { currentAssetManifest->kind = valueText(value); }
					else if (key == "path") { currentAssetManifest->path = valueText(value); }
					else if (key == "handle") { currentAssetManifest->handle = valueText(value); }
					else if (key == "hash") { currentAssetManifest->hash = valueText(value); }
					continue;
				}

				if (target == Target::Light && currentLight != nullptr)
				{
					if (key == "class") { currentLight->className = value; }
					else if (key == "name") { currentLight->name = valueText(value); }
					else if (key == "actorPersistentId") { currentLight->actorPersistentId = valueText(value); }
					else if (key == "rootPersistentId") { currentLight->rootPersistentId = valueText(value); }
					else if (key == "parent") { if (!parseInteger(value, &currentLight->parent)) { return false; } }
					else if (key == "position") { if (!parseVec3(value, currentLight->position)) { return false; } }
					else if (key == "rotation") { if (!parseVec3(value, currentLight->rotation)) { return false; } }
					else if (key == "color") { if (!parseVec3(value, currentLight->color)) { return false; } }
					else if (key == "intensity") { if (!parseFloat(value, &currentLight->intensity)) { return false; } }
					else if (key == "specularIntensity") { if (!parseFloat(value, &currentLight->specularIntensity)) { return false; } }
					else if (key == "k0") { if (!parseFloat(value, &currentLight->k0)) { return false; } }
					else if (key == "k1") { if (!parseFloat(value, &currentLight->k1)) { return false; } }
					else if (key == "k2") { if (!parseFloat(value, &currentLight->k2)) { return false; } }
					else if (key == "castShadow") { if (!parseBool(value, &currentLight->castShadow)) { return false; } }
					continue;
				}

				if (target == Target::Camera && currentCamera != nullptr)
				{
					if (key == "class") { currentCamera->className = value; }
					else if (key == "name") { currentCamera->name = valueText(value); }
					else if (key == "actorPersistentId") { currentCamera->actorPersistentId = valueText(value); }
					else if (key == "rootPersistentId") { currentCamera->rootPersistentId = valueText(value); }
					else if (key == "parent") { if (!parseInteger(value, &currentCamera->parent)) { return false; } }
					else if (key == "position") { if (!parseVec3(value, currentCamera->position)) { return false; } }
					else if (key == "up") { if (!parseVec3(value, currentCamera->up)) { return false; } }
					else if (key == "right") { if (!parseVec3(value, currentCamera->right)) { return false; } }
					else if (key == "fov") { if (!parseFloat(value, &currentCamera->fov)) { return false; } }
					else if (key == "aspect") { if (!parseFloat(value, &currentCamera->aspect)) { return false; } }
					else if (key == "near") { if (!parseFloat(value, &currentCamera->nearClip)) { return false; } }
					else if (key == "far") { if (!parseFloat(value, &currentCamera->farClip)) { return false; } }
					continue;
				}

				if (target == Target::Object && currentObject != nullptr)
				{
					if (key == "class") { currentObject->className = value; }
					else if (key == "name") { currentObject->name = valueText(value); }
					else if (key == "actorPersistentId") { currentObject->actorPersistentId = valueText(value); }
					else if (key == "rootPersistentId") { currentObject->rootPersistentId = valueText(value); }
					else if (key == "parent") { if (!parseInteger(value, &currentObject->parent)) { return false; } }
					else if (key == "position") { if (!parseVec3(value, currentObject->position)) { return false; } }
					else if (key == "rotation") { if (!parseVec3(value, currentObject->rotation)) { return false; } }
					else if (key == "scale") { if (!parseVec3(value, currentObject->scale)) { return false; } }
					else if (key == "castShadow") { if (!parseBool(value, &currentObject->castShadow)) { return false; } }
					else if (key == "geometry")
					{
						const int id = parseReference(value, "geo:");
						if (id < 0)
						{
							if (error != nullptr) { *error = "line " + std::to_string(lineNumber) + ": invalid geometry ref '" + value + "'"; }
							return false;
						}
						currentObject->geometry = id;
					}
					else if (key == "material")
					{
						const int id = parseReference(value, "mat:");
						if (id < 0)
						{
							if (error != nullptr) { *error = "line " + std::to_string(lineNumber) + ": invalid material ref '" + value + "'"; }
							return false;
						}
						currentObject->material = id;
					}
					continue;
				}

				if (target == Target::Component && currentComponent != nullptr)
				{
					if (key == "owner")
					{
						const std::size_t colon = value.find(':');
						if (colon == std::string::npos)
						{
							if (error != nullptr) { *error = "line " + std::to_string(lineNumber) + ": invalid component owner '" + value + "'"; }
							return false;
						}
						std::string ownerKind = value.substr(0, colon);
						int ownerId = 0;
						if ((ownerKind != "object" && ownerKind != "light" && ownerKind != "camera")
							|| !parseInteger(value.substr(colon + 1), &ownerId) || ownerId <= 0)
						{
							if (error != nullptr) { *error = "line " + std::to_string(lineNumber) + ": invalid component owner '" + value + "'"; }
							return false;
						}
						currentComponent->ownerKind = ownerKind;
						currentComponent->ownerId = ownerId;
					}
					else if (key == "persistentId") { currentComponent->persistentId = valueText(value); }
					else if (key == "parent") { currentComponent->parentPersistentId = valueText(value); }
					else if (key == "name") { currentComponent->name = valueText(value); }
					else if (key == "position") { if (!parseVec3(value, currentComponent->position)) { return false; } }
					else if (key == "rotation") { if (!parseVec3(value, currentComponent->rotation)) { return false; } }
					else if (key == "scale") { if (!parseVec3(value, currentComponent->scale)) { return false; } }
					continue;
				}
			}

			if (!sawSceneSection)
			{
				if (error != nullptr)
				{
					*error = "missing [scene] header section";
				}
				return false;
			}
			if (!hasSchema || asset.schema != "engine.scene")
			{
				if (error != nullptr)
				{
					*error = "unsupported or missing scene schema '" + asset.schema + "'";
				}
				return false;
			}
			if (!hasVersion || asset.version != kVersion)
			{
				if (error != nullptr)
				{
					*error = "unsupported scene version " + std::to_string(asset.version);
				}
				return false;
			}
			if (asset.hasIds)
			{
				// F2-5: the high-water mark must stay ahead of every declared id;
				// otherwise the next allocation would reuse a live id.
				const auto checkNext = [&](const char* name, const char* label, int next, const auto& nodes)
				{
					if (next <= 0)
					{
						return true;
					}
					int maximum = 0;
					for (const auto& node : nodes)
					{
						maximum = std::max(maximum, node.id);
					}
					if (next <= maximum)
					{
						if (error != nullptr)
						{
							*error = std::string(name) + "=" + std::to_string(next)
								+ " must be greater than the maximum live " + label + " id " + std::to_string(maximum);
						}
						return false;
					}
					return true;
				};
				if (!checkNext("next.object", "object", asset.ids.nextObject, asset.objects)
					|| !checkNext("next.light", "light", asset.ids.nextLight, asset.lights)
					|| !checkNext("next.camera", "camera", asset.ids.nextCamera, asset.cameras))
				{
					return false;
				}
			}
			// ISS-E39: a component row must point at an existing owner row of the
			// matching kind, and its parent (when set) must be another component row
			// of the same owner.
			{
				std::map<std::pair<std::string, int>, bool> ownerExists{};
				for (const SceneAssetObject& object : asset.objects) { ownerExists[std::make_pair(std::string("object"), object.id)] = true; }
				for (const SceneAssetLight& light : asset.lights) { ownerExists[std::make_pair(std::string("light"), light.id)] = true; }
				for (const SceneAssetCamera& camera : asset.cameras) { ownerExists[std::make_pair(std::string("camera"), camera.id)] = true; }
				std::map<std::pair<std::string, int>, std::map<std::string, bool>> knownComponents{};
				for (const SceneAssetComponent& component : asset.components)
				{
					if (!ownerExists[std::make_pair(component.ownerKind, component.ownerId)])
					{
						if (error != nullptr) { *error = "component " + std::to_string(component.index) + " owner " + component.ownerKind + ":" + std::to_string(component.ownerId) + " does not exist"; }
						return false;
					}
					if (component.persistentId.empty())
					{
						if (error != nullptr) { *error = "component " + std::to_string(component.index) + " has an empty persistentId"; }
						return false;
					}
					knownComponents[std::make_pair(component.ownerKind, component.ownerId)][component.persistentId] = true;
				}
				for (const SceneAssetComponent& component : asset.components)
				{
					if (component.parentPersistentId.empty())
					{
						continue;
					}
					if (component.parentPersistentId == component.persistentId
						|| !knownComponents[std::make_pair(component.ownerKind, component.ownerId)][component.parentPersistentId])
					{
						if (error != nullptr) { *error = "component " + std::to_string(component.index) + " has a missing parent component"; }
						return false;
					}
				}
			}
			// ISS-E41 / F6-6: explicit ids equal to the legacy derivation are
			// dropped so they never leak into re-serialized legacy documents.
			normalizeSceneAssetPersistentIds(asset);
			out = std::move(asset);
			return true;
		}

		bool SceneAsset::write(const std::string& path, std::string* error) const
		{
			return ProjectPaths::writeTextAtomically(path, toText(), false, error);
		}

		bool SceneAsset::read(const std::string& path, SceneAsset& out, std::string* error)
		{
			std::ifstream stream(path, std::ios::binary);
			if (!stream)
			{
				if (error != nullptr)
				{
					*error = "cannot open " + path + " for reading";
				}
				return false;
			}
			std::ostringstream buffer;
			buffer << stream.rdbuf();
			return fromText(buffer.str(), out, error);
		}

		bool SceneAsset::operator==(const SceneAsset& other) const
		{
			return schema == other.schema
				&& version == other.version
				&& id == other.id
				&& mode == other.mode
				&& name == other.name
				&& generator == other.generator
				&& generatorVersion == other.generatorVersion
				&& sameProperties(settings, other.settings)
				&& hasSolarGenerator == other.hasSolarGenerator
				&& solarGenerator == other.solarGenerator
				&& hasCameraRig == other.hasCameraRig
				&& cameraRig == other.cameraRig
				&& hasIds == other.hasIds
				&& ids == other.ids
				&& geometries == other.geometries
				&& materials == other.materials
				&& lights == other.lights
				&& cameras == other.cameras
				&& assets == other.assets
				&& objects == other.objects
				&& components == other.components
				&& unknownSections == other.unknownSections;
		}
	}
}
