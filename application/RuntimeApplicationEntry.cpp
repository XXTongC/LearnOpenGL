#include "RuntimeApplicationEntry.h"

#include "RuntimeApplicationConfig.h"
#include "RuntimeApplicationRunner.h"
#include "RuntimeProjectPathsSetup.h"
#include "RuntimeVerificationArgs.h"
#include "RuntimeVerificationOutcome.h"
#include "RuntimeFramePipelineVerification.h"
#include "RuntimeFrameBaselineReplay.h"
#include "../tools/Logger/LogManager.h"
#include <iostream>

namespace GL_RUNTIME
{
	int RuntimeApplicationEntry::run(int argc, char** argv)
	{
		const auto frameVerification = RuntimeFramePipelineVerification::parse(argc, argv);
		if (!frameVerification.valid)
		{
			std::cerr << frameVerification.error << '\n';
			return 2;
		}
		LogManager::getInstance().setMinLevel(LogManager::Level::info);
		const RuntimeApplicationShellConfig config = makeShellConfigFromArguments(argc, argv);
		std::string projectRootError;
		if (!initializeProjectPathsFromShellConfig(config, &projectRootError))
		{
			LogError("Project root initialization failed: " + projectRootError);
			return 1;
		}
		if (frameVerification.active)
		{
			RuntimeFramePipelineVerification::begin(frameVerification);
			if ((frameVerification.fixture == "editor" || frameVerification.fixture == "pressure")
				&& !RuntimeFrameBaselineReplay::writeFixture(frameVerification.fixture, config.sceneAssetPath))
				return 1;
		}
		const int exitCode = RuntimeApplicationRunner::run(config);
		if (RuntimeVerificationOutcome::failed())
		{
			LogError("Verification reported a failure, exiting with code 1");
			return 1;
		}
		return exitCode;
	}
}
