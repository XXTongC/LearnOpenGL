#include "EditorSettingsPanel.h"

#include "DebugControllerContext.h"
#include "DebugSectionRegistration.h"
#include "EditorUiModuleRegistry.h"
#include "../../third_party/imgui/imgui.h"

namespace
{
	constexpr int kEditorSettingsPanelOrder = 860;

	void drawEditorSettingsPanel(const GL_EDITOR::DebugControllerContext& context)
	{
		const auto& editorUiModules = context.editorUiModules
			? *context.editorUiModules
			: GL_EDITOR::defaultEditorUiModuleRegistries();

		if (editorUiModules.editorSettingsSections.sectionCount() == 0)
		{
			return;
		}

		if (!ImGui::CollapsingHeader("Editor Settings"))
		{
			return;
		}

		editorUiModules.editorSettingsSections.drawAll(context);
	}
}

void GL_EDITOR::registerEditorSettingsPanelSection(DebugControllerSectionRegistry& registry)
{
	registerRequiredDebugSection(registry, {
		"editor-settings",
		kEditorSettingsPanelOrder,
		drawEditorSettingsPanel
	});
}
