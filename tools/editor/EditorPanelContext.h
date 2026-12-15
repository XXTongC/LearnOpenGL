#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

class Camera;

namespace GLengine
{
	class AssetRegistry;
	class World;
}

namespace GLframework
{
	class DirectionalLight;
	class PointLight;
	class Scene;
	class SpotLight;
}

namespace GL_EDITOR
{
	class EditCommandStack;
	class EditTransactionLog;
	struct PendingRelativeTransformEdit;
	struct PendingLightEdit;
	struct PendingCameraEdit;
	// F5-6: multi-selection batch Inspector staging state.
	struct PendingBatchEdit;
	struct EditorUiModuleRegistries;

	struct EditorPanelContext
	{
		std::shared_ptr<GLframework::Scene> sceneOffScreen{ nullptr };
		std::shared_ptr<GLframework::Scene> sceneInScreen{ nullptr };
		std::shared_ptr<GLframework::DirectionalLight> directionalLight{ nullptr };
		std::shared_ptr<GLframework::SpotLight> spotLight{ nullptr };
		const std::vector<std::shared_ptr<GLframework::PointLight>>* pointLights{ nullptr };
		Camera* mainCamera{ nullptr };
		GLengine::World* engineWorld{ nullptr };
		const GLengine::AssetRegistry* assetRegistry{ nullptr };
		bool engineWorldEditable{ false };
		EditTransactionLog* editTransactions{ nullptr };
		EditCommandStack* editCommands{ nullptr };
		PendingRelativeTransformEdit* pendingTransformEdit{ nullptr };
		PendingLightEdit* pendingLightEdit{ nullptr };
		PendingCameraEdit* pendingCameraEdit{ nullptr };
		// F5-6: pending multi-selection batch edit (frozen targets/original
		// values + staged value). The Inspector only previews it; the
		// coordinator commits or discards it when the field settles.
		PendingBatchEdit* pendingBatchEdit{ nullptr };
		const EditorUiModuleRegistries* editorUiModules{ nullptr };
		// F6-3: structure actions (create / duplicate / rename / delete /
		// reparent) are pushed onto the shared EditCommandStack from the
		// hierarchy context menu, the edit shortcuts and the inspector. These
		// callbacks forward their outcome to the editor session state without
		// the panels depending on RuntimeEditorLifecycleState.
		std::function<void(const std::string&)> setEditStatus{};
		std::function<void()> markEditDirty{};
	};
}
