#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

#include "engine/serialization/PropertyBag.h"
#include "materials/MaterialTypes.h"

namespace GLframework
{
	class Material;
}

namespace GLengine
{
	namespace Serialization
	{
		// P2-0: MaterialType <-> field description table (design 02 sec. 6.5).
		// Only fields that map to a plain setter/getter pair are described here.
		// Texture asset references (P2-2) and the side-effecting stencil pre-setting
		// setter (Material::setPreStencilPreSettingType) are intentionally absent.
		enum class MaterialFieldKind
		{
			Bool,
			Int,
			Float,
			Vec3,
			String,
		};

		// One serializable material field: name, value kind, class default value
		// (used to skip untouched fields when capturing) and read/write thunks.
		struct MaterialField
		{
			std::string name;
			MaterialFieldKind kind{ MaterialFieldKind::Float };
			PropertyValue defaultValue{};
			std::function<PropertyValue(const GLframework::Material&)> capture;
			std::function<bool(GLframework::Material&, const PropertyValue&, std::string* error)> apply;
		};

		// Per-MaterialType schema. `supported == false` means the type has no bound
		// fields yet (P2-0: 19 of the 21 types); such materials keep the P0/P1
		// behavior of being serialized as class + name only.
		struct MaterialTypeSchema
		{
			GLframework::MaterialType type{ GLframework::MaterialType::PhongMaterial };
			std::string className;
			bool supported{ false };
			std::vector<MaterialField> fields;
		};

		class MaterialFieldRegistry
		{
		public:
			static MaterialFieldRegistry& instance();

			const MaterialTypeSchema* find(GLframework::MaterialType type) const;
			bool isSupported(GLframework::MaterialType type) const;
			const std::vector<MaterialTypeSchema>& schemas() const;

			std::size_t typeCount() const;
			std::size_t supportedTypeCount() const;
			std::size_t unsupportedTypeCount() const;
			std::size_t fieldCount(GLframework::MaterialType type) const;

			static const char* typeName(GLframework::MaterialType type);

		private:
			MaterialFieldRegistry();

			std::vector<MaterialTypeSchema> mSchemas;
		};

		// Strict apply: every key in `fields` must belong to the material type schema
		// and carry the expected value kind; unknown keys and kind mismatches fail and
		// report the offending field in `error`. Unsupported types always fail.
		bool applyFields(GLframework::Material& material, const PropertyBag& fields, std::string* error);

		// Writes every non-default bound field of `material` into `fields` in schema
		// order (ordered container, deterministic text diff). Returns false for
		// unsupported material types without touching `fields`.
		bool captureFields(const GLframework::Material& material, PropertyBag& fields);
	}
}
