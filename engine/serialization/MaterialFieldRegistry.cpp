#include "engine/serialization/MaterialFieldRegistry.h"

#include <array>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "framework/texture.h"
#include "materials/material.h"
#include "materials/pbrMaterial/PBRMaterial.h"
#include "materials/phongMaterial.h"

namespace GLengine
{
	namespace Serialization
	{
		namespace
		{
			using GLframework::Material;
			using GLframework::MaterialType;
			using GLframework::PBRMaterial;
			using GLframework::PhongMaterial;
			using GLframework::Texture;

			// ------------------------------------------------------------------
			// PropertyValue construction helpers
			// ------------------------------------------------------------------
			PropertyValue makeBool(bool value)
			{
				PropertyValue result;
				result.kind = PropertyKind::Bool;
				result.b = value;
				return result;
			}

			PropertyValue makeInt(int value)
			{
				PropertyValue result;
				result.kind = PropertyKind::Int;
				result.i = value;
				return result;
			}

			PropertyValue makeFloat(float value)
			{
				PropertyValue result;
				result.kind = PropertyKind::Float;
				result.f = value;
				return result;
			}

			PropertyValue makeVec3(float x, float y, float z)
			{
				PropertyValue result;
				result.kind = PropertyKind::Vec3;
				result.v.x = x;
				result.v.y = y;
				result.v.z = z;
				return result;
			}

			PropertyValue makeString(const std::string& value)
			{
				PropertyValue result;
				result.kind = PropertyKind::String;
				result.s = value;
				return result;
			}

			bool valuesEqual(const PropertyValue& left, const PropertyValue& right)
			{
				if (left.kind != right.kind)
				{
					return false;
				}

				switch (left.kind)
				{
				case PropertyKind::Bool:
					return left.b == right.b;
				case PropertyKind::Int:
					return left.i == right.i;
				case PropertyKind::Float:
					return left.f == right.f;
				case PropertyKind::Vec3:
					return left.v.x == right.v.x && left.v.y == right.v.y && left.v.z == right.v.z;
				case PropertyKind::String:
					return left.s == right.s;
				default:
					return false;
				}
			}

			// ------------------------------------------------------------------
			// Field factories for the five supported value kinds
			// ------------------------------------------------------------------
			MaterialField makeBoolField(
				const char* name,
				bool defaultValue,
				std::function<bool(const Material&)> read,
				std::function<void(Material&, bool)> write)
			{
				MaterialField field;
				field.name = name;
				field.kind = MaterialFieldKind::Bool;
				field.defaultValue = makeBool(defaultValue);
				field.capture = [read](const Material& material) { return makeBool(read(material)); };
				field.apply = [write, fieldName = field.name](Material& material, const PropertyValue& value, std::string* error)
				{
					if (value.kind != PropertyKind::Bool)
					{
						if (error != nullptr)
						{
							*error = "material field '" + fieldName + "' expects bool";
						}
						return false;
					}

					write(material, value.b);
					return true;
				};
				return field;
			}

			MaterialField makeIntField(
				const char* name,
				int defaultValue,
				std::function<int(const Material&)> read,
				std::function<void(Material&, int)> write)
			{
				MaterialField field;
				field.name = name;
				field.kind = MaterialFieldKind::Int;
				field.defaultValue = makeInt(defaultValue);
				field.capture = [read](const Material& material) { return makeInt(read(material)); };
				field.apply = [write, fieldName = field.name](Material& material, const PropertyValue& value, std::string* error)
				{
					if (value.kind != PropertyKind::Int)
					{
						if (error != nullptr)
						{
							*error = "material field '" + fieldName + "' expects int";
						}
						return false;
					}

					write(material, value.i);
					return true;
				};
				return field;
			}

			MaterialField makeFloatField(
				const char* name,
				float defaultValue,
				std::function<float(const Material&)> read,
				std::function<void(Material&, float)> write)
			{
				MaterialField field;
				field.name = name;
				field.kind = MaterialFieldKind::Float;
				field.defaultValue = makeFloat(defaultValue);
				field.capture = [read](const Material& material) { return makeFloat(read(material)); };
				field.apply = [write, fieldName = field.name](Material& material, const PropertyValue& value, std::string* error)
				{
					if (value.kind != PropertyKind::Float)
					{
						if (error != nullptr)
						{
							*error = "material field '" + fieldName + "' expects float";
						}
						return false;
					}

					write(material, value.f);
					return true;
				};
				return field;
			}

			MaterialField makeVec3Field(
				const char* name,
				const Vector3& defaultValue,
				std::function<Vector3(const Material&)> read,
				std::function<void(Material&, const Vector3&)> write)
			{
				MaterialField field;
				field.name = name;
				field.kind = MaterialFieldKind::Vec3;
				field.defaultValue = makeVec3(defaultValue.x, defaultValue.y, defaultValue.z);
				field.capture = [read](const Material& material)
				{
					const Vector3 value = read(material);
					return makeVec3(value.x, value.y, value.z);
				};
				field.apply = [write, fieldName = field.name](Material& material, const PropertyValue& value, std::string* error)
				{
					if (value.kind != PropertyKind::Vec3)
					{
						if (error != nullptr)
						{
							*error = "material field '" + fieldName + "' expects vec3";
						}
						return false;
					}

					write(material, value.v);
					return true;
				};
				return field;
			}

			MaterialField makeStringField(
				const char* name,
				const std::string& defaultValue,
				std::function<std::string(const Material&)> read,
				std::function<void(Material&, const std::string&)> write)
			{
				MaterialField field;
				field.name = name;
				field.kind = MaterialFieldKind::String;
				field.defaultValue = makeString(defaultValue);
				field.capture = [read](const Material& material) { return makeString(read(material)); };
				field.apply = [write, fieldName = field.name](Material& material, const PropertyValue& value, std::string* error)
				{
					if (value.kind != PropertyKind::String)
					{
						if (error != nullptr)
						{
							*error = "material field '" + fieldName + "' expects string";
						}
						return false;
					}

					write(material, value.s);
					return true;
				};
				return field;
			}

			// ------------------------------------------------------------------
			// Base Material fields (single source of truth: materials/material.h)
			// ------------------------------------------------------------------
			MaterialField baseBool(
				const char* name,
				bool defaultValue,
				bool (Material::*getter)() const,
				void (Material::*setter)(bool))
			{
				return makeBoolField(
					name,
					defaultValue,
					[getter](const Material& material) { return (material.*getter)(); },
					[setter](Material& material, bool value) { (material.*setter)(value); });
			}

			MaterialField baseFloat(
				const char* name,
				float defaultValue,
				float (Material::*getter)() const,
				void (Material::*setter)(float))
			{
				return makeFloatField(
					name,
					defaultValue,
					[getter](const Material& material) { return (material.*getter)(); },
					[setter](Material& material, float value) { (material.*setter)(value); });
			}

			MaterialField baseUInt(
				const char* name,
				unsigned int defaultValue,
				unsigned int (Material::*getter)() const,
				void (Material::*setter)(unsigned int))
			{
				return makeIntField(
					name,
					static_cast<int>(defaultValue),
					[getter](const Material& material) { return static_cast<int>((material.*getter)()); },
					[setter](Material& material, int value) { (material.*setter)(static_cast<unsigned int>(value)); });
			}

			MaterialField baseEnum(
				const char* name,
				unsigned int defaultValue,
				GLenum (Material::*getter)() const,
				void (Material::*setter)(GLenum))
			{
				return makeIntField(
					name,
					static_cast<int>(defaultValue),
					[getter](const Material& material) { return static_cast<int>((material.*getter)()); },
					[setter](Material& material, int value) { (material.*setter)(static_cast<GLenum>(value)); });
			}

			// The 23 base fields listed by design 02 sec. 6.5. Stencil pre-setting is
			// excluded because Material::setPreStencilPreSettingType rewrites several
			// stencil fields at once (not a plain field setter).
			std::vector<MaterialField> baseMaterialFields()
			{
				std::vector<MaterialField> fields;
				fields.reserve(23);

				fields.push_back(makeStringField(
					"name",
					std::string(),
					[](const Material& material) { return material.getName(); },
					[](Material& material, const std::string& value) { material.setName(value); }));

				fields.push_back(baseBool("depthTest", true, &Material::getDepthTest, &Material::setDepthTest));
				fields.push_back(baseBool("depthWrite", true, &Material::getDepthWrite, &Material::setDepthWrite));
				fields.push_back(baseEnum("depthFunc", GL_LEQUAL, &Material::getDepthFunc, &Material::setDepthFunc));

				fields.push_back(baseBool(
					"polygonOffsetState", false, &Material::getPolygonOffsetState, &Material::setPolygonOffsetState));
				fields.push_back(baseUInt(
					"polygonOffsetType",
					static_cast<unsigned int>(GL_POLYGON_OFFSET_FILL),
					&Material::getPolygonOffsetType,
					&Material::setPolygonOffsetType));
				fields.push_back(baseFloat("polygonOffsetFactor", 0.0f, &Material::getFactor, &Material::setFactor));
				fields.push_back(baseFloat("polygonOffsetUnit", 0.0f, &Material::getUnit, &Material::setUnit));

				fields.push_back(baseBool("stencilState", false, &Material::getStencilState, &Material::setStencilState));
				fields.push_back(baseUInt(
					"stencilSFail",
					static_cast<unsigned int>(GL_KEEP),
					&Material::getSFail,
					&Material::setSFail));
				fields.push_back(baseUInt(
					"stencilZFail",
					static_cast<unsigned int>(GL_KEEP),
					&Material::getZFail,
					&Material::setZFail));
				fields.push_back(baseUInt(
					"stencilZPass",
					static_cast<unsigned int>(GL_KEEP),
					&Material::getZPass,
					&Material::setZPass));
				fields.push_back(baseUInt("stencilMask", 0xffu, &Material::getStencilMask, &Material::setStencilMask));
				fields.push_back(baseUInt(
					"stencilFunc",
					static_cast<unsigned int>(GL_ALWAYS),
					&Material::getStencilFunc,
					&Material::setStencilFunc));
				fields.push_back(baseUInt("stencilRef", 0u, &Material::getStencilRef, &Material::setStencilRef));
				fields.push_back(baseUInt(
					"stencilFuncMask", 0xffu, &Material::getStencilFuncMask, &Material::setStencilFuncMask));

				fields.push_back(baseBool(
					"colorBlendState", false, &Material::getColorBlendState, &Material::setColorBlendState));
				fields.push_back(baseUInt(
					"blendSFactor",
					static_cast<unsigned int>(GL_SRC_ALPHA),
					&Material::getSFactor,
					&Material::setSFactor));
				fields.push_back(baseUInt(
					"blendDFactor",
					static_cast<unsigned int>(GL_ONE_MINUS_SRC_ALPHA),
					&Material::getDFactor,
					&Material::setDFactor));
				fields.push_back(baseFloat("opacity", 1.0f, &Material::getOpacity, &Material::setOpacity));

				fields.push_back(baseBool(
					"faceCullingState", false, &Material::getFaceCullingState, &Material::setFaceCullingState));
				fields.push_back(baseUInt(
					"frontFace",
					static_cast<unsigned int>(GL_CCW),
					&Material::getFrontFace,
					&Material::setFrontFace));
				fields.push_back(baseUInt(
					"cullFace",
					static_cast<unsigned int>(GL_BACK),
					&Material::getCullFace,
					&Material::setCullFace));

				return fields;
			}

			// ------------------------------------------------------------------
			// PBRMaterial value fields. Getters only exist through the grouped
			// runtime-state accessors, so each helper round-trips the whole input
			// struct to keep the single setter path (setSurface/setAlphaMask/...).
			// ------------------------------------------------------------------
			GLframework::PBRSurfaceInput readPbrSurface(const PBRMaterial& material)
			{
				const GLframework::PBRSurfaceRuntimeState state = material.surfaceState();
				GLframework::PBRSurfaceInput input;
				input.albedo = state.albedo;
				input.emissiveColor = state.emissiveColor;
				input.metallic = state.metallic;
				input.roughness = state.roughness;
				input.ao = state.ao;
				input.emissiveIntensity = state.emissiveIntensity;
				return input;
			}

			GLframework::PBRAlphaMaskInput readPbrAlphaMask(const PBRMaterial& material)
			{
				const GLframework::PBRAlphaMaskRuntimeState state = material.alphaMaskState();
				GLframework::PBRAlphaMaskInput input;
				input.useAlphaMask = state.useAlphaMask;
				input.alphaCutoff = state.alphaCutoff;
				return input;
			}

			GLframework::PBRTextureChannelInput readPbrChannels(const PBRMaterial& material)
			{
				const GLframework::PBRTextureChannelRuntimeState state = material.textureChannelState();
				GLframework::PBRTextureChannelInput input;
				input.metallicMapChannel = state.metallicMapChannel;
				input.roughnessMapChannel = state.roughnessMapChannel;
				input.aoMapChannel = state.aoMapChannel;
				return input;
			}

			GLframework::PBRIblInput readPbrIbl(const PBRMaterial& material)
			{
				const GLframework::PBRIblRuntimeState state = material.iblState();
				GLframework::PBRIblInput input;
				input.useIbl = state.useIbl;
				input.diffuseStrength = state.diffuseStrength;
				input.specularStrength = state.specularStrength;
				return input;
			}

			MaterialField pbrSurfaceVec3(
				const char* name,
				glm::vec3 GLframework::PBRSurfaceInput::* member,
				glm::vec3 defaultValue)
			{
				const Vector3 defaultVector{ defaultValue.x, defaultValue.y, defaultValue.z };
				return makeVec3Field(
					name,
					defaultVector,
					[member, defaultVector](const Material& material)
					{
						const PBRMaterial* pbr = dynamic_cast<const PBRMaterial*>(&material);
						if (pbr == nullptr)
						{
							return defaultVector;
						}
						const glm::vec3 value = readPbrSurface(*pbr).*member;
						return Vector3{ value.x, value.y, value.z };
					},
					[member](Material& material, const Vector3& value)
					{
						PBRMaterial* pbr = dynamic_cast<PBRMaterial*>(&material);
						if (pbr == nullptr)
						{
							return;
						}
						GLframework::PBRSurfaceInput input = readPbrSurface(*pbr);
						input.*member = glm::vec3(value.x, value.y, value.z);
						pbr->setSurface(input);
					});
			}

			MaterialField pbrSurfaceFloat(
				const char* name,
				float GLframework::PBRSurfaceInput::* member,
				float defaultValue)
			{
				return makeFloatField(
					name,
					defaultValue,
					[member, defaultValue](const Material& material)
					{
						const PBRMaterial* pbr = dynamic_cast<const PBRMaterial*>(&material);
						if (pbr == nullptr)
						{
							return defaultValue;
						}
						return readPbrSurface(*pbr).*member;
					},
					[member](Material& material, float value)
					{
						PBRMaterial* pbr = dynamic_cast<PBRMaterial*>(&material);
						if (pbr == nullptr)
						{
							return;
						}
						GLframework::PBRSurfaceInput input = readPbrSurface(*pbr);
						input.*member = value;
						pbr->setSurface(input);
					});
			}

			MaterialField pbrChannelInt(
				const char* name,
				int GLframework::PBRTextureChannelInput::* member,
				int defaultValue)
			{
				return makeIntField(
					name,
					defaultValue,
					[member, defaultValue](const Material& material)
					{
						const PBRMaterial* pbr = dynamic_cast<const PBRMaterial*>(&material);
						if (pbr == nullptr)
						{
							return defaultValue;
						}
						return readPbrChannels(*pbr).*member;
					},
					[member](Material& material, int value)
					{
						PBRMaterial* pbr = dynamic_cast<PBRMaterial*>(&material);
						if (pbr == nullptr)
						{
							return;
						}
						GLframework::PBRTextureChannelInput input = readPbrChannels(*pbr);
						input.*member = value;
						pbr->setTextureChannels(input);
					});
			}

			MaterialField pbrAlphaBool(
				const char* name,
				bool GLframework::PBRAlphaMaskInput::* member,
				bool defaultValue)
			{
				return makeBoolField(
					name,
					defaultValue,
					[member, defaultValue](const Material& material)
					{
						const PBRMaterial* pbr = dynamic_cast<const PBRMaterial*>(&material);
						if (pbr == nullptr)
						{
							return defaultValue;
						}
						return readPbrAlphaMask(*pbr).*member;
					},
					[member](Material& material, bool value)
					{
						PBRMaterial* pbr = dynamic_cast<PBRMaterial*>(&material);
						if (pbr == nullptr)
						{
							return;
						}
						GLframework::PBRAlphaMaskInput input = readPbrAlphaMask(*pbr);
						input.*member = value;
						pbr->setAlphaMask(input);
					});
			}

			MaterialField pbrAlphaFloat(
				const char* name,
				float GLframework::PBRAlphaMaskInput::* member,
				float defaultValue)
			{
				return makeFloatField(
					name,
					defaultValue,
					[member, defaultValue](const Material& material)
					{
						const PBRMaterial* pbr = dynamic_cast<const PBRMaterial*>(&material);
						if (pbr == nullptr)
						{
							return defaultValue;
						}
						return readPbrAlphaMask(*pbr).*member;
					},
					[member](Material& material, float value)
					{
						PBRMaterial* pbr = dynamic_cast<PBRMaterial*>(&material);
						if (pbr == nullptr)
						{
							return;
						}
						GLframework::PBRAlphaMaskInput input = readPbrAlphaMask(*pbr);
						input.*member = value;
						pbr->setAlphaMask(input);
					});
			}

			MaterialField pbrIblBool(
				const char* name,
				bool GLframework::PBRIblInput::* member,
				bool defaultValue)
			{
				return makeBoolField(
					name,
					defaultValue,
					[member, defaultValue](const Material& material)
					{
						const PBRMaterial* pbr = dynamic_cast<const PBRMaterial*>(&material);
						if (pbr == nullptr)
						{
							return defaultValue;
						}
						return readPbrIbl(*pbr).*member;
					},
					[member](Material& material, bool value)
					{
						PBRMaterial* pbr = dynamic_cast<PBRMaterial*>(&material);
						if (pbr == nullptr)
						{
							return;
						}
						GLframework::PBRIblInput input = readPbrIbl(*pbr);
						input.*member = value;
						pbr->setIbl(input);
					});
			}

			MaterialField pbrIblFloat(
				const char* name,
				float GLframework::PBRIblInput::* member,
				float defaultValue)
			{
				return makeFloatField(
					name,
					defaultValue,
					[member, defaultValue](const Material& material)
					{
						const PBRMaterial* pbr = dynamic_cast<const PBRMaterial*>(&material);
						if (pbr == nullptr)
						{
							return defaultValue;
						}
						return readPbrIbl(*pbr).*member;
					},
					[member](Material& material, float value)
					{
						PBRMaterial* pbr = dynamic_cast<PBRMaterial*>(&material);
						if (pbr == nullptr)
						{
							return;
						}
						GLframework::PBRIblInput input = readPbrIbl(*pbr);
						input.*member = value;
						pbr->setIbl(input);
					});
			}

			std::vector<MaterialField> pbrMaterialFields()
			{
				std::vector<MaterialField> fields;
				fields.reserve(14);
				fields.push_back(pbrSurfaceVec3("albedo", &GLframework::PBRSurfaceInput::albedo, glm::vec3(1.0f, 1.0f, 1.0f)));
				fields.push_back(pbrSurfaceVec3(
					"emissiveColor", &GLframework::PBRSurfaceInput::emissiveColor, glm::vec3(0.0f, 0.0f, 0.0f)));
				fields.push_back(pbrSurfaceFloat("metallic", &GLframework::PBRSurfaceInput::metallic, 0.0f));
				fields.push_back(pbrSurfaceFloat("roughness", &GLframework::PBRSurfaceInput::roughness, 0.5f));
				fields.push_back(pbrSurfaceFloat("ao", &GLframework::PBRSurfaceInput::ao, 1.0f));
				fields.push_back(pbrSurfaceFloat(
					"emissiveIntensity", &GLframework::PBRSurfaceInput::emissiveIntensity, 0.0f));
				fields.push_back(pbrChannelInt(
					"metallicMapChannel", &GLframework::PBRTextureChannelInput::metallicMapChannel, 0));
				fields.push_back(pbrChannelInt(
					"roughnessMapChannel", &GLframework::PBRTextureChannelInput::roughnessMapChannel, 0));
				fields.push_back(pbrChannelInt("aoMapChannel", &GLframework::PBRTextureChannelInput::aoMapChannel, 0));
				fields.push_back(pbrAlphaBool(
					"useAlphaMask", &GLframework::PBRAlphaMaskInput::useAlphaMask, false));
				fields.push_back(pbrAlphaFloat("alphaCutoff", &GLframework::PBRAlphaMaskInput::alphaCutoff, 0.5f));
				fields.push_back(pbrIblBool("useIbl", &GLframework::PBRIblInput::useIbl, false));
				fields.push_back(pbrIblFloat("iblDiffuseStrength", &GLframework::PBRIblInput::diffuseStrength, 1.0f));
				fields.push_back(pbrIblFloat(
					"iblSpecularStrength", &GLframework::PBRIblInput::specularStrength, 1.0f));
				return fields;
			}

			// ------------------------------------------------------------------
			// P2-2: texture slots. Each slot is read through the material's grouped
			// runtime state (PBR getTextureSlots / Phong surfaceState) and written
			// through the class setter, exactly like the value fields above.
			// ------------------------------------------------------------------
			MaterialTextureField makePbrTextureField(
				const char* slot,
				std::size_t index,
				const char* defaultPath,
				void (PBRMaterial::*setter)(std::shared_ptr<Texture>))
			{
				MaterialTextureField field;
				field.slot = slot;
				field.defaultPath = defaultPath;
				field.read = [index](const Material& material) -> const std::shared_ptr<Texture>&
				{
					static const std::shared_ptr<Texture> empty;
					const PBRMaterial* pbr = dynamic_cast<const PBRMaterial*>(&material);
					if (pbr == nullptr)
					{
						return empty;
					}
					const std::array<GLframework::PBRConstTextureSlot, 6> slots = pbr->getTextureSlots();
					return *slots[index].texture;
				};
				field.write = [setter](Material& material, std::shared_ptr<Texture> texture)
				{
					PBRMaterial* pbr = dynamic_cast<PBRMaterial*>(&material);
					if (pbr != nullptr)
					{
						(pbr->*setter)(std::move(texture));
					}
				};
				return field;
			}

			MaterialTextureField makePhongTextureField(
				const char* slot,
				const char* defaultPath,
				std::function<const std::shared_ptr<Texture>&(const PhongMaterial&)> read,
				void (PhongMaterial::*setter)(std::shared_ptr<Texture>))
			{
				MaterialTextureField field;
				field.slot = slot;
				field.defaultPath = defaultPath;
				field.read = [read](const Material& material) -> const std::shared_ptr<Texture>&
				{
					static const std::shared_ptr<Texture> empty;
					const PhongMaterial* phong = dynamic_cast<const PhongMaterial*>(&material);
					if (phong == nullptr)
					{
						return empty;
					}
					return read(*phong);
				};
				field.write = [setter](Material& material, std::shared_ptr<Texture> texture)
				{
					PhongMaterial* phong = dynamic_cast<PhongMaterial*>(&material);
					if (phong != nullptr)
					{
						(phong->*setter)(std::move(texture));
					}
				};
				return field;
			}

			std::vector<MaterialTextureField> pbrTextureFields()
			{
				std::vector<MaterialTextureField> fields;
				fields.reserve(6);
				fields.push_back(makePbrTextureField("albedo", 0, "", &PBRMaterial::setAlbedoMap));
				fields.push_back(makePbrTextureField("metallic", 1, "", &PBRMaterial::setMetallicMap));
				fields.push_back(makePbrTextureField("roughness", 2, "", &PBRMaterial::setRoughnessMap));
				fields.push_back(makePbrTextureField("ao", 3, "", &PBRMaterial::setAoMap));
				fields.push_back(makePbrTextureField("normal", 4, "", &PBRMaterial::setNormalMap));
				fields.push_back(makePbrTextureField("emissive", 5, "", &PBRMaterial::setEmissiveMap));
				return fields;
			}

			std::vector<MaterialTextureField> phongTextureFields()
			{
				std::vector<MaterialTextureField> fields;
				fields.reserve(2);
				fields.push_back(makePhongTextureField(
					"diffuse",
					"",
					[](const PhongMaterial& phong) -> const std::shared_ptr<Texture>&
					{
						return *phong.surfaceState().diffuseTexture;
					},
					&PhongMaterial::setDiffuseTexture));
				fields.push_back(makePhongTextureField(
					"specularMask",
					"Texture/defaultMaskSpecular.png",
					[](const PhongMaterial& phong) -> const std::shared_ptr<Texture>&
					{
						return *phong.surfaceState().specularMaskTexture;
					},
					&PhongMaterial::setSpecularMaskTexture));
				return fields;
			}

			// ------------------------------------------------------------------
			// PhongMaterial value fields
			// ------------------------------------------------------------------
			std::vector<MaterialField> phongMaterialFields()
			{
				std::vector<MaterialField> fields;
				fields.reserve(1);
				fields.push_back(makeFloatField(
					"shininess",
					10.0f,
					[](const Material& material)
					{
						const PhongMaterial* phong = dynamic_cast<const PhongMaterial*>(&material);
						return phong != nullptr ? phong->surfaceState().shininess : 10.0f;
					},
					[](Material& material, float value)
					{
						PhongMaterial* phong = dynamic_cast<PhongMaterial*>(&material);
						if (phong != nullptr)
						{
							phong->setShininess(value);
						}
					}));
				return fields;
			}

			const char* materialTypeName(MaterialType type)
			{
				switch (type)
				{
				case MaterialType::PhongMaterial: return "PhongMaterial";
				case MaterialType::PBRMaterial: return "PBRMaterial";
				case MaterialType::WhiteMaterial: return "WhiteMaterial";
				case MaterialType::DepthMaterial: return "DepthMaterial";
				case MaterialType::OpacityMaskMaterial: return "OpacityMaskMaterial";
				case MaterialType::ScreenMaterial: return "ScreenMaterial";
				case MaterialType::CubeMaterial: return "CubeMaterial";
				case MaterialType::CubeSphereMaterial: return "CubeSphereMaterial";
				case MaterialType::PhongEnvMaterial: return "PhongEnvMaterial";
				case MaterialType::PhongEnvSphereMaterial: return "PhongEnvSphereMaterial";
				case MaterialType::PhongInstanceMaterial: return "PhongInstanceMaterial";
				case MaterialType::PhongNormalMaterial: return "PhongNormalMaterial";
				case MaterialType::GrassInstanceMaterial: return "GrassInstanceMaterial";
				case MaterialType::PhongParallaxMaterial: return "PhongParallaxMaterial";
				case MaterialType::PhongShadowMaterial: return "PhongShadowMaterial";
				case MaterialType::PhongCSMShadowMaterial: return "PhongCSMShadowMaterial";
				case MaterialType::PhongPointShadowMaterial: return "PhongPointShadowMaterial";
				case MaterialType::UnlitTexturedMaterial: return "UnlitTexturedMaterial";
				case MaterialType::AtmosphereMaterial: return "AtmosphereMaterial";
				case MaterialType::PBRCelestialMaterial: return "PBRCelestialMaterial";
				case MaterialType::PBRInstancedMaterial: return "PBRInstancedMaterial";
				}

				return "UnknownMaterial";
			}
		}

		MaterialFieldRegistry& MaterialFieldRegistry::instance()
		{
			static MaterialFieldRegistry registry;
			return registry;
		}

		MaterialFieldRegistry::MaterialFieldRegistry()
		{
			const std::vector<MaterialField> baseFields = baseMaterialFields();

			const auto addSupported = [this, &baseFields](
				MaterialType type,
				std::vector<MaterialField> typeFields,
				std::vector<MaterialTextureField> typeTextureFields)
			{
				MaterialTypeSchema schema;
				schema.type = type;
				schema.className = typeName(type);
				schema.supported = true;
				schema.fields = baseFields;
				schema.fields.insert(schema.fields.end(), typeFields.begin(), typeFields.end());
				schema.textureFields = std::move(typeTextureFields);
				mSchemas.push_back(std::move(schema));
			};

			const auto addUnsupported = [this](MaterialType type)
			{
				MaterialTypeSchema schema;
				schema.type = type;
				schema.className = typeName(type);
				schema.supported = false;
				mSchemas.push_back(std::move(schema));
			};

			mSchemas.reserve(21);
			addSupported(MaterialType::PhongMaterial, phongMaterialFields(), phongTextureFields());
			addSupported(MaterialType::PBRMaterial, pbrMaterialFields(), pbrTextureFields());
			addUnsupported(MaterialType::WhiteMaterial);
			addUnsupported(MaterialType::DepthMaterial);
			addUnsupported(MaterialType::OpacityMaskMaterial);
			addUnsupported(MaterialType::ScreenMaterial);
			addUnsupported(MaterialType::CubeMaterial);
			addUnsupported(MaterialType::CubeSphereMaterial);
			addUnsupported(MaterialType::PhongEnvMaterial);
			addUnsupported(MaterialType::PhongEnvSphereMaterial);
			addUnsupported(MaterialType::PhongInstanceMaterial);
			addUnsupported(MaterialType::PhongNormalMaterial);
			addUnsupported(MaterialType::GrassInstanceMaterial);
			addUnsupported(MaterialType::PhongParallaxMaterial);
			addUnsupported(MaterialType::PhongShadowMaterial);
			addUnsupported(MaterialType::PhongCSMShadowMaterial);
			addUnsupported(MaterialType::PhongPointShadowMaterial);
			addUnsupported(MaterialType::UnlitTexturedMaterial);
			addUnsupported(MaterialType::AtmosphereMaterial);
			addUnsupported(MaterialType::PBRCelestialMaterial);
			addUnsupported(MaterialType::PBRInstancedMaterial);
		}

		const MaterialTypeSchema* MaterialFieldRegistry::find(MaterialType type) const
		{
			for (const MaterialTypeSchema& schema : mSchemas)
			{
				if (schema.type == type)
				{
					return &schema;
				}
			}

			return nullptr;
		}

		bool MaterialFieldRegistry::isSupported(MaterialType type) const
		{
			const MaterialTypeSchema* schema = find(type);
			return schema != nullptr && schema->supported;
		}

		const std::vector<MaterialTypeSchema>& MaterialFieldRegistry::schemas() const
		{
			return mSchemas;
		}

		std::size_t MaterialFieldRegistry::typeCount() const
		{
			return mSchemas.size();
		}

		std::size_t MaterialFieldRegistry::supportedTypeCount() const
		{
			std::size_t count = 0;
			for (const MaterialTypeSchema& schema : mSchemas)
			{
				if (schema.supported)
				{
					++count;
				}
			}

			return count;
		}

		std::size_t MaterialFieldRegistry::unsupportedTypeCount() const
		{
			return typeCount() - supportedTypeCount();
		}

		std::size_t MaterialFieldRegistry::fieldCount(MaterialType type) const
		{
			const MaterialTypeSchema* schema = find(type);
			return schema != nullptr ? schema->fields.size() : 0;
		}

		std::size_t MaterialFieldRegistry::textureFieldCount(MaterialType type) const
		{
			const MaterialTypeSchema* schema = find(type);
			return schema != nullptr ? schema->textureFields.size() : 0;
		}

		const char* MaterialFieldRegistry::typeName(MaterialType type)
		{
			return materialTypeName(type);
		}

		bool applyFields(Material& material, const PropertyBag& fields, std::string* error)
		{
			if (error != nullptr)
			{
				error->clear();
			}

			const MaterialFieldRegistry& registry = MaterialFieldRegistry::instance();
			const MaterialTypeSchema* schema = registry.find(material.getMaterialType());
			if (schema == nullptr || !schema->supported)
			{
				if (error != nullptr)
				{
					*error = std::string("material type '") + MaterialFieldRegistry::typeName(material.getMaterialType())
						+ "' has no registered fields";
				}
				return false;
			}

			for (const auto& entry : fields.entries())
			{
				// "texture.<slot>" entries belong to the texture category and are
				// applied by applyTextureFields(), not by the value-kind strictness.
				if (entry.first.compare(0, std::string("texture.").size(), "texture.") == 0)
				{
					continue;
				}

				const MaterialField* field = nullptr;
				for (const MaterialField& candidate : schema->fields)
				{
					if (candidate.name == entry.first)
					{
						field = &candidate;
						break;
					}
				}

				if (field == nullptr)
				{
					if (error != nullptr)
					{
						*error = "unknown material field '" + entry.first + "' for type '" + schema->className + "'";
					}
					return false;
				}

				std::string fieldError;
				if (!field->apply(material, entry.second, &fieldError))
				{
					if (error != nullptr)
					{
						*error = fieldError.empty()
							? "failed to apply material field '" + entry.first + "'"
							: fieldError;
					}
					return false;
				}
			}

			return true;
		}

		bool captureFields(const Material& material, PropertyBag& fields)
		{
			const MaterialFieldRegistry& registry = MaterialFieldRegistry::instance();
			const MaterialTypeSchema* schema = registry.find(material.getMaterialType());
			if (schema == nullptr || !schema->supported)
			{
				return false;
			}

			for (const MaterialField& field : schema->fields)
			{
				const PropertyValue value = field.capture(material);
				if (valuesEqual(value, field.defaultValue))
				{
					continue;
				}

				switch (field.kind)
				{
				case MaterialFieldKind::Bool:
					fields.setBool(field.name, value.b);
					break;
				case MaterialFieldKind::Int:
					fields.setInt(field.name, value.i);
					break;
				case MaterialFieldKind::Float:
					fields.setFloat(field.name, value.f);
					break;
				case MaterialFieldKind::Vec3:
					fields.setVec3(field.name, value.v);
					break;
				case MaterialFieldKind::String:
					fields.setString(field.name, value.s);
					break;
				case MaterialFieldKind::AssetRef:
					fields.setString(field.name, value.s);
					break;
				}
			}

			return true;
		}

		// ------------------------------------------------------------------
		// P2-2: texture slot references ("texture.<slot>")
		// ------------------------------------------------------------------
		namespace
		{
			const MaterialTextureField* findTextureField(
				const MaterialTypeSchema* schema,
				const std::string& slot)
			{
				if (schema == nullptr)
				{
					return nullptr;
				}
				for (const MaterialTextureField& field : schema->textureFields)
				{
					if (field.slot == slot)
					{
						return &field;
					}
				}
				return nullptr;
			}
		}

		bool applyTextureFields(
			Material& material,
			const PropertyBag& fields,
			const MaterialTextureResolver& resolver,
			MaterialTextureStats* stats,
			std::string* error)
		{
			if (error != nullptr)
			{
				error->clear();
			}

			const MaterialFieldRegistry& registry = MaterialFieldRegistry::instance();
			const MaterialTypeSchema* schema = registry.find(material.getMaterialType());
			if (schema == nullptr || !schema->supported)
			{
				if (error != nullptr)
				{
					*error = std::string("material type '") + MaterialFieldRegistry::typeName(material.getMaterialType())
						+ "' has no registered texture slots";
				}
				return false;
			}

			static const std::string texturePrefix = "texture.";
			for (const auto& entry : fields.entries())
			{
				if (entry.first.compare(0, texturePrefix.size(), texturePrefix) != 0)
				{
					continue;
				}
				const std::string slot = entry.first.substr(texturePrefix.size());
				const MaterialTextureField* field = findTextureField(schema, slot);
				if (field == nullptr)
				{
					if (error != nullptr)
					{
						*error = "unknown texture slot '" + slot + "' for material type '" + schema->className + "'";
					}
					return false;
				}
				if (entry.second.kind != PropertyKind::String && entry.second.kind != PropertyKind::AssetRef)
				{
					if (error != nullptr)
					{
						*error = "texture slot '" + slot + "' expects an asset reference string";
					}
					return false;
				}
				if (!resolver)
				{
					if (error != nullptr)
					{
						*error = "no texture resolver registered for slot '" + slot + "'";
					}
					return false;
				}

				std::shared_ptr<Texture> texture;
				if (!resolver(entry.second.s, &texture) || texture == nullptr)
				{
					// Missing file / unknown handle: downgrade instead of failing the
					// whole material; the slot keeps its class default.
					if (stats != nullptr)
					{
						++stats->missingTextures;
					}
					continue;
				}

				field->write(material, std::move(texture));
				if (stats != nullptr)
				{
					++stats->appliedRefs;
				}
			}

			return true;
		}

		bool captureTextureFields(
			const Material& material,
			PropertyBag& fields,
			const std::function<std::string(const std::shared_ptr<Texture>&)>& toReference)
		{
			const MaterialFieldRegistry& registry = MaterialFieldRegistry::instance();
			const MaterialTypeSchema* schema = registry.find(material.getMaterialType());
			if (schema == nullptr || !schema->supported)
			{
				return false;
			}

			static const std::string texturePrefix = "texture.";
			for (const MaterialTextureField& field : schema->textureFields)
			{
				const std::shared_ptr<Texture>& texture = field.read(material);
				if (texture == nullptr)
				{
					continue;
				}
				const std::string& sourcePath = texture->getSourcePath();
				if (sourcePath.empty() || sourcePath == field.defaultPath)
				{
					continue;
				}
				const std::string reference = toReference != nullptr ? toReference(texture) : std::string();
				if (reference.empty())
				{
					continue;
				}
				fields.setString(texturePrefix + field.slot, reference);
			}

			return true;
		}
	}
}
