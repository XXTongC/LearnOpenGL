# 04　架构决策记录

[项目设计书](../README.md) · [时序](02-design.md) · [接口](07-interface-contracts.md)

以下决定适用于一期。每次重评记录日期、实测证据、受影响的契约和回退提交。

## D01　时钟与模拟

选择单一单调时源。原始经过时间、钳制后游戏增量、缩放后的世界时间、固定 Tick 与显示采样分别记录。呈现是观测事件，操作系统观测缺失时仍能运行。一个时源让事件可比较，世界时间允许暂停、回放、变速和重置。UI 与真实输入不随模拟缩放。

每个渲染帧强行前进 1/60 秒会让演示随机器快慢改变。全局平滑增量会改变编辑器回放与事件边界。保留验证定步和 VFX 的整数步进。连续轨迹只在绘制层细化。将来引入碰撞求解器时独立评估累积器、追赶上限和插值延迟。

## D02　共享数据

GT 唯一写 World、文档和编辑命令。RenderScene 是可以由批准过的投影重建的派生缓存。静态资源以带代际的句柄引用，动态值最小化复制，稀疏更新用有序变更，视图、UI、实例和特效使用有所有权的冻结块。每个资源版本有独立生命周期。

逐帧复制整个 Scene 会保留内部别名并扩大成本。给读取加锁只能阻止同时修改，无法保证读取的是正确帧。对变化密集的实例批次，连续数组整批发布比每个实例一个通用对象更合适。若实测提取成本随静态物体数线性增长，先检查脏标记、树遍历和诊断校验，不增加长锁。

## D03　领先与背压

同步模式调用结束前完成消费。双线程在整个 CPU 链共享两张许可，RT 运行一帧时 GT 最多再构造或排队一帧。申请失败时处理控制通知，保留输入，暂停生产。默认不丢场景增量。GPU 的流式内存另设三组可复用页，由完成标记保护。后者不代表有三张交换链图像。

更深队列可能吸收偶发卡顿，但增加编辑与跟随的输入年龄。仅当充分测到等待来源、输入分位数及显示节奏才讨论更深队列。若插入第三线程，仍共享全链许可，不在两条队列各自新增两帧。可先试同一帧内分批提交。

## D04　RHI 边界

选资源描述、访问声明、上传切片、Pass、Draw、Resolve、读回及提交完成语义。策略层保留排序、视角、光照选择及后处理配置。后端处理 FBO、VAO、绑定、GL 状态恢复和同步。保留现有 RendererBackend 的注册职责，内部增加执行器，避免形成第二套引擎后端目录。

把 gl* 函数逐个转发会泄漏隐式状态和对象名。直接做完整跨 API 驱动将迫使本项目提前定下尚无用例的能力。新后端须另行验证资源状态、队列、描述符与交换链。访问声明只是迁移起点。

## D05　独立 RHIT 的进入与退出

先跑同进程同步、双线程和空后端成本拆分。满足下列实验条件再独立立项。两个实际工作负载上，RT 的纯 CPU 准备与后端 CPU 执行各占剔除等待后 RT 总忙时至少 20%，且较短一段中位数至少 0.30 ms。证据须排除交换等待、GPU 饱和及资源读回主导。用同一冻结输入重放，估计可重叠部分大于测得命令移交成本两倍。达不到就保留 RT 内联执行器。若原型做出，必须重新通过 T12–T24 和 05 的晋级规则，第三线程本身没有达标分。

## D06　迁移策略

先做可重复观测与同步回放，再用无 GL 测试执行器重现竞争，最后一次性迁移上下文。备选的“主线程保留 GL、后台仅做纯准备”适合测量 VFX 或剔除的并行空间，可作为诊断实验，不增加第三种正式配置。直接把今天的 Renderer::render 放到线程池会让上下文、析构和指针寿命失去约束。

## D07　C++20 与停止协议（二审）

明确采用 C++20。std::jthread 持有 RT，条件变量等待共享同一停止状态，帧及句柄使用可移动的所有权对象。双槽队列先用互斥量和带谓词的等待，阻塞驱动调用与 GPU 完成点单独管理。禁止把通知、线程停止、回执消费和 GPU 完成视作同一事件。正式实现以 [07 C09](07-interface-contracts.md) 和 [09 F](09-editor-and-lifetime.md) 为准。只有计时证明锁竞争显著影响关键路径，才评估无锁替换。

## D08　M2 时间派生与流星平滑采样的验收口径（2026-12-24）

- T06 的 `view=1` 指 `cameraState.meteor.active`（流星跟随视角），允许出现在 follow/end/f5；`anchorValid=1` 仍只限 view=1 且计划 live（tick∈[emitTick,endTick]）且本体存在的帧。T06 校验口径为 `viewZeroRows>=100 && viewOneAnchors>=10 && viewOneRows>=20 && anchorRows>=100`，不要求 view=0 行也有锚点（focus 期间无 live 计划）。
- 驱动与证据校验用 0.6 像素、2e-4 场景单位作为浮点容差；06 矩阵文字为投影差 ≤0.5 像素，未改。本轮实测同 Tick 事件、同 u 锚点差全部为 0，容差未承压；若严格按 0.5 像素复算仍通过。
- T06 固定验证步进 1/90 s（T04/T05 仍为 1/60 s），worldTime 按帧号赋值 `frame/90`，tick=`floor(worldTime*60+0.5)`，u=`worldTime*60`，无累积、无双重倍率。T06 固定 `seed=2468`、`epochTick=0`，首个计划 emitTick=55、durationTicks=734、retireTick=849；impact/escape 由 `fallProbability=1/0` 强制。
- F5（帧 1282）用 `rebuildSolarScene(false, true)` 重建场景并以 `host.tickAt(simSeconds)` 重锚 `committed.epochTick`（`preserveClock` 保留时钟原点），新计划 emitTick=910、retireTick=1704；`reset` 仅在帧 1 与 F5 帧置 1。预览（帧 2401–2405）冻结官方时钟（tick 1600、worldTime 26.6666667），帧 2406 恢复；校验允许 preview→非 preview 的 `dw>0 且 dt∈[1,12]`。
- time 模式的 captureFrame 不执行 baseline 太阳系帧报告（没有 baseline sourceIds）。T06 证据为逐帧 `FrameTimeSample`、`out/time-meteor.csv` 与运行期 `FrameTimePlan/FrameTimeExport/FrameCheck`，不声称截图对比。

## D09　M3 只读帧包、增量代理与影子对照的验收口径（2026-12-24）

- **接入形态**：M3 交付独立纯 CPU 模块 `engine/frame/FramePacket.h`、`renderer/scene/RenderScene.*`、`application/RuntimeFrameExtraction.*`，由 `--verify-frame-pipeline=scene` 在窗口/GL 前驱动（真实 `RuntimeFrameExtraction::freeze` + `PublicationStub` + `RenderScene::apply` + `EditorDocument` 四计数）。计划 M3 文件列表中的 `RuntimeFrameRunner.cpp`、`RuntimeFrameRenderResourceAdapter.cpp`、`VfxSession.h`、`tools/sceneSetup/WorldSceneBuilder.cpp`、`mesh/mesh.cpp` 在 M3 未修改；旧运行时循环与渲染绘制保持原样。真实运行时的影子并行对照与生产接入留到后续里程碑（M6/M7），M3 为纯 CPU 影子验证。
- **发布水位替身**：`PublicationStub` 是不依赖并发的 M3 测试替身（计划：M7 替换为真实 Lease）。`RenderScene` 的 generation/epoch/版本与序号规则由 T08 固定：过期版本/键、基数序号缺口、批末 NaN 变换与无效网格句柄整批拒绝且旧状态与摘要不变；`delete-recreate` 新代 `30/2` 无 ABA（旧查找 `none`）；新 epoch 全量恢复、旧 epoch 忽略（`stale-epoch` 不计 fault）；取消留 frameId 洞且复用 `publicationSeq=10` 由新帧 44 应用。
- **新旧对照口径**：T07 `new-packet` 以同一冻结包应用后的 RT 代理逐项对照期望值（world/mesh/material/version/mask/digest，`applyParts=sumok/p1ok..p5ok`）；T09 `idle-content-stable` 以逐帧重算对照（`computeMatch=yes`、`uniqueDigests=1`）；T08 以旧键/旧 epoch 查找不存在与摘要不变证明无别名。未在 `RuntimeFrameRunner` 内并行跑新旧两套列表。“旧路径计数为零”只表示该验证链路不走旧导出（`worldProjectionStage/Publish/Version`、`EditorDocument::fullExportCount`），不是禁用旧路径，生产默认仍是旧路径。
- **T09 统计口径**：`FrameSceneStats case=idle` 在 300 帧 idle 循环结束时打印（`frames=300 fullApplies=1 deltaApplies=299 emptyDeltas=299 creates=128 updates=0 removes=0`）；随后帧 301 叶 128 移动、帧 302 回滚由额外子断言 `idle-leaf-move` 覆盖（`appliedSeq=301/302`、`digestRestored=yes`），manifest `expectedFrames=302`。
- **额外固定子项**：T07 6 必需；T08 13 必需 + `recreate-stable`；T09 8 必需 + `idle-leaf-move`、`idle-no-archives` 并列观察。`scene_evidence.psm1` 对每必需子键恰一次且 `passed=yes`、主 `FrameCheck` 恰一条、stats 恒等 `frames=fullApplies+deltaApplies`、legacy 恰一条全 0；`test_scene_evidence.ps1` 36 个正/负用例。
- **scene 模式边界**：不设 GL 上下文、不产截图；`-Modes scene` 拒绝 `-Execution threaded`、`-Fixture editor`、`-BeltShadows` 等不适用组合（exit 2 且不建 run 目录），未实现的 T10 同样拒绝。`-Modes` 为手写字符串校验而非 `ValidateSet`。

## D10　M4 视角准备与实例准备的验收口径（2026-12-24）

- **接入形态：纯 CPU 影子验证，不改旧绘制路径**。M4 交付独立模块 `renderer/scene/InstancePreparation.*`、`renderer/scene/ViewPreparation.*` 与上传探针 `renderer/scene/InstanceUploadProbe.h`，由 `--verify-frame-pipeline=view` 在窗口/GL 前驱动；计划 M4 文件列表中的 `renderer/RenderQueue.cpp`、`renderer/VisibilityView.h`、`renderer/renderer.cpp` 未修改，真实绘制接管留到 M6。`SolarSystemScene` 的 belt 实例准备与上传已拆分（`prepareSolarBelt` 拆为 CPU 准备 + 显式上传，`beltRockMatrix` 改用 `instanceMatrixAt`），但旧路径仍走显式上传；T10/T11 的“上传尝试零”只针对 view 验证链路（`GL_RUNTIME::instanceUploadAttempts()` 在 `mesh/instancedMesh.h` 真实 VBO 上传路径计数）。
- **实例可见性口径**：`prepareInstances` 的 `compacted` 仅用于 `hasCamera && !castShadow` 的实例代理（球体视锥测试，幸存按稳定索引升序）；`castShadow` 或无相机时用 `fullStream` 全量（阴影候选不裁剪）。T11 `end-to-end-baseline` 的 `visibleInstances=3000` 是 4 个实例代理（1200+1200+0+1200 测试、900+1200+0+900 可见）合计，与 M0 belt-timing 的 `948/1200` 不是同一口径；948 仅作参照常量（`baseline-visible-instances-948`），不是 T11 通过条件。
- **视角列表与排序**：`opaqueIds`/`transparentIds` 分离；透明按相机空间 Z 升序排序（同深度 `{16,17}` 稳定）；`shadowCandidateIds` 只含 `!blend && castShadow` 且不受相机可见性影响；extras 来自 `blocks->opaqueExtraProxies`，空名拒绝且永不入阴影候选；无边界体保留并计 `unbounded`；instanced 代理代理级不裁剪；`projection==false` 移出颜色列表计 `notProjected`；`instanceBatches` 按 traversal 顺序、`timeSeconds=blocks->worldTimeSeconds`。负例：`view-not-found`/`invalid-camera`/`instance-source-missing`/`instance-source-malformed`。
- **上传计划**：`planInstanceUpload(prev,batch)` 给出 `clearFrom/clearCount/tailClear/explicitZero`；空批次显式传零（`explicitZero=yes`），缩小尾部清零，增长不清理。
- **证据口径**：T10 22 子断言、T11 24 子断言；`view_evidence.psm1` 校验必需子键恰一次、主 `FrameCheck` 恰一条、stats 恒等（`views`、`instanceBatches`、`visibleInstances`、`uploadAttempts=0`、`legacySyncViolations=0`）；`test_view_evidence.ps1` 45 项自测。Debug `f56-m4-view-dbg2`、Release `f56-m4-view-rel2`、干净全量轮 `lead-m5-full-release2`、M4 提交轮 `m4-commit-view-release`/`m4-commit-view-debug` 与提交前最终重建全量轮 `lead-m5-final-release` 均 `T10=Ok;T11=Ok`；M4 未改 `FramePacket`/`RenderScene`/`RuntimeFrameExtraction` 契约，VFX 输入仍为 `FramePacket` 不可变数据（M4 不扩展 VFX 视图）。详见 [M4 记录](../acceptance/m4-view-preparation.md)。

## D11　M5a RHI 命令校验与资源代际的验收口径（2026-12-24）

- **分两步交付**：M5 先落纯 CPU 校验/代际层与 T12/T13（M5a），再做 T14、真实所有者串行回放、GL 分批迁移与 M5 总提交；M5 行保持“进行中”，不因 T12/T13 通过而关闭。
- **纯 CPU 验证**：`--verify-frame-pipeline=rhi` 在窗口/GL 前分发，无 GL 上下文、无截图；`FrameRun`/`FrameConfig` 由 `RuntimeFramePipelineVerification::begin` 统一输出（`backend=OpenGL contextOwner=main fixture=solar` 为验证配置字段，不表示创建了 GL 上下文）。`rhi_evidence.psm1` 不要求 Stats/Legacy 行（RHI 输出只有 `FrameRhiSubcheck` 与 `FrameCheck`）。
- **T12 口径**：合法表 21 条命令（2 Pass、2 绘制、1 跳过、1 实例化、1 上传 64B、1 解析、1 合成、2 UI、1 捕获、1 呈现、1 常量）校验通过且纯/确定；合法 `beginSubmission` 页 0、完成点 1、租约 11；非法表覆盖未初始化读、待定版本、附件冲突/不匹配、过期句柄/版本、越界上传、切片、上传状态、索引/实例溢出、绘制绑定、Pass 规则/头、顶层规则、捕获源、Present 末位、缺深度跳过、UI 状态恢复、非法表零副作用、尾部无部分执行；所有拒绝 `pure=1,state=1` 且 `begin=<Code>@<index>` 定位首条非法命令。
- **T13 口径**：3 页上传页、每页 16 MiB；`upload-pages-busy` 第 4 页 `PageBusy` 且状态不变；`upload-page-capacity` 超 1 字节 `PageCapacityExceeded`；`upload-page-overflow` 区分 `PageCapacityExceeded`/`UploadOutOfBounds`/`InvalidArgument`；`uploading-version-blocked` 上传中版本不可写/不可用；`retire-delayed`/`retire-double-reclaim`/`generation-growth`/`old-resource-not-used`；`retire-full` 覆盖退役队列已满、第三上传页仍忙、最后引用在 GT 回收时退役通知不占新队列槽（`noReuse=1,blocked=1,reclaimed=1,reused=1,never=6,stuck=1,stuckReclaimed=1`）。
- **`RegistryView` 生命周期**：`view()` 按值返回的 `RegistryView` 改为持有 `std::shared_ptr<const std::vector<ResourceInfo>>`，`ResourceRegistry` 缓存共享快照（`viewStorage_`/`viewDigest_`/`viewValid_`，状态摘要变化时重建），使 `find()`/`findVersion()` 返回的指针在注册表下一次变更前有效；修复前 T13 在 MSVC Release 因临时 `RegistryView` 悬垂指针失败 5 子断言（g++ 侥幸通过），详见 05 M5-1。
- **证据口径**：T12 22 子断言、T13 10 子断言；`rhi_evidence.psm1` 校验必需子键恰一次、主 `FrameCheck` 恰一条、`FrameRun` 恰一条且 runId 匹配、`FrameConfig` 恰一条、stderr 0 字节；`test_rhi_evidence.ps1` 自测通过。`lead-m5a-rhi-release2`（Release）、`lead-m5a-rhi-debug`（Debug）、`lead-m5-full-release2` 与提交前最终重建全量轮 `lead-m5-final-release` 均 `T12=Ok;T13=Ok`（提交轮另复跑 `lead-m5a-commit-rhi-release2`/`lead-m5a-commit-rhi-debug2`）。T02 既有偶发差异未改阈值，按 06 要求记录并复跑确认（见 05 M5-3）。详见 [M5a 记录](../acceptance/m5a-rhi-validation.md)。

## D12　M5b 真实设备所有者、T14 与静态缓存退出的验收口径（2026-12-24）

- **M5 分三段交付**：M5a（纯 CPU 校验/代际层 + T12/T13，`8fd06b6`）→ M5b（本段：真实所有者 `GlExecutor` + T14 + 静态纹理缓存退出 + GL 清单）→ M5c（GL 分批迁移 B1–B4 + PBR/Golden 回归 + M5 总提交 `feat(rhi): 校验命令并集中 OpenGL 资源寿命`）。M5 行保持“进行中”，不因 T14 通过而关闭。
- **T14 运行形态**：`--verify-frame-pipeline=rhi --frame-rhi-case=T14` 在窗口/GL 前由 `RuntimeApplicationEntry.cpp` 分发到 `GL_RUNTIME::runFrameRhiOwnerVerification(runId)`；模块自建隐藏 GLFW 4.6 core 窗口（64×64）并加载 glad，做**真实 GL 调用**（非模拟器）。`rhi` 模式的 T12/T13 仍无 GL 上下文。证据：`rhi_evidence.psm1` 增加 `T14='rhi/owner'` 与 18 项按序必填子断言；`verify_frame_pipeline.ps1` 的 `rhi` 自动用例为 T12/T13/T14。
- **错线程与退出语义**：`GlExecutor` 的每个公共入口在做任何 GL/注册表/对象访问前检查调用线程与生命周期。错线程返回 `WrongThread`（`wrongThreadRejections++`、0 次 GL）；`shutdown()` 后返回 `OwnerShutdown`（`afterShutdownRejections++`、0 次 GL）；非 owner 线程上的析构不触 GL，只记 `destructorWrongThread`，对象留给仍存活的所有者删除（不跨线程删、不崩溃）。**`registryStats()` 在 owner 线程上、`shutdown()` 之后仍返回真实快照**（T14 `static-cache-exit` 断言 `regSame=1`），仅错线程调用返回默认构造并计数。
- **真实回放范围（M5b 边界）**：`GlExecutor` 在 owner 线程串行执行 query、create/newVersion/upload/retire、clear（临时 FBO）、readback、font atlas 上传、present（回调 + `glFinish`），以及 `execute` 的 BeginPass/EndPass/Upload/Capture/UiState/Present；`Bind*/Draw*/Resolve/Composite` 在 M5b 返回 `NotSupported`（真实绘制接管留 M6 的 GlFrameRenderer/UI 绘制）。`readback`/`Capture` 输出 RGBA8 **top-left origin 直通**（不翻转行；digest=FNV-1a64(pixels)），与上传字节同向。
- **失败回滚**：`execute` 执行中失败（注入 `injectFailureAfter(k)`、`NotSupported`、GL 错误或 completion 信号失败）→ 在失败命令处停止、不 signal completion、`DeviceIsolated`、`failedSubmissions++`，失败 `Result.value` 携带已启动的 Submission；`rollback()` 仅 owner 可调：`ResourceRegistry::abortSubmission` 释放租约与上传页、Uploading 版本回退为 PendingUpload（不置 Ready、逻辑时钟不动）、清隔离，之后可再次 `execute`（T14 `rollback-path` 复放 `replay=1`）；错线程 rollback 在触 GL 前被拒。`RegistryView` 共享快照与 T12/T13 口径不变。
- **释放顺序**：GL 对象按创建逆序删除；`shutdown()` 删除全部仍存活对象并释放执行器自身 GL 对象；`releaseOrderViolations` 须为 0（T14 `release-order` `retired=7/7,reverse=1,backFront=1,violations=0`）。
- **静态缓存退出**：`framework::Texture` 的 `mTextureCache` 是唯一会把 GL 资源拖到 `glfwTerminate()` 之后的静态缓存；`Application::destroy()` 在 `glfwTerminate()` 前调用 `Texture::releaseCache()`，`~Texture()` 增加 `glfwGetCurrentContext()!=nullptr` 守卫，退出期静态析构不再触碰已终止上下文。`PointLightShadow` 共享深度纹理退出顺序、`PerObjectUniformBuffer` 静态 UBO 泄漏记入清单残余风险，B2/B3 处理。
- **GL 清单口径**：`tools/gl_inventory/gl_inventory_scan.ps1` 剥离注释/字符串后状态机计数（排除 `third_party/`、`renderer/rhi/`、`audit/`、产物目录；宏内按文本行计一次；头文件内调用归该文件）；当前 996 调用/51 文件/131 函数/0 未分类；B1 266（5 文件：geometry 104、texture 88、framebuffer 38+1、shader 35）、B2 197（11）、B3 354（20）、B4 35 产线+144 验证；`OldTestCode.cpp` 整文件块注释无有效调用，建议 B4 删编译。清单冻结副本 `acceptance/m5b-gl-inventory.md`，每批迁移后由对应批更新标注“已审/仅同步/误报”。
- **证据口径**：T14 18 子断言（必需子键全 present、无重复、全 yes、`FrameCheck` 恰一条、`FrameRun`/`FrameConfig` 各恰一条、stderr 0 字节）；`lead-m5b-rhi-release`（Release `A7DD108D…`）、`lead-m5b-rhi-debug`（Debug `8A17DBEF…`）、`lead-m5b-full-release`（Release 全量 T01–T14 全 Ok）为准；`test_rhi_commands` 902 checks、`-EvidenceOnly` 通过。开发期 g++/cl harness 与旧二进制 `f56-m5b-*` 只作核对参考，不作交付证据。详见 [M5b 记录](../acceptance/m5b-gl-owner.md)。

## D13　M5c GL 调用逐点归属与 threaded 放行口径（2026-12-24）

- **本轮性质**：M5c 是归属审计与迁移前回归基线，不改引擎/GL 源码；B1–B4 代码迁移仍未开始，M5 不关闭。处置表由 `tools/gl_inventory/gl_disposition.ps1` 从 996 行 `gl_calls_raw.csv` 生成 `tools/gl_inventory/gl_disposition.csv`（996 行，`File,Line,Fn,Category,Batch,Disposition,Owner,Reason`），汇总 `gl_disposition_summary.md`。详见 [M5c 记录](../acceptance/m5c-gl-triage.md)。
- **三标签**：`audited`（已审，位于唯一设备所有者路径，可在 threaded 目标形态被外部线程请求、由 owner 线程执行）；`sync-only`（仅同步，只允许主线程同步路径，threaded 禁止，待迁移后重审改标）；`false-positive`（扫描误报，已剔除）。结果：**996 = audited 12 + sync-only 984 + false-positive 0**，无遗漏、无未分类（脚本断言 total=996）。
- **归属口径**：`audited 12` 全部为 `application/RuntimeRhiOwnerVerification.cpp` 的 T14 自建隔离上下文窗口（owner=`device-owner`）；`sync-only 984` = legacy-renderer 817（B1 266 / B2 197 / B3 354）+ verification 130（`RuntimeVfxRenderVerification` 78、`RuntimeSceneGeometrySourceVerification` 31、`RuntimeNoOpRendererBackend` 7、`RuntimeVfxPerfVerification` 6、`RuntimeVerificationCapture` 6、`RuntimeSolarSystemVerification` 2）+ platform-main 37（`Application.cpp` 24、`RuntimeEditorLifecycle` 5、`RuntimeGraphicsLifecycle` 2、`LegacyExperimentRunner` 2、`GL_ERROR_FIND` 1、`RuntimeViewport` 1、`RuntimeEditorPanelCoordinator` 1、`RuntimeGuiHost` 1）。`glfw*` 保留为平台主线程仅同步，不列为误报；逐点依据记于 CSV `Reason` 列。
- **threaded 闸门与放行前置**：当前 `--render-execution=` 仅接受 `single`（`RuntimeFramePipelineVerification.cpp:151-155`）；实测 `--render-execution=threaded` exit=2、stderr `Only single execution is currently supported`。故 984 处仅同步调用不可能进入 threaded；“未归属调用不得进入 threaded”以闸门 + 归属表双保证。M8 放行 threaded 前必须完成 B1–B3 与 B4 生产路径迁移、把对应条目改标已审（或删除旧调用），并使生产源码直接 GL 调用归零（仅余 `renderer/rhi/gl/GlExecutor.cpp` 与 T14 自建上下文白名单）；每批迁移后重跑回归。
- **迁移形态**：沿用 C05/D12——按 Pass/批次把执行收归唯一所有者（Pass 内部可复用现有 Binder，但必须在 owner 线程执行），不是把每条 `gl*` 机械改写成命令；B4 的验证 readback/capture 随 M6 迁移。
- **回归基线（本轮，Release+Debug，`-SkipBuild`，源码未改、exe 同 M5b 提交轮）**：PBR 34/34 模式 `Result: passed`；Scene 44 次运行/配置 `Scene verification: passed`（36 模式 + 8 次严格重开）；VFX 5 模式×2 `PASSED`（104/104）；PBR Golden 3 模式×2 passed、两配置 SHA 一致（`import bd56359a0ae1`、`texture-set be7a22e8e875`、`deferred-texture-set 7d6f486c61d2`）；全量帧验证 Release `lead-m5c-frame-release` T01–T14 全 Ok（T02 `captureDiffPixels=1305`、`captureDiffBBox=[8,6,84,22]`、`captureBadgeOnly=true`、`determinism=identical-except-badge`）。证据目录 `audit\run\m5c\`；Golden 报告一律写 `audit\run\m5c\mt-golden-<cfg>.md`，不写 `docs\pbr_golden_verification_report.md`。

## D14　M5d GL 所有者闸门与迁移形态（2026-12-24）

- **背景**：M5c 逐点归属（D13）明确 984 处 `sync-only` 生产 GL 调用仍分布在 legacy-renderer 各 Pass 内部，逐条改写为 `Commands`/`GlExecutor` 命令远超单轮容量；但 M8 放行 threaded 前必须保证非 owner 线程调用不可能触达驱动。M5d 采用**先立闸门、再迁命令**的过渡形态，使“错线程在进入 GL 前拒绝”对既有生产 GL 入口立即成立。
- **闸门机制**：`renderer/rhi/gl/GlOwnerGate.h` 由 MSBuild `ForcedIncludeFiles` 强制包含进生产 TU（`third_party\src\glad.c` 显式豁免），把 106 个 `gl*` 入口（105 带参 + 零参 `glGetError`）宏化为 `GL_RHI::GateInvoke<glad 原型>::call(...)`：先 `glOnOwnerThread()`（已 `bindGlOwnerThread()` 且当前线程==owner 线程），否则记 `rejected`/`lastRejected` 并返回安全失败值、**不转发 glad**；通过则转调 `glad_gl*`。单 owner 首绑（CAS），不可改绑。glad 仅出现在 `glad.h`、`GlOwnerGate.h`（106 处转发）、`glad.c`（约 561 处）。
- **迁移口径修订（替代 D13“生产源码直接 GL 调用归零”的表述）**：B1 266 / B2 197 / B3 354 与 T14 12 重审为 `audited`/`device-owner`——它们不是“已改写为命令”，而是“已受单所有者闸门约束的 GL 入口”；B4 其余 167（verification 130 + platform-main 37）保持 `sync-only`。结果 **audited 829 / sync-only 167 / false-positive 0**（`tools/gl_inventory/gl_disposition.ps1` 加 `-M5d` 开关；原 M5c CSV 备份 `audit\run\m5d\gl_disposition_m5c_before.*`）。`GlExecutor` 仍只覆盖 T14 的真实执行子集（Bind/Draw/Resolve/Composite 仍 `NotSupported`），B1–B3 的 `Commands`/生命周期迁移留待后续；M8 放行 threaded 前须把 legacy 渲染路径纳入 owner 线程调度或继续迁移。
- **边界**：闸门只保证“非 owner 线程触达 GL 前被拒”，不把 `sync-only` 的仅同步调用变成可跨线程请求；未包含 glad 的 T14 内部自建上下文/表不在宏覆盖范围（T14 自身用 `gladLoad` 后走 glad 直调并自有上下文与线程断言）。
- **验证（M5d，Release `0FB75687…` 13:38:16 / Debug `71DB…` 13:53:26）**：T14 加 `owner-gate`（19 子断言）；`lead-m5d-rhi-release`/`lead-m5d-rhi-debug` `T12=Ok;T13=Ok;T14=Ok`；全量 Release `lead-m5d-frame-release` T01–T14 全 Ok；`-EvidenceOnly` 通过；threaded 闸门 exit=2；回归 PBR 34/34×2、Scene 44 次/配置×2、VFX 104/104×2、Golden 3 模式×2 且 SHA 一致（`bd56359a0ae1`/`be7a22e8e875`/`7d6f486c61d2`）；证据 `audit\run\m5d\`。详见 [M5d 记录](../acceptance/m5d-gl-owner-gate.md)。

## D15　M6 同步回放、UI 冻结与帧尾交换（2026-12-24）

- **背景**：02 第 6 节要求捕获读回先于交换、失败不补拍、只捕获不推进交付；09 要求 UI 在 GT 冻结、RT 用自己拥有的 GL 状态绘制且错线程在进入 ImGui/GL 前拒绝。M5d 前 UI 与捕获仍借用旧同步路径（`RuntimeVerificationCapture.cpp` 读完不校验最终流状态、末帧捕获与 swap 次序未区分；ImGui 绘制直接在当前 GL 上下文里做，跨线程共享 ImGui 上下文不可行）。
- **同步形态（M6 交付）**：新增纯 CPU 的 `application/RuntimeUiPacket.h/.cpp`（`freezeUi` 深拷贝 ImGui 绘制列表为 `UiPacket`：顶点/索引/命令/裁剪/纹理引用；字体图集仅在摘要变化时随包携带；不支持的回调/多视口/未知纹理/畸形输入在分配前拒绝）与 `renderer/rhi/gl/GlUiDraw.h/.cpp`（自有 GL 程序/VBO/IBO、最多 4 张字体纹理按摘要 LRU、裁剪与全部触及 GL 状态的保存/恢复、每个 GL 入口经 `GlOwnerGate`、错线程在 ImGui/GL 前拒绝）。`RuntimeGuiHost` 拆为 `freezeFrame`（无 GL）/`drawFrozen`（仅 GL），`renderFrame` 保留为同线程便捷入口（同步旧路径）；`Application::destroy` 在 `Texture::releaseCache()`/`glfwTerminate()` 之前 `RuntimeGuiHost::shutdown()`。证据：T22 30 子断言（`freeze-*`、`validate-rejects-malformed`、字体上传/重用/LRU、状态恢复、错线程、`render-frame-sync` 等），14 张捕获图。
- **捕获与帧尾交换**：`RuntimeVerificationStopPolicy` 选择捕获目标（`captureFirstFrame` 首帧 + `captureFrame` 末帧；`recordCaptureAttempt` 失败不置已写，后续帧不补拍；`shouldStopAfterFrames` 以末帧计数截止）；`RuntimeVerificationCapture::writePpm` 校验 header/行长/`flush`/`close`/最终大小，`captureDefaultFramebuffer` 读回前清残留 `glGetError`、读回后检查并返回 `gl-error`；“只捕获成功不推进交付”在 T24 用策略替身验证（真票据链在 M7/M8）。`RuntimeFrameLifecycle` 的 baseline 分支：`shouldContinue` 只 poll 不 swap；帧内顺序 `…→Capture→Swap→onSwapSpan/onSwap`，末帧捕获后紧接交换，`shouldStopAfterFrames` 后 `finish`；`RuntimeFramePipelineVerification` 以 `firstCaptureExpected` 区分是否要求首帧捕获（baseline、trace+CPU 要求；trace+GPU 不要求）。`solar` 夹具走 legacy `--verify-solar-system-belt-timing`，`captureFirstFrame` 在 legacy 分支之后统一设置。
- **形态边界（并入 M8 的部分）**：M6 不拆线程、不开放 threaded（仍 exit=2）；UI 平台半（ImGui NewFrame/Render/GLFW）与所有者半仍同线程（`renderFrame`），`freezeFrame`/`drawFrozen` 为 M8 独立 RT 准备的接口。计划里“拆平台与设备初始化、接通两级渲染计划和设备执行器”未在 M6 落成独立文件（`RuntimeFramePipeline.cpp`/`RuntimeFramePasses.cpp`/`RuntimeRendererFrameBridgeAdapter.cpp` 未落盘）；场景渲染继续由旧后端同步执行（经 `GlOwnerGate`），真正的设备执行器调度与平台/设备线程拆分随 M8 落地。T24 只提前执行 `write-fail` 子例，完整 T24 自动化与人工签收留 M10；`-Cases T24` 被驱动明确拒绝。
- **验证（M6，Release `87AE423E…` 18:02:07 / Debug `E85CCD50…` 18:06:57）**：`lead-m6-final-release`/`lead-m6-final-debug` `T01=Ok;T02=Ok;T03=Ok;T22=Ok`；T24/write-fail 两配置 4/4；全量 Release `lead-m6-regress-release` T01–T14、T22 全 Ok；`-EvidenceOnly` 通过；回归 PBR 34/34×2、Scene 44 次/配置×2、VFX 104/104×2、Golden 3 模式×2 且两配置 SHA 一致（`bd56359a0ae1`/`be7a22e8e875`/`7d6f486c61d2`）；T01 末帧捕获哈希 `1C1C9F28…` 与 M5d 基线一致、T02 trace-on/off 回放逐字节一致；证据 `audit\run\m6\`、`audit\run\frame\lead-m6-*`。详见 [M6 记录](../acceptance/m6-sync-ui-capture.md)。

## D16　M7 两槽有界交接、票据预约与可取消消费（2026-12-24）

- **接入形态（纯 CPU，无 GL/窗口）**：新增 `engine/frame/FrameExchange.h/.cpp`（`GL_FRAME`，434/810 行）实现 C04/C09 的有界队列；`application/FrameTestExecutor.h/.cpp`（30/1289 行）为无设备假执行器（不初始化 GLFW/GL、不建窗口、不加载 GL），`--verify-frame-pipeline=queue --frame-queue-case=T15|T16` 在窗口/GL 前分发。`FramePacket` 改为仅移动（删除拷贝、保留 `noexcept` 移动，新增 `cloneFramePacket`）。真实 RT 线程、GL 命令执行、窗口与关闭仍属 M8；`--render-execution=threaded` 仍 exit=2。
- **槽位与票据**：2 槽，每槽 Free→Building→Ready→Executing→Completed→Free；GT 最多一个 Building。领取即固定票据（frameId/sceneEpoch/surfaceEpoch）并**预留** `publicationSeq`；`abandon` 或失败 `publish` 回滚最后一个未发布预约；`beginSceneEpoch`/`beginSurfaceEpoch` 释放旧代 Building 槽、把旧 Ready 票据以 `Cancelled` 终态作废，之后旧租约 `publish` 得 `StaleEpoch`；`publicationSeq` 换代时从 `firstPublicationSeq` 重开，`frameId` 永不复用；旧 `slotVersion`/旧票为 `StaleLease`，不释放新槽。
- **等待、停止、控制与异常**：单互斥量 + `condition_variable_any` 带 `stop_token` 谓词等待；唤醒顺序“致命错误 → 停止/取消 → 可执行工作 → 超时”；`requestStop` 锁内置 `Closing`，锁外 `notify_all` + 请求停止源。控制通道独立定容（3），满为 `ControlFull`，停止后新控制 `Closing` 但已入队 3 条可排空。消费者异常 → 当前帧 `Failed`（`consumer-exception`）、余票 `Cancelled`、`acquire` → `Closing`、`join` 正常。Single 在调用线程解锁后内联同一消费者；Threaded 用 `std::jthread`；两者对同一序列的接受集合/终态/FIFO 一致（T16 `modes=2`、`digestDeterministic=yes`）。
- **交付口径**：回执一次性收取（`pollReceipt`/`drainThrough`，同一路径）；`drainThrough` 只接受本运行期已接受票据（允许当前未收或上次已收；归档/从未接受/未知/错票 `Invalid`）；`lastDelivered` 仅 `Swapped` 推进（T16 `lastDelivered=Swapped-only`，假后端模拟，不代表真实显示）。
- **驱动与证据**：`tools\verify_frame_pipeline.ps1`（1221 行）加 `-Modes queue`（T15/T16 整例）、`$knownSubcases`（T15 六子断言、T16 两子断言）与 `Invoke-QueueCase`；`tools\queue_evidence.psm1`（393 行）校验必需子断言恰一次且全 yes、stats 恒等、主 FrameCheck 恰一条、stderr 为空、无杂项输出；`-EvidenceOnly` 追加 `test_queue_evidence.ps1`（166 checks）。
- **验证（M7，Release `55EC34DF…` 20:22:34 / Debug `4DAC0F94…` 20:26:07）**：`m7-queue-release-2`/`m7-queue-debug-1` 均 `T15=Ok;T16=Ok`（`T15/queue/capacity` 6 子断言、`T16/queue/ordering` 2 子断言）；全量 Release `lead-m7-regress-release` T01–T16、T22 全 Ok；`lead-m7-evidence-only` 通过；T24/write-fail 复核通过；单测 `test_frame_exchange` 1032 checks（g++ 与 MSVC 两路径）、`test_queue_evidence` 166 checks、`test_view_preparation` 667 checks；回归 PBR/Scene/VFX/Golden 双配置全绿。**M7 关闭**，提交 `ca73e21`；见 [M7 记录](../acceptance/m7-bounded-exchange.md)。

## D17　M8 独立 RT 线程设备会话、Resize 控制与逆序关闭（2026-12-24）

- **接入形态**：新增 `application/RuntimeFrameExecution.h/.cpp`（269/964 行）把 `FrameExchange` 接到真实 GL；专用 harness `application/RuntimeRuntimeLifecycleVerification.h/.cpp`（43/1462 行，T17）与 `application/RuntimeRuntimeSurfaceVerification.h/.cpp`（31/1417 行，T21）在 GT 建 hidden GLFW 4.6 core 窗口并驱动它。命令为 `--verify-frame-pipeline=runtime --frame-runtime-case=T17|T21 --render-execution=single|threaded`（窗口/GL 前分发）。`--render-execution=threaded` 仅 `runtime` 模式接受，其它模式 exit=2 `Only single execution is currently supported`；`both` 归 M9；生产 `Application`/`RuntimeFrameRunner` 与编辑器主循环仍 single。
- **RT 设备会话**：Threaded 下 GT 在启动前解绑 owner（若持有）并 `glfwMakeContextCurrent(nullptr)`；RT 的 `threadStart` 做 `glfwMakeContextCurrent(window)` → `gladLoadGLLoader` → `bindGlOwnerThread()` → 设备初始化（FBO+RGBA8 纹理）→ 内容预备 → 记 `handshakeReadySerial`；`threadExit` 逆序释放 GL 资源 → `glfwMakeContextCurrent(nullptr)` → `unbindGlOwnerThread()`；`finishObservations()` 在 join 后记录 `contextBoundAfterJoin`/`ownerBoundAfterJoin`/`gateAllowedAfterJoin`/`glCallsAfterUnbind`。Single 在 GT 内联同一初始化/释放序列作对照。
- **owner 闸门移交**：`GlOwnerGate` 增 `unbindGlOwnerThread()`（仅当前 owner 线程可解绑）；生成器 `tools/gl_inventory/gen_gl_owner_gate.py` 的 HEADER 同步声明、扫描前排除 8 个 gate helper 名（`GlUiDraw.cpp` 调用 `glOwnerThreadBound`/`glOnOwnerThread` 会被误报缺失 glad 定义），重生成后 wrappers=106 不变、353 行。原“首绑后拒异线程”语义不变。
- **帧消费**：消费者先排空 Resize 控制再按最新尺寸绘制；状态色 clear（`v=blocks->timeTick` → R/G/B 低 24 位）→ 若 `blocks->capturePath` 非空 `glReadPixels` RGBA→top-down→`RuntimeVerificationCapture::writePpm(..., announce=false)`（失败只累加 `captureFailures`/`lastCaptureError`，不改 swap）→ `glfwSwapBuffers` → `ConsumerResult{Swapped, statusOk=true, swapReturnedAtNs}`；`single` 内联、`threaded` 在 RT 线程执行同一 `consume`。状态：`full` 接管；`delta` 仅接受 `timeTick==applied` 或 `applied+1`；缺口回执 `Failed`/`needs-resync:state-gap`（`resyncRequests++`、`applied` 不变、exchange 不致命）；`beginSceneEpoch(2)` 后 full 状态恢复（`applied=120`）。
- **控制与挂起**：`ControlMessage::Kind::Resize=4`（`id`=请求的 `surfaceEpoch`、`detail`="<w>x<h>"`；runtime `controlCapacity=8`）；零尺寸 → 释放当前 target、`suspended`、`zeroSizeRequests++`、`error=zero-size-surface`，回执 `SkippedSurface`；分配失败（GL 失败或 `failAllocationAtResizeRequest` 命中第 N 个非零请求）→ 保留旧 target、`suspended`、`allocationFailures++`、`error=target-allocation-failed`，后续帧 `SkippedSurface`（`suspendedReceipts++`）直到非零可分配请求；成功 → 新 FBO+RGBA8 纹理替换、`surface.epoch=control.id`。
- **失败与关闭**：`failDeviceStart` → Threaded `start=true`、`waitReady=false`、`error=device-start-failed`、`failed()=true`、`shutdown()` 仍逆序收尾（`serial=0/2/3/4/5`、`gl=0/0/0`、`ctx=0011`、`own=000`）；`failPrepareContent` → 已建资源在 `releaseDevice` 释放并解绑（`gl=3/2/0`、`ctx=1111`、`own=110`、`gate=5/5/0`）；`failExecutionAtFrameId` → 消费者抛 `runtime_error("injected-execution-failure")` → `FrameExchange` 当前 `Failed`（`failureDetail_` 回退 `slot.receipt.status`，得到 `consumer-exception: injected-execution-failure`）、余票 `Cancelled`、`Closing`；`shutdown()` 幂等：Threaded `requestStop→join`，Single 内联 stop+release；`full-queue-close` Threaded 时当前帧完成、排队票按 FIFO 取消（`swapped=18,cancelled=22`）。
- **证据与驱动**：`tools/runtime_evidence.psm1`（462 行）校验 `FrameRun`/`FrameConfig`/`FrameRuntimeSubcheck`/`FrameRuntimeStats`/`FrameCheck` 及观测 token（`requested==effective==-Execution`、`contextOwner=single→main / threaded→render-thread`）；`tools/test_runtime_evidence.ps1`（420 行、245 checks）；驱动 `toolserify_frame_pipeline.ps1`（1313 行）加 `-Modes runtime`、`-Execution single|threaded`（仅 runtime）、`-Subcases T17/<子断言>`/`T21/<子断言>`、`Invoke-RuntimeCase`（manifest 含 `execution`/`subcases`/`stats`/`captures`=T21 的 23 张 `out/rt-t21-*.ppm`）；`-EvidenceOnly` 追加 `test_runtime_evidence.ps1`。
- **验证（M8，Release `5C4F10D2…` 23:01:24 / Debug `B6C064C9…` 23:15:56）**：`lead-m8-runtime-{single,threaded}-v2`（Release）与 `…-v2-debug`（Debug）均 `T17=Ok;T21=Ok`（T17 7/7、T21 4/4）；全量 Release `lead-m8-regress-release` T01–T16、T22 全 Ok；`-EvidenceOnly` 双配置通过；T24/write-fail 两配置通过；单测 `test_frame_exchange` 1032 checks、`test_runtime_evidence` 245 checks；回归 PBR 34/34×2、Scene、VFX 104/104×2、Golden 3×2 通过。**M8 关闭**，提交 `9962337`；见 [M8 记录](../acceptance/m8-runtime-thread.md)。

## D18　编辑器手势票据、冻结候选与跨线程场景事务（2026-12-25）

- **M9 形态**：不改旧 `EditorPicking` 现场拾取接口（供旧路径），新增冻结值路径：`tools/editor/FrozenPick.h`（`FrozenPickCandidate/FrozenPickSet/FrozenPickHit/FrozenPickResult`，仅值、无 `shared_ptr`/指针）+ `EditorPicking` 的 `collectFrozenPickCandidates(scene, frame, hostOrder)`（宿主 DFS 先序 0 基）、`pickNearestFrozen`、`pickBoxFrozen`、`resolveFrozenKeysLive(pickSet, scene, generation, liveCandidates)`；`EditorInputRouter` 在按下时对 `PickFrame` 做手势快照并分配 `gestureId`，所有后续事件带同一票据；`takePendingEvents()`；`invalidatePickFrame()` 只取消 PendingClick/BoxDrag 并经 `queueCancelledEvent` 排同一 `Cancelled` 事件。
- **票据与旧代**：`PickFrame` 增 `sceneEpoch`/`surfaceEpoch`/`publicationSeq`/`stateRevision`/`operationSerial`；`EditorPointerEvent` 增 `gestureId` + 同 5 字段；`RuntimeDisplayHistory` 保存每次交付的不可变记录（票据 + `documentGeneration`/`projectionVersion`/矩阵/`contentKey`/冻结候选引用），旧代/旧 projection 记录只返回 `Stale`/`Invalid` 且不清选择；`resolveFrozenKeysLive` 在当前代回查当前对象，细分 `degraded`（弱身份）/`old-generation`/`missing`。
- **错误与拒绝口径**：`pickNearestFrozen`/`pickBoxFrozen` 的 `Invalid` 优先于 `Miss`（`invalidCandidates>0` 且无命中 → `Invalid "no-valid-candidates"`；框选任一候选奇异/非法 bounds → 整批 `Invalid`）；无交付帧（`pin_NoDeliveredFrame`）不启动手势、不产生点击；普通空点清选择、Ctrl 空点保留、过期记录拒绝保留。
- **事务与预览**：`RuntimeSceneHandoff` 实现预备失败保留旧文档/不推进代次；预备期编辑识别为陈旧候选但提交以最新 stamp 重验（`staleRejects`）；重复提交拒绝；旧代迟到回执拒绝且 `ownersLive=1`；后置回调异常 → `CommittedWithWarning` + 拾取隔离、下次干净提交清除；`post-swap`/`first-swap-gate` 首包按最终世界冻结、投影失败保留新代、无二次 commit；预览期正式时钟冻结、F5 取消保留预览/确认结束预览、`switch-100` 旧代预览帧全部拒绝，Undo/Redo 与 `stateRevision`/`savedTick` 一致。
- **线程与验证**：T18 在真实 `FrameExchange` single/threaded 两种形态下通过；T19/T20 20 轮确定性场景在 single/threaded 同值；驱动 `-Modes editor`（T18/T19/T20），`-Execution threaded` 仅对 `runtime`/`editor` 开放（`both` 仍 exit=2）；`tools/editor_evidence.psm1` 校验 `FrameEditorSubcheck`/`FrameEditorStats`/`FrameCheck`。**M9 只交付协议/harness，不切生产 `Application`/`RuntimeEditorLifecycle` 主循环与壳拆分（并入 M10/D19）**；提交 2530731。
- **死锁修复**：`FrameExchange` 消费者等待从 `cv_.wait(lock, token, pred)`（libstdc++ `stop_callback` 与 `stop_source::request_stop` 互等）改为普通谓词 `fatal_ || closing_ || token.stop_requested() || firstReadyIndexLocked_() != kNoSlot`；所有 stop 路径锁内置 `closing_`/`fatal_` 再 `notify_all`（M9-1）。

## D19　双线程独立验收、未测项与保持 single 默认的晋级结论（2026-12-25）

- **分档口径**：自动正确性、T23 性能/耐久、T24 人工清单分栏；T01–T22 全量自动通过（Release/Debug 各 32 manifest、`-Execution both`）与 T24/write-fail 自动子例通过不代签 T23 或 T24 人工。**T23 未测 → 性能晋级门不通过（NotPromoted）**；按 05 性能晋级门第 6 条「指标未覆盖或未达标则保持 single 默认，threaded 只作实验」，默认执行方式维持 `single`，不合并原分支、不改默认、不启动第三线程，这些属后续独立变更。
- **`-Execution both` 语义**：仅 `runtime`/`editor` case 在 single 与 threaded 各执行一次（结果标签 `T17/single`、`T17/threaded` 等），其余模式只跑 single；显式 `-Execution threaded` 对非 runtime/editor 仍 exit=2；T22 为 single 语义。
- **比较器口径**：`tools/compare_frame_runs.ps1` 消费 `frame-paired-acceptance/v1` bundle，输出 `Promoted`/`NotPromoted`/`Invalid`（exit 0/1/2）；负样本自测用确定性合成 bundle（61 用例/121 checks），不得当作 T23 证据；默认容忍证据文件缺失，真实采集须 `-RequireFiles`。
- **独立重建与二进制差异**：清空 `x64\Release`、`x64\Debug` 后重建 exit 0（Release 988 s、17,190,912 B、SHA-256 `2D3C10CC…`；Debug 967 s、40,153,600 B、`7F277D73…`），与 M9 构建大小相同而散列不同，源于 MSVC PE 时间戳/PDB GUID；报告记录本轮重建散列，不宣称二进制可复现。
- **回退演练**：`7c53f42` 独立 worktree 干净重建 Release（exe `54A0AA38…`）；single 子集 T01/T15/T16/T17/T21 全 Ok、T17 threaded 7/7 Ok；不切主工作树，worktree 已清理；回退方式为 worktree 或 `git checkout 7c53f42` 后重建，默认 single 即不传 `--render-execution=threaded`。
- **生产主循环不变**：`Application`/`RuntimeFrameRunner`/`RuntimeEditorLifecycle` 仍走 single；`RuntimeFrameExecution`/`RuntimeSceneHandoff` 等 threaded 路径只经验证 harness（`-Execution threaded|both`）驱动；窗口、显示延迟与 VSync/VRR 未测。

## 资料定位

- 用户提供的《一帧的生命周期》图解版，第 04 章代理、第 05 章背压、第 07 章测量、第 08–10 章时间与插值。[原讲解入口](https://dev.epicgames.com/community/learning/tutorials/DEwL/unreal-engine-a-frame-s-life-frame-timing-synchronization-and-latency-in-ue)
- [Epic 的线程渲染说明](https://dev.epicgames.com/documentation/en-us/unreal-engine/threaded-rendering-in-unreal-engine)与[并行渲染说明](https://dev.epicgames.com/documentation/en-us/unreal-engine/parallel-rendering-overview-for-unreal-engine)用于核对代理和独立 RHI 线程开关。
- [GLFW 主线程限制](https://www.glfw.org/docs/latest/intro_guide.html#thread_safety)和[上下文归属](https://www.glfw.org/docs/latest/context_guide.html#context_current)约束窗口、事件和交接。
- [PresentMon 指标定义](https://github.com/GameTechDev/PresentMon/blob/main/README-ConsoleApplication.md)与[OpenGL 观测限制](https://github.com/GameTechDev/PresentMon#analyzing-opengl-and-vulkan-applications)用于区分提交间隔与显示间隔。
