#include "EditorPropertyCommands.h"

#include <cmath>
#include <cstddef>
#include <map>
#include <memory>
#include <string>
#include <utility>

#include "../../engine/Actor.h"
#include "../../engine/ActorAdapters.h"
#include "../../engine/Level.h"
#include "../../engine/PersistentIdPolicy.h"
#include "../../engine/SceneComponent.h"
#include "../../engine/World.h"
#include "../../framework/object.h"
#include "../../light/light.h"
#include "../../mesh/mesh.h"

namespace GL_EDITOR
{
	namespace
	{
		constexpr float kFieldEpsilon = 1.0e-6f;
	}

	const char* relativeTransformFieldName(RelativeTransformField field)
	{
		switch (field)
		{
		case RelativeTransformField::Location: return "Location";
		case RelativeTransformField::Rotation: return "Rotation";
		case RelativeTransformField::Scale: return "Scale";
		default: return "Unknown";
		}
	}

	GLengine::Vector3 readRelativeTransformField(const GLengine::Transform& transform, RelativeTransformField field)
	{
		switch (field)
		{
		case RelativeTransformField::Location: return transform.location;
		case RelativeTransformField::Rotation: return transform.rotation;
		case RelativeTransformField::Scale: return transform.scale;
		default: return {};
		}
	}

	void writeRelativeTransformField(GLengine::Transform& transform, RelativeTransformField field, const GLengine::Vector3& value)
	{
		switch (field)
		{
		case RelativeTransformField::Location:
			transform.location = value;
			break;
		case RelativeTransformField::Rotation:
			transform.rotation = value;
			break;
		case RelativeTransformField::Scale:
			transform.scale = value;
			break;
		default:
			break;
		}
	}

	glm::vec3 toGlmVec3(const GLengine::Vector3& value)
	{
		return { value.x, value.y, value.z };
	}

	GLengine::Vector3 toEngineVector3(const glm::vec3& value)
	{
		return { value.x, value.y, value.z };
	}

	bool relativeTransformFieldEquals(const GLengine::Vector3& lhs, const GLengine::Vector3& rhs, float epsilon)
	{
		return std::fabs(lhs.x - rhs.x) <= epsilon
			&& std::fabs(lhs.y - rhs.y) <= epsilon
			&& std::fabs(lhs.z - rhs.z) <= epsilon;
	}

	bool relativeTransformsEqual(const GLengine::Transform& lhs, const GLengine::Transform& rhs, float epsilon)
	{
		return relativeTransformFieldEquals(lhs.location, rhs.location, epsilon)
			&& relativeTransformFieldEquals(lhs.rotation, rhs.rotation, epsilon)
			&& relativeTransformFieldEquals(lhs.scale, rhs.scale, epsilon);
	}

	bool hasLegacyRenderMirror(const GLengine::SceneComponent& component)
	{
		if (const auto* mesh = dynamic_cast<const GLengine::MeshComponent*>(&component))
		{
			return mesh->getMesh() != nullptr;
		}
		if (const auto* light = dynamic_cast<const GLengine::LightComponent*>(&component))
		{
			return light->getLight() != nullptr;
		}
		if (const auto* legacy = dynamic_cast<const GLengine::LegacyObjectComponent*>(&component))
		{
			return legacy->getObject() != nullptr;
		}
		return false;
	}

	bool syncLegacyRenderMirror(GLengine::SceneComponent& component, const GLengine::Transform& transform)
	{
		(void)transform;
		GLframework::Object* object = nullptr;
		bool ownsRenderObject = true;
		if (auto* mesh = dynamic_cast<GLengine::MeshComponent*>(&component))
		{
			if (!mesh->getMesh())
			{
				// The adapter exists but its render object is missing: the mirror
				// cannot follow, so report the write as failed.
				return false;
			}
			object = mesh->getMesh().get();
		}
		else if (auto* light = dynamic_cast<GLengine::LightComponent*>(&component))
		{
			if (!light->getLight())
			{
				return false;
			}
			object = light->getLight().get();
		}
		else if (auto* legacy = dynamic_cast<GLengine::LegacyObjectComponent*>(&component))
		{
			if (!legacy->getObject())
			{
				return false;
			}
			object = legacy->getObject().get();
		}
		else
		{
			// Plain SceneComponent (Object node) and camera components own no
			// legacy render object; the authority write alone is complete, but
			// their descendants may still own mirrors.
			ownsRenderObject = false;
		}

		if (ownsRenderObject && object != nullptr)
		{
			// The World SceneComponent is the authority. The render mirror is the
			// absolute world projection of the component (parent chain,
			// non-uniform scale and shear included), using the same override the
			// WorldSceneBuilder applies: writing the local TRS would drop the
			// ancestors' transforms for a nested component.
			object->setWorldMatrix(component.getWorldMatrix());
		}

		// A parent write dirties the cached world matrices of its whole subtree;
		// the mirrors are absolute overrides, so every descendant that owns one
		// must be re-synced or children would stay behind when the parent moves.
		for (GLengine::SceneComponent* child : component.getChildren())
		{
			if (child == nullptr)
			{
				continue;
			}
			if (!syncLegacyRenderMirror(*child, child->getRelativeTransform()))
			{
				return false;
			}
		}
		return true;
	}

	bool applySceneComponentRelativeTransform(GLengine::SceneComponent& component, const GLengine::Transform& transform)
	{
		const GLengine::Transform previous = component.getRelativeTransform();
		component.setRelativeTransform(transform);
		if (syncLegacyRenderMirror(component, transform))
		{
			return true;
		}

		// Failed mirror sync: restore the authority so component and mirror never
		// diverge, and let the caller surface the failure.
		component.setRelativeTransform(previous);
		syncLegacyRenderMirror(component, previous);
		return false;
	}

	SetRelativeTransformCommand::SetRelativeTransformCommand(
		std::string label,
		Resolver resolver,
		Writer writer,
		GLengine::Transform beforeTransform,
		GLengine::Transform afterTransform)
		: mLabel(std::move(label))
		, mResolver(std::move(resolver))
		, mWriter(std::move(writer))
		, mBeforeTransform(beforeTransform)
		, mAfterTransform(afterTransform)
	{
	}

	std::size_t SetRelativeTransformCommand::byteSize() const
	{
		return sizeof(*this) + mLabel.capacity();
	}

	unsigned int SetRelativeTransformCommand::changedFieldMask() const
	{
		unsigned int mask = 0;
		if (!relativeTransformFieldEquals(mBeforeTransform.location, mAfterTransform.location, kFieldEpsilon))
		{
			mask |= 1u << static_cast<unsigned int>(RelativeTransformField::Location);
		}
		if (!relativeTransformFieldEquals(mBeforeTransform.rotation, mAfterTransform.rotation, kFieldEpsilon))
		{
			mask |= 1u << static_cast<unsigned int>(RelativeTransformField::Rotation);
		}
		if (!relativeTransformFieldEquals(mBeforeTransform.scale, mAfterTransform.scale, kFieldEpsilon))
		{
			mask |= 1u << static_cast<unsigned int>(RelativeTransformField::Scale);
		}
		return mask;
	}

	bool SetRelativeTransformCommand::writeTo(GLengine::SceneComponent& component, const GLengine::Transform& transform) const
	{
		if (!mWriter)
		{
			return false;
		}
		try
		{
			return mWriter(component, transform);
		}
		catch (...)
		{
			return false;
		}
	}

	CommandApplyResult SetRelativeTransformCommand::apply()
	{
		CommandApplyResult result{};
		GLengine::SceneComponent* component = mResolver ? mResolver() : nullptr;
		if (component == nullptr)
		{
			result.reason = "target-unavailable";
			return result;
		}
		if (!writeTo(*component, mAfterTransform))
		{
			result.reason = "write-failed";
			return result;
		}
		result.ok = true;
		return result;
	}

	void SetRelativeTransformCommand::undo()
	{
		GLengine::SceneComponent* component = mResolver ? mResolver() : nullptr;
		if (component == nullptr)
		{
			// Stale generation / released world: there is nothing live to roll
			// back and the old storage must not be touched.
			return;
		}
		writeTo(*component, mBeforeTransform);
	}

	SetRelativeTransformCommand::Writer makeSceneComponentTransformWriter()
	{
		return [](GLengine::SceneComponent& component, const GLengine::Transform& transform)
		{
			return applySceneComponentRelativeTransform(component, transform);
		};
	}

	std::unique_ptr<SetRelativeTransformCommand> makeSetRelativeTransformCommand(
		GLengine::SceneComponent& component,
		DocumentGeneration generation,
		RelativeTransformField field,
		const GLengine::Transform& beforeTransform,
		const GLengine::Transform& afterTransform)
	{
		SetRelativeTransformCommand::Resolver resolver =
			[&component, generation]() -> GLengine::SceneComponent*
			{
				if (sharedDocumentGeneration() != generation)
				{
					return nullptr;
				}
				return &component;
			};
		std::string label = std::string("Transform ") + relativeTransformFieldName(field);
		return std::make_unique<SetRelativeTransformCommand>(
			std::move(label),
			std::move(resolver),
			makeSceneComponentTransformWriter(),
			beforeTransform,
			afterTransform);
	}

	RelativeTransformGesture::RelativeTransformGesture(EditCommandStack& commands, RelativeTransformField field)
		: mField(field)
		, mGesture(commands)
	{
	}

	GLengine::SceneComponent* RelativeTransformGesture::resolveTarget() const
	{
		if (mComponent == nullptr)
		{
			return nullptr;
		}
		if (sharedDocumentGeneration() != mGeneration)
		{
			return nullptr;
		}
		if (mIsAlive && !mIsAlive(mComponent))
		{
			return nullptr;
		}
		return mComponent;
	}

	CommandApplyResult RelativeTransformGesture::begin(GLengine::SceneComponent& component, const AliveTest& isAlive)
	{
		CommandApplyResult rejected{};
		if (mGesture.isActive())
		{
			rejected.reason = "gesture-active";
			return rejected;
		}

		mComponent = &component;
		mBaseTransform = component.getRelativeTransform();
		mGeneration = sharedDocumentGeneration();
		mIsAlive = isAlive;

		EditGesture::CommandFactory factory =
			[this](const glm::vec3& before, const glm::vec3& after) -> std::unique_ptr<EditCommand>
			{
				GLengine::Transform beforeTransform = mBaseTransform;
				writeRelativeTransformField(beforeTransform, mField, toEngineVector3(before));
				GLengine::Transform afterTransform = mBaseTransform;
				writeRelativeTransformField(afterTransform, mField, toEngineVector3(after));

				SetRelativeTransformCommand::Resolver resolver =
					[this]() -> GLengine::SceneComponent*
					{
						return resolveTarget();
					};
				std::string label = std::string("Transform ") + relativeTransformFieldName(mField);
				return std::make_unique<SetRelativeTransformCommand>(
					std::move(label),
					std::move(resolver),
					makeSceneComponentTransformWriter(),
					beforeTransform,
					afterTransform);
			};

		// Preview writer: every update and the rollback restore write through the
		// authority + mirror path. It deliberately does not go through the
		// resolver: a rollback must restore the begin value even when the target
		// has just been marked unavailable, as long as the storage is still live
		// (same generation).
		EditGesture::Writer writer =
			[this](const glm::vec3& value)
			{
				if (mComponent == nullptr || sharedDocumentGeneration() != mGeneration)
				{
					return;
				}
				GLengine::Transform transform = mBaseTransform;
				writeRelativeTransformField(transform, mField, toEngineVector3(value));
				applySceneComponentRelativeTransform(*mComponent, transform);
			};

		return mGesture.beginGesture(
			std::move(factory),
			std::move(writer),
			toGlmVec3(readRelativeTransformField(mBaseTransform, mField)));
	}

	CommandApplyResult RelativeTransformGesture::update(const glm::vec3& value)
	{
		return mGesture.updateGesture(value);
	}

	CommandApplyResult RelativeTransformGesture::end()
	{
		return mGesture.endGesture();
	}

	CommandApplyResult RelativeTransformGesture::cancel()
	{
		return mGesture.cancelGesture();
	}

	GLengine::Transform RelativeTransformGesture::getPreviewTransform() const
	{
		GLengine::Transform transform = mBaseTransform;
		writeRelativeTransformField(transform, mField, toEngineVector3(mGesture.getPreviewValue()));
		return transform;
	}

	const std::string& RelativeTransformGesture::getLabel() const
	{
		return mGesture.getLabel();
	}

	bool hasPendingRelativeTransformEdit(const PendingRelativeTransformEdit& pending)
	{
		return pending.active;
	}

	bool pendingRelativeTransformIsStale(const PendingRelativeTransformEdit& pending)
	{
		return pending.active && pending.documentGeneration != sharedDocumentGeneration();
	}

	glm::vec3 previewPendingRelativeTransformField(
		const PendingRelativeTransformEdit* pending,
		const GLengine::SceneComponent& component,
		RelativeTransformField field,
		const glm::vec3& currentValue)
	{
		if (pending == nullptr || !pending->active)
		{
			return currentValue;
		}
		if (pending->component != &component || pending->field != field)
		{
			return currentValue;
		}
		if (pending->documentGeneration != sharedDocumentGeneration())
		{
			return currentValue;
		}
		return toGlmVec3(readRelativeTransformField(pending->pending, field));
	}

	bool discardPendingRelativeTransformEdit(PendingRelativeTransformEdit& pending)
	{
		if (!pending.active)
		{
			return false;
		}
		pending = PendingRelativeTransformEdit{};
		return true;
	}

	bool discardPendingRelativeTransformEdit(const RelativeTransformEditBridge& bridge)
	{
		if (bridge.pending == nullptr)
		{
			return false;
		}
		return discardPendingRelativeTransformEdit(*bridge.pending);
	}

	bool stagePendingRelativeTransformField(
		const RelativeTransformEditBridge& bridge,
		GLengine::SceneComponent& component,
		RelativeTransformField field,
		const glm::vec3& value)
	{
		if (bridge.commands == nullptr || bridge.pending == nullptr)
		{
			return false;
		}

		PendingRelativeTransformEdit& pending = *bridge.pending;
		if (pending.active)
		{
			if (pendingRelativeTransformIsStale(pending))
			{
				discardPendingRelativeTransformEdit(pending);
			}
			else if (pending.component != &component || pending.field != field)
			{
				// The input moved to another field/component: settle the previous
				// value first so edits can never leak across targets.
				if (!commitPendingRelativeTransformEdit(bridge))
				{
					return false;
				}
			}
		}

		if (!pending.active)
		{
			pending.active = true;
			pending.field = field;
			pending.component = &component;
			pending.targetPersistentId = component.getPersistentId();
			pending.documentGeneration = sharedDocumentGeneration();
			pending.before = component.getRelativeTransform();
			pending.pending = pending.before;
		}

		writeRelativeTransformField(pending.pending, field, toEngineVector3(value));
		return true;
	}

	bool commitPendingRelativeTransformEdit(const RelativeTransformEditBridge& bridge)
	{
		if (bridge.commands == nullptr || bridge.pending == nullptr)
		{
			return false;
		}

		PendingRelativeTransformEdit& pending = *bridge.pending;
		if (!pending.active)
		{
			return true;
		}
		if (pendingRelativeTransformIsStale(pending))
		{
			// The document generation moved on: the staged value belongs to a
			// released world and is dropped without writing anything.
			discardPendingRelativeTransformEdit(pending);
			return true;
		}

		GLengine::SceneComponent* component = pending.component;
		if (component == nullptr)
		{
			discardPendingRelativeTransformEdit(pending);
			return false;
		}

		const GLengine::Transform before = pending.before;
		const GLengine::Transform after = pending.pending;
		const RelativeTransformField field = pending.field;
		const DocumentGeneration generation = pending.documentGeneration;
		discardPendingRelativeTransformEdit(pending);

		if (relativeTransformsEqual(before, after))
		{
			// Typed and typed back (or Enter without a change): no command, no
			// dirty bit, no undo entry.
			return true;
		}

		std::unique_ptr<SetRelativeTransformCommand> command =
			makeSetRelativeTransformCommand(*component, generation, field, before, after);
		const CommandApplyResult result = bridge.commands->push(std::move(command));
		return result.ok;
	}

	WorldTransformWriteBackStats captureWorldTransformsIntoDocument(
		GLengine::World& world,
		GLengine::Serialization::SceneAsset& asset)
	{
		WorldTransformWriteBackStats stats{};

		// Ordered container: the lookup order is deterministic independent of
		// pointer/hash values.
		std::map<std::string, const GLengine::SceneComponent*> componentsByPersistentId{};
		if (GLengine::Level* level = world.getPersistentLevel())
		{
			for (const std::unique_ptr<GLengine::Actor>& actor : level->getActors())
			{
				if (!actor)
				{
					continue;
				}
				const GLengine::SceneComponent* root = actor->getRootComponent();
				if (root == nullptr)
				{
					continue;
				}
				componentsByPersistentId[root->getPersistentId()] = root;
			}
		}

		for (GLengine::Serialization::SceneAssetObject& object : asset.objects)
		{
			const std::string idSegment = std::to_string(object.id);
			const std::string persistentId = GLengine::makePersistentId(
				"component",
				GLengine::PersistentIdSource::PresetAssigned,
				"scene-asset",
				{ "object", idSegment });
			const auto found = componentsByPersistentId.find(persistentId);
			if (found == componentsByPersistentId.end() || found->second == nullptr)
			{
				++stats.objectsMissing;
				continue;
			}
			const GLengine::Transform& transform = found->second->getRelativeTransform();
			object.position = transform.location;
			object.rotation = transform.rotation;
			object.scale = transform.scale;
			++stats.objectsSynced;
		}

		for (GLengine::Serialization::SceneAssetLight& light : asset.lights)
		{
			const std::string idSegment = std::to_string(light.id);
			const std::string persistentId = GLengine::makePersistentId(
				"component",
				GLengine::PersistentIdSource::PresetAssigned,
				"scene-asset",
				{ "light", idSegment });
			const auto found = componentsByPersistentId.find(persistentId);
			if (found == componentsByPersistentId.end() || found->second == nullptr)
			{
				++stats.lightsMissing;
				continue;
			}
			const GLengine::Transform& transform = found->second->getRelativeTransform();
			light.position = transform.location;
			light.rotation = transform.rotation;
			++stats.lightsSynced;
		}

		stats.camerasSkipped = static_cast<int>(asset.cameras.size());
		return stats;
	}
}
