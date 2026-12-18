#pragma once

#include <string_view>
#include <vector>

namespace GLframework
{
	struct AppRuntimeContext;
}

namespace GL_RUNTIME
{
	struct RuntimeFramePipelineConfig;
	struct RuntimeFramePipelineProfile;

	enum class RuntimeFramePassId
	{
		SceneColor,
		SceneResolve,
		Bloom,
		ScreenComposite
	};

	using RuntimeFramePassEnabledPredicate = bool (*)(const RuntimeFramePipelineProfile& profile);
	using RuntimeFramePassExecutor = void (*)(
		GLframework::AppRuntimeContext& context,
		const RuntimeFramePipelineConfig& config
	);

	struct RuntimeFramePassDefinition
	{
		RuntimeFramePassId id{ RuntimeFramePassId::SceneColor };
		const char* key{ "" };
		const char* debugName{ "" };
		RuntimeFramePassEnabledPredicate isEnabled{ nullptr };
		RuntimeFramePassExecutor execute{ nullptr };

		bool shouldExecute(const RuntimeFramePipelineProfile& profile) const;
		void executePass(
			GLframework::AppRuntimeContext& context,
			const RuntimeFramePipelineConfig& config
		) const;
	};

	class RuntimeFramePassRegistry
	{
	public:
		static const std::vector<RuntimeFramePassDefinition>& defaultPasses();
		static const RuntimeFramePassDefinition* findPassByKey(std::string_view key);
		// OPT-11: returns a reference to a per-thread parsed-plan cache keyed by
		// the passOrder string content. Only the pass list is cached; pass
		// enable toggles are still evaluated per frame by the caller.
		static const std::vector<const RuntimeFramePassDefinition*>& buildPassPlan(
			const RuntimeFramePipelineProfile& profile
		);
	};
}
