# M8 记录 · 独立 RT 线程、设备握手与有界关闭（2026-12-24）

> 仓库 `C:\Code\CodeOfC++\OpenGL_test\text2-refactor`，分支 `codex/multithread-render`；文档工作副本 `C:\Users\asus\Desktop\works\Render\multithread-render`（同步到仓库 `docs/multithread-render/`）。基线 `HEAD = ca1e519 docs(frame): 回填 M7 提交号`（M7 关闭）。本阶段提交 `9962337`（`feat(frame): 支持独立渲染线程与安全关闭`）。
>
> 关联：[M7 记录](m7-bounded-exchange.md)、[D17](../docs/04-decisions.md)、[M8 问题记录](../docs/05-issues.md)、[T17/T21 矩阵](../docs/06-verification.md)、[C04/C06/C09](../docs/07-interface-contracts.md)、[计划 M8](../docs/03-plan-and-progress.md)、[09 F 关闭协议](../docs/09-editor-and-lifetime.md)。

## 运行身份

| 项 | 值 |
|---|---|
| 仓库 HEAD（提交前） | `ca1e519`；M8 改动：12 个修改文件 + 8 个新增文件（`git diff --numstat -- . ':!docs'` 合计 +354/−42）；`?? project.ini` 不入库 |
| Release 可执行 | `x64\Release\text2.exe`，SHA-256 `5C4F10D2202E7387002E3F276F5EA607E6FE07ECC2D763C4D554EE1259E4BE69`，16916992 B，2026-12-24 23:01:24 重建 |
| Debug 可执行 | `x64\Debug\text2.exe`，SHA-256 `B6C064C990723098E2735CEF70C8003E6C33BE60DFC33A42AD800D45EC0EC6DA`，39598592 B，2026-12-24 23:15:56 重建 |
| 驱动 | `tools\verify_frame_pipeline.ps1` 1313 行：`-Modes runtime`（T17/T21）、`-Execution single\|threaded`（threaded 仅 runtime）、`-Subcases T17/<子断言>`、`T21/<子断言>`；`-EvidenceOnly` 追加 `test_runtime_evidence.ps1` |
| 证据校验 | `tools\runtime_evidence.psm1` 462 行；`tools\test_runtime_evidence.ps1` 420 行，245 checks 全过（`audit\run\m8\test_runtime_evidence.log`） |
| 机器 / GL | LAPTOP-VGABM6H2，Windows，1280×720；OpenGL 4.6 core（hidden GLFW 窗口，GT 创建） |
| 证据根 | `audit\run\frame\lead-m8-runtime-{single,threaded}-v2\`、`…-v2-debug\`、`audit\run\frame\lead-m8-regress-release\`、`audit\run\frame\lead-m8-t24-{release,debug}\`；日志 `audit\run\m8\*.log`；回归汇总 `audit\run\m8\regression_summary.txt` |

## 关联 T 号

- **T17 `runtime/lifecycle`**（7 子断言）：`unbound`、`device-start-failure`、`content-prepare-failure`、`empty-queue-close`、`full-queue-close`、`execution-failure`、`shutdown-handshake`；`-Execution single|threaded`。
- **T21 `runtime/resize`**（4 子断言）：`resize-rounds`、`allocation-failure`、`lost-surface`、`capture-chain`；`-Execution single|threaded`。
- 复核覆盖：T01–T16、T22（全量 Release `lead-m8-regress-release`）；T24/write-fail（Release/Debug `lead-m8-t24-*`）；证据自测与旧路径回归（PBR、Scene、VFX、Golden）双配置。

## 0. 结论摘要

1. **真实 RT 线程落地**：`application/RuntimeFrameExecution.h/.cpp`（269/964 行）把 `FrameExchange`（M7）接到真实 GL：`single` 在 GT 内联、`threaded` 在独立 RT 线程消费；RT 的 `threadStart` 顺序 `glfwMakeContextCurrent → gladLoadGLLoader → bindGlOwnerThread → 设备/内容准备 → Ready`，`threadExit` 逆序 `释放 GL 资源 → glfwMakeContextCurrent(nullptr) → unbindGlOwnerThread`。GT 在 `join` 后复核 `contextBoundAfterJoin=false`、`ownerBoundAfterJoin=false`、`gateAllowedAfterJoin` 不变、`glCallsAfterUnbind=0`（T17 全部 20 次迭代成立）。
2. **设备握手与失败启动**：`device-start-failure`（`failDeviceStart`）：Threaded `start=true`、`waitReady=false`、`error=device-start-failed`、`failed()=true`；`shutdown()` 仍完成逆序收尾（`serial=0/2/3/4/5`、`gl=0/0/0`、`ctx=0011`、`own=000`），无 GL 调用、无挂起。`content-prepare-failure`：`serial=0/2/3/4/5`、`gl=3/2/0`、`ctx=1111`、`own=110`、`gate=5/5/0`，启动后已做的 GL 资源在关闭时全部释放并解绑。Single 对应场景 `start=false` 且同样走逆序清理（`exchangeFailedFlag=0`、`detailMatch=0` 为 Single 可预期差异）。
3. **关闭**：`shutdown()` 幂等；`empty-queue-close` 无回执（`noReceipts=1`）；`full-queue-close` 20 次全部 `controlFull`/`queueFull`（3 条控制 + 2 槽满；`published=40, receipts=40`）；Threaded 时已处于消费中的帧完成、排队未执行的按 FIFO 取消（`swapped=18, cancelled=22`；Single 全部 40 Swapped）；`shutdown-handshake` 五次握手（A 正常运行关停、B 未启动关停、C 双关停后重启、D 带已排票据关停、E 停止后发布 → `acquire` `Closing`、`publish` 失败/租约回收：`eShutdown=20,eAcquireClosed=20,ePublishFailed=20`）全部成立。
4. **执行期失败**：`failExecutionAtFrameId` 触发消费者异常时当前帧 `Failed`（`detail` 含 `consumer-exception: injected-execution-failure`）、Threaded 余票 `Cancelled` 且第 3 帧 `acquire` `Closing`（`frame3Accepted=20,cancelled=20`）；Single 第 3 帧 `publish` 失败（`frame3Accepted=0,cancelled=0`）。`exchange.failed()=true`，`shutdown()` 正常。
5. **Resize 与挂起恢复**：100 轮 resize（含 0×0 与 1920×1080）`rounds=100/100, resizes=510, zero=100, swaps=510, skipped=100, captures=16, targetAllocs=510, allocFailures=0`；分配失败注入 `injected=1, allocFailures=1, skipped=2, retry-ok, targetAllocs=2, swaps=2, captures=1, applied=4` 后旧 target 保留并恢复捕获；`lost-surface`（0×0 延迟到帧前生效→恢复 960×540→状态缺口 `Failed/needs-resync:state-gap`→`beginSceneEpoch(2)` full 状态恢复）`start=1280x720,min=0x0-suspended-skipped,idle-control-deferred,recovered=960x540,gap=resync-epoch2,swaps=4,captures=4,targetAllocs=3,applied=120`；`capture-chain` `written=2, failures=1, error=create-dir-failed` 后仍 swap 并恢复捕获（`swaps=5`）；T21 汇总 `resizes=515 zero=101 swaps=521 skipped=103 captures=23 targetAllocs=516 allocFailures=1`。
6. **线程归属**：`GlOwnerGate` 增 `unbindGlOwnerThread()`（仅当前 owner 线程可解绑）后，GT 解绑→RT 绑定的移交成立：Threaded 下 RT 全部 GL 调用被允许（`gate=gateAllowed/gateAllowed/0`：T17 各场景如 `1404/1404/0`、`1262/1262/0`、`1804/1804/0`）；`T17 unbound` 场景 `gateUnchanged=20`（未绑定时不调用 GL、不改变闸门计数）。
7. **验证全绿**：T17（7/7）、T21（4/4）在 single/threaded × Release/Debug 均 `Ok`（`lead-m8-runtime-{single,threaded}-v2` 与 `…-v2-debug`，exit 0）；全量 Release `lead-m8-regress-release` T01–T16、T22 全 Ok；`-EvidenceOnly` 双配置通过；T24/write-fail 两配置通过；`test_frame_exchange` 1032 checks、`test_runtime_evidence` 245 checks 通过；回归 PBR 34/34×2、Scene、VFX 104/104×2、Golden 3×2 通过。**M8 关闭**。
8. **边界**：`--render-execution=threaded` 仅 `-Modes runtime` 开放（其它模式 exit=2 `Only single execution is currently supported`；`both` 归 M9）；生产 `Application`/`RuntimeFrameRunner` 启动与编辑器主循环仍为单线程 GT（M9/M10 迁移）；本阶段 T17/T21 由专用 harness 驱动 `RuntimeFrameExecution`，设备会话与关闭协议已按 09 F 落到可复用类，但旧 `RuntimeApplicationStartupLifecycle`/`RuntimeGraphicsLifecycle`/`RuntimeApplicationShutdown*`/`RuntimeWindowLifecycle`/`RuntimeViewport`/`RuntimeFrameLifecycle` 的生产壳拆分不在本阶段（见 07 接缝与 09 F，并入 M9/M10）。

## 1. 设计

### 1.1 `RuntimeFrameExecution`（设备会话 + 帧消费者）

- `ExecutionMode { Single, Threaded }`；`ExecutionConfig { mode, GLFWwindow* window（GT 创建的 hidden 4.6 core 窗口）, width=640, height=360, controlCapacity=8, handshakeTimeoutMs=5000, failDeviceStart=false, failPrepareContent=false, failExecutionAtFrameId=0, failAllocationAtResizeRequest=0 }`。
- `start(error)`：Single → `glfwMakeContextCurrent(window)`、`gladLoadGLLoader`、`bindGlOwnerThread()`、`initializeDevice()`、`prepareContent()`；Threaded → 若 GT 持有 owner 则 `unbindGlOwnerThread()`、`glfwMakeContextCurrent(nullptr)`，以 `ConsumerLifecycle{threadStart, threadExit}` 启动 `FrameExchange`（jthread）；`threadStart` 在 RT 线程完成 make current → glad 加载 → bind → 设备初始化 → 内容预备 → 记 `handshakeReadySerial`，任一步失败写入 error 并使 exchange 致命关闭。`waitReady(error)` 等待 `Ready` 或失败（`device-start-failed` / `content-prepare-failed`，同时记入 `lastError`）；`started()`/`ready()`/`failed()`/`finished()`/`lastError()`/`exchange()`/`surface()`/`facts()`/`gtThreadHash()`。
- `consume(packet, ticket, token)`：先排空 `pollControl()`，按最后的 Resize 应用表面；若挂起/无 target → `SkippedSurface`（仍按可应用状态更新 `appliedState`）；否则按状态色 clear（`v=blocks->timeTick` → R=v&255, G=(v>>8)&255, B=(v>>16)&255, A=255）→ 若 `blocks->capturePath` 非空：`glReadPixels` RGBA → 翻为 top-down → `RuntimeVerificationCapture::writePpm(path, w, h, rgb, /*announce=*/false)`（失败只累加 `captureFailures`/`lastCaptureError`，不改变本帧结果）→ `glfwSwapBuffers` → `ConsumerResult{Swapped, statusOk=true, status="swapped", hasSwapReturnedAtNs=true, swapReturnedAtNs=now}`。
- 状态：`full` → 直接接管 `appliedState=timeTick`；`delta` 需 `timeTick==applied` 或 `applied+1`；否则 `Failed`（`status="needs-resync:state-gap"`、`resyncRequests++`、`applied` 不变、exchange 不致命）。`beginSceneEpoch` 后的 `full` 帧恢复（`lost-surface` 的 `applied=120`）。
- 表面：`applyResize` 在帧前按控制顺序处理：零尺寸 → 释放当前 target、`suspended=true`、`zeroSizeRequests++`、`error="zero-size-surface"`；非零但 `failAllocationAtResizeRequest` 命中或 GL 分配失败 → 保留旧 target、`suspended=true`、`allocationFailures++`、`error="target-allocation-failed"`；成功 → 新建 FBO+RGBA8 纹理、`surface.epoch=control.id`、`ready=true`。Suspended 帧回执 `SkippedSurface`（`status="surface-suspended:zero-size"` 或 `"surface-unavailable:target-allocation-failed"`，`suspendedReceipts++`）。
- `requestResize(width, height, surfaceEpoch)` → `exchange.postControl(ControlMessage{Resize, surfaceEpoch, "<w>x<h>"})`；`makePacket(lease, stateVersion, full, capturePath)` 构造 `FramePacket`（`blocks->timeTick`、`blocks->capturePath`、`scene.full`）；`shutdown(error)` 幂等：Threaded `requestStop(Shutdown)` → `join()` → `finishObservations()`；Single 内联 stop+release；`finishObservations()` 记 join 后事实（`contextBoundAfterJoin`、`ownerBoundAfterJoin`、`gateAllowedAfterJoin`、`glCallsAfterUnbind`、`lastFailure`）。`facts()` 暴露线程哈希（`gtThreadHash`、`deviceThreadHash`、`initOwnerThreadHash`、`releaseOwnerThreadHash`、`deviceIsRtThread`）、串行号 `initBegin→handshakeReady→releaseBegin→lastGlCall→unbind→releaseEnd`、`gateAllowedAtStart/Ready/ReleaseBegin/Unbind/ReleaseEnd/AfterJoin`、`gateRejectedDuringRun`、`glCallsInInit/InRelease/AfterUnbind`、`framesExecuted/swaps/capturesWritten/captureFailures/captureBytes/targetAllocations/targetAllocationFailures/zeroSizeRequests/resizesApplied/resizeControlsReceived/suspendedReceipts/resyncRequests/appliedState`、`lastSurfaceError/lastCapturePath/lastCaptureError/lastFailure`。
- **失败启动也逆序清理**：threadStart 失败（`failDeviceStart`）→ 不发 GL、不绑定；内容预备失败（`failPrepareContent`）→ 已建 target/tex 在 `releaseDevice` 释放、`glfwMakeContextCurrent(nullptr)`、解绑（`gl=3/2/0`、`ctx=1111`、`own=110`、`gate=5/5/0`）。Single 初始化失败走同一 `releaseDevice` 路径并解绑 owner。

### 1.2 所有者闸门移交

- `renderer/rhi/gl/GlOwnerGate.h`（重生成，353 行，106 wrappers 不变）新增 `unbindGlOwnerThread()`：仅当 `owner == 当前线程` 时 CAS 清空；其它线程调用为 no-op。生成器 `tools/gl_inventory/gen_gl_owner_gate.py` 的 HEADER 同步声明并更新注释；扫描前排除 gate helper 名（`glOwnerThreadBound`、`glOnOwnerThread`、`glOwnerGateOwnerThreadHash`、`glOwnerGateBindCount`、`glOwnerGateAllowedCalls`、`glOwnerGateRejectedCalls`、`glOwnerGateLastRejectedFunction`、`glOwnerGateResetCounters`），避免 `GlUiDraw.cpp` 的调用被误报为缺失 glad 定义。
- 顺序：GT 侧解绑并清 current → RT 线程 `glfwMakeContextCurrent` → `gladLoadGLLoader` → `bindGlOwnerThread()`；退出：释放 → 清 current → `unbindGlOwnerThread()`。T17 `unbound` 子断言验证未绑定 owner 时 start 被拒（`startFalse=20,failed=20,waitFalse=20`）、`shutdown=true`、闸门计数不变（`gateUnchanged=20`）、`error` 为空（`error=-`）。

### 1.3 `FrameExchange` 增补（M7 → M8）

- `ConsumerLifecycle { std::function<bool(std::string&)> threadStart; std::function<void()> threadExit; }`：Threaded 的 `consumerLoop_` 进入循环前调用 `threadStart`（抛异常→`consumer-start-exception`），返回 false → `fatal_=true, closing_=true, stopReason_=ConsumerFailure, failureDetail_=why, cancelQueuedLocked_("consumer-start-failed")`、`request_stop`、`notify_all`、`finishConsumerThread_`；循环结束统一执行 `threadExit`（不抛异常）。
- `ControlMessage::Kind::Resize = 4`（`controlKindName` → `"resize"`；`id`=请求的 `surfaceEpoch`、`detail`="<width>x<height>"`）；`controlCapacity` 可配（runtime 8）。
- `failureDetail_`：fatal（消费者异常）分支若为空则回退 `slot.receipt.status`，T17 `detail`/`lastFailure` 观察到 `consumer-exception: injected-execution-failure`。
- 文件 460/872 行；其余语义（两槽、票据预约/回滚、换代、谓词等待、`drainThrough`、`lastDelivered` 仅 Swapped）见 D16 与 M7 记录，不变；`test_frame_exchange` 1032 checks 在 M8 改动后复跑仍全过。

### 1.4 专用 harness 与证据

- **T17** `application/RuntimeRuntimeLifecycleVerification.h/.cpp`（43/1462 行）：`runFrameRuntimeLifecycleVerification(runId, execution)`；GT 建 hidden 窗口，7 个必测子断言各 20 次迭代，打印 `FrameRuntimeSubcheck id=T17 sub=… passed=… observed=…`、`FrameRuntimeStats case=T17 subchecks=7 passed=7 failed=0 iterations=20 execution=<exec>`、`FrameCheck id=T17 case=runtime/lifecycle execution=<exec> passed=yes`。
- **T21** `application/RuntimeRuntimeSurfaceVerification.h/.cpp`（31/1417 行）：`runFrameRuntimeSurfaceVerification(runId, execution)`；4 个必测子断言（100 轮隔离 resize、分配失败注入、0×0 挂起→恢复→状态缺口→换代恢复、捕获链含 create-dir-failed），写出 23 张 `out/rt-t21-*.ppm`（1024×768 / 1920×1080 / 960×540 等）；`FrameRuntimeStats case=T21 subchecks=4 passed=4 failed=0 rounds=100 resizes=515 zero=101 swaps=521 skipped=103 captures=23 targetAllocs=516 allocFailures=1`。
- **证据**：`tools\runtime_evidence.psm1`（`Get-FrameRuntimeRequiredSubchecks`、`Read-FrameRuntimeLog`、`Test-FrameRuntimeSubchecks`、`Test-FrameRuntimeCheck`、`Test-FrameRuntimeCase`；区分 `WrongRun`/`WrongConfig`/`WrongExecution`/`MissingSubcheck`/`FailedSubcheck`/`StatsMismatch` 等码；要求 `FrameConfig requested==effective==-Execution`、`sampling=exact`、`trace=off`、`backend=OpenGL`、`contextOwner` 为 `single→main` / `threaded→render-thread`；`FrameRuntimeStats passed==subchecks、failed==0`；`-RequiredSubchecks` 支持定向子集并要求未列入 required 的已知子断言也 passed）。自测 `tools\test_runtime_evidence.ps1` 245 checks 全过。
- **驱动**：`-Modes runtime`（`T17`/`T21`，`-Execution single|threaded`；threaded 仅 runtime 允许，其余模式 exit=2）；`-Subcases T17/<name>`/`T21/<name>` 过滤；`Invoke-RuntimeCase` 写 manifest（`check`=`runtime/lifecycle`/`runtime/resize`、`execution`、`subcases`、`stats`、`observations` 过滤 `^(FrameConfig |FrameRun |FrameRuntimeSubcheck |FrameRuntimeStats |FrameCheck )`、`captures`=扫描 `out\rt-*.ppm` 的 name/bytes/sha256）；`runtime` 在窗口/GL 前分发（`RuntimeApplicationEntry.cpp` 的 `runtime` 分支）。

## 2. 新增与变更文件

**新增 8 个（5068 行）**

| 文件 | 行数 | 职责 |
|---|---|---|
| `application/RuntimeFrameExecution.h/.cpp` | 269 / 964 | 设备会话（Single 内联 / Threaded RT 线程）、设备初始化与内容预备、clear/捕获/swap 消费、Resize 控制、挂起/恢复/重同步、逆序释放与观测事实 |
| `application/RuntimeRuntimeLifecycleVerification.h/.cpp` | 43 / 1462 | T17 `runtime/lifecycle` harness（7 子断言 × 20 轮） |
| `application/RuntimeRuntimeSurfaceVerification.h/.cpp` | 31 / 1417 | T21 `runtime/resize` harness（4 子断言、23 张 PPM） |
| `tools/runtime_evidence.psm1` | 462 | T17/T21 证据解析与校验（`Test-FrameRuntimeCase` 等） |
| `tools/test_runtime_evidence.ps1` | 420 | 证据模块自测（245 checks） |

**修改 12 个（`git diff --numstat` 合计 +354/−42，不含 docs/acceptance）**

| 文件 | 变更 | 内容 |
|---|---|---|
| `application/RuntimeApplicationEntry.cpp` | +12 | `runtime` 模式分发（T17/T21） |
| `application/RuntimeFramePipelineVerification.h` / `.cpp` | +5 / +67−10 | `runtimeCase`、`execution`、`--frame-runtime-case=`、`--render-execution=single\|threaded`、校验、`begin()` 打印与 `legacyMode` |
| `application/RuntimeVerificationCapture.h` / `.cpp` | +5−1 / +10−9 | `writePpm(..., bool announce = true)`（harness 传 false 以免 stdout 杂项） |
| `engine/frame/FrameExchange.h` / `.cpp` | +29−3 / +67−5 | `ConsumerLifecycle`、`ControlMessage::Kind::Resize`、`failureDetail` 回退 |
| `renderer/rhi/gl/GlOwnerGate.h` | +12−1 | 重生成：`unbindGlOwnerThread()`（106 wrappers 不变） |
| `tools/gl_inventory/gen_gl_owner_gate.py` | +19−1 | HEADER 增声明、排除 gate helper 名 |
| `text2.vcxproj` / `text2.vcxproj.filters` | +6 / +18 | 6 个新源文件登记（Release/Debug、filter） |
| `tools/verify_frame_pipeline.ps1` | +104−12 | `-Modes runtime`、`-Execution`、`Invoke-RuntimeCase`、manifest captures、`-Subcases`、EvidenceOnly |

另加本记录与 03/04/05/06/07/08 文档更新。

## 3. T17 / T21 观测记录

### 3.1 T17 `runtime/lifecycle`（7 子断言；Release `lead-m8-runtime-{single,threaded}-v2`，Debug 同值）

| 子断言 | 观测（`observed`；完整行见 `out\…\T17\stdout.log`） |
|---|---|
| `unbound` | `iters=20,single=10,threaded=10,startFalse=20,failed=20,waitFalse=20,shutdownTrue=20,gateUnchanged=20,error=-`（两模式同） |
| `device-start-failure` | single：`startFalse=20,shutdownTrue=20,maxShutdownMs=0,failedFlag=20,error=-,serial=0/0/0/0/0,gl=0/0/0,ctx=0001,own=000,dev=0/1`；threaded：`startTrue=20,waitFalse=20,shutdownTrue=20,maxShutdownMs=0,detail=20,waitError=device-start-failed,serial=0/2/3/4/5,gl=0/0/0,ctx=0011,own=000,dev=1/0` |
| `content-prepare-failure` | single：`startFalse=20,waitFalse=20,shutdownTrue=20,maxShutdownMs=0,failedFlag=20,exchangeFailedFlag=0,detailMatch=0,waitError=content-prepare-failed,serial=0/2/3/4/5,gl=3/2/0,ctx=1111,own=110,gate=5/5/0,dev=0/1`；threaded：`startFalse=0,waitFalse=20,shutdownTrue=20,maxShutdownMs=0,failedFlag=20,exchangeFailedFlag=20,detailMatch=20,waitError=content-prepare-failed,serial=0/2/3/4/5,gl=3/2/0,ctx=1111,own=110,gate=5/5/0,dev=1/0` |
| `empty-queue-close` | `iters=20,shutdownTrue=20,shutdownAgain=20,finished=20,maxShutdownMs=0,noReceipts=1,serial=2/3/4/5/6,gl=15/4/0,ctx=1111,own=110,gate=119/119/0`（两模式同） |
| `full-queue-close` | single：`controlFull=20,queueFull=20,published=40,receipts=40,swapped=40,cancelled=0,failed=0,shutdownTrue=20,maxShutdownMs=0,serial=2/3/4/5/6,gl=15/4/0,ctx=1111,own=110,gate=525/525/0,dev=0/1`；threaded：`…swapped=18,cancelled=22,failed=0,shutdownTrue=20,maxShutdownMs=1,…,gate=520/520/0,dev=1/0` |
| `execution-failure` | single：`frame1Swapped=20,frame2Failed=20,frame3Accepted=0,cancelled=0,failed=20,framesExecuted2=20,exchangeFailed=20,detail=20,lastFailure=20,shutdownTrue=20,maxShutdownMs=0,serial=2/3/4/5/6,gl=15/4/0,ctx=1111,own=110,gate=1404/1404/0,dev=0/1`；threaded：`frame1Swapped=20,frame2Failed=20,frame3Accepted=20,cancelled=20,failed=20,framesExecuted2=20,…,gate=1262/1262/0,dev=1/0` |
| `shutdown-handshake` | `rounds=20,aShutdown=20,bShutdown=20,cDoubleShutdown=20,cRestartSwapped=20,dShutdown=20,dReceipts=20,dBlocksReleased=20,dAcquireClosed=20,eShutdown=20,eAcquireClosed=20,ePublishFailed=20,serial=2/3/4/5/6,gl=15/4/0,ctx=1111,own=110`；single：`maxShutdownMs=0,gate=1951/1951/0,dev=0/1`；threaded：`maxShutdownMs=3,gate=1804/1804/0,dev=1/0` |

`FrameRuntimeStats case=T17 subchecks=7 passed=7 failed=0 iterations=20 execution=<single|threaded>`；`FrameCheck id=T17 case=runtime/lifecycle execution=<exec> passed=yes`。Release/Debug、single/threaded 四轮均通过（Debug 观测同值）。

### 3.2 T21 `runtime/resize`（4 子断言；Release 两模式观测同值，Debug 同值）

| 子断言 | 观测（`observed`） |
|---|---|
| `resize-rounds` | `rounds=100/100,resizes=510,zero=100,swaps=510,skipped=100,captures=16,targetAllocs=510,allocFailures=0,ok=1` |
| `allocation-failure` | `injected=1,allocFailures=1,skipped=2,retry-ok,targetAllocs=2,swaps=2,captures=1,applied=4,bytes=2764816,ok=1` |
| `lost-surface` | `start=1280x720,min=0x0-suspended-skipped,idle-control-deferred,recovered=960x540,gap=resync-epoch2,swaps=4,captures=4,targetAllocs=3,applied=120,bytes=7430461,ok=1` |
| `capture-chain` | `written=2,failures=1,error=create-dir-failed,recovered=yes,swaps=5,bytes=2880030,ok=1` |

`FrameRuntimeStats case=T21 subchecks=4 passed=4 failed=0 rounds=100 resizes=515 zero=101 swaps=521 skipped=103 captures=23 targetAllocs=516 allocFailures=1`；`FrameCheck id=T21 case=runtime/resize execution=<exec> passed=yes`；manifest `captures` 登记 23 个 `out/rt-t21-*.ppm`（首 `out/rt-t21-alloc-retry.ppm` 2764816 B）。

## 4. 验证与回归记录

### 4.1 运行期（T17/T21，Release + Debug，single + threaded）

| RunId | 配置 / 执行 | 耗时 | 结果 | 日志 |
|---|---|---|---|---|
| `lead-m8-runtime-single-v2` | Release / single | 9 s | exit 0，`T17=Ok;T21=Ok` | `audit\run\m8\verify_runtime_single_release_v2.log` |
| `lead-m8-runtime-threaded-v2` | Release / threaded | 9 s | exit 0，`T17=Ok;T21=Ok` | `audit\run\m8\verify_runtime_threaded_release_v2.log` |
| `lead-m8-runtime-single-v2-debug` | Debug / single | 16 s | exit 0，`T17=Ok;T21=Ok` | `audit\run\m8\verify_runtime_single_debug_v2.log` |
| `lead-m8-runtime-threaded-v2-debug` | Debug / threaded | 16 s | exit 0，`T17=Ok;T21=Ok` | `audit\run\m8\verify_runtime_threaded_debug_v2.log` |

（同结果的首轮 `lead-m8-runtime-{single,threaded}`、`lead-m8-runtime-{single,threaded}-debug` 23:01–23:16 早于 manifest captures 登记；`-v2` 为重跑后的最终证据。）

### 4.2 全量帧验证、T24 与证据自测

- 全量 Release `lead-m8-regress-release`（`-Modes baseline,trace,time,scene,view,rhi,queue,ui`，23:04–23:06）：exit 0，`T01=Ok;T02=Ok;T03=Ok;T04=Ok;T05=Ok;T06=Ok;T07=Ok;T08=Ok;T09=Ok;T10=Ok;T11=Ok;T12=Ok;T13=Ok;T14=Ok;T15=Ok;T16=Ok;T22=Ok`；日志 `audit\run\m8\regress_release.log`。
- T24/write-fail：`lead-m8-t24-release`、`lead-m8-t24-debug` 均 `Subcheck T24/write-fail - passed`（`audit\run\m8\verify_t24_{release,debug}.log`）。
- `-EvidenceOnly`：Release `evidence_only_m8.log`（23:04:44，exit 0）、Debug `evidence_only_debug.log`（23:17:19，exit 0）；含 `test_frame_evidence`/`test_scene_evidence`/`test_view_evidence`/`test_rhi_evidence`/`test_ui_evidence`/`test_queue_evidence`/`test_runtime_evidence` 自测，末尾 `runtime evidence self-test passed=yes checks=245`、`Evidence validator self-tests passed. No engine case executed.`。
- 单测/自测：`test_runtime_evidence.ps1` 245 checks 全过（`audit\run\m8\test_runtime_evidence.log`）；`test_frame_exchange.ps1` 在 M8 改动后复跑 `checks=1032 passed=yes`（`audit\run\m8\test_frame_exchange_m8.log`）；`test_queue_evidence.ps1` 166 checks（`audit\run\m8\test_runtime_evidence.log` 之外，见 `-EvidenceOnly`）。

### 4.3 旧路径回归（`audit\run\m8\run_regressions.ps1`，8 步全部 exit 0，23:17:31–23:23:15）

| 步骤 | 耗时 | 结果 | 日志 |
|---|---|---|---|
| pbr-Release | 51 s | exit 0，34 模式 `Running --verify-pbr*`、0 failed、`Result: passed` | `pbr-Release.log` |
| pbr-Debug | 74 s | exit 0，34 模式、`Result: passed` | `pbr-Debug.log` |
| scene-Release | 47 s | exit 0，`Scene verification: passed` | `scene-Release.log` |
| scene-Debug | 72 s | exit 0，`Scene verification: passed` | `scene-Debug.log` |
| vfx-Release | 34 s | exit 0，5 模式 PASS（26+23+18+23+14=104/104） | `vfx-Release.log` |
| vfx-Debug | 45 s | exit 0，104/104 | `vfx-Debug.log` |
| golden-Release | 8 s | exit 0，3 模式 passed；SHA `bd56359a0ae1`/`be7a22e8e875`/`7d6f486c61d2` | `golden-Release.log`、`mt-golden-Release.md` |
| golden-Debug | 13 s | exit 0，3 模式 passed；与 Release 相同 SHA | `golden-Debug.log`、`mt-golden-Debug.md` |

汇总：`audit\run\m8\regression_summary.txt`。

## 5. 失败与修复记录（详见 [05 问题记录 M8](../docs/05-issues.md)）

| 编号 | 现象 | 根因 | 处理 |
|---|---|---|---|
| M8-1 | 生成器重跑报 `missing glad defines: glOwnerThreadBound, glOnOwnerThread` | 生成器把 `GlUiDraw.cpp` 调用的 gate helper 误作 glad 导出 | 生成器扫描前排除 8 个 gate helper 名后重生成（wrappers=106 不变） |
| M8-2 | Threaded 下 RT 线程无法成为 GL owner（闸门首绑后拒绝异线程） | `GlOwnerGate` 只有首绑，没有移交接口 | 新增 `unbindGlOwnerThread()`（仅当前 owner 可解绑）；`RuntimeFrameExecution::start` 在 Threaded 时先解绑 GT owner 并清 current，RT 的 `threadStart` 再 bind；重生成闸门（+12/−1） |
| M8-3 | T17 `execution-failure` 的 `detail`/`lastFailure` 断言失败 | `FrameExchange::failureDetail_` 对消费者异常保持为空 | `completeSlotLocked_` fatal 分支为空时回退 `slot.receipt.status`（`consumer-exception: injected-execution-failure`） |
| M8-4 | 证据校验把 T17/T21 stdout 判 `UnexpectedOutput` | `writePpm` 每次成功写文件都向 stdout 打印 `Wrote PPM …` | `writePpm` 增 `bool announce = true`；`RuntimeFrameExecution` 捕获传 false，其它调用者不变 |
| M8-5 | T21 manifest `captures=0` | `Invoke-RuntimeCase` 未收集 `out/rt-t21-*.ppm` | 增加扫描 `out\rt-*.ppm` 写 `manifest.captures`（name/bytes/sha256）；重跑 `-v2` 四轮后 `captures=23` |
| M8-6 | 首次 Release 构建失败（22:58） | `RuntimeRuntimeLifecycleVerification.cpp(1263,6): error C3861: “execution_finish_observations”: 找不到标识符`（e41 中间版本） | e41 修复后重建（23:01:24，`build_release2.log`）；旧 exe 不作证据 |
| M8-7 | 首轮 runtime 运行（23:01–23:02）后 manifest 缺 captures、T24 未在 M8 复核 | 驱动捕获登记未完成；T24 需显式 `-Subcases T24/write-fail` | 补 `patch_driver_captures.py` 并重跑 4 轮（`-v2`）；另跑 `lead-m8-t24-{release,debug}` 通过 |

## 6. 未测项与限制

- T17/T21 使用专用 harness（hidden GLFW 窗口 + `RuntimeFrameExecution`），**未经生产 `Application`/`RuntimeFrameRunner` 启动链**；生产启动/关闭与编辑器主循环迁移、`both` 执行方式、T18–T20/T23 与 T24 其余项归 M9/M10。
- `threaded` 仅 `-Modes runtime` 接受；`queue`、`ui`、`baseline`、`trace` 等模式仍只支持 single（exit=2）。
- T17/T21 的像素断言只核对少量采样点/红通道与首尾像素（f56 报告）；捕获写入的完整字节校验依赖 `writePpm` 自身（M6 已测）与 `captures` 的 sha256 记录。
- `allocation-failure` 与 `lost-surface` 的"延迟 0×0"等时序由 harness 用确定性栅栏/轮次驱动（非仅 sleep）；`maxShutdownMs` 是观测值非硬阈值（single 0 ms；threaded 见各子断言，均通过）。
- 未做真实多显示器/窗口尺寸变化事件与 GUI 事件循环下的 resize 路径；`gtThreadHash`/`deviceThreadHash`/`initOwnerThreadHash`/`releaseOwnerThreadHash` 的事实字段已记录于 `facts()`，但 T17/T21 的 `observed` 摘要未逐项打印全部哈希（由 harness 断言非零/一致性）。
- 未做 ThreadSanitizer 等动态数据竞争检测（MSVC 环境不具备）；跨线程可见性按 C04/C09 的互斥量 happens-before 约定由 `FrameExchange` 保证，并以 `gateAllowed`/`serial` 顺序作为序证据。

## 7. 复现

1. 构建（在 `C:\Code\CodeOfC++\OpenGL_test\text2-refactor`，需关闭占用 exe 的 `text2`）：`powershell.exe -NoProfile -ExecutionPolicy Bypass -File audit\build_locked.ps1 -Configuration Release`（Debug 同法）。
2. 运行期：`powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\verify_frame_pipeline.ps1 -Configuration Release -SkipBuild -Modes runtime -Cases T17,T21 -Execution single -RunId m8-runtime-single`；将 `-Execution` 换 `threaded`（Debug 换 `-Configuration Debug`）。
3. 全量：`… -Configuration Release -SkipBuild -Modes baseline,trace,time,scene,view,rhi,queue,ui -RunId m8-regress`；T24：`-Modes ui -Subcases T24/write-fail`。
4. 回归：`powershell.exe -NoProfile -ExecutionPolicy Bypass -File audit\run\m8\run_regressions.ps1`（结果写 `audit\run\m8\regression_summary.txt`）。
5. 证据自测：`… -EvidenceOnly`（或分别跑 `tools\test_runtime_evidence.ps1 -OutDir audit\run\m8`、`tools\test_frame_exchange.ps1` 等）。
