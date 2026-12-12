#include "RuntimeApplicationEntry.h"

#include "RuntimeApplicationConfig.h"
#include "RuntimeApplicationRunner.h"
#include "RuntimeProjectPathsSetup.h"
#include "RuntimeVerificationArgs.h"
#include "RuntimeVerificationOutcome.h"
#include "../tools/Logger/LogManager.h"

namespace GL_RUNTIME
{
	int RuntimeApplicationEntry::run(int argc, char** argv)
	{
		LogManager::getInstance().setMinLevel(LogManager::Level::info);
		const RuntimeApplicationShellConfig config = makeShellConfigFromArguments(argc, argv);
		std::string projectRootError;
		if (!initializeProjectPathsFromShellConfig(config, &projectRootError))
		{
			LogError("Project root initialization failed: " + projectRootError);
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
