#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "engine/Transform.h"

namespace GLengine
{
	namespace Serialization
	{
		// 序列化值种类。与 PropertySchema 的 UI kind 分开：这里只关心"怎么落盘"，
		// 不关心控件长什么样（设计 02 §6.2）。
		enum class PropertyKind
		{
			Bool,
			Int,
			Float,
			Vec3,
			Color3,
			String,
			Enum,
			AssetRef,
			ObjectRef,
			StringList,
			Struct
		};

		struct PropertyValue
		{
			PropertyKind kind{ PropertyKind::Float };
			bool b{ false };
			int i{ 0 };
			float f{ 0.0f };
			Vector3 v{};
			std::string s;
			std::vector<std::string> strings;
			uint64_t ref{ 0 };
		};

		// 有序属性容器：保持插入顺序，便于按 schema 顺序写出、diff 稳定。
		class PropertyBag
		{
		public:
			void setBool(const std::string& name, bool value);
			void setInt(const std::string& name, int value);
			void setFloat(const std::string& name, float value);
			void setVec3(const std::string& name, const Vector3& value);
			void setColor3(const std::string& name, const Vector3& value);
			void setString(const std::string& name, const std::string& value);
			void setEnum(const std::string& name, const std::string& value);
			void setAssetRef(const std::string& name, const std::string& value);
			void setObjectRef(const std::string& name, uint64_t value);
			void setStringList(const std::string& name, const std::vector<std::string>& value);

			bool getBool(const std::string& name, bool* out) const;
			bool getInt(const std::string& name, int* out) const;
			bool getFloat(const std::string& name, float* out) const;
			bool getVec3(const std::string& name, Vector3* out) const;
			bool getColor3(const std::string& name, Vector3* out) const;
			bool getString(const std::string& name, std::string* out) const;
			bool getEnum(const std::string& name, std::string* out) const;
			bool getAssetRef(const std::string& name, std::string* out) const;
			bool getObjectRef(const std::string& name, uint64_t* out) const;
			bool getStringList(const std::string& name, std::vector<std::string>* out) const;

			bool contains(const std::string& name) const;
			const PropertyValue* find(const std::string& name) const;
			PropertyValue* find(const std::string& name);
			bool remove(const std::string& name);
			void clear();
			bool empty() const;
			std::size_t size() const;

			const std::vector<std::pair<std::string, PropertyValue>>& entries() const;

			static const char* kindName(PropertyKind kind);
			static bool kindFromName(const std::string& text, PropertyKind* out);

		private:
			PropertyValue& upsert(const std::string& name, PropertyKind kind);

			std::vector<std::pair<std::string, PropertyValue>> mEntries;
		};
	}
}
