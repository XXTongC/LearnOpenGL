# 08　源码对照与文件责任

[项目设计书](../README.md) · [计划](03-plan-and-progress.md) · [GL 调用初筛](../acceptance/gl-inventory.csv)

以下路径相对源码仓库，基线 `389ee34`。行号只供定位，修改前复核符号。后半节为规划文件，此次没有创建。

## 现有接缝与迁移风险

| 现场 | 当前行为 | 首要动作 |
|---|---|---|
| `application/Application.cpp` L96–139、`application/RuntimeFrameLifecycle.cpp` L38–48 | 主线程绑定 Context、加载 GLAD。shouldContinue 经 update 轮询并交换 | 分开事件与交换。记录上一帧归属。启动分支决定唯一 owner |
| `application/RuntimeFrameClock.cpp` L39、`application/RuntimeFrameClockTypes.h`、`application/RuntimeFrameLifecycle.cpp` L19–29、L94 | 可变步长默认上限 0.25，验证强制 1/60 | 同时暴露原始与应用增量。保持验证帧序 |
| `application/RuntimeFrameRunner.cpp` L201 起、`application/RuntimeFrameRunner.h` | tick 后准备视角，再记录 checksum 和冻结 VFX，最后 UI | 记录是请求显示的状态。将槽许可、真实回执、GT 选择记录分别维护。保留 V15 的观测入口 |
| `engine/RendererSubsystemFrameExecutionBridge.cpp`、`engine/RendererBackendFrameTypes.h`、`application/RuntimeRendererFrameBridgeAdapter.cpp` | 现有 Intent 给宽高，同步返回计数，adapter 绑定活上下文 | 保留后端注册。提取在 GT 结束，区分已接受与已执行 |
| `application/RuntimeFramePipeline.cpp`、`application/RuntimeFramePasses.cpp`、`application/RuntimeFrameRenderResourceAdapter.cpp` | 外层 Pass 通过 AppRuntimeContext 拿资源、灯、裸相机及借用的 VFX 输入 | 只传配置值和经过校验的逻辑资源。两级顺序分别导出 |
| `renderer/RendererFrameContext.h`、`renderer/renderer.cpp`、`renderer/RendererFramePassRegistry.cpp` | 后端工作区含 Scene、Camera、灯、全局材质、FBO、Pass 指针与缓存 | 限于所有者栈，替换为本地派生视图，禁止整体跨界复制 |
| `renderer/RenderQueue.cpp`、`renderer/VisibilityView.h`、`mesh/mesh.cpp`、`framework/geometry.cpp` L181 | 队列持有 Mesh。边界可能惰性计算，ensureBounds 有 GL 缓冲读回路径 | CPU 元数据提前冻结，不得从 worker 或拾取回调触发读回。保留保守可见 |
| `scene/solar/SolarSystemScene.cpp` L641、729、`mesh/instancedMesh.h` L69、280 | 轨道可直接求值，带可见矩阵仍直接上传，析构可能删 VBO | 分离源、准备和上传。开启阴影时保留完整实例所需覆盖 |
| `renderer/MaterialBinder.cpp` L52、`renderer/PBRObjectUniformBinder.cpp` L28 | 上传 time 时直接读 glfwGetTime | 记录真实来源，验证固定着色时间。该读数是波动候选，尚未证明是差异根因 |
| `application/VfxSession.h` L127、`application/VfxSolarHost.cpp` L767、`renderer/RendererVfxFrame.h` | 有 snapshotOwner，但 extraMeshes 是可写 mesh，渲染输入只借用到本次调用结束 | 复用冻结世界，额外本体提取值和句柄。保活至所有视图消费结束 |
| `renderer/vfx/VfxViewBuilder.cpp`、`renderer/vfx/VfxRenderer.cpp`、`renderer/RendererGpuTimerQueryPool.cpp` L173 | 特效可按视图纯 CPU 构建，GPU 结果带来源。通用查询只带查询 ID 和 Pass | 统一来源标记。处理已有同目标 GL_TIME_ELAPSED 查询冲突 |
| `application/RuntimeSolarSystemVerification.cpp` L609、L1198、`scene/solar/SolarEjectionSource.cpp`、`engine/vfx/VfxTypes.h` L33 | 相机和本体按整数 Tick，验证按帧索引 | 提供一次性表现锚点，不改权威 Tick |
| `application/RuntimeEditorLifecycle.cpp` L117、`tools/editor/WorldAuthority.h` L132、`tools/editor/EditorInputRouter.h` | 投影版本、WorldIndex、点击有效性和内容键 | 增加场景和表面代次检查，保留原拒绝条件 |
| `application/RuntimeReloadTransaction.h`、`application/RuntimeReloadTransaction.cpp`、`application/VfxPreview.cpp` | 候选预备、陈旧拒绝、一次性交换和预览 | 纳入 RT 资源预备与交换确认。GT 不从后台重进回调 |
| `application/RuntimeGuiHost.cpp`、`third_party/imgui/imgui.h`、`application/RuntimeEditorPanelCoordinator.cpp` | 1.91.1 WIP。平台和图形后端在同一上下文，面板可触发场景编辑 | 把平台帧、图元冻结、字体注册和后端绘制拆开。第三方源码只读 |
| `application/RuntimeWindowLifecycle.cpp`、`application/RuntimeWindowRenderResourceAdapter.cpp`、`application/RuntimeViewport.cpp` | onResize 同步影响目标、相机和 GL 视口 | 主线程只发送尺寸值，RT 确认后发布投影 |
| `application/RuntimeGraphicsLifecycle.cpp`、`application/RuntimeNoOpRendererBackend.cpp`、`application/RuntimeVerificationCapture.cpp` | 能力查询、测试清屏、截图也依赖 GL | 一并约束所有者。无设备夹具另建 |
| `application/RuntimeApplicationShutdownCleanupBridge.cpp`、`application/RuntimeApplicationShutdownDestroyBridge.cpp` | 当前清理时特意在 GL 仍有效时释放 VFX | 保留次序并扩展到所有资源，RT 解绑后 GT 才销毁窗口 |

## 计划文件地图

下表的 `.h/.cpp` 指同名头和实现。新增类型按职责合并，避免只为转发调用再建一层。所有编译单元登记 `text2.vcxproj` 及 `text2.vcxproj.filters`。验证注册用 `application/RuntimeVerificationArgs.cpp`、`application/RuntimeVerificationConfig.h` 和现有运行分发入口。

| 任务 | 拟新增相对路径 | 独占职责 |
|---|---|---|
| M0 | `tools/verify_frame_pipeline.ps1`、`application/RuntimeFramePipelineVerification.h/.cpp` | 新驱动、断言注册、缺项检测、用例和固定触发点 |
| M1 | `engine/frame/FrameTypes.h`、`engine/frame/FrameTrace.h/.cpp` | 票据、回执、时间字段、追踪与 GPU 来源归并 |
| M2 | `engine/frame/FrameTime.h/.cpp`、`scene/solar/SolarPresentation.h/.cpp` | 时钟派生和太阳系连续锚点。通用层不包含太阳系类型 |
| M3 | `application/RuntimeFrameExtraction.h/.cpp`、`renderer/scene/RenderScene.h/.cpp`、`engine/frame/FramePacket.h` | GT 提取、代理、变化量和发布水位 |
| M4 | `renderer/scene/ViewPreparation.h/.cpp`、`renderer/scene/InstancePreparation.h/.cpp`、`renderer/scene/InstanceUploadProbe.h`、`application/RuntimeFrameViewVerification.h/.cpp`、`tools/view_evidence.psm1` | 多视角几何、实例和透明排序（已落盘；`InstanceUploadProbe.h` 为上传探针；`SolarSystemScene` 拆分 `prepareSolarBelt`、`instancedMesh.h` 接入探针；`renderer/RenderQueue.cpp`、`renderer/VisibilityView.h`、`renderer/renderer.cpp` 未改，真实绘制接管留 M6） |
| M5 | `renderer/rhi/Commands.h/.cpp`、`renderer/rhi/ResourceRegistry.h/.cpp`、`renderer/rhi/gl/GlExecutor.h/.cpp`、`application/RuntimeRhiVerification.h/.cpp`、`application/RuntimeRhiOwnerVerification.h/.cpp`、`tools/rhi_evidence.psm1`、`tools/test_rhi_commands.*`、`tools/test_rhi_evidence.ps1`、`tools/gl_inventory/`、`acceptance/m5b-gl-inventory.md`、`acceptance/m5c-gl-triage.md`、`tools/gl_inventory/gl_disposition.ps1`、`renderer/rhi/gl/GlOwnerGate.h`、`tools/gl_inventory/gen_gl_owner_gate.py`、`acceptance/m5d-gl-owner-gate.md` | 契约校验、代际资源、OpenGL 命令执行和退役（M5a 落 `Commands.*`、`ResourceRegistry.*`、`RuntimeRhiVerification.*`、`rhi_evidence.psm1`；M5b 落 `GlExecutor.*`、`abortSubmission`、`RuntimeRhiOwnerVerification.*`、`Texture::releaseCache`/`~Texture` 守卫/`Application::destroy` 退出顺序、GL 清单与 `test_rhi_commands` 902 checks；**GL 分批迁移 B1–B4 未做**，`GlExecutor` 仅覆盖 T14 子集，Bind*/Draw*/Resolve/Composite 仍 `NotSupported`；M5c 落 `gl_disposition.ps1`/`gl_disposition.csv`（996 行归属：audited 12 / sync-only 984 / false-positive 0）与迁移前回归基线；**GL 分批迁移 B1–B4 仍未做**；M5d 落 `renderer/rhi/gl/GlOwnerGate.h`（`ForcedIncludeFiles` 强制包含，106 个 `gl*` 入口 owner 闸门）与生成器 `gen_gl_owner_gate.py`，`gl_disposition.ps1` 加 `-M5d` 开关（audited 829 / sync-only 167 / false-positive 0；B1–B3 owner-gated、B4 余 167 sync-only），T14 19 子断言，M5 关闭（总提交 `4d3b41d`）） |
| M6 | `application/RuntimeUiPacket.h/.cpp`、`renderer/rhi/gl/GlUiDraw.h/.cpp`、`application/RuntimeCaptureVerification.h/.cpp`、`application/RuntimeUiVerification.h/.cpp`、`application/RuntimeGuiHost.h/.cpp`、`application/RuntimeVerificationStopPolicy.h/.cpp`、`tools/ui_evidence.psm1`、`acceptance/m6-sync-ui-capture.md` | UI 值提取和所有者绘制，集成同步回放（已落盘：`RuntimeUiPacket`/`GlUiDraw`/`RuntimeCaptureVerification`/`RuntimeUiVerification`、`GlUiDraw` 与 `UiPacket` 单测、`ui_evidence.psm1`；`RuntimeGuiHost` 拆 `freezeFrame`/`drawFrozen`；捕获目标/写入校验/帧尾交换在 `RuntimeFrameLifecycle`、`RuntimeVerificationFrameCaptureLifecycle`、`RuntimeVerificationCapture`、`RuntimeVerificationStopPolicy`；`RuntimeFramePipeline.cpp`/`RuntimeFramePasses.cpp`/`RuntimeRendererFrameBridgeAdapter.cpp` 未单独落盘，随 M8 两级渲染计划/设备执行器再定） |
| M7 | `engine/frame/FrameExchange.h/.cpp`、`application/FrameTestExecutor.h/.cpp`、`engine/frame/FramePacket.h`（仅移动 + `cloneFramePacket`）、`tools/queue_evidence.psm1`、`tools/test_queue_evidence.ps1`、`tools/test_frame_exchange.cpp/.ps1` | 槽位、停止、控制通道和无设备扰动器（2026-12-24 已落地） |
| M8 | `application/RuntimeFrameExecution.h/.cpp`、`application/RuntimeRuntimeLifecycleVerification.h/.cpp`、`application/RuntimeRuntimeSurfaceVerification.h/.cpp`、`tools/runtime_evidence.psm1`、`tools/test_runtime_evidence.ps1` | 模式选择、RT 启停、设备握手、逐帧消费（2026-12-24 已落地；T17/T21 harness 与证据模块） |
| M9 | `application/RuntimeDisplayHistory.h/.cpp`、`application/RuntimeSceneHandoff.h/.cpp` | 交付帧、拾取记录、跨线程事务和预览代次 |
| M10 | `tools/compare_frame_runs.ps1`、`docs/multithread-render/acceptance/<runId>/report.md` | 核验运行身份、统计差值、列出不通过与未验证项 |

## 防止漏掉 GL 调用

[初筛 CSV](../acceptance/gl-inventory.csv) 按文件给出命中行数、首尾行和首轮归属。使用 `git grep` 针对提交 389ee34，范围为 main.cpp、application、camera、engine、framebuffer、framework、light、materials、mesh、renderer、scene、tools/editor、tools/sceneSetup、wrapper 的 cpp/h/hpp/inl。正则如下。

~~~text
(gl[A-Z][A-Za-z0-9_]*|glfw[A-Z][A-Za-z0-9_]*|ImGui_ImplOpenGL3_[A-Za-z0-9_]+)[[:space:]]*\(
~~~

共 48 个文件、992 条文本行。包含窗口查询、时间、注释和宏参数，不等同于运行时调用量。第三方、函数指针、间接构造、静态析构及通过构造器触发的 GL 不会被完整覆盖。M5 在资产加载、失败回滚、缓存替换、退出等路径上扩查。每个命中点标记“主线程平台调用 / 设备所有者 / 删除 / 仅同步 / 误报”，以调用栈和运行线程断言双重确认。

**M5b 清单（2026-12-24）**：`tools/gl_inventory/gl_inventory_scan.ps1` 剥离注释/字符串后统计当前工作树（排除 `third_party/`、`renderer/rhi/`、`audit/` 与产物目录）：**996 调用 / 51 文件 / 131 函数 / 0 未分类**（create 74、upload 62、bind 240、draw 11、state 370、readback 17、other 117、delete 57、context 48）。Top 文件：`VfxRenderer.cpp` 159、`geometry.cpp` 104、`texture.cpp` 88、`RuntimeVfxRenderVerification.cpp` 78、`framebuffer.cpp` 38、`EnvironmentRenderTargets.cpp` 38、`shader.cpp` 35。迁移分批：B1 266（5 文件：geometry、texture、framebuffer、shader）、B2 197（11：渲染目标/状态/资源管理器）、B3 354（20：VfxRenderer、各 PBR/Shadow Pass、instancedMesh 等）、B4 35 产线 + 144 验证/工具（`Application.cpp` 24、`RuntimeVfxRenderVerification.cpp` 78、`RuntimeSceneGeometrySourceVerification.cpp` 31、`RuntimeRhiOwnerVerification.cpp` 12 等）；`OldTestCode.cpp` 整文件块注释、141 处 gl* 在注释内且无调用者，建议 B4 删编译。冻结清单与附录见 [m5b-gl-inventory.md](../acceptance/m5b-gl-inventory.md)；每批迁移后更新标注（已审/仅同步/误报）并独立编译回归。静态缓存：`Texture::mTextureCache` 已由 `releaseCache()` 在 `glfwTerminate()` 前清空；`PointLightShadow` 共享深度纹理（`SceneSetup.cpp:40`→`pointLightShadow.cpp:39-44`，1024²×2）退出顺序待 B2/B3 确认；`PerObjectUniformBuffer` 2 个 static UBO 泄漏仅记录。

**M5c 归属表（2026-12-24）**：`tools/gl_inventory/gl_disposition.ps1` 读 996 行 `gl_calls_raw.csv`，输出 `gl_disposition.csv`（`File,Line,Fn,Category,Batch,Disposition,Owner,Reason`）与 `gl_disposition_summary.md`：**audited 12 / sync-only 984 / false-positive 0**（B1 266、B2 197、B3 354 全部 `sync-only`/legacy-renderer；B4 12 `audited`（`RuntimeRhiOwnerVerification.cpp`/device-owner）+ 167 `sync-only`（verification 130 + platform-main 37））。threaded 未开放（`--render-execution=threaded` exit=2 `Only single execution is currently supported`），984 处仅同步调用不得进入 threaded；B1–B4 代码迁移与 M5 总提交未做。回归记录与复现见 [M5c 记录](../acceptance/m5c-gl-triage.md)。

**M5d 所有者闸门（2026-12-24）**：`renderer/rhi/gl/GlOwnerGate.h` 由 `text2.vcxproj` 的 `ForcedIncludeFiles` 强制包含进生产 TU（`third_party\src\glad.c` 显式豁免），把 106 个 `gl*` 入口（105 带参 + 零参 `glGetError`）宏化为 `GateInvoke<glad 原型>::call(...)`：先校验当前线程为已绑定 owner，否则记 `rejected`/`lastRejected` 返回安全失败值且不转发 glad；`bindGlOwnerThread()` CAS 首绑。`tools/gl_inventory/gen_gl_owner_gate.py` 生成头文件。`gl_disposition.ps1 -M5d` 重审：**audited 829 / sync-only 167 / false-positive 0**（B1 266 / B2 197 / B3 354 / T14 12 → `audited`/`device-owner`；B4 167：verification 130 + platform-main 37 → `sync-only`）；M5c 原表备份 `audit\run\m5d\gl_disposition_m5c_before.*`。T14 19 子断言（含 `owner-gate`）；全量 Release `lead-m5d-frame-release` T01–T14 全 Ok，回归 8 步全绿；M5 关闭。详见 [M5d 记录](../acceptance/m5d-gl-owner-gate.md)。

**M6 同步接通 UI、捕获与帧尾交换（2026-12-24）**：新增 `application/RuntimeUiPacket.h/.cpp`（纯 CPU `freezeUi`/`validateUiPacket`/摘要）、`application/RuntimeUiVerification.h/.cpp`（T22 30 子断言）、`application/RuntimeCaptureVerification.h/.cpp`（T24/write-fail 4 子断言）、`renderer/rhi/gl/GlUiDraw.h/.cpp`（所有者 UI 绘制：自有程序/VBO/IBO、字体 LRU ≤4、状态保存恢复、错线程拒绝）、`tools/ui_evidence.psm1`、`tools/test_ui_evidence.ps1`、`tools/test_ui_packet.*`、`tools/test_gl_ui_draw.*`；改造 `RuntimeGuiHost.h/.cpp`（`freezeFrame` 无 GL / `drawFrozen` 仅 GL / `renderFrame` 同步便捷）、`RuntimeGuiHostTypes.h`（`RuntimeGuiFrameContext.frameId`）、`RuntimeFrameLifecycle.cpp`（baseline `shouldContinue` 只 poll；帧内 `Capture→Swap→onSwapSpan/onSwap`；`shouldStopAfterFrames` 后 `finish`）、`RuntimeFrameLifecycleState.*`、`RuntimeFramePipelineVerification.*`（`firstCaptureExpected`/`reportFirstCapture`）、`RuntimeVerificationArgs.cpp`（`captureFirstFrame`）、`RuntimeVerificationConfig.h`（`captureFirstFrame`/`captureFirstPath`）、`RuntimeVerificationCapture.*`（`writePpm` 校验 header/行长/flush/close/大小；读回前 drain `glGetError`）、`RuntimeVerificationStopPolicy.*`（`RuntimeCaptureTargets`/`selectCaptureTargets`/`recordCaptureAttempt`/`capturePathFor`）、`RuntimeVerificationFrameCaptureLifecycle.*`、`RuntimeApplicationEntry.cpp`（`ui` 模式分发 T22/T24）、`RuntimeEditorLifecycle.cpp`（传 `frameId`）、`Application.cpp`（destroy 先 `RuntimeGuiHost::shutdown()`）；`tools/frame_trace_evidence.psm1`（T02 帧 1 与末帧捕获、swap floor=max(ReceiptEnd,CaptureEnd)、跨帧 Poll/Overlap/Swap 检查）、`test_frame_evidence.ps1`、`verify_frame_pipeline.ps1`（`-Modes ui`、T22/T24、首帧捕获核对、`-Subcases` 语义）。`RuntimeFramePipeline.cpp`、`RuntimeFramePasses.cpp`、`RuntimeRendererFrameBridgeAdapter.cpp` 未落盘；两级渲染计划/设备执行器与平台线程拆分并入 M8（D15）。详见 [M6 记录](../acceptance/m6-sync-ui-capture.md)。


**M7 两槽有界交接与无设备假执行器（2026-12-24）**：新增 `engine/frame/FrameExchange.h/.cpp`（2 槽状态机、move-only Lease、领取时预约 publicationSeq 并回滚、换代失效、定容控制通道、带 stop_token 谓词等待、Single 内联与 Threaded 共用、异常收口）、`application/FrameTestExecutor.h/.cpp`（`runFrameQueueVerification`：T15 六子断言、T16 种子 1337/2468 × 10000 票据 × single/threaded、`receipt-gap`）；`engine/frame/FramePacket.h` 改为仅移动并新增 `cloneFramePacket`，`RuntimeFrameSceneVerification.cpp`/`RuntimeFrameViewVerification.cpp`/`tools/test_view_preparation.cpp` 的副本点改显式克隆；`RuntimeFramePipelineVerification`/`RuntimeApplicationEntry.cpp` 加 `queue` 模式（`--frame-queue-case=T15|T16`，窗口/GL 前分发）；`tools/queue_evidence.psm1` 与 `tools/test_queue_evidence.ps1`（166 checks）校验 T15/T16 证据；`tools/test_frame_exchange.cpp/.ps1`（1032 checks）单测；驱动 `-Modes queue` 与 `-Subcases`。均不触 GL/窗口；真实 RT 线程与设备执行器归 M8。详见 [M7 记录](../acceptance/m7-bounded-exchange.md)。

**M8 独立 RT 线程、设备握手与有界关闭（2026-12-24）**：新增 `application/RuntimeFrameExecution.h/.cpp`（Single 内联 / Threaded RT 线程消费；`threadStart`: `glfwMakeContextCurrent→gladLoadGLLoader→bindGlOwnerThread→设备/内容准备→Ready`；`threadExit`: 释放 GL→清 current→`unbindGlOwnerThread`；Resize 应用、`zero-size-surface`/`target-allocation-failed` 挂起、状态 gap `needs-resync`、捕获先于 swap 且失败不改 swap、`shutdown` 逆序与 join 后观测）、`application/RuntimeRuntimeLifecycleVerification.h/.cpp`（T17 7 子断言 × 20 轮）、`application/RuntimeRuntimeSurfaceVerification.h/.cpp`（T21 4 子断言、23 张 PPM）、`tools/runtime_evidence.psm1` 与 `tools/test_runtime_evidence.ps1`（245 checks）；`renderer/rhi/gl/GlOwnerGate.h` 重生成增 `unbindGlOwnerThread()` （生成器 `tools/gl_inventory/gen_gl_owner_gate.py` 排除 gate helper），`engine/frame/FrameExchange.h/.cpp` 增 `ConsumerLifecycle`/`ControlMessage::Kind::Resize`/`failureDetail` 回退；`RuntimeFramePipelineVerification.*`、`RuntimeApplicationEntry.cpp` 加 `runtime` 模式与 `--render-execution=single|threaded` 解析（threaded 仅 runtime）；`RuntimeVerificationCapture.writePpm` 增 `announce`；`tools/verify_frame_pipeline.ps1` 加 `-Modes runtime`、`-Execution`、`Invoke-RuntimeCase`（manifest captures）、`-Subcases`、EvidenceOnly。生产启动/关闭链拆分与编辑器主循环未在本阶段（并入 M9/M10）。详见 [M8 记录](../acceptance/m8-runtime-thread.md)。

## 二审重点复核的接缝

| 文件与基线事实 | 对应阻断点和任务 |
|---|---|
| `text2.vcxproj` 的 Debug/Release x64 都设置 stdcpp20、v143 和 ConformanceMode。Win32 不在本次范围 | M0 记录实际工具集。独立探针与工程不能混用二进制证据 |
| `application/RuntimeFrameLifecycle.cpp` 在 Runner 后递增计数。`application/RuntimeVerificationFrameCaptureLifecycle.cpp` 调用读取后直接置 captureWritten。`application/RuntimeVerificationCapture.cpp` 绑定默认缓冲，读 GL_BACK，写完未检查最终流状态 | M6 同时移动捕获和交换，区分提交、读回和写入成功。（**M6 已处理**：baseline 帧尾 `Capture→Swap`，先读回再交换；`writePpm` 校验 `flush`/`close`/最终大小，读回前清残留 `glGetError`；见 D15）`application/RuntimeVerificationStopPolicy.cpp` 要保证末票先处理完 |
| `application/RuntimeEditorLifecycle.cpp` L80 使用 ImGui 帧号，点击路径又从当前 sceneOffScreen 获取候选。`tools/editor/EditorInputRouter.cpp` L223、266、307 在不同事件读取当时的 mPickFrame | M9 将按下票据贯穿手势，不能只改帧号的来源 |
| `tools/editor/EditorPicking.h` 的候选和框选结果含 shared_ptr<Object>。`tools/editor/WorldAuthority.h` 的命中接口使用现场对象 | M9 冻结位置和稳定键，验证版本后在 GT 回查当前目标，不得让旧对象引用跨越换景 |
| `application/RuntimeReloadTransaction.cpp` L452 以后才应用相机灯光和 beginPlay | M9 以最终世界重采首包。预备集合不可直接充当新代首帧 |
| `application/RuntimeApplicationStartupLifecycle.cpp` 在 prepareContent 失败时显式 cleanup 和 destroy | M8 确认此分支以及窗口、GLAD、字体初始化中途失败都能关停。禁止假定主循环必然进入 |
| `application/RuntimeApplicationEntry.cpp` 在运行前解析开关，最终还检查 RuntimeVerificationOutcome | M0 对齐 06 约定的进程退出码。纯 CPU 与有设备测试要走不同的启动分发点，不能把失败吞成返回 0 |
