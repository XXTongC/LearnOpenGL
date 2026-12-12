#pragma once

namespace GL_RUNTIME
{
	// Verification reports are void and normally only print "passed=yes|no".
	// This shared latch lets a report record a failure that
	// RuntimeApplicationEntry turns into a non-zero process exit code, so a
	// headless run can be trusted without parsing stdout.
	class RuntimeVerificationOutcome
	{
	public:
		static void markFailed()
		{
			failureMarked() = true;
		}

		static bool failed()
		{
			return failureMarked();
		}

		static void reset()
		{
			failureMarked() = false;
		}

	private:
		static bool& failureMarked()
		{
			static bool marked = false;
			return marked;
		}
	};
}
