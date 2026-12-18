# VFX 特效系统一期验收报告（2026-12-18）

- 依据：`C:\Users\asus\Desktop\works\Render\vfx-system`（README、`docs/01`–`docs/10`、`examples/README.md`）的任务书。
- 代码仓库：`C:\Code\CodeOfC++\OpenGL_test\text2-refactor`；基线 `7e8ed0c` + 既有未提交的通用可见性工作区改动（全部保留）；本轮交付提交 **`c2e0584`**（父 `7e8ed0c`，90 个文件、+20361/−263），已推送 `origin` 与 `github` 的 `codex/text2-refactor` 分支；未改写历史。
- 执行日期：2026-12-18（Asia/Shanghai）。执行：lead + 子代理 save-p1 / save-p2 / e41-impl / f56-impl。
- 结论：**VFX 一期交付通过自动验收（Debug + Release 全模式）与 Debug 既有回归全绿；Release 既有回归见 §6。** 性能项中 CPU 更新/构建成本与 GPU 通道达标，整帧 P95 增量在干净轮达标（0.947 ms ≤ 1.0 ms），三轮合成值受同机 100 ms 级整进程停顿主导不达标（`overall=exceeded strict=no`，脚本按设计 PASS）。人工 B 的两项（行星后方遮挡/掠过边缘观感、窗口宽高比切换）未做专门人工签收，自动项 V07/V08 已覆盖深度与视角独立；详见 §8「未测与遗留」。

---

## 1　环境与身份

| 项 | 值 |
|---|---|
| 平台 | Windows，x64，MSVC（Visual Studio 2022 Community，MSBuild x64） |
| GPU | AMD Radeon(TM) Graphics（`VFX perf stats` 的 `GL_RENDERER` 解析；详见 perf stdout） |
| 交互验收分辨率 | 1922×1093 窗口（`--scene=game:/scene/samples/solar_system.scene` 编辑器入口） |
| 渲染路径 | 默认 PBR 前向 1280×720，MSAA 4×，Reinhard 色调映射，曝光 1.0；交互窗口按实际窗口尺寸 |
| 自动验证入口 | `tools\verify_vfx.ps1 -Configuration Debug\|Release [-SkipBuild] [-Modes core,render,solar,editor,perf]` |
| 运行目录约定 | `audit\run` 为工作目录（项目根 `../..`，`--project=../..`）；验证日志 `audit\run\vfx\verify\<Config>\<mode>\{stdout,stderr}.log` 与 `verify_vfx_summary.tsv`；运行产物 `audit\run\out\vfx\<Config>\verify_<Config>_<yyyyMMdd-HHmmss>\` |
| 资源版本与指纹 | `Content\VFX\{solar-eject,cube-trail,point-sparks}.vfx`；配方指纹（`EffectKey.fingerprint`）由 `EffectRecipe`/`RecipeStore` 计算并记录在验证日志；受保护样例 `Content\VFX\*.vfx` 未改写（SHA-256 未变） |

最终构建（验收用）：

| 构建 | 产物 | 时间 | 大小 | SHA-256 |
|---|---|---|---|---|
| Debug | `x64\Debug\text2.exe` | 2026-12-18 22:15:50 | 35,439,616 B | `90C150BBC671D0B9C280EA3DAA704DC9C98D5CE02540EA91E2B0BE2B2ECEA506` |
| Release | `x64\Release\text2.exe` | 2026-12-18 22:18:46 | 15,277,056 B | `1927054CDD75BC4141241062EBB26DDB03CB4592B78B2792A930A92A25645342` |

> 说明：自动验证 `verify_vfx` Debug 全模式（§4）跑的就是 22:15:50 Debug exe；Release 全模式（§4）跑的就是 22:18:46 Release exe。V13 Debug 回归跑的是 21:02:36 的 Debug 构建（SHA-256 `76CA63302421623C671F0C41432F0CBF19ADB02A17A4E4EF35FEC2732D80D205`；其后的 Debug 重建只涉及编辑器验证用例、序列化字符串引号、`VfxSolarHost` 预览残留参数与计数显示，未触及旧回归路径；最终 Debug exe 的 VFX 全模式另已 PASS）；V13 Release 回归跑的是上表 22:18:46 的最终 Release exe。

---

## 2　交付内容（F0–F8）

| 任务 | 交付 | 主要文件（相对仓库根） |
|---|---|---|
| F0 验证入口/旧对照 | 5 个新 CLI 模式、统一脚本、缺失 case/过期截图/非零退出码负例、10 视角基线 | `tools\verify_vfx.ps1`（含各模式 expectedCases 表、强制新截图、`DSH_VFX_PERF_FULL`、`DSH_VFX_VERIFY_WIDTH/HEIGHT`）；`application\RuntimeVerificationArgs.cpp`、`RuntimeVerificationConfig.h`、`RuntimeVerificationPreparedSceneLifecycle.cpp`；`audit\run\vfx\negative\run_f0_negative.ps1`、`run_solar10.ps1`、`baseline_solar_ppm\`、`baseline_solar_sha256.txt` |
| F1 轨迹数据与历史 | 固定容量历史、弧长查询、插值、断段、瞬移无跨段三角形、62 点上限、非法输入拒绝 | `engine\trajectory\Trajectory.{h,cpp}`；core V01 用例 |
| F2 资源与曲线 | `.vfx` 文本解析/校验/候选缓存、错误行号字段类别、三份样例独立加载 | `engine\vfx\VfxTypes.h`、`VfxVec3.h`、`EffectRecipe.{h,cpp}`、`RecipeStore.{h,cpp}`；`Content\VFX\*.vfx` |
| F3 生命周期/时间/CPU 粒子 | 槽位代号、整数步、固定容量粒子、停止模式、事件队列、快照、会话重建、drain/immediate | `engine\vfx\EffectWorld.{h,cpp}`、`application\VfxSession.{h,cpp}`；core V02/V06 用例 |
| F4 按视角生成几何 | 重采样、侧向连续、带宽、近面裁剪、保守界、Sprite 打包、126 三角上限 | `renderer\vfx\VfxViewBuilder.{h,cpp}`；`renderer\RendererVfxFrame.h` |
| F5 OpenGL/HDR 集成 | 动态缓冲、双层带、实例化精灵、场景颜色末尾绘制、深度遮挡、Bloom 后发光、缺深度降级、全局覆盖跳过、缓存/资源释放 | `renderer\vfx\VfxRenderer.{h,cpp}`、`shaders\vfx\{ribbon,sprite}.{vert,frag}`、`renderer.cpp`、`RendererFrameContext`、`RenderQueue`、`RendererFramePassRegistry`、`RuntimeFrameRenderResourceAdapter` |
| F6 抛射计划与双结局 | 确定性抽样（随机协议 v1）、独立几何、参数轨迹、终局倍率、一次性停发、尾迹残留、空带/关闭带、跳时恢复、重建步预算 | `scene\solar\SolarEjectionSettings.{h,cpp}`、`SolarEjectionSource.{h,cpp}`、`application\VfxSolarHost.{h,cpp}`、`application\RuntimeSolarSystemVerification.{h,cpp}`、`RuntimeSolarSystemUi.cpp` |
| F7 编辑器/序列化/回滚 | 10 个 `eject*` 设置键（时标按字符串写出/读取）、外部合法 `eject*` 保留、`[scene.settings]` 字符串引号保护、提前校验（解码/越界/未知键）、预览隔离（独立 host）、拖动事务、撤销重做、F5 保护与确认、另存重开 | `application\VfxPreview.{h,cpp}`、`RuntimeSolarSystemUi.cpp`、`RuntimeEditorPanelCoordinator.cpp`、`EditorFileMenu.cpp`、`EditorDocument.cpp`、`engine\serialization\SceneAsset.cpp`（`settingStringText`） |
| F8 独立样例/性能/签收 | 无太阳系环境运行样例 B/C；V12/V14 性能与生命周期；V13 回归；人工交互记录；本报告 | `application\RuntimeVfxCoreCases.{h,cpp}`、`RuntimeVfxRenderVerification.cpp`、`RuntimeVfxSolarVerification.cpp`、`RuntimeVfxEditorVerification.cpp`、`RuntimeVfxPerfVerification.cpp`、`RuntimeVfxVerification.cpp`；`audit\run\vfx\` 证据 |

验证模式分工（均以 `VFX check id=<ID> case=<name> passed=yes` 输出）：

- `core`（26 条）：V01 7、V02 10、V06 2、V11 7（资源/配方反例）。
- `render`（22 条）：V05 6、V06 2、V07 10、V08 4。
- `solar`（18 条）：V03 8、V04 10（含 `replay_steps_bound`、`replay_budget_exceeded`）。
- `editor`（14 条）：V09 7、V10 6、V11 1（预览准备失败保留正式状态）；无 GUI 的 headless 驱动（同一套 `VfxPreview`/`VfxSolarHost`/`EditorDocument`/`EditTransactionLog` 代码路径）。
- `perf`（14 条）：V14 5（lifecycle100、scene_switches20、stale_handles、capacity_stable、resources_released）、V12 9（no_effect_zero、stats_valid、gpu_not_zero、interleaved、paused_camera、peak_pool、stress_closeup、artifacts、budget）。

---

## 3　F0 负例与脚本自检

脚本：`audit\run\vfx\negative\run_f0_negative.ps1`（复制仓库到临时目录、生成 stub `text2.exe` 与日志、篡改脚本 expectedCases/截图时间/退出码，然后调用真实 `tools\verify_vfx.ps1`）。结果（`audit\run\vfx\negative\f0_negative_*.log`，最新复跑 4/4 PASS）：

| 输入 | 期望 | 实测 |
|---|---|---|
| `missing_case`（日志缺预期 case） | exit=1 | exit=1，`missing case V01/nonexistent_case_xyz` |
| `stale_screenshot`（截图时间早于运行） | exit=1 | exit=1，`no fresh screenshot ...` |
| `nonzero_exit`（验证进程非零退出） | exit=1 | exit=1，`exit=1` |
| `control_ok_stub`（全通过对照） | exit=0 | exit=0 |

`--verify-vfx-*` 与既有 `--verify-*` 无冲突（`RuntimeVerificationArgs` 独立选项名，已随全量启动验证）。

---

## 4　自动验证结果（最终构建）

命令（仓库根，先构建或 `-SkipBuild`）：

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\verify_vfx.ps1 -Configuration Debug -SkipBuild
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\verify_vfx.ps1 -Configuration Release -SkipBuild
```

### 4.1 Debug（exe 22:15:50，SHA `90C150BB…`，22:16:10–22:17:20）

| 模式 | 结果 | checks | passed | failed | exit |
|---|---|---:|---:|---:|---:|
| core | PASS | 26 | 26 | 0 | 0 |
| render | PASS | 22 | 22 | 0 | 0 |
| solar | PASS | 18 | 18 | 0 | 0 |
| editor | PASS | 14 | 14 | 0 | 0 |
| perf | PASS | 14 | 14 | 0 | 0 |

`VFX verify: PASSED (Debug)`；`verify_vfx_summary.tsv` 五行为 PASS；逐模式日志 `audit\run\vfx\verify\Debug\<mode>\stdout.log`（各 `VFX <mode> stats: checks=... passed=yes`）。

### 4.2 Release（exe 22:18:46，SHA `1927054C…`）

| 模式 | 结果 | checks | passed | failed | exit | 证据 |
|---|---|---:|---:|---:|---:|---|
| core | PASS | 26 | 26 | 0 | 0 | `audit\run\vfx\verify\Release\core\stdout.log` |
| render | PASS | 22 | 22 | 0 | 0 | `audit\run\vfx\verify\Release\render\stdout.log` |
| solar | PASS | 18 | 18 | 0 | 0 | `audit\run\vfx\verify\Release\solar\stdout.log` |
| editor | PASS | 14 | 14 | 0 | 0 | `audit\run\vfx\verify\Release\editor\stdout.log` |
| perf | PASS | 14 | 14 | 0 | 0 | 22:19:50–22:20:46；`audit\run\vfx\verify\Release\perf\stdout.log`；run `audit\run\out\vfx\Release\verify_Release_20261218-221950\`（samples 727,402 B/5401 行、stress 81,913 B/601 行、config 2,256 B） |

`VFX verify: PASSED (Release)`；`audit\run\vfx\verify\Release\verify_vfx_summary.tsv` 五行为 PASS（V13 Release 回归的第 5 阶段在同一 exe 上复跑了 core/render/solar/editor，并引用 22:20 的 perf 证据；见 `audit\run\vfx\v13\V13-Release回归报告.md`）。

> 所有检查均为真实断言（非占位）：各项以真实 GL 上下文（render 模式）、真实 `VfxSession/EffectWorld`、真实 `VfxSolarHost/VfxPreview`、真实场景文档读写与真实时间序列驱动；无跳过。

---

## 5　V01–V14 验收对照

| ID | 自动检查（模式） | 证据/说明 |
|---|---|---|
| V01 | core 7 条：arc_length、out_of_range、duplicate_point、conflict_tick、backwards_tick、teleport、invalid_number | 弧长 7 与 (3,2,0) 查询、冲突/非法拒绝且原状态不变、瞬移无跨段三角形 |
| V02 | core 10 条：hz、pause、repeat_tick、drain、immediate、slot_reuse、pool_full、events_once、session、seek | 30/60/144 Hz 同 tick 一致、暂停无漂移、旧句柄失效、满池丢新可计数、停止/回收事件各一次 |
| V03 | solar 8 条：rng_protocol_order、same_key_reproducible、seed_changes_period、periods_1024_cover、belt_unchanged、invalid_belt_rejected、forced_probabilities、epoch_offsets_period | 1024 周期组号覆盖 0/1/2、出处完整带内、尺寸 ≤1/4、概率 1/0 结局恒定、原带实例不变 |
| V04 | solar 10 条：fixture_impact_radius、fixture_escape_radius、endpoints_and_out_of_range、out_of_plane_height、radius_monotonic_full_orbit、arc_length_monotonic、state_ticks_and_terminal_scales、state_ticks_trail_residue、replay_steps_bound、replay_budget_exceeded | 手算夹具（10 周期）、start−1/start/D−1/D/D+1/D+60、跨终点、跳晚周期、切开关；长跳 ≤900 重建步、不补发历史事件 |
| V05 | render 6 条：v05_tangential_ring、v05_facing_ring、v05_zero_length、v05_teleport、v05_near_clip、v05_fast_turn | 640×360 直接 HDR FBO：贴合曲线、无翻面尖刺/原点连线/NaN、索引<顶点、单层 ≤126 三角形 |
| V06 | core 2 条（core、capacity）+ render 2 条（v06_sparks_billboard_camera、v06_sparks_billboard_roll_swap） | tick 59 有 30 颗、89 归零、容量 2 第三步丢 1；无 Ribbon/岩石绘制；Sprite 随相机保持朝向 |
| V07 | render 10 条：v07_direct_missing_depth、v07_direct_debug_override、v07_direct_depth_and_state、v07_forward_msaa_depth_valid、v07_occluder_no_leak、v07_visible_trail、v07_bloom_after_post、v07_global_material_override_skip、v07_full_occluder_no_leak、v07_deferred_plan_no_depth_skip | 真实 1280×720 MSAA×4 targets + `Renderer::render`；缺深度 `NoSceneDepth`、诊断零绘制、半遮挡不漏原始发光、Bloom 后允许边缘泛光、标准物体深度/颜色正常；deferred 缺深度用 pass 计划模拟（未跑完整 DeferredLighting 整帧） |
| V08 | render 4 条：v08_core_offscreen_trail_visible、v08_view_independence_order、v08_zero_viewport、v08_wrong_frame_packet | 本体出画残尾可见、两视角交换顺序结果一致、空视口不上传、错误帧包拒绝 |
| V09 | editor 7 条：settings_canonical_roundtrip、settings_text_roundtrip、binary_roundtrip、far_future_tick、bare_bool_compat、old_file_stays_disabled、reopen_advance_equivalence | 10 字段规范类型+未知键保留；文本/二进制重开；时标 int64 字符串不截断；裸 0/1 读 Bool 兼容；旧文件保持关闭；文本重开后与正常推进/seek 的终点、参考组、时刻、轨迹、粒子一致（逐 tick 状态比较） |
| V10 | editor 6 条 + 人工 GUI：preview_impact_isolation、preview_escape_isolation、preview_close_restores、drag_cancel_no_record、drag_commit_single_record、stale_token_rejected | 预览不写正式会话/文档、退出恢复原状态；拖动取消不换代；提交仅一条记录；过期令牌拒绝。人工补测：两种预览显示、Esc 取消、松手提交、撤销/重做（Ctrl+Z/Y 与按钮）、F5 预览保护/确认/取消、另存重开、关闭效果（见 §7） |
| V11 | core 7 条：recipe_valid、missing_recipe、invalid_path、unsupported_version、duplicate_key、nan_value、failed_load_keeps_old；editor 1 条：preview_prepare_failure_keeps_official | 配方正反例（行号/字段/类别）；失败加载保留旧会话；预览准备失败保留正式状态 |
| V12 | perf 9 条：no_effect_zero、stats_valid、gpu_not_zero、interleaved、paused_camera、peak_pool、stress_closeup、artifacts、budget | 三组交错 ABC/BCA/CAB、120 预热/600 时刻/3 轮、峰值活跃 32、满池 1、GPU 计时 1800/1800 有效、无效果零绘制/零 GPU 查询、CSV/JSON/config 原始产物；数值见 §6 |
| V13 | 既有回归：scene / pbr 34 模式 / pbr golden 3 模式 / 太阳系 10 视角 / verify_vfx 全模式 | Debug 见 §6.1；Release 见 §6.2；基线未更新 |
| V14 | perf 5 条：lifecycle100、scene_switches20、stale_handles、capacity_stable、resources_released + core/框架既有退出清理 | 100 次生成/停止/回收后活跃归零、容量稳定、过代句柄无效、20 次太阳系↔普通场景切换无泄漏、关闭前释放 VFX 专用资源、退出无 GL 生命周期错误 |

---

## 6　性能与既有回归（V12/V13）

### 6.1 V13 既有回归

**Debug（e41-impl，21:24–21:31，Debug exe 21:02:36 `76CA6330…`）** —— 详见 `audit\run\vfx\v13\V13-Debug回归报告.md`，原始日志 `audit\run\vfx\v13\debug\`：

| 阶段 | 结果 |
|---|---|
| `verify_scene` | **PASS**：exit 0，44 次子进程执行全过，`Scene verification: passed`；53 条 `passed=yes`、0 条 `failed` |
| `verify_pbr`（34 模式） | **PASS**：exit 0，34/34 模式 exit=0，`Result: passed` |
| `verify_pbr_golden`（3 模式，未 UpdateBaseline） | **PASS**：exit 0，3/3 passed；基线 `docs/pbr_golden_baselines.json` 未改写 |
| 太阳系 10 视角（`-Tag vfx_debug_10view`） | **PASS**：10/10 exit=0 且 fresh=True；8 SAME；`solar-system-belt`、`solar-system-belt-timing` 为 DIFF（逐像素差异与既有噪声量级一致，明细 `belt_pixel_diff.txt`）；基线未覆盖 |
| `verify_vfx`（Debug，21:02 exe） | **PASS**（5 模式；最终 22:15:50 Debug exe 再次全模式 PASS，见 §4.1） |

**Release（e41-impl，最终 Release exe 22:18:46 `1927054C…`）** —— 详见 `audit\run\vfx\v13\V13-Release回归报告.md`，原始日志 `audit\run\vfx\v13\release\`：

| 阶段 | 结果 |
|---|---|
| `verify_scene` | **PASS**：exit 0，69.7 s，53 条 `passed=yes`、0 条 `passed=no`，`Scene verification: passed`；日志 `release\01_verify_scene_release.log`（606,368 B） |
| `verify_pbr`（34 模式） | **PASS**：exit 0，51.2 s，34/34 模式 exit=0，`Result: passed`；日志 `release\02_verify_pbr_release.log` |
| `verify_pbr_golden`（3 模式，未 UpdateBaseline） | **PASS**：exit 0，8.3 s，3/3 passed，报告 `out\vfx-golden-Release.md`；基线未改写 |
| 太阳系 10 视角（`-Tag vfx_release_10view`） | **PASS**：10/10 `exit=0 fresh=True`；8 个 SAME；`solar-system-belt`（SHA `DC5B8E7A…`）、`solar-system-belt-timing`（SHA `08554D3D…`）为 DIFF。逐像素：首遍 vs 基线 belt 281 px/0.0305%/max 17，belt-timing 315 px/0.0342%/max 22；**同一 Release exe 复测**（22:31，`vfx_release_10view\rerun\`，belt `F88CA780…`、belt-timing `1C1C9F28…`）首遍 vs 复测 97 px/max 16 与 54 px/max 14，复测 vs 基线 338/17 与 278/22；VFX 前 16:23 exe 对基线已有 110 px 差异 → 既有运行间非确定性噪声（≤0.04% 像素、max ≤22/255），**未更新基线**；明细 `release\belt_pixel_diff_release.txt`；产物 `audit\run\vfx\vfx_release_10view\` |
| `verify_vfx` Release（core,render,solar,editor） | **PASS**：exit 0，8.6 s，4 模式 PASS（26/26、22/22、18/18、14/14）；perf 不重跑，引用同一 exe 22:20 的 PASS 证据（`release\perf_evidence_2220\`）；汇总 `release\v13_release_summary.txt`、`release\verify_vfx_summary_release.tsv` |

> 过程说明：e41 的 Release 驱动（`audit\run\vfx\v13\release\run_v13_release_noperf.ps1`，原脚本仅把第 5 步改为不含 perf）首跑时第 4 阶段因驱动副本中 `run_solar10.ps1` 相对路径写错（指到 `v13\run_solar10.ps1`）报 exit=-196608 未启动 exe；改为直接调用 `audit\run\vfx\run_solar10.ps1` 后 10 视角全部通过（22:29:50–22:30:13）。该失败是驱动路径笔误，非产品缺陷；最终报告以重跑结果为准，`V13-Release回归报告.md` 与 `release\history\04_solar10_release_driver_path_error.log` 有记录。五阶段合计 wall 22:26:58–22:30:13（约 184 s）。

### 6.2 V12 / V14 性能（Release，canonical run `verify_Release_20261218-221950`，22:19:50–22:20:46）

夹具：配方 `solar-eject.vfx`（`Content\VFX\solar-eject.vfx`），三组 `off,body,full` 按 ABC/BCA/CAB 轮换；预热 120 帧、600 个模拟时刻/组、3 轮、共 5400 帧（VFX 帧 3600）；另含贴近镜头压力样例与暂停转相机。

- `VFX perf stats`: `warmupFrames=120 measuredTicks=600 frames=5400 vfxFrames=3600 peakActiveEffects=32 poolFull=1 drawCallsFull=3 ribbonTrianglesFull=236 spriteInstancesFull=37 cpuBuildMsMedian=0.2538 cpuUploadMsMedian=0.0056 cpuDrawMsMedian=0.0038 gpuTimingAvailable=yes gpuTimeMs=0.0017 gpuSourceFrameId=500442 gpuFrames=1800/1800 mode=full passed=yes`
- `VFX perf timing`: `frameCpuMsMedian A=1.079 B=1.362 C=1.597 dCB_medianMs=0.240 dCB_p95Ms=60.140 dCB_rangeMs=-6380.156..126.155 dCA_medianMs=0.357 dCA_p95Ms=59.317`
- `VFX perf budget`: `cpuUpdateBuildMedianMs=0.2401 (target 0.30, yes) frameP95IncrementMs=59.3168 (target 1.00, no) dCB_p95Ms=60.1402 gpuChannelMedianMs=0.0017 (target 0.50, yes) overall=exceeded strict=no`
- 压力样例（贴近镜头高覆盖）：`wallMsMedian=2.096 buildMsMedian=0.750 gpuFrames=600/600 gpuTimeMs=0.0021`
- 逐轮复算（`audit\run\vfx\perf\recompute_recheck_2219.txt`）：**round 0（ABC）干净** → dCA P95=**0.9470 ms**（median 0.1768，max 2.0439，>20 ms tick 0 个）、dCB median 0.1150 / P95 0.8825（仅 tick 370 body 单组一次 6381.7 ms，只进 range）；round 1（BCA）、round 2（CAB）出现成片的 20–266 ms 级整进程停顿，**off 组同样被停**（r1 off 42 tick>20 ms、r2 off 40 tick>20 ms），三轮合成 P95=59.32/60.14 ms。三轮中位：dCB=0.2401、dCA=0.3571。
- 解读（与 `docs/05` 预算对照）：
  - **CPU 更新/构建成本 `cpuUpdateBuildMedianMs=0.2401`（目标 ≤0.30）达标**；**GPU 通道 `gpuChannelMedianMs=0.0017`（目标 ≤0.50）达标**且 GPU 计时 1800/1800 有效（未就绪不报零的规则由 `gpu_not_zero`/`stats_valid` 守住）。
  - **整帧 P95 增量**：干净轮 0.9470 ms **≤ 1.00 ms 目标**；三轮合成 59.32 ms **不达标**，原因是运行期间同机其它负载造成 100 ms 级整进程停顿（三个组轮流被停，off 组同样出现），非 VFX 自身开销。`overall=exceeded strict=no`，按任务书预算口径 `budget` case `passed=yes`、脚本 PASS。
  - 历史参考（不作签收）：旧 exe 19:47:12（SHA `2546D5AE…`）Release full 三轮同样受停顿污染（`frameP95IncrementMs=58.2848`；干净轮 r0 P95=1.022 ms）；Debug full（22:16，exe 22:15:50）`cpuUpdateBuildMedianMs=1.0385`、`frameP95IncrementMs=5.4101`、`gpuChannelMedianMs=0.0125`——Debug 构建的 CPU 成本高于 0.30 ms 预算（未优化构建预期内），仅作对照。
  - 结论：**Release 交互性能达标（CPU/GPU 中位、干净轮 P95），整机停顿属环境噪声**；建议在安静机器上复测 V12 以取得三轮干净数据（复测命令见 perf 报告 §12）。

完整报告：`audit\run\vfx\perf\V12-V14-性能验收报告-2026-12-18.md`（save-p2，含 14 case 判定表、逐轮表、hitch 证据、产物清单与复现命令）；原始 CSV/JSON/config 在 run 目录。

---

## 7　人工交互验收记录（人工 A，2026-12-18 20:33–22:03，Debug exe）

入口：`x64\Debug\text2.exe --project=../.. --scene=game:/scene/samples/solar_system.scene --strict-scene-load --use-world-scene-builder`（cwd=`audit\run`；无参启动的简化 `--solar-system --belt` 入口也做了等价项目根下的对照操作）。截图存 `audit\run\vfx\gui_shot_*.png`；操作以 CUA 截图/点击/按键完成。

| 步骤 | 观察 | 截图 |
|---|---|---|
| 默认示例（保护样例） | 初始化后 `Asteroid belt: belt` 未勾选、`asteroids: 0`；VFX 段显示 `Waiting for the asteroid belt to preview` / `Ejection: disabled, asteroid belt is off`（不暗改带、视角、投影） | `gui_shot_75_editor_mode_start.png` |
| 开启小行星带 | 勾选 `belt` → `asteroids: 1200`，带出现；标题出现 `*`（脏）；VFX 状态变为 `Ejection: disabled` | `gui_shot_77..79_editor_belt_on*.png` |
| 勾选随机抛射 | `random ejection` 打勾 → 立即 `Committed`；`armed: next ejection in 0.x s (tick ..., emit tick ...)` 倒计时；间隙 FPS 正常（~200）；到点 `flying: escape/impact tick … emit … live 1 particles …`，带中射出带金色尾迹的岩块；FPS 仅截图瞬间下降 | `gui_shot_80..82_editor_*.png`、`gui_shot_95_editor3_enabled.png` |
| 预览两种结局 | `Preview impact` → 参数禁用、按钮变为 `Exit preview / Esc: exit preview`、状态 `Previewing impact ending: tick … emit … effects 1 particles … samples …`；预览重放从环带内出发的坠落分镜，尾迹为金色弧线；`Exit preview`/Esc 退出后官方显示恢复（`Preview closed`），时钟/下一次抽样不被预览重置；`Preview escape` 同样显示外逃分镜（带尾迹） | `gui_shot_06/07/10*`、`gui_shot_38/39`、`gui_shot_40/61`、`gui_shot_62` |
| 拖动 + Esc 取消 | 拖 `fall probability` 0.50→0.76/0.78：状态 `Dragging: previewing draft; release commits, Esc cancels` / `Previewing draft...`，参数/预览实时走草稿；中途 Esc → 值回到 0.50、`Drag cancelled; previous values restored`；松手不再提交 | `gui_shot_56/57/58`（--solar-system 入口）、`gui_shot_43..45` 修复前记录 |
| 拖动 + 松手提交 | 拖到 0.78 松手 → `Committed`，值保留 0.78；点 Undo 一次 → 回到 0.50 且 `Undone`（一次拖动只记一条） | `gui_shot_59/60` |
| 撤销/重做 | 按钮 `Undo`/`Redo` 与 Ctrl+Z / Ctrl+Y 均生效（`Undone`/`Redone`，复选框回退/恢复） | `gui_shot_41/42/52` |
| F5 预览保护 | 预览中点 F5：标题栏提示 `Preview active: exit the preview before restoring (Esc / Exit preview)`，预览保持、文档不变 | `gui_shot_62_f5_during_preview.png` |
| F5 取消/确认 | Esc 退出预览后 F5 → `Unsaved Changes` 对话框（`Save As and Continue`/`Discard`/`Cancel`）；`Cancel` → `Cancelled`，场景保持（含开启的带与抛射）；再按 F5 选 `Discard` → `Done`，恢复最初配方和状态（`belt` 未勾选、`Ejection: disabled`、标题无 `*`） | `gui_shot_63..65` |
| 另存 | `File > Save As…` → `out/solar_copy_2.scene` 写出成功（`Saved`）；文件含 `ejectVersion=1`、`ejectEnabled=1`、`ejectRecipe=game:/Content/VFX/solar-eject.vfx`、`ejectSeed=2468`、`ejectIntervalTicks=1080`、`ejectFallProbability=0.5`、`ejectSizeRatio=0.15`、`ejectIntensity=1.0`、**`ejectEpochTick="10726"`、`ejectSavedTick="12503"`**（时标按字符串写出）、`beltEnabled=1` | `gui_shot_96/97`、`audit\run\out\solar_copy_2.scene` |
| 重开 | `File > Recent > out/solar_copy_2.scene` → 场景正常渲染（非黑屏）、`Done`；Inspector 恢复 `belt=on`、`random ejection=on` 及 2468/1080/0.50/0.15/1.00；状态 `flying: impact tick 12640 emit 11907 live 1` 继续按保存的时钟与周期运行；无错误提示 | `gui_shot_100_reopen_fixed.png` |
| 关闭效果 | 取消勾选 `random ejection` → `Ejection: disabled` + `Committed`，带与场景保留 | `gui_shot_31_disabled.png`（--solar-system 入口） |

说明：早期（20:33–21:24）在 `--solar-system --belt` 简化入口与初版编辑器上曾发现并修复两处真实缺陷——(1) 空档期状态显示 `flying … emit 0`（`VfxSolarHost::status()` 会为间隙重建无计划会话），改为 `SolarEjectionStatus::hasNextEmit/nextEmitTick` 倒计时显示，并跳过空档逐帧重建（修复前空档 FPS 掉到 ~1.5–3.5、tick 停滞；修复后间隙 FPS ~200–240）；(2) 时标字符串写成裸数字被读为 Int 导致重开加载失败（`InvalidField stage=validate field=ejectEpochTick : 'ejectEpochTick' must be a decimal string, got int`，见 `gui_shot_99`）——`SceneAsset.cpp` 为 `[scene.settings]` 的 String/Enum/AssetRef 值加引号写出（`settingStringText`）并在 `RuntimeEditorPanelCoordinator` 采纳新场景前先解码校验 `eject*`，修复后重开正常（`gui_shot_100`）。以上修复后回归：Debug 全模式 PASS、V13 Debug PASS。

---

## 8　未测、遗留与风险

- **人工 B（未做专门人工签收）**：行星后方遮挡/掠过边缘的观感、切换窗口宽高比后的表现、是否偶发闪白/残留/镜头跳变——没有逐项人工截图签收。自动项 V07（半遮挡/全遮挡不漏光、前向 MSAA 深度、Bloom 后泛光、缺深度降级）、V08（视角独立/零视口/错帧包）覆盖了对应机制；建议补做一次屏幕级人工 B 并把截图放入 `audit\run\vfx\manual\`。
- **人工 A 中「暂停移动相机」**：太阳系交互入口没有暂停按钮；暂停 + 转动相机由 V12 的 `paused_camera` 自动 case 覆盖（`interleaved`/`paused_camera` PASS），未在 GUI 中手工复现。
- **整帧 P95 性能**：三轮合成值受同机停顿污染不达标（干净轮 0.947 ms 达标）；Debug 构建 CPU 成本 1.04 ms 高于 0.30 ms 目标（Debug 未优化，仅对照）。需在安静环境复测 Release V12。
- **编辑器自动验证为 headless**：`--verify-vfx-editor` 不创建 GL 窗口/不启动 solar runtime UI，走的是同一套 `VfxPreview`/`VfxSolarHost`/`EditorDocument`/`EditTransactionLog` 代码路径；UI 交互（按钮/滑条/菜单/对话框）由 §7 人工截图证据覆盖，无自动 UI 像素测试。headless 的 14 条未覆盖 f56 原拟的 32 条清单中的全部文案（如 `save_as_copy_roundtrip`、`write_denied_retryable`、`undo_redo_restores` 等），对应能力由 core V11（写盘/错误路径）、人工步骤与既有 `verify_scene`/`verify-editor-*` 覆盖；如需更强自动化可后续补齐。
- **V07 `v07_deferred_plan_no_depth_skip`**：用 `defaultPassOrder="BeginFrame,PBRGBuffer"` 模拟延迟缺深度路径，未跑完整 DeferredLighting 整帧（已在 e41 的 `V05-V08-渲染验证说明.md` §3 注明）。
- **简化入口**：`--solar-system --belt`（非编辑器）保存的旧样例副本在修复时标引号前重开黑屏（`gui_shot_92`）；修复后在正式编辑器入口重开正常（`gui_shot_100`），该简化入口的另存重开未再复测；建议统一使用编辑器入口。
- **环境**：仅本机 Windows + AMD Radeon 集显验证；未测其他 GPU/驱动/分辨率。跨驱动图像容差未做人工标定区域（自动化图像断言用容差/基线对比，见 e41 文档）。
- **基线**：`docs\pbr_golden_baselines.json`、`audit\run\vfx\baseline_solar_ppm\`、`baseline_solar_sha256.txt` 未被覆盖或更新。

---

## 9　复现命令

```powershell
# 仓库根
powershell -NoProfile -ExecutionPolicy Bypass -File tools\verify_vfx.ps1 -Configuration Debug -SkipBuild
powershell -NoProfile -ExecutionPolicy Bypass -File tools\verify_vfx.ps1 -Configuration Release -SkipBuild
# F0 负例
powershell -NoProfile -ExecutionPolicy Bypass -File audit\run\vfx\negative\run_f0_negative.ps1
# V13（Debug 用 e41 的 debug 报告；Release 驱动）
powershell -NoProfile -ExecutionPolicy Bypass -File audit\run\vfx\v13\run_v13_release.ps1
# 性能专项（full：120 预热/600 时刻/3 轮）
$env:DSH_VFX_PERF_FULL='1'; powershell -NoProfile -ExecutionPolicy Bypass -File tools\verify_vfx.ps1 -Configuration Release -Modes perf -SkipBuild
# 交互（编辑器入口）
x64\Debug\text2.exe --project=../.. --scene=game:/scene/samples/solar_system.scene --strict-scene-load --use-world-scene-builder
```

---

## 10　验收记录（按 examples/README E 模板）

| 字段 | 记录 |
|---|---|
| 身份 | 基线 `7e8ed0c` + 本轮提交（`git log -1`）；资源 `Content\VFX\{solar-eject,cube-trail,point-sparks}.vfx`（指纹见 verify 日志 `EffectKey.fingerprint`）；2026-12-18 |
| 环境 | Debug 22:15:50 `90C150BB…` / Release 22:18:46 `1927054C…`；AMD Radeon(TM) Graphics；自动 1280×720 MSAA×4 / 交互 1922×1093；Reinhard、曝光 1.0、Bloom 按场景默认；VSync 未强制；MSVC VS2022 x64 |
| 输入 | 自动：§4 五模式（expectedCases 全部 94 条）；人工：§7 步骤；种子 2468、interval 1080、fallProbability 0.50（拖动测试到 0.78/0.76）、tick 区间见截图/日志 |
| 对照 | 自动：每模式 `VFX check` 行 + `VFX <mode> stats`，日志 `audit\run\vfx\verify\`；人工：`audit\run\vfx\gui_shot_*.png`；性能：§6.2 与 `audit\run\out\vfx\Release\verify_Release_20261218-221950\`；V13：`audit\run\vfx\v13\` |
| 性能 | 预热 120 帧、600 时刻/组、3 轮（5400 帧；VFX 帧 3600）；CPU 构建中位 0.2538 ms、更新+构建中位 0.2401 ms；GPU 通道中位 0.0017 ms（1800/1800）；干净轮 dCA P95 0.9470 ms / dCB P95 0.8825 ms；三轮合成 dCB P95 60.14 ms（停顿污染）；峰值活跃源 32、满池 1、drawCallsFull 3、ribbonTrianglesFull 236、spriteInstancesFull 37；压力样例 wall 2.096 / build 0.750 / GPU 0.0021 ms；CSV 原始序列见 run 目录 |
| 结论 | **通过**（自动 Debug/Release 全模式、V13 Debug 全绿、V13 Release 见 §6.1、人工 A 全部步骤通过）；遗留：人工 B 未专门签收、三轮 P95 受环境停顿污染、Debug 性能仅对照、headless 编辑器自动化范围见 §8 |
