#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "../../third_party/glm/glm.hpp"
#include "../../engine/ActorAdapters.h"
#include "../../engine/Transform.h"
#include "EditCommand.h"
#include "EditorSelectionState.h"

namespace GLengine
{
	class Actor;
	class SceneComponent;
	class World;
}

namespace GLframework
{
	class Mesh;
	class Light;
	class Object;
	class Scene;
}

namespace GL_EDITOR
{
	// F6 structure commands: create / duplicate / rename / delete / reparent for
	// editor actors. Every command works on a real GLengine::World and keeps the
	// render mirrors (the GLframework::Object instances owned by the actor's
	// components and attached to the render scene) in sync with the engine
	// hierarchy.

	// ---------------------------------------------------------------- snapshots

	enum class EditorStructureComponentKind
	{
		SceneComponent,
		MeshComponent,
		LightComponent,
		LegacyObjectComponent,
	};

	struct EditorStructureComponentSnapshot
	{
		EditorStructureComponentKind kind{ EditorStructureComponentKind::SceneComponent };
		std::string name{};
		std::string persistentId{};
		GLengine::Transform relativeTransform{};
		std::shared_ptr<GLframework::Mesh> mesh{};
		GLengine::MeshAssetBinding meshBinding{};
		std::shared_ptr<GLframework::Light> light{};
		std::shared_ptr<GLframework::Object> legacyObject{};
		std::shared_ptr<GLframework::Object> mirror{};
		std::weak_ptr<GLframework::Object> mirrorParent{};
		int parentActorIndex{ -1 };
		int parentComponentIndex{ -1 };
		std::string externalParentPersistentId{};
	};

	struct EditorStructureActorSnapshot
	{
		std::string name{};
		std::string persistentId{};
		int rootIndex{ -1 };
		std::vector<EditorStructureComponentSnapshot> components{};
	};

	struct EditorStructureSnapshot
	{
		std::vector<EditorStructureActorSnapshot> actors{};
		std::size_t totalComponentCount{ 0 };
	};

	// ISS-E40: deep-payload byte estimate of a snapshot (vector storage, actor /
	// component records, owned strings, and the render/resource wrappers the
	// snapshot keeps alive: mirrors, cloned meshes, lights). Shared geometry /
	// material / GPU data is not owned by the snapshot and is not counted.
	// Structure commands fold this estimate into byteSize().
	std::size_t editorStructureSnapshotByteSize(const EditorStructureSnapshot& snapshot);

	// ---------------------------------------------------------------- queries

	// Root first, then every actor reachable through a SceneComponent child link
	// (breadth first, stable order). Empty when root is not in the world's
	// persistent level.
	std::vector<GLengine::Actor*> collectEditorActorSubtree(GLengine::World& world, GLengine::Actor& root);

	GLengine::Actor* findEditorActorByPersistentId(GLengine::World& world, const std::string& persistentId);
	GLengine::SceneComponent* findEditorSceneComponentByPersistentId(GLengine::World& world, const std::string& persistentId);

	// Captures every actor of the subtree and every SceneComponent of those
	// actors (name, persistentId, relative transform, resource handle, render
	// mirror) plus parent links. Returns false with `error` set for unsupported
	// component types (camera components) or missing mirrors.
	bool captureEditorActorSubtreeSnapshot(
		GLengine::World& world,
		GLengine::Actor& root,
		EditorStructureSnapshot* out,
		std::string* error = nullptr);

	struct EditorStructureTarget
	{
		GLengine::Actor* actor{ nullptr };
		GLengine::SceneComponent* rootComponent{ nullptr };
		std::shared_ptr<GLframework::Object> mirror{};
		std::string persistentId{};
		std::string displayName{};
	};

	bool resolveEditorStructureTargetForActor(GLengine::World& world, GLengine::Actor& actor, EditorStructureTarget* out);

	// Resolves the current selection (Actor / Component / Object selection) to
	// the owning actor. Returns false when nothing structural is selected.
	bool resolveEditorStructureTarget(SelectionContext& selection, GLengine::World& world, EditorStructureTarget* out);

	// F6-3 UI gate: the structure actions are only offered when the world is
	// editable (`engineWorldEditable`). Returns false with `error` set to
	// "world-read-only" or "no-selection".
	bool resolveEditableEditorStructureTarget(
		SelectionContext& selection,
		GLengine::World& world,
		bool worldEditable,
		EditorStructureTarget* out,
		std::string* error = nullptr);

	// ---------------------------------------------------------------- actions

	// F6-3 "New Actor": creates an Actor and one root SceneComponent with freshly
	// allocated, world-unique persistentIds
	// (actor:editor-created:editor-structure:actor-<n>,
	//  component:editor-created:editor-structure:actor-<n>:root).
	bool editorCreateEmptyActor(
		GLengine::World& world,
		const std::string& actorName,
		GLengine::Actor** createdActor = nullptr,
		std::string* error = nullptr);

	// Renames the actor, its root component (when it follows the "<actor> Root"
	// or "<actor>" convention) and the legacy mirror object. Empty name is
	// rejected.
	bool editorRenameActor(
		GLengine::World& world,
		GLengine::Actor& actor,
		const std::string& newName,
		std::string* error = nullptr);

	// Deletes the actor subtree (every actor reachable through child component
	// links) from the world and releases the render mirrors from the scene graph;
	// the mirror shared_ptr instances stay alive in the subtree snapshot, so a
	// later restore re-attaches the exact same objects.
	bool editorDeleteActorSubtree(
		GLengine::World& world,
		GLengine::Actor& root,
		GLframework::Scene* renderScene = nullptr,
		std::string* error = nullptr);

	// Re-attaches the actor's root component to newParent (nullptr = world root).
	// Rejects cycles, unknown parents and no-op reparents. Keeps the root render
	// mirror attached under the nearest mirror ancestor of the new parent and
	// refreshes world-matrix overrides of the moved subtree.
	bool editorReparentActor(
		GLengine::World& world,
		GLengine::Actor& actor,
		GLengine::SceneComponent* newParent,
		GLframework::Scene* renderScene = nullptr,
		std::string* error = nullptr);

	// Deep copy: every actor of the subtree is re-created with new persistentIds
	// under the "editor-structure:dup-<n>-..." namespace; scene components and
	// mesh components are copied; mesh mirrors are cloned (new Mesh wrapper
	// sharing geometry/material) and attached under the cloned counterpart of
	// their original mirror parent when renderScene is non-null. Light / legacy
	// / camera components are rejected ("unsupported-component-for-duplicate").
	bool buildDuplicateSnapshot(
		GLengine::World& world,
		GLengine::Actor& source,
		GLframework::Scene* renderScene,
		EditorStructureSnapshot* out,
		std::string* error = nullptr);

	bool editorDuplicateActorSubtree(
		GLengine::World& world,
		GLengine::Actor& source,
		GLframework::Scene* renderScene,
		std::vector<GLengine::Actor*>* createdActors = nullptr,
		std::string* error = nullptr);

	// Restores a snapshot: spawns the actors and components (same persistentIds),
	// re-attaches internal/external parents, re-attaches the captured mirrors and
	// refreshes their world matrices. Returns false (and rolls back created
	// actors) when a persistentId is already in use or a parent cannot be
	// resolved.
	bool restoreEditorStructureSnapshot(
		GLengine::World& world,
		const EditorStructureSnapshot& immutableSnapshot,
		GLframework::Scene* renderScene = nullptr,
		std::string* error = nullptr);

	// Use while the actors are live. The stack path checks membership before
	// deletion and clears affected selections only after successful commit.
	void pruneEditorStructureSelectionForRemovedActors(
		SelectionContext& selection,
		const std::vector<GLengine::Actor*>& removedActors);

	void pruneMissingEditorSelection(SelectionContext& selection, GLengine::World& world);

	// F6-3 UI: pushes a structure command onto the shared command stack, prunes a
	// selection that pointed at removed actors once the push succeeded, and
	// returns the recorded depth / revision together with a status line.
	struct EditorStructureCommandOutcome
	{
		bool ok{ false };
		std::size_t commandDepth{ 0 };
		std::uint64_t stateRevision{ 0 };
		std::string message{};
	};

	EditorStructureCommandOutcome deleteEditorSelection(
		GLengine::World& world, bool editable, SelectionContext& selection,
		EditCommandStack& stack, GLframework::Scene* renderScene);

	EditorStructureCommandOutcome pushEditorStructureCommand(
		EditCommandStack& stack,
		std::unique_ptr<EditCommand> command,
		const std::string& label,
		SelectionContext* selection = nullptr,
		const std::vector<GLengine::Actor*>* removedActors = nullptr);

	// ---------------------------------------------------------------- commands

	// All factories validate up front and return nullptr with `error` set when
	// the command cannot be created. Commands resolve their target by
	// persistentId at apply/undo time and reject stale document generations.

	std::unique_ptr<EditCommand> makeCreateEditorActorCommand(
		GLengine::World& world,
		DocumentGeneration generation,
		const std::string& actorName,
		std::string* error = nullptr);

	std::unique_ptr<EditCommand> makeDuplicateEditorActorCommand(
		GLengine::World& world,
		DocumentGeneration generation,
		GLengine::Actor& source,
		GLframework::Scene* renderScene = nullptr,
		std::string* error = nullptr);

	std::unique_ptr<EditCommand> makeRenameEditorActorCommand(
		GLengine::World& world,
		DocumentGeneration generation,
		GLengine::Actor& actor,
		const std::string& newName,
		std::string* error = nullptr);

	std::unique_ptr<EditCommand> makeDeleteEditorActorCommand(
		GLengine::World& world,
		DocumentGeneration generation,
		GLengine::Actor& root,
		GLframework::Scene* renderScene = nullptr,
		std::string* error = nullptr);

	std::unique_ptr<EditCommand> makeReparentEditorActorCommand(
		GLengine::World& world,
		DocumentGeneration generation,
		GLengine::Actor& actor,
		GLengine::SceneComponent* newParent,
		GLframework::Scene* renderScene = nullptr,
		std::string* error = nullptr);
}
