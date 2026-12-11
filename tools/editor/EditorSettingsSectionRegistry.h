#pragma once

#include <functional>
#include <string>

#include "KeyedSectionRegistry.h"

namespace GL_EDITOR
{
	struct DebugControllerContext;

	using EditorSettingsSectionDraw = std::function<void(const DebugControllerContext&)>;

	struct EditorSettingsSection
	{
		std::string key{};
		int order = 0;
		EditorSettingsSectionDraw draw{};
	};

	using EditorSettingsSectionRegistry = KeyedSectionRegistry<EditorSettingsSection, DebugControllerContext>;
}
