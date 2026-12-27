#ifdef DSH_T23_PROBE
#include "../tools/t23/Probe.h"
#endif
#include "RuntimeProductionFrames.h"
#include "FrameStorage.h"
#include "../renderer/rhi/gl/GlUploadPages.h"
#include "../renderer/RendererGpuTimerQueryPool.h"

#include "Application.h"
#include "AppRuntimeContext.h"
#include "RuntimeFrameRunnerTypes.h"
#include "RuntimeFrameRunner.h"
#include "RuntimeFrameCallbacks.h"
#include "RuntimeRendererFrameBridgeAdapter.h"
#include "RuntimeFramePipelineProfile.h"
#include "VfxSession.h"
#include "../renderer/PostProcessSettings.h"
#include "../renderer/renderer.h"
#include "../renderer/RendererFrameStats.h"
#include "../camera/perspectivecamera.h"
#include "../camera/orthographiccamera.h"
#include "RuntimeGuiHost.h"
#include "RuntimeVerificationCapture.h"
#include "../engine/frame/FrameTrace.h"
#include "../renderer/rhi/gl/GlOwnerGate.h"
#include "../renderer/rhi/gl/GlPresentationFence.h"
#include "../third_party/GLFW/glfw3.h"

#include <algorithm>
#include <iostream>
#include <utility>
#include <variant>

#include "RuntimeVerificationOutcome.h"
#include "RuntimeFrameExtraction.h"
#include "RuntimeFrameBaselineReplay.h"
#include "../renderer/scene/RenderScene.h"
#include "../framework/RenderRevision.h"
#include "../light/shadow/directionalLightShadow/directionalLightShadow.h"
#include "../light/shadow/directionalLightCSMShadow/directionalLightCSMShadow.h"
#include "../light/shadow/pointLightShadow/pointLightShadow.h"
#include "../engine/frame/FrameExchange.h"
#include "../engine/RendererBackendFrameTypes.h"
#include "../framework/scene.h"
#include "../mesh/instancedMesh.h"
#include "../light/pointLight.h"
#include "../light/spotLight.h"
#include "../light/ambientLight.h"
#include "../light/directionalLight.h"
#include "../renderer/RendererFramePassProfile.h"
#include "../renderer/FrameRenderTargets.h"
#include "../materials/pbrMaterial/PBRCelestialMaterial.h"
#include "../materials/pbrMaterial/PBRMaterial.h"
#include "../materials/phongMaterial.h"
#include "../materials/whiteMaterial.h"
#include "../materials/depthMaterial.h"
#include "../materials/opacityMaskMatetial.h"
#include "../materials/screenMaterial.h"
#include "../materials/cubeMaterial.h"
#include "../materials/cubeSphereMaterial.h"
#include "../materials/phongEnvMaterial.h"
#include "../materials/phongEnvSphereMaterial.h"
#include "../materials/phongInstanceMaterial.h"
#include "../materials/phongNormalMaterial/phongNormalMaterial.h"
#include "../materials/grassInstanceMaterial/grassInstanceMaterial.h"
#include "../materials/phongParallaxMaterial/phongParallaxMaterial.h"
#include "../materials/phongShadowMaterial/phongShadowMaterial.h"
#include "../materials/phongCSMShadowMaterial/phongCSMShadowMaterial.h"
#include "../materials/phongPointShadowMaterial/phongPointShadowMaterial.h"
#include "../materials/unlitTexturedMaterial.h"
#include "../materials/atmosphereMaterial.h"

#include <array>
#include <cstdlib>
#include <future>
#include <semaphore>
#include <atomic>
#include <mutex>
#undef APIENTRY
#include <windows.h>

namespace GL_RUNTIME
{
	using namespace GL_FRAME;

	namespace
	{
		using namespace GLframework;
		void releaseDevice()
		{
			glfwMakeContextCurrent(nullptr);
			GL_RHI::unbindGlOwnerThread();
		}

		bool acquireDevice(GLFWwindow* window)
		{
			glfwMakeContextCurrent(window);
			if (glfwGetCurrentContext() != window) return false;
			GL_RHI::bindGlOwnerThread();
			return GL_RHI::glOnOwnerThread();
		}

		// Copy scalar parameters, retain immutable texture versions. Never
		// slice a derived material or follow a mutable GT material pointer.
		template<class T>
		std::shared_ptr<Material> copyMaterial(const std::shared_ptr<Material>& source,
			const std::shared_ptr<Material>& cached)
		{
			const auto typed = std::dynamic_pointer_cast<T>(source);
			if (!typed) throw std::runtime_error("wrong material type in render snapshot");
			if (cached && typeid(*cached) == typeid(T))
			{
				*static_cast<T*>(cached.get()) = *typed;
				return cached;
			}
			return std::make_shared<T>(*typed);
		}

		std::shared_ptr<Material> freezeMaterial(const std::shared_ptr<Material>& source,
			const std::shared_ptr<Material>& cached)
		{
			if (!source) return {};
			switch (source->getMaterialType())
			{
			case MaterialType::PBRInstancedMaterial: return copyMaterial<PBRMaterial>(source, cached);
			case MaterialType::PBRCelestialMaterial: return copyMaterial<PBRCelestialMaterial>(source, cached);
			case MaterialType::PBRMaterial: return copyMaterial<PBRMaterial>(source, cached);
			case MaterialType::PhongMaterial: return copyMaterial<PhongMaterial>(source, cached);
			case MaterialType::WhiteMaterial: return copyMaterial<WhiteMaterial>(source, cached);
			case MaterialType::DepthMaterial: return copyMaterial<DepthMaterial>(source, cached);
			case MaterialType::OpacityMaskMaterial: return copyMaterial<OpacityMaskMaterial>(source, cached);
			case MaterialType::ScreenMaterial: return copyMaterial<ScreenMaterial>(source, cached);
			case MaterialType::CubeMaterial: return copyMaterial<CubeMaterial>(source, cached);
			case MaterialType::CubeSphereMaterial: return copyMaterial<CubeSphereMaterial>(source, cached);
			case MaterialType::PhongEnvMaterial: return copyMaterial<PhongEnvMaterial>(source, cached);
			case MaterialType::PhongEnvSphereMaterial: return copyMaterial<PhongEnvSphereMaterial>(source, cached);
			case MaterialType::PhongInstanceMaterial: return copyMaterial<PhongInstanceMaterial>(source, cached);
			case MaterialType::PhongNormalMaterial: return copyMaterial<PhongNormalMaterial>(source, cached);
			case MaterialType::GrassInstanceMaterial: return copyMaterial<GrassInstanceMaterial>(source, cached);
			case MaterialType::PhongParallaxMaterial: return copyMaterial<PhongParallaxMaterial>(source, cached);
			case MaterialType::PhongShadowMaterial: return copyMaterial<PhongShadowMaterial>(source, cached);
			case MaterialType::PhongCSMShadowMaterial: return copyMaterial<PhongCSMShadowMaterial>(source, cached);
			case MaterialType::PhongPointShadowMaterial: return copyMaterial<PhongPointShadowMaterial>(source, cached);
			case MaterialType::UnlitTexturedMaterial: return copyMaterial<UnlitTexturedMaterial>(source, cached);
			case MaterialType::AtmosphereMaterial: return copyMaterial<AtmosphereMaterial>(source, cached);
			}
			throw std::runtime_error("unsupported production material");
		}

		template<class T>
		void freezeLight(std::shared_ptr<T>& out, const std::shared_ptr<T>& source)
		{
			if (!source) { out.reset(); return; }
			if (!out) out = std::make_shared<T>(*source);
			else *out = *source;
			out->copyRenderNode(*source, {});
			auto shadow = source->getShadow();
			if (!shadow) return;
			std::shared_ptr<Shadow> frozen;
			if (auto csm = std::dynamic_pointer_cast<DirectionalLightCSMShadow>(shadow))
				frozen = std::make_shared<DirectionalLightCSMShadow>(*csm);
			else if (auto dir = std::dynamic_pointer_cast<DirectionalLightShadow>(shadow))
				frozen = std::make_shared<DirectionalLightShadow>(*dir);
			else if (auto point = std::dynamic_pointer_cast<PointLightShadow>(shadow))
				frozen = std::make_shared<PointLightShadow>(*point);
			else throw std::runtime_error("unsupported shadow type");
			if (auto p = std::dynamic_pointer_cast<PerspectiveCamera>(shadow->mCamera))
				frozen->mCamera = std::make_shared<PerspectiveCamera>(*p);
			else if (auto o = std::dynamic_pointer_cast<OrthographicCamera>(shadow->mCamera))
				frozen->mCamera = std::make_shared<OrthographicCamera>(*o);
			out->setShadow(std::move(frozen));
		}

		// GT identities are independent of archive ids (duplicates and zero
		// are legal there). A recreated object cannot inherit a retired id.
		struct Projection
		{
			struct Identity
			{
				std::weak_ptr<Object> source;
				Id id{}, seen{}, casterId{};
				std::weak_ptr<Geometry> geometry;
				std::weak_ptr<Material> material;
				std::uint32_t meshVersion{}, materialVersion{};
			};
			std::unordered_map<Object*, Identity> keys;
			Id nextId{};
			ExtractionInput input;
			Id frame{};

			Id add(const std::shared_ptr<Object>& src, Id parent, Object& frozen)
			{
				auto& key = keys[src.get()];
				if (key.source.expired()) key = { src, ++nextId };
				key.seen = frame;
				ProjectedNode node{};
				node.stableId = key.id;
				node.generation = 1;
				node.parentStableId = parent;
				node.parentGeneration = parent ? 1 : 0;
				node.world = src->getModelMatrix();
				if (glm::determinant(glm::mat3(node.world)) != 0.f) node.normal = src->getNormalMatrix();
				node.castShadow = src->getCastShadow();
				if (auto mesh = std::dynamic_pointer_cast<Mesh>(src))
				{
					const auto geometry = mesh->getGeometry();
					auto mat = mesh->getMaterial();
					// Never reuse a cache identity across a scene/session reset.
					if (!key.casterId || geometry != key.geometry.lock() || mat != key.material.lock())
					{
						static std::atomic<Id> nextCaster{};
						key.casterId = nextCaster.fetch_add(1, std::memory_order_relaxed) + 1;
					}
					static_cast<Mesh&>(frozen).setFrozenCasterId(key.casterId);
					if (geometry != key.geometry.lock()) { key.geometry = geometry; ++key.meshVersion; }
					if (mat != key.material.lock()) { key.material = mat; ++key.materialVersion; }
					const auto handle = static_cast<std::uint32_t>(key.id);
					if (geometry)
					{
						node.mesh = { kProxyHandleMesh, handle, key.meshVersion };
						node.meshVersion = key.meshVersion;
					}
					if (mat)
					{
						node.material = { kProxyHandleMaterial, handle, key.materialVersion };
						node.materialVersion = key.materialVersion;
						node.materialFlags = static_cast<std::uint32_t>(mat->getMaterialType());
						node.blend = mat->getColorBlendState();
					}
					if (const auto* bounds = mesh->worldBounds())
					{
						node.boundsMin = bounds->minimum;
						node.boundsMax = bounds->maximum;
						node.boundsValid = true;
					}
				}
				input.nodes.push_back(node);
				return key.id;
			}
		};

		// Full replacement in traversal order. Storage is reused only after
		// the receipt retires. The owner of a shared VAO/VBO stays alive too.
		struct ProxyTree
		{
			std::vector<std::shared_ptr<Object>> nodes;
			std::vector<std::shared_ptr<InstancedMesh>> vboLeases;
			std::vector<InstancedMesh*> uploads;
			size_t used{};
			struct MaterialEntry { std::shared_ptr<Material> frozen; Id refreshed{}; };
			std::unordered_map<const Material*, MaterialEntry> materials;
			Id frame{};

			std::shared_ptr<Material> material(const std::shared_ptr<Material>& source)
			{
				if (!source) return {};
				auto& entry = materials[source.get()];
				// Mutable GT parameters have no global revision. Refresh once
				// per distinct material per frame, never across active slots.
				if (entry.refreshed != frame)
				{
					entry.frozen = freezeMaterial(source, entry.frozen);
					entry.refreshed = frame;
				}
				return entry.frozen;
			}

			std::shared_ptr<Object> copy(const std::shared_ptr<Object>& src, const std::shared_ptr<Object>& parent = {},
				Projection* projection = nullptr, Id parentId = 0)
			{
				if (!src) return {};
				if (used == nodes.size()) nodes.emplace_back();
				auto node = nodes[used];
				if (!node || node->getType() != src->getType())
				{
					if (auto inst = std::dynamic_pointer_cast<InstancedMesh>(src))
						node = std::make_shared<InstancedMesh>(InstancedMesh::ProxyTag{}, *inst);
					else if (auto mesh = std::dynamic_pointer_cast<Mesh>(src))
						node = std::make_shared<Mesh>(*mesh);
					else if (src->getType() == ObjectType::Scene)
						node = std::make_shared<Scene>(*std::static_pointer_cast<Scene>(src));
					else node = std::make_shared<Object>(*src);
				}
				nodes[used++] = node;
				node->copyRenderNode(*src, parent);
				if (auto mesh = std::dynamic_pointer_cast<Mesh>(src))
				{
					auto proxy = std::static_pointer_cast<Mesh>(node);
					proxy->setGeometry(mesh->getGeometry());
					proxy->setMaterial(material(mesh->getMaterialRef()));
					if (auto inst = std::dynamic_pointer_cast<InstancedMesh>(mesh))
					{
						auto* dst = static_cast<InstancedMesh*>(proxy.get());
						dst->freezeInstances(*inst);
						vboLeases.push_back(inst);
						uploads.push_back(dst);
					}
				}
				const Id key = projection ? projection->add(src, parentId, *node) : 0;
				for (const auto& child : src->childrenView()) copy(child, node, projection, key);
				return node;
			}
		};

		// The RT reports observations, never a permit. After publication GT
		// can spend part of the predicted slack retiring N-1 and then wait
		// for new input. No dependency on the completion of ticket N.
		class FramePacer
		{
			std::mutex mutex;
			Id last{};
			Ns swap{}, cadence{}, service{}, preparation{};
			bool overrun{};
			HANDLE timer{};

		public:
			explicit FramePacer(bool threaded)
			{
				if (threaded)
					timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
						TIMER_MODIFY_STATE | SYNCHRONIZE);
			}
			~FramePacer() { if (timer) CloseHandle(timer); }

			// Only GT touches this timer. A pending window message ends the
			// delay immediately, before the next normal poll and clock sample.
			bool slice(Ns duration)
			{
				LARGE_INTEGER delay{};
				delay.QuadPart = -(std::min)(duration, Ns{1'200'000}) / 100;
				if (!timer) return false;
				if (!SetWaitableTimer(timer, &delay, 0, nullptr, nullptr, FALSE))
				{
					CloseHandle(timer);
					timer = nullptr;
					return false;
				}
#ifdef DSH_T23_PROBE
				const auto start = FrameTrace::nowNs();
#endif
				const auto status = MsgWaitForMultipleObjectsEx(1, &timer, 2,
					QS_INPUT | QS_POSTMESSAGE | QS_SENDMESSAGE, MWMO_INPUTAVAILABLE);
#ifdef DSH_T23_PROBE
				T23::waited(FrameTrace::nowNs() - start);
#endif
				if (status == WAIT_FAILED)
				{
					CloseHandle(timer);
					timer = nullptr;
				}
				return status == WAIT_OBJECT_0;
			}

			bool hasTimer() const { return timer != nullptr; }

			Ns deadline(Id id, Ns gt, Ns published)
			{
				std::lock_guard guard(mutex);
				if (!timer || !cadence || last >= id || id - last > 2 || gt > 2 * cadence) return 0;
				// Comparable CPU stages: overlap the final third of the
				// previous render with the next tick. A fast producer can
				// instead get two swaps ahead, so pace it by swap cadence.
				preparation = preparation ? (7 * preparation + gt) / 8 : gt;
				if (preparation >= cadence * 2 / 5)
					return published + (std::min)(service * 2 / 3, Ns{20'000'000});
				// Don't extrapolate a late swap into another delay when the
				// producer has fallen behind. Only the next ticket can catch up.
				if (overrun && last + 1 == id) return 0;
				const Ns predicted = swap + static_cast<Ns>(id - last) * cadence;
				return (std::min)(predicted - 450'000, published + (std::min)(service, Ns{20'000'000}));
			}

			void pace(Ns until)
			{
				for (;;)
				{
					const Ns left = until - FrameTrace::nowNs();
					if (left < 90'000 || !slice(left)) break;
				}
			}

			void complete(Id id, Ns start, Ns end)
			{
				std::lock_guard guard(mutex);
				const Ns dt = end - swap;
				// A capture, surface skip, pause or discontinuity breaks the series.
				if (id == last + 1 && dt > 100'000 && dt < 100'000'000)
				{
					overrun = cadence && dt > cadence * 7 / 5;
					cadence = cadence ? (cadence * 7 + dt) / 8 : dt;
					service = service ? (service * 7 + end - start) / 8 : end - start;
				}
				else
				{
					preparation = service = cadence = 0;
					overrun = false;
				}
				last = id;
				swap = end;
			}
		};

		struct RenderSlot
		{
			Ticket ticket;
			AppRuntimeContext render;
			ProxyTree tree;
			std::variant<std::monostate, PerspectiveCamera, OrthographicCamera> camera;
			FrameExtras extras;
			GLengine::RendererFrameIntent viewport{};
			RendererFramePassProfile profile{};
			RendererFrameStats stats{};
			GLengine::RendererFrameResult result{};
			RuntimeGuiFrameResult ui;
			Ns worldBegin{}, worldEnd{}, sceneBegin{}, sceneEnd{};
			Ns copyNs{}, extractNs{}, applyNs{}, uiNs{}, presentWaitNs{}, swapBegin{};
			bool fenceChecked{};
			size_t copies{};
			bool patched{};
			std::uint64_t owner{}, revision{};
			size_t projected{};
			bool withUi{}, limited{}, capture{};

			void freeze(AppRuntimeContext& source, Projection& projection, const std::shared_ptr<Scene>& root)
			{
				auto& lights = render.cameraLights;
				const auto& original = source.cameraLights;
				if (auto* perspective = dynamic_cast<PerspectiveCamera*>(original.camera))
					lights.camera = &camera.emplace<PerspectiveCamera>(*perspective);
				else if (auto* ortho = dynamic_cast<OrthographicCamera*>(original.camera))
					lights.camera = &camera.emplace<OrthographicCamera>(*ortho);
				else throw std::runtime_error("unsupported viewport camera");
				freezeLight(lights.ambientLight, original.ambientLight);
				freezeLight(lights.dirLight, original.dirLight);
				freezeLight(lights.spotLight, original.spotLight);
				lights.pointLights.resize(original.pointLights.size());
				for (size_t i = 0; i < lights.pointLights.size(); ++i)
					freezeLight(lights.pointLights[i], original.pointLights[i]);

				render.profiles.framePipelineProfile() = source.profiles.framePipelineProfile();
				render.profiles.postProcessSettings() = source.profiles.postProcessSettings();
				auto& dst = render.renderResources;
				auto& src = source.renderResources;
				dst.renderer() = src.renderer();
				dst.bloom() = src.bloom();
				revision = Object::getTransformRevision();
				dst.clearColor() = src.clearColor();
				dst.frameRenderTargets() = src.frameRenderTargets();
				profile = src.renderer()->getFramePassProfile();
				tree.frame = ticket.frameId;
				tree.used = 0;
				tree.uploads.clear();
				tree.vboLeases.clear();
				dst.sceneOffScreen() = std::static_pointer_cast<Scene>(tree.copy(root, {}, &projection));
				projected = tree.used;
				dst.screenQuad() = std::static_pointer_cast<Mesh>(tree.copy(src.screenQuad()));
				render.frameExtras = nullptr;
				if (source.frameExtras)
				{
					extras = *source.frameExtras;
					if (extras.snapshot && extras.snapshot != extras.snapshotOwner.get())
					{
						extras.snapshotOwner = std::make_shared<const GL_VFX::WorldSnapshot>(*extras.snapshot);
						extras.snapshot = extras.snapshotOwner.get();
					}
					for (auto& mesh : extras.extraMeshes)
						mesh = std::static_pointer_cast<Mesh>(tree.copy(mesh));
					render.frameExtras = &extras;
				}
				else extras = {};
				tree.nodes.resize(tree.used);
				std::erase_if(tree.materials, [&](const auto& item) { return item.second.refreshed != tree.frame; });
			}
		};
	}

	struct RuntimeProductionFrames::Impl
	{
		FramePacer pacer;
		const bool threaded;
		const bool profileCosts = [] {
			char value[8]{};
			size_t length{};
			return getenv_s(&length, value, sizeof(value), "DSH_PROFILE_SNAPSHOT") == 0
				&& std::string_view(value) == "1";
		}();
		GLFWwindow* window{ GL_APP->getWindow() };
		const std::uint64_t gt{ GL_RHI::glOwnerGateOwnerThreadHash() };
		const std::uint64_t rejectedAtStart{ GL_RHI::glOwnerGateRejectedCalls() };
		std::array<std::unique_ptr<RenderSlot>, FrameExchange::kSlotCount> slots{};
		GL_RHI::GlUploadPages uploads;
		char fault[24]{};
		bool test(std::string_view name) const { return name == fault; }

		void resetStorage()
		{
			for (auto& s : slots) s.reset();
			projection = {};
			extraction = {};
		}

		static size_t live()
		{
			return FrameStorage::slots[0].live.load() + FrameStorage::slots[1].live.load();
		}
		std::unique_ptr<FrameExchange> queue;
		Lease building;
		// Receipt metadata never crosses into RT or occupies a published slot.
		struct Pending
		{
			Ticket ticket;
			std::function<void()> commit;
			Ns indexBegin{}, indexEnd{};
		};
		std::deque<Pending> pending;
		GLengine::RendererFrameResult delivered{};
		Id surface{ GL_APP->surfaceVersion() };
		std::binary_semaphore held{ 0 }, resume{ 0 };
		bool probe{};
		std::uint64_t ownerBinds{};
		RuntimeFrameExtraction extraction;
		Projection projection;
		RenderScene scene;
		GL_RHI::GlPresentationFence presentation;
		std::weak_ptr<GLframework::Scene> previousRoot;
		std::shared_ptr<GLframework::Scene> emptyFixture;
		Id epoch{ 1 };
		Ns worldBegin{}, worldEnd{};
		Id worldCount{};

		explicit Impl(bool async) : pacer(async), threaded(async)
		{
#ifdef DSH_T23_PROBE
			T23::install();
#endif
			auto started = std::make_shared<std::promise<bool>>();
			ConsumerLifecycle lifecycle;
			if (threaded)
			{
				releaseDevice();
				lifecycle.checkEvents = []() noexcept {
					// May be inside an input callback. Check without dispatching recursively.
					MSG msg{};
					PeekMessageW(&msg, nullptr, 0, 0, PM_NOREMOVE);
				};
				lifecycle.threadStart = [this, started](std::string& error) {
					const bool ok = acquireDevice(window);
					started->set_value(ok);
					if (!ok) error = "production GL handoff failed";
					return ok;
				};
				lifecycle.threadExit = [this] {
					uploads.reset();
					presentation.reset();
					releaseDevice();
				};
			}
			uploads.install();
			try
			{
				queue = std::make_unique<FrameExchange>(
					ExchangeConfig{ threaded ? ExchangeMode::Threaded : ExchangeMode::Single, 1, surface, 32, 0, 1 },
					[this](const FramePacket& packet, const Ticket&, std::stop_token stop) { return draw(packet, stop); },
					std::move(lifecycle));
				if (threaded)
				{
					auto owner = started->get_future();
					while (owner.wait_for(std::chrono::milliseconds(1)) != std::future_status::ready)
					{
						if (queue->failed()) throw std::runtime_error(queue->failureDetail());
						GL_APP->collectInput();
					}
					if (!owner.get()) throw std::runtime_error("GL owner unavailable");
				}
			}
			catch (...)
			{
				queue.reset();
				uploads.uninstall();
				if (threaded) acquireDevice(window);
				throw;
			}
			if (threaded)
			{
				GL_RHI::ownerService = { queue.get(), [](void* q, void (*fn)(void*), void* data) {
					return static_cast<FrameExchange*>(q)->serviceOwner(fn, data);
				} };
				GLframework::InstancedMesh::deferVisibleUploads = true;
			}
			ownerBinds = GL_RHI::glOwnerGateBindCount();
		}

		~Impl()
		{
			queue->abandon(std::move(building));
			if (!flush()) RuntimeVerificationOutcome::markFailed();
			GL_RHI::ownerService = {};
			GLframework::InstancedMesh::deferVisibleUploads = false;
			queue->requestStop();
			queue->join();
			uploads.uninstall();
			if (!threaded) uploads.reset();
			if (threaded && !acquireDevice(window)) RuntimeVerificationOutcome::markFailed();
			if (!collect()) RuntimeVerificationOutcome::markFailed();
			resetStorage();
#ifdef DSH_T23_PROBE
			T23::finish();
#endif
			if (!threaded) presentation.reset();
			const auto stats = queue->stats();
			const auto rejected = GL_RHI::glOwnerGateRejectedCalls() - rejectedAtStart;
			std::cout << "ProductionSummary published=" << stats.published << " collected=" << stats.collected
				<< " swapped=" << stats.swapped << " outstanding=" << stats.outstanding << " rejected=" << rejected
				<< " peak=" << stats.maxOutstanding << " skipped=" << stats.skippedSurface
				<< " pendingFences=" << presentation.pending() << std::endl;
			if (queue->failed() || presentation.pending() || stats.outstanding || stats.published != stats.collected || rejected || stats.failed)
				RuntimeVerificationOutcome::markFailed();
			const auto peak = (std::max)(FrameStorage::slots[0].peak, FrameStorage::slots[1].peak);
			std::cout << "ResourceSummary cpuLive=" << live() << " cpuPeak=" << peak
				<< " cpuSlots=" << (threaded ? 2 : 1) << " pagesLive=" << uploads.live
				<< " uploadPeak=" << uploads.peak << " pagesPeak=" << uploads.pagesPeak
				<< " pageWait=" << uploads.waits << " pageWaitNs=" << uploads.waitNs
				<< " retiring=" << uploads.retiring << " retiringPeak=" << uploads.retiringPeak
				<< " captureLive=" << RuntimeVerificationCapture::live.load()
				<< " capturePeak=" << RuntimeVerificationCapture::peak.load()
				<< " pending=" << pending.size() << std::endl;
			if (live() || uploads.live || uploads.retiring || !pending.empty() || RuntimeVerificationCapture::live)
				RuntimeVerificationOutcome::markFailed();
		}

		// Normal publication is contiguous. Scene replacement drains both
		// slots before abandoning an old lease and reserving the new epoch.
		size_t index(Id id) const { return threaded ? id % slots.size() : 0; }
		RenderSlot& slot(Id id) { return *slots[index(id)]; }

		ConsumerResult draw(const FramePacket& packet, std::stop_token stop)
		{
#ifdef DSH_T23_PROBE
			T23::Scope owner(T23::Render);
			T23::source = static_cast<unsigned>(packet.header.ticket.frameId);
#endif
			const auto ticket = packet.header.ticket;
			auto& s = slot(ticket.frameId);
			if (s.ticket != ticket) return { FrameEnd::Failed, false, "slot identity" };
			const auto stale = [&] { return ticket.surfaceEpoch != GL_APP->surfaceVersion(); };
			s.owner = GL_RHI::glOwnerGateOwnerThreadHash();
			if (threaded && probe && ticket.frameId == 41)
			{
				held.release();
				if (!resume.try_acquire_for(std::chrono::seconds(5)))
					return { FrameEnd::Failed, false, "production pressure timeout" };
			}
			if (s.limited && ticket.frameId == 1) std::cout << "OpenGL device=" << glGetString(GL_RENDERER) << std::endl;
			s.sceneBegin = FrameTrace::nowNs();
			// Apply even when presentation is skipped. The next delta
			// depends on this sequence and must see its complete contents.
			const auto applied = scene.apply(packet.scene);
			s.patched = applied.patched;
			if (profileCosts) s.applyNs = FrameTrace::nowNs() - s.sceneBegin;
			if (!applied.ok) throw std::runtime_error(applied.reason + " " + applied.detail);
			if (scene.list().size() != s.projected) throw std::runtime_error("proxy count mismatch");
			if (stale()) return { FrameEnd::SkippedSurface, false, "surface-superseded" };
			GLframework::submittedTransformRevision = &s.revision;
			struct ResetRevision { ~ResetRevision() { GLframework::submittedTransformRevision = nullptr; } } revision;
			for (const auto& proxy : scene.list())
			{
				auto& node = s.tree.nodes.at(proxy.traversalOrder);
				node->setWorldMatrix(proxy.world);
				node->setCastShadow(proxy.castShadow);
			}
			GL_RHI::GlUploadPages::Frame stream(uploads, test("pages"), test("page-timeout"), stop);
			if (ticket.frameId == 3 && test("rt")) throw std::runtime_error("injected RT exception");
			if (ticket.frameId == 3 && test("hang")) std::this_thread::sleep_for(std::chrono::seconds(45));
			RendererGpuTimerQueryPool::holdForVerification = test("query");
			struct ResetQueries { ~ResetQueries() { RendererGpuTimerQueryPool::holdForVerification = false; } } queryGuard;
			if (test("query")) s.profile.rendererGpuTimingEnabled = true;
			auto& resources = s.render.renderResources;
			auto& renderer = *resources.renderer();
			renderer.setClearColor(resources.clearColor());
			for (auto* mesh : s.tree.uploads) mesh->uploadFrozenInstances();
			renderer.setRenderSlot(&s.profile, &s.stats);
			struct ResetSlot
			{
				GLframework::Renderer& renderer;
				~ResetSlot() { renderer.setRenderSlot(nullptr, nullptr); }
			} reset{renderer};
			s.result = RuntimeRendererFrameBridgeAdapter::renderRuntimeFrame(s.render, s.viewport);
			s.sceneEnd = FrameTrace::nowNs();
			if (s.withUi)
			{
				const auto drawn = RuntimeGuiHost::drawFrozen(s.ui.packet);
				if (!drawn.ok) return { FrameEnd::Failed, false, drawn.error };
			}
			if (ticket.frameId == 3 && test("late-upload"))
			{
				const unsigned byte{};
				glBufferSubData(GL_ARRAY_BUFFER, 0, GL_RHI::GlUploadPages::capacity + 1, &byte);
			}
			stream.finish();
			ConsumerResult result;
			if (profileCosts) s.uiNs = FrameTrace::nowNs() - s.sceneEnd;
			if (packet.blocks && !packet.blocks->capturePath.empty())
			{
#ifdef DSH_T23_PROBE
				T23::Scope readback(T23::Capture);
#endif
				if (test("capture") && ticket.frameId == 1)
				{
					using C = RuntimeVerificationCapture;
					const auto attempt = [](unsigned w, unsigned h) {
						return C::captureDefaultFramebuffer("out", w, h).error;
					};
					const bool overflow = attempt(UINT_MAX, UINT_MAX) == "capture-capacity";
					bool busy{};
					{
						C::Reservation held(C::capacity);
						busy = held.acquired && attempt(1, 1) == "capture-busy";
					}
					const bool failed = attempt(1, 1) == "open-failed";
					std::cout << "CaptureRecovery overflow=" << overflow << " busy=" << busy
						<< " writeFailure=" << failed << std::endl;
				}
				const auto capture = RuntimeVerificationCapture::captureDefaultFramebuffer(
					packet.blocks->capturePath, s.viewport.framebufferWidth, s.viewport.framebufferHeight);
				result.captureWritten = capture.ok;
				result.captureError = capture.error;
			}
			if (stale()) return { FrameEnd::SkippedSurface, false, "surface-superseded" };
			const bool timed = profileCosts || s.limited || ticket.frameId == 1;
			s.fenceChecked = presentation.pending();
			const auto waitStart = timed ? FrameTrace::nowNs() : 0;
			if (!presentation.beforeSwap()) return { FrameEnd::Failed, false, "presentation fence failed or timed out" };
			if (stale())
			{
				// No swap will flush this marker. Never wait on it after a resize.
				presentation.reset();
				return { FrameEnd::SkippedSurface, false, "surface-superseded" };
			}
			if (timed)
			{
				s.swapBegin = FrameTrace::nowNs();
				s.presentWaitNs = s.swapBegin - waitStart;
			}
			glfwSwapBuffers(window);
			result.end = FrameEnd::Swapped;
			result.statusOk = true;
			result.hasSwapReturnedAtNs = true;
			result.swapReturnedAtNs = FrameTrace::nowNs();
			if (threaded && !s.capture) pacer.complete(ticket.frameId, s.sceneBegin, result.swapReturnedAtNs);
			return result;
		}

		bool collect()
		{
			bool ok = true;
			while (queue->pollReceipt()) {}
			for (auto& r : queue->takeCollected())
			{
				auto& s = slot(r.ticket.frameId);
				if (pending.empty() || pending.front().ticket != r.ticket || r.ticket != s.ticket) return false;
				auto record = std::move(pending.front());
				pending.pop_front();
				if (!ok || (r.end == FrameEnd::SkippedSurface && !s.capture)) continue;
				const auto errors = GL_RHI::glOwnerGateRejectedCalls() - rejectedAtStart;
				if (r.end != FrameEnd::Swapped || !r.statusOk || (s.capture && !r.captureWritten)
					|| errors || (gt != s.owner) != threaded)
				{
					std::cerr << "Frame failed: " << r.status << " capture=" << r.captureError
						<< " rejected=" << errors << " last=" << (GL_RHI::glOwnerGateLastRejectedFunction()
							? GL_RHI::glOwnerGateLastRejectedFunction() : "") << '\n';
					ok = false;
					continue;
				}
				delivered = s.result;
				s.render.renderResources.renderer()->acceptFrameStats(s.stats);
				if (RuntimeFrameBaselineReplay::active() && !RuntimeFrameBaselineReplay::report(
					s.render, static_cast<unsigned>(r.ticket.frameId))) { ok = false; continue; }
				if (record.commit && r.ticket.surfaceEpoch == GL_APP->surfaceVersion()) record.commit();
				if (profileCosts)
					std::cout << "FrameCost id=" << r.ticket.frameId << " copy=" << s.copyNs
						<< " extract=" << s.extractNs << " apply=" << s.applyNs << " ui=" << s.uiNs
						<< " presentWait=" << s.presentWaitNs << " swap=" << r.swapReturnedAtNs - s.swapBegin << " copies=" << s.copies
						<< " patched=" << s.patched << " tested=" << s.stats.pointInstancesTested << " drawn=" << s.stats.pointInstancesDrawn
						<< " gpu=" << s.stats.rendererGpuFrameTimeNs
						<< " shadow=" << s.stats.rendererGpuShadowMapsTimeNs + s.stats.rendererGpuPbrShadowAtlasTimeNs
						<< " faces=" << s.stats.pbrShadowAtlasPointFacesRendered + s.stats.pointShadowFaceCount
						<< " calls=" << s.stats.pbrShadowAtlasPointDrawCalls + s.stats.pointShadowDrawCalls << '\n';
				if (s.limited || r.ticket.frameId == 1)
					std::cout << "PresentedFrame id=" << r.ticket.frameId << " gt=" << gt
						<< " owner=" << s.owner << " passes=" << s.result.executedPassCount << " ui=" << s.withUi
						<< " rejected=" << errors << " capture=" << r.captureWritten
						<< " ownerRebinds=" << GL_RHI::glOwnerGateBindCount() - ownerBinds
						<< " worldNs=" << s.worldBegin << "," << s.worldEnd
						<< " sceneNs=" << s.sceneBegin << "," << s.sceneEnd
						<< " indexNs=" << record.indexBegin << "," << record.indexEnd
						<< " epoch=" << s.ticket.sceneEpoch << " surface=" << s.ticket.surfaceEpoch
						<< " swapNs=" << r.swapReturnedAtNs
						<< " opaque=" << s.stats.pbrSceneDrawCalls - s.stats.pbrTransparentDrawCalls
						<< " effects=" << s.stats.vfxVisibleEffects << " vfxDraws=" << s.stats.vfxRibbonDrawCalls + s.stats.vfxSpriteDrawCalls
						<< " pointDraws=" << s.stats.pbrShadowAtlasPointDrawCalls + s.stats.pointShadowDrawCalls
						<< " fenceChecked=" << s.fenceChecked << " presentWaitNs=" << s.presentWaitNs
						<< " swapCallNs=" << r.swapReturnedAtNs - s.swapBegin << std::endl;
			}
			return ok;
		}

		bool flush()
		{
			if (pending.empty()) return true;
			const auto last = pending.back().ticket;
			const auto until = deadlineAfterMs(30000);
			for (;;)
			{
				const auto wait = queue->drainThrough(last, deadlineAfterMs(1));
				if (wait.ok) return collect() && pending.empty();
				if (wait.code != QueueCode::Timeout || std::chrono::steady_clock::now() >= until) return false;
				GL_APP->collectInput();
			}
		}

		bool pump()
		{
			if (!collect()) return false;
			// Pin this batch to the last collected swap before polling again.
			GL_APP->collectInput();
			if (surface != GL_APP->surfaceVersion() && !flush()) return false;
			GL_APP->dispatchInput();
			return true;
		}

		bool begin(unsigned id, bool limited)
		{
			if (id == 1 && limited)
			{
				size_t length{};
				getenv_s(&length, fault, sizeof fault, "DSH_TEST_PROD17");
				int width{}, height{};
				glfwGetFramebufferSize(window, &width, &height);
				std::cout << "FrameSurface requested=" << GL_APP->getWidth() << 'x' << GL_APP->getHeight()
					<< " actual=" << width << 'x' << height << '\n';
			}
			if (id == 1) probe = limited && [] {
				char value[16]{};
				size_t length{};
				return getenv_s(&length, value, sizeof(value), "DSH_TEST_FRAME_BACKPRESSURE") == 0
					&& std::string_view(value) == "41";
			}();
			if (!collect()) return false;
			if (surface != GL_APP->surfaceVersion() && !flush()) return false;
			surface = GL_APP->surfaceVersion();
			if (!queue->beginSurfaceEpoch(surface).ok) return false;
			auto next = queue->tryAcquire();
			if (!next.ok && next.code == QueueCode::Busy)
			{
				if (pending.size() != slots.size()) return false;
				if (probe && id == 43)
				{
					if (!held.try_acquire_for(std::chrono::seconds(5))) return false;
					std::cout << "FramePressure held=" << pending.front().ticket.frameId << " published=" << pending.back().ticket.frameId
						<< " blocked=" << id << " worldCount=" << worldCount << " capacity=" << slots.size() << std::endl;
					resume.release();
				}
				const auto oldest = pending.front().ticket;
				const auto deadline = deadlineAfterMs(30000);
				while (!pending.empty() && pending.front().ticket == oldest)
				{
					// A 1 ms condition timeout may sleep a full Windows tick.
					// Keep the message pump responsive even under backpressure.
					if (pacer.hasTimer()) pacer.slice(500'000);
					else
					{
						const auto wait = queue->drainThrough(oldest, deadlineAfterMs(1));
						if (!wait.ok && wait.code != QueueCode::Timeout) return false;
					}
					if (!collect()) return false;
					if (pending.empty() || pending.front().ticket != oldest) break;
					if (std::chrono::steady_clock::now() >= deadline) return false;
					if (!pump()) return false;
				}
				if (surface != GL_APP->surfaceVersion())
				{
					surface = GL_APP->surfaceVersion();
					if (!queue->beginSurfaceEpoch(surface).ok) return false;
				}
				next = queue->tryAcquire();
			}
			if (!next.ok) return false;
			building = std::move(next.value);
			return true;
		}
	};

	RuntimeProductionFrames::RuntimeProductionFrames(bool threaded) : impl_(std::make_unique<Impl>(threaded)) {}
	RuntimeProductionFrames::~RuntimeProductionFrames() = default;

	bool RuntimeProductionFrames::pump()
	{
		return impl_->pump();
	}

	bool RuntimeProductionFrames::begin(unsigned id, bool limited)
	{
		return impl_->begin(id, limited);
	}

	void RuntimeProductionFrames::worldInterval(std::int64_t begin, std::int64_t end)
	{
		impl_->worldBegin = begin;
		impl_->worldEnd = end;
		++impl_->worldCount;
	}

	bool RuntimeProductionFrames::present(GLframework::AppRuntimeContext& context,
		const RuntimeFrameConfig& config, const RuntimeFrameCallbacks& callbacks, GLengine::RendererFrameResult& result)
	{
		auto& p = *impl_;
		auto root = context.renderResources.sceneOffScreen();
		if (p.test("epoch") && config.frameId >= 5 && config.frameId < 9)
		{
			if (!p.emptyFixture) p.emptyFixture = std::make_shared<GLframework::Scene>();
			root = p.emptyFixture;
		}
		if (config.frameId > 1 && p.previousRoot.lock() != root)
		{
			if (!p.flush()) return false;
			p.queue->abandon(std::move(p.building));
			if (!p.queue->beginSceneEpoch(++p.epoch, "scene replacement", true).ok) return false;
			auto fresh = p.queue->tryAcquire();
			if (!fresh.ok) return false;
			p.building = std::move(fresh.value);
			auto drain = [](void* ptr) { static_cast<Impl*>(ptr)->uploads.reset(); };
			if (!p.threaded) drain(&p);
			else if (!p.queue->serviceOwner(drain, &p)) return false;
			if (p.uploads.retiring) return false;
			p.resetStorage();
			std::cout << "EpochDrain epoch=" << p.epoch << " cpuLive=" << p.live()
				<< " pagesLive=" << p.uploads.live << " pending=" << p.pending.size() << std::endl;
		}
		p.previousRoot = root;
		const auto ticket = p.building.ticket();
#ifdef DSH_T23_PROBE
		T23::Scope freeze(ticket.frameId % 2 ? T23::Odd : T23::Even);
#endif
		auto& storage = p.slots[p.index(ticket.frameId)];
		if (!storage) storage = std::make_unique<RenderSlot>();
		auto& s = *storage;
		s.ticket = ticket;
		s.worldBegin = p.worldBegin;
		s.worldEnd = p.worldEnd;
		p.projection.frame = ticket.frameId;
		auto& input = p.projection.input;
		input.nodes.clear();
		input.sceneEpoch = ticket.sceneEpoch;
		input.surfaceEpoch = ticket.surfaceEpoch;
		s.withUi = static_cast<bool>(callbacks.makeUi);
		s.limited = config.productionFrameLimit > 0;
		const bool last = s.limited && config.frameId == static_cast<unsigned>(config.productionFrameLimit);
		s.capture = s.limited && (config.frameId == 1 || last || (p.probe && config.frameId == 41));
		input.worldStamp.projectionVersion = RuntimeFrameDisplayRecorder::snapshot().projectionVersion;
		FramePacket packet;
		Ns copyStart{}, extractStart{};
		const bool inject = s.limited && config.frameId == 3;
		if (inject && p.test("cpu")) p.extraction.markDirty(1, 1);
		const bool limited = s.limited;
		auto reject = [&](const char* reason) {
			p.extraction.markAbandoned(ticket.frameId);
			p.queue->abandon(std::move(p.building));
			// A hole in frame ids breaks modulo-slot reuse until older receipts retire.
			storage.reset();
			std::cerr << "FrameRejected id=" << ticket.frameId << " reason=" << reason
				<< " live=" << p.live() << " dirty=" << p.extraction.stats().dirtyPending << std::endl;
			result = p.delivered;
			return p.flush() && (!limited || (inject && p.test(reason)));
		};
		try
		{
			FrameStorage::Scope budget(&FrameStorage::slots[p.index(ticket.frameId)]);
			input.blocks.capturePath.clear();
			if (s.capture) input.blocks.capturePath = last ? "out/production-last.ppm"
				: (config.frameId == 1 ? "out/production-first.ppm" : "out/production-held.ppm");
			if (s.withUi)
			{
				s.ui = RuntimeGuiHost::finishFrame(config.frameId);
				if (!s.ui.ok) return false;
			}
			copyStart = p.profileCosts ? FrameTrace::nowNs() : 0;
			s.freeze(context, p.projection, root);
			s.viewport = { config.framebufferWidth, config.framebufferHeight };
			std::erase_if(p.projection.keys, [&](const auto& entry) { return entry.second.seen != ticket.frameId; });
			extractStart = p.profileCosts ? FrameTrace::nowNs() : 0;
			packet = p.extraction.freeze(input, ticket);
			if (inject && p.test("cpu"))
				::operator delete(::operator new(FrameStorage::limit + 1));
		}
		catch (const FrameStorage::Full&) { return reject("cpu"); }
		catch (const std::exception& error)
		{
			std::cerr << "Frame freeze failed: " << error.what() << '\n';
			p.extraction.markAbandoned(ticket.frameId);
			return false;
		}
		// Known packet streams are sized before publication. RT-only streams
		// (shadow visibility, uniforms, VFX) use the remaining page at emission.
		size_t space = GL_RHI::GlUploadPages::capacity;
		const auto fits = [&](size_t bytes) {
			if (bytes > space) return false;
			space -= bytes;
			return true;
		};
		for (const auto* mesh : s.tree.uploads)
			if (!fits(mesh->frozenUploadBytes())) return reject("upload");
		if ((s.withUi && (!fits(s.ui.packet.vertices.size() * sizeof(UI::UiVertex))
			|| !fits(s.ui.packet.indices.size() * sizeof(std::uint32_t))))
			|| (inject && p.test("upload") && !fits(GL_RHI::GlUploadPages::capacity + 1)))
			return reject("upload");
		if (p.profileCosts)
		{
			s.copyNs = extractStart - copyStart;
			s.extractNs = FrameTrace::nowNs() - extractStart;
			s.copies = p.extraction.stats().baselineCopies;
#ifdef DSH_T23_PROBE
			s.profile.rendererGpuTimingEnabled = !T23::cpuOnly();
#else
			s.profile.rendererGpuTimingEnabled = true;
#endif
		}
		auto display = callbacks.freezeDisplay ? callbacks.freezeDisplay(ticket.frameId) : RuntimeDisplayWork{};
		Impl::Pending record{ ticket, std::move(display.commit) };
		const auto buildIndex = [&](Impl::Pending& target) {
			if (!display.build) return;
			if (s.limited) target.indexBegin = FrameTrace::nowNs();
			display.build();
			if (s.limited) target.indexEnd = FrameTrace::nowNs();
		};
		// Single mode executes the whole draw inline in publish().
		if (!p.threaded) buildIndex(record);
		// Reserve receipt metadata before ownership crosses the queue.
		p.pending.push_back(std::move(record));
		const auto accepted = p.queue->publish(std::move(p.building), std::move(packet));
		if (!accepted.ok)
		{
			p.pending.pop_back();
			p.extraction.markAbandoned(ticket.frameId);
			return false;
		}
		if (!p.extraction.markPublished(ticket.frameId)) return false;
		if (p.test("cpu") && config.frameId == 4)
			std::cout << "FrameRecovered id=4 dirty=" << p.extraction.stats().dirtyPending << std::endl;
		const Ns published = FrameTrace::nowNs();
		// RT now owns the frozen packet. Finish the GT-only lookup before
		// collecting any receipt, pumping events or advancing the world.
		if (p.threaded) buildIndex(p.pending.back());
		if ((!p.threaded || last) && !p.flush()) return false;
		if (p.threaded && !last)
		{
			const Ns until = p.pacer.deadline(ticket.frameId, FrameTrace::nowNs() - p.worldBegin, published);
			if (p.pending.size() > 1 && !p.collect()) return false;
			if (!s.capture) p.pacer.pace(until);
		}
		result = p.delivered;
		return true;
	}
}
