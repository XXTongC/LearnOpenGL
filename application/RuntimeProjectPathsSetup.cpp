#include "RuntimeProjectPathsSetup.h"

#include <cstdlib>
#include <filesystem>

#include "../engine/serialization/ProjectPaths.h"
#include "RuntimeApplicationConfig.h"

namespace GL_RUNTIME
{
	namespace
	{
		using GLengine::Serialization::ProjectPaths;
		using GLengine::Serialization::ProjectRootSource;

		std::string configuredProjectRoot(const RuntimeApplicationShellConfig& config)
		{
			if (!config.projectRoot.empty())
			{
				return config.projectRoot;
			}
			char* environmentValue = nullptr;
			size_t environmentLength = 0;
			if (_dupenv_s(&environmentValue, &environmentLength, "TEXT2_PROJECT_ROOT") == 0
				&& environmentValue != nullptr)
			{
				const std::string value(environmentValue);
				std::free(environmentValue);
				return value;
			}
			return std::string();
		}
	}

	bool initializeProjectPathsFromShellConfig(
		const RuntimeApplicationShellConfig& config,
		std::string* error)
	{
		const std::string root = configuredProjectRoot(config);
		if (root.empty())
		{
			// No project root requested: keep the pre-P1-8 behaviour.
			return true;
		}

		std::error_code fileError;
		const bool hasMarker = std::filesystem::is_regular_file(
			std::filesystem::path(root) / ProjectPaths::kMarkerFileName,
			fileError);

		ProjectPaths& paths = ProjectPaths::instance();
		paths.reset();
		return paths.initializeForRoot(
			root,
			hasMarker ? ProjectRootSource::MarkerFile : ProjectRootSource::ExecutableDirectory,
			error);
	}

	bool resolveSceneAssetConfiguredPath(
		const std::string& configuredPath,
		std::string* resolvedPath,
		std::string* error)
	{
		if (resolvedPath == nullptr)
		{
			return false;
		}

		if (!ProjectPaths::isVirtualPath(configuredPath))
		{
			*resolvedPath = configuredPath;
			return true;
		}

		const ProjectPaths& paths = ProjectPaths::instance();
		if (!paths.isInitialized())
		{
			if (error != nullptr)
			{
				*error = "scene path is virtual ('" + configuredPath
					+ "') but no project root is initialized; pass --project=<dir> or set TEXT2_PROJECT_ROOT";
			}
			return false;
		}

		std::string resolveError;
		const std::string resolved = paths.resolve(configuredPath, &resolveError);
		if (resolved.empty())
		{
			if (error != nullptr)
			{
				*error = "cannot resolve virtual scene path '" + configuredPath + "': "
					+ (resolveError.empty() ? std::string("unknown error") : resolveError);
			}
			return false;
		}

		*resolvedPath = resolved;
		return true;
	}
}
