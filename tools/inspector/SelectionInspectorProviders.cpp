#include "SelectionInspectorProviders.h"

#include "../editor/EditorPanelContext.h"
#include "../editor/EditorSelectionState.h"
#include "../editor/DocumentGeneration.h"
#include "../editor/EditCommand.h"
#include "../editor/EditorStructureCommands.h"

#include <cassert>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "../../engine/Actor.h"
#include "../../engine/ActorComponent.h"
#include "../../engine/AssetRegistry.h"
#include "../../engine/World.h"
#include "../../framework/object.h"
#include "../../light/light.h"
#include "../../light/shadow/shadow.h"
#include "../../mesh/mesh.h"
#include "../editor/EditorWorldActions.h"
#include "../editor/SceneTransformSnapshot.h"
#include "../editor/WorldAuthority.h"
#include "AssetInspector.h"
#include "EngineWorldInspector.h"
#include "MaterialInspector.h"
#include "PropertyInspector.h"
#include "SceneObjectInspector.h"
#include "../../third_party/imgui/imgui.h"
#include "../Logger/LogManager.h"

namespace
{
	void registerDefaultProvider(
		GL_EDITOR::SelectionInspectorProviderRegistry& registry,
		GL_EDITOR::SelectionInspectorProvider provider
	)
	{
		const bool registered = registry.registerProvider(std::move(provider));
		(void)registered;
		assert(registered);
	}

	void renderLightInspector(const std::shared_ptr<GLframework::Light>& light, GL_EDITOR::SelectionContext& selection, bool editable)
	{
		// W7 (task-23): inside an editable World-authority session the legacy
		// renderer Light is display-only; edits go through the Engine World
		// Light component (WorldResolvedLight commands).
		if (!editable)
		{
			ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.35f, 1.0f), "%s", GL_EDITOR::legacyLightInspectorReadOnlyHint());
		}
		const auto lightProperties = GL_EDITOR::buildLightPropertySchema(light, editable);
		GL_EDITOR::drawProperties(lightProperties);

		if (light->getShadow())
		{
			ImGui::Text("Shadow: %s", GL_EDITOR::getShadowTypeName(light->getShadow()).c_str());
			if (ImGui::Button("Inspect Shadow"))
			{
				GL_EDITOR::selectShadow(selection, light->getShadow(), GL_EDITOR::getObjectDisplayName(light) + " Shadow");
			}
		}
	}

	void renderShadowInspector(const std::shared_ptr<GLframework::Shadow>& shadow, GL_EDITOR::SelectionContext& selection)
	{
		const auto shadowProperties = GL_EDITOR::buildShadowPropertySchema(shadow);
		GL_EDITOR::drawProperties(shadowProperties);

		if (shadow->mCamera)
		{
			if (ImGui::Button("Inspect Shadow Camera"))
			{
				GL_EDITOR::selectCamera(selection, shadow->mCamera.get(), selection.label + " Camera");
			}
		}
	}

	void renderCameraInspector(Camera* selectedCamera, bool editable)
	{
		if (!selectedCamera) return;

		// W7 (task-23): inside an editable World-authority session the legacy
		// renderer Camera is display-only; edits go through the Engine World
		// Camera component (WorldResolvedCamera commands).
		if (!editable)
		{
			ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.35f, 1.0f), "%s", GL_EDITOR::legacyCameraInspectorReadOnlyHint());
		}
		const auto cameraProperties = GL_EDITOR::buildCameraPropertySchema(selectedCamera, editable);
		GL_EDITOR::drawProperties(cameraProperties);
	}

	void renderActorInspector(GLengine::Actor& actor, const GL_EDITOR::EditorPanelContext& panelContext)
	{
		const auto actorProperties = GL_EDITOR::buildActorPropertySchema(actor, panelContext.engineWorldEditable);
		GL_EDITOR::drawProperties(actorProperties);

		if (ImGui::TreeNodeEx("actor-components", ImGuiTreeNodeFlags_DefaultOpen, "%s", "Components"))
		{
			for (const auto& component : actor.getComponents())
			{
				if (!component)
				{
					continue;
				}

				const std::string componentName = GL_EDITOR::getEngineObjectDisplayName(*component, "Component");
				const std::string componentTypeName = GL_EDITOR::getComponentTypeName(*component);
				ImGui::PushID(component.get());
				const bool componentOpen = ImGui::TreeNodeEx(
					"component-properties",
					ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth,
					"%s (%s)",
					componentName.c_str(),
					componentTypeName.c_str()
				);
				if (componentOpen)
				{
					const auto componentProperties = GL_EDITOR::buildComponentPropertySchema(
						*component,
						panelContext.engineWorldEditable,
						panelContext.editTransactions,
						panelContext.editCommands,
						panelContext.pendingTransformEdit,
						panelContext.pendingLightEdit,
						panelContext.pendingCameraEdit
					);
					GL_EDITOR::drawProperties(componentProperties);
					ImGui::TreePop();
				}
				ImGui::PopID();
			}
			ImGui::TreePop();
		}
	}

	void renderComponentInspector(GLengine::ActorComponent& component, const GL_EDITOR::EditorPanelContext& panelContext)
	{
		const auto componentProperties = GL_EDITOR::buildComponentPropertySchema(
			component,
			panelContext.engineWorldEditable,
			panelContext.editTransactions,
			panelContext.editCommands,
			panelContext.pendingTransformEdit,
			panelContext.pendingLightEdit,
			panelContext.pendingCameraEdit
		);
		GL_EDITOR::drawProperties(componentProperties);
	}

	void renderAssetInspector(const GLengine::AssetRegistry* assetRegistry, const std::string& assetHandle)
	{
		if (!assetRegistry)
		{
			ImGui::TextUnformatted("No asset registry.");
			return;
		}

		const auto* asset = assetRegistry->find(GLengine::AssetHandle{ assetHandle });
		if (!asset)
		{
			ImGui::TextWrapped("Asset handle is no longer registered: %s", assetHandle.c_str());
			return;
		}

		const auto builder = GL_EDITOR::buildAssetPropertySchema(*asset);
		GL_EDITOR::drawProperties(builder);
	}

	void reportInspectorStructureRejection(
		const GL_EDITOR::EditorPanelContext& panelContext,
		const std::string& label,
		const std::string& error,
		std::string& status
	)
	{
		status = label + " rejected: " + error;
		LogError("Editor structure: " + status);
		if (panelContext.setEditStatus)
		{
			panelContext.setEditStatus(status);
		}
	}

	void finishInspectorStructureOutcome(
		const GL_EDITOR::EditorPanelContext& panelContext,
		std::string& status,
		const GL_EDITOR::EditorStructureCommandOutcome& outcome
	)
	{
		status = outcome.message;
		if (outcome.ok)
		{
			LogInfo("Editor structure: " + status);
			if (panelContext.markEditDirty)
			{
				panelContext.markEditDirty();
			}
		}
		else
		{
			LogError("Editor structure: " + status);
		}
		if (panelContext.setEditStatus)
		{
			panelContext.setEditStatus(status);
		}
	}

	void inspectorCreateActor(const GL_EDITOR::EditorPanelContext& panelContext, std::string& status)
	{
		if (!panelContext.engineWorld || !panelContext.editCommands)
		{
			reportInspectorStructureRejection(
				panelContext,
				"Actor create",
				panelContext.engineWorld == nullptr ? "no-world" : "no-command-stack",
				status
			);
			return;
		}
		std::string error{};
		std::unique_ptr<GL_EDITOR::EditCommand> command = GL_EDITOR::makeCreateEditorActorCommand(
			*panelContext.engineWorld,
			GL_EDITOR::sharedDocumentGeneration(),
			"",
			&error
		);
		if (!command)
		{
			reportInspectorStructureRejection(panelContext, "Actor create", error, status);
			return;
		}
		finishInspectorStructureOutcome(
			panelContext,
			status,
			GL_EDITOR::pushEditorStructureCommand(*panelContext.editCommands, std::move(command), "Actor create")
		);
	}

	void inspectorDuplicateActor(
		const GL_EDITOR::EditorPanelContext& panelContext,
		GL_EDITOR::SelectionContext& selection,
		std::string& status
	)
	{
		if (!panelContext.engineWorld || !panelContext.editCommands)
		{
			reportInspectorStructureRejection(
				panelContext,
				"Actor duplicate",
				panelContext.engineWorld == nullptr ? "no-world" : "no-command-stack",
				status
			);
			return;
		}
		GL_EDITOR::EditorStructureTarget target{};
		std::string error{};
		if (!GL_EDITOR::resolveEditableEditorStructureTarget(
				selection,
				*panelContext.engineWorld,
				panelContext.engineWorldEditable,
				&target,
				&error
			) || target.actor == nullptr)
		{
			reportInspectorStructureRejection(
				panelContext,
				"Actor duplicate",
				error.empty() ? std::string("no-selection") : error,
				status
			);
			return;
		}
		std::unique_ptr<GL_EDITOR::EditCommand> command = GL_EDITOR::makeDuplicateEditorActorCommand(
			*panelContext.engineWorld,
			GL_EDITOR::sharedDocumentGeneration(),
			*target.actor,
			panelContext.sceneOffScreen.get(),
			&error
		);
		if (!command)
		{
			reportInspectorStructureRejection(panelContext, "Actor duplicate", error, status);
			return;
		}
		finishInspectorStructureOutcome(
			panelContext,
			status,
			GL_EDITOR::pushEditorStructureCommand(*panelContext.editCommands, std::move(command), "Actor duplicate")
		);
	}

	void inspectorDeleteActor(
		const GL_EDITOR::EditorPanelContext& panelContext,
		GL_EDITOR::SelectionContext& selection,
		std::string& status
	)
	{
		if (!panelContext.engineWorld || !panelContext.editCommands)
		{
			reportInspectorStructureRejection(
				panelContext,
				"Actor delete",
				panelContext.engineWorld == nullptr ? "no-world" : "no-command-stack",
				status
			);
			return;
		}
		finishInspectorStructureOutcome(
			panelContext, status,
			GL_EDITOR::deleteEditorSelection(*panelContext.engineWorld, panelContext.engineWorldEditable,
				selection, *panelContext.editCommands, panelContext.sceneOffScreen.get())
		);
	}

	void renderEditTransactionSummary(
		const GL_EDITOR::EditorPanelContext& panelContext,
		GL_EDITOR::SelectionContext& selection
	)
	{
		GL_EDITOR::EditTransactionLog* editTransactions = panelContext.editTransactions;
		GL_EDITOR::EditCommandStack* editCommands = panelContext.editCommands;
		const bool commandSession = editCommands != nullptr;
		GLengine::World* engineWorld = panelContext.engineWorld;
		const bool engineWorldEditable = panelContext.engineWorldEditable;
		if (!editTransactions)
		{
			return;
		}

		static std::string lastSnapshotStatus{};

		ImGui::Spacing();
		ImGui::Separator();
		ImGui::TextUnformatted("Edit Transactions");
		ImGui::Text("Dirty: %s", editTransactions->isDirty() ? "yes" : "no");
		ImGui::Text("Records: %d", static_cast<int>(editTransactions->getRecords().size()));
		if (commandSession)
		{
			// W2: the command stack is the single history and save baseline.
			// The legacy transaction log buttons (mark saved / clear history /
			// direct undo) must not bypass it.
			ImGui::Text(
				"Commands: %d  Revision: %llu  Saved: %llu",
				static_cast<int>(editCommands->getDepth()),
				static_cast<unsigned long long>(editCommands->getStateRevision()),
				static_cast<unsigned long long>(editCommands->getSavedStateRevision())
			);
		}
		else
		{
			if (ImGui::Button("Mark Saved"))
			{
				editTransactions->markSaved();
			}
			ImGui::SameLine();
			if (ImGui::Button("Clear Transactions"))
			{
				editTransactions->clear();
				return;
			}
		}
		if (engineWorld && engineWorldEditable)
		{
			if (ImGui::Button("Create Empty Actor"))
			{
				inspectorCreateActor(panelContext, lastSnapshotStatus);
			}
			ImGui::SameLine();
			if (ImGui::Button("Duplicate Selected"))
			{
				inspectorDuplicateActor(panelContext, selection, lastSnapshotStatus);
			}
			ImGui::SameLine();
			if (ImGui::Button("Delete Selected"))
			{
				inspectorDeleteActor(panelContext, selection, lastSnapshotStatus);
			}
			ImGui::SameLine();
			if (ImGui::Button("Save Transform Snapshot"))
			{
				const auto result = GL_EDITOR::saveSceneTransformSnapshot(
					*engineWorld,
					GL_EDITOR::defaultSceneTransformSnapshotPath()
				);
				if (result.saved)
				{
					// W2: exporting a debug snapshot is not a save; the dirty
					// star must survive it (command session keeps its baseline).
					if (!commandSession)
					{
						editTransactions->markSaved();
					}
					lastSnapshotStatus =
						"Snapshot saved: " + result.path
						+ " actors=" + std::to_string(result.actorCount)
						+ " sceneComponents=" + std::to_string(result.sceneComponentCount);
				}
				else
				{
					lastSnapshotStatus = "Snapshot save failed: " + result.error;
				}
			}
			ImGui::SameLine();
			if (ImGui::Button("Apply Transform Snapshot"))
			{
				const auto result = commandSession
					? GL_EDITOR::applySceneTransformSnapshot(
						*engineWorld,
						GL_EDITOR::defaultSceneTransformSnapshotPath(),
						editCommands,
						GL_EDITOR::sharedDocumentGeneration()
					)
					: GL_EDITOR::applySceneTransformSnapshot(
						*engineWorld,
						GL_EDITOR::defaultSceneTransformSnapshotPath()
					);
				if (result.applied)
				{
					// W2: applying a snapshot is one undoable edit (one composite
					// command), never a save; the dirty star stays.
					if (!commandSession)
					{
						editTransactions->markSaved();
					}
					lastSnapshotStatus =
						"Snapshot applied: " + result.path
						+ " matched=" + std::to_string(result.matchedSceneComponentCount)
						+ " applied=" + std::to_string(result.appliedSceneComponentCount)
						+ " changed=" + std::to_string(result.changedSceneComponentCount);
				}
				else
				{
					lastSnapshotStatus = "Snapshot apply failed: " + result.error;
				}
			}
		}
		else if (engineWorld && !engineWorldEditable)
		{
			ImGui::TextDisabled("Transform snapshot disabled for read-only World mirror.");
		}
		if (!lastSnapshotStatus.empty())
		{
			ImGui::TextWrapped("%s", lastSnapshotStatus.c_str());
		}
		if (const auto* latest = editTransactions->getLatestRecord())
		{
			ImGui::Text(
				"Latest: #%llu %s.%s",
				static_cast<unsigned long long>(latest->sequence),
				latest->targetLabel.c_str(),
				latest->field.c_str()
			);
			if (latest->kind == GL_EDITOR::EditTransactionRecordKind::Lifecycle)
			{
				ImGui::Text("Lifecycle transaction; undo is not implemented yet.");
			}
			else
			{
				ImGui::Text(
					"Before: %.3f, %.3f, %.3f",
					latest->beforeValue.x,
					latest->beforeValue.y,
					latest->beforeValue.z
				);
				ImGui::Text(
					"After: %.3f, %.3f, %.3f",
					latest->afterValue.x,
					latest->afterValue.y,
					latest->afterValue.z
				);
			}
			if (latest->kind == GL_EDITOR::EditTransactionRecordKind::TransformVec3
				&& latest->sceneComponent
				&& ImGui::Button("Undo Latest Transform"))
			{
				if (commandSession)
				{
					if (editCommands->canUndo())
					{
						editCommands->undo();
					}
				}
				else
				{
					GL_EDITOR::undoLatestSceneComponentVec3Edit(*editTransactions);
				}
			}
		}
	}

	bool hasSelectedAsset(const GL_EDITOR::SelectionInspectorProviderContext& context)
	{
		return !GL_EDITOR::getSelectedAssetHandle(context.selection).empty();
	}

	void drawSelectedAsset(GL_EDITOR::SelectionInspectorProviderContext& context)
	{
		renderAssetInspector(
			context.panelContext.assetRegistry,
			GL_EDITOR::getSelectedAssetHandle(context.selection)
		);
	}

	bool hasSelectedComponent(const GL_EDITOR::SelectionInspectorProviderContext& context)
	{
		return GL_EDITOR::getSelectedComponent(context.selection) != nullptr;
	}

	void drawSelectedComponent(GL_EDITOR::SelectionInspectorProviderContext& context)
	{
		auto* selectedComponent = GL_EDITOR::getSelectedComponent(context.selection);
		if (!selectedComponent)
		{
			return;
		}

		renderComponentInspector(
			*selectedComponent,
			context.panelContext
		);
		renderEditTransactionSummary(
			context.panelContext,
			context.selection
		);
	}

	bool hasSelectedActor(const GL_EDITOR::SelectionInspectorProviderContext& context)
	{
		return GL_EDITOR::getSelectedActor(context.selection) != nullptr;
	}

	void drawSelectedActor(GL_EDITOR::SelectionInspectorProviderContext& context)
	{
		auto* selectedActor = GL_EDITOR::getSelectedActor(context.selection);
		if (!selectedActor)
		{
			return;
		}

		renderActorInspector(
			*selectedActor,
			context.panelContext
		);
		renderEditTransactionSummary(
			context.panelContext,
			context.selection
		);
	}

	bool hasSelectedShadow(const GL_EDITOR::SelectionInspectorProviderContext& context)
	{
		return GL_EDITOR::getSelectedShadow(context.selection) != nullptr;
	}

	void drawSelectedShadow(GL_EDITOR::SelectionInspectorProviderContext& context)
	{
		auto selectedShadow = GL_EDITOR::getSelectedShadow(context.selection);
		if (!selectedShadow)
		{
			return;
		}

		ImGui::Text("Name: %s", context.selection.label.c_str());
		ImGui::Text("Type: %s", GL_EDITOR::getShadowTypeName(selectedShadow).c_str());
		ImGui::Separator();
		renderShadowInspector(selectedShadow, context.selection);
	}

	bool hasSelectedCamera(const GL_EDITOR::SelectionInspectorProviderContext& context)
	{
		return GL_EDITOR::getSelectedCamera(context.selection) != nullptr;
	}

	void drawSelectedCamera(GL_EDITOR::SelectionInspectorProviderContext& context)
	{
		auto* selectedCamera = GL_EDITOR::getSelectedCamera(context.selection);
		if (!selectedCamera)
		{
			return;
		}

		ImGui::Text("Name: %s", context.selection.label.c_str());
		ImGui::Text("Type: %s", GL_EDITOR::getCameraTypeName(selectedCamera).c_str());
		ImGui::Separator();
		renderCameraInspector(selectedCamera, GL_EDITOR::legacyInspectorEditable(context.panelContext));
	}

	bool hasSelectedObject(const GL_EDITOR::SelectionInspectorProviderContext& context)
	{
		return GL_EDITOR::getSelectedObject(context.selection) != nullptr;
	}

	void drawSelectedObject(GL_EDITOR::SelectionInspectorProviderContext& context)
	{
		auto selectedObject = GL_EDITOR::getSelectedObject(context.selection);
		if (!selectedObject)
		{
			return;
		}

		ImGui::Text("Name: %s", GL_EDITOR::getObjectDisplayName(selectedObject).c_str());
		ImGui::Text("Type: %s", GL_EDITOR::getObjectTypeName(selectedObject).c_str());
		ImGui::Text("Children: %d", static_cast<int>(selectedObject->getChildren().size()));
		ImGui::Separator();

		// W2: the Inspector edits the owning World SceneComponent through the
		// command history; the render Object is a read-only projection.
		GL_EDITOR::WorldObjectTransformRoute transformRoute = GL_EDITOR::makeWorldObjectTransformRoute(
			context.panelContext.engineWorld,
			selectedObject,
			context.panelContext.editCommands,
			GL_EDITOR::sharedDocumentGeneration(),
			context.panelContext.engineWorldEditable
		);
		const auto transformProperties = GL_EDITOR::buildWorldObjectTransformPropertySchema(selectedObject, transformRoute);
		GL_EDITOR::drawProperties(transformProperties);
		// WA rework A06: only a real rejection is reported, with its field and
		// non-empty reason; idle routes and no-op/successful writes stay silent.
		const std::string writeStatus = GL_EDITOR::worldObjectWriteStatusText(transformRoute.lastWrite);
		if (GL_EDITOR::shouldShowWorldObjectWriteRejection(transformRoute) && !writeStatus.empty())
		{
			ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.35f, 1.0f), "%s", writeStatus.c_str());
		}

		if (auto selectedLight = std::dynamic_pointer_cast<GLframework::Light>(selectedObject))
		{
			ImGui::Spacing();
			ImGui::Separator();
			renderLightInspector(selectedLight, context.selection, GL_EDITOR::legacyInspectorEditable(context.panelContext));
		}

		auto selectedMesh = std::dynamic_pointer_cast<GLframework::Mesh>(selectedObject);
		if (selectedMesh && selectedMesh->getMaterial())
		{
			ImGui::Spacing();
			ImGui::Text("Material: %s", GL_EDITOR::getMaterialTypeName(selectedMesh->getMaterial()->getMaterialType()).c_str());
			ImGui::Separator();
			// W7 (task-23): the legacy Material inspector writes the shared
			// Material directly, so it is gated together with Light/Camera in an
			// editable World-authority session.
			if (GL_EDITOR::legacyInspectorEditable(context.panelContext))
			{
				GL_EDITOR::drawMaterialInspector(*selectedMesh->getMaterial());
			}
			else
			{
				ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.35f, 1.0f), "Read-only here: material editing is disabled in the World-authority session.");
			}
		}
	}

	GL_EDITOR::SelectionInspectorProviderRegistry buildDefaultSelectionInspectorProviderRegistry()
	{
		GL_EDITOR::SelectionInspectorProviderRegistry registry{};
		GL_EDITOR::registerDefaultSelectionInspectorProviders(registry);
		return registry;
	}
}

void GL_EDITOR::registerDefaultSelectionInspectorProviders(SelectionInspectorProviderRegistry& registry)
{
	registerDefaultProvider(registry, { "asset", hasSelectedAsset, drawSelectedAsset });
	registerDefaultProvider(registry, { "component", hasSelectedComponent, drawSelectedComponent });
	registerDefaultProvider(registry, { "actor", hasSelectedActor, drawSelectedActor });
	registerDefaultProvider(registry, { "shadow", hasSelectedShadow, drawSelectedShadow });
	registerDefaultProvider(registry, { "camera", hasSelectedCamera, drawSelectedCamera });
	registerDefaultProvider(registry, { "object", hasSelectedObject, drawSelectedObject });
}

const GL_EDITOR::SelectionInspectorProviderRegistry& GL_EDITOR::getDefaultSelectionInspectorProviderRegistry()
{
	static const auto registry = buildDefaultSelectionInspectorProviderRegistry();
	return registry;
}
