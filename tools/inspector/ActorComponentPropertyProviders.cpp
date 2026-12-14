#include "ActorComponentPropertyProviders.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "../../engine/ActorAdapters.h"
#include "../../engine/ActorComponent.h"
#include "../../engine/SceneComponent.h"
#include "../../framework/object.h"
#include "../../light/light.h"
#include "../../mesh/mesh.h"
#include "../editor/EditorPropertyCommands.h"
#include "../editor/EditorSelectionState.h"
#include "EngineWorldInspector.h"

namespace
{
	glm::vec3 toGlmVec3(const GLengine::Vector3& value)
	{
		return { value.x, value.y, value.z };
	}

	GLengine::Vector3 toEngineVector3(const glm::vec3& value)
	{
		return { value.x, value.y, value.z };
	}

	bool areVec3Equal(const glm::vec3& left, const glm::vec3& right)
	{
		return left.x == right.x && left.y == right.y && left.z == right.z;
	}

	std::string getObjectTypeName(GLframework::ObjectType type)
	{
		switch (type)
		{
		case GLframework::ObjectType::Object: return "Object";
		case GLframework::ObjectType::Mesh: return "Mesh";
		case GLframework::ObjectType::Scene: return "Scene";
		case GLframework::ObjectType::InstancedMesh: return "InstancedMesh";
		case GLframework::ObjectType::Light: return "Light";
		default: return "Unknown";
		}
	}

	std::string getLegacyObjectDisplayName(const std::shared_ptr<GLframework::Object>& object)
	{
		if (!object) return "None";

		const std::string explicitName = object->getName();
		if (!explicitName.empty()) return explicitName;

		return getObjectTypeName(object->getType());
	}

	std::shared_ptr<GLframework::Object> getLegacyObjectForSceneComponent(GLengine::SceneComponent& component)
	{
		if (auto* meshComponent = dynamic_cast<GLengine::MeshComponent*>(&component))
		{
			return std::static_pointer_cast<GLframework::Object>(meshComponent->getMesh());
		}
		if (auto* lightComponent = dynamic_cast<GLengine::LightComponent*>(&component))
		{
			return std::static_pointer_cast<GLframework::Object>(lightComponent->getLight());
		}
		if (auto* legacyComponent = dynamic_cast<GLengine::LegacyObjectComponent*>(&component))
		{
			return legacyComponent->getObject();
		}

		return nullptr;
	}

	void syncLegacyObjectTransform(GLengine::SceneComponent& component, const GLengine::Transform& transform)
	{
		const auto object = getLegacyObjectForSceneComponent(component);
		if (!object)
		{
			return;
		}

		object->setPosition(toGlmVec3(transform.location));
		object->setAngleX(transform.rotation.x);
		object->setAngleY(transform.rotation.y);
		object->setAngleZ(transform.rotation.z);
		object->setScale(toGlmVec3(transform.scale));
	}

	void recordSceneComponentVec3Edit(
		GL_EDITOR::EditTransactionLog* editTransactions,
		GLengine::SceneComponent& component,
		const std::string& field,
		const glm::vec3& beforeValue,
		const glm::vec3& afterValue
	)
	{
		if (!editTransactions || areVec3Equal(beforeValue, afterValue))
		{
			return;
		}

		editTransactions->recordVec3(
			GL_EDITOR::getEngineObjectDisplayName(component, "SceneComponent"),
			GL_EDITOR::getComponentTypeName(component),
			component.getObjectId(),
			reinterpret_cast<std::uintptr_t>(&component),
			&component,
			field,
			beforeValue,
			afterValue
		);
	}

	void setSceneComponentLocation(GLengine::SceneComponent& component, glm::vec3 location, GL_EDITOR::EditTransactionLog* editTransactions)
	{
		auto transform = component.getRelativeTransform();
		const glm::vec3 beforeValue = toGlmVec3(transform.location);
		transform.location = toEngineVector3(location);
		component.setRelativeTransform(transform);
		syncLegacyObjectTransform(component, transform);
		recordSceneComponentVec3Edit(editTransactions, component, "Relative Location", beforeValue, location);
	}

	void setSceneComponentRotation(GLengine::SceneComponent& component, glm::vec3 rotation, GL_EDITOR::EditTransactionLog* editTransactions)
	{
		auto transform = component.getRelativeTransform();
		const glm::vec3 beforeValue = toGlmVec3(transform.rotation);
		transform.rotation = toEngineVector3(rotation);
		component.setRelativeTransform(transform);
		syncLegacyObjectTransform(component, transform);
		recordSceneComponentVec3Edit(editTransactions, component, "Relative Rotation", beforeValue, rotation);
	}

	void setSceneComponentScale(GLengine::SceneComponent& component, glm::vec3 scale, GL_EDITOR::EditTransactionLog* editTransactions)
	{
		auto transform = component.getRelativeTransform();
		const glm::vec3 beforeValue = toGlmVec3(transform.scale);
		transform.scale = toEngineVector3(scale);
		component.setRelativeTransform(transform);
		syncLegacyObjectTransform(component, transform);
		recordSceneComponentVec3Edit(editTransactions, component, "Relative Scale", beforeValue, scale);
	}

	bool isSceneComponent(const GL_EDITOR::ActorComponentPropertyProviderContext& context)
	{
		return dynamic_cast<GLengine::SceneComponent*>(&context.component) != nullptr;
	}

	void buildSceneComponentProperties(
		GL_EDITOR::PropertyBuilder& builder,
		const GL_EDITOR::ActorComponentPropertyProviderContext& context
	)
	{
		auto* sceneComponent = dynamic_cast<GLengine::SceneComponent*>(&context.component);
		if (!sceneComponent)
		{
			return;
		}

		const auto& transform = sceneComponent->getRelativeTransform();
		const auto* parent = sceneComponent->getParent();
		const bool canEditTransform = context.engineWorldEditable && getLegacyObjectForSceneComponent(*sceneComponent) != nullptr;
		builder.addSection("SceneComponent");
		builder.addReadOnlyBool("Transform Editable", canEditTransform);
		if (canEditTransform)
		{
			const bool commandBased =
				context.editCommands != nullptr && context.pendingTransformEdit != nullptr;
			if (commandBased)
			{
				const auto addCommandField = [&](const char* label, GL_EDITOR::RelativeTransformField field) {
					builder.addVec3(
						label,
						[sceneComponent, field, pending = context.pendingTransformEdit]() {
							return GL_EDITOR::previewPendingRelativeTransformField(
								pending,
								*sceneComponent,
								field,
								GL_EDITOR::toGlmVec3(
									GL_EDITOR::readRelativeTransformField(sceneComponent->getRelativeTransform(), field)
								)
							);
						},
						[sceneComponent, field, editCommands = context.editCommands, pending = context.pendingTransformEdit](glm::vec3 value) {
							GL_EDITOR::stagePendingRelativeTransformField(
								GL_EDITOR::RelativeTransformEditBridge{ editCommands, pending },
								*sceneComponent,
								field,
								value
							);
						}
					);
				};
				addCommandField("Relative Location", GL_EDITOR::RelativeTransformField::Location);
				addCommandField("Relative Rotation", GL_EDITOR::RelativeTransformField::Rotation);
				addCommandField("Relative Scale", GL_EDITOR::RelativeTransformField::Scale);
			}
			else
			{
			builder.addVec3(
				"Relative Location",
				[sceneComponent]() { return toGlmVec3(sceneComponent->getRelativeTransform().location); },
				[sceneComponent, editTransactions = context.editTransactions](glm::vec3 value) {
					setSceneComponentLocation(*sceneComponent, value, editTransactions);
				}
			);
			builder.addVec3(
				"Relative Rotation",
				[sceneComponent]() { return toGlmVec3(sceneComponent->getRelativeTransform().rotation); },
				[sceneComponent, editTransactions = context.editTransactions](glm::vec3 value) {
					setSceneComponentRotation(*sceneComponent, value, editTransactions);
				}
			);
			builder.addVec3(
				"Relative Scale",
				[sceneComponent]() { return toGlmVec3(sceneComponent->getRelativeTransform().scale); },
				[sceneComponent, editTransactions = context.editTransactions](glm::vec3 value) {
					setSceneComponentScale(*sceneComponent, value, editTransactions);
				}
			);
			}
		}
		else
		{
			builder.addReadOnlyVec3("Relative Location", toGlmVec3(transform.location));
			builder.addReadOnlyVec3("Relative Rotation", toGlmVec3(transform.rotation));
			builder.addReadOnlyVec3("Relative Scale", toGlmVec3(transform.scale));
		}
		builder.addReadOnlyString("Parent", parent ? GL_EDITOR::getEngineObjectDisplayName(*parent, "SceneComponent") : "None");
		builder.addReadOnlyInt("Children", static_cast<int>(sceneComponent->getChildren().size()));
	}

	bool isMeshComponent(const GL_EDITOR::ActorComponentPropertyProviderContext& context)
	{
		return dynamic_cast<GLengine::MeshComponent*>(&context.component) != nullptr;
	}

	void buildMeshComponentProperties(
		GL_EDITOR::PropertyBuilder& builder,
		const GL_EDITOR::ActorComponentPropertyProviderContext& context
	)
	{
		auto* meshComponent = dynamic_cast<GLengine::MeshComponent*>(&context.component);
		if (!meshComponent)
		{
			return;
		}

		builder.addSection("Mesh Adapter");
		builder.addReadOnlyString("Mesh", getLegacyObjectDisplayName(meshComponent->getMesh()));
	}

	bool isLightComponent(const GL_EDITOR::ActorComponentPropertyProviderContext& context)
	{
		return dynamic_cast<GLengine::LightComponent*>(&context.component) != nullptr;
	}

void buildLightComponentProperties(
	GL_EDITOR::PropertyBuilder& builder,
	const GL_EDITOR::ActorComponentPropertyProviderContext& context
)
{
	auto* lightComponent = dynamic_cast<GLengine::LightComponent*>(&context.component);
	if (!lightComponent)
	{
		return;
	}

	builder.addSection("Light Adapter");
	builder.addReadOnlyString("Light", getLegacyObjectDisplayName(lightComponent->getLight()));
	builder.addSection("Light");
	if (!lightComponent->getLight())
	{
		builder.addReadOnlyString("Light", "None");
		return;
	}

	const GL_EDITOR::ActorComponentPropertyProviderContext& providerContext = context;
	const bool canEdit = providerContext.engineWorldEditable && providerContext.editCommands != nullptr &&
		providerContext.pendingLightEdit != nullptr;
	const bool hasAttenuation = GL_EDITOR::lightComponentHasAttenuation(*lightComponent);
	auto snapshot = [lightComponent, providerContext]()
	{
		return GL_EDITOR::previewPendingLightSnapshot(
			providerContext.pendingLightEdit,
			*lightComponent,
			GL_EDITOR::readLightFieldSnapshot(*lightComponent));
	};
	auto stage = [lightComponent, providerContext](const std::string& fieldLabel, const std::function<void(GL_EDITOR::LightFieldSnapshot&)>& mutate)
	{
		GL_EDITOR::LightFieldSnapshot value = GL_EDITOR::previewPendingLightSnapshot(
			providerContext.pendingLightEdit,
			*lightComponent,
			GL_EDITOR::readLightFieldSnapshot(*lightComponent));
		mutate(value);
		const GL_EDITOR::LightEditBridge bridge{ providerContext.editCommands, providerContext.pendingLightEdit };
		if (!GL_EDITOR::stagePendingLightSnapshot(bridge, *lightComponent, value))
		{
			(void)fieldLabel;
		}
	};

	if (canEdit)
	{
		// F4-4: every persisted [scene.light.N] field is editable through the
		// command path. The setter only stages the snapshot; the coordinator
		// commits one SetLightFieldCommand when the Inspector settles.
		builder.addString(
			"Name",
			[snapshot]() { return snapshot().actorName; },
			[stage](const std::string& newValue)
			{
				stage("Name", [&newValue](GL_EDITOR::LightFieldSnapshot& value) { value.actorName = newValue; });
			});
		builder.addColor3(
			"Color",
			[snapshot]() { return snapshot().color; },
			[stage](glm::vec3 newValue)
			{
				stage("Color", [newValue](GL_EDITOR::LightFieldSnapshot& value) { value.color = newValue; });
			});
		builder.addInputFloat(
			"Intensity",
			[snapshot]() { return snapshot().intensity; },
			[stage](float newValue)
			{
				stage("Intensity", [newValue](GL_EDITOR::LightFieldSnapshot& value) { value.intensity = newValue; });
			});
		builder.addInputFloat(
			"Specular Intensity",
			[snapshot]() { return snapshot().specularIntensity; },
			[stage](float newValue)
			{
				stage("SpecularIntensity", [newValue](GL_EDITOR::LightFieldSnapshot& value) { value.specularIntensity = newValue; });
			});
		if (hasAttenuation)
		{
			builder.addInputFloat(
				"k0",
				[snapshot]() { return snapshot().k0; },
				[stage](float newValue)
				{
					stage("k0", [newValue](GL_EDITOR::LightFieldSnapshot& value) { value.k0 = newValue; });
				});
			builder.addInputFloat(
				"k1",
				[snapshot]() { return snapshot().k1; },
				[stage](float newValue)
				{
					stage("k1", [newValue](GL_EDITOR::LightFieldSnapshot& value) { value.k1 = newValue; });
				});
			builder.addInputFloat(
				"k2",
				[snapshot]() { return snapshot().k2; },
				[stage](float newValue)
				{
					stage("k2", [newValue](GL_EDITOR::LightFieldSnapshot& value) { value.k2 = newValue; });
				});
		}
		builder.addBool(
			"Cast Shadow",
			[snapshot]() { return snapshot().castShadow; },
			[stage](bool newValue)
			{
				stage("CastShadow", [newValue](GL_EDITOR::LightFieldSnapshot& value) { value.castShadow = newValue; });
			});
	}
	else
	{
		const GL_EDITOR::LightFieldSnapshot current = GL_EDITOR::readLightFieldSnapshot(*lightComponent);
		builder.addReadOnlyString("Name", current.actorName);
		builder.addReadOnlyVec3("Color", current.color);
		builder.addReadOnlyFloat("Intensity", current.intensity);
		builder.addReadOnlyFloat("Specular Intensity", current.specularIntensity);
		if (hasAttenuation)
		{
			builder.addReadOnlyFloat("k0", current.k0);
			builder.addReadOnlyFloat("k1", current.k1);
			builder.addReadOnlyFloat("k2", current.k2);
		}
		builder.addReadOnlyBool("Cast Shadow", current.castShadow);
	}
}

bool isCameraComponent(const GL_EDITOR::ActorComponentPropertyProviderContext& context)
{
	return dynamic_cast<GLengine::CameraComponent*>(&context.component) != nullptr;
}

void buildCameraComponentProperties(
	GL_EDITOR::PropertyBuilder& builder,
	const GL_EDITOR::ActorComponentPropertyProviderContext& context
)
{
	auto* cameraComponent = dynamic_cast<GLengine::CameraComponent*>(&context.component);
	if (!cameraComponent)
	{
		return;
	}

	builder.addSection("Camera Adapter");
	builder.addReadOnlyBool("Bound Camera", cameraComponent->getCamera() != nullptr);
	builder.addSection("Camera");
	if (!cameraComponent->getCamera())
	{
		builder.addReadOnlyString("Camera", "None");
		return;
	}

	const GL_EDITOR::ActorComponentPropertyProviderContext& providerContext = context;
	const bool canEdit = providerContext.engineWorldEditable && providerContext.editCommands != nullptr &&
		providerContext.pendingCameraEdit != nullptr;
	const bool perspective = GL_EDITOR::cameraComponentIsPerspective(*cameraComponent);
	auto snapshot = [cameraComponent, providerContext]()
	{
		return GL_EDITOR::previewPendingCameraSnapshot(
			providerContext.pendingCameraEdit,
			*cameraComponent,
			GL_EDITOR::readCameraFieldSnapshot(*cameraComponent));
	};
	auto stage = [cameraComponent, providerContext](const std::function<void(GL_EDITOR::CameraFieldSnapshot&)>& mutate)
	{
		GL_EDITOR::CameraFieldSnapshot value = GL_EDITOR::previewPendingCameraSnapshot(
			providerContext.pendingCameraEdit,
			*cameraComponent,
			GL_EDITOR::readCameraFieldSnapshot(*cameraComponent));
		mutate(value);
		const GL_EDITOR::CameraEditBridge bridge{ providerContext.editCommands, providerContext.pendingCameraEdit };
		GL_EDITOR::stagePendingCameraSnapshot(bridge, *cameraComponent, value);
	};

	if (canEdit)
	{
		// F4-5: camera edits write the World CameraComponent (the authority);
		// they never touch the runtime viewport camera directly. Save/reload
		// pushes the document camera into the runtime camera through
		// GL_RUNTIME::applyDocumentCamera().
		builder.addString(
			"Name",
			[snapshot]() { return snapshot().actorName; },
			[stage](const std::string& newValue)
			{
				stage([&newValue](GL_EDITOR::CameraFieldSnapshot& value) { value.actorName = newValue; });
			});
		builder.addVec3(
			"Position",
			[snapshot]() { return snapshot().position; },
			[stage](glm::vec3 newValue)
			{
				stage([newValue](GL_EDITOR::CameraFieldSnapshot& value) { value.position = newValue; });
			});
		builder.addVec3(
			"Up",
			[snapshot]() { return snapshot().up; },
			[stage](glm::vec3 newValue)
			{
				stage([newValue](GL_EDITOR::CameraFieldSnapshot& value) { value.up = newValue; });
			});
		builder.addVec3(
			"Right",
			[snapshot]() { return snapshot().right; },
			[stage](glm::vec3 newValue)
			{
				stage([newValue](GL_EDITOR::CameraFieldSnapshot& value) { value.right = newValue; });
			});
		if (perspective)
		{
			builder.addInputFloat(
				"Fov",
				[snapshot]() { return snapshot().fov; },
				[stage](float newValue)
				{
					stage([newValue](GL_EDITOR::CameraFieldSnapshot& value) { value.fov = newValue; });
				});
			builder.addInputFloat(
				"Aspect",
				[snapshot]() { return snapshot().aspect; },
				[stage](float newValue)
				{
					stage([newValue](GL_EDITOR::CameraFieldSnapshot& value) { value.aspect = newValue; });
				});
		}
		builder.addInputFloat(
			"Near",
			[snapshot]() { return snapshot().nearClip; },
			[stage](float newValue)
			{
				stage([newValue](GL_EDITOR::CameraFieldSnapshot& value) { value.nearClip = newValue; });
			});
		builder.addInputFloat(
			"Far",
			[snapshot]() { return snapshot().farClip; },
			[stage](float newValue)
			{
				stage([newValue](GL_EDITOR::CameraFieldSnapshot& value) { value.farClip = newValue; });
			});
	}
	else
	{
		const GL_EDITOR::CameraFieldSnapshot current = GL_EDITOR::readCameraFieldSnapshot(*cameraComponent);
		builder.addReadOnlyString("Name", current.actorName);
		builder.addReadOnlyVec3("Position", current.position);
		builder.addReadOnlyVec3("Up", current.up);
		builder.addReadOnlyVec3("Right", current.right);
		if (perspective)
		{
			builder.addReadOnlyFloat("Fov", current.fov);
			builder.addReadOnlyFloat("Aspect", current.aspect);
		}
		builder.addReadOnlyFloat("Near", current.nearClip);
		builder.addReadOnlyFloat("Far", current.farClip);
	}
}

	bool isLegacyObjectComponent(const GL_EDITOR::ActorComponentPropertyProviderContext& context)
	{
		return dynamic_cast<GLengine::LegacyObjectComponent*>(&context.component) != nullptr;
	}

	void buildLegacyObjectComponentProperties(
		GL_EDITOR::PropertyBuilder& builder,
		const GL_EDITOR::ActorComponentPropertyProviderContext& context
	)
	{
		auto* legacyComponent = dynamic_cast<GLengine::LegacyObjectComponent*>(&context.component);
		if (!legacyComponent)
		{
			return;
		}

		builder.addSection("Legacy Object Adapter");
		builder.addReadOnlyString("Object", getLegacyObjectDisplayName(legacyComponent->getObject()));
	}

	GL_EDITOR::ActorComponentPropertyProviderRegistry buildDefaultActorComponentPropertyProviderRegistry()
	{
		GL_EDITOR::ActorComponentPropertyProviderRegistry registry{};
		registry.registerProvider({ "scene-component", isSceneComponent, buildSceneComponentProperties });
		registry.registerProvider({ "mesh-component", isMeshComponent, buildMeshComponentProperties });
		registry.registerProvider({ "light-component", isLightComponent, buildLightComponentProperties });
		registry.registerProvider({ "camera-component", isCameraComponent, buildCameraComponentProperties });
		registry.registerProvider({ "legacy-object-component", isLegacyObjectComponent, buildLegacyObjectComponentProperties });
		return registry;
	}
}

namespace GL_EDITOR
{
	const ActorComponentPropertyProviderRegistry& getDefaultActorComponentPropertyProviderRegistry()
	{
		static const auto registry = buildDefaultActorComponentPropertyProviderRegistry();
		return registry;
	}

	bool undoLatestSceneComponentVec3Edit(EditTransactionLog& editTransactions)
	{
		const auto* latest = editTransactions.getLatestRecord();
		if (!latest
			|| latest->kind != EditTransactionRecordKind::TransformVec3
			|| !latest->sceneComponent)
		{
			return false;
		}

		auto* sceneComponent = latest->sceneComponent;
		const std::string field = latest->field;
		const glm::vec3 beforeValue = latest->beforeValue;

		if (field == "Relative Location")
		{
			setSceneComponentLocation(*sceneComponent, beforeValue, nullptr);
		}
		else if (field == "Relative Rotation")
		{
			setSceneComponentRotation(*sceneComponent, beforeValue, nullptr);
		}
		else if (field == "Relative Scale")
		{
			setSceneComponentScale(*sceneComponent, beforeValue, nullptr);
		}
		else
		{
			return false;
		}

		editTransactions.popLatestRecord();
		editTransactions.markDirty();
		return true;
	}
}
