#include "EditorPropertyCommands.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <map>
#include <set>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "../../engine/Actor.h"
#include "../../engine/ActorAdapters.h"
#include "../../engine/Level.h"
#include "../../engine/PersistentIdPolicy.h"
#include "../../engine/SceneComponent.h"
#include "../../engine/World.h"
#include "../../camera/camera.h"
#include "../../camera/perspectivecamera.h"
#include "../../framework/object.h"
#include "../../light/light.h"
#include "../../light/pointLight.h"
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
			// F6-2 (P2-3): resolve the live component by persistentId instead of
			// keeping a raw pointer, so a command recorded before a structural
			// delete keeps working after undo re-created the subtree. When the
			// id is empty (unregistered component) or the component never had a
			// world, fall back to the raw target as before.
			[target = &component,
			 generation,
			 persistentId = component.getPersistentId(),
			 world = (component.getOwner() ? component.getOwner()->getWorld() : nullptr)]() -> GLengine::SceneComponent*
			{
				if (sharedDocumentGeneration() != generation)
				{
					return nullptr;
				}
				if (persistentId.empty() || world == nullptr)
				{
					return target;
				}
				const GLengine::Level* level = world->getPersistentLevel();
				if (level == nullptr)
				{
					return nullptr;
				}
				for (const auto& actor : level->getActors())
				{
					if (!actor)
					{
						continue;
					}
					for (const auto& candidate : actor->getComponents())
					{
						auto* sceneComponent = dynamic_cast<GLengine::SceneComponent*>(candidate.get());
						if (sceneComponent != nullptr && sceneComponent->getPersistentId() == persistentId)
						{
							return sceneComponent;
						}
					}
				}
				return nullptr;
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

		struct LiveActor
		{
			GLengine::Actor* actor{ nullptr };
			const GLengine::SceneComponent* root{ nullptr };
		};

		// Ordered containers: the lookup order is deterministic independent of
		// pointer/hash values.
		std::vector<LiveActor> liveActors{};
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
				liveActors.push_back(LiveActor{ actor.get(), root });
				componentsByPersistentId[root->getPersistentId()] = root;
			}
		}

		// ISS-E41 / F6-6: a persisted row is matched to its live root component by
		// explicit persistent id first (root, then actor); only legacy rows without
		// explicit ids fall back to the deterministic scene-asset derivation
		// "<kind>:preset:scene-asset:<kind>:<id>". That is what keeps actors
		// created or duplicated by the F6 structure commands attached to their
		// rows across save/reopen, where the row id and the generated ids differ.
		const auto findRootForRow = [&](const std::string& actorPersistentId, const std::string& rootPersistentId, const char* ownerKind, int ownerId) -> const GLengine::SceneComponent*
		{
			const GLengine::SceneComponent* root = nullptr;
			if (!rootPersistentId.empty())
			{
				const auto found = componentsByPersistentId.find(rootPersistentId);
				if (found != componentsByPersistentId.end())
				{
					root = found->second;
				}
			}
			if (root == nullptr && !actorPersistentId.empty())
			{
				for (const LiveActor& live : liveActors)
				{
					if (live.actor != nullptr && live.actor->getPersistentId() == actorPersistentId)
					{
						root = live.root;
						break;
					}
				}
			}
			if (root == nullptr && rootPersistentId.empty() && actorPersistentId.empty())
			{
				const std::string legacyId = GLengine::Serialization::defaultSceneAssetRootPersistentId(ownerKind, ownerId);
				const auto found = componentsByPersistentId.find(legacyId);
				if (found != componentsByPersistentId.end())
				{
					root = found->second;
				}
			}
			if (root != nullptr && root->getOwner() != nullptr && root->getOwner()->getRootComponent() == root)
			{
				return root;
			}
			return nullptr;
		};

		std::map<const GLengine::Actor*, int> objectRowIdByActor{};
		std::map<int, const GLengine::SceneComponent*> rootByObjectRowId{};
		std::set<int> verbatimObjectRowIds{};
		std::set<int> newObjectRowIds{};
		std::set<const GLengine::Actor*> matchedActors{};
		std::map<std::string, const GLengine::SceneComponent*> liveRootByOwner{};

		const auto ownerKey = [](const char* ownerKind, int ownerId)
		{
			return std::string(ownerKind) + "#" + std::to_string(ownerId);
		};
		const auto writeExplicitActorId = [](std::string& field, const GLengine::Actor* actor, const char* ownerKind, int rowId)
		{
			const std::string liveId = actor != nullptr ? actor->getPersistentId() : std::string{};
			field = (!liveId.empty() && liveId != GLengine::Serialization::defaultSceneAssetActorPersistentId(ownerKind, rowId))
				? liveId : std::string{};
		};
		const auto writeExplicitRootId = [](std::string& field, const GLengine::SceneComponent* root, const char* ownerKind, int rowId)
		{
			const std::string liveId = root != nullptr ? root->getPersistentId() : std::string{};
			field = (!liveId.empty() && liveId != GLengine::Serialization::defaultSceneAssetRootPersistentId(ownerKind, rowId))
				? liveId : std::string{};
		};
		const auto resolveParentRowId = [&](const GLengine::SceneComponent* root, const GLengine::Actor* actor, int legacyParent) -> int
		{
			const GLengine::SceneComponent* parentComponent = root->getParent();
			const GLengine::Actor* parentActor = parentComponent != nullptr ? parentComponent->getOwner() : nullptr;
			if (parentActor != nullptr && parentActor != actor)
			{
				const auto found = objectRowIdByActor.find(parentActor);
				if (found != objectRowIdByActor.end())
				{
					return found->second;
				}
			}
			// A legacy parent that points at a row kept verbatim (a class the
			// builder never instantiated) is left alone: the live tree says nothing
			// about it, and F6 reparenting only targets live actors.
			if (parentActor == nullptr && legacyParent != 0 && verbatimObjectRowIds.find(legacyParent) != verbatimObjectRowIds.end())
			{
				return legacyParent;
			}
			return 0;
		};

		// ISS-E41 / F6-6: object rows are the persistence authority for actors.
		// Matched rows are synchronised below, supported rows whose actor is gone
		// from the World are dropped (F6 delete), and unmatched live actors are
		// appended with the next free id. Rows of unsupported classes stay verbatim
		// and count as missing (the builder never instantiated them).
		const auto isSupportedObjectClass = [](const std::string& className)
		{
			return className == "Object" || className == "Actor" || className == "Mesh" || className == "MeshActor";
		};
		std::vector<GLengine::Serialization::SceneAssetObject> keptObjects{};
		keptObjects.reserve(asset.objects.size() + liveActors.size());
		for (GLengine::Serialization::SceneAssetObject& object : asset.objects)
		{
			const GLengine::SceneComponent* root = findRootForRow(object.actorPersistentId, object.rootPersistentId, "object", object.id);
			const GLengine::Actor* actor = root != nullptr ? root->getOwner() : nullptr;
			if (root != nullptr && actor != nullptr && matchedActors.find(actor) == matchedActors.end())
			{
				matchedActors.insert(actor);
				objectRowIdByActor[actor] = object.id;
				rootByObjectRowId[object.id] = root;
				liveRootByOwner[ownerKey("object", object.id)] = root;
				keptObjects.push_back(object);
				++stats.objectsSynced;
				continue;
			}
			if (!isSupportedObjectClass(object.className))
			{
				verbatimObjectRowIds.insert(object.id);
				keptObjects.push_back(object);
				++stats.objectsMissing;
				continue;
			}
			// F6 deletion: the actor is gone from the World (or the row duplicates
			// an already matched actor), so the row and its component rows go too.
			++stats.objectsRemoved;
		}

		struct MeshRowSource
		{
			int rowId{ 0 };
			std::string actorName{};
			const void* geometry{ nullptr };
			const void* material{ nullptr };
			int geometryId{ 0 };
			int materialId{ 0 };
		};
		std::vector<MeshRowSource> meshRowSources{};
		const auto rememberMeshRow = [&](const GLengine::Serialization::SceneAssetObject& row, const GLengine::SceneComponent* root)
		{
			const auto* meshComponent = dynamic_cast<const GLengine::MeshComponent*>(root);
			if (meshComponent == nullptr)
			{
				return;
			}
			const std::shared_ptr<GLframework::Mesh>& mesh = meshComponent->getMesh();
			if (!mesh)
			{
				return;
			}
			MeshRowSource source{};
			source.rowId = row.id;
			source.actorName = row.name;
			source.geometry = mesh->getGeometry().get();
			source.material = mesh->getMaterial().get();
			source.geometryId = row.geometry;
			source.materialId = row.material;
			meshRowSources.push_back(std::move(source));
		};
		for (const GLengine::Serialization::SceneAssetObject& object : keptObjects)
		{
			const auto rootFound = rootByObjectRowId.find(object.id);
			if (rootFound != rootByObjectRowId.end())
			{
				rememberMeshRow(object, rootFound->second);
			}
		}

		int maxObjectId = 0;
		for (const GLengine::Serialization::SceneAssetObject& object : asset.objects)
		{
			maxObjectId = std::max(maxObjectId, object.id);
		}
		int nextObjectId = maxObjectId + 1;
		if (asset.hasIds && asset.ids.nextObject > nextObjectId)
		{
			nextObjectId = asset.ids.nextObject;
		}
		for (const LiveActor& live : liveActors)
		{
			const GLengine::Actor* actor = live.actor;
			const GLengine::SceneComponent* root = live.root;
			if (actor == nullptr || root == nullptr || matchedActors.find(actor) != matchedActors.end())
			{
				continue;
			}
			// Light and Camera actors belong to [scene.light.N] / [scene.camera.N]
			// rows, which this path does not create; an object row would rebuild
			// them as plain actors and drop their typed component.
			if (dynamic_cast<const GLengine::LightComponent*>(root) != nullptr
				|| dynamic_cast<const GLengine::CameraComponent*>(root) != nullptr)
			{
				continue;
			}
			// Only actors created through the F6 structure path (or carrying an
			// explicit editor-created id) belong to the document being saved.
			// Other live actors are runtime / probe scaffolding the document
			// never owned and must not be appended as new rows.
			const auto isEditorCreatedId = [](const std::string& persistentId)
			{
				return persistentId.rfind("actor:editor-created:", 0) == 0
					|| persistentId.rfind("component:editor-created:", 0) == 0;
			};
			if (!isEditorCreatedId(actor->getPersistentId()) && !isEditorCreatedId(root->getPersistentId()))
			{
				continue;
			}
			GLengine::Serialization::SceneAssetObject row{};
			row.id = nextObjectId++;
			row.name = actor->getName();
			row.castShadow = true;
			if (const auto* meshComponent = dynamic_cast<const GLengine::MeshComponent*>(root))
			{
				row.className = "Mesh";
				const std::shared_ptr<GLframework::Mesh>& mesh = meshComponent->getMesh();
				if (mesh)
				{
					row.castShadow = mesh->getCastShadow();
					const void* geometry = mesh->getGeometry().get();
					const void* material = mesh->getMaterial().get();
					// WA rework A03: inherit geometry/material references only from
					// complete, unambiguous evidence. Geometry-only, material-only and
					// stripped " Copy" name matches are no longer enough on their own:
					// a pointer that matches no row, a pointer that matches several rows,
					// geometry and material pointing at different rows, or a name suffix
					// that disagrees with (or cannot disambiguate) the pointer-selected
					// row all reject the binding and leave the row unbound (geometry=0,
					// material=0) with a diagnostic instead of guessing.
					std::vector<const MeshRowSource*> geometryMatches{};
					std::vector<const MeshRowSource*> materialMatches{};
					if (geometry != nullptr)
					{
						for (const MeshRowSource& source : meshRowSources)
						{
							if (source.geometry == geometry)
							{
								geometryMatches.push_back(&source);
							}
						}
					}
					if (material != nullptr)
					{
						for (const MeshRowSource& source : meshRowSources)
						{
							if (source.material == material)
							{
								materialMatches.push_back(&source);
							}
						}
					}
					std::string strippedName = actor->getName();
					bool hadCopySuffix = false;
					while (strippedName.size() > 5 && strippedName.compare(strippedName.size() - 5, 5, " Copy") == 0)
					{
						strippedName.erase(strippedName.size() - 5);
						hadCopySuffix = true;
					}
					const MeshRowSource* chosen = nullptr;
					std::string rejectReason{};
					if (geometry != nullptr && geometryMatches.empty())
					{
						rejectReason = "geometry pointer matches no source row";
					}
					else if (geometry != nullptr && geometryMatches.size() > 1u)
					{
						rejectReason = "geometry evidence matches " + std::to_string(geometryMatches.size()) + " source rows (ambiguous)";
					}
					else if (material != nullptr && materialMatches.empty())
					{
						rejectReason = "material pointer matches no source row";
					}
					else if (material != nullptr && materialMatches.size() > 1u)
					{
						rejectReason = "material evidence matches " + std::to_string(materialMatches.size()) + " source rows (ambiguous)";
					}
					else if (geometry != nullptr && material != nullptr && geometryMatches[0]->rowId != materialMatches[0]->rowId)
					{
						rejectReason = "geometry evidence points at row " + std::to_string(geometryMatches[0]->rowId) + " ('" + geometryMatches[0]->actorName + "') but material evidence points at row " + std::to_string(materialMatches[0]->rowId) + " ('" + materialMatches[0]->actorName + "')";
					}
					else if (geometry != nullptr || material != nullptr)
					{
						const MeshRowSource* candidate = geometry != nullptr ? geometryMatches[0] : materialMatches[0];
						// A renamed copy still ends in " Copy"; its suffix must agree with
						// the row the pointers selected, otherwise the names crossed.
						if (hadCopySuffix && strippedName != candidate->actorName)
						{
							rejectReason = "name suffix '" + strippedName + "' does not match pointer-selected source row '" + candidate->actorName + "'";
						}
						else
						{
							chosen = candidate;
						}
					}
					else
					{
						// No pointer evidence at all. The old fallback picked the first
						// row whose name matched the stripped copy name; require the
						// suffix to exist and to match exactly one source row.
						if (!hadCopySuffix)
						{
							rejectReason = "no pointer evidence and the actor name has no ' Copy' suffix";
						}
						else
						{
							std::vector<const MeshRowSource*> nameMatches{};
							for (const MeshRowSource& source : meshRowSources)
							{
								if (source.actorName == strippedName)
								{
									nameMatches.push_back(&source);
								}
							}
							if (nameMatches.empty())
							{
								rejectReason = "name suffix '" + strippedName + "' matches no source row";
							}
							else if (nameMatches.size() > 1u)
							{
								rejectReason = "name suffix '" + strippedName + "' matches " + std::to_string(nameMatches.size()) + " source rows (ambiguous)";
							}
							else
							{
								chosen = nameMatches[0];
							}
						}
					}
					if (chosen != nullptr)
					{
						row.geometry = chosen->geometryId;
						row.material = chosen->materialId;
						++stats.meshSourcesResolved;
					}
					else
					{
						row.geometry = 0;
						row.material = 0;
						++stats.meshSourcesRejected;
						stats.meshSourceDiagnostic = actor->getName() + ": " + rejectReason;
					}
				}
			}
			else
			{
				row.className = "Object";
				if (const auto* legacyObject = dynamic_cast<const GLengine::LegacyObjectComponent*>(root))
				{
					if (legacyObject->getObject())
					{
						row.castShadow = legacyObject->getObject()->getCastShadow();
					}
				}
			}
			writeExplicitActorId(row.actorPersistentId, actor, "object", row.id);
			writeExplicitRootId(row.rootPersistentId, root, "object", row.id);
			const GLengine::Transform& transform = root->getRelativeTransform();
			row.position = transform.location;
			row.rotation = transform.rotation;
			row.scale = transform.scale;
			objectRowIdByActor[actor] = row.id;
			rootByObjectRowId[row.id] = root;
			newObjectRowIds.insert(row.id);
			liveRootByOwner[ownerKey("object", row.id)] = root;
			rememberMeshRow(row, root);
			keptObjects.push_back(std::move(row));
			++stats.objectsAdded;
		}

		// Synchronise every row that belongs to a live actor: matched legacy/F6
		// rows and the rows appended above go through the same path.
		for (GLengine::Serialization::SceneAssetObject& object : keptObjects)
		{
			const auto rootFound = rootByObjectRowId.find(object.id);
			if (rootFound == rootByObjectRowId.end() || rootFound->second == nullptr)
			{
				continue;
			}
			const GLengine::SceneComponent* root = rootFound->second;
			const GLengine::Actor* actor = root->getOwner();
			if (actor == nullptr)
			{
				continue;
			}
			if (newObjectRowIds.find(object.id) == newObjectRowIds.end() && object.name != actor->getName())
			{
				++stats.objectsRenamed;
			}
			object.name = actor->getName();
			const GLengine::Transform& transform = root->getRelativeTransform();
			object.position = transform.location;
			object.rotation = transform.rotation;
			object.scale = transform.scale;
			object.parent = resolveParentRowId(root, actor, object.parent);
			if (const auto* meshComponent = dynamic_cast<const GLengine::MeshComponent*>(root))
			{
				if (meshComponent->getMesh())
				{
					object.castShadow = meshComponent->getMesh()->getCastShadow();
				}
			}
			else if (const auto* legacyObject = dynamic_cast<const GLengine::LegacyObjectComponent*>(root))
			{
				if (legacyObject->getObject())
				{
					object.castShadow = legacyObject->getObject()->getCastShadow();
				}
			}
			writeExplicitActorId(object.actorPersistentId, actor, "object", object.id);
			writeExplicitRootId(object.rootPersistentId, root, "object", object.id);
		}
		asset.objects = std::move(keptObjects);

		int previousMaxLight = 0;
		std::vector<GLengine::Serialization::SceneAssetLight> keptLights;
		for (auto& light : asset.lights)
		{
			previousMaxLight = std::max(previousMaxLight, light.id);
			const GLengine::SceneComponent* root = findRootForRow(light.actorPersistentId, light.rootPersistentId, "light", light.id);
			const GLengine::Actor* actor = root != nullptr ? root->getOwner() : nullptr;
			if (root == nullptr || actor == nullptr || !matchedActors.insert(actor).second)
			{
				++stats.lightsMissing;
				if (light.className != "PointLight" && light.className != "DirectionalLight")
					keptLights.push_back(light);
				continue;
			}
			liveRootByOwner[ownerKey("light", light.id)] = root;
			const GLengine::Transform& transform = root->getRelativeTransform();
			light.position = transform.location;
			light.rotation = transform.rotation;
			light.name = actor->getName();
			light.parent = resolveParentRowId(root, actor, light.parent);
			writeExplicitActorId(light.actorPersistentId, actor, "light", light.id);
			writeExplicitRootId(light.rootPersistentId, root, "light", light.id);
			++stats.lightsSynced;
			keptLights.push_back(light);
		}
		asset.lights = std::move(keptLights);

		for (GLengine::Serialization::SceneAssetCamera& camera : asset.cameras)
		{
			const GLengine::SceneComponent* root = findRootForRow(camera.actorPersistentId, camera.rootPersistentId, "camera", camera.id);
			const GLengine::Actor* actor = root != nullptr ? root->getOwner() : nullptr;
			if (root != nullptr && actor != nullptr && matchedActors.insert(actor).second)
			{
				liveRootByOwner[ownerKey("camera", camera.id)] = root;
			}
		}
		stats.camerasSkipped = static_cast<int>(asset.cameras.size());

		// ISS-E39: persist non-root plain SceneComponents of actors the document
		// already owns (object/light/camera rows). The World tree is the
		// authority: every plain SceneComponent that hangs below the owner's root
		// component becomes one [scene.component.N] row in actor component order,
		// with its relative transform and its parent's persistentId (empty when
		// it is attached directly to the owner root). Typed components
		// (Mesh/Light/LegacyObject/Camera) keep their own persistence and are not
		// captured here; actors without an owner row are not persisted.
		{
			for (const GLengine::Serialization::SceneAssetComponent& existing : asset.components)
			{
				const char* namespaceName = existing.ownerKind == "object" ? "object" : (existing.ownerKind == "light" ? "light" : "camera");
				if (liveRootByOwner.find(ownerKey(namespaceName, existing.ownerId)) == liveRootByOwner.end())
				{
					++stats.componentsMissing;
				}
			}

			std::vector<GLengine::Serialization::SceneAssetComponent> rebuiltComponents{};
			const auto appendComponents = [&](const std::string& ownerKind, int ownerId, const char* namespaceName)
			{
				const auto found = liveRootByOwner.find(ownerKey(namespaceName, ownerId));
				if (found == liveRootByOwner.end() || found->second == nullptr)
				{
					return;
				}
				const GLengine::SceneComponent* root = found->second;
				const GLengine::Actor* actor = root->getOwner();
				if (actor == nullptr)
				{
					return;
				}
				for (const std::unique_ptr<GLengine::ActorComponent>& candidate : actor->getComponents())
				{
					auto* component = dynamic_cast<GLengine::SceneComponent*>(candidate.get());
					if (component == nullptr || component == root || component->getPersistentId().empty())
					{
						continue;
					}
					if (dynamic_cast<GLengine::MeshComponent*>(component) != nullptr
						|| dynamic_cast<GLengine::LightComponent*>(component) != nullptr
						|| dynamic_cast<GLengine::LegacyObjectComponent*>(component) != nullptr
						|| dynamic_cast<GLengine::CameraComponent*>(component) != nullptr)
					{
						continue;
					}
					GLengine::Serialization::SceneAssetComponent row{};
					row.ownerKind = ownerKind;
					row.ownerId = ownerId;
					row.persistentId = component->getPersistentId();
					const GLengine::SceneComponent* parent = component->getParent();
					row.parentPersistentId = (parent != nullptr && parent != root) ? parent->getPersistentId() : std::string();
					row.name = component->getName();
					const GLengine::Transform& transform = component->getRelativeTransform();
					row.position = transform.location;
					row.rotation = transform.rotation;
					row.scale = transform.scale;
					rebuiltComponents.push_back(std::move(row));
				}
			};
			for (const GLengine::Serialization::SceneAssetObject& object : asset.objects) { appendComponents("object", object.id, "object"); }
			for (const GLengine::Serialization::SceneAssetLight& light : asset.lights) { appendComponents("light", light.id, "light"); }
			for (const GLengine::Serialization::SceneAssetCamera& camera : asset.cameras) { appendComponents("camera", camera.id, "camera"); }
			int nextIndex = 1;
			for (GLengine::Serialization::SceneAssetComponent& row : rebuiltComponents)
			{
				row.index = nextIndex++;
			}
			stats.componentsSynced = static_cast<int>(rebuiltComponents.size());
			asset.components = std::move(rebuiltComponents);
		}

		// [scene.ids] high-water marks: keep a declared mark that is already ahead
		// of every row, otherwise move it past the largest live id. Deleting the
		// row with the largest id therefore never recycles that id.
		{
			int maxObjectId2 = maxObjectId;
			for (const GLengine::Serialization::SceneAssetObject& object : asset.objects) { maxObjectId2 = std::max(maxObjectId2, object.id); }
			int maxLightId = previousMaxLight;
			for (const GLengine::Serialization::SceneAssetLight& light : asset.lights) { maxLightId = std::max(maxLightId, light.id); }
			int maxCameraId = 0;
			for (const GLengine::Serialization::SceneAssetCamera& camera : asset.cameras) { maxCameraId = std::max(maxCameraId, camera.id); }
			const int declaredObject = asset.hasIds ? asset.ids.nextObject : 0;
			const int declaredLight = asset.hasIds ? asset.ids.nextLight : 0;
			const int declaredCamera = asset.hasIds ? asset.ids.nextCamera : 0;
			const auto highWater = [](int declared, int maximum)
			{
				const int fromLive = maximum + 1;
				if (declared > fromLive)
				{
					return declared;
				}
				return fromLive > 0 ? fromLive : 1;
			};
			asset.hasIds = true;
			asset.ids.nextObject = highWater(declaredObject, maxObjectId2);
			asset.ids.nextLight = highWater(declaredLight, maxLightId);
			asset.ids.nextCamera = highWater(declaredCamera, maxCameraId);
		}
		return stats;
	}

	// ---------------------------------------------------------------------
	// F4-4 / F4-5: Light and Camera property commands.
	//
	// The engine's Light exposes one colour (diffuse), an intensity, a specular
	// intensity, a cast-shadow flag and (PointLight only) k0/k1/k2. The engine's
	// Camera exposes position/up/right/near/far and (PerspectiveCamera only)
	// fov/aspect. Those are exactly the fields the [scene.light.N] /
	// [scene.camera.N] sections persist.
	// ---------------------------------------------------------------------
	namespace
	{
		bool finiteFloat(float value)
		{
			return std::isfinite(value);
		}

		bool finiteVec3(const glm::vec3& value)
		{
			return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
		}

		bool floatNear(float lhs, float rhs, float epsilon)
		{
			return std::fabs(lhs - rhs) <= epsilon;
		}

		bool vec3Near(const glm::vec3& lhs, const glm::vec3& rhs, float epsilon)
		{
			return floatNear(lhs.x, rhs.x, epsilon) && floatNear(lhs.y, rhs.y, epsilon) && floatNear(lhs.z, rhs.z, epsilon);
		}

		unsigned int lightFieldBit(std::size_t index)
		{
			return 1u << static_cast<unsigned int>(index);
		}

		unsigned int cameraFieldBit(std::size_t index)
		{
			return 1u << static_cast<unsigned int>(index);
		}

		bool vec3HasLength(const glm::vec3& value)
		{
			const float lengthSquared = value.x * value.x + value.y * value.y + value.z * value.z;
			return std::isfinite(lengthSquared) && lengthSquared > 1.0e-12f;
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

		GLengine::LightComponent* resolveLightTarget(
			GLengine::LightComponent* fallback,
			const std::string& persistentId,
			GLengine::World* world)
		{
			if (persistentId.empty() || world == nullptr)
			{
				return fallback;
			}
			return findLightComponentByPersistentId(*world, persistentId);
		}

		GLengine::CameraComponent* resolveCameraTarget(
			GLengine::CameraComponent* fallback,
			const std::string& persistentId,
			GLengine::World* world)
		{
			if (persistentId.empty() || world == nullptr)
			{
				return fallback;
			}
			return findCameraComponentByPersistentId(*world, persistentId);
		}
	}

	const char* lightFieldName(LightField field)
	{
		switch (field)
		{
		case LightField::Name: return "Name";
		case LightField::Color: return "Color";
		case LightField::Intensity: return "Intensity";
		case LightField::SpecularIntensity: return "SpecularIntensity";
		case LightField::K0: return "k0";
		case LightField::K1: return "k1";
		case LightField::K2: return "k2";
		case LightField::CastShadow: return "CastShadow";
		default: return "Unknown";
		}
	}

	LightFieldSnapshot readLightFieldSnapshot(const GLengine::LightComponent& component)
	{
		LightFieldSnapshot snapshot{};
		if (const GLengine::Actor* owner = component.getOwner())
		{
			snapshot.actorName = owner->getName();
		}
		const std::shared_ptr<GLframework::Light>& light = component.getLight();
		if (!light)
		{
			return snapshot;
		}
		snapshot.color = light->getColor();
		snapshot.intensity = light->getIntensity();
		snapshot.specularIntensity = light->getSpecularIntensity();
		snapshot.castShadow = light->getCastShadow();
		if (const auto* pointLight = dynamic_cast<const GLframework::PointLight*>(light.get()))
		{
			snapshot.k0 = pointLight->getK0();
			snapshot.k1 = pointLight->getK1();
			snapshot.k2 = pointLight->getK2();
		}
		return snapshot;
	}

	bool lightComponentHasAttenuation(const GLengine::LightComponent& component)
	{
		return dynamic_cast<const GLframework::PointLight*>(component.getLight().get()) != nullptr;
	}

	bool lightFieldSnapshotIsValid(const LightFieldSnapshot& snapshot)
	{
		if (!finiteVec3(snapshot.color))
		{
			return false;
		}
		if (!finiteFloat(snapshot.intensity) || snapshot.intensity < 0.0f)
		{
			return false;
		}
		if (!finiteFloat(snapshot.specularIntensity) || snapshot.specularIntensity < 0.0f)
		{
			return false;
		}
		if (!finiteFloat(snapshot.k0) || snapshot.k0 < 0.0f || !finiteFloat(snapshot.k1) || snapshot.k1 < 0.0f ||
			!finiteFloat(snapshot.k2) || snapshot.k2 < 0.0f)
		{
			return false;
		}
		return true;
	}

	bool lightFieldSnapshotsEqual(const LightFieldSnapshot& lhs, const LightFieldSnapshot& rhs, float epsilon)
	{
		if (lhs.actorName != rhs.actorName || lhs.castShadow != rhs.castShadow)
		{
			return false;
		}
		return vec3Near(lhs.color, rhs.color, epsilon) && floatNear(lhs.intensity, rhs.intensity, epsilon) &&
			floatNear(lhs.specularIntensity, rhs.specularIntensity, epsilon) && floatNear(lhs.k0, rhs.k0, epsilon) &&
			floatNear(lhs.k1, rhs.k1, epsilon) && floatNear(lhs.k2, rhs.k2, epsilon);
	}

	unsigned int lightFieldChangeMask(const LightFieldSnapshot& before, const LightFieldSnapshot& after)
	{
		unsigned int mask = 0u;
		if (before.actorName != after.actorName)
		{
			mask |= lightFieldBit(static_cast<std::size_t>(LightField::Name));
		}
		if (!vec3Near(before.color, after.color, kFieldEpsilon))
		{
			mask |= lightFieldBit(static_cast<std::size_t>(LightField::Color));
		}
		if (!floatNear(before.intensity, after.intensity, kFieldEpsilon))
		{
			mask |= lightFieldBit(static_cast<std::size_t>(LightField::Intensity));
		}
		if (!floatNear(before.specularIntensity, after.specularIntensity, kFieldEpsilon))
		{
			mask |= lightFieldBit(static_cast<std::size_t>(LightField::SpecularIntensity));
		}
		if (!floatNear(before.k0, after.k0, kFieldEpsilon))
		{
			mask |= lightFieldBit(static_cast<std::size_t>(LightField::K0));
		}
		if (!floatNear(before.k1, after.k1, kFieldEpsilon))
		{
			mask |= lightFieldBit(static_cast<std::size_t>(LightField::K1));
		}
		if (!floatNear(before.k2, after.k2, kFieldEpsilon))
		{
			mask |= lightFieldBit(static_cast<std::size_t>(LightField::K2));
		}
		if (before.castShadow != after.castShadow)
		{
			mask |= lightFieldBit(static_cast<std::size_t>(LightField::CastShadow));
		}
		return mask;
	}

	bool writeLightFieldSnapshot(GLengine::LightComponent& component, const LightFieldSnapshot& snapshot)
	{
		if (!lightFieldSnapshotIsValid(snapshot))
		{
			return false;
		}
		const std::shared_ptr<GLframework::Light>& light = component.getLight();
		if (!light)
		{
			return false;
		}
		if (GLengine::Actor* owner = component.getOwner())
		{
			owner->setName(snapshot.actorName);
		}
		light->setColor(snapshot.color);
		light->setIntensity(snapshot.intensity);
		light->setSpecularIntensity(snapshot.specularIntensity);
		light->setCastShadow(snapshot.castShadow);
		if (auto* pointLight = dynamic_cast<GLframework::PointLight*>(light.get()))
		{
			pointLight->setK(snapshot.k2, snapshot.k1, snapshot.k0);
		}
		return true;
	}

	SetLightFieldCommand::SetLightFieldCommand(
		std::string label,
		Resolver resolver,
		Writer writer,
		LightFieldSnapshot beforeSnapshot,
		LightFieldSnapshot afterSnapshot)
		: mLabel(std::move(label))
		, mResolver(std::move(resolver))
		, mWriter(std::move(writer))
		, mBeforeSnapshot(std::move(beforeSnapshot))
		, mAfterSnapshot(std::move(afterSnapshot))
	{
	}

	unsigned int SetLightFieldCommand::changedFieldMask() const
	{
		return lightFieldChangeMask(mBeforeSnapshot, mAfterSnapshot);
	}

	CommandApplyResult SetLightFieldCommand::apply()
	{
		CommandApplyResult result{};
		GLengine::LightComponent* component = mResolver ? mResolver() : nullptr;
		if (component == nullptr)
		{
			result.reason = "target-unavailable";
			return result;
		}
		if (!lightFieldSnapshotIsValid(mAfterSnapshot))
		{
			result.reason = "invalid-value";
			return result;
		}
		if (!mWriter || !mWriter(*component, mAfterSnapshot))
		{
			// F4-6: the authority must not keep a partially written value.
			writeLightFieldSnapshot(*component, mBeforeSnapshot);
			result.reason = "write-failed";
			return result;
		}
		result.ok = true;
		return result;
	}

	bool SetLightFieldCommand::undoChecked()
	{
		GLengine::LightComponent* component = mResolver ? mResolver() : nullptr;
		if (component == nullptr)
		{
			// The target was released (stale handle): there is nothing to restore.
			return true;
		}
		if (!mWriter || !mWriter(*component, mBeforeSnapshot))
		{
			// Keep stack and World consistent: restore the "after" state so the
			// failed undo leaves no partially written value behind.
			writeLightFieldSnapshot(*component, mAfterSnapshot);
			return false;
		}
		return true;
	}

	void SetLightFieldCommand::undo()
	{
		(void)undoChecked();
	}

	std::size_t SetLightFieldCommand::byteSize() const
	{
		return sizeof(*this) + mLabel.size() + mBeforeSnapshot.actorName.size() + mAfterSnapshot.actorName.size();
	}

	std::unique_ptr<SetLightFieldCommand> makeSetLightFieldCommand(
		GLengine::LightComponent& component,
		DocumentGeneration generation,
		const LightFieldSnapshot& beforeSnapshot,
		const LightFieldSnapshot& afterSnapshot)
	{
		SetLightFieldCommand::Resolver resolver =
			[target = &component,
			 generation,
			 persistentId = component.getPersistentId(),
			 world = (component.getOwner() ? component.getOwner()->getWorld() : nullptr)]() -> GLengine::LightComponent*
			{
				if (sharedDocumentGeneration() != generation)
				{
					return nullptr;
				}
				return resolveLightTarget(target, persistentId, world);
			};
		const unsigned int mask = lightFieldChangeMask(beforeSnapshot, afterSnapshot);
		std::string label = "Light ";
		bool first = true;
		for (std::size_t index = 0; index < kLightFieldCount; ++index)
		{
			if ((mask & lightFieldBit(index)) == 0)
			{
				continue;
			}
			if (!first)
			{
				label += ", ";
			}
			label += lightFieldName(static_cast<LightField>(index));
			first = false;
		}
		if (first)
		{
			label += "unchanged";
		}
		return std::make_unique<SetLightFieldCommand>(
			std::move(label),
			std::move(resolver),
			&writeLightFieldSnapshot,
			beforeSnapshot,
			afterSnapshot);
	}

	const char* cameraFieldName(CameraField field)
	{
		switch (field)
		{
		case CameraField::Name: return "Name";
		case CameraField::Position: return "Position";
		case CameraField::Up: return "Up";
		case CameraField::Right: return "Right";
		case CameraField::Fov: return "Fov";
		case CameraField::Aspect: return "Aspect";
		case CameraField::Near: return "Near";
		case CameraField::Far: return "Far";
		default: return "Unknown";
		}
	}

	bool cameraComponentIsPerspective(const GLengine::CameraComponent& component)
	{
		return dynamic_cast<const PerspectiveCamera*>(component.getCamera()) != nullptr;
	}

	CameraFieldSnapshot readCameraFieldSnapshot(const GLengine::CameraComponent& component)
	{
		CameraFieldSnapshot snapshot{};
		if (const GLengine::Actor* owner = component.getOwner())
		{
			snapshot.actorName = owner->getName();
		}
		const Camera* camera = component.getCamera();
		if (camera == nullptr)
		{
			return snapshot;
		}
		snapshot.position = camera->mPosition;
		snapshot.up = camera->mUp;
		snapshot.right = camera->mRight;
		snapshot.nearClip = camera->mNear;
		snapshot.farClip = camera->mFar;
		if (const auto* perspective = dynamic_cast<const PerspectiveCamera*>(camera))
		{
			snapshot.fov = perspective->getFovy();
			snapshot.aspect = perspective->getAspect();
		}
		return snapshot;
	}

	bool cameraFieldSnapshotIsValid(const CameraFieldSnapshot& snapshot, bool perspective)
	{
		if (!finiteVec3(snapshot.position) || !finiteVec3(snapshot.up) || !finiteVec3(snapshot.right))
		{
			return false;
		}
		if (!vec3HasLength(snapshot.up) || !vec3HasLength(snapshot.right))
		{
			return false;
		}
		if (!finiteFloat(snapshot.nearClip) || !finiteFloat(snapshot.farClip) || snapshot.nearClip <= 0.0f ||
			snapshot.farClip <= snapshot.nearClip)
		{
			return false;
		}
		if (perspective)
		{
			if (!finiteFloat(snapshot.fov) || snapshot.fov <= 0.0f || snapshot.fov >= 180.0f)
			{
				return false;
			}
			if (!finiteFloat(snapshot.aspect) || snapshot.aspect <= 0.0f)
			{
				return false;
			}
		}
		return true;
	}

	bool cameraFieldSnapshotsEqual(const CameraFieldSnapshot& lhs, const CameraFieldSnapshot& rhs, float epsilon)
	{
		if (lhs.actorName != rhs.actorName)
		{
			return false;
		}
		return vec3Near(lhs.position, rhs.position, epsilon) && vec3Near(lhs.up, rhs.up, epsilon) &&
			vec3Near(lhs.right, rhs.right, epsilon) && floatNear(lhs.fov, rhs.fov, epsilon) &&
			floatNear(lhs.aspect, rhs.aspect, epsilon) && floatNear(lhs.nearClip, rhs.nearClip, epsilon) &&
			floatNear(lhs.farClip, rhs.farClip, epsilon);
	}

	unsigned int cameraFieldChangeMask(const CameraFieldSnapshot& before, const CameraFieldSnapshot& after)
	{
		unsigned int mask = 0u;
		if (before.actorName != after.actorName)
		{
			mask |= cameraFieldBit(static_cast<std::size_t>(CameraField::Name));
		}
		if (!vec3Near(before.position, after.position, kFieldEpsilon))
		{
			mask |= cameraFieldBit(static_cast<std::size_t>(CameraField::Position));
		}
		if (!vec3Near(before.up, after.up, kFieldEpsilon))
		{
			mask |= cameraFieldBit(static_cast<std::size_t>(CameraField::Up));
		}
		if (!vec3Near(before.right, after.right, kFieldEpsilon))
		{
			mask |= cameraFieldBit(static_cast<std::size_t>(CameraField::Right));
		}
		if (!floatNear(before.fov, after.fov, kFieldEpsilon))
		{
			mask |= cameraFieldBit(static_cast<std::size_t>(CameraField::Fov));
		}
		if (!floatNear(before.aspect, after.aspect, kFieldEpsilon))
		{
			mask |= cameraFieldBit(static_cast<std::size_t>(CameraField::Aspect));
		}
		if (!floatNear(before.nearClip, after.nearClip, kFieldEpsilon))
		{
			mask |= cameraFieldBit(static_cast<std::size_t>(CameraField::Near));
		}
		if (!floatNear(before.farClip, after.farClip, kFieldEpsilon))
		{
			mask |= cameraFieldBit(static_cast<std::size_t>(CameraField::Far));
		}
		return mask;
	}

	bool writeCameraFieldSnapshot(GLengine::CameraComponent& component, const CameraFieldSnapshot& snapshot)
	{
		const bool perspective = cameraComponentIsPerspective(component);
		CameraFieldSnapshot fullSnapshot = snapshot;
		if (!perspective)
		{
			// A plain Camera does not carry fov/aspect; validate with defaults so a
			// stale fov/aspect pair from a former PerspectiveCamera never blocks it.
			fullSnapshot.fov = 45.0f;
			fullSnapshot.aspect = 16.0f / 9.0f;
		}
		if (!cameraFieldSnapshotIsValid(fullSnapshot, perspective))
		{
			return false;
		}
		Camera* camera = component.getCamera();
		if (camera == nullptr)
		{
			return false;
		}
		if (GLengine::Actor* owner = component.getOwner())
		{
			owner->setName(snapshot.actorName);
		}
		camera->mPosition = snapshot.position;
		camera->mUp = snapshot.up;
		camera->mRight = snapshot.right;
		camera->mNear = snapshot.nearClip;
		camera->mFar = snapshot.farClip;
		if (auto* perspectiveCamera = dynamic_cast<PerspectiveCamera*>(camera))
		{
			// PerspectiveCamera::setAspect is a no-op in this engine build (the
			// mAspect member is public and the projection reads it directly), so
			// the camera field command writes the members the same way the
			// serialization path does; readCameraFieldSnapshot reads them back.
			perspectiveCamera->mFovy = snapshot.fov;
			perspectiveCamera->mAspect = snapshot.aspect;
		}
		return true;
	}

	SetCameraFieldCommand::SetCameraFieldCommand(
		std::string label,
		Resolver resolver,
		Writer writer,
		CameraFieldSnapshot beforeSnapshot,
		CameraFieldSnapshot afterSnapshot)
		: mLabel(std::move(label))
		, mResolver(std::move(resolver))
		, mWriter(std::move(writer))
		, mBeforeSnapshot(std::move(beforeSnapshot))
		, mAfterSnapshot(std::move(afterSnapshot))
	{
	}

	unsigned int SetCameraFieldCommand::changedFieldMask() const
	{
		return cameraFieldChangeMask(mBeforeSnapshot, mAfterSnapshot);
	}

	CommandApplyResult SetCameraFieldCommand::apply()
	{
		CommandApplyResult result{};
		GLengine::CameraComponent* component = mResolver ? mResolver() : nullptr;
		if (component == nullptr)
		{
			result.reason = "target-unavailable";
			return result;
		}
		if (!cameraFieldSnapshotIsValid(mAfterSnapshot, cameraComponentIsPerspective(*component)))
		{
			result.reason = "invalid-value";
			return result;
		}
		if (!mWriter || !mWriter(*component, mAfterSnapshot))
		{
			// F4-6: roll the authority back to the value it had before the command.
			writeCameraFieldSnapshot(*component, mBeforeSnapshot);
			result.reason = "write-failed";
			return result;
		}
		result.ok = true;
		return result;
	}

	bool SetCameraFieldCommand::undoChecked()
	{
		GLengine::CameraComponent* component = mResolver ? mResolver() : nullptr;
		if (component == nullptr)
		{
			return true;
		}
		if (!mWriter || !mWriter(*component, mBeforeSnapshot))
		{
			writeCameraFieldSnapshot(*component, mAfterSnapshot);
			return false;
		}
		return true;
	}

	void SetCameraFieldCommand::undo()
	{
		(void)undoChecked();
	}

	std::size_t SetCameraFieldCommand::byteSize() const
	{
		return sizeof(*this) + mLabel.size() + mBeforeSnapshot.actorName.size() + mAfterSnapshot.actorName.size();
	}

	std::unique_ptr<SetCameraFieldCommand> makeSetCameraFieldCommand(
		GLengine::CameraComponent& component,
		DocumentGeneration generation,
		const CameraFieldSnapshot& beforeSnapshot,
		const CameraFieldSnapshot& afterSnapshot)
	{
		SetCameraFieldCommand::Resolver resolver =
			[target = &component,
			 generation,
			 persistentId = component.getPersistentId(),
			 world = (component.getOwner() ? component.getOwner()->getWorld() : nullptr)]() -> GLengine::CameraComponent*
			{
				if (sharedDocumentGeneration() != generation)
				{
					return nullptr;
				}
				return resolveCameraTarget(target, persistentId, world);
			};
		const unsigned int mask = cameraFieldChangeMask(beforeSnapshot, afterSnapshot);
		std::string label = "Camera ";
		bool first = true;
		for (std::size_t index = 0; index < kCameraFieldCount; ++index)
		{
			if ((mask & cameraFieldBit(index)) == 0)
			{
				continue;
			}
			if (!first)
			{
				label += ", ";
			}
			label += cameraFieldName(static_cast<CameraField>(index));
			first = false;
		}
		if (first)
		{
			label += "unchanged";
		}
		return std::make_unique<SetCameraFieldCommand>(
			std::move(label),
			std::move(resolver),
			&writeCameraFieldSnapshot,
			beforeSnapshot,
			afterSnapshot);
	}

	const LightFieldSnapshot& previewPendingLightSnapshot(
		const PendingLightEdit* pending,
		const GLengine::LightComponent& component,
		const LightFieldSnapshot& current)
	{
		if (pending == nullptr || !pending->active || pending->documentGeneration != sharedDocumentGeneration())
		{
			return current;
		}
		const bool sameTarget = pending->component == &component ||
			(!pending->targetPersistentId.empty() && pending->targetPersistentId == component.getPersistentId());
		return sameTarget ? pending->pending : current;
	}

	bool pendingLightEditIsStale(const PendingLightEdit& pending)
	{
		return pending.documentGeneration != sharedDocumentGeneration();
	}

	bool stagePendingLightSnapshot(
		const LightEditBridge& bridge,
		GLengine::LightComponent& component,
		const LightFieldSnapshot& value)
	{
		if (bridge.pending == nullptr)
		{
			return false;
		}
		PendingLightEdit& pending = *bridge.pending;
		const DocumentGeneration generation = sharedDocumentGeneration();
		if (pending.active && pendingLightEditIsStale(pending))
		{
			discardPendingLightEdit(pending);
		}
		if (pending.active && pending.component != &component)
		{
			commitPendingLightEdit(bridge);
			pending = PendingLightEdit{};
		}
		if (!pending.active)
		{
			pending.active = true;
			pending.component = &component;
			pending.targetPersistentId = component.getPersistentId();
			pending.documentGeneration = generation;
			pending.before = readLightFieldSnapshot(component);
			pending.pending = pending.before;
		}
		pending.pending = value;
		return true;
	}

	bool commitPendingLightEdit(const LightEditBridge& bridge)
	{
		if (bridge.pending == nullptr || !bridge.pending->active)
		{
			return true;
		}
		PendingLightEdit& pending = *bridge.pending;
		if (pendingLightEditIsStale(pending))
		{
			discardPendingLightEdit(pending);
			return true;
		}
		GLengine::LightComponent* component = pending.component;
		const LightFieldSnapshot before = pending.before;
		const LightFieldSnapshot after = pending.pending;
		const DocumentGeneration generation = pending.documentGeneration;
		discardPendingLightEdit(pending);
		if (component == nullptr)
		{
			return false;
		}
		if (lightFieldSnapshotsEqual(before, after))
		{
			return true;
		}
		if (bridge.commands == nullptr)
		{
			return false;
		}
		std::unique_ptr<SetLightFieldCommand> command = makeSetLightFieldCommand(*component, generation, before, after);
		const CommandApplyResult result = bridge.commands->push(std::move(command));
		return result.ok;
	}

	bool discardPendingLightEdit(PendingLightEdit& pending)
	{
		if (!pending.active)
		{
			return true;
		}
		pending = PendingLightEdit{};
		return true;
	}

	bool discardPendingLightEdit(const LightEditBridge& bridge)
	{
		if (bridge.pending == nullptr)
		{
			return false;
		}
		return discardPendingLightEdit(*bridge.pending);
	}

	const CameraFieldSnapshot& previewPendingCameraSnapshot(
		const PendingCameraEdit* pending,
		const GLengine::CameraComponent& component,
		const CameraFieldSnapshot& current)
	{
		if (pending == nullptr || !pending->active || pending->documentGeneration != sharedDocumentGeneration())
		{
			return current;
		}
		const bool sameTarget = pending->component == &component ||
			(!pending->targetPersistentId.empty() && pending->targetPersistentId == component.getPersistentId());
		return sameTarget ? pending->pending : current;
	}

	bool pendingCameraEditIsStale(const PendingCameraEdit& pending)
	{
		return pending.documentGeneration != sharedDocumentGeneration();
	}

	bool stagePendingCameraSnapshot(
		const CameraEditBridge& bridge,
		GLengine::CameraComponent& component,
		const CameraFieldSnapshot& value)
	{
		if (bridge.pending == nullptr)
		{
			return false;
		}
		PendingCameraEdit& pending = *bridge.pending;
		const DocumentGeneration generation = sharedDocumentGeneration();
		if (pending.active && pendingCameraEditIsStale(pending))
		{
			discardPendingCameraEdit(pending);
		}
		if (pending.active && pending.component != &component)
		{
			commitPendingCameraEdit(bridge);
			pending = PendingCameraEdit{};
		}
		if (!pending.active)
		{
			pending.active = true;
			pending.component = &component;
			pending.targetPersistentId = component.getPersistentId();
			pending.documentGeneration = generation;
			pending.before = readCameraFieldSnapshot(component);
			pending.pending = pending.before;
		}
		pending.pending = value;
		return true;
	}

	bool commitPendingCameraEdit(const CameraEditBridge& bridge)
	{
		if (bridge.pending == nullptr || !bridge.pending->active)
		{
			return true;
		}
		PendingCameraEdit& pending = *bridge.pending;
		if (pendingCameraEditIsStale(pending))
		{
			discardPendingCameraEdit(pending);
			return true;
		}
		GLengine::CameraComponent* component = pending.component;
		const CameraFieldSnapshot before = pending.before;
		const CameraFieldSnapshot after = pending.pending;
		const DocumentGeneration generation = pending.documentGeneration;
		discardPendingCameraEdit(pending);
		if (component == nullptr)
		{
			return false;
		}
		if (cameraFieldSnapshotsEqual(before, after))
		{
			return true;
		}
		if (bridge.commands == nullptr)
		{
			return false;
		}
		std::unique_ptr<SetCameraFieldCommand> command = makeSetCameraFieldCommand(*component, generation, before, after);
		const CommandApplyResult result = bridge.commands->push(std::move(command));
		return result.ok;
	}

	bool discardPendingCameraEdit(PendingCameraEdit& pending)
	{
		if (!pending.active)
		{
			return true;
		}
		pending = PendingCameraEdit{};
		return true;
	}

	bool discardPendingCameraEdit(const CameraEditBridge& bridge)
	{
		if (bridge.pending == nullptr)
		{
			return false;
		}
		return discardPendingCameraEdit(*bridge.pending);
	}

	void syncViewportPosition(GLengine::World& world,
		const GLengine::Serialization::SceneAssetCamera& row, const glm::vec3& position)
	{
		const auto id = row.rootPersistentId.empty()
			? GLengine::Serialization::defaultSceneAssetRootPersistentId("camera", row.id)
			: row.rootPersistentId;
		if (auto* component = findCameraComponentByPersistentId(world, id))
		{
			if (auto* camera = component->getCamera()) camera->mPosition = position;
		}
	}

	WorldPropertyWriteBackStats captureLightAndCameraFieldsIntoDocument(
		GLengine::World& world,
		GLengine::Serialization::SceneAsset& asset)
	{
		WorldPropertyWriteBackStats stats{};
		std::map<std::string, GLengine::SceneComponent*> componentsByPersistentId;
		if (GLengine::Level* level = world.getPersistentLevel())
		{
			for (const std::unique_ptr<GLengine::Actor>& actor : level->getActors())
			{
				if (!actor)
				{
					continue;
				}
				GLengine::SceneComponent* root = actor->getRootComponent();
				if (root != nullptr)
				{
					componentsByPersistentId[root->getPersistentId()] = root;
				}
			}
		}

		for (GLengine::Serialization::SceneAssetLight& light : asset.lights)
		{
			const std::string persistentId = light.rootPersistentId.empty()
				? GLengine::Serialization::defaultSceneAssetRootPersistentId("light", light.id)
				: light.rootPersistentId;
			const auto found = componentsByPersistentId.find(persistentId);
			auto* lightComponent = (found != componentsByPersistentId.end() && found->second != nullptr)
				? dynamic_cast<GLengine::LightComponent*>(found->second)
				: nullptr;
			if (lightComponent == nullptr || !lightComponent->getLight())
			{
				++stats.lightsMissing;
				continue;
			}
			const LightFieldSnapshot snapshot = readLightFieldSnapshot(*lightComponent);
			light.name = snapshot.actorName;
			light.color = GLengine::Vector3{ snapshot.color.x, snapshot.color.y, snapshot.color.z };
			light.intensity = snapshot.intensity;
			light.specularIntensity = snapshot.specularIntensity;
			light.castShadow = snapshot.castShadow;
			const bool hasAttenuation = lightComponentHasAttenuation(*lightComponent);
			if (hasAttenuation)
			{
				light.k0 = snapshot.k0;
				light.k1 = snapshot.k1;
				light.k2 = snapshot.k2;
			}
			if (light.className.empty())
			{
				light.className = hasAttenuation ? "PointLight" : "DirectionalLight";
			}
			++stats.lightsSynced;
		}

		for (GLengine::Serialization::SceneAssetCamera& camera : asset.cameras)
		{
			const std::string persistentId = camera.rootPersistentId.empty()
				? GLengine::Serialization::defaultSceneAssetRootPersistentId("camera", camera.id)
				: camera.rootPersistentId;
			const auto found = componentsByPersistentId.find(persistentId);
			auto* cameraComponent = (found != componentsByPersistentId.end() && found->second != nullptr)
				? dynamic_cast<GLengine::CameraComponent*>(found->second)
				: nullptr;
			if (cameraComponent == nullptr || cameraComponent->getCamera() == nullptr)
			{
				++stats.camerasMissing;
				continue;
			}
			const CameraFieldSnapshot snapshot = readCameraFieldSnapshot(*cameraComponent);
			camera.name = snapshot.actorName;
			camera.position = GLengine::Vector3{ snapshot.position.x, snapshot.position.y, snapshot.position.z };
			camera.up = GLengine::Vector3{ snapshot.up.x, snapshot.up.y, snapshot.up.z };
			camera.right = GLengine::Vector3{ snapshot.right.x, snapshot.right.y, snapshot.right.z };
			camera.fov = snapshot.fov;
			camera.aspect = snapshot.aspect;
			camera.nearClip = snapshot.nearClip;
			camera.farClip = snapshot.farClip;
			if (camera.className.empty())
			{
				camera.className = cameraComponentIsPerspective(*cameraComponent) ? "PerspectiveCamera" : "Camera";
			}
			++stats.camerasSynced;
		}

		return stats;
	}
}
