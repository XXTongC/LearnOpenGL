# M1 关闭记录 · 帧身份与追踪（2026-12-23）

[计划](../docs/03-plan-and-progress.md) · [验收](../docs/06-verification.md) · [M0 记录](m0-start.md)

## 运行身份

- 开发线 `codex/multithread-render`；前一通过提交 `4f5f5ff`（M0，`test(frame): 建立同步基线和证据校验`）。M1 提交 `feat(frame): 关联输入、CPU、GPU 和交换记录`（提交号见 [03 进度表](../docs/03-plan-and-progress.md) 的 M1 行与 git log）。
- 构建：MSBuild v143（MSVC 1938），Debug/Release x64，`text2.vcxproj`。M1 最终二进制 SHA-256：Debug `AEB4360174C5C87E07660773E291666B7A652C9AE1A4047670D8602F52409B89`，Release `D7F55C45A3FADFC93149B8D96C060A4183784672BBBD0A301BB77E9064A50B07`（见 `m1-trace-dbg-3`、`m1-trace-rel-2` 的 manifest）。
- 证据目录：`audit/run/frame/m1-trace-dbg-3/`、`m1-trace-rel-2/`、`m1-t01-dbg-2/`、`m1-t01-rel-2/`、`audit/run/vfx/verify/Release/`。原始追踪、图像与日志不入 Git。

## 修改范围

- 新增 `engine/frame/FrameTypes.h`、`engine/frame/FrameTrace.h/.cpp`：C02 的 `Ticket`、`Stamp`、`FrameTime`、`FrameHeader`、`TraceSpan`、`GpuSample`、`TraceFrame`、`TraceCounters`；`FrameTrace` 实现 512 帧记录、8 组待查、缺值原因（`frame-expired`、`pending-limit`、`shutdown` 等）、CSV 导出，关闭时把 pending 标为 Missing。`tools/test_frame_trace.cpp`、`tools/test_frame_trace.ps1` 覆盖晚到 GPU、重复/未知/过期、8 组上限、512 帧逐出与归档、Off/校验规则。
- C01：`application/RuntimeVerificationArgs.cpp`、`RuntimeVerificationConfig.h` 解析 `--frame-trace=off|cpu|gpu`、`--verify-frame-pipeline=trace`、`--render-execution`、`--render-sampling`；`RuntimeApplicationEntry.cpp` 启动日志输出 requested/effective/sampling/trace/backend/contextOwner/fixture。
- 运行时：`application/Application.h/.cpp` 分离 `shouldClose`/`pollEvents`/`update`；`RuntimeFrameLifecycle.cpp` 分开 Poll 与 Swap 计时（旧顺序 Swap 标 `presents-previous-frame`，末帧 `presents-final-frame`），tick 前分配运行期帧号；`RuntimeFrameRunner.h/.cpp` 记录 InputBatch/World/Extract/Publish/Prepare/UI 各段，旧 `RuntimeFrameDisplayRecorder` 接收同一运行期帧号（VFX frameId 同号），GPU 追踪时打开 `rendererGpuTimingEnabled`；`RuntimeGuiHost.h/.cpp` 画带 frameId 的角标并显示 GPU 来源帧号；`RuntimeEditorLifecycle.cpp` 传递 GPU 来源帧号；`RuntimeVerificationFrameCaptureLifecycle.cpp` 记录 Capture span；`RuntimeFramePipelineVerification.h/.cpp` 实现 trace 模式、Poll/Swap/Receipt/Capture 记录、T02/T03 检查与子例输出。
- 渲染器：`renderer/RendererGpuTimerQueryPool.h/.cpp` 按来源帧 `expectGpu`/`attachGpu` 回填并记录 `readAtFrame` 与缺失原因；`RendererFrameStats.h` 增加 `cpuFrameId`、`rendererGpuSourceFrameId`、`vfxGpuSourceFrameId`；`RendererFramePassRegistry.cpp`、`renderer.cpp`、`VfxRenderer.cpp` 在 GPU 追踪时按来源帧发出查询；`tools/editor/RendererFrameStatsPanel.cpp` 显示 CPU Frame、GPU Source Frame、VFX GPU Source Frame（FPS 维持原显示）。
- 驱动与校验：`tools/verify_frame_pipeline.ps1` 支持 trace 模式、T02 trace-off 对照、T03 单元测试与子例；`tools/frame_trace_evidence.psm1` 校验 CSV 阶段、顺序、来源帧与缺值原因。
- 项目文件：`text2.vcxproj`、`text2.vcxproj.filters` 登记新编译单元。

## 关联 T 号

- T02 trace/order（含 T02/last-back）、T03 trace/late-gpu（含 T03/mixed-clock）。
- 回归：T01 baseline、VFX render/perf。

## 失败记录

- T02 首轮 `m1-t02-dbg-1`：`result.code=TraceOffMismatch`（replay=True、capture=False）。trace-on 捕获 `FBDBD817…` 与 trace-off 对照 `54DA3D21…` 逐字节不同。定位为角标按设计画在 trace-on 画面左上角，而对照画面不应有角标；原驱动要求捕获逐字节相同过严。修正：T02 判定改为回放事件逐字节相同，且捕获图仅在左上角角标区域有差异（1305 像素、bbox 8,6–84,22），记录 `determinism=identical-except-badge`；trace-off 对照捕获与 M0 基线一致（`54DA3D21…`）。
- 运行期 VFX 查询在下一帧读回（41→42），3 帧延迟（41→44）由 `tools/test_frame_trace.cpp` 的 `testIdentityAndLateGpu` 单元测试覆盖；T03 校验器要求每帧含 VFX 与通用 pass、Ready 行 `readAtFrame >= frameId`、Missing 行无时长且有原因。

## 成功记录

- 单元测试 `tools/test_frame_trace.ps1`：通过（`delayed source, duplicate/unknown/expired, 8 pending groups, 512 frames, shutdown and CSV`）。
- T02：Debug `m1-trace-dbg-3`、Release `m1-trace-rel-2` 通过。editor 120 帧，trace 行 1081（120×9 阶段 + 末帧 Capture）；trace-on 与 trace-off 回放散列同为 `BF49D2F7F7DB92931419018EBBCCB5D85446AC5B59A2412FDFB21830E3E4B48E`；trace-on 捕获 `FBDBD817FFBC1D96DF68BB4FC708921868B15EE4647060C584A644B7A22ECD63`，trace-off 捕获 `54DA3D218D450CFCC1F56BBA64A25BF496C1D9358301B396D0A66257A6F795F1`（与 M0 基线一致）；差分 1305 像素、bbox 8,6–84,22、仅角标；T02/last-back 通过。帧 1 的 Poll→…→Receipt→Swap 与帧 2 的 Poll 早于帧 1 Swap 的旧顺序均有记录，Swap 带 `presents-previous-frame`/`presents-final-frame` 与显示时刻。
- T03：Debug `m1-trace-dbg-3`、Release `m1-trace-rel-2` 通过。pressure 50 帧，trace 行 901、span 451、GPU 450（每帧 9 个 pass×50 帧）、Ready 441、Missing 9；每帧含 VFX 与通用 pass，Ready 行 `durationNs>0` 且 `readAtFrame>=frameId`，Missing 行无时长且有原因；T03/mixed-clock 通过；单元测试通过。
- T01 baseline：Debug `m1-t01-dbg-2`、Release `m1-t01-rel-2` 通过；捕获散列与 M0 基线一致（Debug `4D8E81CF9983C36D83864501D9930C21F1B51FEF25A90CEC2F70F27046263DB5`、Release `1C1C9F2887FA226B7E45763FA24182ADB274C3796BB12F895A79FAE8218C4BDA`）。
- VFX 回归 Release（`tools/verify_vfx.ps1 -Configuration Release -SkipBuild`）：core 26/26、render 23/23、solar 18/18、editor 23/23、perf 14/14，共 104/104 通过。
- 证据校验自测：`tools/test_frame_evidence.ps1`、`tools/test_frame_replay_evidence.ps1` 通过。

## 未测项与限制

- 真实 threaded 执行、跨时钟延迟测量、M2 及以后各项未测（按计划）。
- 固定图像夹具太阳系逐字节不稳定仍为 M0 阻塞项，未变。
- 原套件本轮只重跑 VFX Release 五模式；scene、PBR、Golden 未在本轮重跑。
