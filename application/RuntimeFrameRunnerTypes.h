#pragma once

namespace GLengine
{
	class Engine;
	class RendererSubsystem;
}

namespace GL_RUNTIME
{
	class RuntimeProductionFrames;
	struct RuntimeFrameConfig
	{
		GLengine::Engine* engine{ nullptr };
		GLengine::RendererSubsystem* rendererSubsystem{ nullptr };
		unsigned int framebufferWidth{ 0 };
		unsigned int framebufferHeight{ 0 };
		float deltaSeconds{ 1.0f / 60.0f };
		unsigned int baselineFrameId{ 0 };
		// C02: runtime frame id allocated before the tick for this frame. 0 means
		// no trace identity (non-verification runs).
		unsigned int frameId{ 0 };
		RuntimeProductionFrames* production{ nullptr };
		int productionFrameLimit{ 0 };
	};
}
