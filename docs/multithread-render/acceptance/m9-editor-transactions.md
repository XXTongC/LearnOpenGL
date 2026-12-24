# M9 记录 · 编辑器手势票据、跨线程场景事务与预览代次（2026-12-25）

> 仓库 `C:\Code\CodeOfC++\OpenGL_test\text2-refactor`，分支 `codex/multithread-render`；文档工作副本 `C:\Users\asus\Desktop\works\Render\multithread-render`（同步到仓库 `docs/multithread-render/`）。基线 `HEAD = 77b85ee docs(frame): 回填 M8 提交号`（M8 关闭）。本阶段提交 `2530731`（`feat(editor): 绑定交付帧并跨线程切换场景`）。
>
> 关联：[M8 记录](m8-runtime-thread.md)、[D16](../docs/04-decisions.md)、[D18](../docs/04-decisions.md)、[M9 问题记录](../docs/05-issues.md)、[T18–T20 矩阵](../docs/06-verification.md)、[C04–C06](../docs/07-interface-contracts.md)、[09 编辑器与代次](../docs/09-editor-and-lifetime.md)、[计划 M9](../docs/03-plan-and-progress.md)。

## 运行身份

| 项 | 值 |
|---|---|
| 仓库 HEAD（提交前） | `77b85ee`；M9 改动：11 个已跟踪文件修改（`git diff --stat -- . ':!docs'` 合计 +1132/−49）+ 13 个新增文件（7661 行）；`?? project.ini` 不入库 |
| Release 可执行 | `x64\Release\text2.exe`，SHA-256 `24913D9E0B9BA494FA1F76DBA198D8A154D0FD384D8A4BF9D0138EA8D72BFB6E`，17190912 B，2026-12-25 02:00:26 构建（`audit\run\m9\build_release.log`） |
| Debug 可执行 | `x64\Debug\text2.exe`，SHA-256 `3A6AD739E8E3CFFF058011283D6C468272A534F3D24E44103A2FE519DDAF9A24`，40157184 B，2026-12-25 01:55:24 构建（02:02 复跑 `build_locked.ps1 -Configuration Debug` 判定 up-to-date） |
| 驱动 | `tools\verify_frame_pipeline.ps1` 1405 行：`-Modes editor`（T18/T19/T20）、`-Execution single\|threaded`（threaded 对 `runtime` 与 `editor` 开放；`both` 仍 exit=2）、`-Subcases T18/<子断言>`、`T19/<子断言>`、`T20/<子断言>`；`-EvidenceOnly` 追加 `test_editor_evidence.ps1` |
| 证据校验 | `tools\editor_evidence.psm1` 485 行；`tools\test_editor_evidence.ps1` 408 行，232 checks 全过 |
| 机器 / GL | LAPTOP-VGABM6H2，Windows，1280×720；OpenGL 4.6 core（hidden GLFW 窗口） |
| 证据根 | `audit\run\frame\m9-editor-{release,debug}\`（single）、`m9-editor-threaded-{release,debug}\`（threaded）、`m9-regress-release\`、`m9-t24-release\`；日志 `audit\run\m9\*.log`；回归汇总 `audit\run\m9\regression_summary.txt` |

## 关联 T 号

- **T18 `editor/pick`**（7 子断言，`-Execution single|threaded`）：`press-pins-ticket`、`moving-hit`、`box-hit`、`stale-projection`、`same-id-reuse`、`no-first-frame`、`miss-clears`。
- **T19 `editor/reload`**（7 子断言，`-Execution single|threaded`）：`prepare-failure`、`edit-during-prepare`、`duplicate-submit`、`late-old-receipt`、`post-commit-failure`、`post-swap`、`first-swap-gate`。
- **T20 `editor/preview`**（8 子断言，`-Execution single|threaded`）：`clock-freeze`、`param-change`、`apply`、`save-reopen`、`undo-redo`、`f5-cancel`、`f5-confirm`、`switch-100`。
- 复核覆盖：T01–T16、T17、T21、T22（全量 Release `m9-regress-release`）；T24/write-fail（Release）；证据自测；旧路径回归 PBR/Scene/VFX/Golden 双配置。

## 0. 结论摘要

1. **编辑器手势绑定交付帧**：`tools\editor\EditorInputRouter` 在按下时对 `PickFrame`（`frameId`、`documentGeneration`、`contentRect`、`viewMatrix`、`projectionMatrix`、`contentKey`、`projectionVersion` 加 M9 的 `sceneEpoch`/`surfaceEpoch`/`publicationSeq`/`stateRevision`/`operationSerial`）做手势快照并分配 `gestureId`；按下、移动、抬起、取消、滚轮全部事件带同一票据；`takePendingEvents()` 交出取消/滚轮等事件；`invalidatePickFrame()` 只取消 PendingClick/BoxDrag 并在同一数组产生带票据的 `Cancelled` 事件，不丢手势外事件。
2. **无对象指针的冻结候选**：`tools\editor\FrozenPick.h`（36 行，纯值类型，不含 `shared_ptr`/指针）、`EditorPicking.h` 新增 `FrozenPickCandidate/FrozenPickSet/FrozenPickHit/FrozenPickResult`；`collectFrozenPickCandidates(scene, frame, hostOrder)` 按宿主 DFS 先序冻结世界矩阵、模型局部包围盒、稳定键、generation、投影参数与票据；`pickNearestFrozen`/`pickBoxFrozen` 按冻结几何解算（点击/框选都按按下时几何）；`resolveFrozenKeysLive(pickSet, scene, generation, liveCandidates)` 仅在当前代回查当前对象（`degraded`/`old-generation`/`missing` 细分拒绝原因）。
3. **T18 通过**：`press-pins-ticket` 中按住 41 帧输入、42 帧交付、抬起仍用 **41 帧**投影/候选与票据且命中 101；`moving-hit` 只改模拟变换不改提交版本，原射线在新位置不命中而按下几何命中 102 并选中；`box-hit` 框选按 41 冻结几何（101+103，不含 42 才移动来的 102）；`stale-projection` 仅改 `projectionVersion` → 旧记录 `StalePick`/`StaleProjection` 拒绝且选择保持 103，新矩阵下 101 可选中；`same-id-reuse` 换景/重载后旧记录 `Stale`（`document-generation`/`old-generation`），新代同 ID 102 可命中；`no-first-frame` 无交付帧时无手势、无点击（`pin_NoDeliveredFrame`）；`miss-clears` 普通空点清选择、Ctrl 空点保留、过期记录拒绝且保留。
4. **T19 通过**：`prepare-failure` 20/20 保留旧文档；`edit-during-prepare` 等待期编辑被识别为陈旧候选但以最新 stamp 提交（`staleRejects=20,commits=20`）；`duplicate-submit` 20/20 只提交一次；`late-old-receipt` 100 次替换中旧代迟到回执 100 次被拒绝、`ownersLive=1`；`post-commit-failure` 后置回调抛异常 → `CommittedWithWarning`、保留新代并隔离输入、下次干净提交清隔离；`post-swap` 在 `beginPlay` 修改新世界相机或新增对象后首包按最终 stamp 重冻、注入投影失败仍保留新代并隔离输入、无二次 commit；`first-swap-gate` 首包未换出前不提交、不激活旧记录。
5. **T20 通过**：预览期正式时钟冻结/恢复（`formal=3,preview=10,resume=7`）；参数变更即更新预览（`params=3`）；应用后 `stateRevision+1` 且 Undo/Redo 均有效；保存/重开不含瞬态预览值（`savedTick=7,reopenedContent_authoritative`）；F5 取消保留预览；F5 确认结束预览并拒绝迟到旧预览帧；`switch-100` 9 个预览跟随者在 100 次切景中无跨代残影且旧代帧全部被拒绝（threaded 下以栅栏驱动真实 `FrameExchange`，避免旧代帧被取消引起误判）。
6. **线程与归属**：`EditorInputRouter` 的按下/抬起/取消/滚轮事件在真实 `FrameExchange` 的 single 与 threaded 两种消费形态下通过 T18（7 场景各自独立 `GtSession`）；T19/T20 的 20 轮场景断言与 single 观测同值；`threaded` 仅 `runtime` 与 `editor` 两个验证模式开放，生产编辑器主循环与 `Application` 启动/关闭链仍未迁移（M10）。
7. **验证全绿**：T18/T19/T20 在 single/threaded × Release/Debug 均 `Ok`（`m9-editor-release`、`m9-editor-threaded-release`、`m9-editor-debug`、`m9-editor-threaded-debug`，exit 0）；全量 Release `m9-regress-release` T01–T22 全 Ok；`-EvidenceOnly` 通过；T24/write-fail 通过；单测 `test_frame_exchange` 1032 checks、`test_display_history` 462 checks、`test_editor_evidence` 232 checks；回归 PBR 34/34×2、Scene 44 次/配置×2、VFX 104/104×2、Golden 3 模式×2（两配置 SHA 一致）。**M9 关闭**（M10 为独立验收阶段）。
8. **边界**：M9 交付的是“编辑器手势/事务/预览的代次协议 + GT 侧编辑逻辑 + 验证 harness”，**尚未把生产 `Application`/`RuntimeFrameRunner`/`RuntimeEditorLifecycle` 主循环切换到 threaded 执行**，也未替换旧 `RuntimeApplicationStartupLifecycle`/`RuntimeGraphicsLifecycle`/`RuntimeApplicationShutdown*` 的壳拆分；`--render-execution=both`、T23 与 T24 其余项归 M10。

## 1. 设计

### 1.1 `RuntimeDisplayHistory`（交付帧与拾取记录）

- `application/RuntimeDisplayHistory.h`（168 行）/ `.cpp`（512 行）：每个已交付票据对应的**不可变拾取记录**（`frameId`、`sceneEpoch`、`surfaceEpoch`、`publicationSeq`、`stateRevision`、`operationSerial`、`documentGeneration`、`projectionVersion`、`viewMatrix`/`projectionMatrix`、`contentRect`/`contentKey`、`PickFrame` 快照与冻结候选引用）与历史保留（有界、按交付序）；旧代记录不会被新代复用（`same-id-reuse`、`late-old-receipt` 依赖）。
- 手势按下时捕获当前 `PickFrame` 的票据与快照；`resolveFrozenKeysLive` 只在当前代/当前交付状态下把冻结键回查为当前对象，`degraded`/`old-generation`/`missing` 明确区分；过期记录只返回 `Stale`/`Invalid`，绝不清选择。

### 1.2 `EditorInputRouter` / `EditorPicking` 手势与冻结候选

- `EditorPointerEvent` 增 `gestureId` 与票据字段（同 `PickFrame`）；`EditorInputRouter` 增 `activeGestureId()`、`gestureActive()`、`gestureFrame()`、`gestureCount()`、`gestureInvalidReason()`、`takePendingEvents()`、`pendingEventCount()`；`onWheel` 在无有效手势时产生 `Cancelled` 事件进入 `routing.events`；`invalidatePickFrame()` 只取消 PendingClick/BoxDrag 并统一经 `queueCancelledEvent` 排队，不丢滚轮/其它事件。
- `FrozenPick.h`：`FrozenPickCandidate { SelectionKey key; std::array<float,16> model; Vec3 localMin, localMax; ... }`、`FrozenPickSet { frameId, worldStamp, selectionEpoch, contentRect, contentKey, view/proj 序列化、generation、projectionVersion、hostOrder、candidates }`、`FrozenPickHit`、`FrozenPickResult { status, key, t, candidateCount, testedCount, ... }`。`pickBoxFrozen` 按 41 帧矩形做保守视锥/包围盒测试；`pickNearestFrozen` 用 41 帧射线与冻结模型 AABB 求最近命中（`Invalid` 优先于 `Miss`：`invalidCandidates>0` 且无命中时 `Invalid "no-valid-candidates"`；`pickBoxFrozen` 任一候选奇异/非法 bounds → 整批 `Invalid`）。
- `EditorPicking` 的旧接口（`pickSceneAt`/`pickBox` 等）保留给旧路径；M9 新增冻结路径 `collectFrozenPickCandidates`/`pickNearestFrozen`/`pickBoxFrozen`/`resolveFrozenKeysLive`，宿主 DFS 先序 0 基 `hostOrder` 保证稳定；`EditorPicking.h` 增 `FrozenPick.h` 与前置声明以通过 g++/MSVC 双编译器。

### 1.3 `RuntimeSceneHandoff`（跨线程场景事务与代次协议）

- `application/RuntimeSceneHandoff.h`（439 行）/ `.cpp`（1058 行）：对 T19/T20 的事务协议实现（候选预备 → 世代推进/提交 → 首包冻结与首 swap 门 → 迟到旧代回执拒绝 → 后置回调异常隔离 → 预览代次/F5/撤销重做/时钟冻结）。
- 事务结果：`prepare()` 失败保留旧文档（不推进代次、不清 dirty）；预备期编辑被识别为陈旧候选，提交时以最新 stamp 重新验证（`staleRejects`）；`duplicate-submit` 只允许一次提交；`late-old-receipt` 通过世代/票据校验拒绝旧代回执并保持唯一 live owner；提交后回调抛异常 → `CommittedWithWarning` + 拾取隔离，下次干净提交清除；`post-swap`/`first-swap-gate` 保证首包基于最终世界冻结，投影失败时保留新代且隔离输入、无二次 commit。
- 预览：`PreviewToken`/预览代次与正式 `FrameTime` 分离（正式时钟在预览期冻结并在退出预览时恢复）；F5 取消保留预览、F5 确认结束预览；`switch-100` 让 9 个跟随者跨 100 次切景，旧代预览/旧回执被拒绝，正式状态无残影；应用/撤销/重做与 `stateRevision`、`savedTick`（保存不含瞬态值）一致。

### 1.4 harness 与驱动

- `application/RuntimeEditorPickVerification.h/.cpp`（24/1369 行，T18，7 子断言、各独立 `GtSession`，真实 `FrameExchange` single/threaded + 条件变量栅栏，`box=pickBoxFrozen`、`click=pickNearestFrozen`、同代 `resolveFrozenKeysLive`、`SelectionSetModel`）。
- `application/RuntimeEditorTransactionVerification.h/.cpp`（25/2024 行，T19 7 子断言 + T20 8 子断言，single/threaded，5s 安全 deadline，模拟 tick 驱动）。
- `tools\editor_evidence.psm1`（485 行）校验 `FrameRun`/`FrameConfig`/`FrameEditorSubcheck`/`FrameEditorStats`/`FrameCheck` 及执行模式、子断言集合与 stats 一致性；`tools\test_editor_evidence.ps1`（408 行、232 checks）。
- 驱动 `-Modes editor`：`Invoke-EditorCase` 传 `--verify-frame-pipeline=editor --frame-editor-case=<id> --frame-run-id=<id> --render-execution=<single|threaded> --render-sampling=exact --frame-trace=off --project=.`；manifest 含 `execution`、`subcases`、`running/contextOwner` 等 `FrameConfig` 字段、`stats`；`-Execution`：`threaded` 仅 `runtime`/`editor` 允许、`both` 在 M9 仍 exit=2（`Both execution modes are not implemented yet`）。

## 2. 新增与变更文件

| 文件 | 行数 / 变更 | 说明 |
|---|---|---|
| `application/RuntimeDisplayHistory.h` / `.cpp` | 168 / 512（新） | 交付帧与拾取记录、旧代拒绝 |
| `application/RuntimeSceneHandoff.h` / `.cpp` | 439 / 1058（新） | T19/T20 事务与预览代次 |
| `application/RuntimeEditorPickVerification.h` / `.cpp` | 24 / 1369（新） | T18 harness |
| `application/RuntimeEditorTransactionVerification.h` / `.cpp` | 25 / 2024（新） | T19/T20 harness |
| `tools/editor/FrozenPick.h` | 36（新） | 无对象指针的冻结候选值类型 |
| `tools/editor/EditorPicking.h` / `.cpp` | +66 / +652（2344） | 冻结候选、点击/框选、回查、旧接口保留 |
| `tools/editor/EditorInputRouter.h` / `.cpp` | +55 / +121（591） | 手势票据、事件队列、失效取消 |
| `tools/editor_evidence.psm1` / `test_editor_evidence.ps1` | 485 / 408（新） | 证据校验与自测（232 checks） |
| `tools/test_display_history.cpp` / `.ps1` | 981 / 132（新） | 交付历史单测（462 checks） |
| `engine/frame/FrameExchange.cpp` | +10/−3（879） | 消费者等待改普通谓词（锁内 closing_/fatal_/token/工作四条件），修 libstdc++ `stop_callback` 死锁 |
| `application/RuntimeVerification…` / `RuntimeFramePipelineVerification.h/.cpp` | +62/−7 等 | `editor` 模式、`--frame-editor-case=`、`-Execution` 解析、校验与打印 |
| `application/RuntimeApplicationEntry.cpp` | +12 | `editor` 模式分派 `runFrameEditorPickVerification` / `runFrameEditorTransactionVerification` |
| `tools/verify_frame_pipeline.ps1` | 1405（+114/−22） | `-Modes editor`、`Invoke-EditorCase`、`-Subcases`、`-Execution` 校验、EvidenceOnly |
| `text2.vcxproj` / `.filters` | +9 / +27 | 登记 4 个新 .cpp/.h、`FrozenPick.h` |

## 3. T18–T20 观测记录

### 3.1 T18 `editor/pick`（Release single，`m9-editor-release\Release\single\editor\T18\stdout.log`；threaded 与 Debug 同值）

| 子断言 | observed |
|---|---|
| press-pins-ticket | `press_frame41_pub0,frame42_delivered,pinned_record_frame41,click_ticket_frame41,hit_101` |
| moving-hit | `press_frame41,pinned_hit_102,frame42_same_pixel_miss,selection_102` |
| box-hit | `pinned_box_101+103,frame42_box_101+102,selection_101+103,notifications_1` |
| stale-projection | `old_matrix_B_hit_102_stale_projection_kept_103,new_matrix_B_hit_101_applied` |
| same-id-reuse | `old_record_stale_document-generation,old_key_old-generation,reloaded_hit_103_gen2,reuse_hit_102_gen2` |
| no-first-frame | `no_delivered,no_gesture_started,pin_NoDeliveredFrame,release_no_click` |
| miss-clears | `plain_miss_clears,ctrl_miss_keeps,stale_miss_rejected_keeps` |

`FrameEditorStats case=T18 subchecks=7 passed=7 failed=0 scenarios=7`；`FrameCheck id=T18 case=editor/pick execution=<ex> passed=yes`。

### 3.2 T19 `editor/reload`（Release single；threaded 与 Debug 同值）

| 子断言 | observed |
|---|---|
| prepare-failure | `iterations_20,prepareFailures_20` |
| edit-during-prepare | `iterations_20,staleRejects_20,commits_20` |
| duplicate-submit | `iterations_20,duplicateCommits_20` |
| late-old-receipt | `replacements_100,lateOld_100,ownersLive_1` |
| post-commit-failure | `iterations_20,warned_20,cleared_20` |
| post-swap | `iterations_20,firstSwaps_20` |
| first-swap-gate | `iterations_20,firstSwaps_20,nonSwapped_20` |

`FrameEditorStats case=T19 subchecks=7 passed=7 failed=0 scenarios=20`；`FrameCheck id=T19 case=editor/reload execution=<ex> passed=yes`。

### 3.3 T20 `editor/preview`（Release single；threaded 与 Debug 同值）

| 子断言 | observed |
|---|---|
| clock-freeze | `iterations_20,formal_3,preview_10,resume_7` |
| param-change | `iterations_20,params_3,previewFrames_1` |
| apply | `iterations_20,apply_stateRevision+1,undo_true,redo_true` |
| save-reopen | `iterations_20,savedTick_7,reopenedContent_authoritative` |
| undo-redo | `iterations_20,undo_3,redo_3,revisionPerStep_1` |
| f5-cancel | `iterations_20,f5Cancelled_20,previewSurvived_true` |
| f5-confirm | `iterations_20,previewsEndedByF5_20,lateOld_1` |
| switch-100 | `switches_100,followers_9,crossRejected_100` |

`FrameEditorStats case=T20 subchecks=8 passed=8 failed=0 scenarios=20`；`FrameCheck id=T20 case=editor/preview execution=<ex> passed=yes`。

## 4. 验证与回归记录

### 4.1 本阶段运行（Release `24913D9E…` / Debug `3A6AD739…`）

| 运行 | 配置 / 执行 | 结果 | 日志 |
|---|---|---|---|
| `m9-editor-release` | Release / single | `T18=Ok;T19=Ok;T20=Ok`，exit 0 | `verify_editor_release.log` |
| `m9-editor-threaded-release` | Release / threaded | `T18=Ok;T19=Ok;T20=Ok`，exit 0；manifest `execution/requested=threaded`、`contextOwner=render-thread` | `verify_editor_threaded_release.log` |
| `m9-editor-debug` | Debug / single | `T18=Ok;T19=Ok;T20=Ok`，exit 0 | `verify_editor_debug.log` |
| `m9-editor-threaded-debug` | Debug / threaded | `T18=Ok;T19=Ok;T20=Ok`，exit 0 | `verify_editor_threaded_debug.log` |
| `m9-regress-release` | Release / single，全量 | `T01=Ok;…;T16=Ok;T17=Ok;T21=Ok;T18=Ok;T19=Ok;T20=Ok;T22=Ok`，exit 0 | `verify_regress_release.log` |
| `m9-t24-release` | Release / `-Subcases T24/write-fail` | `Subcheck T24/write-fail - passed`，exit 0 | `verify_t24_release.log` |
| `m9-evidence-only` | Release / `-EvidenceOnly` | exit 0；含 `editor evidence self-test passed=yes checks=232`、`Evidence validator self-tests passed. No engine case executed.` | `evidence_only.log` |

证据目录：`audit\run\frame\m9-editor-release\Release\single\editor\{T18,T19,T20}`、`m9-editor-threaded-release\Release\threaded\editor\{…}`、`m9-editor-debug\Debug\single\editor\{…}`、`m9-editor-threaded-debug\Debug\threaded\editor\{…}`、`m9-regress-release\Release\single\…`。

### 4.2 单测与自测

| 项 | 结果 |
|---|---|
| `tools\test_frame_exchange.ps1` | 1032 checks passed（`audit\run\m9\test_frame_exchange.log`，M9 改动后于 02:28 复跑，g++ 重建） |
| `tools\test_display_history.ps1` | 462 checks passed（`audit\run\m9\test_display_history.log`） |
| `tools\test_editor_evidence.ps1` | 232 checks passed（`audit\run\m9\test_editor_evidence.log`） |
| `tools\test_queue_evidence.ps1` | 166 checks passed（M9 未改，复核） |

### 4.3 旧路径回归（`audit\run\m9\run_regressions.ps1`，8 步全 exit 0，`audit\run\m9\regression_summary.txt`）

| 步骤 | 耗时 | 结果 | 日志 |
|---|---|---|---|
| pbr-Release | 88 s | exit 0，34 模式 `Running --verify-pbr*`、0 failed、`Result: passed` | `pbr-Release.log` |
| pbr-Debug | 134 s | exit 0，34 模式、`Result: passed` | `pbr-Debug.log` |
| scene-Release | 74 s | exit 0，44 次运行、`Scene verification: passed` | `scene-Release.log` |
| scene-Debug | 127 s | exit 0，44 次运行、`Scene verification: passed` | `scene-Debug.log` |
| vfx-Release | 35 s | exit 0，5 模式 PASS（26+23+18+23+14=104/104） | `vfx-Release.log` |
| vfx-Debug | 76 s | exit 0，104/104 | `vfx-Debug.log` |
| golden-Release | 14 s | exit 0，3 模式 passed；SHA `bd56359a0ae1`/`be7a22e8e875`/`7d6f486c61d2` | `golden-Release.log`、`mt-golden-Release.md` |
| golden-Debug | 23 s | exit 0，3 模式 passed；与 Release 相同 SHA | `golden-Debug.log`、`mt-golden-Debug.md` |

## 5. 失败与修复记录（详见 [05 问题记录 M9](../docs/05-issues.md)）

| 编号 | 现象 | 根因 | 处理 |
|---|---|---|---|
| M9-1 | g++ 下 T19+T20 threaded 约 1/10 概率挂死 | `FrameExchange` 消费者等待用 `cv_.wait(lock, token, pred)`（libstdc++ `stop_callback` 注册/注销与 `requestStop`/`join` 的 `stop_source::request_stop` 互等） | `consumerLoop_` 改普通谓词 `cv_.wait(lock, [..]{ return fatal_ \|\| closing_ \|\| token.stop_requested() \|\| firstReadyIndexLocked_() != kNoSlot; })`；所有 stop 路径都先在锁内置 `closing_`/`fatal_` 再 `notify_all`；e41 复测 threaded 连续 10 次全 exit 0；MSVC 路径同语义 |
| M9-2 | save-p1 用 g++ 语法检查 `EditorPicking.h` 报按值返回类型未声明 | 头文件缺少 `PickFrame`/`EditorPickResult` 前置声明 | `EditorPicking.h` 增 `struct PickFrame; struct EditorPickResult;` 前置声明（+2 行） |
| M9-3 | save-p2 的 T18 harness MSVC C2110 | `"acquire_" + const char*` 拼接 | 改 `std::string("acquire_") + …` |
| M9-4 | 首轮 `-Modes` 未给全量模式列表时报 exit=2 | 驱动 `All-mode verification is not yet implemented`（需显式列模式） | 用显式 `-Modes baseline,trace,time,scene,view,rhi,ui,queue,runtime,editor` 重跑（`m9-regress-release`） |
| M9-5 | T20 `switch-100` threaded 偶发失败 | 旧代帧直接 `publish` 被 `FrameExchange` 的世代切换取消，harness 误判 | harness 用 `ExchangeDriver(ctx.mode,false)`（条件变量进入/放行栅栏）驱动；single/threaded 同值 |

## 6. 未测项与限制

- **生产主循环未切换**：`Application`/`RuntimeFrameRunner`/`RuntimeEditorLifecycle`/`RuntimeReloadTransaction`/`VfxPreview` 的现有 GT 主循环保持 single；M9 的编辑器协议以专用 harness（T18–T20）验证，生产接线与 `both` 执行方式、T23、T24 其余项归 M10。
- `threaded` 仅对 `runtime` 与 `editor` 两个验证模式开放；`both` 仍 exit=2；`ui`/`baseline`/`trace`/`queue` 等只支持 single。
- T19/T20 为确定性模拟场景（20 轮、安全 deadline 5s）；T20 `switch-100` 的预览跟随者与切景由 harness 栅栏驱动，未接真实 GUI 输入。
- 未做 ThreadSanitizer 等动态竞争检测（MSVC 环境不具备）；跨线程可见性由 `FrameExchange` 互斥量/条件变量与 `EditorInputRouter` 的 GT 单线程约束保证。
- 旧 `RuntimeApplicationStartupLifecycle`/`RuntimeGraphicsLifecycle`/`RuntimeApplicationShutdown*` 的壳拆分与新线程模型未在本阶段替换；`--render-execution=threaded` 仍不驱动生产窗口。

## 7. 复现

1. 构建（在 `C:\Code\CodeOfC++\OpenGL_test\text2-refactor`，需关闭占用 exe 的 `text2`）：`powershell.exe -NoProfile -ExecutionPolicy Bypass -File audit\build_locked.ps1 -Configuration Release`（Debug 同法）。
2. 编辑器验证：`powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\verify_frame_pipeline.ps1 -Configuration Release -SkipBuild -Modes editor -Cases T18,T19,T20 -Execution single -RunId m9-editor`；`-Execution` 换 `threaded`。
3. 全量：`… -Configuration Release -SkipBuild -Modes baseline,trace,time,scene,view,rhi,ui,queue,runtime,editor -RunId m9-regress`；T24：`-Modes ui -Subcases T24/write-fail`。
4. 回归：`powershell.exe -NoProfile -ExecutionPolicy Bypass -File audit\run\m9\run_regressions.ps1`（写 `audit\run\m9\regression_summary.txt`）。
5. 证据自测：`… -EvidenceOnly`（或 `tools\test_editor_evidence.ps1 -OutDir audit\run\m9`、`tools\test_display_history.ps1`、`tools\test_queue_evidence.ps1`）。
