#include "SceneAsset.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iomanip>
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
		const std::string value = valueText(text);
		if (value.size() >= 2 && value.front() == '"' && value.back() == '"')
		{
			bag.setString(key, value.substr(1, value.size() - 2));
			return;
		}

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
				&& material == other.material;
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
				writeSetting(stream, entry.second);
				stream << '\n';
			}
			stream << '\n';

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
				stream << "parent=" << object.parent << '\n';
				stream << "position=" << vec3Text(object.position) << '\n';
				stream << "rotation=" << vec3Text(object.rotation) << '\n';
				stream << "scale=" << vec3Text(object.scale) << '\n';
				stream << "castShadow=" << (object.castShadow ? 1 : 0) << '\n';
				if (object.geometry != 0)
				{
					stream << "geometry=" << object.geometry << '\n';
				}
				if (object.material != 0)
				{
					stream << "material=" << object.material << '\n';
				}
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
			enum class Target { None, Scene, Settings, Object, Unknown };

			SceneAsset asset;
			Target target = Target::None;
			SceneAssetObject* currentObject = nullptr;
			int lineNumber = 0;

			std::istringstream lines(text);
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
					if (header == "scene")
					{
						target = Target::Scene;
						currentObject = nullptr;
					}
					else if (header == "scene.settings")
					{
						target = Target::Settings;
						currentObject = nullptr;
					}
					else if (startsWith(header, "scene.object."))
					{
						int id = 0;
						if (!parseInteger(header.substr(std::string("scene.object.").size()), &id))
						{
							if (error != nullptr)
							{
								*error = "line " + std::to_string(lineNumber) + ": bad object id in section header";
							}
							return false;
						}
						SceneAssetObject object;
						object.id = id;
						asset.objects.push_back(object);
						currentObject = &asset.objects.back();
						target = Target::Object;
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
						*error = "line " + std::to_string(lineNumber) + ": expected key=value";
					}
					return false;
				}
				const std::string key = trimmed(raw.substr(0, separator));
				const std::string value = trimmed(raw.substr(separator + 1));

				if (target == Target::Scene)
				{
					if (key == "schema") { asset.schema = value; }
					else if (key == "version") { if (!parseInteger(value, &asset.version)) { return false; } }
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

				if (target == Target::Object && currentObject != nullptr)
				{
					if (key == "class") { currentObject->className = value; }
					else if (key == "name") { currentObject->name = valueText(value); }
					else if (key == "parent") { if (!parseInteger(value, &currentObject->parent)) { return false; } }
					else if (key == "position") { if (!parseVec3(value, currentObject->position)) { return false; } }
					else if (key == "rotation") { if (!parseVec3(value, currentObject->rotation)) { return false; } }
					else if (key == "scale") { if (!parseVec3(value, currentObject->scale)) { return false; } }
					else if (key == "castShadow") { if (!parseBool(value, &currentObject->castShadow)) { return false; } }
					else if (key == "geometry") { if (!parseInteger(value, &currentObject->geometry)) { return false; } }
					else if (key == "material") { if (!parseInteger(value, &currentObject->material)) { return false; } }
					continue;
				}
			}

			if (asset.version != kVersion)
			{
				if (error != nullptr)
				{
					*error = "unsupported scene version " + std::to_string(asset.version);
				}
				return false;
			}
			out = std::move(asset);
			return true;
		}

		bool SceneAsset::write(const std::string& path, std::string* error) const
		{
			std::ofstream stream(path, std::ios::binary | std::ios::trunc);
			if (!stream)
			{
				if (error != nullptr)
				{
					*error = "cannot open " + path + " for writing";
				}
				return false;
			}
			const std::string text = toText();
			stream.write(text.data(), static_cast<std::streamsize>(text.size()));
			if (!stream)
			{
				if (error != nullptr)
				{
					*error = "write failed for " + path;
				}
				return false;
			}
			return true;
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
				&& objects == other.objects
				&& unknownSections == other.unknownSections;
		}
	}
}
