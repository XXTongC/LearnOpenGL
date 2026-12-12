#include "engine/serialization/PropertyBag.h"

#include <algorithm>

namespace GLengine
{
	namespace Serialization
	{
		namespace
		{
			PropertyValue makeValue(PropertyKind kind)
			{
				PropertyValue value{};
				value.kind = kind;
				return value;
			}
		}

		PropertyValue& PropertyBag::upsert(const std::string& name, PropertyKind kind)
		{
			for (auto& entry : mEntries)
			{
				if (entry.first == name)
				{
					entry.second = makeValue(kind);
					return entry.second;
				}
			}

			mEntries.emplace_back(name, makeValue(kind));
			return mEntries.back().second;
		}

		void PropertyBag::setBool(const std::string& name, bool value)
		{
			upsert(name, PropertyKind::Bool).b = value;
		}

		void PropertyBag::setInt(const std::string& name, int value)
		{
			upsert(name, PropertyKind::Int).i = value;
		}

		void PropertyBag::setFloat(const std::string& name, float value)
		{
			upsert(name, PropertyKind::Float).f = value;
		}

		void PropertyBag::setVec3(const std::string& name, const Vector3& value)
		{
			upsert(name, PropertyKind::Vec3).v = value;
		}

		void PropertyBag::setColor3(const std::string& name, const Vector3& value)
		{
			upsert(name, PropertyKind::Color3).v = value;
		}

		void PropertyBag::setString(const std::string& name, const std::string& value)
		{
			upsert(name, PropertyKind::String).s = value;
		}

		void PropertyBag::setEnum(const std::string& name, const std::string& value)
		{
			upsert(name, PropertyKind::Enum).s = value;
		}

		void PropertyBag::setAssetRef(const std::string& name, const std::string& value)
		{
			upsert(name, PropertyKind::AssetRef).s = value;
		}

		void PropertyBag::setObjectRef(const std::string& name, uint64_t value)
		{
			upsert(name, PropertyKind::ObjectRef).ref = value;
		}

		void PropertyBag::setStringList(const std::string& name, const std::vector<std::string>& value)
		{
			upsert(name, PropertyKind::StringList).strings = value;
		}

		bool PropertyBag::getBool(const std::string& name, bool* out) const
		{
			const PropertyValue* value = find(name);
			if (value == nullptr || value->kind != PropertyKind::Bool || out == nullptr)
			{
				return false;
			}

			*out = value->b;
			return true;
		}

		bool PropertyBag::getInt(const std::string& name, int* out) const
		{
			const PropertyValue* value = find(name);
			if (value == nullptr || value->kind != PropertyKind::Int || out == nullptr)
			{
				return false;
			}

			*out = value->i;
			return true;
		}

		bool PropertyBag::getFloat(const std::string& name, float* out) const
		{
			const PropertyValue* value = find(name);
			if (value == nullptr || value->kind != PropertyKind::Float || out == nullptr)
			{
				return false;
			}

			*out = value->f;
			return true;
		}

		bool PropertyBag::getVec3(const std::string& name, Vector3* out) const
		{
			const PropertyValue* value = find(name);
			if (value == nullptr || value->kind != PropertyKind::Vec3 || out == nullptr)
			{
				return false;
			}

			*out = value->v;
			return true;
		}

		bool PropertyBag::getColor3(const std::string& name, Vector3* out) const
		{
			const PropertyValue* value = find(name);
			if (value == nullptr || value->kind != PropertyKind::Color3 || out == nullptr)
			{
				return false;
			}

			*out = value->v;
			return true;
		}

		bool PropertyBag::getString(const std::string& name, std::string* out) const
		{
			const PropertyValue* value = find(name);
			if (value == nullptr || value->kind != PropertyKind::String || out == nullptr)
			{
				return false;
			}

			*out = value->s;
			return true;
		}

		bool PropertyBag::getEnum(const std::string& name, std::string* out) const
		{
			const PropertyValue* value = find(name);
			if (value == nullptr || value->kind != PropertyKind::Enum || out == nullptr)
			{
				return false;
			}

			*out = value->s;
			return true;
		}

		bool PropertyBag::getAssetRef(const std::string& name, std::string* out) const
		{
			const PropertyValue* value = find(name);
			if (value == nullptr || value->kind != PropertyKind::AssetRef || out == nullptr)
			{
				return false;
			}

			*out = value->s;
			return true;
		}

		bool PropertyBag::getObjectRef(const std::string& name, uint64_t* out) const
		{
			const PropertyValue* value = find(name);
			if (value == nullptr || value->kind != PropertyKind::ObjectRef || out == nullptr)
			{
				return false;
			}

			*out = value->ref;
			return true;
		}

		bool PropertyBag::getStringList(const std::string& name, std::vector<std::string>* out) const
		{
			const PropertyValue* value = find(name);
			if (value == nullptr || value->kind != PropertyKind::StringList || out == nullptr)
			{
				return false;
			}

			*out = value->strings;
			return true;
		}

		bool PropertyBag::contains(const std::string& name) const
		{
			return find(name) != nullptr;
		}

		const PropertyValue* PropertyBag::find(const std::string& name) const
		{
			for (const auto& entry : mEntries)
			{
				if (entry.first == name)
				{
					return &entry.second;
				}
			}

			return nullptr;
		}

		PropertyValue* PropertyBag::find(const std::string& name)
		{
			for (auto& entry : mEntries)
			{
				if (entry.first == name)
				{
					return &entry.second;
				}
			}

			return nullptr;
		}

		bool PropertyBag::remove(const std::string& name)
		{
			const auto it = std::find_if(
				mEntries.begin(),
				mEntries.end(),
				[&name](const std::pair<std::string, PropertyValue>& entry) { return entry.first == name; });
			if (it == mEntries.end())
			{
				return false;
			}

			mEntries.erase(it);
			return true;
		}

		void PropertyBag::clear()
		{
			mEntries.clear();
		}

		bool PropertyBag::empty() const
		{
			return mEntries.empty();
		}

		std::size_t PropertyBag::size() const
		{
			return mEntries.size();
		}

		const std::vector<std::pair<std::string, PropertyValue>>& PropertyBag::entries() const
		{
			return mEntries;
		}

		const char* PropertyBag::kindName(PropertyKind kind)
		{
			switch (kind)
			{
			case PropertyKind::Bool: return "bool";
			case PropertyKind::Int: return "int";
			case PropertyKind::Float: return "float";
			case PropertyKind::Vec3: return "vec3";
			case PropertyKind::Color3: return "color3";
			case PropertyKind::String: return "string";
			case PropertyKind::Enum: return "enum";
			case PropertyKind::AssetRef: return "assetRef";
			case PropertyKind::ObjectRef: return "objectRef";
			case PropertyKind::StringList: return "stringList";
			case PropertyKind::Struct: return "struct";
			}

			return "unknown";
		}

		bool PropertyBag::kindFromName(const std::string& text, PropertyKind* out)
		{
			if (out == nullptr)
			{
				return false;
			}

			static const PropertyKind kinds[] = {
				PropertyKind::Bool,
				PropertyKind::Int,
				PropertyKind::Float,
				PropertyKind::Vec3,
				PropertyKind::Color3,
				PropertyKind::String,
				PropertyKind::Enum,
				PropertyKind::AssetRef,
				PropertyKind::ObjectRef,
				PropertyKind::StringList,
				PropertyKind::Struct
			};

			for (const PropertyKind kind : kinds)
			{
				if (text == kindName(kind))
				{
					*out = kind;
					return true;
				}
			}

			return false;
		}
	}
}
