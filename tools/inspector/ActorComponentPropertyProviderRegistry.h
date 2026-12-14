#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

#include "PropertySchema.h"

namespace GLengine
{
	class ActorComponent;
}

namespace GL_EDITOR
{
	class EditCommandStack;
	class EditTransactionLog;
	struct PendingRelativeTransformEdit;
	struct PendingLightEdit;
	struct PendingCameraEdit;

	struct ActorComponentPropertyProviderContext
	{
		GLengine::ActorComponent& component;
		bool engineWorldEditable{ false };
		EditTransactionLog* editTransactions{ nullptr };
		EditCommandStack* editCommands{ nullptr };
		PendingRelativeTransformEdit* pendingTransformEdit{ nullptr };
		PendingLightEdit* pendingLightEdit{ nullptr };
		PendingCameraEdit* pendingCameraEdit{ nullptr };
	};

	using ActorComponentPropertyCanBuild = std::function<bool(const ActorComponentPropertyProviderContext&)>;
	using ActorComponentPropertyBuild = std::function<void(PropertyBuilder&, const ActorComponentPropertyProviderContext&)>;

	struct ActorComponentPropertyProvider
	{
		std::string key{};
		ActorComponentPropertyCanBuild canBuild{};
		ActorComponentPropertyBuild build{};
	};

	class ActorComponentPropertyProviderRegistry
	{
	public:
		bool registerProvider(ActorComponentPropertyProvider provider);
		std::size_t buildMatching(PropertyBuilder& builder, const ActorComponentPropertyProviderContext& context) const;

	private:
		std::vector<ActorComponentPropertyProvider> mProviders{};
	};
}
