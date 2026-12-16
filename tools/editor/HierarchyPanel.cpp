#include "DocumentGeneration.h"
#include "EditCommand.h"
#include "EditorPanelContext.h"
#include "EditorPanelFacades.h"
#include "EditorSelectionState.h"
#include "EditorStructureCommands.h"
#include "WorldAuthority.h"
#include "../sceneSetup/WorldSceneBuilder.h"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "../../engine/Actor.h"
#include "../../engine/ActorComponent.h"
#include "../../engine/Level.h"
#include "../../engine/SceneComponent.h"
#include "../../engine/World.h"
#include "../../framework/object.h"
#include "../../framework/scene.h"
#include "../../light/directionalLight.h"
#include "../../light/light.h"
#include "../../light/pointLight.h"
#include "../../light/shadow/shadow.h"
#include "../../light/spotLight.h"
#include "../inspector/EngineWorldInspector.h"
#include "../inspector/SceneObjectInspector.h"
#include "../Logger/LogManager.h"
#include "../../third_party/imgui/imgui.h"

namespace
{
	using GL_EDITOR::getActorTypeName;
	using GL_EDITOR::getComponentTypeName;
	using GL_EDITOR::getEngineObjectDisplayName;
	using GL_EDITOR::getObjectDisplayName;

	// F6-3 structure editing UI: the hierarchy panel is the entry point for
	// create / rename / duplicate / delete / reparent. Menu items and keyboard
	// shortcuts only record a pending request; the request is executed after the
	// tree (and the ImGui iteration over the actor list) finished, because a
	// delete or duplicate mutates the level's actor array.

	struct HierarchyRenameState
	{
		GLengine::Actor* actor{ nullptr };
		char buffer[128]{};
		bool focusRequested{ false };
	};
	HierarchyRenameState gRenameState{};

	enum class HierarchyStructureAction
	{
		None,
		Create,
		Rename,
		Duplicate,
		Delete,
		Reparent,
	};

	struct HierarchyPendingStructureAction
	{
		HierarchyStructureAction kind{ HierarchyStructureAction::None };
		GLengine::Actor* actor{ nullptr };
		GLengine::SceneComponent* parent{ nullptr };
		std::string name{};
	};
	HierarchyPendingStructureAction gPendingStructureAction{};

	void requestCreateActor()
	{
		gPendingStructureAction = HierarchyPendingStructureAction{ HierarchyStructureAction::Create, nullptr, nullptr, {} };
	}

	void requestRenameActor(GLengine::Actor& actor, std::string name)
	{
		gPendingStructureAction = HierarchyPendingStructureAction{ HierarchyStructureAction::Rename, &actor, nullptr, std::move(name) };
	}

	void requestDuplicateActor(GLengine::Actor& actor)
	{
		gPendingStructureAction = HierarchyPendingStructureAction{ HierarchyStructureAction::Duplicate, &actor, nullptr, {} };
	}

	void requestDeleteActor(GLengine::Actor& actor)
	{
		gPendingStructureAction = HierarchyPendingStructureAction{ HierarchyStructureAction::Delete, &actor, nullptr, {} };
	}

	void requestReparentActor(GLengine::Actor& actor, GLengine::SceneComponent* parent)
	{
		gPendingStructureAction = HierarchyPendingStructureAction{ HierarchyStructureAction::Reparent, &actor, parent, {} };
	}

	void beginRenameActor(GLengine::Actor& actor)
	{
		gRenameState.actor = &actor;
		const std::string name = getEngineObjectDisplayName(actor, "Actor");
		std::size_t length = 0;
		while (length + 1 < sizeof(gRenameState.buffer) && length < name.size())
		{
			gRenameState.buffer[length] = name[length];
			++length;
		}
		gRenameState.buffer[length] = '\0';
		gRenameState.focusRequested = true;
	}

	void cancelRenameActor()
	{
		gRenameState = HierarchyRenameState{};
	}

	bool isRenamingActor(const GLengine::Actor& actor)
	{
		return gRenameState.actor == &actor;
	}

	bool hierarchyStructureReady(const GL_EDITOR::EditorPanelContext& context, std::string* error)
	{
		if (context.engineWorld == nullptr)
		{
			if (error != nullptr) *error = "no-world";
			return false;
		}
		if (!context.engineWorldEditable)
		{
			if (error != nullptr) *error = "world-read-only";
			return false;
		}
		if (context.editCommands == nullptr)
		{
			if (error != nullptr) *error = "no-command-stack";
			return false;
		}
		return true;
	}

	void reportStructureRejected(const GL_EDITOR::EditorPanelContext& context, const std::string& label, const std::string& error)
	{
		const std::string message = label + " rejected: " + error;
		LogError("Editor structure: " + message);
		if (context.setEditStatus)
		{
			context.setEditStatus(message);
		}
	}

	void finishStructureAction(const GL_EDITOR::EditorPanelContext& context, const GL_EDITOR::EditorStructureCommandOutcome& outcome)
	{
		if (outcome.ok)
		{
			LogInfo("Editor structure: " + outcome.message);
			if (context.markEditDirty)
			{
				context.markEditDirty();
			}
		}
		else
		{
			LogError("Editor structure: " + outcome.message);
		}
		if (context.setEditStatus)
		{
			context.setEditStatus(outcome.message);
		}
	}

	bool actorInList(const std::vector<GLengine::Actor*>& actors, const GLengine::Actor* actor)
	{
		return actor != nullptr && std::find(actors.begin(), actors.end(), actor) != actors.end();
	}

	void actionCreateActor(const GL_EDITOR::EditorPanelContext& context)
	{
		std::string error{};
		if (!hierarchyStructureReady(context, &error))
		{
			reportStructureRejected(context, "Actor create", error);
			return;
		}
		std::unique_ptr<GL_EDITOR::EditCommand> command = GL_EDITOR::makeCreateEditorActorCommand(
			*context.engineWorld, GL_EDITOR::sharedDocumentGeneration(), "", &error);
		if (!command)
		{
			reportStructureRejected(context, "Actor create", error);
			return;
		}
		finishStructureAction(context, GL_EDITOR::pushEditorStructureCommand(*context.editCommands, std::move(command), "Actor create"));
	}

	void actionRenameActor(const GL_EDITOR::EditorPanelContext& context, GLengine::Actor& actor, const std::string& newName)
	{
		std::string error{};
		if (!hierarchyStructureReady(context, &error))
		{
			reportStructureRejected(context, "Actor rename", error);
			return;
		}
		std::unique_ptr<GL_EDITOR::EditCommand> command = GL_EDITOR::makeRenameEditorActorCommand(
			*context.engineWorld, GL_EDITOR::sharedDocumentGeneration(), actor, newName, &error);
		if (!command)
		{
			if (error == "no-change")
			{
				return;
			}
			reportStructureRejected(context, "Actor rename", error);
			return;
		}
		finishStructureAction(context, GL_EDITOR::pushEditorStructureCommand(*context.editCommands, std::move(command), "Actor rename"));
	}

	void actionDuplicateActor(const GL_EDITOR::EditorPanelContext& context, GLengine::Actor& actor)
	{
		std::string error{};
		if (!hierarchyStructureReady(context, &error))
		{
			reportStructureRejected(context, "Actor duplicate", error);
			return;
		}
		std::unique_ptr<GL_EDITOR::EditCommand> command = GL_EDITOR::makeDuplicateEditorActorCommand(
			*context.engineWorld, GL_EDITOR::sharedDocumentGeneration(), actor, context.sceneOffScreen.get(), &error);
		if (!command)
		{
			reportStructureRejected(context, "Actor duplicate", error);
			return;
		}
		finishStructureAction(context, GL_EDITOR::pushEditorStructureCommand(*context.editCommands, std::move(command), "Actor duplicate"));
	}

	void actionDeleteActor(const GL_EDITOR::EditorPanelContext& context, GL_EDITOR::SelectionContext& selection, GLengine::Actor& actor)
	{
		std::string error{};
		if (!hierarchyStructureReady(context, &error))
		{
			reportStructureRejected(context, "Actor delete", error);
			return;
		}
		const std::vector<GLengine::Actor*> removedActors = GL_EDITOR::collectEditorActorSubtree(*context.engineWorld, actor);
		std::unique_ptr<GL_EDITOR::EditCommand> command = GL_EDITOR::makeDeleteEditorActorCommand(
			*context.engineWorld, GL_EDITOR::sharedDocumentGeneration(), actor, context.sceneOffScreen.get(), &error);
		if (!command)
		{
			reportStructureRejected(context, "Actor delete", error);
			return;
		}
		const GL_EDITOR::EditorStructureCommandOutcome outcome = GL_EDITOR::pushEditorStructureCommand(
			*context.editCommands, std::move(command), "Actor delete", &selection, &removedActors);
		if (outcome.ok && actorInList(removedActors, gRenameState.actor))
		{
			cancelRenameActor();
		}
		finishStructureAction(context, outcome);
	}

	void actionReparentActor(const GL_EDITOR::EditorPanelContext& context, GLengine::Actor& actor, GLengine::SceneComponent* newParent)
	{
		std::string error{};
		if (!hierarchyStructureReady(context, &error))
		{
			reportStructureRejected(context, "Actor reparent", error);
			return;
		}
		std::unique_ptr<GL_EDITOR::EditCommand> command = GL_EDITOR::makeReparentEditorActorCommand(
			*context.engineWorld, GL_EDITOR::sharedDocumentGeneration(), actor, newParent, context.sceneOffScreen.get(), &error);
		if (!command)
		{
			reportStructureRejected(context, "Actor reparent", error);
			return;
		}
		finishStructureAction(context, GL_EDITOR::pushEditorStructureCommand(*context.editCommands, std::move(command), "Actor reparent"));
	}

	void flushPendingHierarchyAction(const GL_EDITOR::EditorPanelContext& context, GL_EDITOR::SelectionContext& selection)
	{
		if (gPendingStructureAction.kind == HierarchyStructureAction::None)
		{
			return;
		}
		const HierarchyPendingStructureAction action = gPendingStructureAction;
		gPendingStructureAction = HierarchyPendingStructureAction{};
		switch (action.kind)
		{
		case HierarchyStructureAction::Create:
			actionCreateActor(context);
			break;
		case HierarchyStructureAction::Rename:
			if (action.actor != nullptr)
			{
				actionRenameActor(context, *action.actor, action.name);
			}
			break;
		case HierarchyStructureAction::Duplicate:
			if (action.actor != nullptr)
			{
				actionDuplicateActor(context, *action.actor);
			}
			break;
		case HierarchyStructureAction::Delete:
			if (action.actor != nullptr)
			{
				actionDeleteActor(context, selection, *action.actor);
			}
			break;
		case HierarchyStructureAction::Reparent:
			if (action.actor != nullptr)
			{
				actionReparentActor(context, *action.actor, action.parent);
			}
			break;
		default:
			break;
		}
	}

	void renderObjectHierarchyNode(const std::shared_ptr<GLframework::Object>& object, GL_EDITOR::SelectionContext& selection)
	{
		if (!object) return;

		// F5-2: every object in the ordered selection is highlighted; the last
		// one is the primary that the inspector shows.
		const bool isSelected = GL_EDITOR::isObjectSelected(selection, object);
		const bool hasChildren = !object->getChildren().empty();

		ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth;
		if (!hasChildren) flags |= ImGuiTreeNodeFlags_Leaf;
		if (isSelected) flags |= ImGuiTreeNodeFlags_Selected;

		ImGui::PushID(object.get());
		const bool isOpen = ImGui::TreeNodeEx("node", flags, "%s", getObjectDisplayName(object).c_str());
		if (ImGui::IsItemClicked())
		{
			if (ImGui::GetIO().KeyCtrl)
			{
				GL_EDITOR::toggleObjectSelection(selection, object);
			}
			else
			{
				GL_EDITOR::selectObject(selection, object);
			}
		}

		if (isOpen)
		{
			for (const auto& child : object->getChildren())
			{
				renderObjectHierarchyNode(child, selection);
			}
			ImGui::TreePop();
		}
		ImGui::PopID();
	}

	void renderActorHierarchyNode(
		GLengine::Actor& actor,
		const GL_EDITOR::EditorPanelContext& context,
		GL_EDITOR::SelectionContext& selection)
	{
		const bool isSelected = selection.kind == GL_EDITOR::SelectionKind::Actor && GL_EDITOR::getSelectedActor(selection) == &actor;
		const bool hasComponents = !actor.getComponents().empty();
		const bool structureEditable =
			context.engineWorld != nullptr && context.engineWorldEditable && context.editCommands != nullptr;

		ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth;
		if (!hasComponents) flags |= ImGuiTreeNodeFlags_Leaf;
		if (isSelected) flags |= ImGuiTreeNodeFlags_Selected;

		ImGui::PushID(&actor);
		const std::string actorName = getEngineObjectDisplayName(actor, "Actor");
		const std::string actorTypeName = getActorTypeName(actor);
		const bool renaming = isRenamingActor(actor);
		const std::string actorLabel = renaming ? std::string{} : (actorName + " (" + actorTypeName + ")");
		const bool isOpen = ImGui::TreeNodeEx(
			"actor",
			flags,
			"%s",
			actorLabel.c_str()
		);
		if (ImGui::IsItemClicked())
		{
			// W1 (task-22): tree selection shares the displayed-frame
			// WorldIndex resolver with viewport picking; a raw row pointer is
			// never selected without a current-frame identity hit.
			const GL_EDITOR::WorldCommitStamp treeCommit = GL_EDITOR::makeWorldCommitStamp(
				GL_EDITOR::sharedDocumentGeneration(),
				context.editCommands,
				GL_SCENE::worldProjectionVersion()
			);
			const GL_EDITOR::HierarchySelectionApplyResult applied = GL_EDITOR::applyHierarchyActorSelection(
				GL_EDITOR::displayedWorldIndex(),
				treeCommit,
				actor,
				selection,
				actorName
			);
			if (!applied.selected && context.setEditStatus)
			{
				context.setEditStatus("Tree selection ignored (" + applied.reason + ")");
			}
		}

		if (ImGui::BeginPopupContextItem("actor-structure-menu"))
		{
			if (ImGui::MenuItem("Rename", "F2", false, structureEditable))
			{
				beginRenameActor(actor);
			}
			if (ImGui::MenuItem("Duplicate", "Ctrl+D", false, structureEditable))
			{
				requestDuplicateActor(actor);
			}
			if (ImGui::MenuItem("Delete", "Del", false, structureEditable))
			{
				requestDeleteActor(actor);
			}
			ImGui::Separator();
			if (ImGui::BeginMenu("Reparent To", structureEditable))
			{
				GLengine::SceneComponent* currentParent = actor.getRootComponent() ? actor.getRootComponent()->getParent() : nullptr;
				if (ImGui::MenuItem("Scene Root", nullptr, false, currentParent != nullptr))
				{
					requestReparentActor(actor, nullptr);
				}
				GLengine::World* world = context.engineWorld;
				GLengine::Level* level = world != nullptr ? world->getPersistentLevel() : nullptr;
				if (world != nullptr && level != nullptr)
				{
					const std::vector<GLengine::Actor*> subtree = GL_EDITOR::collectEditorActorSubtree(*world, actor);
					for (const auto& candidate : level->getActors())
					{
						if (!candidate || candidate.get() == &actor)
						{
							continue;
						}
						if (actorInList(subtree, candidate.get()))
						{
							continue;
						}
						GLengine::SceneComponent* candidateRoot = candidate->getRootComponent();
						if (candidateRoot == nullptr)
						{
							continue;
						}
						const std::string candidateName = getEngineObjectDisplayName(*candidate, "Actor");
						ImGui::PushID(candidate.get());
						if (ImGui::MenuItem(candidateName.c_str(), nullptr, currentParent == candidateRoot, currentParent != candidateRoot))
						{
							requestReparentActor(actor, candidateRoot);
						}
						ImGui::PopID();
					}
				}
				ImGui::EndMenu();
			}
			if (!structureEditable)
			{
				ImGui::TextDisabled("Read-only World");
			}
			ImGui::EndPopup();
		}

		if (renaming)
		{
			ImGui::SameLine();
			ImGui::SetNextItemWidth(200.0f);
			if (gRenameState.focusRequested)
			{
				ImGui::SetKeyboardFocusHere();
				gRenameState.focusRequested = false;
			}
			ImGui::InputText(
				"##actor-rename",
				gRenameState.buffer,
				sizeof(gRenameState.buffer),
				ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll
			);
			if (ImGui::IsKeyPressed(ImGuiKey_Escape, false))
			{
				cancelRenameActor();
			}
			else if (ImGui::IsItemDeactivated() && ImGui::IsItemDeactivatedAfterEdit())
			{
				requestRenameActor(actor, std::string(gRenameState.buffer));
				cancelRenameActor();
			}
			else if (ImGui::IsItemDeactivated())
			{
				cancelRenameActor();
			}
		}

		if (isOpen)
		{
			for (const auto& component : actor.getComponents())
			{
				if (!component)
				{
					continue;
				}

				ImGuiTreeNodeFlags componentFlags =
					ImGuiTreeNodeFlags_Leaf
					| ImGuiTreeNodeFlags_NoTreePushOnOpen
					| ImGuiTreeNodeFlags_SpanAvailWidth;
				const bool componentSelected =
					selection.kind == GL_EDITOR::SelectionKind::Component
					&& GL_EDITOR::isComponentMultiSelected(selection, component.get());
				if (componentSelected)
				{
					componentFlags |= ImGuiTreeNodeFlags_Selected;
				}
				const std::string componentName = getEngineObjectDisplayName(*component, "Component");
				const std::string componentTypeName = getComponentTypeName(*component);
				ImGui::PushID(component.get());
				ImGui::TreeNodeEx(
					"component",
					componentFlags,
					"%s (%s)",
					componentName.c_str(),
					componentTypeName.c_str()
				);
				if (ImGui::IsItemClicked())
				{
					// W1 (task-22): component rows resolve through the same
					// displayed-frame WorldIndex; the row must still be the
					// live selection target bound to its owning actor.
					const GL_EDITOR::WorldCommitStamp treeCommit = GL_EDITOR::makeWorldCommitStamp(
						GL_EDITOR::sharedDocumentGeneration(),
						context.editCommands,
						GL_SCENE::worldProjectionVersion()
					);
					const GL_EDITOR::HierarchySelectionApplyResult applied = GL_EDITOR::applyHierarchyComponentSelection(
						GL_EDITOR::displayedWorldIndex(),
						treeCommit,
						*component,
						selection,
						componentName,
						ImGui::GetIO().KeyCtrl
					);
					if (!applied.selected && context.setEditStatus)
					{
						context.setEditStatus("Tree selection ignored (" + applied.reason + ")");
					}
				}
				ImGui::PopID();
			}
			ImGui::TreePop();
		}
		ImGui::PopID();
	}

	void renderEngineWorldHierarchy(
		GLengine::World* world,
		const GL_EDITOR::EditorPanelContext& context,
		GL_EDITOR::SelectionContext& selection)
	{
		if (!world)
		{
			ImGui::TextUnformatted("No runtime engine World.");
			return;
		}

		const GLengine::Level* level = world->getPersistentLevel();
		const int actorCount = level ? static_cast<int>(level->getActors().size()) : 0;
		const std::string worldName = getEngineObjectDisplayName(*world, "World");
		const bool structureEditable =
			context.engineWorld != nullptr && context.engineWorldEditable && context.editCommands != nullptr;
		ImGui::PushID(world);
		const bool worldOpen = ImGui::TreeNodeEx(
			"engine-world",
			ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth,
			"%s (actors=%d)",
			worldName.c_str(),
			actorCount
		);
		if (ImGui::BeginPopupContextItem("world-structure-menu"))
		{
			if (ImGui::MenuItem("Create Empty Actor", nullptr, false, structureEditable))
			{
				requestCreateActor();
			}
			if (!structureEditable)
			{
				ImGui::TextDisabled("Read-only World");
			}
			ImGui::EndPopup();
		}
		if (worldOpen)
		{
			if (!level)
			{
				ImGui::TextUnformatted("No persistent level.");
			}
			else
			{
				const std::string levelName = getEngineObjectDisplayName(*level, "Persistent Level");
				ImGui::PushID(level);
				const bool levelOpen = ImGui::TreeNodeEx(
					"persistent-level",
					ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth,
					"%s",
					levelName.c_str()
				);
				if (levelOpen)
				{
					for (const auto& actor : level->getActors())
					{
						if (actor)
						{
							renderActorHierarchyNode(*actor, context, selection);
						}
					}
					ImGui::TreePop();
				}
				ImGui::PopID();
			}
			ImGui::TreePop();
		}
		ImGui::PopID();
	}

	void renderLightHierarchyNode(const std::shared_ptr<GLframework::Light>& light, const std::string& fallbackName, GL_EDITOR::SelectionContext& selection)
	{
		if (!light) return;

		if (light->getName().empty())
		{
			light->setName(fallbackName);
		}

		const auto selectedObject = GL_EDITOR::getSelectedObject(selection);
		const bool isSelected = selection.kind == GL_EDITOR::SelectionKind::Object && selectedObject && selectedObject.get() == light.get();
		const auto shadow = light->getShadow();
		const bool hasChildren = shadow != nullptr;

		ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth;
		if (!hasChildren) flags |= ImGuiTreeNodeFlags_Leaf;
		if (isSelected) flags |= ImGuiTreeNodeFlags_Selected;

		ImGui::PushID(light.get());
		const bool isOpen = ImGui::TreeNodeEx("light", flags, "%s", getObjectDisplayName(light).c_str());
		if (ImGui::IsItemClicked())
		{
			GL_EDITOR::selectObject(selection, light);
		}

		if (isOpen)
		{
			if (shadow)
			{
				const auto selectedShadow = GL_EDITOR::getSelectedShadow(selection);
				const bool shadowSelected = selection.kind == GL_EDITOR::SelectionKind::Shadow && selectedShadow && selectedShadow.get() == shadow.get();
				ImGuiTreeNodeFlags shadowFlags = ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen | ImGuiTreeNodeFlags_SpanAvailWidth;
				if (shadowSelected) shadowFlags |= ImGuiTreeNodeFlags_Selected;

				ImGui::PushID(shadow.get());
				ImGui::TreeNodeEx("shadow", shadowFlags, "%s", GL_EDITOR::getShadowTypeName(shadow).c_str());
				if (ImGui::IsItemClicked())
				{
					GL_EDITOR::selectShadow(selection, shadow, getObjectDisplayName(light) + " Shadow");
				}

				if (shadow->mCamera)
				{
					const bool cameraSelected = selection.kind == GL_EDITOR::SelectionKind::Camera && GL_EDITOR::getSelectedCamera(selection) == shadow->mCamera.get();
					ImGuiTreeNodeFlags cameraFlags = ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen | ImGuiTreeNodeFlags_SpanAvailWidth;
					if (cameraSelected) cameraFlags |= ImGuiTreeNodeFlags_Selected;

					ImGui::TreeNodeEx("shadow-camera", cameraFlags, "%s", "Shadow Camera");
					if (ImGui::IsItemClicked())
					{
						GL_EDITOR::selectCamera(selection, shadow->mCamera.get(), getObjectDisplayName(light) + " Shadow Camera");
					}
				}

				ImGui::PopID();
			}

			ImGui::TreePop();
		}

		ImGui::PopID();
	}
}

void GL_EDITOR::drawHierarchyPanel(const EditorPanelContext& context, SelectionContext& selection)
{
	ImGui::Begin("hierarchy");

	const bool structureEditable =
		context.engineWorld != nullptr && context.engineWorldEditable && context.editCommands != nullptr;

	ImGui::BeginDisabled(!selection.objectSelection.canNavigate(false));
	if (ImGui::Button("Back##object-selection")) navigateObjectSelection(selection, false);
	ImGui::EndDisabled();
	ImGui::SameLine();
	ImGui::BeginDisabled(!selection.objectSelection.canNavigate(true));
	if (ImGui::Button("Forward##object-selection")) navigateObjectSelection(selection, true);
	ImGui::EndDisabled();
	ImGui::SameLine();
	const std::size_t count = selection.kind == SelectionKind::Component ? selection.selectedComponents.size()
		: selection.kind == SelectionKind::Object ? selection.objectSelection.selectionCount()
		: selection.kind == SelectionKind::None ? 0u : 1u;
	ImGui::TextDisabled("%zu selected", count);
	ImGui::TextDisabled("Shift + drag to select. Ctrl to toggle.");

	if (ImGui::CollapsingHeader("Scenes", ImGuiTreeNodeFlags_DefaultOpen))
	{
		renderObjectHierarchyNode(context.sceneOffScreen, selection);
		renderObjectHierarchyNode(context.sceneInScreen, selection);
	}

	if (ImGui::CollapsingHeader("Engine World", ImGuiTreeNodeFlags_DefaultOpen))
	{
		renderEngineWorldHierarchy(context.engineWorld, context, selection);
	}

	if (ImGui::CollapsingHeader("Lights", ImGuiTreeNodeFlags_DefaultOpen))
	{
		renderLightHierarchyNode(context.directionalLight, "Directional Light", selection);
		renderLightHierarchyNode(context.spotLight, "Spot Light", selection);
		if (context.pointLights)
		{
			for (std::size_t index = 0; index < context.pointLights->size(); ++index)
			{
				renderLightHierarchyNode((*context.pointLights)[index], std::string("Point Light ") + std::to_string(index), selection);
			}
		}
	}

	if (ImGui::CollapsingHeader("Cameras", ImGuiTreeNodeFlags_DefaultOpen) && context.mainCamera)
	{
		const bool cameraSelected = selection.kind == SelectionKind::Camera && getSelectedCamera(selection) == context.mainCamera;
		ImGuiTreeNodeFlags cameraFlags = ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen | ImGuiTreeNodeFlags_SpanAvailWidth;
		if (cameraSelected) cameraFlags |= ImGuiTreeNodeFlags_Selected;
		ImGui::TreeNodeEx("main-camera", cameraFlags, "%s", "Main Camera");
		if (ImGui::IsItemClicked())
		{
			selectCamera(selection, context.mainCamera, "Main Camera");
		}
	}

	// F6-3: structure action entry points. The same commands are reachable from
	// the actor context menu, these shortcuts and the inspector buttons.
	ImGui::Separator();
	ImGui::BeginDisabled(!structureEditable);
	if (ImGui::Button("Create Empty Actor##hierarchy"))
	{
		requestCreateActor();
	}
	const bool multi = selection.objectSelection.selectionCount() > 1 || selection.selectedComponents.size() > 1;
	bool deleteSelection = false;
	if (multi)
	{
		ImGui::BeginDisabled(gRenameState.actor != nullptr);
		deleteSelection = ImGui::Button("Delete selected actors##hierarchy");
		ImGui::EndDisabled();
	}
	ImGui::EndDisabled();
	if (!structureEditable && context.engineWorld != nullptr)
	{
		ImGui::SameLine();
		ImGui::TextDisabled("Read-only World");
	}
	if (structureEditable
		&& gRenameState.actor == nullptr
		&& !ImGui::GetIO().WantTextInput
		&& !ImGui::IsAnyItemActive()
		&& ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)
		&& !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel))
	{
		EditorStructureTarget target{};
		if (resolveEditorStructureTarget(selection, *context.engineWorld, &target) && target.actor != nullptr)
		{
			if (ImGui::IsKeyPressed(ImGuiKey_Delete, false))
			{
				deleteSelection = true;
			}
			else if (ImGui::IsKeyPressed(ImGuiKey_D, false) && ImGui::GetIO().KeyCtrl)
			{
				requestDuplicateActor(*target.actor);
			}
			else if (ImGui::IsKeyPressed(ImGuiKey_F2, false))
			{
				beginRenameActor(*target.actor);
			}
		}
	}

	ImGui::End();
	if (structureEditable && deleteSelection && gPendingStructureAction.kind == HierarchyStructureAction::None)
	{
		finishStructureAction(context, deleteEditorSelection(*context.engineWorld, context.engineWorldEditable,
			selection, *context.editCommands, context.sceneOffScreen.get()));
	}
	flushPendingHierarchyAction(context, selection);
}
