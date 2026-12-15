#include "BatchEditInspector.h"

#include <cstdint>
#include <cstdio>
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

	// Placeholder buffer per batch field. While a field is mixed and has no
	// pending edit the buffer holds placeholder values (zero/false) and the
	// "Mixed" text is painted over the widget; focusing alone never calls the
	// stage function, so a mixed placeholder is never written by focus.
	struct BatchFieldBuffer
	{
		glm::vec3 vector{ 0.0f };
		float scalar{ 0.0f };
		bool boolean{ false };
		bool mixed{ false };
	};

	BatchFieldBuffer g_batchFieldBuffers[GL_EDITOR::kBatchEditFieldCount];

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

	// Paints the placeholder over the widget just submitted. Must be called
	// immediately after the widget (immediately after ImGui::IsItemActive()).
	void paintMixedPlaceholder(bool mixed, bool itemActive)
	{
		if (!mixed || itemActive)
		{
			return;
		}
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		const ImVec2 itemMin = ImGui::GetItemRectMin();
		const ImVec2 itemMax = ImGui::GetItemRectMax();
		const ImVec2 textSize = ImGui::CalcTextSize("Mixed");
		const ImVec2 position(
			itemMin.x + 6.0f,
			itemMin.y + (itemMax.y - itemMin.y - textSize.y) * 0.5f
		);
		drawList->AddText(position, ImGui::GetColorU32(ImGuiCol_TextDisabled), "Mixed");
	}

	std::string formatBatchValue(GL_EDITOR::BatchEditField field, const glm::vec3& value)
	{
		char buffer[128] = {};
		switch (GL_EDITOR::batchEditFieldKind(field))
		{
		case GL_EDITOR::BatchFieldKind::Vector3:
			std::snprintf(buffer, sizeof(buffer), "(%.3f, %.3f, %.3f)", value.x, value.y, value.z);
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
					formatBatchValue(pending->field, pending->requestedValue).c_str());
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
			BatchFieldBuffer& buffer = g_batchFieldBuffers[static_cast<std::size_t>(field)];

			if (pendingMatchesSelection && pending->field == field)
			{
				buffer.mixed = false;
				buffer.vector = pending->requestedValue;
				buffer.scalar = pending->requestedValue.x;
				buffer.boolean = pending->requestedValue.x != 0.0f;
			}
			else if (view.mixed)
			{
				// Placeholder only: zeros/false under a "Mixed" overlay. The
				// value is not written until the user actually edits the field.
				buffer.mixed = true;
				buffer.vector = glm::vec3(0.0f);
				buffer.scalar = 0.0f;
				buffer.boolean = false;
			}
			else
			{
				buffer.mixed = false;
				buffer.vector = view.value;
				buffer.scalar = view.value.x;
				buffer.boolean = view.value.x != 0.0f;
			}

			const std::uint64_t startEpoch = pending != nullptr ? pending->fieldEpoch : 0;
			const std::string label = std::string(view.label) + "##batch";
			bool edited = false;
			bool deactivatedAfterEdit = false;
			bool itemActive = false;

			switch (batchEditFieldKind(field))
			{
			case BatchFieldKind::Vector3:
			{
				float values[3] = { buffer.vector.x, buffer.vector.y, buffer.vector.z };
				edited = ImGui::InputFloat3(label.c_str(), values);
				deactivatedAfterEdit = ImGui::IsItemDeactivatedAfterEdit();
				itemActive = ImGui::IsItemActive();
				buffer.vector = glm::vec3(values[0], values[1], values[2]);
				paintMixedPlaceholder(buffer.mixed, itemActive);
				if (edited)
				{
					stagePendingBatchField(
						bridge,
						selection,
						context.engineWorld,
						context.engineWorldEditable,
						field,
						buffer.vector);
				}
				break;
			}
			case BatchFieldKind::Float:
			{
				float value = buffer.scalar;
				edited = ImGui::InputFloat(label.c_str(), &value, 0.0f, 0.0f, "%.3f");
				deactivatedAfterEdit = ImGui::IsItemDeactivatedAfterEdit();
				itemActive = ImGui::IsItemActive();
				buffer.scalar = value;
				paintMixedPlaceholder(buffer.mixed, itemActive);
				if (edited)
				{
					stagePendingBatchField(
						bridge,
						selection,
						context.engineWorld,
						context.engineWorldEditable,
						field,
						glm::vec3(value, 0.0f, 0.0f));
				}
				break;
			}
			case BatchFieldKind::Bool:
			{
				bool value = buffer.boolean;
				edited = ImGui::Checkbox(label.c_str(), &value);
				deactivatedAfterEdit = ImGui::IsItemDeactivatedAfterEdit();
				itemActive = ImGui::IsItemActive();
				buffer.boolean = value;
				paintMixedPlaceholder(buffer.mixed, itemActive);
				if (edited)
				{
					stagePendingBatchField(
						bridge,
						selection,
						context.engineWorld,
						context.engineWorldEditable,
						field,
						glm::vec3(value ? 1.0f : 0.0f, 0.0f, 0.0f));
				}
				break;
			}
			default:
				break;
			}

			if (deactivatedAfterEdit && pending != nullptr)
			{
				// The deactivation callback belongs to the field as it was
				// submitted. A stale callback (the pending edit was already
				// committed/discarded or belongs to an older selection) carries
				// an old epoch and is rejected without reading the new target.
				std::uint64_t callbackEpoch = startEpoch;
				if (pending->active && pending->field == field && pending->selectionVersion == selection.selectionVersion)
				{
					callbackEpoch = pending->fieldEpoch;
				}
				finishPendingBatchField(bridge, callbackEpoch);
			}
		}
	}
}
