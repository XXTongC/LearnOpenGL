#pragma once

#include "RuntimeCameraLightState.h"
#include "RuntimeEngineAttachmentState.h"
#include "RuntimeProfileState.h"
#include "RuntimeRenderResourceState.h"

namespace GL_RUNTIME
{
	struct FrameExtras;
}

namespace GLframework
{
	struct AppRuntimeContext
	{
		GL_RUNTIME::RuntimeRenderResourceState renderResources{};
		GL_RUNTIME::RuntimeCameraLightState cameraLights{};
		GL_RUNTIME::RuntimeEngineAttachmentState engineAttachments{};
		GL_RUNTIME::RuntimeProfileState profiles{};
		// Optional frame-level VFX input (07 C7): frozen snapshot + extra
		// opaque meshes for this frame. nullptr = no VFX / no add-ons.
		const GL_RUNTIME::FrameExtras* frameExtras{ nullptr };
	};
}
