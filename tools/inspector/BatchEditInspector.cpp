#include "BatchEditInspector.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

#include "../../engine/Actor.h"
#include "../../engine/ActorAdapters.h"
#include "../../engine/SceneComponent.h"
#include "../../third_party/imgui/imgui.h"
#include "../editor/EditorBatchPropertyCommands.h"
#include "../editor/EditorPanelContext.h"
#include "../editor/EditorSelectionState.h"
#include "SceneObjectInspector.h"

namespace
{
	const ImVec4 kBatchErrorColor{ 1.0f, 0.45f, 0.45f, 1.0f };

	// Remember which staged edit owns each widget's eventual deactivation.
	std::uint64_t g_batchFieldEpochs[GL_EDITOR::kBatchEditFieldCount][3]{};

	std::string primarySelectionLabel(const GL_EDITOR::SelectionContext& selection)
	{
		switch (selection.kind)
		{
		case GL_EDITOR::SelectionKind::Object:
			if (const auto object = GL_EDITOR::getSelectedObject(selection))
			{
				return GL_EDITOR::getObjectDisplayName(object);
			}
			break;
		case GL_EDITOR::SelectionKind::Component:
			if (const auto* component = GL_EDITOR::getSelectedComponent(selection))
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

	// A mixed widget has no numeric starting value. A real hint leaves the
	// text empty and lets the first keystroke be an explicit zero.
	bool inputBatchNumber(const char* label, float& value, bool mixed)
	{
		if (!mixed)
		{
			return ImGui::InputFloat(label, &value, 0.0f, 0.0f, "%.3f");
		}
		char text[64]{};
		if (!ImGui::InputTextWithHint(label, "Mixed", text, sizeof(text), ImGuiInputTextFlags_CharsScientific))
		{
			return false;
		}
		char* end = nullptr;
		const float parsed = std::strtof(text, &end);
		if (end == text || *end != '\0')
		{
			return false;
		}
		value = parsed;
		return true;
	}

	std::string formatBatchValue(GL_EDITOR::BatchEditField field, const glm::vec3& value, int axis)
	{
		char buffer[128] = {};
		switch (GL_EDITOR::batchEditFieldKind(field))
		{
		case GL_EDITOR::BatchFieldKind::Vector3:
			if (axis >= 0)
			{
				const char* names = field == GL_EDITOR::BatchEditField::LightColor ? "RGB" : "XYZ";
				std::snprintf(buffer, sizeof(buffer), "%c %.3f", names[axis], value[axis]);
			}
			else
			{
				std::snprintf(buffer, sizeof(buffer), "(%.3f, %.3f, %.3f)", value.x, value.y, value.z);
			}
			break;
		case GL_EDITOR::BatchFieldKind::Bool:
			std::snprintf(buffer, sizeof(buffer), "%s", value.x != 0.0f ? "yes" : "no");
			break;
		default:
			std::snprintf(buffer, sizeof(buffer), "%.3f", value.x);
			break;
		}
		return buffer;
	}
}

void GL_EDITOR::drawBatchEditSection(const EditorPanelContext& context, SelectionContext& selection)
{
	std::size_t selectionCount = 0;
	if (selection.kind == SelectionKind::Object)
	{
		selectionCount = getSelectedObjects(selection).size();
	}
	else if (selection.kind == SelectionKind::Component)
	{
		selectionCount = getSelectedComponents(selection).size();
	}
	if (selectionCount < 2)
	{
		return;
	}

	const BatchEditTargetSet targets = collectBatchEditTargets(
		selection,
		context.engineWorld,
		context.editCommands,
		context.engineWorldEditable,
		sharedDocumentGeneration());
	if (targets.targets.size() < 2)
	{
		return;
	}
	const std::vector<BatchFieldView> fields = buildBatchEditFields(targets);

	PendingBatchEdit* pending = context.pendingBatchEdit;
	const BatchEditBridge bridge{ context.editCommands, context.editTransactions, pending };
	const bool pendingMatchesSelection =
		pending != nullptr && pending->active && pending->selectionVersion == selection.selectionVersion;

	ImGui::Spacing();
	ImGui::Separator();
	ImGui::TextUnformatted("Batch Edit");
	ImGui::Text(
		"Selected: %d %s",
		static_cast<int>(selectionCount),
		selection.kind == SelectionKind::Object ? "objects" : "components");
	const std::string primaryLabel = pendingMatchesSelection && !pending->primaryLabel.empty()
		? pending->primaryLabel
		: primarySelectionLabel(selection);
	ImGui::Text("Primary: %s", primaryLabel.c_str());
	std::size_t writableCount = 0;
	for (const BatchEditTarget& target : targets.targets)
	{
		if (!target.readOnly)
		{
			++writableCount;
		}
	}
	ImGui::Text(
		"Writable: %d / %d",
		static_cast<int>(writableCount),
		static_cast<int>(targets.targets.size()));

	if (targets.hasReadOnly)
	{
		ImGui::TextColored(kBatchErrorColor, "Batch edit disabled: read-only targets");
		const std::size_t listed = targets.readOnlyReasons.size() < 4u ? targets.readOnlyReasons.size() : 4u;
		for (std::size_t index = 0; index < listed; ++index)
		{
			ImGui::TextColored(kBatchErrorColor, "  - %s", targets.readOnlyReasons[index].c_str());
		}
		if (targets.readOnlyReasons.size() > listed)
		{
			ImGui::TextColored(
				kBatchErrorColor,
				"  (+%d more)",
				static_cast<int>(targets.readOnlyReasons.size() - listed));
		}
	}

	if (pending != nullptr)
	{
		if (pendingMatchesSelection)
		{
			if (!pending->valid && !pending->error.empty())
			{
				ImGui::TextColored(kBatchErrorColor, "Batch edit rejected: %s", pending->error.c_str());
			}
			else if (!pending->changed && !pending->error.empty())
			{
				ImGui::TextColored(kBatchErrorColor, "Batch edit rejected: %s", pending->error.c_str());
			}
			else if (pending->changed)
			{
				ImGui::TextDisabled(
					"Pending: %s = %s (Enter or click away commits, Esc cancels)",
					batchEditFieldName(pending->field),
					formatBatchValue(pending->field, pending->requestedValue, pending->axis).c_str());
			}
		}
		else if (!pending->active && pending->lastOutcome == BatchEditOutcome::Failed && !pending->error.empty())
		{
			ImGui::TextColored(kBatchErrorColor, "Batch edit rejected: %s", pending->error.c_str());
		}
		else if (!pending->active && !pending->lastMessage.empty()
			&& (pending->lastOutcome == BatchEditOutcome::Committed || pending->lastOutcome == BatchEditOutcome::Unchanged))
		{
			ImGui::TextDisabled("%s", pending->lastMessage.c_str());
		}
	}

	// ImGui can reapply the last text on a widget's deactivation frame.
	// A selection change must never reuse the previous selection's input ID.
	const std::string selectionId = std::to_string(selection.documentGeneration)
		+ "/" + std::to_string(selection.selectionVersion);
	ImGui::PushID(selectionId.c_str());
	const bool cancelling = ImGui::IsKeyPressed(ImGuiKey_Escape, false);
	for (int groupIndex = 0; groupIndex < static_cast<int>(kBatchEditGroupCount); ++groupIndex)
	{
		const BatchEditGroup group = static_cast<BatchEditGroup>(groupIndex);
		bool anyAvailable = false;
		std::string groupReason{};
		for (const BatchFieldView& view : fields)
		{
			if (view.group != group)
			{
				continue;
			}
			if (view.available)
			{
				anyAvailable = true;
			}
			else if (groupReason.empty())
			{
				groupReason = view.unavailableReason;
			}
		}

		ImGui::Spacing();
		ImGui::Text("Batch %s", batchEditGroupName(group));
		if (!anyAvailable)
		{
			ImGui::TextDisabled("%s", groupReason.c_str());
			continue;
		}

		std::string lastShownReason{};
		for (const BatchFieldView& view : fields)
		{
			if (view.group != group)
			{
				continue;
			}
			if (!view.available)
			{
				// k0/k1/k2 share one reason; show it once instead of three times.
				if (view.unavailableReason != lastShownReason)
				{
					ImGui::TextDisabled("%s: %s", view.label, view.unavailableReason.c_str());
					lastShownReason = view.unavailableReason;
				}
				continue;
			}
			lastShownReason.clear();
			const BatchEditField field = view.field;
			const auto kind = batchEditFieldKind(field);
			const bool vector = kind == BatchFieldKind::Vector3;
			const float axisWidth = (ImGui::CalcItemWidth() - 2.0f * ImGui::GetStyle().ItemInnerSpacing.x) / 3.0f;
			ImGui::PushID(static_cast<int>(field));
			for (int i = 0; i < (vector ? 3 : 1); ++i)
			{
				const int axis = vector ? i : -1;
				const bool editing = pending && pending->active && pending->field == field
					&& pending->axis == axis && pending->selectionVersion == selection.selectionVersion
					&& pending->documentGeneration == selection.documentGeneration;
				const bool mixed = !editing && (vector ? view.mixedAxes[i] : view.mixed);
				glm::vec3 value = editing ? pending->requestedValue : view.value;
				bool edited = false;
				if (kind == BatchFieldKind::Bool)
				{
					bool checked = !mixed && value.x != 0.0f;
					edited = ImGui::Checkbox(view.label, &checked);
					value.x = checked ? 1.0f : 0.0f;
				}
				else
				{
					if (vector)
					{
						if (i) ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
						ImGui::SetNextItemWidth(axisWidth);
					}
					static const char* const axes[] = { "##x", "##y", "##z" };
					edited = inputBatchNumber(vector ? axes[i] : view.label, value[i], mixed);
				}

				// Escape can revert the text on this frame. The coordinator
				// must discard the pending field before any deactivation commits.
				if (pending && !cancelling)
				{
					auto& epoch = g_batchFieldEpochs[static_cast<std::size_t>(field)][i];
					if (ImGui::IsItemActivated()) epoch = 0;
					const bool deactivated = ImGui::IsItemDeactivatedAfterEdit();
					const bool stale = deactivated && epoch != 0 && epoch != pending->fieldEpoch;
					if (edited && !stale)
					{
						stagePendingBatchField(bridge, selection, context.engineWorld,
							context.engineWorldEditable, field, value, axis);
						if (pending->active && pending->field == field && pending->axis == axis
							&& pending->selectionVersion == selection.selectionVersion)
						{
							epoch = pending->fieldEpoch;
						}
					}
					if (deactivated && epoch)
					{
						finishPendingBatchField(bridge, epoch);
						epoch = 0;
					}
				}
				if (kind == BatchFieldKind::Bool && mixed)
				{
					ImGui::SameLine();
					ImGui::TextDisabled("(Mixed)");
				}
			}
			if (vector)
			{
				ImGui::SameLine();
				ImGui::TextUnformatted(view.label);
			}
			ImGui::PopID();
		}
	}
	ImGui::PopID();
}
