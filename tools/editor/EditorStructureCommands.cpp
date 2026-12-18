#include "EditorStructureCommands.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "../../engine/Actor.h"
#include "../../engine/ActorAdapters.h"
#include "../../engine/ActorComponent.h"
#include "../../engine/Level.h"
#include "../../engine/PersistentIdPolicy.h"
#include "../../engine/SceneComponent.h"
#include "../../engine/World.h"
#include "../../framework/object.h"
#include "../../framework/scene.h"
#include "../../light/light.h"
#include "../../mesh/mesh.h"
#include "EditCommand.h"
#include "EditorSelectionState.h"
#include "EditorWorldActions.h"

namespace
{
	using GL_EDITOR::sharedDocumentGeneration;

	constexpr const char* kStructureScope = "editor-structure";

	std::uint64_t nextStructureSerial()
	{
		static std::uint64_t counter = 0;
		return ++counter;
	}

	std::string trimmedName(const std::string& value)
	{
		std::size_t begin = 0;
		while (begin < value.size() && std::isspace(static_cast<unsigned char>(value[begin])) != 0)
		{
			++begin;
		}
		std::size_t end = value.size();
		while (end > begin && std::isspace(static_cast<unsigned char>(value[end - 1])) != 0)
		{
			--end;
		}
		return value.substr(begin, end - begin);
	}

	std::shared_ptr<GLframework::Object> mirrorObjectOf(const GLengine::SceneComponent& component)
	{
		if (const auto* meshComponent = dynamic_cast<const GLengine::MeshComponent*>(&component))
		{
			return std::static_pointer_cast<GLframework::Object>(meshComponent->getMesh());
		}
		if (const auto* lightComponent = dynamic_cast<const GLengine::LightComponent*>(&component))
		{
			return std::static_pointer_cast<GLframework::Object>(lightComponent->getLight());
		}
		if (const auto* legacyComponent = dynamic_cast<const GLengine::LegacyObjectComponent*>(&component))
		{
			return legacyComponent->getObject();
		}
		return nullptr;
	}

	std::shared_ptr<GLframework::Object> nearestMirrorObject(GLengine::SceneComponent* component)
	{
		for (GLengine::SceneComponent* current = component; current != nullptr; current = current->getParent())
		{
			if (auto object = mirrorObjectOf(*current))
			{
				return object;
			}
		}
		return nullptr;
	}

	bool persistentIdInUse(const GLengine::World& world, const std::string& persistentId)
	{
		if (persistentId.empty())
		{
			return false;
		}
		const GLengine::Level* level = world.getPersistentLevel();
		if (level == nullptr)
		{
			return false;
		}
		for (const auto& actor : level->getActors())
		{
			if (!actor)
			{
				continue;
			}
			if (actor->getPersistentId() == persistentId)
			{
				return true;
			}
			for (const auto& component : actor->getComponents())
			{
				if (component && component->getPersistentId() == persistentId)
				{
					return true;
				}
			}
		}
		return false;
	}

	bool worldContainsActor(const GLengine::World& world, const GLengine::Actor* actor)
	{
		if (actor == nullptr)
		{
			return false;
		}
		const GLengine::Level* level = world.getPersistentLevel();
		if (level == nullptr)
		{
			return false;
		}
		for (const auto& candidate : level->getActors())
		{
			if (candidate.get() == actor)
			{
				return true;
			}
		}
		return false;
	}

	void setMirrorWorldMatrices(GLengine::World& world, GLengine::Actor& root)
	{
		for (GLengine::Actor* actor : GL_EDITOR::collectEditorActorSubtree(world, root))
		{
			if (actor == nullptr)
			{
				continue;
			}
			for (const auto& component : actor->getComponents())
			{
				auto* sceneComponent = dynamic_cast<GLengine::SceneComponent*>(component.get());
				if (sceneComponent == nullptr)
				{
					continue;
				}
				if (auto mirror = mirrorObjectOf(*sceneComponent))
				{
					mirror->setWorldMatrix(sceneComponent->getWorldMatrix());
				}
			}
		}
	}

	GLengine::Actor* createActorWithPersistentIds(
		GLengine::World& world,
		const std::string& actorName,
		const std::string& actorId,
		const std::string& rootComponentId,
		std::string* error)
	{
		GLengine::Level* level = world.getPersistentLevel();
		if (level == nullptr)
		{
			level = &world.createPersistentLevel();
		}
		if (level == nullptr)
		{
			if (error != nullptr)
			{
				*error = "missing-persistent-level";
			}
			return nullptr;
		}
		if (persistentIdInUse(world, actorId) || persistentIdInUse(world, rootComponentId))
		{
			if (error != nullptr)
			{
				*error = "persistent-id-collision";
			}
			return nullptr;
		}

		auto& actor = level->spawnActor<GLengine::Actor>(actorName);
		actor.setPersistentId(actorId);
		auto& rootComponent = actor.createComponent<GLengine::SceneComponent>(actorName + " Root");
		rootComponent.setPersistentId(rootComponentId);
		actor.setRootComponent(&rootComponent);
		return &actor;
	}

	bool allocateCreateIds(
		GLengine::World& world,
		std::string* actorId,
		std::string* rootComponentId)
	{
		for (;;)
		{
			const std::string segment = "actor-" + std::to_string(nextStructureSerial());
			const std::string candidateActor = GLengine::makePersistentId(
				"actor", GLengine::PersistentIdSource::EditorCreatedGenerated, kStructureScope, { segment });
			const std::string candidateRoot = GLengine::makePersistentId(
				"component", GLengine::PersistentIdSource::EditorCreatedGenerated, kStructureScope, { segment, "root" });
			if (persistentIdInUse(world, candidateActor) || persistentIdInUse(world, candidateRoot))
			{
				continue;
			}
			*actorId = candidateActor;
			*rootComponentId = candidateRoot;
			return true;
		}
	}

	void applyActorNameFields(
		GLengine::Actor& actor,
		const std::string& actorName,
		const std::string& rootName,
		const std::shared_ptr<GLframework::Object>& legacyMirror,
		const std::string& legacyMirrorName)
	{
		actor.setName(actorName);
		if (GLengine::SceneComponent* root = actor.getRootComponent(); root != nullptr && !rootName.empty())
		{
			root->setName(rootName);
		}
		if (legacyMirror != nullptr)
		{
			legacyMirror->setName(legacyMirrorName);
		}
	}

	std::string renamedRootName(const std::string& oldActorName, const std::string& oldRootName, const std::string& newActorName)
	{
		if (oldRootName == oldActorName + " Root")
		{
			return newActorName + " Root";
		}
		if (oldRootName == oldActorName)
		{
			return newActorName;
		}
		return oldRootName;
	}

	std::shared_ptr<GLframework::Object> legacyMirrorOf(GLengine::Actor& actor)
	{
		for (const auto& component : actor.getComponents())
		{
			if (auto* legacy = dynamic_cast<GLengine::LegacyObjectComponent*>(component.get()))
			{
				return legacy->getObject();
			}
		}
		return nullptr;
	}

	// ------------------------------------------------------------ commands

	class CreateActorCommand final : public GL_EDITOR::EditCommand
	{
	public:
		CreateActorCommand(GLengine::World& world, GL_EDITOR::DocumentGeneration generation, std::string actorName)
			: mWorld(&world)
			, mGeneration(generation)
			, mActorName(std::move(actorName))
		{
			mActorName = trimmedName(mActorName);
			if (mActorName.empty())
			{
				mActorName = "Editor Actor";
			}
		}

		GL_EDITOR::CommandApplyResult apply() override
		{
			GL_EDITOR::CommandApplyResult result{};
			if (mWorld == nullptr || sharedDocumentGeneration() != mGeneration)
			{
				result.reason = "stale-generation";
				return result;
			}
			if (mActorId.empty())
			{
				if (!allocateCreateIds(*mWorld, &mActorId, &mRootComponentId))
				{
					result.reason = "persistent-id-exhausted";
					return result;
				}
			}
			if (persistentIdInUse(*mWorld, mActorId) || persistentIdInUse(*mWorld, mRootComponentId))
			{
				result.reason = "persistent-id-collision";
				return result;
			}
			GLengine::Actor* actor = createActorWithPersistentIds(*mWorld, mActorName, mActorId, mRootComponentId, &result.reason);
			if (actor == nullptr)
			{
				return result;
			}
			result.ok = true;
			return result;
		}

		void undo() override
		{
			if (mWorld == nullptr || mActorId.empty())
			{
				return;
			}
			GLengine::Level* level = mWorld->getPersistentLevel();
			if (level == nullptr)
			{
				return;
			}
			if (GLengine::Actor* actor = GL_EDITOR::findEditorActorByPersistentId(*mWorld, mActorId))
			{
				level->removeActor(actor);
			}
		}

		const char* name() const override
		{
			return "CreateActor";
		}

		bool requiresBudgetHeadroom() const override
		{
			return true;
		}

		std::size_t byteSize() const override
		{
			return sizeof(*this) + mActorName.size() + mActorId.size() + mRootComponentId.size();
		}

		const std::string& actorPersistentId() const
		{
			return mActorId;
		}

	private:
		GLengine::World* mWorld{ nullptr };
		GL_EDITOR::DocumentGeneration mGeneration{ 0 };
		std::string mActorName{};
		std::string mActorId{};
		std::string mRootComponentId{};
	};

	class DuplicateActorCommand final : public GL_EDITOR::EditCommand
	{
	public:
		DuplicateActorCommand(
			GLengine::World& world,
			GL_EDITOR::DocumentGeneration generation,
			GLengine::Actor& source,
			GLframework::Scene* renderScene)
			: mWorld(&world)
			, mGeneration(generation)
			, mRenderScene(renderScene)
			, mSourcePersistentId(source.getPersistentId())
		{
			mValid = !mSourcePersistentId.empty()
				&& GL_EDITOR::captureEditorActorSubtreeSnapshot(*mWorld, source, &mSourceSnapshot, &mError);
		}

		GL_EDITOR::CommandApplyResult apply() override
		{
			GL_EDITOR::CommandApplyResult result{};
			if (!mValid)
			{
				result.reason = mError.empty() ? std::string("duplicate-unavailable") : mError;
				return result;
			}
			if (mWorld == nullptr || sharedDocumentGeneration() != mGeneration)
			{
				result.reason = "stale-generation";
				return result;
			}
			GLengine::Actor* source = GL_EDITOR::findEditorActorByPersistentId(*mWorld, mSourcePersistentId);
			if (source == nullptr)
			{
				result.reason = "target-missing";
				return result;
			}
			// F6: redo must bring the copies back with the SAME persistent ids
			// and document identity, so the clone snapshot is built once and
			// replayed on every redo; only a fresh apply mints new ids.
			if (mLastSnapshot.actors.empty())
			{
				GL_EDITOR::EditorStructureSnapshot duplicate{};
				if (!GL_EDITOR::buildDuplicateSnapshot(*mWorld, *source, mRenderScene, &duplicate, &result.reason))
				{
					return result;
				}
				mLastSnapshot = std::move(duplicate);
			}
			if (!GL_EDITOR::restoreEditorStructureSnapshot(*mWorld, mLastSnapshot, mRenderScene, &result.reason))
			{
				return result;
			}
			result.ok = true;
			return result;
		}

		void undo() override
		{
			if (mWorld == nullptr || mLastSnapshot.actors.empty())
			{
				return;
			}
			GLengine::Level* level = mWorld->getPersistentLevel();
			if (level == nullptr)
			{
				return;
			}
			// F6: the clones' render mirrors live in the scene graph as well.
			// Detach them before dropping the actors so undo restores the scene
			// to its pre-duplicate child count (redo re-attaches fresh clones).
			for (const auto& actorSnapshot : mLastSnapshot.actors)
			{
				for (const auto& componentSnapshot : actorSnapshot.components)
				{
					if (!componentSnapshot.mirror)
					{
						continue;
					}
					if (auto parent = componentSnapshot.mirrorParent.lock())
					{
						parent->removeChild(componentSnapshot.mirror);
					}
					else if (mRenderScene != nullptr)
					{
						mRenderScene->removeChild(componentSnapshot.mirror);
					}
				}
			}
			for (const auto& actorSnapshot : mLastSnapshot.actors)
			{
				if (GLengine::Actor* actor = GL_EDITOR::findEditorActorByPersistentId(*mWorld, actorSnapshot.persistentId))
				{
					level->removeActor(actor);
				}
			}
		}

		const char* name() const override
		{
			return "DuplicateActor";
		}

		bool requiresBudgetHeadroom() const override
		{
			return true;
		}

		std::size_t byteSize() const override
		{
			// ISS-E40: the deep snapshots dominate the payload (source snapshot +
			// the duplicate snapshot built on first apply).
			return sizeof(*this) + mSourcePersistentId.size() + mError.size()
				+ GL_EDITOR::editorStructureSnapshotByteSize(mSourceSnapshot)
				+ GL_EDITOR::editorStructureSnapshotByteSize(mLastSnapshot);
		}

	private:
		GLengine::World* mWorld{ nullptr };
		GL_EDITOR::DocumentGeneration mGeneration{ 0 };
		GLframework::Scene* mRenderScene{ nullptr };
		std::string mSourcePersistentId{};
		GL_EDITOR::EditorStructureSnapshot mSourceSnapshot{};
		GL_EDITOR::EditorStructureSnapshot mLastSnapshot{};
		std::string mError{};
		bool mValid{ false };
	};

	class RenameActorCommand final : public GL_EDITOR::EditCommand
	{
	public:
		RenameActorCommand(
			GLengine::World& world,
			GL_EDITOR::DocumentGeneration generation,
			GLengine::Actor& actor,
			std::string newName)
			: mWorld(&world)
			, mGeneration(generation)
			, mActorPersistentId(actor.getPersistentId())
			, mNewActorName(std::move(newName))
		{
			mOldActorName = actor.getName();
			if (GLengine::SceneComponent* root = actor.getRootComponent())
			{
				mOldRootName = root->getName();
			}
			if (auto mirror = legacyMirrorOf(actor))
			{
				mLegacyMirror = mirror;
				mOldMirrorName = mirror->getName();
			}
		}

		GL_EDITOR::CommandApplyResult apply() override
		{
			GL_EDITOR::CommandApplyResult result{};
			if (mWorld == nullptr || sharedDocumentGeneration() != mGeneration || mActorPersistentId.empty())
			{
				result.reason = "stale-generation";
				return result;
			}
			GLengine::Actor* actor = GL_EDITOR::findEditorActorByPersistentId(*mWorld, mActorPersistentId);
			if (actor == nullptr)
			{
				result.reason = "target-missing";
				return result;
			}
			const std::string currentActorName = actor->getName();
			const std::string currentRootName = actor->getRootComponent() ? actor->getRootComponent()->getName() : std::string();
			applyActorNameFields(
				*actor,
				mNewActorName,
				renamedRootName(currentActorName, currentRootName, mNewActorName),
				mLegacyMirror.lock(),
				mNewActorName);
			result.ok = true;
			return result;
		}

		void undo() override
		{
			if (mWorld == nullptr || sharedDocumentGeneration() != mGeneration)
			{
				return;
			}
			if (GLengine::Actor* actor = GL_EDITOR::findEditorActorByPersistentId(*mWorld, mActorPersistentId))
			{
				applyActorNameFields(*actor, mOldActorName, mOldRootName, mLegacyMirror.lock(), mOldMirrorName);
			}
		}

		const char* name() const override
		{
			return "RenameActor";
		}

		bool requiresBudgetHeadroom() const override
		{
			return true;
		}

		std::size_t byteSize() const override
		{
			return sizeof(*this) + mActorPersistentId.size() + mNewActorName.size() + mOldActorName.size() + mOldRootName.size() + mOldMirrorName.size();
		}

	private:
		GLengine::World* mWorld{ nullptr };
		GL_EDITOR::DocumentGeneration mGeneration{ 0 };
		std::string mActorPersistentId{};
		std::string mNewActorName{};
		std::string mOldActorName{};
		std::string mOldRootName{};
		std::string mOldMirrorName{};
		std::weak_ptr<GLframework::Object> mLegacyMirror{};
	};

	class DeleteActorCommand final : public GL_EDITOR::EditCommand
	{
	public:
		DeleteActorCommand(
			GLengine::World& world,
			GL_EDITOR::DocumentGeneration generation,
			GLengine::Actor& root,
			GLframework::Scene* renderScene)
			: mWorld(&world)
			, mGeneration(generation)
			, mRenderScene(renderScene)
			, mRootPersistentId(root.getPersistentId())
		{
			mHasSnapshot = !mRootPersistentId.empty()
				&& GL_EDITOR::captureEditorActorSubtreeSnapshot(*mWorld, root, &mSnapshot, &mError);
			if (mRootPersistentId.empty())
			{
				mError = "missing-persistent-id";
			}
		}

		GL_EDITOR::CommandApplyResult apply() override
		{
			GL_EDITOR::CommandApplyResult result{};
			if (!mHasSnapshot)
			{
				result.reason = mError.empty() ? std::string("delete-unavailable") : mError;
				return result;
			}
			if (mWorld == nullptr || sharedDocumentGeneration() != mGeneration)
			{
				result.reason = "stale-generation";
				return result;
			}
			GLengine::Actor* root = GL_EDITOR::findEditorActorByPersistentId(*mWorld, mRootPersistentId);
			if (root == nullptr)
			{
				result.reason = "target-missing";
				return result;
			}
			if (!GL_EDITOR::editorDeleteActorSubtree(*mWorld, *root, mRenderScene, &result.reason))
			{
				return result;
			}
			result.ok = true;
			return result;
		}

		void undo() override
		{
			(void)undoChecked();
		}

		bool undoChecked() override
		{
			if (mWorld == nullptr || sharedDocumentGeneration() != mGeneration)
			{
				return true;
			}
			std::string restoreError;
			if (!GL_EDITOR::restoreEditorStructureSnapshot(*mWorld, mSnapshot, mRenderScene, &restoreError))
			{
				mError = restoreError;
				return false;
			}
			return true;
		}

		const char* name() const override
		{
			return "DeleteActor";
		}

		bool requiresBudgetHeadroom() const override
		{
			return true;
		}

		std::size_t byteSize() const override
		{
			// ISS-E40: count the deep snapshot (strings + retained mirrors), not
			// just the flat vector headers.
			return sizeof(*this) + mRootPersistentId.size() + mError.size()
				+ GL_EDITOR::editorStructureSnapshotByteSize(mSnapshot);
		}

		const GL_EDITOR::EditorStructureSnapshot& snapshot() const
		{
			return mSnapshot;
		}

	private:
		GLengine::World* mWorld{ nullptr };
		GL_EDITOR::DocumentGeneration mGeneration{ 0 };
		GLframework::Scene* mRenderScene{ nullptr };
		std::string mRootPersistentId{};
		GL_EDITOR::EditorStructureSnapshot mSnapshot{};
		std::string mError{};
		bool mHasSnapshot{ false };
	};

	class ReparentActorCommand final : public GL_EDITOR::EditCommand
	{
	public:
		ReparentActorCommand(
			GLengine::World& world,
			GL_EDITOR::DocumentGeneration generation,
			GLengine::Actor& actor,
			GLengine::SceneComponent* newParent,
			GLframework::Scene* renderScene)
			: mWorld(&world)
			, mGeneration(generation)
			, mRenderScene(renderScene)
			, mActorPersistentId(actor.getPersistentId())
			, mNewParentPersistentId(newParent != nullptr ? newParent->getPersistentId() : std::string())
			, mParentWasNull(newParent == nullptr)
		{
			GLengine::SceneComponent* root = actor.getRootComponent();
			if (root != nullptr && root->getParent() != nullptr)
			{
				mOldParentPersistentId = root->getParent()->getPersistentId();
			}
		}

		GL_EDITOR::CommandApplyResult apply() override
		{
			GL_EDITOR::CommandApplyResult result{};
			if (mWorld == nullptr || sharedDocumentGeneration() != mGeneration)
			{
				result.reason = "stale-generation";
				return result;
			}
			GLengine::Actor* actor = GL_EDITOR::findEditorActorByPersistentId(*mWorld, mActorPersistentId);
			if (actor == nullptr)
			{
				result.reason = "target-missing";
				return result;
			}
			GLengine::SceneComponent* newParent = nullptr;
			if (!mNewParentPersistentId.empty())
			{
				newParent = GL_EDITOR::findEditorSceneComponentByPersistentId(*mWorld, mNewParentPersistentId);
				if (newParent == nullptr)
				{
					result.reason = "parent-missing";
					return result;
				}
			}
			if (!GL_EDITOR::editorReparentActor(*mWorld, *actor, newParent, mRenderScene, &result.reason))
			{
				return result;
			}
			result.ok = true;
			return result;
		}

		void undo() override
		{
			(void)undoChecked();
		}

		bool undoChecked() override
		{
			if (mWorld == nullptr || sharedDocumentGeneration() != mGeneration)
			{
				return true;
			}
			GLengine::Actor* actor = GL_EDITOR::findEditorActorByPersistentId(*mWorld, mActorPersistentId);
			if (actor == nullptr)
			{
				return false;
			}
			GLengine::SceneComponent* oldParent = nullptr;
			if (!mOldParentPersistentId.empty())
			{
				oldParent = GL_EDITOR::findEditorSceneComponentByPersistentId(*mWorld, mOldParentPersistentId);
				if (oldParent == nullptr)
				{
					return false;
				}
			}
			std::string reparentError;
			return GL_EDITOR::editorReparentActor(*mWorld, *actor, oldParent, mRenderScene, &reparentError);
		}

		const char* name() const override
		{
			return "ReparentActor";
		}

		bool requiresBudgetHeadroom() const override
		{
			return true;
		}

		std::size_t byteSize() const override
		{
			return sizeof(*this) + mActorPersistentId.size() + mNewParentPersistentId.size() + mOldParentPersistentId.size();
		}

	private:
		GLengine::World* mWorld{ nullptr };
		GL_EDITOR::DocumentGeneration mGeneration{ 0 };
		GLframework::Scene* mRenderScene{ nullptr };
		std::string mActorPersistentId{};
		std::string mNewParentPersistentId{};
		std::string mOldParentPersistentId{};
		bool mParentWasNull{ false };
	};
}

std::size_t GL_EDITOR::editorStructureSnapshotByteSize(const EditorStructureSnapshot& snapshot)
{
	// ISS-E40: deep-payload estimate. The flat part is the vector storage plus
	// the fixed-size actor/component records; the deep part is every owned string
	// and the render/resource wrappers the snapshot keeps alive (mirrors, cloned
	// meshes, lights). Shared geometry / material / GPU data is not owned by the
	// snapshot and is deliberately not counted.
	std::size_t bytes = sizeof(EditorStructureSnapshot);
	bytes += snapshot.actors.capacity() * sizeof(EditorStructureActorSnapshot);
	for (const EditorStructureActorSnapshot& actorSnapshot : snapshot.actors)
	{
		bytes += actorSnapshot.name.size();
		bytes += actorSnapshot.persistentId.size();
		bytes += actorSnapshot.components.capacity() * sizeof(EditorStructureComponentSnapshot);
		for (const EditorStructureComponentSnapshot& componentSnapshot : actorSnapshot.components)
		{
			bytes += componentSnapshot.name.size();
			bytes += componentSnapshot.persistentId.size();
			bytes += componentSnapshot.externalParentPersistentId.size();
			if (componentSnapshot.mesh)
			{
				bytes += sizeof(GLframework::Mesh) + componentSnapshot.mesh->getName().size();
			}
			if (componentSnapshot.legacyObject)
			{
				bytes += sizeof(GLframework::Object) + componentSnapshot.legacyObject->getName().size();
			}
			if (componentSnapshot.light)
			{
				bytes += sizeof(GLframework::Light) + componentSnapshot.light->getName().size();
			}
			if (componentSnapshot.mirror
				&& componentSnapshot.mirror.get() != componentSnapshot.mesh.get()
				&& componentSnapshot.mirror.get() != componentSnapshot.legacyObject.get()
				&& componentSnapshot.mirror.get() != componentSnapshot.light.get())
			{
				bytes += sizeof(GLframework::Object) + componentSnapshot.mirror->getName().size();
			}
		}
	}
	return bytes;
}

// ====================================================================== queries

std::vector<GLengine::Actor*> GL_EDITOR::collectEditorActorSubtree(GLengine::World& world, GLengine::Actor& root)
{
	std::vector<GLengine::Actor*> actors{};
	const GLengine::Level* level = world.getPersistentLevel();
	if (level == nullptr)
	{
		return actors;
	}
	bool rootFound = false;
	for (const auto& candidate : level->getActors())
	{
		if (candidate.get() == &root)
		{
			rootFound = true;
			break;
		}
	}
	if (!rootFound)
	{
		return actors;
	}

	actors.push_back(&root);
	std::unordered_set<GLengine::Actor*> visitedActors{ &root };
	std::unordered_set<const GLengine::SceneComponent*> visitedComponents{};
	for (std::size_t index = 0; index < actors.size(); ++index)
	{
		GLengine::Actor* actor = actors[index];
		for (const auto& component : actor->getComponents())
		{
			auto* sceneComponent = dynamic_cast<GLengine::SceneComponent*>(component.get());
			if (sceneComponent == nullptr || !visitedComponents.insert(sceneComponent).second)
			{
				continue;
			}
			for (GLengine::SceneComponent* child : sceneComponent->getChildren())
			{
				if (child == nullptr)
				{
					continue;
				}
				GLengine::Actor* owner = child->getOwner();
				if (owner != nullptr && visitedActors.insert(owner).second)
				{
					actors.push_back(owner);
				}
			}
		}
	}
	return actors;
}

GLengine::Actor* GL_EDITOR::findEditorActorByPersistentId(GLengine::World& world, const std::string& persistentId)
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
		if (actor && actor->getPersistentId() == persistentId)
		{
			return actor.get();
		}
	}
	return nullptr;
}

GLengine::SceneComponent* GL_EDITOR::findEditorSceneComponentByPersistentId(GLengine::World& world, const std::string& persistentId)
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

bool GL_EDITOR::captureEditorActorSubtreeSnapshot(
	GLengine::World& world,
	GLengine::Actor& root,
	EditorStructureSnapshot* out,
	std::string* error)
{
	if (out == nullptr)
	{
		return false;
	}
	*out = EditorStructureSnapshot{};
	const std::vector<GLengine::Actor*> actors = collectEditorActorSubtree(world, root);
	if (actors.empty())
	{
		if (error != nullptr)
		{
			*error = "actor-not-in-world";
		}
		return false;
	}

	std::unordered_map<const GLengine::SceneComponent*, std::pair<int, int>> componentIndices{};
	componentIndices.reserve(16);
	for (std::size_t actorIndex = 0; actorIndex < actors.size(); ++actorIndex)
	{
		GLengine::Actor* actor = actors[actorIndex];
		EditorStructureActorSnapshot actorSnapshot{};
		actorSnapshot.name = actor->getName();
		actorSnapshot.persistentId = actor->getPersistentId();
		int componentIndex = 0;
		for (const auto& component : actor->getComponents())
		{
			auto* sceneComponent = dynamic_cast<GLengine::SceneComponent*>(component.get());
			if (sceneComponent == nullptr)
			{
				if (error != nullptr)
				{
					*error = "unsupported-component";
				}
				return false;
			}
			EditorStructureComponentSnapshot componentSnapshot{};
			componentSnapshot.name = sceneComponent->getName();
			componentSnapshot.persistentId = sceneComponent->getPersistentId();
			componentSnapshot.relativeTransform = sceneComponent->getRelativeTransform();
			if (auto* meshComponent = dynamic_cast<GLengine::MeshComponent*>(sceneComponent))
			{
				if (!meshComponent->getMesh())
				{
					if (error != nullptr)
					{
						*error = "missing-mesh-mirror";
					}
					return false;
				}
				componentSnapshot.kind = EditorStructureComponentKind::MeshComponent;
				componentSnapshot.mesh = meshComponent->getMesh();
				componentSnapshot.meshBinding = meshComponent->assetBinding();
			}
			else if (auto* lightComponent = dynamic_cast<GLengine::LightComponent*>(sceneComponent))
			{
				if (!lightComponent->getLight())
				{
					if (error != nullptr)
					{
						*error = "missing-light-mirror";
					}
					return false;
				}
				componentSnapshot.kind = EditorStructureComponentKind::LightComponent;
				componentSnapshot.light = lightComponent->getLight();
			}
			else if (auto* legacyComponent = dynamic_cast<GLengine::LegacyObjectComponent*>(sceneComponent))
			{
				if (!legacyComponent->getObject())
				{
					if (error != nullptr)
					{
						*error = "missing-legacy-mirror";
					}
					return false;
				}
				componentSnapshot.kind = EditorStructureComponentKind::LegacyObjectComponent;
				componentSnapshot.legacyObject = legacyComponent->getObject();
			}
			else if (dynamic_cast<GLengine::CameraComponent*>(sceneComponent) != nullptr)
			{
				// CameraActor owns its Camera inside the actor and exposes only a
				// raw pointer, so a camera component cannot be re-created from a
				// snapshot yet (documented F6 boundary).
				if (error != nullptr)
				{
					*error = "unsupported-camera-component";
				}
				return false;
			}
			else
			{
				componentSnapshot.kind = EditorStructureComponentKind::SceneComponent;
			}
			componentSnapshot.mirror = mirrorObjectOf(*sceneComponent);
			if (componentSnapshot.mirror)
			{
				componentSnapshot.mirrorParent = componentSnapshot.mirror->getParent();
			}
			componentIndices.emplace(sceneComponent, std::make_pair(static_cast<int>(actorIndex), componentIndex));
			if (actor->getRootComponent() == sceneComponent)
			{
				actorSnapshot.rootIndex = componentIndex;
			}
			actorSnapshot.components.push_back(std::move(componentSnapshot));
			++componentIndex;
		}
		out->totalComponentCount += actorSnapshot.components.size();
		out->actors.push_back(std::move(actorSnapshot));
	}

	for (std::size_t actorIndex = 0; actorIndex < actors.size(); ++actorIndex)
	{
		GLengine::Actor* actor = actors[actorIndex];
		int componentIndex = 0;
		for (const auto& component : actor->getComponents())
		{
			auto* sceneComponent = dynamic_cast<GLengine::SceneComponent*>(component.get());
			auto& target = out->actors[actorIndex].components[componentIndex];
			if (sceneComponent != nullptr)
			{
				const GLengine::SceneComponent* parent = sceneComponent->getParent();
				if (parent != nullptr)
				{
					const auto found = componentIndices.find(parent);
					if (found != componentIndices.end())
					{
						target.parentActorIndex = found->second.first;
						target.parentComponentIndex = found->second.second;
					}
					else
					{
						target.externalParentPersistentId = parent->getPersistentId();
					}
				}
			}
			++componentIndex;
		}
	}
	return true;
}

bool GL_EDITOR::resolveEditorStructureTargetForActor(GLengine::World& world, GLengine::Actor& actor, EditorStructureTarget* out)
{
	if (out == nullptr)
	{
		return false;
	}
	*out = EditorStructureTarget{};
	if (!worldContainsActor(world, &actor))
	{
		return false;
	}
	out->actor = &actor;
	out->rootComponent = actor.getRootComponent();
	out->persistentId = actor.getPersistentId();
	out->displayName = actor.getName();
	if (out->rootComponent != nullptr)
	{
		out->mirror = mirrorObjectOf(*out->rootComponent);
	}
	else
	{
		for (const auto& component : actor.getComponents())
		{
			auto* sceneComponent = dynamic_cast<GLengine::SceneComponent*>(component.get());
			if (sceneComponent != nullptr && (out->mirror = mirrorObjectOf(*sceneComponent)) != nullptr)
			{
				break;
			}
		}
	}
	return true;
}

bool GL_EDITOR::resolveEditorStructureTarget(SelectionContext& selection, GLengine::World& world, EditorStructureTarget* out)
{
	if (out == nullptr)
	{
		return false;
	}
	*out = EditorStructureTarget{};

	GLengine::Actor* actor = nullptr;
	if (selection.kind == SelectionKind::Actor)
	{
		actor = selection.selectedActor;
	}
	else if (selection.kind == SelectionKind::Component)
	{
		actor = selection.selectedComponent != nullptr ? selection.selectedComponent->getOwner() : nullptr;
	}
	else if (selection.kind == SelectionKind::Object)
	{
		if (auto primary = selection.objectSelection.primaryObject())
		{
			const GLengine::Level* level = world.getPersistentLevel();
			if (level != nullptr)
			{
				for (const auto& candidate : level->getActors())
				{
					if (!candidate)
					{
						continue;
					}
					for (const auto& component : candidate->getComponents())
					{
						auto* sceneComponent = dynamic_cast<GLengine::SceneComponent*>(component.get());
						if (sceneComponent != nullptr && mirrorObjectOf(*sceneComponent).get() == primary.get())
						{
							actor = candidate.get();
							break;
						}
					}
					if (actor != nullptr)
					{
						break;
					}
				}
			}
		}
	}
	if (actor == nullptr)
	{
		return false;
	}
	return resolveEditorStructureTargetForActor(world, *actor, out);
}

bool GL_EDITOR::resolveEditableEditorStructureTarget(
	SelectionContext& selection,
	GLengine::World& world,
	bool worldEditable,
	EditorStructureTarget* out,
	std::string* error)
{
	if (!worldEditable)
	{
		if (error != nullptr)
		{
			*error = "world-read-only";
		}
		return false;
	}
	if (!resolveEditorStructureTarget(selection, world, out))
	{
		if (error != nullptr)
		{
			*error = "no-selection";
		}
		return false;
	}
	return true;
}

// ====================================================================== actions

bool GL_EDITOR::editorCreateEmptyActor(
	GLengine::World& world,
	const std::string& actorName,
	GLengine::Actor** createdActor,
	std::string* error)
{
	if (createdActor != nullptr)
	{
		*createdActor = nullptr;
	}
	const std::string name = trimmedName(actorName).empty() ? std::string("Editor Actor") : trimmedName(actorName);
	std::string actorId;
	std::string rootComponentId;
	if (!allocateCreateIds(world, &actorId, &rootComponentId))
	{
		if (error != nullptr)
		{
			*error = "persistent-id-exhausted";
		}
		return false;
	}
	GLengine::Actor* actor = createActorWithPersistentIds(world, name, actorId, rootComponentId, error);
	if (actor == nullptr)
	{
		return false;
	}
	if (createdActor != nullptr)
	{
		*createdActor = actor;
	}
	return true;
}

bool GL_EDITOR::buildDuplicateSnapshot(
	GLengine::World& world,
	GLengine::Actor& source,
	GLframework::Scene* renderScene,
	EditorStructureSnapshot* out,
	std::string* error)
{
	if (out == nullptr)
	{
		return false;
	}
	EditorStructureSnapshot sourceSnapshot{};
	if (!captureEditorActorSubtreeSnapshot(world, source, &sourceSnapshot, error))
	{
		return false;
	}

	const std::uint64_t serial = nextStructureSerial();
	const std::string baseSegment = "dup-" + std::to_string(serial);

	std::unordered_map<const GLframework::Object*, std::shared_ptr<GLframework::Object>> clonedMirrors{};
	EditorStructureSnapshot duplicate = sourceSnapshot;
	for (std::size_t actorIndex = 0; actorIndex < duplicate.actors.size(); ++actorIndex)
	{
		EditorStructureActorSnapshot& actorSnapshot = duplicate.actors[actorIndex];
		const std::string oldActorName = actorSnapshot.name;
		const std::string actorSegment = baseSegment + "-a" + std::to_string(actorIndex);
		actorSnapshot.name = oldActorName + " Copy";
		actorSnapshot.persistentId = GLengine::makePersistentId(
			"actor", GLengine::PersistentIdSource::EditorCreatedGenerated, kStructureScope, { actorSegment });
		for (std::size_t componentIndex = 0; componentIndex < actorSnapshot.components.size(); ++componentIndex)
		{
			EditorStructureComponentSnapshot& componentSnapshot = actorSnapshot.components[componentIndex];
			const EditorStructureComponentSnapshot& original = sourceSnapshot.actors[actorIndex].components[componentIndex];
			componentSnapshot.persistentId = GLengine::makePersistentId(
				"component",
				GLengine::PersistentIdSource::EditorCreatedGenerated,
				kStructureScope,
				{ actorSegment, "c" + std::to_string(componentIndex) });
			if (componentSnapshot.kind == EditorStructureComponentKind::SceneComponent)
			{
				if (static_cast<int>(componentIndex) == actorSnapshot.rootIndex && componentSnapshot.name == oldActorName + " Root")
				{
					componentSnapshot.name = actorSnapshot.name + " Root";
				}
				componentSnapshot.mirror.reset();
				componentSnapshot.mirrorParent.reset();
			}
			else if (componentSnapshot.kind == EditorStructureComponentKind::MeshComponent)
			{
				// Deep copy: a new Mesh object (own transform/identity) sharing the
				// immutable geometry and material resources with the source.
				std::shared_ptr<GLframework::Mesh> meshCopy = std::make_shared<GLframework::Mesh>(
					componentSnapshot.mesh->getGeometry(), componentSnapshot.mesh->getMaterial());
				meshCopy->setName(componentSnapshot.mesh->getName().empty() ? componentSnapshot.name : componentSnapshot.mesh->getName() + " Copy");
				meshCopy->setCastShadow(componentSnapshot.mesh->getCastShadow());
				componentSnapshot.mesh = meshCopy;
				if (renderScene != nullptr)
				{
					componentSnapshot.mirror = meshCopy;
					clonedMirrors.emplace(original.mirror.get(), meshCopy);
				}
				else
				{
					componentSnapshot.mirror.reset();
				}
				componentSnapshot.mirrorParent.reset();
			}
			else if (componentSnapshot.kind == EditorStructureComponentKind::LegacyObjectComponent)
			{
				// Legacy mirrors have no geometry/material payload of their own
				// (they are plain render objects owned by the component), so the
				// clone is a fresh Object with the same type/name/cast-shadow.
				std::shared_ptr<GLframework::Object> legacyCopy = std::make_shared<GLframework::Object>();
				legacyCopy->setType(componentSnapshot.legacyObject->getType());
				legacyCopy->setName(componentSnapshot.legacyObject->getName().empty() ? componentSnapshot.name : componentSnapshot.legacyObject->getName() + " Copy");
				legacyCopy->setCastShadow(componentSnapshot.legacyObject->getCastShadow());
				componentSnapshot.legacyObject = legacyCopy;
				if (renderScene != nullptr)
				{
					componentSnapshot.mirror = legacyCopy;
					clonedMirrors.emplace(original.mirror.get(), legacyCopy);
				}
				else
				{
					componentSnapshot.mirror.reset();
				}
				componentSnapshot.mirrorParent.reset();
			}
			else
			{
				if (error != nullptr)
				{
					*error = "unsupported-component-for-duplicate";
				}
				return false;
			}
		}
	}

	// Mirror parents: a mirror inside the duplicated set maps to its clone; an
	// external parent (scene root or an ancestor mirror) is reused as-is.
	for (std::size_t actorIndex = 0; actorIndex < duplicate.actors.size(); ++actorIndex)
	{
		const EditorStructureActorSnapshot& originalActor = sourceSnapshot.actors[actorIndex];
		EditorStructureActorSnapshot& actorSnapshot = duplicate.actors[actorIndex];
		for (std::size_t componentIndex = 0; componentIndex < actorSnapshot.components.size(); ++componentIndex)
		{
			EditorStructureComponentSnapshot& componentSnapshot = actorSnapshot.components[componentIndex];
			const EditorStructureComponentSnapshot& original = originalActor.components[componentIndex];
			if (!componentSnapshot.mirror)
			{
				continue;
			}
			const std::shared_ptr<GLframework::Object> originalParent = original.mirrorParent.lock();
			if (originalParent != nullptr)
			{
				const auto mapped = clonedMirrors.find(originalParent.get());
				if (mapped != clonedMirrors.end())
				{
					componentSnapshot.mirrorParent = mapped->second;
				}
				else
				{
					componentSnapshot.mirrorParent = original.mirrorParent;
				}
			}
		}
	}

	*out = std::move(duplicate);
	return true;
}

bool GL_EDITOR::editorDuplicateActorSubtree(
	GLengine::World& world,
	GLengine::Actor& source,
	GLframework::Scene* renderScene,
	std::vector<GLengine::Actor*>* createdActors,
	std::string* error)
{
	if (!worldContainsActor(world, &source))
	{
		if (error != nullptr)
		{
			*error = "actor-not-in-world";
		}
		return false;
	}
	EditorStructureSnapshot duplicate{};
	if (!buildDuplicateSnapshot(world, source, renderScene, &duplicate, error))
	{
		return false;
	}
	if (!restoreEditorStructureSnapshot(world, duplicate, renderScene, error))
	{
		return false;
	}
	for (const auto& actorSnapshot : duplicate.actors)
	{
		if (GLengine::Actor* actor = findEditorActorByPersistentId(world, actorSnapshot.persistentId))
		{
			if (createdActors != nullptr)
			{
				createdActors->push_back(actor);
			}
		}
	}
	return true;
}

bool GL_EDITOR::editorRenameActor(
	GLengine::World& world,
	GLengine::Actor& actor,
	const std::string& newName,
	std::string* error)
{
	const std::string name = trimmedName(newName);
	if (name.empty())
	{
		if (error != nullptr)
		{
			*error = "empty-name";
		}
		return false;
	}
	if (!worldContainsActor(world, &actor))
	{
		if (error != nullptr)
		{
			*error = "actor-not-in-world";
		}
		return false;
	}
	const std::string oldName = actor.getName();
	const std::string oldRootName = actor.getRootComponent() ? actor.getRootComponent()->getName() : std::string();
	const std::shared_ptr<GLframework::Object> legacyMirror = legacyMirrorOf(actor);
	applyActorNameFields(actor, name, renamedRootName(oldName, oldRootName, name), legacyMirror, name);
	return true;
}

bool GL_EDITOR::editorDeleteActorSubtree(
	GLengine::World& world,
	GLengine::Actor& root,
	GLframework::Scene* renderScene,
	std::string* error)
{
	GLengine::Level* level = world.getPersistentLevel();
	if (level == nullptr)
	{
		if (error != nullptr)
		{
			*error = "missing-persistent-level";
		}
		return false;
	}
	EditorStructureSnapshot snapshot{};
	if (!captureEditorActorSubtreeSnapshot(world, root, &snapshot, error))
	{
		return false;
	}
	const std::vector<GLengine::Actor*> actors = collectEditorActorSubtree(world, root);
	for (GLengine::Actor* actor : actors)
	{
		if (!worldContainsActor(world, actor))
		{
			if (error != nullptr)
			{
				*error = "actor-not-in-world";
			}
			return false;
		}
	}

	// F6: release the render mirrors from the scene graph first. The snapshot
	// keeps the shared_ptr objects alive, so undo re-attaches the exact same
	// mirrors; nothing dangles and nothing leaks.
	for (const auto& actorSnapshot : snapshot.actors)
	{
		for (const auto& componentSnapshot : actorSnapshot.components)
		{
			if (!componentSnapshot.mirror)
			{
				continue;
			}
			if (auto parent = componentSnapshot.mirrorParent.lock())
			{
				parent->removeChild(componentSnapshot.mirror);
			}
			else if (renderScene != nullptr)
			{
				renderScene->removeChild(componentSnapshot.mirror);
			}
		}
	}

	for (GLengine::Actor* actor : actors)
	{
		if (!level->removeActor(actor))
		{
			if (error != nullptr)
			{
				*error = "remove-failed";
			}
			return false;
		}
	}
	return true;
}

bool GL_EDITOR::editorReparentActor(
	GLengine::World& world,
	GLengine::Actor& actor,
	GLengine::SceneComponent* newParent,
	GLframework::Scene* renderScene,
	std::string* error)
{
	if (!worldContainsActor(world, &actor))
	{
		if (error != nullptr)
		{
			*error = "actor-not-in-world";
		}
		return false;
	}
	GLengine::SceneComponent* root = actor.getRootComponent();
	if (root == nullptr)
	{
		if (error != nullptr)
		{
			*error = "missing-root-component";
		}
		return false;
	}
	if (newParent == root || (newParent != nullptr && root->wouldCreateAttachmentCycle(newParent)))
	{
		if (error != nullptr)
		{
			*error = "reparent-cycle";
		}
		return false;
	}
	if (newParent != nullptr)
	{
		GLengine::Actor* parentOwner = newParent->getOwner();
		if (!worldContainsActor(world, parentOwner))
		{
			if (error != nullptr)
			{
				*error = "parent-not-in-world";
			}
			return false;
		}
	}
	if (root->getParent() == newParent)
	{
		if (error != nullptr)
		{
			*error = "already-attached-to-parent";
		}
		return false;
	}

	std::shared_ptr<GLframework::Object> mirror = mirrorObjectOf(*root);
	if (renderScene != nullptr && mirror)
	{
		if (auto oldParentMirror = mirror->getParent())
		{
			oldParentMirror->removeChild(mirror);
		}
		else
		{
			renderScene->removeChild(mirror);
		}
	}

	if (!root->attachTo(newParent))
	{
		if (error != nullptr)
		{
			*error = "reparent-cycle";
		}
		return false;
	}

	if (renderScene != nullptr && mirror)
	{
		std::shared_ptr<GLframework::Object> targetParentMirror = newParent != nullptr ? nearestMirrorObject(newParent) : nullptr;
		if (targetParentMirror != nullptr && targetParentMirror.get() != mirror.get())
		{
			targetParentMirror->addChild(mirror);
		}
		else
		{
			renderScene->addChild(mirror);
		}
	}

	// World matrices of the moved subtree changed with the new parent; refresh
	// every mirror override so the render side matches the engine hierarchy.
	setMirrorWorldMatrices(world, actor);
	return true;
}

bool GL_EDITOR::restoreEditorStructureSnapshot(
	GLengine::World& world,
	const EditorStructureSnapshot& snapshot,
	GLframework::Scene* renderScene,
	std::string* error)
{
	if (snapshot.actors.empty())
	{
		return true;
	}
	GLengine::Level* level = world.getPersistentLevel();
	if (level == nullptr)
	{
		level = &world.createPersistentLevel();
	}
	if (level == nullptr)
	{
		if (error != nullptr)
		{
			*error = "missing-persistent-level";
		}
		return false;
	}

	std::vector<GLengine::Actor*> createdActors{};
	std::vector<std::vector<GLengine::SceneComponent*>> createdComponents{};
	createdActors.reserve(snapshot.actors.size());
	createdComponents.reserve(snapshot.actors.size());

	for (const auto& actorSnapshot : snapshot.actors)
	{
		if (persistentIdInUse(world, actorSnapshot.persistentId))
		{
			for (GLengine::Actor* actor : createdActors)
			{
				level->removeActor(actor);
			}
			if (error != nullptr)
			{
				*error = "persistent-id-collision";
			}
			return false;
		}
		auto& actor = level->spawnActor<GLengine::Actor>(actorSnapshot.name);
		actor.setPersistentId(actorSnapshot.persistentId);
		std::vector<GLengine::SceneComponent*> components{};
		components.reserve(actorSnapshot.components.size());
		for (const auto& componentSnapshot : actorSnapshot.components)
		{
			GLengine::SceneComponent* component = nullptr;
			switch (componentSnapshot.kind)
			{
			case EditorStructureComponentKind::SceneComponent:
				component = &actor.createComponent<GLengine::SceneComponent>(componentSnapshot.name);
				break;
			case EditorStructureComponentKind::MeshComponent:
			{
				auto& mesh = actor.createComponent<GLengine::MeshComponent>(componentSnapshot.mesh, componentSnapshot.name);
				mesh.setAssetBinding(componentSnapshot.meshBinding);
				component = &mesh;
				break;
			}
			case EditorStructureComponentKind::LightComponent:
				component = &actor.createComponent<GLengine::LightComponent>(componentSnapshot.light, componentSnapshot.name);
				break;
			case EditorStructureComponentKind::LegacyObjectComponent:
				component = &actor.createComponent<GLengine::LegacyObjectComponent>(componentSnapshot.legacyObject, componentSnapshot.name);
				break;
			}
			if (component == nullptr)
			{
				for (GLengine::Actor* created : createdActors)
				{
					level->removeActor(created);
				}
				level->removeActor(&actor);
				if (error != nullptr)
				{
					*error = "unsupported-component";
				}
				return false;
			}
			component->setPersistentId(componentSnapshot.persistentId);
			component->setRelativeTransform(componentSnapshot.relativeTransform);
			components.push_back(component);
		}
		if (actorSnapshot.rootIndex >= 0 && static_cast<std::size_t>(actorSnapshot.rootIndex) < components.size())
		{
			actor.setRootComponent(components[static_cast<std::size_t>(actorSnapshot.rootIndex)]);
		}
		createdActors.push_back(&actor);
		createdComponents.push_back(std::move(components));
	}

	auto rollback = [&]()
	{
		for (GLengine::Actor* actor : createdActors)
		{
			level->removeActor(actor);
		}
	};

	for (std::size_t actorIndex = 0; actorIndex < snapshot.actors.size(); ++actorIndex)
	{
		const auto& actorSnapshot = snapshot.actors[actorIndex];
		for (std::size_t componentIndex = 0; componentIndex < actorSnapshot.components.size(); ++componentIndex)
		{
			const auto& componentSnapshot = actorSnapshot.components[componentIndex];
			GLengine::SceneComponent* child = createdComponents[actorIndex][componentIndex];
			GLengine::SceneComponent* parent = nullptr;
			if (componentSnapshot.parentActorIndex >= 0
				&& componentSnapshot.parentComponentIndex >= 0
				&& static_cast<std::size_t>(componentSnapshot.parentActorIndex) < createdComponents.size()
				&& static_cast<std::size_t>(componentSnapshot.parentComponentIndex) < createdComponents[static_cast<std::size_t>(componentSnapshot.parentActorIndex)].size())
			{
				parent = createdComponents[static_cast<std::size_t>(componentSnapshot.parentActorIndex)][static_cast<std::size_t>(componentSnapshot.parentComponentIndex)];
			}
			else if (!componentSnapshot.externalParentPersistentId.empty())
			{
				parent = findEditorSceneComponentByPersistentId(world, componentSnapshot.externalParentPersistentId);
				if (parent == nullptr)
				{
					rollback();
					if (error != nullptr)
					{
						*error = "missing-external-parent";
					}
					return false;
				}
			}
			if (parent != nullptr && !child->attachTo(parent))
			{
				rollback();
				if (error != nullptr)
				{
					*error = "restore-cycle";
				}
				return false;
			}
		}
	}

	// Re-attach the captured render mirrors (same shared_ptr objects) and
	// refresh their world matrices from the engine hierarchy.
	for (std::size_t actorIndex = 0; actorIndex < snapshot.actors.size(); ++actorIndex)
	{
		const auto& actorSnapshot = snapshot.actors[actorIndex];
		for (std::size_t componentIndex = 0; componentIndex < actorSnapshot.components.size(); ++componentIndex)
		{
			const auto& componentSnapshot = actorSnapshot.components[componentIndex];
			if (!componentSnapshot.mirror)
			{
				continue;
			}
			if (auto parent = componentSnapshot.mirrorParent.lock())
			{
				parent->addChild(componentSnapshot.mirror);
			}
			else if (renderScene != nullptr)
			{
				renderScene->addChild(componentSnapshot.mirror);
			}
		}
	}
	for (GLengine::Actor* actor : createdActors)
	{
		setMirrorWorldMatrices(world, *actor);
	}
	return true;
}

namespace
{
	// Inspect the live actors before pushing. A successful delete destroys the
	// actor/component storage and snapshots keep detached mirrors alive.
	bool selectionTouchesActors(const GL_EDITOR::SelectionContext& selection,
		const std::vector<GLengine::Actor*>& actors)
	{
		for (auto* actor : actors)
		{
			if (!actor) continue;
			if (selection.selectedActor == actor) return true;
			for (const auto& component : actor->getComponents())
			{
				if (selection.selectedComponent == component.get()
					|| GL_EDITOR::isComponentMultiSelected(selection, component.get())) return true;
				auto* scene = dynamic_cast<GLengine::SceneComponent*>(component.get());
				if (scene && selection.objectSelection.contains(mirrorObjectOf(*scene))) return true;
			}
		}
		return false;
	}

	void clearRemovedSelection(GL_EDITOR::SelectionContext& selection)
	{
		selection.objectSelection.clear(GL_EDITOR::SelectionSource::Script);
		selection.objectSelection.clearHistory();
		GL_EDITOR::syncObjectSelection(selection);
	}
}

void GL_EDITOR::pruneEditorStructureSelectionForRemovedActors(
	SelectionContext& selection,
	const std::vector<GLengine::Actor*>& removedActors)
{
	if (selectionTouchesActors(selection, removedActors)) clearRemovedSelection(selection);
}

void GL_EDITOR::pruneMissingEditorSelection(SelectionContext& selection, GLengine::World& world)
{
	// Compare potentially stale pointers to the live lists without dereferencing them.
	const auto* level = world.getPersistentLevel();
	if (selection.kind == SelectionKind::Actor)
	{
		if (!worldContainsActor(world, selection.selectedActor)) clearRemovedSelection(selection);
	}
	else if (selection.kind == SelectionKind::Component)
	{
		std::unordered_set<GLengine::ActorComponent*> live;
		if (level)
			for (const auto& actor : level->getActors())
				for (const auto& component : actor->getComponents()) live.insert(component.get());
		if (!live.count(selection.selectedComponent) || std::any_of(selection.selectedComponents.begin(),
			selection.selectedComponents.end(), [&](auto* component) { return !live.count(component); }))
			clearRemovedSelection(selection);
	}
	else if (selection.kind == SelectionKind::Object)
	{
		const auto objects = selection.objectSelection.orderedObjects();
		if (objects.size() != selection.objectSelection.selectionCount())
		{
			clearRemovedSelection(selection);
			return;
		}
		for (const auto& object : objects)
		{
			if (object->getParent() || object->getType() == GLframework::ObjectType::Scene) continue;
			bool live = false;
			if (level)
				for (const auto& actor : level->getActors())
					for (const auto& component : actor->getComponents())
						if (auto* scene = dynamic_cast<GLengine::SceneComponent*>(component.get()))
							live |= mirrorObjectOf(*scene) == object;
			if (!live)
			{
				clearRemovedSelection(selection);
				return;
			}
		}
	}
}

GL_EDITOR::EditorStructureCommandOutcome GL_EDITOR::deleteEditorSelection(
	GLengine::World& world, bool editable, SelectionContext& selection,
	EditCommandStack& stack, GLframework::Scene* renderScene)
{
	auto reject = [](const std::string& reason)
	{
		EditorStructureCommandOutcome outcome;
		outcome.message = "Delete selection rejected: " + reason;
		return outcome;
	};
	if (!editable) return reject("world-read-only");
	if (selection.documentGeneration != sharedDocumentGeneration()
		|| selection.objectSelection.generation() != selection.documentGeneration)
		return reject("stale-generation");
	const auto* level = world.getPersistentLevel();
	if (!level) return reject("missing-level");

	// Resolve every selected entry through live owners. No fallback to just
	// deleting the primary if any member has expired or cannot be edited.
	std::unordered_map<GLengine::ActorComponent*, GLengine::Actor*> owners;
	std::unordered_map<GLframework::Object*, GLengine::Actor*> mirrors;
	std::unordered_map<std::string, std::size_t> actorIds;
	for (const auto& actor : level->getActors())
	{
		++actorIds[actor->getPersistentId()];
		for (const auto& component : actor->getComponents())
		{
			owners[component.get()] = actor.get();
			if (auto* scene = dynamic_cast<GLengine::SceneComponent*>(component.get()))
			{
				if (auto mirror = mirrorObjectOf(*scene))
				{
					auto entry = mirrors.emplace(mirror.get(), actor.get());
					if (!entry.second && entry.first->second != actor.get()) entry.first->second = nullptr;
				}
			}
		}
	}
	std::unordered_set<GLengine::Actor*> selected;
	if (selection.kind == SelectionKind::Object)
	{
		const auto objects = getSelectedObjects(selection);
		if (objects.size() != selection.objectSelection.selectionCount()) return reject("expired-object");
		for (const auto& object : objects) selected.insert(mirrors[object.get()]);
	}
	else if (selection.kind == SelectionKind::Component)
	{
		selected.insert(owners[selection.selectedComponent]);
		for (auto* component : selection.selectedComponents) selected.insert(owners[component]);
	}
	else if (selection.kind == SelectionKind::Actor && worldContainsActor(world, selection.selectedActor))
		selected.insert(selection.selectedActor);
	if (selected.empty() || selected.count(nullptr)) return reject("unresolved-selection");

	// Descendants are already in the ancestor's snapshot. Keep roots in
	// world order even when a child was clicked before its parent.
	auto roots = selected;
	for (auto* actor : selected)
		for (auto* member : collectEditorActorSubtree(world, *actor))
			if (member != actor) roots.erase(member);
	if (roots.empty()) return reject("cyclic-selection");

	auto composite = std::make_unique<CompositeCommand>();
	std::unordered_set<GLengine::Actor*> covered;
	std::vector<GLengine::Actor*> removed;
	for (const auto& actor : level->getActors())
	{
		if (!roots.count(actor.get())) continue;
		for (auto* member : collectEditorActorSubtree(world, *actor))
		{
			if (member->getPersistentId().empty() || actorIds[member->getPersistentId()] != 1)
				return reject("ambiguous-actor-id");
			if (!covered.insert(member).second) return reject("overlapping-subtrees");
			removed.push_back(member);
		}
		std::string error;
		auto command = makeDeleteEditorActorCommand(world, selection.documentGeneration, *actor, renderScene, &error);
		if (!command) return reject(error);
		composite->add(std::move(command));
	}
	for (auto* actor : selected)
		if (!covered.count(actor)) return reject("unresolved-subtree");
	return pushEditorStructureCommand(stack, std::move(composite), "Delete selection", &selection, &removed);
}

// ====================================================================== commands

std::unique_ptr<GL_EDITOR::EditCommand> GL_EDITOR::makeCreateEditorActorCommand(
	GLengine::World& world,
	DocumentGeneration generation,
	const std::string& actorName,
	std::string* error)
{
	if (sharedDocumentGeneration() != generation)
	{
		if (error != nullptr)
		{
			*error = "stale-generation";
		}
		return nullptr;
	}
	return std::make_unique<CreateActorCommand>(world, generation, actorName);
}

std::unique_ptr<GL_EDITOR::EditCommand> GL_EDITOR::makeDuplicateEditorActorCommand(
	GLengine::World& world,
	DocumentGeneration generation,
	GLengine::Actor& source,
	GLframework::Scene* renderScene,
	std::string* error)
{
	if (sharedDocumentGeneration() != generation)
	{
		if (error != nullptr)
		{
			*error = "stale-generation";
		}
		return nullptr;
	}
	if (!worldContainsActor(world, &source))
	{
		if (error != nullptr)
		{
			*error = "actor-not-in-world";
		}
		return nullptr;
	}
	if (source.getPersistentId().empty())
	{
		if (error != nullptr)
		{
			*error = "missing-persistent-id";
		}
		return nullptr;
	}
	// Validate the subtree (and cloneability) up front so a rejected duplicate
	// never touches the world or the command stack.
	EditorStructureSnapshot probe{};
	if (!captureEditorActorSubtreeSnapshot(world, source, &probe, error))
	{
		return nullptr;
	}
	for (const auto& actorSnapshot : probe.actors)
	{
		for (const auto& componentSnapshot : actorSnapshot.components)
		{
			if (componentSnapshot.kind != EditorStructureComponentKind::SceneComponent
				&& componentSnapshot.kind != EditorStructureComponentKind::MeshComponent
				&& componentSnapshot.kind != EditorStructureComponentKind::LegacyObjectComponent)
			{
				if (error != nullptr)
				{
					*error = "unsupported-component-for-duplicate";
				}
				return nullptr;
			}
		}
	}
	return std::make_unique<DuplicateActorCommand>(world, generation, source, renderScene);
}

std::unique_ptr<GL_EDITOR::EditCommand> GL_EDITOR::makeRenameEditorActorCommand(
	GLengine::World& world,
	DocumentGeneration generation,
	GLengine::Actor& actor,
	const std::string& newName,
	std::string* error)
{
	if (sharedDocumentGeneration() != generation)
	{
		if (error != nullptr)
		{
			*error = "stale-generation";
		}
		return nullptr;
	}
	if (!worldContainsActor(world, &actor))
	{
		if (error != nullptr)
		{
			*error = "actor-not-in-world";
		}
		return nullptr;
	}
	if (actor.getPersistentId().empty())
	{
		if (error != nullptr)
		{
			*error = "missing-persistent-id";
		}
		return nullptr;
	}
	const std::string name = trimmedName(newName);
	if (name.empty())
	{
		if (error != nullptr)
		{
			*error = "empty-name";
		}
		return nullptr;
	}
	if (actor.getName() == name)
	{
		if (error != nullptr)
		{
			*error = "no-change";
		}
		return nullptr;
	}
	return std::make_unique<RenameActorCommand>(world, generation, actor, name);
}

std::unique_ptr<GL_EDITOR::EditCommand> GL_EDITOR::makeDeleteEditorActorCommand(
	GLengine::World& world,
	DocumentGeneration generation,
	GLengine::Actor& root,
	GLframework::Scene* renderScene,
	std::string* error)
{
	if (sharedDocumentGeneration() != generation)
	{
		if (error != nullptr)
		{
			*error = "stale-generation";
		}
		return nullptr;
	}
	if (!worldContainsActor(world, &root))
	{
		if (error != nullptr)
		{
			*error = "actor-not-in-world";
		}
		return nullptr;
	}
	if (root.getPersistentId().empty())
	{
		if (error != nullptr)
		{
			*error = "missing-persistent-id";
		}
		return nullptr;
	}
	EditorStructureSnapshot probe{};
	if (!captureEditorActorSubtreeSnapshot(world, root, &probe, error))
	{
		return nullptr;
	}
	return std::make_unique<DeleteActorCommand>(world, generation, root, renderScene);
}

std::unique_ptr<GL_EDITOR::EditCommand> GL_EDITOR::makeReparentEditorActorCommand(
	GLengine::World& world,
	DocumentGeneration generation,
	GLengine::Actor& actor,
	GLengine::SceneComponent* newParent,
	GLframework::Scene* renderScene,
	std::string* error)
{
	if (sharedDocumentGeneration() != generation)
	{
		if (error != nullptr)
		{
			*error = "stale-generation";
		}
		return nullptr;
	}
	if (!worldContainsActor(world, &actor))
	{
		if (error != nullptr)
		{
			*error = "actor-not-in-world";
		}
		return nullptr;
	}
	if (actor.getPersistentId().empty())
	{
		if (error != nullptr)
		{
			*error = "missing-persistent-id";
		}
		return nullptr;
	}
	GLengine::SceneComponent* root = actor.getRootComponent();
	if (root == nullptr)
	{
		if (error != nullptr)
		{
			*error = "missing-root-component";
		}
		return nullptr;
	}
	if (newParent == root || (newParent != nullptr && root->wouldCreateAttachmentCycle(newParent)))
	{
		if (error != nullptr)
		{
			*error = "reparent-cycle";
		}
		return nullptr;
	}
	if (newParent != nullptr)
	{
		if (!worldContainsActor(world, newParent->getOwner()))
		{
			if (error != nullptr)
			{
				*error = "parent-not-in-world";
			}
			return nullptr;
		}
		if (newParent->getPersistentId().empty())
		{
			if (error != nullptr)
			{
				*error = "missing-parent-persistent-id";
			}
			return nullptr;
		}
	}
	if (root->getParent() == newParent)
	{
		if (error != nullptr)
		{
			*error = "already-attached-to-parent";
		}
		return nullptr;
	}
	if (root->getParent() != nullptr && root->getParent()->getPersistentId().empty())
	{
		if (error != nullptr)
		{
			*error = "missing-parent-persistent-id";
		}
		return nullptr;
	}
	return std::make_unique<ReparentActorCommand>(world, generation, actor, newParent, renderScene);
}

GL_EDITOR::EditorStructureCommandOutcome GL_EDITOR::pushEditorStructureCommand(
	EditCommandStack& stack,
	std::unique_ptr<EditCommand> command,
	const std::string& label,
	SelectionContext* selection,
	const std::vector<GLengine::Actor*>* removedActors)
{
	EditorStructureCommandOutcome outcome{};
	if (!command)
	{
		outcome.message = label + " rejected: command unavailable";
		return outcome;
	}
	const bool prune = selection && removedActors && selectionTouchesActors(*selection, *removedActors);
	const CommandApplyResult pushed = stack.push(std::move(command));
	if (!pushed.ok)
	{
		outcome.message = label + " rejected: " + pushed.reason;
		return outcome;
	}
	outcome.ok = true;
	if (prune) clearRemovedSelection(*selection);
	else if (selection && removedActors) selection->objectSelection.clearHistory();
	outcome.commandDepth = stack.getDepth();
	outcome.stateRevision = stack.getStateRevision();
	outcome.message = label + " recorded (commands=" + std::to_string(outcome.commandDepth)
		+ ", revision=" + std::to_string(outcome.stateRevision) + ")";
	return outcome;
}
