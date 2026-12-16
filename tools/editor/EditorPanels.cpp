#include "EditorSelectionState.h"
#include "EditorPicking.h"
#include "WorldAuthority.h"

#include "../../engine/ActorAdapters.h"

#include <algorithm>
#include <string>
#include <utility>

void GL_EDITOR::ensureSelectionIsInitialized(SelectionContext& selection, const std::shared_ptr<GLframework::Object>& defaultObject)
{
	// Only seed a fresh session. An explicit empty pick must stay empty.
	if (selection.kind != SelectionKind::None || selection.selectionVersion != 0) return;
	if (selection.objectSelection.selectionCount() != 0u) return;
	if (defaultObject)
	{
		selectObject(selection, defaultObject);
	}
}

namespace
{
	// F5-6: the component multi-selection only ever holds one component family;
	// toggling a component of another family starts a new selection.
	int componentFamily(const GLengine::ActorComponent* component)
	{
		if (dynamic_cast<const GLengine::MeshComponent*>(component) != nullptr) return 1;
		if (dynamic_cast<const GLengine::LightComponent*>(component) != nullptr) return 2;
		if (dynamic_cast<const GLengine::CameraComponent*>(component) != nullptr) return 3;
		if (dynamic_cast<const GLengine::LegacyObjectComponent*>(component) != nullptr) return 4;
		return 0;
	}

	void clearComponentSelection(GL_EDITOR::SelectionContext& selection)
	{
		selection.selectedComponents.clear();
		selection.selectionVersion += 1;
	}

	// F5-2: the ordered model is the source of truth for object selection; the
	// legacy fields mirror its primary so existing readers keep working.
	void syncLegacyObjectSelection(GL_EDITOR::SelectionContext& selection)
	{
		const std::shared_ptr<GLframework::Object> primary = selection.objectSelection.primaryObject();
		if (!primary)
		{
			selection.kind = GL_EDITOR::SelectionKind::None;
			selection.selectedObject.reset();
			selection.label.clear();
			return;
		}
		selection.kind = GL_EDITOR::SelectionKind::Object;
		selection.selectedObject = primary;
		selection.label.clear();
	}
}

std::shared_ptr<GLframework::Object> GL_EDITOR::getSelectedObject(const SelectionContext& selection)
{
	if (const std::shared_ptr<GLframework::Object> primary = selection.objectSelection.primaryObject())
	{
		return primary;
	}
	if (selection.kind != SelectionKind::Object) return nullptr;
	return selection.selectedObject.lock();
}

std::shared_ptr<GLframework::Shadow> GL_EDITOR::getSelectedShadow(const SelectionContext& selection)
{
	if (selection.kind != SelectionKind::Shadow) return nullptr;
	return selection.selectedShadow.lock();
}

Camera* GL_EDITOR::getSelectedCamera(const SelectionContext& selection)
{
	if (selection.kind != SelectionKind::Camera) return nullptr;
	return selection.selectedCamera;
}

GLengine::Actor* GL_EDITOR::getSelectedActor(const SelectionContext& selection)
{
	if (selection.kind != SelectionKind::Actor) return nullptr;
	return selection.selectedActor;
}

GLengine::ActorComponent* GL_EDITOR::getSelectedComponent(const SelectionContext& selection)
{
	if (selection.kind != SelectionKind::Component) return nullptr;
	return selection.selectedComponent;
}

const std::string& GL_EDITOR::getSelectedAssetHandle(const SelectionContext& selection)
{
	static const std::string empty{};
	if (selection.kind != SelectionKind::Asset) return empty;
	return selection.selectedAssetHandle;
}

void GL_EDITOR::selectObject(SelectionContext& selection, const std::shared_ptr<GLframework::Object>& object)
{
	if (!object)
	{
		return;
	}
	selection.objectSelection.selectObject(object, SelectionSource::Hierarchy);
	syncObjectSelection(selection);
}

void GL_EDITOR::syncObjectSelection(SelectionContext& selection)
{
	syncLegacyObjectSelection(selection);
	selection.selectedShadow.reset();
	selection.selectedCamera = nullptr;
	selection.selectedActor = nullptr;
	selection.selectedComponent = nullptr;
	selection.selectedAssetHandle.clear();
	clearComponentSelection(selection);
}

bool GL_EDITOR::applyViewportBox(SelectionContext& selection, const EditorBoxPickResult& result, bool toggle)
{
	if (result.generation != selection.documentGeneration || result.generation != selection.objectSelection.generation())
		return false;
	if (result.status == ResolveStatus::Miss && !toggle)
	{
		if (selection.kind == SelectionKind::None && !selection.objectSelection.selectionCount()) return false;
		selection.objectSelection.clear(SelectionSource::Viewport);
	}
	else if (result.status != ResolveStatus::Hit || result.objects.empty()
		|| !selection.objectSelection.selectObjects(result.objects, toggle, SelectionSource::Viewport))
		return false;
	syncObjectSelection(selection);
	return true;
}

bool GL_EDITOR::navigateObjectSelection(SelectionContext& selection, bool forward)
{
	if (!selection.objectSelection.navigate(forward)) return false;
	syncObjectSelection(selection);
	return true;
}

void GL_EDITOR::toggleObjectSelection(SelectionContext& selection, const std::shared_ptr<GLframework::Object>& object)
{
	if (!object)
	{
		return;
	}
	selection.objectSelection.toggleObject(object, SelectionSource::Hierarchy);
	syncObjectSelection(selection);
}

bool GL_EDITOR::isObjectSelected(const SelectionContext& selection, const std::shared_ptr<GLframework::Object>& object)
{
	return selection.objectSelection.contains(object);
}

std::vector<std::shared_ptr<GLframework::Object>> GL_EDITOR::getSelectedObjects(const SelectionContext& selection)
{
	return selection.objectSelection.orderedObjects();
}

void GL_EDITOR::selectShadow(SelectionContext& selection, const std::shared_ptr<GLframework::Shadow>& shadow, const std::string& label)
{
	selection.objectSelection.clear(SelectionSource::Script);
	selection.kind = SelectionKind::Shadow;
	selection.selectedObject.reset();
	selection.selectedShadow = shadow;
	selection.selectedCamera = nullptr;
	selection.selectedActor = nullptr;
	selection.selectedComponent = nullptr;
	selection.selectedAssetHandle.clear();
	selection.label = label;
	clearComponentSelection(selection);
}

void GL_EDITOR::selectCamera(SelectionContext& selection, Camera* selectedCamera, const std::string& label)
{
	selection.objectSelection.clear(SelectionSource::Script);
	selection.kind = SelectionKind::Camera;
	selection.selectedObject.reset();
	selection.selectedShadow.reset();
	selection.selectedCamera = selectedCamera;
	selection.selectedActor = nullptr;
	selection.selectedComponent = nullptr;
	selection.selectedAssetHandle.clear();
	selection.label = label;
	clearComponentSelection(selection);
}

void GL_EDITOR::selectActor(SelectionContext& selection, GLengine::Actor* actor, const std::string& label)
{
	selection.objectSelection.clear(SelectionSource::Script);
	selection.kind = SelectionKind::Actor;
	selection.selectedObject.reset();
	selection.selectedShadow.reset();
	selection.selectedCamera = nullptr;
	selection.selectedActor = actor;
	selection.selectedComponent = nullptr;
	selection.selectedAssetHandle.clear();
	selection.label = label;
	clearComponentSelection(selection);
}

void GL_EDITOR::selectComponent(SelectionContext& selection, GLengine::ActorComponent* component, const std::string& label)
{
	selection.objectSelection.clear(SelectionSource::Script);
	selection.kind = SelectionKind::Component;
	selection.selectedObject.reset();
	selection.selectedShadow.reset();
	selection.selectedCamera = nullptr;
	selection.selectedActor = nullptr;
	selection.selectedComponent = component;
	selection.selectedAssetHandle.clear();
	selection.label = label;
	selection.selectedComponents.clear();
	if (component != nullptr)
	{
		selection.selectedComponents.push_back(component);
	}
	selection.selectionVersion += 1;
}

void GL_EDITOR::selectAsset(SelectionContext& selection, std::string assetHandle, const std::string& label)
{
	selection.objectSelection.clear(SelectionSource::Script);
	selection.kind = SelectionKind::Asset;
	selection.selectedObject.reset();
	selection.selectedShadow.reset();
	selection.selectedCamera = nullptr;
	selection.selectedActor = nullptr;
	selection.selectedComponent = nullptr;
	selection.selectedAssetHandle = std::move(assetHandle);
	selection.label = label;
	clearComponentSelection(selection);
}

void GL_EDITOR::toggleComponentSelection(SelectionContext& selection, GLengine::ActorComponent* component, const std::string& label)
{
	if (component == nullptr)
	{
		return;
	}
	// Only a component selection may be toggled: clicking a component after an
	// object/actor/shadow/camera/asset selection starts from that component.
	if (selection.kind != SelectionKind::Component || selection.selectedComponents.empty()
		|| componentFamily(selection.selectedComponents.front()) != componentFamily(component))
	{
		selectComponent(selection, component, label);
		return;
	}

	const auto found = std::find(selection.selectedComponents.begin(), selection.selectedComponents.end(), component);
	if (found != selection.selectedComponents.end())
	{
		selection.selectedComponents.erase(found);
	}
	else
	{
		selection.selectedComponents.push_back(component);
	}

	// The last clicked member is the primary; removing it promotes the new last
	// member. An empty set leaves no component selected.
	if (selection.selectedComponents.empty())
	{
		selection.kind = SelectionKind::None;
		selection.selectedComponent = nullptr;
		selection.label.clear();
	}
	else
	{
		selection.selectedComponent = selection.selectedComponents.back();
		if (selection.selectedComponent == component)
		{
			selection.label = label;
		}
		else if (selection.label.empty() || selection.label == label)
		{
			selection.label = selection.selectedComponent->getName();
		}
	}
	selection.objectSelection.clear(SelectionSource::Script);
	selection.selectedObject.reset();
	selection.selectedShadow.reset();
	selection.selectedCamera = nullptr;
	selection.selectedActor = nullptr;
	selection.selectedAssetHandle.clear();
	selection.selectionVersion += 1;
}

bool GL_EDITOR::isComponentMultiSelected(const SelectionContext& selection, GLengine::ActorComponent* component)
{
	if (component == nullptr || selection.kind != SelectionKind::Component)
	{
		return false;
	}
	return std::find(selection.selectedComponents.begin(), selection.selectedComponents.end(), component) != selection.selectedComponents.end();
}

std::vector<GLengine::ActorComponent*> GL_EDITOR::getSelectedComponents(const SelectionContext& selection)
{
	if (selection.kind != SelectionKind::Component)
	{
		return {};
	}
	if (!selection.selectedComponents.empty())
	{
		return selection.selectedComponents;
	}
	if (selection.selectedComponent != nullptr)
	{
		return { selection.selectedComponent };
	}
	return {};
}

// W1 (task-22): hierarchy tree / panel selection goes through the displayed
// frame's WorldIndex. Only a row that resolves (Hit/ReadOnly) to the very same
// persistent entity may touch the selection; a Miss/Invalid/Stale row leaves
// the selection and the command history completely untouched.
GL_EDITOR::HierarchySelectionApplyResult GL_EDITOR::applyHierarchyActorSelection(
	const WorldIndex& index,
	const WorldCommitStamp& currentCommit,
	GLengine::Actor& rowActor,
	SelectionContext& selection,
	const std::string& label
)
{
	HierarchySelectionApplyResult result{};
	const HierarchySelectionResult resolved = resolveHierarchyActorSelection(index, currentCommit, rowActor);
	result.outcome = resolved.outcome;
	result.reason = resolved.reason;
	if (!resolved.selectable() || resolved.target.actor == nullptr)
	{
		if (result.reason.empty())
		{
			result.reason = "hierarchy actor row is not selectable";
		}
		return result;
	}
	selectActor(selection, resolved.target.actor, label);
	result.selected = true;
	result.readOnly = resolved.readOnly();
	return result;
}

GL_EDITOR::HierarchySelectionApplyResult GL_EDITOR::applyHierarchyComponentSelection(
	const WorldIndex& index,
	const WorldCommitStamp& currentCommit,
	GLengine::ActorComponent& rowComponent,
	SelectionContext& selection,
	const std::string& label,
	bool toggle
)
{
	HierarchySelectionApplyResult result{};
	const HierarchySelectionResult resolved = resolveHierarchyComponentSelection(index, currentCommit, rowComponent);
	result.outcome = resolved.outcome;
	result.reason = resolved.reason;
	if (!resolved.selectable() || resolved.target.component == nullptr)
	{
		if (result.reason.empty())
		{
			result.reason = "hierarchy component row is not selectable";
		}
		return result;
	}
	GLengine::ActorComponent* component = static_cast<GLengine::ActorComponent*>(resolved.target.component);
	if (toggle)
	{
		toggleComponentSelection(selection, component, label);
	}
	else
	{
		selectComponent(selection, component, label);
	}
	result.selected = true;
	result.readOnly = resolved.readOnly();
	return result;
}
