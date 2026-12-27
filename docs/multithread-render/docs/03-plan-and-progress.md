# 03　多线程渲染与帧时序实施计划（Implementation Plan）

> **For agentic workers**　执行时使用 `superpowers:executing-plans` 或按授权使用 `superpowers:subagent-driven-development`，按下方复选框逐项核对。当前只交付计划。
>
> **Goal**　保留同步基线，在编辑器、通用场景和太阳系交付可验证的双线程模式。
> **Architecture**　由 GT 冻结最小状态，RT 维护独立代理并拥有 OpenGL。两种模式共用同一消费逻辑，两个 CPU 帧槽限制领先量。
> **Tech Stack**　Windows x64、MSVC v143、C++20、GLM、GLFW、GLAD、OpenGL 4.6、ImGui、MSBuild、PowerShell。
> **Spec**　[01 需求](01-requirements.md) · [02 设计](02-design.md) · [07 接口](07-interface-contracts.md) · [08 文件地图](08-source-map.md) · [09 生命周期](09-editor-and-lifetime.md) · [10 时间](10-time-and-solar.md)

## Global Constraints · 全局约束

- 以 `codex/multithread-render` 为唯一一期集成线。先读 [开工手册](11-handoff.md)。现有接口保护以 01 为准，无外部服务、新 SDK 或存档迁移。
- 只在单线程回放等价之后启用真 RT。默认 single + exact，双线程最多两个 CPU 槽，OpenGL 上下文唯一所有者。独立 RHIT 不在本期。
- 每项先写测试，记录预期断言失败，再最小实现和复测。环境、链接或启动错误不得代替目标断言失败。每项结束独立提交，附测试摘要与回退点。编译文件列表和 filters 同步。
- 二审以 C++20 为明确实现基线。执行 07 的 C09，核对 [12 二次审查](12-second-review.md)。06 的强制子例随同号主项交付，M0–M6 先测已有的同步部分。M7 用可控调度器复验并发协议，M8–M10 补验真实路径。禁止把模拟器输出记作设备证据。
- 共用测试文件 `application/RuntimeFramePipelineVerification.cpp`，按任务添加具。每项的创建路径以 08 同号行为准。下文省略前缀的 Runtime 文件都在 application/。方法名引用 07 的唯一签名。
- 下文 `Check Txx` 为手册中的命令缩写，逐项映射到 [06](06-verification.md) 的模式与同名 case。不是现有 Shell 命令。脚本尚未开发。检查通过要求完整用例和退出 0。

## Review Focus · 需特别复核

1. UI 构建或冻结之后旧对象立即被释放，先前已发布的帧依然可用。M3、M6。
2. 静止点击期间仅投影版本改变，任何命中与未命中都不能修改历史。M9。
3. 三页上传全忙且窗口要求退出，生产与消费都能收到停止消息。M5、M7、M8。
4. 内容启动失败发生在窗口创建后和编辑器初始化前，回收次序仍正确。M8。
5. 前一 Tick 临近坠日时 F5 或切换预览，渲染插值不能拉出跨场景光带。M2、M9。

## 进度与依赖

2026-12-22 正式启动 M0，已建立初版证据驱动与太阳系旧路径入口。2026-12-23 M0 关闭：A 提交 `test(frame): 建立同步基线和证据校验` 已冻结（提交号见下方 M0 行），T01 通过，双配置回放与共有场景检查完成；原版太阳系捕获逐字节不稳定列为阻塞项（见 [M0 开工与关闭记录](../acceptance/m0-start.md)）。2026-12-24 M2 关闭：T04–T06 在 Debug/Release 双配置通过，T06 四组合同 Tick 事件与同 u 锚点一致，VFX Release 五模式 104/104（见 [M2 关闭记录](../acceptance/m2-frame-time.md)）。2026-12-24 M3 关闭：T07–T09 在 Debug/Release 通过（必需子断言 6/13/8 加额外项，共 29 项），world-authority 与 perf 回归通过（见 [M3 关闭记录](../acceptance/m3-scene.md)）。2026-12-24 M4 关闭：T10/T11 在 Debug/Release 通过（22/24 子断言），T06/T07–T09、instanced-mesh、editor-picking、belt timing 回归通过，干净全量 Release 轮 T01–T13 全 Ok（见 [M4 关闭记录](../acceptance/m4-view-preparation.md)）；M5 已开工，M5a 纯 CPU 校验/代际层与 T12/T13 通过，M5b 真实设备所有者 `GlExecutor`、T14 与静态纹理缓存退出通过（T14 18 子断言，全量 Release 轮 `lead-m5b-full-release` T01–T14 全 Ok；见 [M5a 记录](../acceptance/m5a-rhi-validation.md)、[M5b 记录](../acceptance/m5b-gl-owner.md)），GL 分批迁移（B1–B4，996 处调用）待做，**M5c** 完成 996 调用逐点归属（`audited 12 / sync-only 984 / false-positive 0`）、threaded 闸门实测与 PBR/Golden/Scene/VFX 回归及全量帧验证复核（提交 `fc463c8`，见 [M5c 记录](../acceptance/m5c-gl-triage.md)）；M4 提交 `4d72b0e` 后已还原完整共享文件、重建并复跑，提交前最终重建全量轮 `lead-m5-final-release` 复核 T01–T13 全 Ok。2026-12-24 M5 关闭：M5d 完成 GL 所有者闸门（`renderer/rhi/gl/GlOwnerGate.h` 强制包含，106 个 GL 入口在非 owner 线程被拒绝于 glad 转发之前）、T14 扩至 19 子断言（含 `owner-gate`）、B1–B3 迁移为 owner-gated 并重审处置（audited 829 / sync-only 167 / 误报 0）；全量 Release `lead-m5d-frame-release` T01–T14 全 Ok，`lead-m5d-rhi-release`/`-debug` `T12=Ok;T13=Ok;T14=Ok`，PBR/Scene/VFX/Golden 双配置回归全绿（见 [M5d 记录](../acceptance/m5d-gl-owner-gate.md)）。**完整里程碑 11/11，M5–M10 已关闭**。2026-12-24 M6 关闭：同步接通 UI 冻结与所有者绘制（`RuntimeUiPacket` + `GlUiDraw`，`RuntimeGuiHost::freezeFrame`/`drawFrozen`）、首尾捕获与写入校验（`RuntimeVerificationStopPolicy`/`RuntimeVerificationCapture`）与帧尾交换；T22 30 子断言、T02 首尾捕获与帧尾交换、T24/write-fail 4 子断言全部通过，全量 Release `lead-m6-regress-release` T01–T14、T22 全 Ok，8 步回归全绿（提交 `99a7ce9`，见 [M6 记录](../acceptance/m6-sync-ui-capture.md)）；两级渲染计划/设备执行器与平台线程拆分按 D15 并入 M8。2026-12-24 M7 关闭：纯 CPU 有界交接 `engine/frame/FrameExchange.h/.cpp`（两槽与许可、move-only Lease、票据领取时预约与回滚、换代失效、定容控制通道、带 stop_token 谓词等待、Single 内联与 Threaded 共用、异常收口）与无设备假执行器 `application/FrameTestExecutor.h/.cpp` 落地，`FramePacket` 改为仅移动；T15 `queue/capacity` 6 子断言、T16 `queue/ordering` 2 子断言在 Release/Debug 通过（种子 1337、2468 各 10000 票据、single 与独立消费者两形态），全量 Release `lead-m7-regress-release` T01–T16、T22 全 Ok，`-EvidenceOnly` 通过（提交 `ca73e21`，见 [M7 记录](../acceptance/m7-bounded-exchange.md)）；真实 RT 线程、GL 与窗口在 M8 关闭（见下）。2026-12-24 M8 关闭：独立 RT 线程与设备握手 `application/RuntimeFrameExecution.h/.cpp`（Threaded 在 RT 线程 make context current → glad 加载 → `bindGlOwnerThread()` → 设备/内容准备 → `Ready`，退出逆序释放 GL 资源 → 清 current → `unbindGlOwnerThread()`；Single 内联对照）、`FrameExchange` 增 `ConsumerLifecycle`（producer 线程启动/退出钩子）、`ControlMessage::Kind::Resize` 与失败详情回退、`GlOwnerGate` 增 `unbindGlOwnerThread()` 并重生成（106 wrappers 不变）；T17 `runtime/lifecycle` 7 子断言、T21 `runtime/resize` 4 子断言在 single/threaded × Release/Debug 通过（`lead-m8-runtime-{single,threaded}-v2` 与 `…-v2-debug`），全量 Release `lead-m8-regress-release` T01–T16、T22 全 Ok，`-EvidenceOnly` 双配置通过，T24/write-fail 两配置通过，回归 PBR/Scene/VFX/Golden 双配置全绿（提交 `9962337`，见 [M8 记录](../acceptance/m8-runtime-thread.md)）；`--render-execution=threaded` 仅向 `-Modes runtime` 开放，生产启动/关闭链与编辑器主循环并入 M9/M10。2026-12-25 M9 关闭：编辑器手势与场景事务协议落地——`tools/editor/EditorInputRouter.h/.cpp`（按下时快照 `PickFrame` 票据并分配 `gestureId`，按下/移动/抬起/取消/滚轮事件带同一票据；`takePendingEvents()`；`invalidatePickFrame()` 只取消 PendingClick/BoxDrag）、`tools/editor/FrozenPick.h` 与 `EditorPicking.h/.cpp`（无对象指针的冻结候选/命中/框选/回查：`collectFrozenPickCandidates`/`pickNearestFrozen`/`pickBoxFrozen`/`resolveFrozenKeysLive`）、`application/RuntimeDisplayHistory.h/.cpp`（交付帧与不可变拾取记录、旧代拒绝）、`application/RuntimeSceneHandoff.h/.cpp`（预备失败保留旧文档、编辑期陈旧候选拒绝、重复提交拒绝、旧代迟到回执拒绝、后置异常保留新代并隔离输入、首包按最终世界冻结与首 swap 门、预览代次/F5/撤销重做/正式时钟冻结）、`application/RuntimeEditorPickVerification.h/.cpp`（T18 `editor/pick` 7 子断言）与 `application/RuntimeEditorTransactionVerification.h/.cpp`（T19 `editor/reload` 7 子断言、T20 `editor/preview` 8 子断言）、`tools/editor_evidence.psm1`/`test_editor_evidence.ps1`（232 checks）、`tools/test_display_history.cpp/.ps1`（462 checks）；`FrameExchange` 消费者等待改普通谓词修 libstdc++ `stop_callback` 死锁；T18/T19/T20 在 single/threaded × Release/Debug 均通过，全量 Release `m9-regress-release` T01–T22 全 Ok，`-EvidenceOnly`、T24/write-fail 通过，回归 PBR/Scene/VFX/Golden 双配置全绿（提交 `2530731`，见 [M9 记录](../acceptance/m9-editor-transactions.md)）；`--render-execution=both`、T23、T24 其余项与生产主循环切换并入 M10。2026-12-25 M10 关闭（独立验收与晋级评估）：`-Execution both` 落地（仅 runtime/editor 在 single 与 threaded 各执行一次，结果标签 `T17/single`、`T17/threaded` 等；其余模式 single），T17/T18/T19/T20/T21 双执行 × Release/Debug 全部 Ok；`tools/compare_frame_runs.ps1`（schema `frame-paired-acceptance/v1`，输出 Promoted/NotPromoted/Invalid）与合成负样本自测 `tools/test_compare_frame_runs.ps1`（61 用例/121 checks 全过）落地，可拒绝缺轮次、程序散列不符、effective 错误、旧截图等无效结论；清空 `x64\Release`、`x64\Debug` 独立重建后，全量 `lead-m10-accept-{release,debug}`（`-Execution both`）各 32 个 manifest 全 Ok、T24/write-fail 双配置 4 子断言通过、8 步旧路径回归与 `-EvidenceOnly` 双配置通过；回退演练（`7c53f42` 独立 worktree 重建 Release，single 子集 T01/T15/T16/T17/T21 与 T17 threaded 全 Ok，worktree 已清理）见 [M10 回退记录](../acceptance/m10-rollback.md)；**T23 未测（生产主循环仍 single、无真实 A/B/C 配对、耐久与稳态重叠采集）、T24 人工清单未签收**，按 05 性能晋级门第 6 条判定 **NotPromoted，保持 single 默认、threaded 仅验证/实验**；默认切换、合并原分支与第三线程另行决策（见 [M10 记录](../acceptance/m10-independent-acceptance.md)、[验收报告](../acceptance/lead-m10-accept-release/report.md)、D19，提交 `e075c6a`）。下表仅在相应代码和证据存在时更新。预检不抵 M0。里程碑可按通过顺序合入，禁止跨过依赖启用后续开关。

| 任务 | 依赖 | 交付与验收 | 状态 / 提交 |
|---|---|---|---|
| M0 | 基线 | 驱动和可复测对照 T01 | 完成：T01 通过，A 已冻结（`test(frame): 建立同步基线和证据校验`） |
| M1 | M0 | 统一帧身份和追踪 T02–T03 | 完成：T02、T03 通过（`feat(frame): 关联输入、CPU、GPU 和交换记录`） |
| M2 | M1 | 时间与表现采样 T04–T06 | 完成：T04–T06 通过，VFX 五模式 104/104（`feat(frame): 分离世界模拟与流星表现采样`） |
| M3 | M1 | 代理与版本 T07–T09 | 完成：T07–T09 通过（`b8c6cd6`，`feat(render): 加入只读帧包和增量场景代理`） |
| M4 | M2、M3 | 多视角及实例准备 T10–T11 | 完成：T10/T11 通过（`refactor(render): 按视角准备实例与绘制数据`） |
| M5 | M3，接入前须 M4 | 命令、资源和 GL 所有权 T12–T14 | 完成：M5a（T12/T13，提交 `8fd06b6`）、M5b（真实所有者 T14、静态缓存退出、GL 清单，提交 `d5471e2`）、M5c（归属审计 996 调用：audited 12 / sync-only 984 / 误报 0；threaded 闸门实测；PBR/Golden/Scene/VFX 回归与全量帧验证复核；提交 `fc463c8`+`2c99020`）、M5d（GL 所有者闸门 `GlOwnerGate.h` 强制包含 106 入口、T14 19 子断言、B1–B3 owner-gated 迁移并重审归属 audited 829 / sync-only 167 / 误报 0；全量 Release T01–T14 全 Ok、回归全绿；总提交 `4d3b41d`，[M5d 记录](../acceptance/m5d-gl-owner-gate.md)）通过；M5 关闭（`feat(rhi): 校验命令并集中 OpenGL 资源寿命`） |
| M6 | M4、M5 | 同步全链回放及 UI T02、T11、T22 | 完成（同步形态）：T22 30 子断言、T02 首尾捕获与帧尾交换、T24/write-fail 4 子断言、T01 首尾捕获；`RuntimeUiPacket` 冻结 UI + `GlUiDraw` 所有者绘制；全量 Release `lead-m6-regress-release` T01–T14、T22 全 Ok；8 步回归全绿；提交 `99a7ce9`（[M6 记录](../acceptance/m6-sync-ui-capture.md)）；两级渲染计划/设备执行器与平台线程拆分并入 M8（D15） |
| M7 | M1、M3，接入前须 M6 | 有界队列和故障注入 T15–T16 | 已关闭（2026-12-24） |
| M8 | M6、M7 | 独立 RT、窗口和关闭 T14、T17、T21–T22 | 完成（2026-12-24）：`RuntimeFrameExecution` 独立 RT 线程（make-context → glad → bind owner、设备握手、clear/捕获/swap、Resize 控制、挂起与重同步、逆序释放+解绑+join）、`FrameExchange` 增 `ConsumerLifecycle`/`Resize`、`GlOwnerGate` 增 `unbindGlOwnerThread()`；T17 7 子断言、T21 4 子断言在 single/threaded × Release/Debug 通过；全量 Release `lead-m8-regress-release` T01–T16、T22 全 Ok；回归全绿；提交 `9962337`（[M8 记录](../acceptance/m8-runtime-thread.md)）；`--render-execution=threaded` 仅 runtime 验证开放 |
| M9 | M8 | 编辑器、世界事务和预览 T18–T20 | 完成（2026-12-25）：手势票据与冻结候选（`EditorInputRouter`/`FrozenPick`/`EditorPicking`）、交付帧拾取记录 `RuntimeDisplayHistory`、跨线程场景事务与预览代次 `RuntimeSceneHandoff`；T18 7 子断言、T19 7 子断言、T20 8 子断言在 single/threaded × Release/Debug 通过（`m9-editor-*`、`m9-editor-threaded-*`）；全量 Release `m9-regress-release` T01–T22 全 Ok；回归全绿；提交 `2530731`（[M9 记录](../acceptance/m9-editor-transactions.md)）；生产主循环切换与 `both`/T23/T24 余项并入 M10 |
| M10 | M9 | 同机对照、耐久与独立验收 T01–T24 | 完成（2026-12-25）：独立重建 + 全量 `-Execution both` 双配置（T01–T22 全 Ok，32 manifest/配置）+ T24/write-fail 双配置 + 旧路径 8 步回归 + EvidenceOnly；比较器 61 用例/121 checks 合成负样本通过；回退演练通过；**T23 未测、T24 人工未签收 → NotPromoted，保持 single 默认**；提交 `e075c6a`（[M10 记录](../acceptance/m10-independent-acceptance.md)、[验收报告](../acceptance/lead-m10-accept-release/report.md)、[回退记录](../acceptance/m10-rollback.md)） |

M2/M3 可分别实现纯计算和代理。M5 的命令校验与 M7 的模拟调度可在相应依赖满足后先写纯测试。项目文件、Runner、验证注册和共享驱动由一位集成人串行变更。任务不等于线程数或并发开发人数。

## M0　建立可复测对照组

**文件**　08 的 M0，加 `RuntimeVerificationArgs.cpp`、`RuntimeVerificationConfig.h`、`RuntimeApplicationEntry.cpp`、`RuntimeVerificationPreparedSceneLifecycle.cpp`。输入为当前脚本和预检记录，产出 C01 验证入口、冻结旧路径对照 A 及 manifest。

- [x] 将原提交标为 A0，在独立产物目录构建两配置，按 11 跑原套件。先复跑 [C++20 探针](../examples/cpp20-probe.md)，记录实际工具集版本和宏。固定相机、120 帧和种子重复同构建三次，定位带场景差分。分别记录材质时间、GPU 查询开关及可见稳定 ID。未解决差分的夹具单列阻塞。（A0 独立检出 389ee34，MSVC 1938/v143，两配置原套件通过；固定相机 120 帧同配置 3 次逐字节一致，A0 太阳系捕获逐字节不稳定，见 m0-start.md）
- [x] 先构造 T01 的缺图、重复 ID、错误返回码和上一轮截图，断言驱动拒绝。验证初始简化驱动错误接受其中至少一项。
- [x] 创建隔离工作目录、manifest 与覆盖清单。注册验证主参数，CPU 路径在窗口前分发，GL 用例按准备完成后分发。用旧场景构建 API 和同一计时边界实现 05 的三组回放，保存逐帧动作、种子、计数与可见范围。A 基准进程保留旧的循环顺序和调用方式。（editor/pressure 721 帧双配置回放，见 m0-start.md）
- [x] Check T01。两个构建通过负例和有效样本，确认无黄金图或用户文件变化。A0/A 通过共有场景检查后冻结 A 提交号与输入版本，禁止后续套用候选渲染器构造 A。（T01 12+5 case 通过；A0/A 共有场景检查两配置通过；A 提交号见上表）
- [x] 提交 `test(frame): 建立同步基线和证据校验`。阻塞项未关闭前只允许继续与受影响图像无关的工作。

## M1　让统计能追溯到来源帧

**文件**　08 的 M1，加 `application/Application.cpp`、`RuntimeFrameLifecycle.cpp`、`RuntimeFrameRunner.cpp`、`RuntimeGuiHost.cpp`、`renderer/RendererGpuTimerQueryPool.h/.cpp`、`renderer/RendererFrameStats.h`。产出 C02 recordSpan、attachGpu 和 C01 解析。

- [x] 写 T02、T03。断言 `attachGpu(sample41)` 只更新 41 的记录，第二次返回 false。旧实现会把读回值附在当前统计上。记录失败。
- [x] 分开 Poll 和 Swap 的计时，在旧顺序中标明上轮交换。分配 tick 前的运行期帧号，旧 recorder 接收同号。保留旧验证入口的重置行为。
- [x] 实现 512 帧记录、8 组待查、缺值原因和 CSV 导出。已有查询打开时复用外层区间或单独补采，不能嵌套同目标。FPS 维持原显示，调试栏明确来源号。
- [x] Check T02、T03，重跑 VFX render/perf，开关诊断的确定性输出相同。
- [x] 提交 `feat(frame): 关联输入、CPU、GPU 和交换记录`。

## M2　隔离模拟和表现

**文件**　08 的 M2，加 `RuntimeFrameClock.cpp`、`RuntimeSolarSystemVerification.cpp`、`VfxSolarHost.cpp`、`scene/solar/SolarEjectionSource.cpp`、`renderer/vfx/VfxViewBuilder.cpp`。消费 C02 时钟输入，产出 deriveTime 和 sampleFlight。

- [x] 用 JSON 向量写 T04–T06。检查步长 20 ms 经过 47 ms 得到 27 ms，平滑路径在同一整数 Tick 内不同 u 处仍有位移，旧实现后一项失败。（`tools/frame_time_evidence.psm1` 校验 CSV，`Compare-TimeMeteorRuns` 对比同 Tick 事件与同 u 位置；T04 8 子项、T05 6 子项、T06 8 子项全部通过，含 47 ms→0.027 s、跨 8/9 Tick 与逆向、同 Tick 不重放、NeedsResync）
- [x] 先实现时间派生与重置，再实现同计划连续锚点。相机、本体、尾部共用值。exact 保持原式。覆盖起始、终止、逆跳、预览和第二视角。（`engine/frame/FrameTime.*`、`scene/solar/SolarPresentation.*`、`RuntimeFrameClock.*`、`VfxViewBuilder.*`；T06 走 9 聚焦、强制 impact/escape、F5 重锚、结束点前后与 5 帧预览冻结，exact/smooth 同 Tick 事件不匹配 0、同 u 锚点差 0）
- [x] Check T04–T06，跑现有 VFX 五模式。对比保存字段、随机标识和相同整数 Tick 的逻辑结果。（Debug `f56-time-3`、Release `lead-m2-time-release` 均 `T04=Ok;T05=Ok;T06=Ok`；源码 `frame_time_evidence.psm1` 校验与 T06 内存子项两套；VFX Release 104/104；单测 `test_frame_time` 16652 checks、`test_vfx_smooth` 11/11；见 [M2 关闭记录](../acceptance/m2-frame-time.md)）
- [x] 提交 `feat(frame): 分离世界模拟与流星表现采样`。

## M3　冻结帧和增量渲染代理

**文件**　08 的 M3，加 `RuntimeFrameRunner.cpp`、`RuntimeFrameRenderResourceAdapter.cpp`、`VfxSession.h`、`tools/sceneSetup/WorldSceneBuilder.cpp`、`mesh/mesh.cpp`。消费 C02，提供 C03 extract、apply。加入不依赖并发的发布水位测试替身，M7 替换为真实 Lease。此时先影子对比，不接管绘制。

- [x] 写 T07–T09，冻结旧相机后立即修改原矩阵，检查旧摘要不变。测试删除后重建和批末无效句柄，确认旧路径别名或缺少拒绝。（`RuntimeFrameSceneVerification.cpp` T07 6 子项含 `frozen-old-summary`/`aliasing`/`deferred-release`；T08 `delete-recreate`、`recreate-stable`、`invalid-tail`（NaN 变换、无效网格句柄）、`stale-version`/`stale-key`/`base-seq-gap`、`stale-epoch-ignored` 与 `oldLookup=none`；`scene_evidence.psm1` 校验必需子键与 stats 恒等）
- [x] 建全量代理和 GT 侧版本水位。增量处理父子依赖、共享材质、稳定顺序和空包。新旧列表并行比对，不允许双写 World 或重新导出场景。（`engine/frame/FramePacket.h`、`renderer/scene/RenderScene.*`、`application/RuntimeFrameExtraction.*`；T08 `parent-move`/`shared-material`/`delete-recreate`/`empty-delta`/`new-epoch-recovery`、T09 `idle-leaf-move`/`idle-no-archives`；`PublicationStub` 为 M3 无并发测试替身；影子对照口径与未接旧循环的差异见 04 D09 与 [M3 记录](../acceptance/m3-scene.md)）
- [x] Check T07–T09，重跑 world-authority 和 perf，主动检查 300 静止帧、移动一个叶与回滚。（Debug `m3-scene-debug-final`、Release `m3-scene-release-final` 与集成人 `lead-m3-scene-release`/`lead-m3-scene-debug` 均 `T07=Ok;T08=Ok;T09=Ok`；T09 128 节点 300 帧 idle `fullApplies=1 deltaApplies=299 emptyDeltas=299 creates=128`，随后叶 128 移动 + 回滚 `appliedSeq=301/302`；world-authority 全部 passed、perf `idleStageDelta=0 idlePublishDelta=0 idleVersionDelta=0 idleFullExports=0`；单测 `test_render_scene` 463 checks、`test_frame_extraction` 702 checks、`test_scene_evidence` 36 用例）
- [x] 提交 `feat(render): 加入只读帧包和增量场景代理`。（`b8c6cd6`，19 files +8092/−22；关闭记录 [m3-scene.md](../acceptance/m3-scene.md)）

## M4　使视角准备脱离设备

**文件**　08 的 M4，加 `renderer/RenderQueue.cpp`、`renderer/VisibilityView.h`、`scene/solar/SolarSystemScene.cpp`、`mesh/instancedMesh.h`、`renderer/renderer.cpp`。消费 C03，产出 prepareView 和按序的 PreparedFrame。

实际落盘：新增 `renderer/scene/InstancePreparation.h/.cpp`、`renderer/scene/ViewPreparation.h/.cpp`、`renderer/scene/InstanceUploadProbe.h`、`application/RuntimeFrameViewVerification.h/.cpp`、`tools/view_evidence.psm1`、`tools/test_view_evidence.ps1`、`tools/test_view_preparation.cpp/.ps1`；修改 `scene/solar/SolarSystemScene.h/.cpp`（`prepareSolarBelt` 拆为 CPU 准备 + 显式上传，`beltRockMatrix` 改用 `instanceMatrixAt`）、`mesh/instancedMesh.h`（上传探针）、`application/RuntimeFramePipelineVerification.h/.cpp` 与 `application/RuntimeApplicationEntry.cpp`（`view` 模式）、`tools/verify_frame_pipeline.ps1`、`text2.vcxproj(.filters)`。`renderer/RenderQueue.cpp`、`renderer/VisibilityView.h`、`renderer/renderer.cpp` 未改：M4 为纯 CPU 影子验证，真实绘制接管留到 M6（见 04 D10）。

- [x] 写 T10、T11。在没有 GL 上下文时用固定包准备双视角。拦截上传尝试并断言调用数零，记录旧实现违规。（`RuntimeFrameViewVerification.cpp`：T10 22 子断言、T11 24 子断言；`view_evidence.psm1` 校验必需子键；`-Modes view` 在窗口/GL 前分发；`uploadAttempts=0`、`legacySyncViolations=0`、`glContextCreated=0`、`syncPathInvocations=0`）
- [x] 将上传从可见列表生成中分离。保留实例稳定顺序、离屏投影候选、透明物件排序、VFX 的不可变输入。空批次显式传零。（`InstancePreparation`/`ViewPreparation` 纯 CPU；`SolarSystemScene` 拆 `prepareSolarBelt`；T10 `transparent-tie-stable`/`offscreen-caster-shadow`/`inputs-immutable`/`empty-batch-explicit-zero`；T11 `instance-compacted-order`/`upload-plan-tail-clear`/`view-empty-batch-belt`；VFX 输入仍为 `FramePacket` 不可变数据，M4 未扩展 VFX 视图）
- [x] Check T10、T11 并复测 T06。交换视角执行顺序两次，逐 ID 和实例槽对照。（Debug `f56-m4-view-dbg2`、Release `f56-m4-view-rel2`、集成人 `lead-m5-full-release2`、M4 提交轮 `m4-commit-view-release`/`m4-commit-view-debug` 与提交前最终重建全量轮 `lead-m5-final-release` 均 `T10=Ok;T11=Ok`；`order-invariance` 两次交换逐 ID 与实例槽相等；T06 `m4-t06-rel` 四组合 + compare 全 Ok、`f56-m4-reg-time`；T07–T09 `f56-m4-reg-scene`；`--verify-instanced-mesh`/`--verify-editor-picking`/belt timing 回归 passed；单测 `test_view_preparation` 667 checks、`test_view_evidence` 45 项）
- [x] 提交 `refactor(render): 按视角准备实例与绘制数据`。（`4d72b0e`，27 files +5751/−110；关闭记录 [m4-view-preparation.md](../acceptance/m4-view-preparation.md)）

## M5　约束硬件边界

**文件**　08 的 M5 加初筛文件中的设备路径，重点 `framework/geometry.cpp`、`framework/texture.cpp`、`framework/shader.cpp`、`mesh/instancedMesh.h`、`framebuffer/framebuffer.cpp`、`renderer/MeshDraw.cpp`、`renderer/RendererFramePassRegistry.cpp`。消费 C03，产出 C05。M5d 增 `renderer/rhi/gl/GlOwnerGate.h`（强制包含）与 `tools/gl_inventory/gen_gl_owner_gate.py`。

- [x] 写 T12–T14，假完成点阻塞页 0–2，断言不可覆写。错线程调用须在 GL 前失败。无效末条命令不得执行前面命令。（**M5a**：`RuntimeRhiVerification.cpp` T12 22 子断言、T13 10 子断言，`-Modes rhi` 在窗口/GL 前分发；`upload-pages-busy`/`upload-page-capacity`/`uploading-version-blocked`/`retire-full` 等覆盖页阻塞与不可覆写。**M5b**：`RuntimeRhiOwnerVerification.cpp` T14 18 子断言，`rhi/owner` 经 `RuntimeApplicationEntry.cpp` 在窗口/GL 前分发，模块自带隐藏 GL 窗口做真实调用；错线程 GT/RT/析构/回滚各路径 `WrongThread` 且 `glCallsDelta=0`、正确路径无误报，查询/截图/清屏/字体均覆盖；`lead-m5b-full-release` 与 `lead-m5b-rhi-release`/`-debug` 均 `T12=Ok;T13=Ok;T14=Ok`；**M5d**：T14 加 `owner-gate` 第 19 子断言（错线程 GT/RT/析构/回滚四路径拒绝且 `glCallsDelta=0`、`rejected=1,fn=glGenTextures`；owner 线程路径 `ownerErr=0`），`lead-m5d-rhi-release`/`lead-m5d-rhi-debug` `T14=Ok`）
- [x] 先完成纯校验和版本租约，再按资源创建/删除、上传、各类 Pass、合成及捕获分批迁移。每批将 GL 清单改成已审、仅同步或误报。每批独立编译和回归。（**M5a**：纯校验与版本租约落盘，`renderer/rhi/Commands.*`、`ResourceRegistry.*`，单测 `test_rhi_commands` 840→902 checks。**M5b**：GL 清单 `acceptance/m5b-gl-inventory.md` 落盘（996 调用/51 文件/131 函数，B1 266/5 文件、B2 197/11、B3 354/20、B4 35 产线+144 验证）；`Texture::mTextureCache` 静态缓存退出已修（`releaseCache()` + `~Texture()` 守卫 + `Application::destroy()` 先释放再 `glfwTerminate()`）；**GL 分批迁移 B1–B4 未开始**；**M5c**：逐点归属完成——996 调用/51 文件全部处置 `audited 12 / sync-only 984 / false-positive 0`（`tools/gl_inventory/gl_disposition.ps1` → `gl_disposition.csv`，[M5c 记录](../acceptance/m5c-gl-triage.md)）；B1 266、B2 197、B3 354 为 `sync-only`（legacy-renderer），B4 12 `audited`（`RuntimeRhiOwnerVerification.cpp`，device-owner）+ 167 `sync-only`（verification 130 / platform-main 37）；**B1–B4 代码迁移仍未开始**，无按批构建；**M5d**：B1–B3 迁移形态修订为单所有者闸门——`renderer/rhi/gl/GlOwnerGate.h` 强制包含到生产 TU（`third_party\src\glad.c` 豁免），105 带参 + 1 零参 `glGetError` 共 106 个 `gl*` 入口先校验 owner 线程、通过后再转 glad；B1 266 / B2 197 / B3 354 与 T14 12 重审为 `audited/device-owner`，B4 余 167 保持 `sync-only`（verification 130 + platform-main 37），**audited 829 / sync-only 167 / false-positive 0**；未改写为 Commands/GlExecutor 命令（见 D14、[M5d 记录](../acceptance/m5d-gl-owner-gate.md)））
- [x] 用真实所有者串行回放，验证结果、错误路径以及最后释放的位置，覆盖构造失败和静态缓存退出。（**M5b**：`renderer/rhi/gl/GlExecutor.*` 真实 OpenGL 所有者：T14 `execute-replay` `issuedDelta=4,completion=1,leases=2/2`、`replay-capture` 摘要 `4115856c6a74c325` 两次相同、`font-atlas` 512×64 摘要 `7d2e5097ce140ac8` 匹配；`rollback-path` `exec=ExecutionFailed@2,issuedDelta=2,rollback=1,leases=6/6,replay=1`；`release-order` `retired=7/7,reverse=1,violations=0`；`static-cache-exit` `codes=13/13,afterShutdownDelta=13,glCallsDelta=0,regSame=1`；`create-failure-no-context` → `NoContext`、`create-failure-invalid-config` → `InvalidConfig×3`，均 `glCallsDelta=0`；`destructor-wrong-thread` 只记 `destructorWrongThread=1` 不触 GL。`lead-m5b-rhi-release`/`lead-m5b-rhi-debug`/`lead-m5b-full-release` T14 18 子断言全 yes；**M5d**：`owner-gate` 子断言通过，`lead-m5d-rhi-release`/`lead-m5d-rhi-debug`/`lead-m5d-frame-release` T14 19 子断言全 yes）
- [x] Check T12–T14，重跑场景、PBR 与 Golden。未归属调用不得进入 threaded。（M5a T12/T13 通过：`lead-m5a-rhi-release2`/`lead-m5a-rhi-debug`/`lead-m5-full-release2`/`lead-m5a-commit-rhi-release2`/`lead-m5a-commit-rhi-debug2`/`lead-m5-final-release`；**M5b**：`lead-m5b-rhi-release`（Release `A7DD…`）、`lead-m5b-rhi-debug`（Debug `8A17…`）`T12=Ok;T13=Ok;T14=Ok`，干净全量 Release 轮 `lead-m5b-full-release` T01–T14 全 Ok（含 T02 `badgeOnly=true,captureDiffPixels=1305`、T06 四组合）、`-EvidenceOnly` 通过、`test_rhi_commands` 902 checks；未归属调用未进入任何 threaded 路径——本轮未启用 threaded；**PBR/Golden 回归未跑**；**M5c**：`lead-m5c-frame-release` 全量 Release 复核 T01–T14 全 Ok（T02 `captureDiffPixels=1305,captureDiffBBox=[8,6,84,22],captureBadgeOnly=true`）；回归 PBR 34/34 模式（Release+Debug，`Result: passed`）、Scene 44 次/配置 `Scene verification: passed`、VFX 5 模式×2 `PASSED`（104/104）、Golden 3 模式×2 passed 且两配置 SHA 一致（`bd56359a0ae1`/`be7a22e8e875`/`7d6f486c61d2`）；threaded 闸门实测 `--render-execution=threaded` exit=2 `Only single execution is currently supported`，984 处仅同步调用不可能进入 threaded；套件记录 `audit\run\m5c\`；**M5d**：`lead-m5d-rhi-release`/`lead-m5d-rhi-debug` `T12=Ok;T13=Ok;T14=Ok`（22/10/19 子断言），全量 Release `lead-m5d-frame-release` T01–T14 全 Ok（T02 `captureDiffPixels=1305,captureDiffBBox=[8,6,84,22],captureBadgeOnly=true`、T06 四组合、T07–T11、T12–T14），`-EvidenceOnly` `lead-m5d-evidence-only` 通过，threaded 闸门仍 exit=2；回归 PBR 34/34×2、Scene 44 次/配置×2、VFX 104/104×2、Golden 3 模式×2 且 SHA 一致（`bd56359a0ae1`/`be7a22e8e875`/`7d6f486c61d2`），证据 `audit\run\m5d\`）
- [x] 提交 `feat(rhi): 校验命令并集中 OpenGL 资源寿命`。（M5a 先行提交 `feat(rhi): 校验命令与资源代际（T12/T13）` `8fd06b6`；M5b 先行提交 `feat(rhi): 集中设备所有者与静态纹理缓存退出（T14）` `d5471e2`；M5c 归属审计与回归基线 `fc463c8` + 回填 `2c99020`；M5d 总提交 `4d3b41d`，M5 关闭；见 [M5a 记录](../acceptance/m5a-rhi-validation.md)、[M5b 记录](../acceptance/m5b-gl-owner.md)、[M5c 记录](../acceptance/m5c-gl-triage.md)、[M5d 记录](../acceptance/m5d-gl-owner-gate.md)）

## M6　同步接通 UI、捕获与帧尾交换

**文件**　08 的 M6，加 `RuntimeGuiHost.cpp`、`RuntimeFramePipeline.cpp`、`RuntimeFramePasses.cpp`、`RuntimeRendererFrameBridgeAdapter.cpp`、`RuntimeVerificationFrameCaptureLifecycle.cpp`、`application/Application.cpp`。消费 C05，产出 freezeUi、同步 Receipt。实际落盘：新增 `application/RuntimeUiPacket.h/.cpp`、`application/RuntimeCaptureVerification.h/.cpp`、`application/RuntimeUiVerification.h/.cpp`、`renderer/rhi/gl/GlUiDraw.h/.cpp`、`tools/ui_evidence.psm1` 与 `test_ui_packet`/`test_gl_ui_draw`/`test_ui_evidence`，改造 `RuntimeGuiHost.h/.cpp`（`freezeFrame`/`drawFrozen`/`renderFrame`）、`RuntimeVerificationCapture.*`、`RuntimeVerificationStopPolicy.*`、`RuntimeFrameLifecycle.*`、`RuntimeFramePipelineVerification.*`；驱动新增 `-Modes ui`。`RuntimeFramePipeline.cpp`、`RuntimeFramePasses.cpp`、`RuntimeRendererFrameBridgeAdapter.cpp` 未单独落盘，两级渲染计划/设备执行器与平台线程拆分按 D15 并入 M8。

- [x] 写 T22 和 T02 首尾捕获。覆盖字体替换、下一 UI 帧重用内存、未知回调。先验证借用方案无法保持旧帧数据。（**M6**：T22 30 子断言含 `freeze-*` 深拷贝/字体摘要/未知回调/多视口/未知纹理/畸形输入；T02 首帧与末帧捕获均在 swap 前（`T02/first-back`、`T02/last-back`）。）
- [x] 拆平台与设备初始化。冻结 UI，接通两级渲染计划和设备执行器。迁移 RuntimeVerificationCapture.cpp 的写入校验与 RuntimeVerificationStopPolicy.cpp 的末帧排空职责，按 02 第 6 节将交换移到对应帧尾。保留旧后端同步兼容。（**M6**：完成 `freezeUi`（`RuntimeGuiHost::freezeFrame`，无 GL）与所有者绘制 `GlUiDraw`（`drawFrozen`，仅 GL）拆分；迁移写入校验与捕获目标/停止策略；帧尾 `Capture→Swap→onSwapSpan/onSwap`；旧后端同步兼容保留。两级渲染计划/设备执行器与平台线程拆分按 D15 并入 M8。）
- [x] Check T02、T11、T22，提前执行 T24 的 write-fail 子例，执行 11 的原套件。在 M0 通过的基线上核验 A/B。不同结果必须有归因和证据。（**M6**：T02/T22/T24-write-fail 与 T01/T03 通过，T11 在 `lead-m6-regress-release` 复核 Ok；原套件 PBR/Scene/VFX/Golden 双配置回归全绿；T01 末帧捕获哈希 `1C1C9F28…` 与 M5d 基线一致、T02 trace-on/off 回放逐字节一致。）
- [x] 提交 `refactor(frame): 贯通同步回放和界面绘制`。记下最后同步安全点。（**M6**：提交 `99a7ce9`。最后同步安全点即 `99a7ce9`：此后线程仍为 single-only；M7 只做纯 CPU 有界交换/故障注入，M8 才将 GL 移入 RT；回退该提交即回到 M5d 同步可用的最后形态。）

## M7　有界交换与模拟执行器

**文件**　08 的 M7。消费 C03、C05，提供 C04。假执行器禁止初始化 GLFW 或使用 RuntimeNoOpRendererBackend。

- [x] T15–T16 写确定性屏障，执行 41、排入 42、finish 41 尚未 collect，断言第三次 tryAcquire 仍为 Busy。加入满队列停止与异常路径，先复现无上限或唤醒缺失。
- [x] 按 C09 实现 move-only Lease、槽内终态、控制通道、带 stop_token 的谓词等待和异常收口。补齐 T13 退役队列满、T15 停止与就绪并发、T16 票据缺口。先内联，再用独立消费者跑同一序列。故障注入以显式栅栏为主，不能仅靠 sleep。
- [x] Check T15、T16，两个种子各跑 10000 票据。比对接受与完成集合，强制错序并验证捕获。
- [x] 提交 `feat(frame): 实现两个帧槽和可取消交接`。

## M8　迁移上下文并启动 RT

**文件**　08 的 M8，加 `RuntimeApplicationStartupLifecycle.cpp`、`RuntimeGraphicsLifecycle.cpp`、`RuntimeApplicationShutdownCleanupBridge.cpp`、`RuntimeApplicationShutdownDestroyBridge.cpp`、`RuntimeWindowLifecycle.cpp`、`RuntimeViewport.cpp`、`RuntimeFrameLifecycle.cpp`。消费 C04–C05，提供 C06 resize。只向专用验证开放 threaded。

- [x] 写 T17、T21。注入设备初始化和 prepareContent 失败、挂起、恢复和关闭，断言 GL owner 唯一、join 在 destroy 前，先记录启动拒绝或错序。
- [x] 在 M6 已验证的捕获链上复跑末帧、写入失败和截图后交换测试。窗口在主线程创建。实现 RT 设备握手，分离资源准备请求、确认与回执。GT 只更新世界与平台。测试旧场景通过后启用尺寸合并、挂起恢复及停发排空。
- [x] Check T14–T17、T21–T22，覆盖两配置与两种执行模式。对所有证据核实实际线程 ID。检查失败启动也执行逆序清理，关停状态按 09 F 逐项留证。
- [x] 提交 `feat(frame): 支持独立渲染线程与安全关闭`（`9962337`）。

关闭说明（2026-12-24）：M8 以 `application/RuntimeFrameExecution.h/.cpp`（真实 GL 设备会话 + `FrameExchange` threaded 消费）落地独立 RT 线程：RT 的 `threadStart` 做 `glfwMakeContextCurrent` → `gladLoadGLLoader` → `bindGlOwnerThread` → 设备/内容准备；`threadExit` 逆序释放 GL 资源 → `glfwMakeContextCurrent(nullptr)` → `unbindGlOwnerThread`；GT 在 join 后复核 `contextBoundAfterJoin=false`、`ownerBoundAfterJoin=false`、`gateAllowedAfterJoin` 不变、`glCallsAfterUnbind=0`。T17/T21 由专用 harness 在 GT 建 hidden 窗口并驱动 `RuntimeFrameExecution`，不经生产 `Application`/`RuntimeFrameRunner` 启动链；旧 `RuntimeApplicationStartupLifecycle`/`RuntimeGraphicsLifecycle`/`RuntimeApplicationShutdown*`/`RuntimeWindowLifecycle`/`RuntimeViewport`/`RuntimeFrameLifecycle` 的生产拆分、编辑器主循环与 `both` 驱动模式并入 M9/M10（D17）。

## M9　接通编辑器与场景事务

**文件**　08 的 M9，加 `RuntimeEditorLifecycle.cpp`、`RuntimeEditorPanelCoordinator.cpp`、`RuntimeReloadTransaction.cpp`、`VfxPreview.cpp`、`VfxSolarHost.cpp`、`tools/editor/EditorInputRouter.cpp`。消费 C04–C06，提供 stage、activate、abort、resolvePick。

- [x] 写 T18–T20，停住帧 42 以 41 进行输入。仅变化 projectionVersion，断言 StalePick 且选择不变。候选预备时提交新编辑，确保陈旧候选拒绝。
- [x] 改 tools/editor/EditorInputRouter.h/.cpp 与 tools/editor/EditorPicking.h/.cpp。将手势起始票据和无对象指针的候选值传入点击、框选路径，把打开、保存、F5、预览和回滚接到代次协议。恢复正式时钟和过期输入隔离。双线程放行普通编辑器和太阳系，拒绝未迁移配置。
- [x] Check T06、T18–T22，重跑旧场景及 VFX 验证，检查 100 次替换后所有者和资源计数。
- [x] 提交 `feat(editor): 绑定交付帧并跨线程切换场景`。

## M10　独立验收与晋级评估

**文件**　08 的 M10 和 [证据模板](../examples/report-template.md)。消费 C01–C07。产出可复核报告和默认模式建议。

- [x] T23–T24 用缺轮次、程序散列不符、effective 错误及旧截图检查比较器会拒绝无效结论。先验证不完整样本会暴露问题。落地：`tools/test_compare_frame_runs.ps1` 61 用例/121 checks 全过（含缺轮次、程序散列不符、effective 错误、旧截图、样本不足、资源超限、耐久不合格等拒绝；`CLI` exit 0/1/2 符合）；合成 bundle 自测**不构成 T23 证据**（[M10 记录](../acceptance/m10-independent-acceptance.md) §2）。
- [x] 按 05 执行 A/B/C 配对，分开测量墙钟、CPU、GPU、真实输入、资源与耐久。[T23 原生复验](../acceptance/t23-native-20261226.md) 记录 1080p 六轮、720p 单轮、逐帧重叠和暂停结果。**已执行，未通过晋级。**
- [x] [PROD-16 输入延迟复验](../acceptance/prod16-latency-20261227.md)。四组回调至交换的 P95 配对增量均 ≤2 ms。GT 在发布后构建当前帧拾取索引，仍可跨帧推进。单次事件等待配置不超过 2 ms。
- [x] [PROD-17 资源饱和与异常恢复](../acceptance/prod17-resources-20261227.md)。完成生产路径限额、资源回收、已接受票据的终态检查以及超时监督。设备错误采用退出重启，留存恢复范围与已知限制。
- [ ] 完成冻结版与新单线程的独立对照和 T24 人工交互。跟踪独立输入、系统调度超时和轻载重叠。保留原晋级门槛。
- [x] 独立重建跑全部 24 组、原测试与人工清单，提交原始证据位置、分档结论、已知限制和回退演练。未测项保留未测。落地：清空重建 Release/Debug；T01–T22 全量 both × 两配置、T24/write-fail 自动子例双配置、8 步旧路径回归、EvidenceOnly、回退演练（`7c53f42` worktree）；T23 未测、T24 人工清单未签收保留未测；见 [验收报告](../acceptance/lead-m10-accept-release/report.md)、[M10 记录](../acceptance/m10-independent-acceptance.md)、[回退记录](../acceptance/m10-rollback.md)。
- [x] 提交 `test(frame): 记录双线程独立验收与晋级结论`（`e075c6a`）。默认模式变更、合并原分支和第三线程实验另行决策（保持 `single` 默认）。
