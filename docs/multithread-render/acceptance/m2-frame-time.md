# M2 关闭记录 · 时间派生与流星表现采样（2026-12-24）

[计划](../docs/03-plan-and-progress.md) · [验收](../docs/06-verification.md) · [决定](../docs/04-decisions.md) · [M1 记录](m1-trace.md)

## 运行身份

- 开发线 `codex/multithread-render`；前一通过提交 `8b362ab`（M1，`feat(frame): 关联输入、CPU、GPU 和交换记录`）。M2 提交 `feat(frame): 分离世界模拟与流星表现采样`（提交号见 [03 进度表](../docs/03-plan-and-progress.md) 的 M2 行与 git log）。
- 构建：MSBuild v143（MSVC 1938），Debug/Release x64，`text2.vcxproj`。M2 最终二进制 SHA-256：Release `58A4C9F6EBD79DA6BBDA84046CC89AF10EE90EE1DDBB08142FD5EA89B2C2C3AB`，Debug `7D4D0B77376050901BF472B74D4AAF31D147690F5DC4A0A9461A7EEDFE7215BE`。
- 证据产生时工作树为 `8b362ab` + 未提交 M2 改动（清单见各 manifest 的 `worktree` 字段）；证据先于提交产生，提交号由集成人提交后回填 03 表。机器 `LAPTOP-VGABM6H2`。
- 证据目录：Release `audit/run/frame/lead-m2-time-release/`（`Release/single/time/{T04,T05,T06/{exact-impact,exact-escape,smooth-impact,smooth-escape}}`）；Debug `audit/run/frame/f56-time-3/`。中间失败轮 `f56-t06-1`、`f56-t06-2`、`f56-t05-fix1` 保留在本机 `audit/run/frame/`。原始追踪、CSV 与日志不入 Git。

## 修改范围

- 时间派生：新增 `engine/frame/FrameTime.h`、`FrameTime.cpp`（C02 `ClockInput`/`ClockState`/`FrameTime`、`deriveTime`、`commitClockState`、`tickFromWorldTime` 等）；`engine/frame/FrameTypes.h` 的旧 `FrameTime` 移除，改为包含 `FrameTime.h`，补 raw/applied 与 0.25 上限等字段；`application/RuntimeFrameClock.h/.cpp` 增加 `tickFrame(config, input)`，每次仅提交一次时钟状态；`RuntimeFrameLifecycle.cpp` 用 `tickFrame` 替换旧推导，验证时钟（`hasVerificationFrame`，帧 1 `reset`）与 `verificationStepSeconds`（T06 为 1/90，其余 1/60）在此进入。
- 表现采样：新增 `scene/solar/SolarPresentation.h/.cpp`（`FlightAnchor`、`continuousTick`、`anchorAtTick`、`flightPlanKey`）；`scene/solar/SolarSystemScene.h/.cpp` 增加 `setSolarWorldTime`（赋值 worldTime、不二次乘 timeScale）；`renderer/vfx/VfxViewBuilder.h/.cpp` 增加 `SmoothAnchor` 头部锚点采样与视图构建；`renderer/RendererVfxFrame.h`、`renderer/renderer.cpp`、`application/VfxSession.h`、`RuntimeFrameRenderResourceAdapter.cpp` 把 `FrameExtras.smoothAnchor` 透传到渲染；`application/VfxSolarHost.h/.cpp` 增加 `setSmoothSampling`、`currentPlanKey`/`smoothAnchor` 发布、时钟原点 `clockOriginSeconds`/`clockOriginTick`、`tickAt`、`continuousTick` 查询；`RuntimeSolarSystemVerification.cpp/.h` 的相机（`updateCamera`）在 smooth 路径使用 `continuousTick` + `anchorAtTick`，并增加 T06 场景的时间线、聚焦过渡、ejection 预览/F5 重建驱动与 `finishFrameTimeScenario()`。
- 验证驱动：新增 `application/RuntimeFrameTimeVerification.h/.cpp`（T04 时钟与 T05 采样检查、`TestEjectionProvider`）、`application/RuntimeFrameTimeScenario.h/.cpp`（T06 逐帧 `FrameTimeSample` 输出、内存子项检查、CSV `out/time-meteor.csv` 写出）；`RuntimeFramePipelineVerification.h/.cpp` 增加 `request()` 访问器与 `time` 模式（`--verify-frame-pipeline=time`、`--frame-time-case=T04|T05|T06`、`--frame-time-outcome=impact|escape`、`--render-sampling=exact|smooth`）；`RuntimeVerificationArgs.cpp`、`RuntimeVerificationConfig.h` 解析上述参数；`RuntimeVerificationFrameCaptureLifecycle.cpp` 在 time 模式不调用 baseline 太阳系帧报告。
- 工具与测试：新增 `tools/frame_time_evidence.psm1`（T04/T05/T06 CSV 校验、`Compare-TimeMeteorRuns` 同 Tick 事件与同 u 位置对比）、`tools/test_frame_time.cpp/.ps1`（FrameTime + SolarPresentation 纯 CPU 单测）、`tools/test_vfx_smooth.cpp/.ps1`（VfxViewBuilder 平滑锚点单测）；`tools/verify_frame_pipeline.ps1` 增加 time 模式、T04/T05/T06 及 T06 的 2×2 运行与对比；`tools/frame_evidence.psm1` 的 `FrameCheck` 正则允许斜杠 case 名（`T04/time/clocks` 等）。
- 项目文件：`text2.vcxproj`、`text2.vcxproj.filters` 登记新编译单元。工作副本出现未跟踪的 `project.ini`（运行产物，不入提交）。

## 关联 T 号

- T04 time / clocks：`--verify-frame-pipeline=time --frame-time-case=T04`。
- T05 time / samples：`--verify-frame-pipeline=time --frame-time-case=T05`。
- T06 time / meteor：`--frame-time-case=T06` 跑 2×2（exact/smooth × impact/escape），每个 run 2600 帧，产物 `out/time-meteor.csv`，再由驱动 `Compare-TimeMeteorRuns` 对比。
- 回归：VFX 五模式（core/render/solar/editor/perf）Release；单测 `test_frame_time.ps1`、`test_vfx_smooth.ps1`。T01–T03 未在本轮重跑。

## 失败记录

- **T05 夹具在 stop tick 提前停发样本**（`f56-t05-fix1` 前的 `f56-t06-2`）：T05 在 Debug 首轮失败并连带整轮 `-Modes time` 非零。原因是 `RuntimeFrameTimeVerification.cpp` 的 `TestEjectionProvider` 只在 `tick <= kEmitThrough(8)` 发样本，而 `EffectWorld.cpp` 要求 live 非 draining slot 每步有样本；`onAfterStep` 在 tick 9 请求 Drain stop，tick 9 当步仍需样本（与 `VfxSolarHost.cpp` 的 `tick <= endTick()` 及 `RuntimeVfxCoreCases.cpp` 的约定一致）。Fix：删除 `kEmitThrough`，`sourcesAt` 改为 `tick <= kStopTick`（保留 `kStopTick = 9`）。复核 `f56-t05-fix1`：T05 4.1 s 通过，6 子项全 yes。
- **time 模式 captureFrame 误走 baseline 太阳系帧报告**（`f56-t06-1`/`f56-t06-2`）：T06 四组合 + compare 已全部 Ok，但进程退出码为 1。根因：`RuntimeVerificationFrameCaptureLifecycle.cpp` 对 fixture=solar 的 captureFrame 调用 `RuntimeSolarSystemVerification::reportBaselineFrame()`；time 模式无 baseline replay，F5 重建后 sourceIds 不匹配导致 `markFailed`。Fix：该报告仅在 `config.framePipelineBaseline && !config.framePipelineTime` 时执行。复核：`f56-time-3` 与 `lead-m2-time-release` 全套 exit 0（见下）。
- 说明：上述两次失败暴露的验证器/夹具问题已在关闭前修复；T04/T06 本身的行为未改。`RuntimeFrameTimeScenario.cpp` 的 8 个内存子项与 `frame_time_evidence.psm1` 的外部 CSV 规则两套校验互为补充。

## 成功记录

- 单元测试（纯 CPU，`-Configuration Debug`）：`tools/test_frame_time.ps1` 通过，`FrameTime tests passed (16652 checks)`；`tools/test_vfx_smooth.ps1` 通过，11/11（exact_baseline、integer_u_matches_exact、inactive_anchor_matches_exact、fractional_u_moves_head、u_between_history_points、same_time_replaces、segment_change_no_bridge、first_frame_no_history、draining_end_tick_no_core、two_views_independent、regression_zero_viewport_and_errors）。
- T04（Debug `f56-time-3`，Release `lead-m2-time-release`）：通过。`FrameTimeVectors source=vectors.json clock=5 interpolation=1 rates=5 tick240=9 advance=4`；8 子项全 yes：vectors、first-frame、clamp-025、scale-zero、pause-resume、negative-anomaly、tick-reverse、fixed-verification-clock；`FrameCheck id=T04 case=time/clocks execution=single passed=yes`，`result=Ok vectors=ok subchecks=8`；Release 用时 2.6 s，exit 0、stderr 0 字节。
- T05（Debug `f56-time-3`，Release `lead-m2-time-release`）：通过。6 子项全 yes：interpolation-47ms（20 ms 输入、47 ms 得到 0.027 s）、rates（1 s 内 60/120/144/200/240 Hz）、tick240、advance-paths（跨 8/9 Tick 与逆向）、same-tick-no-replay、resync-limit（超夹具上限返回 NeedsResync）；`FrameCheck id=T05 case=time/samples execution=single passed=yes`，`result=Ok vectors=ok subchecks=6`；Release 用时 1.9 s，exit 0、stderr 0 字节。
- T06（Debug `f56-time-3`，Release `lead-m2-time-release`）：四组合全部通过，`FrameCheck id=T06 case=time/meteor execution=single passed=yes`，8 子项全 yes：anchor-body-target、end-trail、list-exit-once、focus-9、two-views、f5-reset、preview-freeze、outcome；每个 run `FrameTimeExport path=out/time-meteor.csv ok=yes rows=2600`，`result=Ok runs: exact-impact=Ok;exact-escape=Ok;smooth-impact=Ok;smooth-escape=Ok; comparisons: impact=Ok;escape=Ok`。Release 用时 21.6 s / 22.6 s / 23.3 s / 19.6 s。核心观测（四 run 相同，仅 outcome/planKey 随 impact/escape 变）：
  - `FrameTimePlan emitTick=55 durationTicks=734 retireTick=849 outcome=impact|escape planKey=d818c3908a7c95dd(impact)|381e17883446d94c(escape)`；`plans=3`（含全零 218 行）、`anchors=1488`、`view0Rows=1112`、`view1Rows=1488`、`preview=5`。
  - 2600 帧时间线（worldTime=frame/90，tick=floor(2·frame/3+0.5)，u=2·frame/3）：focus 帧 1–729（tick 1–486，view 0，无 anchor，9 个视角各 0.9 s 过渡并 settle）；follow 帧 730–1179（tick 487–786，view 1，首个 anchorValid=1 在帧 730/tick 487）；end 帧 1180–1281（tick 787–854：tick 787–788 仍 view=1、anchorValid=1、core=1；tick 789=endTick 起 view=0、anchorValid=0、core=0、`listExitCount` 置 1；尾迹点数 62 保持到 tick 848，tick 849=retireTick 归 0，不增）；f5 帧 1282–2400（tick 855–1600；帧 1282 为 reset=1，重建重锚后新计划 `fdd823eb45dd5311`，emitTick=910、durationTicks=734、retireTick=1704，帧 1365/tick 910 起重新跟随，anchorValid=1）；preview 帧 2401–2405（tick 1600、worldTime 26.6666667 冻结、anchorValid=0）；idle 帧 2406–2600（tick 1604–1733，恢复推进，末帧 worldTime 28.8888889）。首帧 reset=1；`view=1` 仅在 follow/end/f5（帧 730–2399，共 1488 行）：follow 450、end 3、f5 1035；`view=0` 共 1112 行（focus 729、end 99、f5 84、preview 5、idle 195）。planKey 分布：全零 218 行；首计划 1191 行（帧 82–1272、tick 55–848）；F5 后新计划 1191 行（帧 1365–2555、tick 910–1703）。`listExitCount` 在 tick<789 全为 0，帧 1183（tick 789）首次为 1，此后恒为 1 至末帧。
  - 对比（`Compare-TimeMeteorRuns`，Release 与 Debug 数字一致）：impact `commonTicks=1730 eventMismatches=0 smoothShiftPairs=496 maxSmoothShift=0.75566 integerUMatches=496 maxIntegerUAnchorDelta=0`；escape `commonTicks=1730 eventMismatches=0 smoothShiftPairs=496 maxSmoothShift=1.206748 integerUMatches=496 maxIntegerUAnchorDelta=0`。同 Tick 事件与 planKey 不匹配数为 0；同 u 下 exact/smooth 锚点差为 0。exact 同 Tick 对 870、smooth 同 Tick 对 870、smooth 移 Tick 对 496。
- VFX 回归 Release（`tools/verify_vfx.ps1 -Configuration Release -SkipBuild`）：core 26/26、render 23/23、solar 18/18、editor 23/23、perf 14/14，共 104/104 通过（`audit/run/vfx/verify/Release/verify_vfx_summary.tsv`）。
- 全套 `-Modes time` exit 0（Debug `f56-time-3`，152.4 s；Release `lead-m2-time-release`）：`Frame verification Ok - T04=Ok;T05=Ok;T06=Ok`，stderr 0 字节。

## 与计划的差异和决定（详见 [04 D08](../docs/04-decisions.md)）

- **T06 固定步进 1/90 s**：计划 10.1 写固定验证步进 1/60 s；T06 需在 2600 帧内完成 9 次聚焦过渡 + 两个生命周期（含 F5 重锚）+ 5 帧预览冻结，采用 1/90 s（`verificationStepSeconds = T06 ? 1/90 : 1/60`）。T04/T05 的固定验证时钟仍为 1/60 s。worldTime 按帧号直接赋值（frame/90），tick 为 60 Hz 就近取整，无累积误差、无双重倍率。
- **view=1 的语义**：`view` 表示 `cameraState.meteor.active`（流星跟随视角），允许出现在 follow/end/f5（帧 730–2399），不再限定只在 follow；对应校验口径为 `viewZeroRows>=100 && viewOneAnchors>=10 && viewOneRows>=20 && anchorRows>=100`。`anchorValid=1` 仍只限“有效画面”：view=1 且计划 live（tick∈[emitTick,endTick]）且本体存在。
- **像素阈值**：06 矩阵写投影差 ≤0.5 像素；校验器实际门槛为 ≤0.6 像素且场景单位差 ≤2e-4（`frame_time_evidence.psm1` 的 `TimeCsvAnchorBody`/`TimeCsvFocusSettled`/`TimeCompareSameUAnchorMismatch` 等）。本轮实测同 Tick 事件、同 u 锚点差全部为 0，门槛未承压；矩阵文字未改，按 0.6 px 口径记录。
- **T05 夹具**：`TestEjectionProvider` 在 stop 请求当 Tick 仍须发样本（见失败记录）；这是夹具对 `EffectWorld` 契约的修正，不改 EffectWorld/VfxSession 行为。`VfxSession.h` 仅增加 `smoothAnchor` 字段。
- **F5 重建重锚**：帧 1282 调 `rebuildSolarScene(false, true)`：以 `committed.epochTick = host.tickAt(simSeconds)` 重锚，新计划 emitTick=910、end=1644、retire=1704；`reset` 只在帧 1 与帧 1282 为 1。
- **预览冻结**：帧 2401–2405 官方时钟停在 tick 1600/worldTime 26.6666667；帧 2406 恢复为 2406/90。校验只要求 preview→非 preview 时 `dw>0 且 dt∈[1,12]`，其余相邻帧差 1/90 且 Tick 增 0/1。
- **time 模式 captureFrame**：不执行 baseline 太阳系帧报告（replay 关闭时没有 baseline sourceIds）；T06 的视觉/统计证据来自逐帧 `FrameTimeSample` 与 `out/time-meteor.csv`，不声称捕获图像对比。
- **固定夹具**：T06 固定 `seed=2468`、首计划 epochTick=0（emitTick=55、duration=734、retire=849 由该种子与配方决定）；为覆盖强制 outcome，enabled=true 且 fallProbability=1（impact）/0（escape）。

## 复现

```
tools\verify_frame_pipeline.ps1 -Configuration Release -RunId <RunId>-time -Modes time
tools\verify_frame_pipeline.ps1 -Configuration Debug -SkipBuild -RunId <RunId>-time -Modes time
tools\verify_frame_pipeline.ps1 -Configuration Release -SkipBuild -Cases T04,T05,T06 -RunId <RunId>-time
tools\test_frame_time.ps1
tools\test_vfx_smooth.ps1
```

单 run 直接入口（`audit\run` 下）：`..\..\x64\Release\text2.exe --verify-frame-pipeline=time --frame-time-case=T06 --frame-time-outcome=impact --render-sampling=smooth --frame-baseline-fixture=solar --verify-frame-limit=2600 --frame-run-id=<id>-smooth-impact --project=.`（T06 参数由驱动拼装，见 `verify_frame_pipeline.ps1` 的 `Invoke-TimeMeteorRun`）。T06 runId 形如 `<RunId>-exact-impact`，`RunId` 须 ≤64 字符。CSV 校验与对比：`Import-Module tools\frame_time_evidence.psm1; Test-TimeMeteorCsv ...` / `Compare-TimeMeteorRuns`。

## 未测项与限制

- T01–T03 未在本轮重跑；M3 及以后（冻结包、增量代理、线程、独立 RT）未测（按计划）。
- 真实交互时钟（非固定步）、交换等待与显示延迟未测；T06 是固定验证时钟下的确定性与表现一致性验收，不等于帧率或延迟结论。
- 固定图像夹具太阳系捕获逐字节不稳定（M0 阻塞项）未在本轮复查；T06 不依赖截图。
- 合成/真实窗口：T06 在 1280×720 窗口内运行；斜杠 case 名导致 `frame_evidence.psm1` 正则更新，其余旧检查未改。
- 像素阈值按 0.6 px 口径通过（矩阵写 0.5 px），见上。
