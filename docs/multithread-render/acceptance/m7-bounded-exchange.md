# M7 记录 · 两个帧槽、有界交接与可取消消费（2026-12-24）

- 仓库：`C:\Code\CodeOfC++\OpenGL_test\text2-refactor`；分支 `codex/multithread-render`；文档工作副本 `C:\Users\asus\Desktop\works\Render\multithread-render`（同步到仓库 `docs/multithread-render/`）。
- 基线：`HEAD = cd8edc1 docs(frame): 回填 M6 提交号`（M6 关闭状态）。
- 性质：M7（纯 CPU 有界交接：两槽与许可、move-only `Lease`、票据预约与回滚、换代失效、控制通道、带 `stop_token` 谓词等待、异常收口；T15/T16）。**不接真实 RT 线程、GL 与窗口**：验证由无设备假执行器与假后端驱动；`--render-execution=threaded` 仍 exit=2；真实 RT 线程、窗口与关闭归 M8。M7 提交 `ca73e21`。
- 关联：[M6 记录](m6-sync-ui-capture.md)、[决定 D16](../docs/04-decisions.md)、[问题记录 M7](../docs/05-issues.md)、[验证矩阵 T15/T16](../docs/06-verification.md)、[接口 C04/C09](../docs/07-interface-contracts.md)、[计划 M7](../docs/03-plan-and-progress.md)。

## 运行身份

| 项 | 值 |
|---|---|
| 仓库 HEAD | `cd8edc1`（M7 改动在提交前工作树：10 个修改文件 + 8 个新增文件；`git status --short` 另列未跟踪 `project.ini`，不入库） |
| Release 可执行 | `x64\Release\text2.exe`，SHA-256 `55EC34DF0F0CDFC52F13793ADCD4BED2D7F4DB5051487D0FD03EF8A91C4BF337`（20:22:34 重建，16263680 B） |
| Debug 可执行 | `x64\Debug\text2.exe`，SHA-256 `4DAC0F94DD2B7B465AAB093DF7F33305C4CB24A962EC451839215A498AE754F2`（20:26:07 重建，39190528 B） |
| 机器 | LAPTOP-VGABM6H2，Windows，1280×720 |
| 驱动 | `tools\verify_frame_pipeline.ps1` 1221 行；新增 `-Modes queue`（T15/T16 整例、纯 CPU 无 GL/窗口分发）与 `-Subcases T15/stop-ready`、`T15/moved-from`、`T16/receipt-gap` 等定向过滤（只报告子例，不计主项通过）；`tools\queue_evidence.psm1` 393 行 |
| 证据目录 | `audit\run\frame\m7-queue-*\`、`audit\run\frame\lead-m7-*\`、`audit\run\m7\*.log`、`audit\run\m7\regression_summary.txt`、`audit\run\m7\mt-golden-<cfg>.md` |

## 关联 T 号

T15（`queue/capacity`，6 子断言：`capacity`、`building-throw`、`stop-ready`、`moved-from`、`control-full`、`consumer-throw`）、T16（`queue/ordering`，2 子断言：`ordering`、`receipt-gap`）；附带全量 Release `lead-m7-regress-release` 的 T01–T14、T22 复核、`T24/write-fail` 复核与回归套件（PBR、Scene、VFX、PBR Golden、单测与证据自测）。

## 0. 结论摘要

1. **有界交接（纯 CPU）**：`engine/frame/FrameExchange.h/.cpp`（`GL_FRAME`）实现 C04/C09 的队列状态机：最多 2 槽、每槽 Free→Building→Ready→Executing→Completed→Free，GT 最多一个 Building；成功 `tryAcquire`/`acquire` 固定票据（frameId、sceneEpoch、surfaceEpoch）并预留 `publicationSeq`；`publish(Lease, FramePacket)` 在临界区把 Building 改 Ready 并返回已接受票据；`abandon` 归还 Building 并回滚未用预约；`beginSceneEpoch`/`beginSurfaceEpoch` 使旧代 Building 租约与 Ready 票据失效（租约可再 `abandon`，`publish` 返回 `StaleEpoch`）；`publicationSeq` 仅在换代时从 `firstPublicationSeq` 重开，`frameId` 永不复用。
2. **等待、停止与唤醒**：单互斥量 + `std::condition_variable_any` 谓词等待（带 `stop_token`），唤醒后按“致命错误 → 停止/取消 → 可执行工作 → 超时”重判；`requestStop` 在锁内置 `Closing`、锁外 `notify_all` 并请求停止源；`notify` 早于 `wait` 与伪唤醒由谓词兜底；`drainThrough` 只接受本运行期已接受的票据，缺口/越界/归档票据被拒，且多轮 `drain` 幂等。
3. **异常与寿命**：消费者抛异常 → 当前帧 `Failed`（status `consumer-exception`）、余票 `Cancelled`、`acquire` 返回 `Closing`、`join` 正常；Building 阶段异常/非法 `publish` 回滚槽与预约；`Lease` 移动后源析构无副作用，旧 `slotVersion`/旧票据为 `StaleLease`，不释放新槽。
4. **`FramePacket` 仅移动**：`FramePacket` 删除拷贝构造/赋值（保留 `noexcept` 移动），C07/C09 的“包独占可移动、禁止浅拷贝”落地；需要副本的旧同步路径改用显式 `cloneFramePacket`。
5. **无设备假执行器**：`application/FrameTestExecutor.h/.cpp` 不初始化 GLFW、不用 GL，用 `FrameExchange` + 假消费者跑 T15 的确定性栅栏与 T16 的两个种子（1337、2468）各 10000 票据、single 与独立消费者（threaded）两形态；T16 `lastDelivered=Swapped-only` 验证只有 `Swapped` 推进交付水位。
6. **验证**：`m7-queue-release-2`（Release）与 `m7-queue-debug-1`（Debug）均 `T15=Ok;T16=Ok`；全量 Release `lead-m7-regress-release` T01–T16、T22 全 Ok（exit 0）；`-EvidenceOnly` 通过（含 `queue evidence self-test passed=yes`）；`T24/write-fail` 复核通过；单测 `test_frame_exchange` 1032 checks（g++ 与 MSVC 两路径）、`test_queue_evidence` 166 checks；旧回归 PBR/Scene/VFX/Golden 双配置全绿。
7. **边界**：`--render-execution=threaded` 仍 exit=2；真实 RT 线程、GL 命令执行、真实交换与窗口关闭不在 M7，按计划归 M8；T15/T16 的 `Swapped` 是假执行器终态，不代表真实显示；T17–T21、T23 与 T24 其余项未做。

## 1. 设计

### 1.1 槽位、许可与票据预约（`engine/frame/FrameExchange.h/.cpp`，434 / 810 行）

- **形态**：`ExchangeMode{Single, Threaded}`；`FrameEnd{Swapped, Captured, SkippedSurface, Cancelled, Failed}`；`FrameReceipt{ticket, world, end, status, completedAtNs, swapReturnedAtNs, ...}`；`FrameConsumer = std::function<ConsumerResult(const FramePacket&, const Ticket&, std::stop_token)>`；`Lease` 仅移动（`slot`、`slotVersion`、`ticket`、owner），`static_assert` 断言 `Lease`/`FramePacket` 不可复制、`Lease` 无抛移动。
- **槽位状态机**：`slots=2`；每槽 `Free → Building → Ready → Executing → Completed → Free`。GT 最多一个 Building；`tryAcquire` 无槽返回 `Busy`，`acquire(deadline)` 超时 `Timeout`，关停优先 `Closing`。领取即固定票据并**预留** `publicationSeq`（`nextPublicationSeq_` 在领取时递增）；`publish` 校验 owner、slotVersion、完整票据与当前代次后才把 Building 改 Ready；`abandon` 归还 Building 并回滚尚未被后续领取占用的预约（`abandonReuse=ok`）。
- **换代失效**：`beginSceneEpoch` / `beginSurfaceEpoch` 将旧代 Building 租约与 Ready 票据作废：Ready 旧票以 `Cancelled` 终态按序收取，旧代 Building 槽释放（`abandoned` 计数），之后 `publish` 旧租约返回 `StaleEpoch` 且不发放已接受票据；换代后首个新代票据 `publicationSeq` 从 `firstPublicationSeq`（0）重开；`frameId` 继续单调、永不复用。同代重复调用为 no-op。
- **槽位复用保护**：旧 `Lease` 的 `slotVersion` 与票据不匹配 → `StaleLease`；已回收槽被重领后旧票不释放新槽（`moved-from`：`slotVersion=2`、`oldVersion=StaleLease`、`oldTicket=StaleLease`、`abandoned=0`）。
- **回执**：每张已接受票据恰好一个终态（`End` + `Status`），按发布顺序经 `pollReceipt()` 或 `drainThrough(ticket, deadline)` 一次性收取；`takeCollected()` 仅供测试核对“已被 poll 的终态也留在收取记录中”。回执与槽回收在锁内完成；`FramePacket` 与回执在锁外析构。
- **继续消费与交付**：完成槽进入 `Completed`，回执被收取后槽回收为 Free；T16 假后端只在 `End==Swapped` 时推进 `lastDelivered`（`lastDelivered=Swapped-only`），与 02/09 的“仅有效 Swapped 推进交付水位”一致。

### 1.2 等待、停止与控制通道

- **等待**：一个 `std::mutex` 保护槽位、序号、队列、控制与生命周期；`std::condition_variable_any::wait` / `wait_until` 带 `stop_token` 与谓词。唤醒后统一重判顺序：致命错误 → 停止/取消 → 可执行工作 → 超时；`notify` 早于 `wait`、伪唤醒与超时都由谓词与截止时间兜底（T16 `ordering` 含通知早到与伪唤醒）。
- **停止**：`requestStop(reason)` 锁内置 `Closing`、保存首个原因，锁外 `notify_all` 并 `stop_source.request_stop()`；`stop-ready` 子例验证“stop 已置位且工作可领”时带 token 谓词等待返回后不领取新帧：已 Ready 的旧票被取消（`readyCancelled=1`），阻塞中的 `acquire` 得到 `Closing`，已接受 2 张票仍各收 1 个终态（`accepted=2,receipts=2`）；`join()` 收齐后返回。
- **控制通道**：独立于帧槽的定容队列（容量 3，`capacity=3`），满时 `postControl` 返回 `ControlFull`（`full=ControlFull`）；FIFO 取出 3 条（`fifo=3`）；`requestStop` 后新控制提交返回 `Closing`，但已入队的 3 条仍可排空（`afterStop=Closing,drainedAfterStop=3`）；关闭不需要控制队列空位。
- **异常收口**：消费者抛异常 → 当前执行帧 `Failed`（`status=consumer-exception`），已排队余票全部 `Cancelled`，此后 `acquire` 返回 `Closing`，`join` 正常（`accepted=2`）；`Building` 阶段抛错与非法 `publish`（欠票据/跨代/错 owner）回滚；Single 内联消费时消费者抛错 → 当前帧 `Failed`（`inlineThrow=Failed`）。
- **Single 与 Threaded 共用同一状态机**：Single 在调用线程解锁后内联执行同一消费者函数，再以锁内 `complete` 产生回执；Threaded 用 `std::jthread` + 停止源 + 条件变量，`publish` 返回只确认接收，终态由消费者线程写回；两者对同一序列给出相同接受集合/终态/FIFO 顺序（T16 `modes=2`、`digestDeterministic=yes`）。

### 1.3 假执行器与验证接线

- `application/FrameTestExecutor.h/.cpp`（30 / 1289 行）：`runFrameQueueVerification(const std::string& queueCase, const std::string& runId)`，纯 CPU、不建窗口/GL/GLFW；`--verify-frame-pipeline=queue --frame-queue-case=T15|T16` 在 `RuntimeApplicationEntry.cpp` 中于窗口/GL 之前分发（与 time/scene/view/rhi/ui 相同风格）。`FrameRun`/`FrameConfig` 由 `RuntimeFramePipelineVerification::begin` 打印（`requested=single effective=single sampling=exact trace=off backend=OpenGL contextOwner=main fixture=solar`）。
- **T15（6 子断言）**：`capacity`（2 槽占满后阻塞首帧消费：第 3 次 `tryAcquire`=Busy、`acquire` 超时且不推进世界；abandon 回收后可重用；receipt 回收后可重用；`busyRejects=3,accepted=2`）、`building-throw`（Building 阶段抛错/非法 publish 回滚、旧票与旧代拒绝、槽复用、Single 内联异常 `inlineThrow=Failed`）、`stop-ready`（见 1.2）、`moved-from`（移动源析构无副作用、旧 slotVersion/旧票不释放新槽）、`control-full`（容量 3 满拒绝、FIFO、停止后排空）、`consumer-throw`（异常收口）。
- **T16（2 子断言）**：`ordering`（假后端 10000 票据、种子 1337 与 2468、single 与 threaded 两形态、交错 yield/慢消费者/通知早到/伪唤醒；FIFO、无重复终态、排空归零、`digestDeterministic=yes`、`lastDelivered=Swapped-only`）、`receipt-gap`（41 执行中、42 先取消、43 未发布放弃、44 成功 → 已接受与收取顺序 41、42、44；42 的取消回执排在 41 之后不得越过（`42Behind41=hidden`）；`drainTimeout=ok` 且无副作用；未知票据/错票据/已归档/从未接受四类非法 drain 均 `Invalid`（`drainInvalid=4`）；`drainValid=ok`、`repeatDrain=ok`、`drainArchived=Invalid`、`drainNeverAccepted=Invalid`；`abandoned=1`、`cancelled=1`、`swapped=2`、`outstanding=0`）。
- **证据**：`tools/queue_evidence.psm1` 校验 `FrameRun`/`FrameConfig` 各恰一次、`FrameQueueSubcheck` 必需子键恰一次且全 yes、`FrameQueueStats` 与子断言计数一致、`FrameCheck` 恰一条且 case 名匹配、stderr 为空、stdout 非空且新于运行开始、无 GraphicsError/UnexpectedOutput；`tools/test_queue_evidence.ps1` 166 checks 自测（`-EvidenceOnly` 中运行）。驱动 `-Modes queue`：`$autoCases['queue']=@('T15','T16')`，`T15`→`queue/capacity`、`T16`→`queue/ordering`；`-Subcases` 支持 `T15/capacity` 等价五个子名与 `T16/ordering`、`T16/receipt-gap`（含 `T15/stop-ready`、`T15/moved-from` 定向子例名）；过滤轮只报告该子例，不计主项通过。

### 1.4 证据模型与驱动

- `tools/verify_frame_pipeline.ps1`（1221 行）：`$knownCases` 加 T15/T16；`$caseMode` T15/T16=`queue`；`$autoCases` queue=`@('T15','T16')`；`$knownSubcases` T15=`@('capacity','building-throw','stop-ready','moved-from','control-full','consumer-throw')`、T16=`@('ordering','receipt-gap')`；`$caseMode` 子例映射；`-Modes` 接受 `queue`；`Invoke-QueueCase`：参数 `--verify-frame-pipeline=queue --frame-queue-case=<T15|T16> --frame-run-id=<id> --render-execution=single --frame-trace=off --project=.`（`-Subcases T15/stop-ready` 时只跑所需子断言，仍同一 case 入口）；调 `Test-FrameQueueCase`（`queue_evidence.psm1`），写 manifest（check=`queue/capacity` 或 `queue/ordering`，subchecks 列表、observations 过滤 `^(FrameConfig |FrameRun |FrameQueueSubcheck |FrameQueueStats |FrameCheck )`）；`-EvidenceOnly` 追加 `tools\test_queue_evidence.ps1`。
- `tools/test_frame_exchange.cpp/.ps1`（2230 / 130 行）：`test_frame_exchange` 单测 1032 checks（g++ 与 MSVC 两编译路径均可跑，`audit\run\m7\test_frame_exchange.log`）；覆盖单线程与多线程全部用例，连跑 8 次稳定。
- `engine/frame/FramePacket.h`：`FramePacket` 仅移动（删除拷贝），新增 `cloneFramePacket`；`RuntimeFrameSceneVerification.cpp`、`RuntimeFrameViewVerification.cpp`、`tools/test_view_preparation.cpp` 的副本点改为显式克隆。

## 2. 新增与变更文件

新增 8 个文件（约 5900 行）：

| 文件 | 行数 | 作用 |
|---|---:|---|
| `engine/frame/FrameExchange.h/.cpp` | 434 / 810 | C04/C09 有界交接：两槽、Lease、预约回滚、换代失效、控制通道、停止与异常收口 |
| `application/FrameTestExecutor.h/.cpp` | 30 / 1289 | 无设备假执行器：T15 六子断言、T16 两子断言、`runFrameQueueVerification` |
| `tools/queue_evidence.psm1` | 393 | T15/T16 证据校验（必需子断言、stats、主 FrameCheck、无杂项输出） |
| `tools/test_queue_evidence.ps1` | 327 | 证据校验自测（166 checks） |
| `tools/test_frame_exchange.cpp/.ps1` | 2230 / 130 | `FrameExchange` 单测（1032 checks，single+threaded） |

修改 10 个文件（`git diff --numstat -- . ':!docs'` +135/−18）：`application/RuntimeApplicationEntry.cpp` +9；`application/RuntimeFramePipelineVerification.cpp` +61/−5、`.h` +2；`application/RuntimeFrameSceneVerification.cpp` +1/−1；`application/RuntimeFrameViewVerification.cpp` +3/−3；`engine/frame/FramePacket.h` +25/−3；`text2.vcxproj` +4；`text2.vcxproj.filters` +12；`tools/test_view_preparation.cpp` +4/−4；`tools/verify_frame_pipeline.ps1` +98/−16。

## 3. T15 与 T16 记录

`lead-m7-regress-release\Release\single\queue\T15\stdout.log`（Debug `m7-queue-debug-1` 同值）：

```text
FrameRun runId=lead-m7-regress-release execution=single
FrameConfig requested=single effective=single sampling=exact trace=off backend=OpenGL contextOwner=main fixture=solar
FrameQueueSubcheck id=T15 sub=capacity passed=yes observed=slots=2,busyRejects=3,abandonReuse=ok,receiptReuse=ok,timeoutReject=ok,accepted=2
FrameQueueSubcheck id=T15 sub=building-throw passed=yes observed=invalid=2,staleLease=1,staleEpoch=2,recycled=2,invalidEnd=Failed,inlineThrow=Failed
FrameQueueSubcheck id=T15 sub=stop-ready passed=yes observed=blockedAcquire=Closing,wakeMs=fast,timeout=ok,readyCancelled=1,stopReason=scene-replace,accepted=2,receipts=2
FrameQueueSubcheck id=T15 sub=moved-from passed=yes observed=moveOnly=static,sourceNoop=ok,slotVersion=2,oldVersion=StaleLease,oldTicket=StaleLease,abandoned=0
FrameQueueSubcheck id=T15 sub=control-full passed=yes observed=capacity=3,full=ControlFull,fifo=3,afterStop=Closing,drainedAfterStop=3
FrameQueueSubcheck id=T15 sub=consumer-throw passed=yes observed=current=Failed,queued=Cancelled,status=consumer-exception,acquire=Closing,join=ok,accepted=2
FrameQueueStats case=T15 subchecks=6 passed=6 failed=0 failedChecks=0
FrameCheck id=T15 case=queue/capacity execution=single passed=yes
```

`lead-m7-regress-release\Release\single\queue\T16\stdout.log`：

```text
FrameQueueSubcheck id=T16 sub=ordering passed=yes observed=seeds=2,tickets=10000,modes=2,digestDeterministic=yes,fifo=yes,lastDelivered=Swapped-only
FrameQueueSubcheck id=T16 sub=receipt-gap passed=yes observed=order=41,42,44,42Behind41=hidden,drainTimeout=ok,drainInvalid=4,drainValid=ok,repeatDrain=ok,drainArchived=Invalid,drainNeverAccepted=Invalid
FrameQueueStats case=T16 subchecks=2 passed=2 failed=0 seeds=2,tickets=10000,modes=2
FrameCheck id=T16 case=queue/ordering execution=single passed=yes
```

- manifest（`m7-queue-release-2\Release\single\queue\T15\manifest.json`）：`check=queue/capacity`、`subcheckCount=6`、`result.code=Ok`；T16：`check=queue/ordering`、`subcheckCount=2`；两者 `execution=single`、`exeHash` 与当次构建一致（Release `55EC34DF…`、Debug `4DAC0F94…`）。
- 子例过滤轮：`-Subcases T15/stop-ready`、`T15/moved-from`、`T16/receipt-gap` 等由驱动映射到对应子断言必需集；整例 T15/T16 才计主项通过（与 06 的“单独跑子例只报告该子例，绝不计主项通过”一致）。

## 4. 验证与回归记录

### 4.1 帧验证（`tools/verify_frame_pipeline.ps1`）

| 运行 | 配置 / 模式 | 结果 |
|---|---|---|
| `m7-queue-release-2` | Release，`-Modes queue`（`-SkipBuild`） | exit 0，`T15=Ok;T16=Ok`，`audit\run\m7\verify_queue_release2.log` |
| `m7-queue-debug-1` | Debug，`-Modes queue`（`-SkipBuild`） | exit 0，`T15=Ok;T16=Ok`，`audit\run\m7\verify_queue_debug1.log` |
| `lead-m7-regress-release` | Release，`-Modes baseline,trace,time,scene,view,rhi,ui,queue`（全量 T01–T16、T22），`-SkipBuild` | exit 0，**T01–T16、T22 全 Ok**，`audit\run\m7\regress_release.log` |
| `lead-m7-t24-release` | Release，`-Modes ui -Subcases T24/write-fail`，`-SkipBuild` | exit 0，`Subcheck T24/write-fail - passed`，`audit\run\m7\verify_t24_release.log` |
| `lead-m7-evidence-only` | Release，`-EvidenceOnly` | exit 0，`Evidence validator self-tests passed. No engine case executed.`（含 `queue evidence self-test passed=yes checks=166`），`audit\run\m7\evidence_only_m7.log` |
| `m7-queue-release-1`（20:20）、`m7-queue-e41-20261224a/b` | 失败/中间轮 | 首轮暴露 Single 内联与预约语义问题（见 §5），不计通过；修复后的通过证据见上表 |

### 4.2 单测与证据自测

| 项 | 结果 | 日志 |
|---|---|---|
| `tools\test_frame_exchange.ps1`（g++ 重编 20:34:34） | `FrameExchange test: checks=1032 passed=yes`；`test_frame_exchange exit=0 passed=yes fails=0`；连跑 8 次稳定；MSVC cl 回退路径亦 1032 绿 | `audit\run\m7\test_frame_exchange.log` |
| `tools\test_queue_evidence.ps1` | `queue evidence self-test passed=yes checks=166` | `audit\run\m7\test_queue_evidence.log`（`-EvidenceOnly` 中亦通过） |
| `tools\test_frame_evidence.ps1` | 通过（`-EvidenceOnly` 中运行） | `audit\run\m7\evidence_only_m7.log` |
| `tools\test_view_preparation.ps1`（`cloneFramePacket` 后） | `View preparation test: checks=667 passed=yes`；`test_view_preparation exit=0 passed=yes` | `audit\run\m7\test_view_preparation.log` |

### 4.3 旧路径回归（`audit\run\m7\run_regressions.ps1`，`-SkipBuild`，M7 新构建）

| 步骤 | 配置 | 结果 |
|---|---|---|
| PBR（`tools\verify_pbr.ps1 -SkipBuild -DiscardCaptures`） | Release / Debug | exit 0 / exit 0，34/34 模式 `Result: passed`（`pbr-Release.log`、`pbr-Debug.log`） |
| Scene（`tools\verify_scene.ps1 -SkipBuild`） | Release / Debug | exit 0 / exit 0，44 次运行/配置 `Scene verification: passed`（`scene-Release.log`、`scene-Debug.log`） |
| VFX（`tools\verify_vfx.ps1 -SkipBuild`） | Release / Debug | exit 0 / exit 0，5 模式 PASSED（core 26/26、render 23/23、solar 18/18、editor 23/23、perf 14/14 = 104/104） |
| PBR Golden（`tools\verify_pbr_golden.ps1 -SkipBuild -DiscardCaptures -ReportPath audit\run\m7\mt-golden-<cfg>.md`） | Release / Debug | exit 0 / exit 0，3 模式全 passed 且两配置 SHA 一致：`import bd56359a0ae1`、`texture-set be7a22e8e875`、`deferred-texture-set 7d6f486c61d2` |

汇总：`audit\run\m7\regression_summary.txt`（8 步全部 exit=0）。

## 5. 失败与修复记录

| 编号 | 现象 | 原因 | 处置 |
|---|---|---|---|
| M7-1 | 首次 `-Modes queue` 多例失败（`m7-queue-release-1`、e41 直调轮）：Single 模式 `tryAcquire→publish→pollReceipt` 取不到回执；Single 下 `building-throw`/`moved-from` 与 T16 `ordering` 的 Single 运行（要求 Single 与 Threaded 同种子 digest 相等）失败 | ① `runInline_` 未把槽置 `Executing` 就调用消费者，`completeSlotLocked_` 因状态不符早退，回执未生成；② `publicationSeq` 在 publish 才递增，而 C04/C09 要求领取时预约、放弃时回滚、换代重开；`beginSceneEpoch` 后旧代 Building 槽未回收 | `runInline_` 持锁把 Ready 改 `Executing`、固定票据后解锁调用消费者再 `complete`（消费者抛错走 `Failed`）；`issueLeaseLocked_` 领取时 `++nextPublicationSeq_`；`releaseBuildingSlotLocked_` 回滚最后一个未发布预约；`beginSceneEpoch`/`beginSurfaceEpoch` 调 `invalidateBuildingForEpochLocked_` 释放旧代 Building 并作废旧票；`publish` 先判旧代；`pollReceipt` 收取后 `notify_all`（e41/save-p2 独立发现同一问题） |
| M7-2 | `m7-queue-release-1`（20:20）：`T15=Ok;T16=ProcessFailure`，`FailedSubcheck: receipt-gap`，`observed=failed:acquire-43,ticket-44-new-epoch,receipt-44-swapped,accounting` | Release 可执行 `20:16:42` 构建早于 e41 对 `FrameTestExecutor.cpp` 的 `20:17:52` 改动（receipt-gap 场景按新语义改为 43 在新代预约后放弃），驱动跑的是旧 exe | 重建 Release（`20:22:34`，SHA-256 `55EC34DF…`）后 `m7-queue-release-2` `T15=Ok;T16=Ok`；中间轮只作修复过程记录，不作通过证据 |
| M7-3 | 把 `FramePacket` 改为仅移动后 `RuntimeFrameSceneVerification.cpp:1033` 编译失败（拷贝赋值） | 旧同步路径按值拷贝 `FramePacket` | 新增 `cloneFramePacket(const FramePacket&)`；Scene/View 验证与 `test_view_preparation` 的副本点改显式克隆（`test_view_preparation` 667 checks 通过） |
| M7-4 | 新预约语义落地后 `test_frame_exchange` 7 处期望失败（two-slot 的 seq、`takeCollected` 含已 poll 终态、consumer-throw 后 outstanding=0、drain 语义、`acquire/pollReceipt-wake` 等） | 测试仍按旧“publish 才占号/已 poll 不记录/取消不回收槽”口径 | save-p2 按新语义修 7 处断言并删除已无用的 OBSERVE 宏（未改 engine），重编后 1032 checks 全绿、连跑 8 次稳定 |

## 6. 未测项与限制

- **没有真实 RT 线程 / GL / 窗口**：`--render-execution=threaded` 仍 exit=2 `Only single execution is currently supported`；T15/T16 的 threaded 是库内独立消费者线程（`std::jthread`），不是 `text2.exe` 的渲染线程形态；`FrameTestExecutor` 不建窗口、不加载 GL。真实 RT 线程、窗口与关闭、GL 命令执行在 M8。
- **假后端**：T16 的 `Swapped`、`Captured` 等终态由假消费者/假后端回报，不代表真实交换或显示；`lastDelivered=Swapped-only` 仅验证规则（仅 Swapped 推进交付），不验证 GL 交换调用。
- **T15 的 `stopReason=scene-replace`**：为场景换代触发的停止/取消路径；真实编辑器场景替换、关闭窗口与生命周期事件在 M8/M9 接入后另测。
- **T15/T16 验证是纯 CPU 确定性用例**：`-Modes queue` 不产截图（无窗口/GL）；不覆盖 GPU 完成点、资源租约/退役（T13 退役队列满已在 M5a 的 T13 `retire-full` 覆盖，本轮不重复）、真实帧包提取（M3）与渲染执行（M8）。
- **T16 组合规模**：2 个种子 × 10000 票据 × 2 形态，不是对全部交错空间的穷举；结果以逻辑摘要与确定性重放核对。
- **未做**：T17–T21、T23、T24 其余项（含人工签收）、A/B 同机对照（归 M10）；M8 的 `RuntimeFramePipeline`/设备执行器/平台线程拆分。
- **回归范围**：旧路径回归只在 Release 跑全量（PBR/Scene/VFX/Golden 双配置），帧验证全量轮只在 Release（`lead-m7-regress-release`）；Debug 只跑 queue 整例与 `T24/write-fail` 复核。

## 7. 复现

```powershell
$repo = 'C:\Code\CodeOfC++\OpenGL_test\text2-refactor'
Set-Location $repo
# 1) 构建（先 Release 后 Debug）
powershell.exe -NoProfile -ExecutionPolicy Bypass -File audit\build_locked.ps1 -Configuration Release
powershell.exe -NoProfile -ExecutionPolicy Bypass -File audit\build_locked.ps1 -Configuration Debug
# 2) 证据自测（含 queue 证据自测）
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\verify_frame_pipeline.ps1 -Configuration Release -EvidenceOnly -RunId lead-m7-evidence-only
# 3) queue 整例（Release + Debug）
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\verify_frame_pipeline.ps1 -Configuration Release -SkipBuild -Modes queue -RunId m7-queue-release-3
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\verify_frame_pipeline.ps1 -Configuration Debug  -SkipBuild -Modes queue -RunId m7-queue-debug-2
# 4) 子例过滤示例
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\verify_frame_pipeline.ps1 -Configuration Release -SkipBuild -Modes queue -Subcases T15/stop-ready -RunId m7-queue-sub-stop
# 5) 全量 + 回归
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\verify_frame_pipeline.ps1 -Configuration Release -SkipBuild -Modes baseline,trace,time,scene,view,rhi,ui,queue -RunId lead-m7-regress-release2
powershell.exe -NoProfile -ExecutionPolicy Bypass -File audit\run\m7\run_regressions.ps1
# 6) 单测
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\test_frame_exchange.ps1 -OutDir audit\run\m7
```

- 证据位置：`audit\run\frame\<RunId>\<Config>\single\queue\<T15|T16>\manifest.json` 与 stdout/stderr；`audit\run\m7\*.log`、`audit\run\m7\regression_summary.txt`、`audit\run\m7\mt-golden-<cfg>.md`。
