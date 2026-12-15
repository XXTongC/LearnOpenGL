#include "EditorBatchPropertyCommands.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "../../engine/Actor.h"
#include "../../engine/ActorAdapters.h"
#include "../../engine/ActorComponent.h"
#include "../../engine/Level.h"
#include "../../engine/SceneComponent.h"
#include "../../engine/World.h"
#include "../../framework/object.h"
#include "../../light/light.h"
#include "../../mesh/mesh.h"
#include "../inspector/SceneObjectInspector.h"

namespace
{
	using namespace GL_EDITOR;

	std::shared_ptr<GLframework::Object> legacyObjectForSceneComponent(GLengine::SceneComponent& component)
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

	const char* sceneComponentTypeName(const GLengine::SceneComponent& component)
	{
		if (dynamic_cast<const GLengine::MeshComponent*>(&component) != nullptr) return "Mesh";
		if (dynamic_cast<const GLengine::LightComponent*>(&component) != nullptr) return "Light";
		if (dynamic_cast<const GLengine::CameraComponent*>(&component) != nullptr) return "Camera";
		if (dynamic_cast<const GLengine::LegacyObjectComponent*>(&component) != nullptr) return "Object";
		return "SceneComponent";
	}

	GLengine::SceneComponent* findSceneComponentByPersistentId(GLengine::World& world, const std::string& persistentId)
	{
		if (persistentId.empty())
		{
			return nullptr;
		}
		GLengine::Level* level = world.getPersistentLevel();
		if (level == nullptr)
		{
			return nullptr;
		}
		for (const std::unique_ptr<GLengine::Actor>& actor : level->getActors())
		{
			if (!actor)
			{
				continue;
			}
			for (const std::unique_ptr<GLengine::ActorComponent>& candidate : actor->getComponents())
			{
				auto* sceneComponent = dynamic_cast<GLengine::SceneComponent*>(candidate.get());
				if (sceneComponent != nullptr && sceneComponent->getPersistentId() == persistentId)
				{
					return sceneComponent;
				}
			}
		}
		return nullptr;
	}

	GLengine::LightComponent* findLightComponentByPersistentId(GLengine::World& world, const std::string& persistentId)
	{
		if (persistentId.empty())
		{
			return nullptr;
		}
		GLengine::Level* level = world.getPersistentLevel();
		if (level == nullptr)
		{
			return nullptr;
		}
		for (const std::unique_ptr<GLengine::Actor>& actor : level->getActors())
		{
			if (!actor)
			{
				continue;
			}
			for (const std::unique_ptr<GLengine::ActorComponent>& candidate : actor->getComponents())
			{
				auto* lightComponent = dynamic_cast<GLengine::LightComponent*>(candidate.get());
				if (lightComponent != nullptr && lightComponent->getPersistentId() == persistentId)
				{
					return lightComponent;
				}
			}
		}
		return nullptr;
	}

	GLengine::CameraComponent* findCameraComponentByPersistentId(GLengine::World& world, const std::string& persistentId)
	{
		if (persistentId.empty())
		{
			return nullptr;
		}
		GLengine::Level* level = world.getPersistentLevel();
		if (level == nullptr)
		{
			return nullptr;
		}
		for (const std::unique_ptr<GLengine::Actor>& actor : level->getActors())
		{
			if (!actor)
			{
				continue;
			}
			for (const std::unique_ptr<GLengine::ActorComponent>& candidate : actor->getComponents())
			{
				auto* cameraComponent = dynamic_cast<GLengine::CameraComponent*>(candidate.get());
				if (cameraComponent != nullptr && cameraComponent->getPersistentId() == persistentId)
				{
					return cameraComponent;
				}
			}
		}
		return nullptr;
	}

	GLengine::SceneComponent* resolveSceneComponentTarget(GLengine::World* world, const std::string& persistentId, GLengine::SceneComponent* fallback)
	{
		if (!persistentId.empty() && world != nullptr)
		{
			return findSceneComponentByPersistentId(*world, persistentId);
		}
		return fallback;
	}

	GLengine::LightComponent* resolveLightTarget(GLengine::World* world, const std::string& persistentId, GLengine::LightComponent* fallback)
	{
		if (!persistentId.empty() && world != nullptr)
		{
			return findLightComponentByPersistentId(*world, persistentId);
		}
		return fallback;
	}

	GLengine::CameraComponent* resolveCameraTarget(GLengine::World* world, const std::string& persistentId, GLengine::CameraComponent* fallback)
	{
		if (!persistentId.empty() && world != nullptr)
		{
			return findCameraComponentByPersistentId(*world, persistentId);
		}
		return fallback;
	}

	std::string joinLabels(const std::vector<std::string>& labels, std::size_t maxCount)
	{
		std::string joined{};
		const std::size_t count = std::min(labels.size(), maxCount);
		for (std::size_t index = 0; index < count; ++index)
		{
			if (index > 0)
			{
				joined += ", ";
			}
			joined += labels[index];
		}
		if (labels.size() > maxCount)
		{
			joined += " (+" + std::to_string(labels.size() - maxCount) + " more)";
		}
		return joined;
	}

	bool finiteVector(const glm::vec3& value)
	{
		return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
	}

	bool vectorsEqual(const glm::vec3& lhs, const glm::vec3& rhs, float epsilon = 1.0e-6f)
	{
		return std::fabs(lhs.x - rhs.x) <= epsilon
			&& std::fabs(lhs.y - rhs.y) <= epsilon
			&& std::fabs(lhs.z - rhs.z) <= epsilon;
	}

	RelativeTransformField relativeFieldFor(BatchEditField field)
	{
		switch (field)
		{
		case BatchEditField::Rotation: return RelativeTransformField::Rotation;
		case BatchEditField::Scale: return RelativeTransformField::Scale;
		default: return RelativeTransformField::Location;
		}
	}

	glm::vec3 lightFieldVector(BatchEditField field, const LightFieldSnapshot& snapshot)
	{
		switch (field)
		{
		case BatchEditField::LightColor: return snapshot.color;
		case BatchEditField::LightIntensity: return glm::vec3(snapshot.intensity, 0.0f, 0.0f);
		case BatchEditField::LightSpecularIntensity: return glm::vec3(snapshot.specularIntensity, 0.0f, 0.0f);
		case BatchEditField::LightK0: return glm::vec3(snapshot.k0, 0.0f, 0.0f);
		case BatchEditField::LightK1: return glm::vec3(snapshot.k1, 0.0f, 0.0f);
		case BatchEditField::LightK2: return glm::vec3(snapshot.k2, 0.0f, 0.0f);
		case BatchEditField::LightCastShadow: return glm::vec3(snapshot.castShadow ? 1.0f : 0.0f, 0.0f, 0.0f);
		default: return glm::vec3(0.0f);
		}
	}

	void applyLightFieldVector(LightFieldSnapshot& snapshot, BatchEditField field, const glm::vec3& value)
	{
		switch (field)
		{
		case BatchEditField::LightColor: snapshot.color = value; break;
		case BatchEditField::LightIntensity: snapshot.intensity = value.x; break;
		case BatchEditField::LightSpecularIntensity: snapshot.specularIntensity = value.x; break;
		case BatchEditField::LightK0: snapshot.k0 = value.x; break;
		case BatchEditField::LightK1: snapshot.k1 = value.x; break;
		case BatchEditField::LightK2: snapshot.k2 = value.x; break;
		case BatchEditField::LightCastShadow: snapshot.castShadow = value.x != 0.0f; break;
		default: break;
		}
	}

	glm::vec3 cameraFieldVector(BatchEditField field, const CameraFieldSnapshot& snapshot)
	{
		switch (field)
		{
		case BatchEditField::CameraFov: return glm::vec3(snapshot.fov, 0.0f, 0.0f);
		case BatchEditField::CameraAspect: return glm::vec3(snapshot.aspect, 0.0f, 0.0f);
		case BatchEditField::CameraNear: return glm::vec3(snapshot.nearClip, 0.0f, 0.0f);
		case BatchEditField::CameraFar: return glm::vec3(snapshot.farClip, 0.0f, 0.0f);
		default: return glm::vec3(0.0f);
		}
	}

	void applyCameraFieldVector(CameraFieldSnapshot& snapshot, BatchEditField field, const glm::vec3& value)
	{
		switch (field)
		{
		case BatchEditField::CameraFov: snapshot.fov = value.x; break;
		case BatchEditField::CameraAspect: snapshot.aspect = value.x; break;
		case BatchEditField::CameraNear: snapshot.nearClip = value.x; break;
		case BatchEditField::CameraFar: snapshot.farClip = value.x; break;
		default: break;
		}
	}

	bool targetValueChanged(const BatchEditTargetValue& target, BatchEditField field)
	{
		switch (batchEditGroup(field))
		{
		case BatchEditGroup::Transform:
			return !relativeTransformFieldEquals(
				readRelativeTransformField(target.beforeTransform, relativeFieldFor(field)),
				readRelativeTransformField(target.afterTransform, relativeFieldFor(field))
			);
		case BatchEditGroup::Light:
			return !lightFieldSnapshotsEqual(target.beforeLight, target.afterLight);
		case BatchEditGroup::Camera:
			return !cameraFieldSnapshotsEqual(target.beforeCamera, target.afterCamera);
		default:
			return false;
		}
	}

	// --- batch command helpers -------------------------------------------

	template <typename Target, typename Resolver, typename Writer, typename BeforeOf, typename AfterOf>
	CommandApplyResult applyBatch(
		const std::vector<Target>& targets,
		Resolver resolve,
		Writer write,
		BeforeOf beforeOf,
		AfterOf afterOf,
		std::string& failedTargetLabel)
	{
		CommandApplyResult result{};
		failedTargetLabel.clear();
		if (targets.empty())
		{
			result.reason = "no-targets";
			return result;
		}
		for (std::size_t index = 0; index < targets.size(); ++index)
		{
			const Target& target = targets[index];
			auto* component = resolve(target);
			if (component != nullptr && write(*component, afterOf(target)))
			{
				continue;
			}
			result.ok = false;
			result.failedIndex = index;
			failedTargetLabel = target.label;
			result.reason = (component == nullptr ? "target-unavailable: " : "write-failed: ") + target.label;
			if (component != nullptr)
			{
				// A writer that reports failure must not leave a partially
				// written target behind: restore this target's old value too.
				(void)write(*component, beforeOf(target));
			}
			bool rollbackComplete = true;
			for (std::size_t back = index; back > 0; --back)
			{
				const Target& previous = targets[back - 1];
				auto* previousComponent = resolve(previous);
				if (previousComponent == nullptr || !write(*previousComponent, beforeOf(previous)))
				{
					rollbackComplete = false;
					result.reason += "; rollback-incomplete: " + previous.label;
				}
			}
			result.rolledBack = index > 0 && rollbackComplete;
			return result;
		}
		result.ok = true;
		return result;
	}

	template <typename Target, typename Resolver, typename Writer, typename BeforeOf>
	bool undoBatch(
		const std::vector<Target>& targets,
		Resolver resolve,
		Writer write,
		BeforeOf beforeOf)
	{
		bool allRestored = true;
		for (std::size_t back = targets.size(); back > 0; --back)
		{
			const Target& target = targets[back - 1];
			auto* component = resolve(target);
			if (component == nullptr)
			{
				// Released target: there is nothing left to restore.
				continue;
			}
			if (!write(*component, beforeOf(target)))
			{
				allRestored = false;
			}
		}
		return allRestored;
	}

	BatchFrozenSelection captureFrozenSelection(const SelectionContext& selection)
	{
		BatchFrozenSelection frozen{};
		frozen.kind = selection.kind;
		frozen.primaryObject = selection.selectedObject;
		if (selection.kind == SelectionKind::Object)
		{
			frozen.orderedObjects = getSelectedObjects(selection);
		}
		if (selection.kind == SelectionKind::Component)
		{
			frozen.components = getSelectedComponents(selection);
		}
		frozen.actor = selection.selectedActor;
		frozen.camera = selection.selectedCamera;
		frozen.shadow = selection.selectedShadow;
		frozen.assetHandle = selection.selectedAssetHandle;
		frozen.label = selection.label;
		frozen.selectionVersion = selection.selectionVersion;
		frozen.documentGeneration = selection.documentGeneration;
		return frozen;
	}

	std::string primarySelectionLabel(const SelectionContext& selection)
	{
		switch (selection.kind)
		{
		case SelectionKind::Object:
			if (const auto object = getSelectedObject(selection))
			{
				return getObjectDisplayName(object);
			}
			break;
		case SelectionKind::Component:
			if (const auto* component = getSelectedComponent(selection))
			{
				if (!component->getName().empty())
				{
					return component->getName();
				}
			}
			break;
		default:
			break;
		}
		return selection.label;
	}

	bool targetAppliesToField(const BatchEditTarget& target, BatchEditField field)
	{
		switch (batchEditGroup(field))
		{
		case BatchEditGroup::Transform: return target.transformWritable;
		case BatchEditGroup::Light: return target.lightWritable;
		case BatchEditGroup::Camera: return target.cameraWritable;
		default: return false;
		}
	}

	BatchEditTargetValue freezeTargetValue(const BatchEditTarget& target, BatchEditField field)
	{
		BatchEditTargetValue value{};
		value.label = target.label;
		value.typeName = target.typeName;
		value.persistentId = target.persistentId;
		value.component = target.component;
		value.light = target.light;
		value.camera = target.camera;
		switch (batchEditGroup(field))
		{
		case BatchEditGroup::Transform:
			if (target.component != nullptr)
			{
				value.beforeTransform = target.component->getRelativeTransform();
				value.afterTransform = value.beforeTransform;
			}
			break;
		case BatchEditGroup::Light:
			if (target.light != nullptr)
			{
				value.beforeLight = readLightFieldSnapshot(*target.light);
				value.afterLight = value.beforeLight;
				value.lightAttenuated = lightComponentHasAttenuation(*target.light);
			}
			break;
		case BatchEditGroup::Camera:
			if (target.camera != nullptr)
			{
				value.beforeCamera = readCameraFieldSnapshot(*target.camera);
				value.afterCamera = value.beforeCamera;
				value.cameraPerspective = cameraComponentIsPerspective(*target.camera);
			}
			break;
		default:
			break;
		}
		return value;
	}

	void writeFieldToValue(BatchEditTargetValue& value, BatchEditField field, const glm::vec3& requested)
	{
		switch (field)
		{
		case BatchEditField::Location:
			value.afterTransform.location = toEngineVector3(requested);
			break;
		case BatchEditField::Rotation:
			value.afterTransform.rotation = toEngineVector3(requested);
			break;
		case BatchEditField::Scale:
			value.afterTransform.scale = toEngineVector3(requested);
			break;
		case BatchEditField::LightColor:
			value.afterLight.color = requested;
			break;
		case BatchEditField::LightIntensity:
			value.afterLight.intensity = requested.x;
			break;
		case BatchEditField::LightSpecularIntensity:
			value.afterLight.specularIntensity = requested.x;
			break;
		case BatchEditField::LightK0:
			value.afterLight.k0 = requested.x;
			break;
		case BatchEditField::LightK1:
			value.afterLight.k1 = requested.x;
			break;
		case BatchEditField::LightK2:
			value.afterLight.k2 = requested.x;
			break;
		case BatchEditField::LightCastShadow:
			value.afterLight.castShadow = requested.x != 0.0f;
			break;
		case BatchEditField::CameraFov:
			value.afterCamera.fov = requested.x;
			break;
		case BatchEditField::CameraAspect:
			value.afterCamera.aspect = requested.x;
			break;
		case BatchEditField::CameraNear:
			value.afterCamera.nearClip = requested.x;
			break;
		case BatchEditField::CameraFar:
			value.afterCamera.farClip = requested.x;
			break;
		default:
			break;
		}
	}

	bool validateBatchFieldValue(const PendingBatchEdit& pending, std::string& reason)
	{
		const BatchEditGroup group = batchEditGroup(pending.field);
		if (group == BatchEditGroup::Transform)
		{
			if (!finiteVector(pending.requestedValue))
			{
				reason = "value must be finite";
				return false;
			}
			return true;
		}
		if (group == BatchEditGroup::Light)
		{
			switch (pending.field)
			{
			case BatchEditField::LightColor:
				if (!finiteVector(pending.requestedValue))
				{
					reason = "Color must be finite";
					return false;
				}
				return true;
			case BatchEditField::LightIntensity:
				if (!std::isfinite(pending.requestedValue.x) || pending.requestedValue.x < 0.0f)
				{
					reason = "Intensity must be finite and >= 0";
					return false;
				}
				return true;
			case BatchEditField::LightSpecularIntensity:
				if (!std::isfinite(pending.requestedValue.x) || pending.requestedValue.x < 0.0f)
				{
					reason = "Specular Intensity must be finite and >= 0";
					return false;
				}
				return true;
			case BatchEditField::LightK0:
			case BatchEditField::LightK1:
			case BatchEditField::LightK2:
				if (!std::isfinite(pending.requestedValue.x) || pending.requestedValue.x < 0.0f)
				{
					reason = "k0/k1/k2 must be finite and >= 0";
					return false;
				}
				return true;
			case BatchEditField::LightCastShadow:
				return true;
			default:
				break;
			}
			return true;
		}
		for (const BatchEditTargetValue& target : pending.targets)
		{
			if (cameraFieldSnapshotIsValid(target.afterCamera, target.cameraPerspective))
			{
				continue;
			}
			switch (pending.field)
			{
			case BatchEditField::CameraFov:
				reason = "Fov must be finite and between 0 and 180";
				break;
			case BatchEditField::CameraAspect:
				reason = "Aspect must be finite and > 0";
				break;
			case BatchEditField::CameraNear:
				reason = "Near must be finite, > 0 and < Far";
				break;
			case BatchEditField::CameraFar:
				reason = "Far must be finite and > Near";
				break;
			default:
				reason = "camera value is invalid";
				break;
			}
			return false;
		}
		return true;
	}

	std::string failedTargetFromReason(const std::string& reason)
	{
		const std::size_t colon = reason.find(": ");
		if (colon == std::string::npos)
		{
			return {};
		}
		const std::size_t start = colon + 2;
		const std::size_t end = reason.find(';', start);
		return reason.substr(start, end == std::string::npos ? std::string::npos : end - start);
	}

	void recordTargetTransaction(
		EditTransactionLog& log,
		const PendingBatchEdit& pending,
		const BatchEditTargetValue& target,
		BatchEditField field)
	{
		const BatchEditGroup group = batchEditGroup(field);
		const std::string fieldPath = batchEditFieldPath(field);
		const DocumentGeneration generation = pending.documentGeneration;
		const std::string persistentId = target.persistentId;
		if (group == BatchEditGroup::Transform)
		{
			const RelativeTransformField relativeField = relativeFieldFor(field);
			const glm::vec3 beforeValue = toGlmVec3(readRelativeTransformField(target.beforeTransform, relativeField));
			const glm::vec3 afterValue = toGlmVec3(readRelativeTransformField(target.afterTransform, relativeField));
			GLengine::SceneComponent* fallback = target.component;
			GLengine::World* world = pending.world;
			auto writeback = [world, generation, persistentId, fallback, field](const glm::vec3& value)
			{
				if (sharedDocumentGeneration() != generation)
				{
					return;
				}
				GLengine::SceneComponent* component = resolveSceneComponentTarget(world, persistentId, fallback);
				if (component == nullptr)
				{
					return;
				}
				GLengine::Transform transform = component->getRelativeTransform();
				writeRelativeTransformField(transform, relativeFieldFor(field), toEngineVector3(value));
				(void)applySceneComponentRelativeTransform(*component, transform);
			};
			log.recordVec3(
				target.label,
				target.typeName,
				target.component != nullptr ? target.component->getObjectId() : 0,
				reinterpret_cast<std::uintptr_t>(target.component),
				target.component,
				fieldPath,
				beforeValue,
				afterValue,
				std::move(writeback));
			return;
		}
		if (group == BatchEditGroup::Light)
		{
			const glm::vec3 beforeValue = lightFieldVector(field, target.beforeLight);
			const glm::vec3 afterValue = lightFieldVector(field, target.afterLight);
			GLengine::LightComponent* fallback = target.light;
			GLengine::World* world = pending.world;
			auto writeback = [world, generation, persistentId, fallback, field](const glm::vec3& value)
			{
				if (sharedDocumentGeneration() != generation)
				{
					return;
				}
				GLengine::LightComponent* component = resolveLightTarget(world, persistentId, fallback);
				if (component == nullptr)
				{
					return;
				}
				LightFieldSnapshot snapshot = readLightFieldSnapshot(*component);
				applyLightFieldVector(snapshot, field, value);
				(void)writeLightFieldSnapshot(*component, snapshot);
			};
			log.recordVec3(
				target.label,
				target.typeName,
				target.component != nullptr ? target.component->getObjectId() : 0,
				reinterpret_cast<std::uintptr_t>(target.component),
				target.component,
				fieldPath,
				beforeValue,
				afterValue,
				std::move(writeback));
			return;
		}
		const glm::vec3 beforeValue = cameraFieldVector(field, target.beforeCamera);
		const glm::vec3 afterValue = cameraFieldVector(field, target.afterCamera);
		GLengine::CameraComponent* fallback = target.camera;
		GLengine::World* world = pending.world;
		auto writeback = [world, generation, persistentId, fallback, field](const glm::vec3& value)
		{
			if (sharedDocumentGeneration() != generation)
			{
				return;
			}
			GLengine::CameraComponent* component = resolveCameraTarget(world, persistentId, fallback);
			if (component == nullptr)
			{
				return;
			}
			CameraFieldSnapshot snapshot = readCameraFieldSnapshot(*component);
			applyCameraFieldVector(snapshot, field, value);
			(void)writeCameraFieldSnapshot(*component, snapshot);
		};
		log.recordVec3(
			target.label,
			target.typeName,
			target.component != nullptr ? target.component->getObjectId() : 0,
			reinterpret_cast<std::uintptr_t>(target.component),
			target.component,
			fieldPath,
			beforeValue,
			afterValue,
			std::move(writeback));
	}

	// Shared commit path of finishPendingBatchField / commitPendingBatchEdit:
	// one batch command on the stack plus one transaction Batch record.
	BatchEditOutcome commitPendingBatchEditImpl(const BatchEditBridge& bridge)
	{
		PendingBatchEdit* pending = bridge.pending;
		if (pending == nullptr || !pending->active)
		{
			return BatchEditOutcome::None;
		}
		if (bridge.commands == nullptr)
		{
			pending->valid = true;
			pending->error = "Batch commit failed: no command stack";
			pending->lastOutcome = BatchEditOutcome::Failed;
			return BatchEditOutcome::Failed;
		}
		const BatchEditField field = pending->field;
		const BatchEditGroup group = batchEditGroup(field);
		const std::string fieldName = batchEditFieldName(field);
		const std::string commandLabel =
			std::string("Batch ") + fieldName + " (" + std::to_string(pending->targets.size()) + " targets)";

		std::unique_ptr<EditCommand> command{};
		if (group == BatchEditGroup::Transform)
		{
			std::vector<BatchTransformTarget> targets{};
			targets.reserve(pending->targets.size());
			for (const BatchEditTargetValue& value : pending->targets)
			{
				BatchTransformTarget target{};
				target.label = value.label;
				target.persistentId = value.persistentId;
				target.fallback = value.component;
				target.before = value.beforeTransform;
				target.after = value.afterTransform;
				targets.push_back(std::move(target));
			}
			command = std::make_unique<EditorBatchSetRelativeTransformCommand>(
				commandLabel,
				pending->world,
				pending->documentGeneration,
				std::move(targets));
		}
		else if (group == BatchEditGroup::Light)
		{
			std::vector<BatchLightTarget> targets{};
			targets.reserve(pending->targets.size());
			for (const BatchEditTargetValue& value : pending->targets)
			{
				BatchLightTarget target{};
				target.label = value.label;
				target.persistentId = value.persistentId;
				target.fallback = value.light;
				target.before = value.beforeLight;
				target.after = value.afterLight;
				targets.push_back(std::move(target));
			}
			command = std::make_unique<EditorBatchSetLightFieldCommand>(
				commandLabel,
				pending->world,
				pending->documentGeneration,
				std::move(targets));
		}
		else
		{
			std::vector<BatchCameraTarget> targets{};
			targets.reserve(pending->targets.size());
			for (const BatchEditTargetValue& value : pending->targets)
			{
				BatchCameraTarget target{};
				target.label = value.label;
				target.persistentId = value.persistentId;
				target.fallback = value.camera;
				target.before = value.beforeCamera;
				target.after = value.afterCamera;
				targets.push_back(std::move(target));
			}
			command = std::make_unique<EditorBatchSetCameraFieldCommand>(
				commandLabel,
				pending->world,
				pending->documentGeneration,
				std::move(targets));
		}

		const CommandApplyResult applied = bridge.commands->push(std::move(command));
		if (!applied.ok)
		{
			pending->failedTargetLabel = failedTargetFromReason(applied.reason);
			pending->error = "Batch commit failed: " + applied.reason;
			pending->lastOutcome = BatchEditOutcome::Failed;
			return BatchEditOutcome::Failed;
		}

		if (bridge.transactions != nullptr)
		{
			const bool outermost = bridge.transactions->getBatchDepth() == 0;
			bridge.transactions->beginBatch();
			for (const BatchEditTargetValue& target : pending->targets)
			{
				recordTargetTransaction(*bridge.transactions, *pending, target, field);
			}
			if (!bridge.transactions->endBatch() && outermost)
			{
				bridge.transactions->abortBatch();
				pending->error = "Batch transaction record failed (the command was applied)";
				pending->lastOutcome = BatchEditOutcome::Failed;
				return BatchEditOutcome::Failed;
			}
		}

		const std::string message =
			"Batch edit recorded (" + fieldName + ", " + std::to_string(pending->targets.size()) + " targets)";
		pending->active = false;
		pending->valid = true;
		pending->changed = false;
		pending->error.clear();
		pending->failedTargetLabel.clear();
		pending->requestedValue = glm::vec3(0.0f);
		pending->targets.clear();
		pending->frozenSelection = BatchFrozenSelection{};
		pending->world = nullptr;
		++pending->fieldEpoch;
		++pending->committedCount;
		pending->lastOutcome = BatchEditOutcome::Committed;
		pending->lastMessage = message;
		return BatchEditOutcome::Committed;
	}
}

namespace GL_EDITOR
{
	// --- field metadata ---------------------------------------------------

	BatchEditGroup batchEditGroup(BatchEditField field)
	{
		if (field <= BatchEditField::Scale)
		{
			return BatchEditGroup::Transform;
		}
		if (field <= BatchEditField::LightCastShadow)
		{
			return BatchEditGroup::Light;
		}
		return BatchEditGroup::Camera;
	}

	BatchFieldKind batchEditFieldKind(BatchEditField field)
	{
		switch (field)
		{
		case BatchEditField::Location:
		case BatchEditField::Rotation:
		case BatchEditField::Scale:
		case BatchEditField::LightColor:
			return BatchFieldKind::Vector3;
		case BatchEditField::LightCastShadow:
			return BatchFieldKind::Bool;
		default:
			return BatchFieldKind::Float;
		}
	}

	const char* batchEditFieldName(BatchEditField field)
	{
		switch (field)
		{
		case BatchEditField::Location: return "Location";
		case BatchEditField::Rotation: return "Rotation";
		case BatchEditField::Scale: return "Scale";
		case BatchEditField::LightColor: return "Color";
		case BatchEditField::LightIntensity: return "Intensity";
		case BatchEditField::LightSpecularIntensity: return "Specular Intensity";
		case BatchEditField::LightK0: return "k0";
		case BatchEditField::LightK1: return "k1";
		case BatchEditField::LightK2: return "k2";
		case BatchEditField::LightCastShadow: return "Cast Shadow";
		case BatchEditField::CameraFov: return "Fov";
		case BatchEditField::CameraAspect: return "Aspect";
		case BatchEditField::CameraNear: return "Near";
		case BatchEditField::CameraFar: return "Far";
		default: return "Unknown";
		}
	}

	const char* batchEditFieldPath(BatchEditField field)
	{
		switch (field)
		{
		case BatchEditField::Location: return "Transform.Location";
		case BatchEditField::Rotation: return "Transform.Rotation";
		case BatchEditField::Scale: return "Transform.Scale";
		case BatchEditField::LightColor: return "Light.Color";
		case BatchEditField::LightIntensity: return "Light.Intensity";
		case BatchEditField::LightSpecularIntensity: return "Light.SpecularIntensity";
		case BatchEditField::LightK0: return "Light.k0";
		case BatchEditField::LightK1: return "Light.k1";
		case BatchEditField::LightK2: return "Light.k2";
		case BatchEditField::LightCastShadow: return "Light.CastShadow";
		case BatchEditField::CameraFov: return "Camera.Fov";
		case BatchEditField::CameraAspect: return "Camera.Aspect";
		case BatchEditField::CameraNear: return "Camera.Near";
		case BatchEditField::CameraFar: return "Camera.Far";
		default: return "Unknown";
		}
	}

	const char* batchEditGroupName(BatchEditGroup group)
	{
		switch (group)
		{
		case BatchEditGroup::Transform: return "Transform";
		case BatchEditGroup::Light: return "Light";
		case BatchEditGroup::Camera: return "Camera";
		default: return "Unknown";
		}
	}

	const char* batchEditOutcomeName(BatchEditOutcome outcome)
	{
		switch (outcome)
		{
		case BatchEditOutcome::None: return "none";
		case BatchEditOutcome::Staged: return "staged";
		case BatchEditOutcome::Committed: return "committed";
		case BatchEditOutcome::Unchanged: return "unchanged";
		case BatchEditOutcome::Invalid: return "invalid";
		case BatchEditOutcome::Stale: return "stale";
		case BatchEditOutcome::Failed: return "failed";
		case BatchEditOutcome::Discarded: return "discarded";
		default: return "unknown";
		}
	}

	// --- target collection ------------------------------------------------

	BatchEditTargetSet collectBatchEditTargets(
		const SelectionContext& selection,
		GLengine::World* world,
		const EditCommandStack* commands,
		bool engineWorldEditable,
		DocumentGeneration generation)
	{
		BatchEditTargetSet set{};
		const bool generationMatches = selection.documentGeneration == generation;

		auto classify = [&](BatchEditTarget& target)
		{
			target.readOnly = true;
			target.transformWritable = false;
			target.lightWritable = false;
			target.cameraWritable = false;
			if (world == nullptr)
			{
				target.readOnlyReason = "no World is attached";
				return;
			}
			if (!generationMatches)
			{
				target.readOnlyReason = "selection belongs to an older document generation";
				return;
			}
			if (commands == nullptr)
			{
				target.readOnlyReason = "no command stack";
				return;
			}
			if (!engineWorldEditable)
			{
				target.readOnlyReason = "the World is read-only";
				return;
			}
			if (target.component == nullptr)
			{
				target.readOnlyReason = "not mapped to a SceneComponent";
				return;
			}
			const GLengine::Actor* owner = target.component->getOwner();
			if (owner == nullptr || owner->getWorld() != world)
			{
				target.readOnlyReason = "component is not part of the current World";
				return;
			}
			target.transformWritable = legacyObjectForSceneComponent(*target.component) != nullptr;
			target.lightWritable = target.light != nullptr;
			target.cameraWritable = target.camera != nullptr;
			if (target.transformWritable || target.lightWritable || target.cameraWritable)
			{
				target.readOnly = false;
				target.readOnlyReason.clear();
				return;
			}
			if (dynamic_cast<GLengine::LightComponent*>(target.component) != nullptr)
			{
				target.readOnlyReason = "no bound Light";
			}
			else if (dynamic_cast<GLengine::CameraComponent*>(target.component) != nullptr)
			{
				target.readOnlyReason = "no bound Camera";
			}
			else
			{
				target.readOnlyReason = "no legacy render mirror, bound Light or bound Camera";
			}
		};

		if (selection.kind == SelectionKind::Object)
		{
			std::vector<GLengine::SceneComponent*> components{};
			if (world != nullptr)
			{
				if (GLengine::Level* level = world->getPersistentLevel())
				{
					for (const std::unique_ptr<GLengine::Actor>& actor : level->getActors())
					{
						if (!actor)
						{
							continue;
						}
						for (const std::unique_ptr<GLengine::ActorComponent>& candidate : actor->getComponents())
						{
							if (auto* sceneComponent = dynamic_cast<GLengine::SceneComponent*>(candidate.get()))
							{
								components.push_back(sceneComponent);
							}
						}
					}
				}
			}
			const std::vector<std::shared_ptr<GLframework::Object>> objects = getSelectedObjects(selection);
			for (const std::shared_ptr<GLframework::Object>& object : objects)
			{
				BatchEditTarget target{};
				if (object)
				{
					target.label = getObjectDisplayName(object);
					target.typeName = getObjectTypeName(object);
				}
				GLengine::SceneComponent* matched = nullptr;
				if (object)
				{
					for (GLengine::SceneComponent* candidate : components)
					{
						const std::shared_ptr<GLframework::Object> mirror = legacyObjectForSceneComponent(*candidate);
						if (mirror.get() == object.get())
						{
							matched = candidate;
							break;
						}
					}
				}
				if (matched != nullptr)
				{
					target.component = matched;
					target.persistentId = matched->getPersistentId();
					if (auto* lightComponent = dynamic_cast<GLengine::LightComponent*>(matched))
					{
						if (lightComponent->getLight() != nullptr)
						{
							target.light = lightComponent;
						}
					}
					if (auto* cameraComponent = dynamic_cast<GLengine::CameraComponent*>(matched))
					{
						if (cameraComponent->getCamera() != nullptr)
						{
							target.camera = cameraComponent;
						}
					}
				}
				classify(target);
				set.targets.push_back(std::move(target));
			}
		}
		else if (selection.kind == SelectionKind::Component)
		{
			const std::vector<GLengine::ActorComponent*> selected = getSelectedComponents(selection);
			for (GLengine::ActorComponent* raw : selected)
			{
				BatchEditTarget target{};
				auto* sceneComponent = dynamic_cast<GLengine::SceneComponent*>(raw);
				if (raw != nullptr)
				{
					target.label = raw->getName();
				}
				if (sceneComponent != nullptr)
				{
					target.typeName = sceneComponentTypeName(*sceneComponent);
					if (target.label.empty())
					{
						target.label = std::string(target.typeName) + " #" + std::to_string(set.targets.size());
					}
					target.component = sceneComponent;
					target.persistentId = sceneComponent->getPersistentId();
					if (auto* lightComponent = dynamic_cast<GLengine::LightComponent*>(sceneComponent))
					{
						if (lightComponent->getLight() != nullptr)
						{
							target.light = lightComponent;
						}
					}
					if (auto* cameraComponent = dynamic_cast<GLengine::CameraComponent*>(sceneComponent))
					{
						if (cameraComponent->getCamera() != nullptr)
						{
							target.camera = cameraComponent;
						}
					}
				}
				else
				{
					target.typeName = "ActorComponent";
					if (target.label.empty())
					{
						target.label = "Component #" + std::to_string(set.targets.size());
					}
				}
				classify(target);
				set.targets.push_back(std::move(target));
			}
		}

		for (const BatchEditTarget& target : set.targets)
		{
			if (target.readOnly)
			{
				set.hasReadOnly = true;
				set.readOnlyLabels.push_back(target.label);
				set.readOnlyReasons.push_back(target.label + " (" + target.readOnlyReason + ")");
			}
			if (target.transformWritable)
			{
				++set.transformScope;
			}
			if (target.lightWritable && target.light != nullptr)
			{
				++set.lightScope;
				if (!lightComponentHasAttenuation(*target.light))
				{
					set.allLightAttenuated = false;
				}
			}
			if (target.cameraWritable && target.camera != nullptr)
			{
				++set.cameraScope;
				if (!cameraComponentIsPerspective(*target.camera))
				{
					set.allCamerasPerspective = false;
				}
			}
		}
		return set;
	}

	glm::vec3 readBatchFieldValue(const BatchEditTarget& target, BatchEditField field)
	{
		switch (field)
		{
		case BatchEditField::Location:
		case BatchEditField::Rotation:
		case BatchEditField::Scale:
			if (target.component == nullptr || !target.transformWritable)
			{
				return glm::vec3(0.0f);
			}
			return toGlmVec3(readRelativeTransformField(
				target.component->getRelativeTransform(),
				relativeFieldFor(field)));
		case BatchEditField::LightColor:
		case BatchEditField::LightIntensity:
		case BatchEditField::LightSpecularIntensity:
		case BatchEditField::LightK0:
		case BatchEditField::LightK1:
		case BatchEditField::LightK2:
		case BatchEditField::LightCastShadow:
			if (target.light == nullptr || !target.lightWritable)
			{
				return glm::vec3(0.0f);
			}
			return lightFieldVector(field, readLightFieldSnapshot(*target.light));
		default:
			if (target.camera == nullptr || !target.cameraWritable)
			{
				return glm::vec3(0.0f);
			}
			return cameraFieldVector(field, readCameraFieldSnapshot(*target.camera));
		}
	}

	std::vector<BatchFieldView> buildBatchEditFields(const BatchEditTargetSet& set)
	{
		std::vector<BatchFieldView> fields{};
		fields.reserve(kBatchEditFieldCount);
		const std::string readOnlyReason =
			"read-only targets: " + joinLabels(set.readOnlyReasons, 4);

		auto addGroup = [&](BatchEditGroup group, const std::vector<BatchEditField>& groupFields, bool allAttenuated, bool allPerspective)
		{
			std::size_t scope = 0;
			switch (group)
			{
			case BatchEditGroup::Transform: scope = set.transformScope; break;
			case BatchEditGroup::Light: scope = set.lightScope; break;
			case BatchEditGroup::Camera: scope = set.cameraScope; break;
			default: break;
			}
			for (BatchEditField field : groupFields)
			{
				BatchFieldView view{};
				view.group = group;
				view.field = field;
				view.label = batchEditFieldName(field);
				view.applicableCount = scope;
				if (set.hasReadOnly)
				{
					view.available = false;
					view.unavailableReason = readOnlyReason;
					fields.push_back(std::move(view));
					continue;
				}
				if (scope < 2)
				{
					view.available = false;
					view.unavailableReason = scope == 0
						? std::string("no writable ") + batchEditGroupName(group) + " targets"
						: std::string("needs at least two writable ") + batchEditGroupName(group) + " targets";
					fields.push_back(std::move(view));
					continue;
				}
				if ((field == BatchEditField::LightK0 || field == BatchEditField::LightK1 || field == BatchEditField::LightK2) && !allAttenuated)
				{
					view.available = false;
					view.unavailableReason = "k0/k1/k2 need PointLight on every target";
					fields.push_back(std::move(view));
					continue;
				}
				if ((field == BatchEditField::CameraFov || field == BatchEditField::CameraAspect) && !allPerspective)
				{
					view.available = false;
					view.unavailableReason = "Fov/Aspect need PerspectiveCamera on every target";
					fields.push_back(std::move(view));
					continue;
				}
				bool first = true;
				bool mixed = false;
				glm::vec3 firstValue{ 0.0f };
				for (const BatchEditTarget& target : set.targets)
				{
					if (!targetAppliesToField(target, field))
					{
						continue;
					}
					const glm::vec3 value = readBatchFieldValue(target, field);
					if (first)
					{
						first = false;
						firstValue = value;
					}
					else if (batchEditFieldKind(field) == BatchFieldKind::Vector3)
					{
						if (!vectorsEqual(firstValue, value))
						{
							mixed = true;
						}
					}
					else if (batchEditFieldKind(field) == BatchFieldKind::Bool)
					{
						if ((firstValue.x != 0.0f) != (value.x != 0.0f))
						{
							mixed = true;
						}
					}
					else if (std::fabs(firstValue.x - value.x) > 1.0e-6f)
					{
						mixed = true;
					}
				}
				view.available = true;
				view.mixed = mixed;
				view.value = firstValue;
				fields.push_back(std::move(view));
			}
		};

		addGroup(
			BatchEditGroup::Transform,
			{ BatchEditField::Location, BatchEditField::Rotation, BatchEditField::Scale },
			true,
			true);
		addGroup(
			BatchEditGroup::Light,
			{
				BatchEditField::LightColor,
				BatchEditField::LightIntensity,
				BatchEditField::LightSpecularIntensity,
				BatchEditField::LightK0,
				BatchEditField::LightK1,
				BatchEditField::LightK2,
				BatchEditField::LightCastShadow,
			},
			set.allLightAttenuated,
			true);
		addGroup(
			BatchEditGroup::Camera,
			{
				BatchEditField::CameraFov,
				BatchEditField::CameraAspect,
				BatchEditField::CameraNear,
				BatchEditField::CameraFar,
			},
			true,
			set.allCamerasPerspective);
		return fields;
	}

	// --- batch commands ---------------------------------------------------

	EditorBatchSetRelativeTransformCommand::EditorBatchSetRelativeTransformCommand(
		std::string label,
		GLengine::World* world,
		DocumentGeneration generation,
		std::vector<BatchTransformTarget> targets,
		Writer writer)
		: mLabel(std::move(label))
		, mWorld(world)
		, mGeneration(generation)
		, mTargets(std::move(targets))
		, mWriter(writer ? std::move(writer) : makeSceneComponentTransformWriter())
	{
	}

	GLengine::SceneComponent* EditorBatchSetRelativeTransformCommand::resolveTarget(const BatchTransformTarget& target) const
	{
		if (sharedDocumentGeneration() != mGeneration)
		{
			return nullptr;
		}
		return resolveSceneComponentTarget(mWorld, target.persistentId, target.fallback);
	}

	bool EditorBatchSetRelativeTransformCommand::write(GLengine::SceneComponent& component, const GLengine::Transform& transform) const
	{
		return mWriter ? mWriter(component, transform) : false;
	}

	CommandApplyResult EditorBatchSetRelativeTransformCommand::apply()
	{
		return applyBatch(
			mTargets,
			[this](const BatchTransformTarget& target) { return resolveTarget(target); },
			[this](GLengine::SceneComponent& component, const GLengine::Transform& transform) { return write(component, transform); },
			[](const BatchTransformTarget& target) -> const GLengine::Transform& { return target.before; },
			[](const BatchTransformTarget& target) -> const GLengine::Transform& { return target.after; },
			mFailedTargetLabel);
	}

	bool EditorBatchSetRelativeTransformCommand::undoChecked()
	{
		return undoBatch(
			mTargets,
			[this](const BatchTransformTarget& target) { return resolveTarget(target); },
			[this](GLengine::SceneComponent& component, const GLengine::Transform& transform) { return write(component, transform); },
			[](const BatchTransformTarget& target) -> const GLengine::Transform& { return target.before; });
	}

	void EditorBatchSetRelativeTransformCommand::undo()
	{
		(void)undoChecked();
	}

	std::size_t EditorBatchSetRelativeTransformCommand::byteSize() const
	{
		std::size_t bytes = sizeof(*this) + mLabel.size();
		for (const BatchTransformTarget& target : mTargets)
		{
			bytes += sizeof(BatchTransformTarget) + target.label.size() + target.persistentId.size();
		}
		return bytes;
	}

	EditorBatchSetLightFieldCommand::EditorBatchSetLightFieldCommand(
		std::string label,
		GLengine::World* world,
		DocumentGeneration generation,
		std::vector<BatchLightTarget> targets,
		Writer writer)
		: mLabel(std::move(label))
		, mWorld(world)
		, mGeneration(generation)
		, mTargets(std::move(targets))
		, mWriter(writer ? std::move(writer) : Writer(&writeLightFieldSnapshot))
	{
	}

	GLengine::LightComponent* EditorBatchSetLightFieldCommand::resolveTarget(const BatchLightTarget& target) const
	{
		if (sharedDocumentGeneration() != mGeneration)
		{
			return nullptr;
		}
		return resolveLightTarget(mWorld, target.persistentId, target.fallback);
	}

	bool EditorBatchSetLightFieldCommand::write(GLengine::LightComponent& component, const LightFieldSnapshot& snapshot) const
	{
		return mWriter ? mWriter(component, snapshot) : false;
	}

	CommandApplyResult EditorBatchSetLightFieldCommand::apply()
	{
		return applyBatch(
			mTargets,
			[this](const BatchLightTarget& target) { return resolveTarget(target); },
			[this](GLengine::LightComponent& component, const LightFieldSnapshot& snapshot) { return write(component, snapshot); },
			[](const BatchLightTarget& target) -> const LightFieldSnapshot& { return target.before; },
			[](const BatchLightTarget& target) -> const LightFieldSnapshot& { return target.after; },
			mFailedTargetLabel);
	}

	bool EditorBatchSetLightFieldCommand::undoChecked()
	{
		return undoBatch(
			mTargets,
			[this](const BatchLightTarget& target) { return resolveTarget(target); },
			[this](GLengine::LightComponent& component, const LightFieldSnapshot& snapshot) { return write(component, snapshot); },
			[](const BatchLightTarget& target) -> const LightFieldSnapshot& { return target.before; });
	}

	void EditorBatchSetLightFieldCommand::undo()
	{
		(void)undoChecked();
	}

	std::size_t EditorBatchSetLightFieldCommand::byteSize() const
	{
		std::size_t bytes = sizeof(*this) + mLabel.size();
		for (const BatchLightTarget& target : mTargets)
		{
			bytes += sizeof(BatchLightTarget) + target.label.size() + target.persistentId.size()
				+ target.before.actorName.size() + target.after.actorName.size();
		}
		return bytes;
	}

	EditorBatchSetCameraFieldCommand::EditorBatchSetCameraFieldCommand(
		std::string label,
		GLengine::World* world,
		DocumentGeneration generation,
		std::vector<BatchCameraTarget> targets,
		Writer writer)
		: mLabel(std::move(label))
		, mWorld(world)
		, mGeneration(generation)
		, mTargets(std::move(targets))
		, mWriter(writer ? std::move(writer) : Writer(&writeCameraFieldSnapshot))
	{
	}

	GLengine::CameraComponent* EditorBatchSetCameraFieldCommand::resolveTarget(const BatchCameraTarget& target) const
	{
		if (sharedDocumentGeneration() != mGeneration)
		{
			return nullptr;
		}
		return resolveCameraTarget(mWorld, target.persistentId, target.fallback);
	}

	bool EditorBatchSetCameraFieldCommand::write(GLengine::CameraComponent& component, const CameraFieldSnapshot& snapshot) const
	{
		return mWriter ? mWriter(component, snapshot) : false;
	}

	CommandApplyResult EditorBatchSetCameraFieldCommand::apply()
	{
		return applyBatch(
			mTargets,
			[this](const BatchCameraTarget& target) { return resolveTarget(target); },
			[this](GLengine::CameraComponent& component, const CameraFieldSnapshot& snapshot) { return write(component, snapshot); },
			[](const BatchCameraTarget& target) -> const CameraFieldSnapshot& { return target.before; },
			[](const BatchCameraTarget& target) -> const CameraFieldSnapshot& { return target.after; },
			mFailedTargetLabel);
	}

	bool EditorBatchSetCameraFieldCommand::undoChecked()
	{
		return undoBatch(
			mTargets,
			[this](const BatchCameraTarget& target) { return resolveTarget(target); },
			[this](GLengine::CameraComponent& component, const CameraFieldSnapshot& snapshot) { return write(component, snapshot); },
			[](const BatchCameraTarget& target) -> const CameraFieldSnapshot& { return target.before; });
	}

	void EditorBatchSetCameraFieldCommand::undo()
	{
		(void)undoChecked();
	}

	std::size_t EditorBatchSetCameraFieldCommand::byteSize() const
	{
		std::size_t bytes = sizeof(*this) + mLabel.size();
		for (const BatchCameraTarget& target : mTargets)
		{
			bytes += sizeof(BatchCameraTarget) + target.label.size() + target.persistentId.size()
				+ target.before.actorName.size() + target.after.actorName.size();
		}
		return bytes;
	}

	// --- frozen selection restore -----------------------------------------

	void restoreBatchFrozenSelection(SelectionContext& selection, const BatchFrozenSelection& frozen)
	{
		selection.kind = frozen.kind;
		selection.selectedObject = frozen.primaryObject;
		selection.selectedShadow = frozen.shadow;
		selection.selectedCamera = frozen.camera;
		selection.selectedActor = frozen.actor;
		selection.selectedComponent = frozen.components.empty() ? nullptr : frozen.components.back();
		selection.selectedComponents = frozen.components;
		selection.selectedAssetHandle = frozen.assetHandle;
		selection.label = frozen.label;
		selection.objectSelection.clear(SelectionSource::Script);
		if (frozen.kind == SelectionKind::Object)
		{
			for (const std::shared_ptr<GLframework::Object>& object : frozen.orderedObjects)
			{
				if (object)
				{
					selection.objectSelection.toggleObject(object, SelectionSource::Script);
				}
			}
			if (const std::shared_ptr<GLframework::Object> primary = selection.objectSelection.primaryObject())
			{
				selection.selectedObject = primary;
			}
		}
		selection.selectionVersion = frozen.selectionVersion;
		selection.documentGeneration = frozen.documentGeneration;
	}

	// --- Inspector staging / commit ----------------------------------------

	BatchEditOutcome stagePendingBatchField(
		const BatchEditBridge& bridge,
		SelectionContext& selection,
		GLengine::World* world,
		bool engineWorldEditable,
		BatchEditField field,
		const glm::vec3& value)
	{
		PendingBatchEdit* pending = bridge.pending;
		if (pending == nullptr || bridge.commands == nullptr)
		{
			return BatchEditOutcome::Invalid;
		}
		const BatchEditGroup group = batchEditGroup(field);

		if (pending->active)
		{
			if (pending->documentGeneration != sharedDocumentGeneration())
			{
				discardPendingBatchEdit(*pending);
			}
			else if (pending->selectionVersion != selection.selectionVersion)
			{
				// The selection moved on: settle the old pending edit for its
				// frozen targets first. An invalid or failed pending edit keeps
				// the frozen selection instead and refuses to start a new edit.
				const BatchEditOutcome settled = handleBatchSelectionChange(bridge, selection, world, engineWorldEditable);
				if (pending->active)
				{
					return settled;
				}
			}
			else if (pending->field != field)
			{
				const BatchEditOutcome committed = commitPendingBatchEdit(bridge);
				if (committed == BatchEditOutcome::Invalid || committed == BatchEditOutcome::Failed)
				{
					return committed;
				}
			}
		}

		if (!pending->active)
		{
			const DocumentGeneration generation = sharedDocumentGeneration();
			const BatchEditTargetSet set = collectBatchEditTargets(selection, world, bridge.commands, engineWorldEditable, generation);
			if (set.targets.empty() || set.hasReadOnly)
			{
				return BatchEditOutcome::Invalid;
			}
			std::size_t scope = 0;
			switch (group)
			{
			case BatchEditGroup::Transform: scope = set.transformScope; break;
			case BatchEditGroup::Light: scope = set.lightScope; break;
			case BatchEditGroup::Camera: scope = set.cameraScope; break;
			default: break;
			}
			if (scope < 2)
			{
				return BatchEditOutcome::Invalid;
			}
			if ((field == BatchEditField::LightK0 || field == BatchEditField::LightK1 || field == BatchEditField::LightK2) && !set.allLightAttenuated)
			{
				return BatchEditOutcome::Invalid;
			}
			if ((field == BatchEditField::CameraFov || field == BatchEditField::CameraAspect) && !set.allCamerasPerspective)
			{
				return BatchEditOutcome::Invalid;
			}
			pending->targets.clear();
			for (const BatchEditTarget& target : set.targets)
			{
				if (!targetAppliesToField(target, field))
				{
					continue;
				}
				pending->targets.push_back(freezeTargetValue(target, field));
			}
			if (pending->targets.size() < 2)
			{
				pending->targets.clear();
				return BatchEditOutcome::Invalid;
			}
			pending->active = true;
			pending->field = field;
			pending->selectionVersion = selection.selectionVersion;
			pending->documentGeneration = generation;
			pending->world = world;
			pending->selectedCount = set.targets.size();
			pending->primaryLabel = primarySelectionLabel(selection);
			pending->targetLabels.clear();
			for (const BatchEditTarget& target : set.targets)
			{
				pending->targetLabels.push_back(target.label);
			}
			pending->frozenSelection = captureFrozenSelection(selection);
			pending->requestedValue = value;
			pending->valid = true;
			pending->changed = false;
			pending->error.clear();
			pending->failedTargetLabel.clear();
			pending->lastMessage.clear();
			pending->lastOutcome = BatchEditOutcome::None;
			++pending->fieldEpoch;
		}

		for (BatchEditTargetValue& target : pending->targets)
		{
			target.afterTransform = target.beforeTransform;
			target.afterLight = target.beforeLight;
			target.afterCamera = target.beforeCamera;
			writeFieldToValue(target, field, value);
		}
		pending->requestedValue = value;

		std::string reason{};
		if (!validateBatchFieldValue(*pending, reason))
		{
			pending->valid = false;
			pending->changed = false;
			pending->error = std::string("invalid-value: ") + batchEditFieldName(field) + " (" + reason + ")";
			pending->lastOutcome = BatchEditOutcome::Invalid;
			return BatchEditOutcome::Invalid;
		}
		bool changed = false;
		for (const BatchEditTargetValue& target : pending->targets)
		{
			if (targetValueChanged(target, field))
			{
				changed = true;
				break;
			}
		}
		pending->valid = true;
		pending->changed = changed;
		pending->error.clear();
		pending->lastOutcome = BatchEditOutcome::Staged;
		return BatchEditOutcome::Staged;
	}

	BatchEditOutcome finishPendingBatchField(const BatchEditBridge& bridge, std::uint64_t fieldEpoch)
	{
		PendingBatchEdit* pending = bridge.pending;
		if (pending == nullptr)
		{
			return BatchEditOutcome::Stale;
		}
		if (!pending->active || fieldEpoch != pending->fieldEpoch)
		{
			// Late callback from an older field/selection generation: rejected
			// without reading or writing any target of the current selection.
			++pending->staleCallbackCount;
			pending->lastOutcome = BatchEditOutcome::Stale;
			return BatchEditOutcome::Stale;
		}
		if (pending->documentGeneration != sharedDocumentGeneration())
		{
			discardPendingBatchEdit(*pending);
			return BatchEditOutcome::Discarded;
		}
		if (!pending->valid)
		{
			pending->lastOutcome = BatchEditOutcome::Invalid;
			return BatchEditOutcome::Invalid;
		}
		if (!pending->changed)
		{
			discardPendingBatchEdit(*pending);
			pending->lastOutcome = BatchEditOutcome::Unchanged;
			pending->lastMessage = "Batch edit unchanged";
			return BatchEditOutcome::Unchanged;
		}
		return commitPendingBatchEditImpl(bridge);
	}

	BatchEditOutcome commitPendingBatchEdit(const BatchEditBridge& bridge)
	{
		PendingBatchEdit* pending = bridge.pending;
		if (pending == nullptr || !pending->active)
		{
			return BatchEditOutcome::None;
		}
		if (pending->documentGeneration != sharedDocumentGeneration())
		{
			discardPendingBatchEdit(*pending);
			return BatchEditOutcome::Discarded;
		}
		if (!pending->valid)
		{
			pending->lastOutcome = BatchEditOutcome::Invalid;
			return BatchEditOutcome::Invalid;
		}
		if (!pending->changed)
		{
			discardPendingBatchEdit(*pending);
			pending->lastOutcome = BatchEditOutcome::Unchanged;
			pending->lastMessage = "Batch edit unchanged";
			return BatchEditOutcome::Unchanged;
		}
		return commitPendingBatchEditImpl(bridge);
	}

	bool discardPendingBatchEdit(PendingBatchEdit& pending)
	{
		const bool wasActive = pending.active;
		pending.active = false;
		pending.valid = true;
		pending.changed = false;
		pending.error.clear();
		pending.requestedValue = glm::vec3(0.0f);
		pending.targets.clear();
		pending.frozenSelection = BatchFrozenSelection{};
		pending.world = nullptr;
		++pending.fieldEpoch;
		if (wasActive)
		{
			pending.lastOutcome = BatchEditOutcome::Discarded;
			pending.lastMessage = "Batch edit discarded";
		}
		return wasActive;
	}

	bool discardPendingBatchEdit(const BatchEditBridge& bridge)
	{
		if (bridge.pending == nullptr)
		{
			return false;
		}
		return discardPendingBatchEdit(*bridge.pending);
	}

	BatchEditOutcome handleBatchSelectionChange(
		const BatchEditBridge& bridge,
		SelectionContext& selection,
		GLengine::World* world,
		bool engineWorldEditable)
	{
		(void)world;
		(void)engineWorldEditable;
		PendingBatchEdit* pending = bridge.pending;
		if (pending == nullptr || !pending->active)
		{
			return BatchEditOutcome::None;
		}
		if (pending->documentGeneration != sharedDocumentGeneration())
		{
			discardPendingBatchEdit(*pending);
			return BatchEditOutcome::Discarded;
		}
		if (pending->selectionVersion == selection.selectionVersion)
		{
			return BatchEditOutcome::None;
		}
		if (!pending->valid)
		{
			// Invalid input keeps the frozen selection and the error so the
			// user can correct the value.
			restoreBatchFrozenSelection(selection, pending->frozenSelection);
			pending->lastOutcome = BatchEditOutcome::Invalid;
			return BatchEditOutcome::Invalid;
		}
		if (!pending->changed)
		{
			discardPendingBatchEdit(*pending);
			pending->lastOutcome = BatchEditOutcome::Unchanged;
			pending->lastMessage = "Batch edit unchanged";
			return BatchEditOutcome::Unchanged;
		}
		const BatchFrozenSelection frozen = pending->frozenSelection;
		const BatchEditOutcome outcome = commitPendingBatchEditImpl(bridge);
		if (outcome == BatchEditOutcome::Failed || outcome == BatchEditOutcome::Invalid)
		{
			// Commit refused: keep the frozen selection and the pending value so
			// the user can retry or cancel.
			restoreBatchFrozenSelection(selection, frozen);
		}
		return outcome;
	}
}
