#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "engine/serialization/PropertyBag.h"

namespace GLengine
{
	class Actor;
	class Level;
	class SceneComponent;
}

namespace GLengine
{
	namespace Serialization
	{
		// 注册对象在引擎里的"生命方式"：Actor 由 Level 拥有，Component 由 Actor 拥有。
		enum class ObjectFamily
		{
			Actor,
			Component,
			Other
		};

		// 创建上下文：相当于 UE 的 Outer，决定新对象挂到哪。
		struct ObjectContext
		{
			Level* level{ nullptr };
			Actor* actor{ nullptr };
			std::string name;
		};

		// 单个属性的存取通道；save/load 为空表示该属性只登记不参与序列化。
		struct PropertyBinding
		{
			std::string name;
			PropertyKind kind{ PropertyKind::Float };
			bool transient{ false };
			std::function<void(const void*, PropertyBag&)> save;
			std::function<bool(void*, const PropertyBag&, std::string*)> load;
		};

		// 一个可序列化类：名字、基类、工厂、运行期类型判定、本类新增属性。
		struct ClassSchema
		{
			std::string name;
			std::string base;
			ObjectFamily family{ ObjectFamily::Other };
			uint32_t version{ 1 };
			std::function<std::shared_ptr<void>(ObjectContext&)> factory;
			std::function<bool(const void*)> matches;
			std::vector<PropertyBinding> properties;
		};

		class TypeRegistry
		{
		public:
			static TypeRegistry& instance();

			bool registerClass(ClassSchema schema, std::string* error);
			const ClassSchema* find(const std::string& name) const;
			bool contains(const std::string& name) const;

			// 沿 base 链从根到叶子汇总（本类属性在后）。
			void collectProperties(const std::string& className, std::vector<const PropertyBinding*>& out) const;
			std::vector<std::string> classNames() const;

			std::shared_ptr<void> create(const std::string& name, ObjectContext& context) const;

			// 运行期反查类名；未命中返回空串。family 限定只在同一族里匹配，避免跨类型 dynamic_cast。
			std::string typeNameOf(const void* object, ObjectFamily family) const;
			bool isA(const void* object, const std::string& className) const;

			// ScenePackage 等调用方的便捷入口；unknown 输出参数区分"未知类"与"创建失败"。
			Actor* spawnActor(Level& level, const std::string& className, const std::string& name, bool* known) const;
			SceneComponent* createComponent(Actor& actor, const std::string& className, const std::string& name, bool* known) const;

		private:
			TypeRegistry() = default;

			std::vector<ClassSchema> mClasses;
		};

		// 注册内建 Actor / 组件类；重复调用安全。
		void registerBuiltinSceneClasses();
	}
}
