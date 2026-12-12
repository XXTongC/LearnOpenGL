#include "engine/serialization/SceneClassRegistry.h"

#include <algorithm>
#include <unordered_set>

#include "engine/Actor.h"
#include "engine/ActorAdapters.h"
#include "engine/Level.h"
#include "engine/SceneComponent.h"
#include "framework/object.h"
#include "light/light.h"
#include "mesh/mesh.h"

namespace GLengine
{
	namespace Serialization
	{
		namespace
		{
			template <typename T>
			std::shared_ptr<void> aliasActor(T& actor)
			{
				return std::shared_ptr<void>(static_cast<void*>(&actor), [](void*) {});
			}

			template <typename T>
			bool matchesActor(const void* object)
			{
				return dynamic_cast<const T*>(static_cast<const Actor*>(object)) != nullptr;
			}

			template <typename T>
			bool matchesComponent(const void* object)
			{
				return dynamic_cast<const T*>(static_cast<const SceneComponent*>(object)) != nullptr;
			}
		}

		TypeRegistry& TypeRegistry::instance()
		{
			static TypeRegistry registry;
			return registry;
		}

		bool TypeRegistry::registerClass(ClassSchema schema, std::string* error)
		{
			if (schema.name.empty())
			{
				if (error != nullptr)
				{
					*error = "class name is empty";
				}
				return false;
			}

			for (const ClassSchema& existing : mClasses)
			{
				if (existing.name == schema.name)
				{
					if (error != nullptr)
					{
						*error = "class " + schema.name + " already registered";
					}
					return false;
				}
			}

			mClasses.push_back(std::move(schema));
			return true;
		}

		const ClassSchema* TypeRegistry::find(const std::string& name) const
		{
			for (const ClassSchema& schema : mClasses)
			{
				if (schema.name == name)
				{
					return &schema;
				}
			}

			return nullptr;
		}

		bool TypeRegistry::contains(const std::string& name) const
		{
			return find(name) != nullptr;
		}

		void TypeRegistry::collectProperties(
			const std::string& className,
			std::vector<const PropertyBinding*>& out) const
		{
			out.clear();

			std::vector<const ClassSchema*> chain;
			const ClassSchema* schema = find(className);
			std::size_t guard = 0;
			while (schema != nullptr && guard < 32)
			{
				chain.push_back(schema);
				schema = schema->base.empty() ? nullptr : find(schema->base);
				++guard;
			}

			for (auto it = chain.rbegin(); it != chain.rend(); ++it)
			{
				for (const PropertyBinding& binding : (*it)->properties)
				{
					out.push_back(&binding);
				}
			}
		}

		std::vector<std::string> TypeRegistry::classNames() const
		{
			std::vector<std::string> names;
			names.reserve(mClasses.size());
			for (const ClassSchema& schema : mClasses)
			{
				names.push_back(schema.name);
			}
			return names;
		}

		std::shared_ptr<void> TypeRegistry::create(const std::string& name, ObjectContext& context) const
		{
			const ClassSchema* schema = find(name);
			if (schema == nullptr || !schema->factory)
			{
				return {};
			}

			return schema->factory(context);
		}

		std::string TypeRegistry::typeNameOf(const void* object, ObjectFamily family) const
		{
			if (object == nullptr)
			{
				return {};
			}

			for (auto it = mClasses.rbegin(); it != mClasses.rend(); ++it)
			{
				if (it->family != family || !it->matches)
				{
					continue;
				}

				if (it->matches(object))
				{
					return it->name;
				}
			}

			return {};
		}

		bool TypeRegistry::isA(const void* object, const std::string& className) const
		{
			const ClassSchema* schema = find(className);
			if (schema == nullptr || !schema->matches) 
			{
				return false;
			}

			return schema->matches(object);
		}

		Actor* TypeRegistry::spawnActor(
			Level& level,
			const std::string& className,
			const std::string& name,
			bool* known) const
		{
			if (known != nullptr)
			{
				*known = contains(className);
			}

			ObjectContext context{};
			context.level = &level;
			context.name = name;

			std::shared_ptr<void> created = create(className, context);
			if (!created)
			{
				return nullptr;
			}

			return static_cast<Actor*>(created.get());
		}

		SceneComponent* TypeRegistry::createComponent(
			Actor& actor,
			const std::string& className,
			const std::string& name,
			bool* known) const
		{
			if (known != nullptr)
			{
				*known = contains(className);
			}

			ObjectContext context{};
			context.actor = &actor;
			context.name = name;

			std::shared_ptr<void> created = create(className, context);
			if (!created)
			{
				return nullptr;
			}

			return static_cast<SceneComponent*>(created.get());
		}

		void registerBuiltinSceneClasses()
		{
			TypeRegistry& registry = TypeRegistry::instance();
			std::string error;

			// --- Actor 族：先基类后派生，反查时按注册逆序取最近派生类 ---
			{
				ClassSchema schema;
				schema.name = "Actor";
				schema.family = ObjectFamily::Actor;
				schema.factory = [](ObjectContext& context) -> std::shared_ptr<void> {
					if (context.level == nullptr) return {};
					return aliasActor(context.level->spawnActor<Actor>(context.name));
				};
				schema.matches = matchesActor<Actor>;
				registry.registerClass(std::move(schema), &error);
			}
			{
				ClassSchema schema;
				schema.name = "MeshActor";
				schema.base = "Actor";
				schema.family = ObjectFamily::Actor;
				schema.factory = [](ObjectContext& context) -> std::shared_ptr<void> {
					if (context.level == nullptr) return {};
					return aliasActor(context.level->spawnActor<MeshActor>(std::shared_ptr<GLframework::Mesh>{}, context.name));
				};
				schema.matches = matchesActor<MeshActor>;
				registry.registerClass(std::move(schema), &error);
			}
			{
				ClassSchema schema;
				schema.name = "LightActor";
				schema.base = "Actor";
				schema.family = ObjectFamily::Actor;
				schema.factory = [](ObjectContext& context) -> std::shared_ptr<void> {
					if (context.level == nullptr) return {};
					return aliasActor(context.level->spawnActor<LightActor>(std::shared_ptr<GLframework::Light>{}, context.name));
				};
				schema.matches = matchesActor<LightActor>;
				registry.registerClass(std::move(schema), &error);
			}
			{
				ClassSchema schema;
				schema.name = "CameraActor";
				schema.base = "Actor";
				schema.family = ObjectFamily::Actor;
				schema.factory = [](ObjectContext& context) -> std::shared_ptr<void> {
					if (context.level == nullptr) return {};
					return aliasActor(context.level->spawnActor<CameraActor>(nullptr, context.name));
				};
				schema.matches = matchesActor<CameraActor>;
				registry.registerClass(std::move(schema), &error);
			}
			{
				ClassSchema schema;
				schema.name = "LegacyObjectActor";
				schema.base = "Actor";
				schema.family = ObjectFamily::Actor;
				schema.factory = [](ObjectContext& context) -> std::shared_ptr<void> {
					if (context.level == nullptr) return {};
					return aliasActor(context.level->spawnActor<LegacyObjectActor>(
						std::shared_ptr<GLframework::Object>{}, context.name));
				};
				schema.matches = matchesActor<LegacyObjectActor>;
				registry.registerClass(std::move(schema), &error);
			}

			// --- 组件族 ---
			{
				ClassSchema schema;
				schema.name = "SceneComponent";
				schema.family = ObjectFamily::Component;
				schema.factory = [](ObjectContext& context) -> std::shared_ptr<void> {
					if (context.actor == nullptr) return {};
					SceneComponent& component = context.actor->createComponent<SceneComponent>(context.name);
					return std::shared_ptr<void>(static_cast<void*>(&component), [](void*) {});
				};
				schema.matches = matchesComponent<SceneComponent>;
				registry.registerClass(std::move(schema), &error);
			}
			{
				ClassSchema schema;
				schema.name = "MeshComponent";
				schema.base = "SceneComponent";
				schema.family = ObjectFamily::Component;
				schema.factory = [](ObjectContext& context) -> std::shared_ptr<void> {
					if (context.actor == nullptr) return {};
					MeshComponent& component = context.actor->createComponent<MeshComponent>(
						std::shared_ptr<GLframework::Mesh>{}, context.name);
					return std::shared_ptr<void>(static_cast<void*>(&component), [](void*) {});
				};
				schema.matches = matchesComponent<MeshComponent>;
				registry.registerClass(std::move(schema), &error);
			}
			{
				ClassSchema schema;
				schema.name = "LightComponent";
				schema.base = "SceneComponent";
				schema.family = ObjectFamily::Component;
				schema.factory = [](ObjectContext& context) -> std::shared_ptr<void> {
					if (context.actor == nullptr) return {};
					LightComponent& component = context.actor->createComponent<LightComponent>(
						std::shared_ptr<GLframework::Light>{}, context.name);
					return std::shared_ptr<void>(static_cast<void*>(&component), [](void*) {});
				};
				schema.matches = matchesComponent<LightComponent>;
				registry.registerClass(std::move(schema), &error);
			}
			{
				ClassSchema schema;
				schema.name = "CameraComponent";
				schema.base = "SceneComponent";
				schema.family = ObjectFamily::Component;
				schema.factory = [](ObjectContext& context) -> std::shared_ptr<void> {
					if (context.actor == nullptr) return {};
					CameraComponent& component = context.actor->createComponent<CameraComponent>(
						nullptr, context.name);
					return std::shared_ptr<void>(static_cast<void*>(&component), [](void*) {});
				};
				schema.matches = matchesComponent<CameraComponent>;
				registry.registerClass(std::move(schema), &error);
			}
			{
				ClassSchema schema;
				schema.name = "LegacyObjectComponent";
				schema.base = "SceneComponent";
				schema.family = ObjectFamily::Component;
				schema.factory = [](ObjectContext& context) -> std::shared_ptr<void> {
					if (context.actor == nullptr) return {};
					LegacyObjectComponent& component = context.actor->createComponent<LegacyObjectComponent>(
						std::shared_ptr<GLframework::Object>{}, context.name);
					return std::shared_ptr<void>(static_cast<void*>(&component), [](void*) {});
				};
				schema.matches = matchesComponent<LegacyObjectComponent>;
				registry.registerClass(std::move(schema), &error);
			}
		}
	}
}
