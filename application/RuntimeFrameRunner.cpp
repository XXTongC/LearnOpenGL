#include "RuntimeFrameRunner.h"
#include "RuntimeProductionFrames.h"
#include "RuntimeSolarSystemVerification.h"

#include "AppRuntimeContext.h"
#include "../camera/camera.h"
#include "../camera/cameracontrol.h"
#include "../camera/perspectivecamera.h"
#include "../engine/Engine.h"
#include "../engine/RendererBackendFrameTypes.h"
#include "../engine/RendererSubsystem.h"
#include "../engine/frame/FrameTrace.h"
#include "../renderer/renderer.h"
#include "../renderer/RendererFramePassProfile.h"
#include "../framework/object.h"
#include "../framework/scene.h"
#include "../tools/sceneSetup/WorldSceneBuilder.h"
#include "RuntimeFrameCallbacks.h"
#include "RuntimeGuiHost.h"
#include "RuntimeVerificationOutcome.h"
#include <iostream>
#include "RuntimeFrameBaselineReplay.h"
#include "RuntimeFramePipelineVerification.h"
#include "RuntimeLegacyExperimentLifecycle.h"
#include "RuntimeFrameRunnerTypes.h"
#include "RuntimeRendererFrameBridgeAdapter.h"
#include "RuntimeRendererStateResourceAdapter.h"
#include "VfxPreview.h"
#include "VfxSolarHost.h"

#include <algorithm>
#include <chrono>
#include <vector>

namespace GL_RUNTIME
{
	namespace
	{
		RuntimeFrameDisplaySnapshot gDisplaySnapshot{};
		std::uint64_t gNextDisplayFrameId{ 1 };
		std::uint64_t gTraversalFrames{ 0 };
		std::uint64_t gTraversalVisitedNodes{ 0 };
		std::uint64_t gTraversalChildListCopies{ 0 };
		std::size_t gLastFrameNodes{ 0 };
		std::uint64_t gLastFrameChildListCopies{ 0 };
		double gRecordTotalUs{ 0.0 };
		double gLastRecordUs{ 0.0 };

		// C02: records a CPU trace span for the frame being produced. No-op when
		// tracing is off or the frame has no runtime identity.
		void traceSpan(
			unsigned int frameId,
			GL_FRAME::TraceStage stage,
			std::int64_t beginNs,
			std::int64_t endNs,
			const char* waitReason = nullptr)
		{
			if (!RuntimeFramePipelineVerification::traceEnabled() || frameId == 0)
			{
				return;
			}
			GL_FRAME::FrameTrace& trace = GL_FRAME::FrameTrace::instance();
			GL_FRAME::TraceSpan span;
			span.runId = trace.runId();
			span.frameId = frameId;
			span.viewId = GL_FRAME::kMainViewId;
			span.stage = stage;
			span.thread = "main";
			span.beginNs = beginNs;
			span.endNs = endNs;
			span.waitReason = waitReason != nullptr ? waitReason : "";
			trace.recordSpan(span);
		}

		void mixDisplayBytes(std::uint64_t& checksum, const void* data, std::size_t size)
		{
			const auto* bytes = static_cast<const unsigned char*>(data);
			for (std::size_t i = 0; i < size; ++i)
			{
				checksum ^= static_cast<std::uint64_t>(bytes[i]);
				checksum *= 1099511628211ull;
			}
		}

		// Order is the scene's child order, parent before children: the same
		// scene graph always yields the same checksum, and any change to a
		// matrix, a parent link, a serial id or a child slot changes it.
		std::uint64_t checksumSceneGraph(
			const std::shared_ptr<GLframework::Scene>& scene,
			std::size_t& nodeCount,
			std::uint64_t& childListCopies)
		{
			nodeCount = 0;
			childListCopies = 0;
			std::uint64_t checksum = 1469598103934665603ull;
			if (!scene)
			{
				return checksum;
			}

			std::vector<std::shared_ptr<GLframework::Object>> stack{};
			const auto pushChildren = [&stack, &childListCopies](const std::shared_ptr<GLframework::Object>& parent)
			{
				if (!parent)
				{
					return;
				}
				++childListCopies;
				const std::vector<std::shared_ptr<GLframework::Object>> children = parent->getChildren();
				for (auto it = children.rbegin(); it != children.rend(); ++it)
				{
					if (*it)
					{
						stack.push_back(*it);
					}
				}
			};

			pushChildren(scene);
			while (!stack.empty())
			{
				const std::shared_ptr<GLframework::Object> object = stack.back();
				stack.pop_back();
				++nodeCount;

				const std::uint64_t serial = object->getSerialId();
				const std::uint64_t parentSerial = object->getParent() ? object->getParent()->getSerialId() : 0ull;
				const int type = static_cast<int>(object->getType());
				const glm::mat4 matrix = object->getModelMatrix();
				mixDisplayBytes(checksum, &serial, sizeof(serial));
				mixDisplayBytes(checksum, &parentSerial, sizeof(parentSerial));
				mixDisplayBytes(checksum, &type, sizeof(type));
				mixDisplayBytes(checksum, &matrix[0][0], sizeof(float) * 16);
				pushChildren(object);
			}
			return checksum;
		}
	}

	void RuntimeFrameDisplayRecorder::reset()
	{
		gDisplaySnapshot = RuntimeFrameDisplaySnapshot{};
		gNextDisplayFrameId = 1;
		resetTraversalStats();
	}

	RuntimeFrameDisplaySnapshot RuntimeFrameDisplayRecorder::snapshot()
	{
		return gDisplaySnapshot;
	}

	RuntimeFrameDisplayRecorder::TraversalStats RuntimeFrameDisplayRecorder::traversalStats()
	{
		TraversalStats stats{};
		stats.recordedFrames = gTraversalFrames;
		stats.visitedNodes = gTraversalVisitedNodes;
		stats.childListCopies = gTraversalChildListCopies;
		stats.lastFrameNodes = gLastFrameNodes;
		stats.lastFrameChildListCopies = gLastFrameChildListCopies;
		stats.totalRecordUs = gRecordTotalUs;
		stats.lastRecordUs = gLastRecordUs;
		return stats;
	}

	void RuntimeFrameDisplayRecorder::resetTraversalStats()
	{
		gTraversalFrames = 0;
		gTraversalVisitedNodes = 0;
		gTraversalChildListCopies = 0;
		gLastFrameNodes = 0;
		gLastFrameChildListCopies = 0;
		gRecordTotalUs = 0.0;
		gLastRecordUs = 0.0;
	}

	void RuntimeFrameDisplayRecorder::record(
		GLframework::AppRuntimeContext& context,
		int framebufferWidth,
		int framebufferHeight,
		std::uint64_t frameId)
	{
		const auto recordStarted = std::chrono::steady_clock::now();
		RuntimeFrameDisplaySnapshot snapshot{};
		snapshot.valid = true;
		// C02: the recorder receives the runtime frame id allocated before the
		// tick, so the display snapshot, the VFX frame and the trace share one
		// number. Non-verification runs pass 0 and keep the old counter.
		const std::uint64_t nextDisplayFrameId = gNextDisplayFrameId++;
		snapshot.frameId = frameId != 0 ? frameId : nextDisplayFrameId;
		snapshot.projectionVersion = GL_SCENE::worldProjectionVersion();
		snapshot.framebufferWidth = framebufferWidth;
		snapshot.framebufferHeight = framebufferHeight;

		if (const Camera* camera = context.cameraLights.camera)
		{
			snapshot.cameraPosition = camera->mPosition;
			snapshot.cameraUp = camera->mUp;
			snapshot.cameraRight = camera->mRight;
			if (const auto* perspective = dynamic_cast<const PerspectiveCamera*>(camera))
			{
				snapshot.cameraAspect = perspective->getAspect();
			}
		}

		const RuntimeCameraLightState& lights = context.cameraLights;
		snapshot.hasAmbientLight = lights.ambientLight != nullptr;
		snapshot.hasDirectionalLight = lights.dirLight != nullptr;
		snapshot.hasSpotLight = lights.spotLight != nullptr;
		snapshot.pointLightCount = static_cast<std::size_t>(std::count_if(
			lights.pointLights.begin(),
			lights.pointLights.end(),
			[](const std::shared_ptr<GLframework::PointLight>& light)
			{
				return light != nullptr;
			}));

		std::uint64_t frameChildListCopies = 0;
		snapshot.matrixChecksum = checksumSceneGraph(
			context.renderResources.sceneOffScreen(),
			snapshot.sceneNodeCount,
			frameChildListCopies);
		++gTraversalFrames;
		gTraversalVisitedNodes += snapshot.sceneNodeCount;
		gTraversalChildListCopies += frameChildListCopies;
		gLastFrameNodes = snapshot.sceneNodeCount;
		gLastFrameChildListCopies = frameChildListCopies;
		gLastRecordUs = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - recordStarted).count();
		gRecordTotalUs += gLastRecordUs;

		gDisplaySnapshot = snapshot;
	}

	void RuntimeFrameRunner::run(
		GLframework::AppRuntimeContext& context,
		GL_EXPERIMENTS::LegacyExperimentRunner& legacyExperiments,
		const RuntimeFrameConfig& config
	)
	{
		RuntimeFrameCallbacks callbacks{};
		run(context, legacyExperiments, config, callbacks);
	}

	void RuntimeFrameRunner::run(
		GLframework::AppRuntimeContext& context,
		GL_EXPERIMENTS::LegacyExperimentRunner& legacyExperiments,
		const RuntimeFrameConfig& config,
		const RuntimeFrameCallbacks& callbacks
	)
	{
		const unsigned int frameId = config.frameId != 0 ? config.frameId : config.baselineFrameId;
		const std::int64_t inputBeginNs = GL_FRAME::FrameTrace::nowNs();
		context.cameraLights.cameracontrol->update();
		const std::int64_t inputEndNs = GL_FRAME::FrameTrace::nowNs();
		traceSpan(frameId, GL_FRAME::TraceStage::InputBatch, inputBeginNs, inputEndNs);

		const std::int64_t worldBeginNs = GL_FRAME::FrameTrace::nowNs();
		if (!config.production) RuntimeRendererStateResourceAdapter::syncClearColorToRenderer(context.renderResources);
		RuntimeLegacyExperimentLifecycle::update(context, legacyExperiments);
		if (config.engine)
		{
			config.engine->tick(config.deltaSeconds);
		}
		const bool baseline = config.baselineFrameId != 0;
		const bool replayOk = !baseline || RuntimeFrameBaselineReplay::advance(context, config.baselineFrameId, config.production != nullptr);
		if (!replayOk && config.production)
		{
			RuntimeVerificationOutcome::markFailed();
			return;
		}
		const std::int64_t worldEndNs = GL_FRAME::FrameTrace::nowNs();
		if (config.production) config.production->worldInterval(worldBeginNs, worldEndNs);
		traceSpan(frameId, GL_FRAME::TraceStage::World, worldBeginNs, worldEndNs);

		// Finish editor transactions before extracting this frame's camera, scene
		// and VFX. The consumer only receives the owned UI draw packet.
		RuntimeGuiFrameResult ui;
		if (config.production && callbacks.makeUi)
		{
			auto uiContext = callbacks.makeUi();
			uiContext.frameId = frameId;
			uiContext.fixedDelta = config.productionFrameLimit > 0;
			ui = RuntimeGuiHost::buildPanels(uiContext);
			if (!ui.ok)
			{
				std::cerr << "UI freeze failed: " << ui.error << '\n';
				RuntimeVerificationOutcome::markFailed();
				return;
			}
		}

		// View-dependent data must follow both camera controls and the world tick.
		const std::int64_t extractBeginNs = GL_FRAME::FrameTrace::nowNs();
		RuntimeSolarSystemVerification::prepareView(context);

		// W3: remember what this frame is about to show (post-tick, pre-submit).
		RuntimeFrameDisplayRecorder::record(
			context,
			config.framebufferWidth,
			config.framebufferHeight,
			frameId);
		const std::int64_t extractEndNs = GL_FRAME::FrameTrace::nowNs();
		traceSpan(frameId, GL_FRAME::TraceStage::Extract, extractBeginNs, extractEndNs);

		// VFX: freeze this frame's snapshot once, before any render path reads
		// the context, and publish it through AppRuntimeContext::frameExtras.
		// The host returns nullptr while no VFX effect is active. While an
		// editor preview is displayed its frozen frame replaces the official
		// host's frame; closing the preview restores the official context.
		const std::int64_t publishBeginNs = GL_FRAME::FrameTrace::nowNs();
		const std::uint64_t vfxFrameId = RuntimeFrameDisplayRecorder::snapshot().frameId;
		if (baseline && RuntimeFramePipelineVerification::fixture() == "pressure")
		{
			context.frameExtras = RuntimeFrameBaselineReplay::extras(vfxFrameId);
		}
		else if (VfxPreview::instance().previewing())
		{
			context.frameExtras = VfxPreview::instance().frameExtras(vfxFrameId);
		}
		else
		{
			context.frameExtras = VfxSolarHost::instance().beginFrame(vfxFrameId);
		}
		const std::int64_t publishEndNs = GL_FRAME::FrameTrace::nowNs();
		traceSpan(frameId, GL_FRAME::TraceStage::Publish, publishBeginNs, publishEndNs);

		if (config.production)
		{
			auto* adapter = config.rendererSubsystem
				? dynamic_cast<RuntimeRendererFrameBridgeAdapter*>(config.rendererSubsystem->getRendererBackend())
				: nullptr;
			if (!adapter || !adapter->present(config, callbacks))
			{
				std::cerr << "Forward renderer failed to present frame " << frameId << '\n';
				RuntimeVerificationOutcome::markFailed();
			}
			return;
		}

		// C01: gpu trace requires the renderer's GPU timing profile so the pass
		// registry and the timer pool issue per-pass queries for this frame.
		if (RuntimeFramePipelineVerification::traceGpu())
		{
			if (auto* renderer = context.renderResources.renderer().get())
			{
				renderer->getFramePassProfile().rendererGpuTimingEnabled = true;
			}
		}

		const std::int64_t prepareBeginNs = GL_FRAME::FrameTrace::nowNs();
		if (config.engine && config.rendererSubsystem && config.rendererSubsystem->hasRendererBackend())
		{
			const GLengine::RendererFrameIntent rendererFrameIntent{
				config.framebufferWidth,
				config.framebufferHeight
			};
			config.rendererSubsystem->renderFrameBridge(
				config.engine->getContext(),
				rendererFrameIntent
			);
		}
		else
		{
			RuntimeRendererFrameBridgeAdapter::renderRuntimeFrame(context, {
				config.framebufferWidth,
				config.framebufferHeight
			});
		}
		const std::int64_t prepareEndNs = GL_FRAME::FrameTrace::nowNs();
		traceSpan(frameId, GL_FRAME::TraceStage::Prepare, prepareBeginNs, prepareEndNs);

		if (callbacks.makeUi)
		{
			const std::int64_t uiBeginNs = GL_FRAME::FrameTrace::nowNs();
			RuntimeGuiHost::renderFrame(callbacks.makeUi());
			if (callbacks.recordDisplay) callbacks.recordDisplay();
			const std::int64_t uiEndNs = GL_FRAME::FrameTrace::nowNs();
			traceSpan(frameId, GL_FRAME::TraceStage::UI, uiBeginNs, uiEndNs);
		}
		if (baseline)
		{
			const bool reported = RuntimeFrameBaselineReplay::report(context, config.baselineFrameId);
			RuntimeFramePipelineVerification::onFrameRendered(config.baselineFrameId, replayOk && reported);
		}
	}
}
