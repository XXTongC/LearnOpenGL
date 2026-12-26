#pragma once

#include "../engine/RendererBackend.h"
#include "../engine/RendererBackendFrameTypes.h"
#include <functional>

namespace GLframework
{
	struct AppRuntimeContext;
}

namespace GL_RUNTIME
{
	struct RuntimeFrameConfig;
	struct RuntimeFrameCallbacks;

	class RuntimeRendererFrameBridgeAdapter : public GLengine::RendererBackend
	{
	public:
		explicit RuntimeRendererFrameBridgeAdapter(GLframework::AppRuntimeContext& context);
		~RuntimeRendererFrameBridgeAdapter() override = default;

		const char* getBackendKey() const override;
		bool isBackendReady() const override;
		GLengine::RendererFrameResult renderFrame(
			const GLengine::EngineContext& engineContext,
			const GLengine::RendererFrameIntent& frameIntent
		) override;

		// Enter via the subsystem so its readiness, begin/end and pass
		// accounting also apply to the interactive execution modes.
		bool present(const RuntimeFrameConfig& config, const RuntimeFrameCallbacks& callbacks);

		static GLengine::RendererFrameResult renderRuntimeFrame(
			GLframework::AppRuntimeContext& context,
			const GLengine::RendererFrameIntent& frameIntent
		);

	private:
		GLframework::AppRuntimeContext& mContext;
		std::function<GLengine::RendererFrameResult()> mSubmit;
	};
}
