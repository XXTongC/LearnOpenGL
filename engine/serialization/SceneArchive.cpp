#include "engine/serialization/SceneArchive.h"

#include "engine/serialization/ProjectPaths.h"

#include <charconv>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace GLengine
{
	namespace Serialization
	{
		namespace
		{
			std::string escapeText(const std::string& text)
			{
				std::string out;
				out.reserve(text.size() + 8);
				for (const char character : text)
				{
					switch (character)
					{
					case '\\': out += "\\\\"; break;
					case '"': out += "\\\""; break;
					case '\n': out += "\\n"; break;
					case '\r': out += "\\r"; break;
					case '\t': out += "\\t"; break;
					default: out += character; break;
					}
				}
				return out;
			}

			std::string unescapeText(const std::string& text)
			{
				std::string out;
				out.reserve(text.size());
				for (std::size_t index = 0; index < text.size(); ++index)
				{
					const char character = text[index];
					if (character != '\\' || index + 1 >= text.size())
					{
						out += character;
						continue;
					}

					const char escaped = text[++index];
					switch (escaped)
					{
					case '\\': out += '\\'; break;
					case '"': out += '"'; break;
					case 'n': out += '\n'; break;
					case 'r': out += '\r'; break;
					case 't': out += '\t'; break;
					default: out += escaped; break;
					}
				}
				return out;
			}

			std::string numberText(float value)
			{
				std::ostringstream stream;
				stream.precision(9);
				stream << value;
				return stream.str();
			}

			std::string trim(const std::string& text)
			{
				const std::size_t first = text.find_first_not_of(" \t\r\n");
				if (first == std::string::npos)
				{
					return {};
				}
				const std::size_t last = text.find_last_not_of(" \t\r\n");
				return text.substr(first, last - first + 1);
			}

			bool readQuoted(std::istringstream& stream, std::string& out)
			{
				stream >> std::ws;
				if (stream.peek() != '"')
				{
					return false;
				}
				stream.get();

				std::string escaped;
				char character = 0;
				while (stream.get(character))
				{
					if (character == '\\')
					{
						char next = 0;
						if (!stream.get(next))
						{
							return false;
						}
						escaped += character;
						escaped += next;
						continue;
					}
					if (character == '"')
					{
						out = unescapeText(escaped);
						return true;
					}
					escaped += character;
				}
				return false;
			}

			bool readStringList(std::istringstream& stream, std::vector<std::string>& out)
			{
				out.clear();
				stream >> std::ws;
				if (stream.peek() != '[')
				{
					return false;
				}
				stream.get();

				while (true)
				{
					stream >> std::ws;
					if (stream.peek() == ']')
					{
						stream.get();
						return true;
					}

					std::string item;
					if (!readQuoted(stream, item))
					{
						return false;
					}
					out.push_back(item);

					stream >> std::ws;
					if (stream.peek() == ',')
					{
						stream.get();
					}
				}
			}

			std::string formatValue(const PropertyValue& value)
			{
				std::ostringstream stream;
				stream << PropertyBag::kindName(value.kind) << ' ';
				switch (value.kind)
				{
				case PropertyKind::Bool:
					stream << (value.b ? "true" : "false");
					break;
				case PropertyKind::Int:
					stream << value.i;
					break;
				case PropertyKind::Float:
					stream << numberText(value.f);
					break;
				case PropertyKind::Vec3:
				case PropertyKind::Color3:
					stream << numberText(value.v.x) << ' '
						<< numberText(value.v.y) << ' '
						<< numberText(value.v.z);
					break;
				case PropertyKind::String:
				case PropertyKind::Enum:
				case PropertyKind::AssetRef:
					stream << '"' << escapeText(value.s) << '"';
					break;
				case PropertyKind::ObjectRef:
					stream << value.ref;
					break;
				case PropertyKind::StringList:
				{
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
				}
				default:
					break;
				}
				return stream.str();
			}

			bool parseValue(const std::string& text, PropertyValue& value)
			{
				std::istringstream stream(text);
				std::string kindText;
				if (!(stream >> kindText))
				{
					return false;
				}

				PropertyKind kind{ PropertyKind::Float };
				if (!PropertyBag::kindFromName(kindText, &kind))
				{
					return false;
				}

				value = PropertyValue{};
				value.kind = kind;
				switch (kind)
				{
				case PropertyKind::Bool:
				{
					std::string word;
					if (!(stream >> word)) return false;
					value.b = word == "true";
					return true;
				}
				case PropertyKind::Int:
					return static_cast<bool>(stream >> value.i);
				case PropertyKind::Float:
					return static_cast<bool>(stream >> value.f);
				case PropertyKind::Vec3:
				case PropertyKind::Color3:
					return static_cast<bool>(stream >> value.v.x >> value.v.y >> value.v.z);
				case PropertyKind::ObjectRef:
					return static_cast<bool>(stream >> value.ref);
				case PropertyKind::String:
				case PropertyKind::Enum:
				case PropertyKind::AssetRef:
					return readQuoted(stream, value.s);
				case PropertyKind::StringList:
					return readStringList(stream, value.strings);
				default:
					return false;
				}
			}

			bool bagIsTextWritable(const PropertyBag& bag)
			{
				for (const auto& entry : bag.entries())
				{
					if (entry.second.kind == PropertyKind::Struct)
					{
						return false;
					}
				}
				return true;
			}

			bool objectIsTextWritable(const ArchiveObject& object)
			{
				if (!bagIsTextWritable(object.properties))
				{
					return false;
				}
				for (const ArchiveObject& component : object.components)
				{
					if (!bagIsTextWritable(component.properties))
					{
						return false;
					}
				}
				return true;
			}

			std::string indent(int depth)
			{
				return std::string(static_cast<std::size_t>(depth) * 2, ' ');
			}

			void writeBag(std::ostringstream& stream, const PropertyBag& bag, int depth)
			{
				for (const auto& entry : bag.entries())
				{
					stream << indent(depth) << entry.first << " = "
						<< formatValue(entry.second) << '\n';
				}
			}

			void writeObject(std::ostringstream& stream, const ArchiveObject& object, int depth)
			{
				stream << indent(depth) << "object " << object.className
					<< " \"" << escapeText(object.name) << "\"\n";
				writeBag(stream, object.properties, depth + 1);
				if (!object.components.empty())
				{
					stream << indent(depth + 1) << "[components]\n";
					for (const ArchiveObject& component : object.components)
					{
						stream << indent(depth + 1) << "component " << component.className
							<< " \"" << escapeText(component.name) << "\"\n";
						writeBag(stream, component.properties, depth + 2);
					}
				}
			}

			bool bagsEqual(const PropertyBag& left, const PropertyBag& right)
			{
				if (left.size() != right.size())
				{
					return false;
				}

				for (const auto& entry : left.entries())
				{
					const PropertyValue* other = right.find(entry.first);
					if (other == nullptr || other->kind != entry.second.kind)
					{
						return false;
					}

					switch (entry.second.kind)
					{
					case PropertyKind::Bool:
						if (other->b != entry.second.b) return false;
						break;
					case PropertyKind::Int:
						if (other->i != entry.second.i) return false;
						break;
					case PropertyKind::Float:
						if (other->f != entry.second.f) return false;
						break;
					case PropertyKind::Vec3:
					case PropertyKind::Color3:
						if (other->v.x != entry.second.v.x) return false;
						if (other->v.y != entry.second.v.y) return false;
						if (other->v.z != entry.second.v.z) return false;
						break;
					case PropertyKind::ObjectRef:
						if (other->ref != entry.second.ref) return false;
						break;
					case PropertyKind::StringList:
						if (other->strings != entry.second.strings) return false;
						break;
					default:
						if (other->s != entry.second.s) return false;
						break;
					}
				}
				return true;
			}
		}

		bool ArchiveObject::operator==(const ArchiveObject& other) const
		{
			if (className != other.className || name != other.name)
			{
				return false;
			}
			if (!bagsEqual(properties, other.properties))
			{
				return false;
			}
			if (components.size() != other.components.size())
			{
				return false;
			}
			for (std::size_t index = 0; index < components.size(); ++index)
			{
				if (components[index] != other.components[index])
				{
					return false;
				}
			}
			return true;
		}

		bool SceneArchive::operator==(const SceneArchive& other) const
		{
			if (version != other.version || sceneName != other.sceneName || tags != other.tags)
			{
				return false;
			}
			if (!bagsEqual(settings, other.settings))
			{
				return false;
			}
			if (objects.size() != other.objects.size())
			{
				return false;
			}
			for (std::size_t index = 0; index < objects.size(); ++index)
			{
				if (objects[index] != other.objects[index])
				{
					return false;
				}
			}
			return true;
		}

		std::string SceneArchive::toText() const
		{
			if (!bagIsTextWritable(settings))
			{
				return {};
			}
			for (const ArchiveObject& object : objects)
			{
				if (!objectIsTextWritable(object))
				{
					return {};
				}
			}

			std::ostringstream stream;
			stream << "text2.scene\n";
			stream << "version " << version << '\n';
			stream << "scene \"" << escapeText(sceneName) << "\"\n";
			if (!tags.empty())
			{
				stream << "tags = stringList [";
				for (std::size_t index = 0; index < tags.size(); ++index)
				{
					if (index > 0)
					{
						stream << ", ";
					}
					stream << '"' << escapeText(tags[index]) << '"';
				}
				stream << "]\n";
			}
			stream << "[settings]\n";
			writeBag(stream, settings, 1);
			stream << "[objects]\n";
			for (const ArchiveObject& object : objects)
			{
				writeObject(stream, object, 1);
			}
			return stream.str();
		}

		bool SceneArchive::fromText(const std::string& text, SceneArchive& out, std::string* error)
		{
			enum class Target { None, Settings, Object, Component };

			SceneArchive archive;
			Target target = Target::None;
			ArchiveObject* currentObject = nullptr;
			ArchiveObject* currentComponent = nullptr;

			std::istringstream lines(text);
			std::string rawLine;
			bool sawHeader = false;
			while (std::getline(lines, rawLine))
			{
				const std::string line = trim(rawLine);
				if (line.empty())
				{
					continue;
				}

				if (!sawHeader)
				{
					if (line != "text2.scene")
					{
						if (error) *error = "missing text2.scene header";
						return false;
					}
					sawHeader = true;
					continue;
				}

				if (line.rfind("version ", 0) == 0)
				{
					const std::string versionText = trim(line.substr(8));
					int parsedVersion = 0;
					const char* first = versionText.data();
					const char* last = first + versionText.size();
					const std::from_chars_result result =
						std::from_chars(first, last, parsedVersion);
					if (result.ec != std::errc{} || result.ptr != last)
					{
						if (error)
						{
							*error = "invalid version line: " + versionText;
						}
						return false;
					}
					archive.version = parsedVersion;
					continue;
				}
				if (line.rfind("scene ", 0) == 0)
				{
					std::istringstream nameStream(line.substr(6));
					std::string sceneName;
					if (!readQuoted(nameStream, sceneName))
					{
						if (error) *error = "invalid scene line: " + line;
						return false;
					}
					archive.sceneName = sceneName;
					continue;
				}
				if (line.rfind("tags = ", 0) == 0)
				{
					PropertyValue value;
					if (!parseValue(line.substr(7), value)
						|| value.kind != PropertyKind::StringList)
					{
						if (error) *error = "invalid tags line";
						return false;
					}
					archive.tags = value.strings;
					continue;
				}
				if (line == "[settings]")
				{
					target = Target::Settings;
					continue;
				}
				if (line == "[objects]")
				{
					target = Target::None;
					currentObject = nullptr;
					currentComponent = nullptr;
					continue;
				}
				if (line == "[components]")
				{
					if (currentObject == nullptr)
					{
						if (error) *error = "components block before object";
						return false;
					}
					target = Target::Object;
					currentComponent = nullptr;
					continue;
				}

				std::istringstream stream(line);
				std::string word;
				stream >> word;

				if (word == "object")
				{
					ArchiveObject object;
					stream >> object.className;
					if (!readQuoted(stream, object.name))
					{
						if (error) *error = "object without quoted name";
						return false;
					}
					archive.objects.push_back(object);
					currentObject = &archive.objects.back();
					currentComponent = nullptr;
					target = Target::Object;
					continue;
				}
				if (word == "component")
				{
					if (currentObject == nullptr)
					{
						if (error) *error = "component outside object";
						return false;
					}
					ArchiveObject component;
					stream >> component.className;
					if (!readQuoted(stream, component.name))
					{
						if (error) *error = "component without quoted name";
						return false;
					}
					currentObject->components.push_back(component);
					currentComponent = &currentObject->components.back();
					target = Target::Component;
					continue;
				}

				const std::size_t equals = line.find('=');
				if (equals == std::string::npos)
				{
					if (error) *error = "invalid line: " + line;
					return false;
				}

				const std::string key = trim(line.substr(0, equals));
				const std::string valueText = trim(line.substr(equals + 1));
				PropertyValue value;
				if (!parseValue(valueText, value))
				{
					if (error) *error = "invalid value for key " + key;
					return false;
				}

				PropertyBag* bag = nullptr;
				if (target == Target::Component && currentComponent != nullptr)
				{
					bag = &currentComponent->properties;
				}
				else if (target == Target::Object && currentObject != nullptr)
				{
					bag = &currentObject->properties;
				}
				else if (target == Target::Settings)
				{
					bag = &archive.settings;
				}

				if (bag == nullptr)
				{
					if (error) *error = "property outside any block: " + key;
					return false;
				}

				// PropertyBag has no direct "insert value" entry point; route by kind.
				switch (value.kind)
				{
				case PropertyKind::Bool: bag->setBool(key, value.b); break;
				case PropertyKind::Int: bag->setInt(key, value.i); break;
				case PropertyKind::Float: bag->setFloat(key, value.f); break;
				case PropertyKind::Vec3: bag->setVec3(key, value.v); break;
				case PropertyKind::Color3: bag->setColor3(key, value.v); break;
				case PropertyKind::String: bag->setString(key, value.s); break;
				case PropertyKind::Enum: bag->setEnum(key, value.s); break;
				case PropertyKind::AssetRef: bag->setAssetRef(key, value.s); break;
				case PropertyKind::ObjectRef: bag->setObjectRef(key, value.ref); break;
				case PropertyKind::StringList: bag->setStringList(key, value.strings); break;
				default: break;
				}
			}

			if (!sawHeader)
			{
				if (error) *error = "empty scene archive";
				return false;
			}
			if (archive.version != kVersion)
			{
				if (error)
				{
					*error = "unsupported scene archive version "
						+ std::to_string(archive.version);
				}
				return false;
			}

			out = std::move(archive);
			return true;
		}

		bool SceneArchive::write(const std::string& path, std::string* error) const
		{
			if (path.empty())
			{
				if (error) *error = "empty scene archive path";
				return false;
			}

			const std::string text = toText();
			if (text.empty())
			{
				if (error)
				{
					*error = "scene archive contains unsupported property kind (Struct)";
				}
				return false;
			}

			// The archive writer itself keeps no backups; higher layers decide backup policy.
			std::string writeError;
			if (!ProjectPaths::writeTextAtomically(path, text, false, &writeError))
			{
				if (error) *error = writeError;
				return false;
			}
			return true;
		}

		bool SceneArchive::read(const std::string& path, SceneArchive& out, std::string* error)
		{
			std::ifstream stream(path, std::ios::binary);
			if (!stream.is_open())
			{
				if (error) *error = "cannot open scene archive: " + path;
				return false;
			}

			std::ostringstream buffer;
			buffer << stream.rdbuf();
			return fromText(buffer.str(), out, error);
		}
	}
}
