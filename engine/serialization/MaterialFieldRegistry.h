#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "engine/serialization/PropertyBag.h"
#include "materials/MaterialTypes.h"

namespace GLframework
{
	class Material;
	class Texture;
}

namespace GLengine
{
	namespace Serialization
	{
		// P2-0: MaterialType <-> field description table (design 02 sec. 6.5).
		// Only fields that map to a plain setter/getter pair are described here.
		// Texture slots are a separate category (P2-2, MaterialTextureField); the
		// side-effecting stencil pre-setting setter
		// (Material::setPreStencilPreSettingType) stays out of both tables.
		enum class MaterialFieldKind
		{
			Bool,
			Int,
			Float,
			Vec3,
			String,
			// P2-2: a material slot holding a texture reference ("texture.<slot>").
			AssetRef,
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

		// P2-2: one texture slot. `slot` is the stable document key ("texture.<slot>"),
		// `defaultPath` is the texture the class constructor installs, so capturing an
		// untouched instance skips it. Read/write thunks keep the registry independent
		// of any concrete material class layout.
		struct MaterialTextureField
		{
			std::string slot;
			std::string defaultPath;
			std::function<const std::shared_ptr<GLframework::Texture>&(const GLframework::Material&)> read;
			std::function<void(GLframework::Material&, std::shared_ptr<GLframework::Texture>)> write;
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
			std::vector<MaterialTextureField> textureFields;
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
			std::size_t textureFieldCount(GLframework::MaterialType type) const;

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

		// P2-2: turns one "texture.<slot>" reference into a live texture. `reference`
		// is either an asset handle ("asset:...") or a plain repository path; the
		// resolver returns false when the handle is unknown or the file is missing.
		using MaterialTextureResolver = std::function<bool(
			const std::string& reference,
			std::shared_ptr<GLframework::Texture>* texture)>;

		struct MaterialTextureStats
		{
			int appliedRefs{ 0 };
			int missingTextures{ 0 };
		};

		// Applies every "texture.<slot>" entry of `fields` whose slot belongs to the
		// material type schema. An unresolvable reference is a downgrade, not an
		// error: the slot keeps its class default, `missingTextures` is incremented
		// and the remaining refs/param.* still apply. Unknown slots and wrong value
		// kinds fail and report the offending key in `error`.
		bool applyTextureFields(
			GLframework::Material& material,
			const PropertyBag& fields,
			const MaterialTextureResolver& resolver,
			MaterialTextureStats* stats,
			std::string* error);

		// Writes every texture slot that differs from the class default into `fields`
		// as "texture.<slot>" strings, in schema order. `toReference` maps a live
		// texture to its document reference (asset handle or path).
		bool captureTextureFields(
			const GLframework::Material& material,
			PropertyBag& fields,
			const std::function<std::string(const std::shared_ptr<GLframework::Texture>&)>& toReference);
	}
}
