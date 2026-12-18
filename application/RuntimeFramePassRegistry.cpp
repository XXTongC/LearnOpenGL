#include "RuntimeFramePassRegistry.h"

#include <algorithm>
#include <cctype>
#include <sstream>
#include <string>
#include <string_view>

#include "RuntimeFramePasses.h"
#include "RuntimeFramePipelineProfile.h"

namespace
{
	std::string_view trimView(std::string_view value)
	{
		auto isSpace = [](unsigned char ch)
		{
			return std::isspace(ch) != 0;
		};

		auto isNotSpace = [isSpace](char ch)
		{
			return !isSpace(static_cast<unsigned char>(ch));
		};
		const auto first = std::find_if(value.begin(), value.end(), isNotSpace);
		if (first == value.end())
		{
			return {};
		}
		const auto last = std::find_if(value.rbegin(), value.rend(), isNotSpace).base();
		return value.substr(
			static_cast<std::size_t>(first - value.begin()),
			static_cast<std::size_t>(last - first));
	}

	bool isSceneColorPassEnabled(const GL_RUNTIME::RuntimeFramePipelineProfile& profile)
	{
		return profile.sceneColorPassEnabled;
	}

	bool isSceneResolvePassEnabled(const GL_RUNTIME::RuntimeFramePipelineProfile& profile)
	{
		return profile.sceneResolvePassEnabled;
	}

	bool isBloomPassEnabled(const GL_RUNTIME::RuntimeFramePipelineProfile& profile)
	{
		return profile.bloomPassEnabled;
	}

	bool isScreenCompositePassEnabled(const GL_RUNTIME::RuntimeFramePipelineProfile& profile)
	{
		return profile.screenCompositePassEnabled;
	}

	void executeSceneColorPass(
		GLframework::AppRuntimeContext& context,
		const GL_RUNTIME::RuntimeFramePipelineConfig&
	)
	{
		GL_RUNTIME::RuntimeSceneColorPass::execute(context);
	}

	void executeSceneResolvePass(
		GLframework::AppRuntimeContext& context,
		const GL_RUNTIME::RuntimeFramePipelineConfig&
	)
	{
		GL_RUNTIME::RuntimeSceneResolvePass::execute(context);
	}

	void executeBloomPass(
		GLframework::AppRuntimeContext& context,
		const GL_RUNTIME::RuntimeFramePipelineConfig&
	)
	{
		GL_RUNTIME::RuntimeBloomPass::execute(context);
	}

	void executeScreenCompositePass(
		GLframework::AppRuntimeContext& context,
		const GL_RUNTIME::RuntimeFramePipelineConfig& config
	)
	{
		GL_RUNTIME::RuntimeScreenCompositePass::execute(context, config);
	}

	bool containsPassId(
		const std::vector<const GL_RUNTIME::RuntimeFramePassDefinition*>& passes,
		GL_RUNTIME::RuntimeFramePassId id
	)
	{
		return std::any_of(passes.begin(), passes.end(), [id](const GL_RUNTIME::RuntimeFramePassDefinition* pass)
		{
			return pass && pass->id == id;
		});
	}
}

namespace GL_RUNTIME
{
	bool RuntimeFramePassDefinition::shouldExecute(const RuntimeFramePipelineProfile& profile) const
	{
		return !isEnabled || isEnabled(profile);
	}

	void RuntimeFramePassDefinition::executePass(
		GLframework::AppRuntimeContext& context,
		const RuntimeFramePipelineConfig& config
	) const
	{
		if (execute)
		{
			execute(context, config);
		}
	}

	const std::vector<RuntimeFramePassDefinition>& RuntimeFramePassRegistry::defaultPasses()
	{
		static const std::vector<RuntimeFramePassDefinition> passes{
			{
				RuntimeFramePassId::SceneColor,
				"SceneColor",
				"Scene Color",
				isSceneColorPassEnabled,
				executeSceneColorPass
			},
			{
				RuntimeFramePassId::SceneResolve,
				"SceneResolve",
				"Scene Resolve",
				isSceneResolvePassEnabled,
				executeSceneResolvePass
			},
			{
				RuntimeFramePassId::Bloom,
				"Bloom",
				"Bloom",
				isBloomPassEnabled,
				executeBloomPass
			},
			{
				RuntimeFramePassId::ScreenComposite,
				"ScreenComposite",
				"Screen Composite",
				isScreenCompositePassEnabled,
				executeScreenCompositePass
			}
		};

		return passes;
	}

	const RuntimeFramePassDefinition* RuntimeFramePassRegistry::findPassByKey(std::string_view key)
	{
		const std::string_view normalizedKey = trimView(key);
		if (normalizedKey.empty())
		{
			return nullptr;
		}

		for (const auto& pass : defaultPasses())
		{
			if (normalizedKey == std::string_view{ pass.key } || normalizedKey == std::string_view{ pass.debugName })
			{
				return &pass;
			}
		}

		return nullptr;
	}

	const std::vector<const RuntimeFramePassDefinition*>& RuntimeFramePassRegistry::buildPassPlan(
		const RuntimeFramePipelineProfile& profile
	)
	{
		// OPT-11: the runtime frame pipeline resolves the same passOrder string
		// on every frame (pipeline render + bridge readiness probe). Cache the
		// parsed plan by exact order string content; toggles are NOT part of
		// the plan and remain evaluated per frame by shouldExecute().
		struct PassPlanCache
		{
			std::string order{};
			std::vector<const RuntimeFramePassDefinition*> plan{};
		};
		thread_local PassPlanCache cache{};
		if (cache.plan.empty() || cache.order != profile.passOrder)
		{
			std::vector<const RuntimeFramePassDefinition*> plan{};
			const std::string& passOrder = profile.passOrder;
			std::size_t begin = 0;
			while (begin <= passOrder.size())
			{
				const std::size_t comma = passOrder.find(',', begin);
				const std::size_t end = comma == std::string::npos ? passOrder.size() : comma;
				const std::string_view token = trimView(std::string_view{ passOrder }.substr(begin, end - begin));
				if (!token.empty())
				{
					const auto* pass = findPassByKey(token);
					if (pass && !containsPassId(plan, pass->id))
					{
						plan.push_back(pass);
					}
				}
				if (comma == std::string::npos)
				{
					break;
				}
				begin = comma + 1;
			}

			if (plan.empty())
			{
				for (const auto& pass : defaultPasses())
				{
					plan.push_back(&pass);
				}
			}

			cache.order = passOrder;
			cache.plan = std::move(plan);
		}
		return cache.plan;
	}
}
