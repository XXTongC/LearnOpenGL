#pragma once

// World-authority plan, W1 (identity / permission table) + W2 (single write
// path). The World entity (Actor / SceneComponent) is the authority; the
// render object is only a legacy mirror. This header is header-only so the
// editor tracks can adopt it without touching the project file.
//
// W1:
//  - WorldIndex maps a stable (generation, kind, persistentId) key to the
//    live Actor / SceneComponent, binds document rows to those keys (explicit
//    F6-6 ids or the scene-asset derived ids) and resolves a picked render
//    object through its serial id, never through a raw pointer or a name;
//  - WorldPickStamp records the commit (generation, stateRevision,
//    operationSerial) and the displayed frame (frameId, contentKey) a hit was
//    computed against; a stale frame or a stale world commit resolves to
//    Stale and must never become a write;
//  - WorldSessionAccess is the permission table: only a writable Document
//    source is editable; legacy mirrors, procedural scenes and stale keys are
//    read-only with a concrete reason.
//
// W2:
//  - WorldObjectTransformRoute is the single write path for object transform
//    fields in the Inspector: getters read the owning SceneComponent relative
//    transform, setters validate the whole value and push one
//    SetRelativeTransformCommand through the shared EditCommandStack. The
//    legacy direct Object setters are never called from the routed schema.

#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <glm/glm.hpp>

#include "../../engine/Actor.h"
#include "../../engine/ActorAdapters.h"
#include "../../engine/ActorComponent.h"
#include "../../engine/Level.h"
#include "../../engine/SceneComponent.h"
#include "../../engine/Transform.h"
#include "../../engine/World.h"
#include "../../engine/serialization/SceneAsset.h"
#include "../../framework/object.h"
#include "../../light/light.h"
#include "../../mesh/mesh.h"
#include "DocumentGeneration.h"
#include "EditCommand.h"
#include "EditorPropertyCommands.h"
#include "../inspector/PropertySchema.h"

namespace GL_EDITOR
{
	enum class WorldEntityKind : std::uint8_t
	{
		Actor = 0,
		Component = 1,
	};

	enum class WorldSceneOrigin : std::uint8_t
	{
		Document = 0,
		LegacyMirror = 1,
		Procedural = 2,
		Probe = 3,
	};

	enum class WorldResolveOutcome : std::uint8_t
	{
		Hit = 0,
		Miss = 1,
		Invalid = 2,
		Stale = 3,
		ReadOnly = 4,
	};

	inline const char* worldResolveOutcomeName(WorldResolveOutcome outcome)
	{
		switch (outcome)
		{
		case WorldResolveOutcome::Hit: return "hit";
		case WorldResolveOutcome::Miss: return "miss";
		case WorldResolveOutcome::Invalid: return "invalid";
		case WorldResolveOutcome::Stale: return "stale";
		case WorldResolveOutcome::ReadOnly: return "read-only";
		default: return "unknown";
		}
	}

	inline const char* worldSceneOriginName(WorldSceneOrigin origin)
	{
		switch (origin)
		{
		case WorldSceneOrigin::Document: return "document";
		case WorldSceneOrigin::LegacyMirror: return "legacy-mirror";
		case WorldSceneOrigin::Procedural: return "procedural";
		case WorldSceneOrigin::Probe: return "probe";
		default: return "unknown";
		}
	}

	struct WorldKey
	{
		DocumentGeneration generation{ 0 };
		WorldEntityKind kind{ WorldEntityKind::Actor };
		std::string persistentId{};

		bool valid() const
		{
			return generation != 0 && !persistentId.empty();
		}
		bool operator==(const WorldKey& other) const
		{
			return generation == other.generation
				&& kind == other.kind
				&& persistentId == other.persistentId;
		}
		bool operator!=(const WorldKey& other) const
		{
			return !(*this == other);
		}
		bool operator<(const WorldKey& other) const
		{
			if (generation != other.generation) return generation < other.generation;
			if (kind != other.kind) return static_cast<int>(kind) < static_cast<int>(other.kind);
			return persistentId < other.persistentId;
		}
	};

	struct WorldCommitStamp
	{
		DocumentGeneration generation{ 0 };
		std::uint64_t stateRevision{ 0 };
		std::uint64_t operationSerial{ 0 };
		// WA rework A04: the projection the displayed World was built from. A
		// command-state match alone is not enough: republishing the projection
		// (scene reload, geometry/material swap, ...) can keep the same
		// generation and revision while the screen projection changes, so a
		// pick/box captured against the old projection must be Stale.
		std::uint64_t projectionVersion{ 0 };

		bool operator==(const WorldCommitStamp& other) const
		{
			return generation == other.generation
				&& stateRevision == other.stateRevision
				&& operationSerial == other.operationSerial
				&& projectionVersion == other.projectionVersion;
		}
		bool operator!=(const WorldCommitStamp& other) const
		{
			return !(*this == other);
		}
	};

	inline WorldCommitStamp makeWorldCommitStamp(
		DocumentGeneration generation,
		const EditCommandStack* commands,
		std::uint64_t projectionVersion = 0
	)
	{
		WorldCommitStamp stamp{};
		stamp.generation = generation;
		stamp.stateRevision = commands ? commands->getStateRevision() : 0;
		stamp.operationSerial = commands ? commands->getOperationSerial() : 0;
		stamp.projectionVersion = projectionVersion;
		return stamp;
	}

	struct WorldPickStamp
	{
		WorldCommitStamp commit{};
		std::uint64_t frameId{ 0 };
		std::string contentKey{};
		std::uint64_t projectionVersion{ 0 };
	};

	inline WorldPickStamp makeWorldPickStamp(
		const WorldCommitStamp& commit,
		std::uint64_t frameId,
		const std::string& contentKey,
		std::uint64_t projectionVersion = 0
	)
	{
		WorldPickStamp stamp{};
		stamp.commit = commit;
		stamp.frameId = frameId;
		stamp.contentKey = contentKey;
		stamp.projectionVersion = projectionVersion;
		return stamp;
	}

	struct WorldSessionAccess
	{
		WorldSceneOrigin origin{ WorldSceneOrigin::Document };
		bool editable{ false };
		bool canSerialize{ false };
		std::string reason{};
	};

	inline WorldSessionAccess makeWorldSessionAccess(
		bool editable,
		WorldSceneOrigin origin = WorldSceneOrigin::Document,
		bool canSerialize = true,
		std::string reason = {}
	)
	{
		WorldSessionAccess access{};
		access.origin = origin;
		access.editable = editable;
		access.canSerialize = canSerialize;
		if (!editable && reason.empty())
		{
			reason = origin == WorldSceneOrigin::Document
				? "World is read-only"
				: std::string("scene source is read-only (") + worldSceneOriginName(origin) + ")";
		}
		access.reason = std::move(reason);
		return access;
	}

	struct WorldResolvedTarget
	{
		WorldResolveOutcome outcome{ WorldResolveOutcome::Miss };
		WorldKey key{};
		GLengine::Actor* actor{ nullptr };
		GLengine::SceneComponent* component{ nullptr };
		GLengine::SceneComponent* actorRoot{ nullptr };
		GLframework::Object* renderObject{ nullptr };
		std::string actorPersistentId{};
		std::string rowKey{};
		bool editable{ false };
		std::string reason{};
	};

	// W1: stable-identity index over one World commit. A snapshot is rebuilt
	// from the live World (never from cached raw pointers); entries are keyed
	// by persistent id and render objects are found by their serial id.
	class WorldIndex
	{
	public:
		struct Entry
		{
			WorldKey key{};
			GLengine::Actor* actor{ nullptr };
			GLengine::SceneComponent* component{ nullptr };
			GLengine::SceneComponent* actorRoot{ nullptr };
			GLframework::Object* renderObject{ nullptr };
			std::string actorPersistentId{};
			std::string rowKey{};
		};

		struct RowBinding
		{
			WorldKey actorKey{};
			WorldKey rootKey{};
		};

		static WorldIndex build(
			const GLengine::World& world,
			const WorldCommitStamp& commit,
			const WorldSessionAccess& access
		)
		{
			WorldIndex index{};
			index.mCommit = commit;
			index.mAccess = access;
			const GLengine::Level* level = world.getPersistentLevel();
			if (level == nullptr)
			{
				return index;
			}
			for (const auto& actorPtr : level->getActors())
			{
				GLengine::Actor* actor = actorPtr.get();
				if (actor == nullptr)
				{
					continue;
				}
				GLengine::SceneComponent* root = actor->getRootComponent();
				const std::string actorPersistentId = actor->getPersistentId();
				if (!actorPersistentId.empty())
				{
					Entry entry{};
					entry.key = WorldKey{ commit.generation, WorldEntityKind::Actor, actorPersistentId };
					entry.actor = actor;
					entry.actorRoot = root;
					entry.actorPersistentId = actorPersistentId;
					index.insertEntry(entry);
				}
				for (const auto& componentPtr : actor->getComponents())
				{
					auto* component = dynamic_cast<GLengine::SceneComponent*>(componentPtr.get());
					if (component == nullptr)
					{
						continue;
					}
					GLframework::Object* renderObject = renderObjectForComponent(component);
					WorldKey key{};
					const std::string persistentId = component->getPersistentId();
					if (!persistentId.empty())
					{
						Entry entry{};
						entry.key = WorldKey{ commit.generation, WorldEntityKind::Component, persistentId };
						entry.actor = actor;
						entry.component = component;
						entry.actorRoot = root;
						entry.renderObject = renderObject;
						entry.actorPersistentId = actorPersistentId;
						key = entry.key;
						index.insertEntry(entry);
					}
					if (renderObject != nullptr)
					{
						const std::uint64_t serial = renderObject->getSerialId();
						const auto existing = index.mObjectSerialToKey.find(serial);
						if (existing == index.mObjectSerialToKey.end())
						{
							index.mObjectSerialToKey[serial] = key;
						}
						else
						{
							// Two components claiming one render mirror cannot be
							// disambiguated: mark the serial ambiguous.
							index.mAmbiguousObjectSerials.insert(serial);
						}
					}
				}
			}
			index.mBuilt = true;
			return index;
		}

		bool built() const
		{
			return mBuilt;
		}

		const WorldCommitStamp& commit() const
		{
			return mCommit;
		}

		DocumentGeneration generation() const
		{
			return mCommit.generation;
		}

		const WorldSessionAccess& access() const
		{
			return mAccess;
		}

		std::size_t entryCount() const
		{
			return mEntries.size();
		}

		std::size_t ambiguousCount() const
		{
			return mAmbiguousPersistentIds.size();
		}

		bool matchesCommit(const WorldCommitStamp& other) const
		{
			return mCommit == other;
		}

		// True only when `pick` was taken against this exact world commit, the
		// displayed frame id and the same content key/projection version.
		bool pickFrameCurrent(
			const WorldPickStamp& pick,
			std::uint64_t currentFrameId,
			const std::string& currentContentKey,
			std::uint64_t currentProjectionVersion = 0
		) const
		{
			return pick.frameId == currentFrameId
				&& pick.contentKey == currentContentKey
				&& pick.projectionVersion == currentProjectionVersion
				&& pick.commit == mCommit;
		}

		// Maps a render object (by serial id) back to its owning World entity.
		bool keyForObject(const GLframework::Object* object, WorldKey* out = nullptr) const
		{
			if (object == nullptr)
			{
				return false;
			}
			const std::uint64_t serial = object->getSerialId();
			if (mAmbiguousObjectSerials.count(serial) != 0)
			{
				return false;
			}
			const auto it = mObjectSerialToKey.find(serial);
			if (it == mObjectSerialToKey.end() || !it->second.valid())
			{
				return false;
			}
			if (out != nullptr)
			{
				*out = it->second;
			}
			return true;
		}

		bool isObjectSerialAmbiguous(const GLframework::Object* object) const
		{
			return object != nullptr && mAmbiguousObjectSerials.count(object->getSerialId()) != 0;
		}

		WorldResolveOutcome resolve(const WorldKey& key, WorldResolvedTarget* out = nullptr) const
		{
			if (out != nullptr)
			{
				*out = WorldResolvedTarget{};
				out->key = key;
			}
			WorldResolveOutcome outcome = WorldResolveOutcome::Hit;
			if (!key.valid())
			{
				outcome = WorldResolveOutcome::Invalid;
			}
			else if (key.generation != mCommit.generation)
			{
				outcome = WorldResolveOutcome::Stale;
			}
			else if (mAmbiguousPersistentIds.count(key.persistentId) != 0)
			{
				outcome = WorldResolveOutcome::Invalid;
			}
			else
			{
				const auto it = mEntries.find(key.persistentId);
				if (it == mEntries.end() || it->second.key.kind != key.kind)
				{
					outcome = WorldResolveOutcome::Miss;
				}
				else if (out != nullptr)
				{
					const Entry& entry = it->second;
					out->actor = entry.actor;
					out->component = entry.component;
					out->actorRoot = entry.actorRoot;
					out->renderObject = entry.renderObject;
					out->actorPersistentId = entry.actorPersistentId;
					out->rowKey = entry.rowKey;
					out->editable = mAccess.editable;
					if (!mAccess.editable)
					{
						out->reason = mAccess.reason.empty() ? "World is read-only" : mAccess.reason;
					}
				}
			}
			if (out != nullptr)
			{
				out->outcome = outcome;
				if (outcome == WorldResolveOutcome::Stale && out->reason.empty())
				{
					out->reason = "identity key belongs to an older document generation";
				}
				else if (outcome == WorldResolveOutcome::Invalid && out->reason.empty())
				{
					out->reason = "identity key is invalid or ambiguous";
				}
				else if (outcome == WorldResolveOutcome::Miss && out->reason.empty())
				{
					out->reason = "no live World entity has this persistent id";
				}
			}
			return outcome;
		}

		// Permission-aware resolve: a live key on a read-only session resolves
		// to ReadOnly (the entity is still identified, but writes are closed).
		WorldResolveOutcome access(const WorldKey& key, WorldResolvedTarget* out = nullptr) const
		{
			const WorldResolveOutcome outcome = resolve(key, out);
			if (outcome == WorldResolveOutcome::Hit && out != nullptr && !mAccess.editable)
			{
				out->outcome = WorldResolveOutcome::ReadOnly;
				return WorldResolveOutcome::ReadOnly;
			}
			return outcome;
		}

		// W1: resolves a pick hit. The picked render object is mapped by serial
		// id; the pick stamp must match this snapshot's world commit or the hit
		// is Stale, a read-only session reports ReadOnly and an unmapped object
		// reports Miss. Never returns Hit for a stale generation/revision.
		WorldResolveOutcome fromPick(
			const GLframework::Object* object,
			const WorldPickStamp& pick,
			WorldResolvedTarget* out = nullptr
		) const
		{
			if (out != nullptr)
			{
				*out = WorldResolvedTarget{};
			}
			if (pick.commit != mCommit)
			{
				if (out != nullptr)
				{
					out->outcome = WorldResolveOutcome::Stale;
					const bool sameCommandState = pick.commit.generation == mCommit.generation
						&& pick.commit.stateRevision == mCommit.stateRevision
						&& pick.commit.operationSerial == mCommit.operationSerial;
					out->reason = sameCommandState && pick.commit.projectionVersion != mCommit.projectionVersion
						? "pick stamp predates the current world projection"
						: "pick stamp predates the current world commit";
				}
				return WorldResolveOutcome::Stale;
			}
			WorldKey key{};
			if (isObjectSerialAmbiguous(object))
			{
				if (out != nullptr)
				{
					out->outcome = WorldResolveOutcome::Invalid;
					out->reason = "render object is claimed by more than one World entity";
				}
				return WorldResolveOutcome::Invalid;
			}
			if (!keyForObject(object, &key))
			{
				if (out != nullptr)
				{
					out->outcome = WorldResolveOutcome::Miss;
					out->reason = "picked object is not bound to a live World entity";
				}
				return WorldResolveOutcome::Miss;
			}
			WorldResolveOutcome outcome = resolve(key, out);
			if (outcome == WorldResolveOutcome::Hit && !mAccess.editable)
			{
				if (out != nullptr)
				{
					out->outcome = WorldResolveOutcome::ReadOnly;
					out->reason = mAccess.reason.empty() ? "World is read-only" : mAccess.reason;
				}
				return WorldResolveOutcome::ReadOnly;
			}
			return outcome;
		}

		// W1 document binding: binds each object/light/camera row of a scene
		// document to its World actor/root keys (explicit F6-6 ids win, the
		// derived scene-asset ids are the default).
		bool bindSceneAssetRows(const GLengine::Serialization::SceneAsset& asset)
		{
			mRowKeys.clear();
			for (const auto& row : asset.objects)
			{
				bindRow("object", row.id, row.actorPersistentId, row.rootPersistentId);
			}
			for (const auto& row : asset.lights)
			{
				bindRow("light", row.id, row.actorPersistentId, row.rootPersistentId);
			}
			for (const auto& row : asset.cameras)
			{
				bindRow("camera", row.id, row.actorPersistentId, row.rootPersistentId);
			}
			return !mRowKeys.empty();
		}

		bool resolveRow(const std::string& rowKey, bool root, WorldResolvedTarget* out = nullptr) const
		{
			const auto it = mRowKeys.find(rowKey);
			if (it == mRowKeys.end())
			{
				if (out != nullptr)
				{
					*out = WorldResolvedTarget{};
					out->outcome = WorldResolveOutcome::Miss;
					out->reason = "document row is not bound to a World entity";
				}
				return false;
			}
			const WorldResolveOutcome outcome = access(root ? it->second.rootKey : it->second.actorKey, out);
			return outcome == WorldResolveOutcome::Hit || outcome == WorldResolveOutcome::ReadOnly;
		}

		bool rowActorKey(const std::string& rowKey, WorldKey* out = nullptr) const
		{
			const auto it = mRowKeys.find(rowKey);
			if (it == mRowKeys.end())
			{
				return false;
			}
			if (out != nullptr)
			{
				*out = it->second.actorKey;
			}
			return true;
		}

		bool rowRootKey(const std::string& rowKey, WorldKey* out = nullptr) const
		{
			const auto it = mRowKeys.find(rowKey);
			if (it == mRowKeys.end())
			{
				return false;
			}
			if (out != nullptr)
			{
				*out = it->second.rootKey;
			}
			return true;
		}

		bool hasRow(const std::string& rowKey) const
		{
			return mRowKeys.find(rowKey) != mRowKeys.end();
		}

		std::size_t rowCount() const
		{
			return mRowKeys.size();
		}

	private:
		static GLframework::Object* renderObjectForComponent(GLengine::SceneComponent* component)
		{
			if (auto* mesh = dynamic_cast<GLengine::MeshComponent*>(component))
			{
				return mesh->getMesh().get();
			}
			if (auto* light = dynamic_cast<GLengine::LightComponent*>(component))
			{
				return light->getLight().get();
			}
			if (auto* legacy = dynamic_cast<GLengine::LegacyObjectComponent*>(component))
			{
				return legacy->getObject().get();
			}
			return nullptr;
		}

		void insertEntry(const Entry& entry)
		{
			if (!entry.key.valid())
			{
				return;
			}
			if (mEntries.find(entry.key.persistentId) != mEntries.end())
			{
				mAmbiguousPersistentIds.insert(entry.key.persistentId);
				return;
			}
			if (mAmbiguousPersistentIds.count(entry.key.persistentId) != 0)
			{
				return;
			}
			mEntries[entry.key.persistentId] = entry;
		}

		void bindRow(
			const std::string& rowKind,
			int id,
			const std::string& explicitActorId,
			const std::string& explicitRootId
		)
		{
			const std::string actorId = explicitActorId.empty()
				? GLengine::Serialization::defaultSceneAssetActorPersistentId(rowKind, id)
				: explicitActorId;
			const std::string rootId = explicitRootId.empty()
				? GLengine::Serialization::defaultSceneAssetRootPersistentId(rowKind, id)
				: explicitRootId;
			const std::string rowKey = rowKind + "#" + std::to_string(id);
			RowBinding binding{};
			binding.actorKey = WorldKey{ mCommit.generation, WorldEntityKind::Actor, actorId };
			binding.rootKey = WorldKey{ mCommit.generation, WorldEntityKind::Component, rootId };
			mRowKeys[rowKey] = binding;
			const auto actorIt = mEntries.find(actorId);
			if (actorIt != mEntries.end() && actorIt->second.key.kind == WorldEntityKind::Actor)
			{
				actorIt->second.rowKey = rowKey;
			}
			const auto rootIt = mEntries.find(rootId);
			if (rootIt != mEntries.end() && rootIt->second.key.kind == WorldEntityKind::Component)
			{
				rootIt->second.rowKey = rowKey;
			}
		}

		WorldCommitStamp mCommit{};
		WorldSessionAccess mAccess{};
		std::map<std::string, Entry> mEntries{};
		std::set<std::string> mAmbiguousPersistentIds{};
		std::map<std::uint64_t, WorldKey> mObjectSerialToKey{};
		std::set<std::uint64_t> mAmbiguousObjectSerials{};
		std::map<std::string, RowBinding> mRowKeys{};
		bool mBuilt{ false };
	};

	inline GLengine::SceneComponent* findLiveWorldSceneComponent(
		const GLengine::World& world,
		const std::string& persistentId
	)
	{
		if (persistentId.empty())
		{
			return nullptr;
		}
		const GLengine::Level* level = world.getPersistentLevel();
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
			for (const auto& component : actor->getComponents())
			{
				auto* sceneComponent = dynamic_cast<GLengine::SceneComponent*>(component.get());
				if (sceneComponent != nullptr && sceneComponent->getPersistentId() == persistentId)
				{
					return sceneComponent;
				}
			}
		}
		return nullptr;
	}

	// ---------------------------------------------------------------------
	// W2: object transform write route (Inspector Object branch).
	// ---------------------------------------------------------------------
	enum class WorldObjectField : std::uint8_t
	{
		Location = 0,
		Rotation = 1,
		Scale = 2,
	};

	inline const char* worldObjectFieldName(WorldObjectField field)
	{
		switch (field)
		{
		case WorldObjectField::Location: return "Location";
		case WorldObjectField::Rotation: return "Rotation";
		case WorldObjectField::Scale: return "Scale";
		default: return "Unknown";
		}
	}

	inline RelativeTransformField worldObjectRelativeField(WorldObjectField field)
	{
		switch (field)
		{
		case WorldObjectField::Rotation: return RelativeTransformField::Rotation;
		case WorldObjectField::Scale: return RelativeTransformField::Scale;
		case WorldObjectField::Location:
		default: return RelativeTransformField::Location;
		}
	}

	// WA rework A06: an explicit write outcome. A default-constructed result is
	// "no write attempted yet" and is NOT a rejection: only a real refused write
	// carries ok=false + rejected=true + a non-empty reason. That distinction is
	// what lets the Inspector show a rejection line only for an actual rejection
	// instead of rendering an empty "Edit rejected:" before the first edit.
	enum class WorldObjectWriteKind : std::uint8_t
	{
		None = 0,       // no write attempted in this route yet
		Unchanged = 1,  // write arrived at the same value: successful no-op
		Applied = 2,    // a command was pushed and the transform changed
		Rejected = 3,   // invalid / read-only / stale write, nothing changed
	};

	inline const char* worldObjectWriteKindName(WorldObjectWriteKind kind)
	{
		switch (kind)
		{
		case WorldObjectWriteKind::None: return "none";
		case WorldObjectWriteKind::Unchanged: return "unchanged";
		case WorldObjectWriteKind::Applied: return "applied";
		case WorldObjectWriteKind::Rejected: return "rejected";
		default: return "unknown";
		}
	}

	struct WorldObjectWriteResult
	{
		// Idle, no-op and applied are all ok; only a real rejection is false.
		bool ok{ true };
		bool changed{ false };
		bool rejected{ false };
		WorldObjectWriteKind kind{ WorldObjectWriteKind::None };
		std::string field{};   // "Location" / "Rotation" / "Scale" for an attempted write
		std::string reason{};  // non-empty only for a real rejection

		bool hasChange() const
		{
			return kind == WorldObjectWriteKind::Applied && ok && changed && !rejected;
		}

		bool isRejected() const
		{
			return kind == WorldObjectWriteKind::Rejected && !ok && rejected && !reason.empty();
		}
	};

	// Status line the Object Inspector renders below the Transform fields.
	// Empty for idle / no-op / successful writes; a real rejection names the
	// field and the non-empty reason so the UI never shows a bare "Edit
	// rejected:".
	inline std::string worldObjectWriteStatusText(const WorldObjectWriteResult& result)
	{
		if (!result.isRejected())
		{
			return {};
		}
		const std::string field = result.field.empty() ? std::string("Transform") : result.field;
		return "Edit rejected: " + field + ": " + result.reason;
	}

	struct WorldObjectTransformRoute
	{
		const GLengine::World* world{ nullptr };
		WorldKey key{};
		std::string actorPersistentId{};
		std::string actorName{};
		DocumentGeneration generation{ 0 };
		EditCommandStack* commands{ nullptr };
		bool resolved{ false };
		bool editable{ false };
		std::string readOnlyReason{};
		WorldObjectWriteResult lastWrite{};
	};

	// The Inspector only shows a rejection line for an editable route whose last
	// write was actually refused; a read-only route renders read-only fields
	// instead, and an idle/no-op/applied route shows nothing.
	inline bool shouldShowWorldObjectWriteRejection(const WorldObjectTransformRoute& route)
	{
		return route.editable && route.lastWrite.isRejected();
	}

	inline bool isFiniteWorldVec3(const glm::vec3& value)
	{
		return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
	}

	inline GLengine::Vector3 toEngineWorldVector(const glm::vec3& value)
	{
		return GLengine::Vector3{ value.x, value.y, value.z };
	}

	inline glm::vec3 toGlmWorldVector(const GLengine::Vector3& value)
	{
		return glm::vec3{ value.x, value.y, value.z };
	}

	// Builds the routed write path for one selected render object. The route is
	// read-only (with a reason) when the object is not bound to a live World
	// entity, the world is not editable, or no command stack is available: the
	// direct legacy Object setters are never a fallback.
	inline WorldObjectTransformRoute makeWorldObjectTransformRoute(
		const GLengine::World* world,
		const std::shared_ptr<GLframework::Object>& object,
		EditCommandStack* commands,
		DocumentGeneration generation,
		bool worldEditable = true,
		WorldSceneOrigin origin = WorldSceneOrigin::Document
	)
	{
		WorldObjectTransformRoute route{};
		route.world = world;
		route.generation = generation;
		route.commands = commands;
		if (object == nullptr || world == nullptr)
		{
			route.readOnlyReason = "no live World or render object is bound to this selection";
			return route;
		}
		if (commands == nullptr)
		{
			route.readOnlyReason = "no command stack: direct object setters are disabled";
			return route;
		}
		if (!worldEditable)
		{
			route.readOnlyReason = "World is read-only";
			return route;
		}
		const WorldCommitStamp commit = makeWorldCommitStamp(generation, commands);
		const WorldSessionAccess access = makeWorldSessionAccess(true, origin, true);
		const WorldIndex index = WorldIndex::build(*world, commit, access);
		WorldKey key{};
		if (!index.keyForObject(object.get(), &key))
		{
			route.readOnlyReason = index.isObjectSerialAmbiguous(object.get())
				? "render object is claimed by more than one World entity"
				: "render object is not bound to a live World entity";
			return route;
		}
		WorldResolvedTarget target{};
		const WorldResolveOutcome outcome = index.access(key, &target);
		if (outcome != WorldResolveOutcome::Hit || target.component == nullptr || target.actor == nullptr)
		{
			route.readOnlyReason = target.reason.empty() ? "world mapping is not editable" : target.reason;
			return route;
		}
		route.key = key;
		route.actorPersistentId = target.actorPersistentId.empty()
			? target.actor->getPersistentId()
			: target.actorPersistentId;
		route.actorName = target.actor->getName();
		route.resolved = true;
		route.editable = true;
		return route;
	}

	inline glm::vec3 readWorldObjectTransformField(
		const WorldObjectTransformRoute& route,
		WorldObjectField field
	)
	{
		const glm::vec3 fallback = field == WorldObjectField::Scale
			? glm::vec3{ 1.0f, 1.0f, 1.0f }
			: glm::vec3{ 0.0f };
		if (route.world == nullptr || !route.key.valid())
		{
			return fallback;
		}
		const GLengine::SceneComponent* component = findLiveWorldSceneComponent(*route.world, route.key.persistentId);
		if (component == nullptr)
		{
			return fallback;
		}
		const GLengine::Transform& transform = component->getRelativeTransform();
		switch (field)
		{
		case WorldObjectField::Location:
			return toGlmWorldVector(transform.location);
		case WorldObjectField::Rotation:
			return toGlmWorldVector(transform.rotation);
		case WorldObjectField::Scale:
			return toGlmWorldVector(transform.scale);
		default:
			return fallback;
		}
	}

	// One axis/field write: the whole value is validated first (finite), the
	// current component TRS is read again, only the requested field changes and
	// the edit enters the shared history as exactly one SetRelativeTransform
	// command. A rejected value changes neither the component nor the history.
	inline WorldObjectWriteResult writeWorldObjectTransformField(
		WorldObjectTransformRoute& route,
		WorldObjectField field,
		const glm::vec3& value
	)
	{
		WorldObjectWriteResult result{};
		result.field = worldObjectFieldName(field);
		auto reject = [&route, &result](const std::string& reason) -> WorldObjectWriteResult
		{
			result.ok = false;
			result.changed = false;
			result.rejected = true;
			result.kind = WorldObjectWriteKind::Rejected;
			result.reason = reason.empty() ? std::string("transform write rejected") : reason;
			route.lastWrite = result;
			return result;
		};
		if (!isFiniteWorldVec3(value))
		{
			return reject("non-finite transform value rejected");
		}
		if (!route.editable || route.commands == nullptr || route.world == nullptr || !route.key.valid())
		{
			return reject(route.readOnlyReason.empty() ? "object transform is read-only" : route.readOnlyReason);
		}
		if (sharedDocumentGeneration() != route.generation || route.key.generation != route.generation)
		{
			return reject("object mapping belongs to an older document generation");
		}
		GLengine::SceneComponent* component = findLiveWorldSceneComponent(*route.world, route.key.persistentId);
		if (component == nullptr)
		{
			return reject("world target no longer resolves by persistent id");
		}
		const GLengine::Transform before = component->getRelativeTransform();
		const RelativeTransformField relativeField = worldObjectRelativeField(field);
		const GLengine::Vector3 engineValue = toEngineWorldVector(value);
		const GLengine::Vector3 beforeValue = readRelativeTransformField(before, relativeField);
		if (relativeTransformFieldEquals(beforeValue, engineValue, 1e-6f))
		{
			result.ok = true;
			result.changed = false;
			result.rejected = false;
			result.kind = WorldObjectWriteKind::Unchanged;
			route.lastWrite = result;
			return result;
		}
		GLengine::Transform after = before;
		writeRelativeTransformField(after, relativeField, engineValue);
		std::unique_ptr<EditCommand> command = makeSetRelativeTransformCommand(
			*component,
			route.generation,
			relativeField,
			before,
			after
		);
		if (!command)
		{
			return reject("transform command could not be created");
		}
		const CommandApplyResult applied = route.commands->push(std::move(command));
		if (!applied.ok)
		{
			return reject(applied.reason.empty() ? "transform command rejected" : applied.reason);
		}
		result.ok = true;
		result.changed = true;
		result.rejected = false;
		result.kind = WorldObjectWriteKind::Applied;
		route.lastWrite = result;
		return result;
	}

	// ---------------------------------------------------------------------
	// W1 (task-22): hierarchy tree / panel selection resolution. Tree rows
	// are only pointers into the displayed frame; the persistent id is
	// resolved by the displayed-frame WorldIndex and must still point at the
	// very same row, so a same-name actor never aliases its twin and a row
	// that outlived a delete/undo or a committed edit is rejected instead of
	// being selected by raw pointer. Miss/Invalid/Stale rows never touch the
	// selection or push a command; ReadOnly rows stay viewable.
	// ---------------------------------------------------------------------
	struct HierarchySelectionResult
	{
		WorldResolveOutcome outcome{ WorldResolveOutcome::Miss };
		WorldResolvedTarget target{};
		std::string reason{};

		bool selectable() const
		{
			return (outcome == WorldResolveOutcome::Hit || outcome == WorldResolveOutcome::ReadOnly) && target.actor != nullptr;
		}
		bool readOnly() const
		{
			return outcome == WorldResolveOutcome::ReadOnly;
		}
	};

	inline HierarchySelectionResult resolveHierarchyActorKey(
		const WorldIndex& index,
		const WorldCommitStamp& currentCommit,
		const std::string& persistentId
	)
	{
		HierarchySelectionResult result{};
		result.target.outcome = WorldResolveOutcome::Miss;
		if (!index.built())
		{
			result.outcome = WorldResolveOutcome::Miss;
			result.reason = "displayed world mapping is not available";
			return result;
		}
		if (!index.matchesCommit(currentCommit))
		{
			result.outcome = WorldResolveOutcome::Stale;
			result.target.outcome = WorldResolveOutcome::Stale;
			result.reason = "displayed world mapping belongs to an older world commit";
			return result;
		}
		if (persistentId.empty())
		{
			result.outcome = WorldResolveOutcome::Invalid;
			result.target.outcome = WorldResolveOutcome::Invalid;
			result.reason = "hierarchy actor has no persistent id";
			return result;
		}
		const WorldKey key{ index.generation(), WorldEntityKind::Actor, persistentId };
		result.outcome = index.access(key, &result.target);
		result.reason = result.target.reason;
		return result;
	}

	inline HierarchySelectionResult resolveHierarchyComponentKey(
		const WorldIndex& index,
		const WorldCommitStamp& currentCommit,
		const std::string& persistentId
	)
	{
		HierarchySelectionResult result{};
		result.target.outcome = WorldResolveOutcome::Miss;
		if (!index.built())
		{
			result.outcome = WorldResolveOutcome::Miss;
			result.reason = "displayed world mapping is not available";
			return result;
		}
		if (!index.matchesCommit(currentCommit))
		{
			result.outcome = WorldResolveOutcome::Stale;
			result.target.outcome = WorldResolveOutcome::Stale;
			result.reason = "displayed world mapping belongs to an older world commit";
			return result;
		}
		if (persistentId.empty())
		{
			result.outcome = WorldResolveOutcome::Invalid;
			result.target.outcome = WorldResolveOutcome::Invalid;
			result.reason = "hierarchy component has no persistent id";
			return result;
		}
		const WorldKey key{ index.generation(), WorldEntityKind::Component, persistentId };
		result.outcome = index.access(key, &result.target);
		result.reason = result.target.reason;
		return result;
	}

	inline HierarchySelectionResult resolveHierarchyActorSelection(
		const WorldIndex& index,
		const WorldCommitStamp& currentCommit,
		const GLengine::Actor& rowActor
	)
	{
		HierarchySelectionResult result = resolveHierarchyActorKey(index, currentCommit, rowActor.getPersistentId());
		if (result.selectable() && result.target.actor != &rowActor)
		{
			result.outcome = WorldResolveOutcome::Stale;
			result.target.outcome = WorldResolveOutcome::Stale;
			result.reason = "displayed world mapping points at a different hierarchy actor";
		}
		return result;
	}

	inline HierarchySelectionResult resolveHierarchyComponentSelection(
		const WorldIndex& index,
		const WorldCommitStamp& currentCommit,
		const GLengine::ActorComponent& rowComponent
	)
	{
		const GLengine::SceneComponent* sceneComponent = dynamic_cast<const GLengine::SceneComponent*>(&rowComponent);
		if (sceneComponent == nullptr)
		{
			HierarchySelectionResult result{};
			result.outcome = WorldResolveOutcome::Invalid;
			result.target.outcome = WorldResolveOutcome::Invalid;
			result.reason = "hierarchy component is not a SceneComponent";
			return result;
		}
		HierarchySelectionResult result = resolveHierarchyComponentKey(index, currentCommit, sceneComponent->getPersistentId());
		if (result.selectable() && result.target.component != sceneComponent)
		{
			result.outcome = WorldResolveOutcome::Stale;
			result.target.outcome = WorldResolveOutcome::Stale;
			result.reason = "displayed world mapping points at a different hierarchy component";
		}
		return result;
	}

	struct HierarchySelectionApplyResult
	{
		bool selected{ false };
		bool readOnly{ false };
		WorldResolveOutcome outcome{ WorldResolveOutcome::Miss };
		std::string reason{};
	};

	struct SelectionContext;

	// Defined in EditorPanels.cpp (next to selectActor/selectComponent so the
	// selection mutation stays next to the other panel selection helpers).
	HierarchySelectionApplyResult applyHierarchyActorSelection(
		const WorldIndex& index,
		const WorldCommitStamp& currentCommit,
		GLengine::Actor& rowActor,
		SelectionContext& selection,
		const std::string& label
	);

	HierarchySelectionApplyResult applyHierarchyComponentSelection(
		const WorldIndex& index,
		const WorldCommitStamp& currentCommit,
		GLengine::ActorComponent& rowComponent,
		SelectionContext& selection,
		const std::string& label,
		bool toggle
	);

	// W1 (task-22): read-only access to the world mapping captured for the
	// frame currently displayed. The hierarchy tree resolves row clicks
	// against exactly this index; it is rebuilt once per displayed frame.
	const WorldIndex& displayedWorldIndex();
}
