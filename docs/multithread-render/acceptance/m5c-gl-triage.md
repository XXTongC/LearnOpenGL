# M5c 记录 · GL 调用逐点归属审计与旧路径回归（2026-12-24）

- 仓库：`C:\Code\CodeOfC++\OpenGL_test\text2-refactor`；分支 `codex/multithread-render`；文档工作副本 `C:\Users\asus\Desktop\works\Render\multithread-render`（同步到仓库 `docs/multithread-render/`）。
- 基线：`HEAD = e0f8899 docs(rhi): 回填 M5b 提交号与提交后复核`（源码树与 `d5471e2` 相同）。
- 性质：**逐点归属审计与迁移前回归基线**。本轮不修改任何 GL 调用点或引擎源码；B1–B4 代码迁移仍未开始，M5 不关闭。
- 关联：[M5b GL 清单与分批](m5b-gl-inventory.md)、[M5b 设备所有者记录](m5b-gl-owner.md)、[M5a 记录](m5a-rhi-validation.md)、[M5c 决定 D13](../docs/04-decisions.md)、[问题记录 M5c](../docs/05-issues.md)。

## 运行身份

| 项 | 值 |
|---|---|
| 仓库 HEAD | `e0f8899`（`git diff --stat` 为空；`git status --short` 仅 `?? project.ini` 与新增的 `tools/gl_inventory/gl_disposition.*`） |
| Release 可执行 | `x64\Release\text2.exe`，SHA-256 `A7DD108D53D9C35421A98DE1CAAAE5F09347F474285FA102B4703468ECA1CC0C`（11:41:10，与 M5b 提交轮相同，本轮未重建） |
| Debug 可执行 | `x64\Debug\text2.exe`，SHA-256 `8A17DBEF593A81A8B3A6CE5DB533C01A0C69207AA2316B7231A0591458C74E6C`（11:41:16，同上） |
| 机器 | LAPTOP-VGABM6H2，Windows，1280×720 |
| 清单工具 | `tools/gl_inventory/gl_disposition.ps1`（本轮新增）；输入 `tools/gl_inventory/gl_calls_raw.csv`（996 行，来自 `gl_inventory_scan.ps1`） |

## 关联 T 号

T12–T14 复核（`lead-m5c-frame-release`）；附带复跑 T01–T11（同一轮）；回归套件：PBR、Scene、VFX、PBR Golden。

## 0. 结论摘要

1. **全覆盖归属**：996 调用 / 51 文件 / 131 函数全部获得唯一批次与处置（CSV 996 行；脚本断言 total=996）：**audited 12（1.2%）/ sync-only 984（98.8%）/ false-positive 0**。
2. **已审 12 处**全部位于 `application/RuntimeRhiOwnerVerification.cpp`（T14 设备所有者自建隔离上下文窗口），owner=`device-owner`。这是当前唯一被审为可在设备所有者路径执行的直接 GL 调用组。
3. **仅同步 984**：owner=`legacy-renderer` 817（B1 266 / B2 197 / B3 354）、`verification` 130（6 个验证文件）、`platform-main` 37（8 个文件：`Application.cpp` 24、`RuntimeEditorLifecycle.cpp` 5、`RuntimeGraphicsLifecycle.cpp` 2、`LegacyExperimentRunner.cpp` 2、`GL_ERROR_FIND.cpp` 1、`RuntimeViewport.cpp` 1、`RuntimeEditorPanelCoordinator.cpp` 1、`RuntimeGuiHost.cpp` 1）。**均不得进入 threaded**。
4. **误报 0**：逐点核对后，`glfw*` 平台调用（窗口/上下文/快照）是真实调用，保留为平台主线程仅同步；`GL_ERROR_FIND.cpp` 的 `glGetError` 是真实错误查询；`RuntimeVfxPerfVerification`、`RuntimeSolarSystemVerification` 的 readback/timing 分支保持 verification 仅同步。
5. **threaded 闸门**：`--render-execution=threaded` 在 `application/RuntimeFramePipelineVerification.cpp:151-155` 被拒（exit=2，stderr `Only single execution is currently supported`）。因此 984 个仅同步调用当前不可能进入 threaded 路径；M8 放行 threaded 前必须完成对应批次迁移并改标“已审”。
6. **迁移前回归全绿**（Release + Debug，`-SkipBuild`）：PBR 34/34 模式 exit 0 `Result: passed`；Scene 44 次运行/配置 `Scene verification: passed`；VFX 5 模式 ×2 `PASSED`；PBR Golden 3 模式 ×2 passed 且两配置 SHA 一致（`bd56359a0ae1` / `be7a22e8e875` / `7d6f486c61d2`）；全量帧验证 Release `lead-m5c-frame-release` T01–T14 全 Ok（T02 `captureDiffPixels=1305`、`captureDiffBBox=[8,6,84,22]`、`captureBadgeOnly=true`、`determinism=identical-except-badge`）。
7. **未完成**：B1–B4 代码迁移（把 GL 调用改走 RHI/GlExecutor、清单生产调用归零）、按批独立构建与回归、M5 总提交 `feat(rhi): 校验命令并集中 OpenGL 资源寿命`。M5 清单第 2 项保持未勾，M5 行保持“进行中”。

## 1. 归属口径

- **输入**：`tools/gl_inventory/gl_calls_raw.csv`（`File,Line,Fn`）；扫描口径同 M5b（剥注释/字符串后按状态机计数，排除 `renderer/rhi/`、`third_party/`、`out/`、`x64/`、`audit/`、`Saved/`）。
- **脚本**：`tools/gl_inventory/gl_disposition.ps1` 读入 996 行，按 51 文件→B1–B4 的固定映射（同 [m5b-gl-inventory.md](m5b-gl-inventory.md) §3.1）写入批次、处置、owner 与理由，输出：
  - `tools/gl_inventory/gl_disposition.csv`：`File,Line,Fn,Category,Batch,Disposition,Owner,Reason`（996 行）；
  - `tools/gl_inventory/gl_disposition_summary.md`：按处置 / 批次×处置 / owner / 批次×owner 汇总。
- **处置标签（互斥）**：

| 标签 | 含义 |
|---|---|
| `audited` | 已审：位于唯一设备所有者路径上，允许在 threaded 目标形态中被外部线程请求、由所有者线程执行 |
| `sync-only` | 仅同步：只允许主线程同步路径；threaded 模式禁止；待迁移（B1–B4）后重审改标 |
| `false-positive` | 扫描误报，非真实 GL/设备调用（已剔除） |

- **owner 归属**：`device-owner`（T14 owner 线程自建上下文窗口）；`legacy-renderer`（B1–B3 旧同步渲染器，主线程）；`verification`（旧验证/回读/截图代码，主线程）；`platform-main`（平台窗口/上下文/UI/错误查询/实验工具，主线程）。
- **判定规则（脚本内硬编码，可复核）**：

| 文件集合 | Disposition | Owner | 依据 |
|---|---|---|---|
| `application/RuntimeRhiOwnerVerification.cpp` | audited | device-owner | T14 在自建隐藏窗口的 owner 线程上做真实 GL 调用；错线程调用在触 GL 前被拒（`WrongThread`、`glCallsDelta=0`），已由 M5b 实跑覆盖 |
| 6 个验证文件：`RuntimeVfxRenderVerification.cpp`、`RuntimeSceneGeometrySourceVerification.cpp`、`RuntimeNoOpRendererBackend.cpp`、`RuntimeVfxPerfVerification.cpp`、`RuntimeVerificationCapture.cpp`、`RuntimeSolarSystemVerification.cpp` | sync-only | verification | 旧验证/回读/截图路径，主线程同步；readback/capture 归属迁移随 M6/B4 |
| 8 个平台/工具文件：`Application.cpp`、`RuntimeEditorLifecycle.cpp`、`RuntimeGraphicsLifecycle.cpp`、`RuntimeEditorPanelCoordinator.cpp`、`RuntimeGuiHost.cpp`、`RuntimeViewport.cpp`、`GL_ERROR_FIND.cpp`、`tools/legacyExperiments/LegacyExperimentRunner.cpp` | sync-only | platform-main | 平台窗口/上下文/UI/错误查询/实验工具调用，主线程同步；B4 设备迁移时收归 |
| B1–B3 共 36 个文件（详见 m5b-gl-inventory.md §3.2–3.4） | sync-only | legacy-renderer | 旧同步渲染器现有调用，未迁移；threaded 禁止；M6 执行器路径 + M8 放行前迁移 |

- **逐点核对说明**：B4 的 179 处已逐文件核对上下文（`glfw*` 为平台窗口/上下文调用；`glGetError`；`glGetUniformLocation`/`glGetUniformfv` 与 `glFinish` 在验证测量中；其余验证 readback）；B1–B3 的归属为该文件当前仍由旧同步渲染器在主线程调用（本轮无源码改动，无一处被移入 `renderer/rhi/` 命令路径），故统一标仅同步。

## 2. 处置统计

| Disposition | Calls |
|---|---:|
| audited | 12 |
| sync-only | 984 |
| false-positive | 0 |
| **合计** | **996** |

| Batch | audited | sync-only | false-positive | Total |
|---|---:|---:|---:|---:|
| B1 | 0 | 266 | 0 | 266 |
| B2 | 0 | 197 | 0 | 197 |
| B3 | 0 | 354 | 0 | 354 |
| B4 | 12 | 167 | 0 | 179 |

| Owner | Calls |
|---|---:|
| legacy-renderer | 817 |
| verification | 130 |
| platform-main | 37 |
| device-owner | 12 |

| Batch | Owner | Calls |
|---|---|---:|
| B1 | legacy-renderer | 266 |
| B2 | legacy-renderer | 197 |
| B3 | legacy-renderer | 354 |
| B4 | device-owner | 12 |
| B4 | platform-main | 37 |
| B4 | verification | 130 |

### 2.1 B4 逐文件明细（179 处）

| 文件 | Owner | Disposition | Calls |
|---|---|---|---:|
| `application/RuntimeVfxRenderVerification.cpp` | verification | sync-only | 78 |
| `application/RuntimeSceneGeometrySourceVerification.cpp` | verification | sync-only | 31 |
| `application/Application.cpp` | platform-main | sync-only | 24 |
| `application/RuntimeRhiOwnerVerification.cpp` | device-owner | **audited** | 12 |
| `application/RuntimeNoOpRendererBackend.cpp` | verification | sync-only | 7 |
| `application/RuntimeVfxPerfVerification.cpp` | verification | sync-only | 6 |
| `application/RuntimeVerificationCapture.cpp` | verification | sync-only | 6 |
| `application/RuntimeEditorLifecycle.cpp` | platform-main | sync-only | 5 |
| `tools/legacyExperiments/LegacyExperimentRunner.cpp` | platform-main | sync-only | 2 |
| `application/RuntimeGraphicsLifecycle.cpp` | platform-main | sync-only | 2 |
| `application/RuntimeSolarSystemVerification.cpp` | verification | sync-only | 2 |
| `wrapper/GL_ERROR_FIND.cpp` | platform-main | sync-only | 1 |
| `application/RuntimeViewport.cpp` | platform-main | sync-only | 1 |
| `application/RuntimeEditorPanelCoordinator.cpp` | platform-main | sync-only | 1 |
| `application/RuntimeGuiHost.cpp` | platform-main | sync-only | 1 |

B1–B3 的逐文件数见 [m5b-gl-inventory.md](m5b-gl-inventory.md) §3；`gl_disposition.csv` 可按 `File` 过滤得到每个调用点行号。

## 3. 与 M5 清单的关系、放行条件

- M5 清单项 2（“先完成纯校验和版本租约，再按资源创建/删除、上传、各类 Pass、合成及捕获分批迁移。每批将 GL 清单改成已审、仅同步或误报。每批独立编译和回归”）：
  - 纯校验与版本租约：M5a 已完成；
  - 归属标注：本轮（M5c）完成（996/996）；
  - **代码迁移 B1–B4、按批独立编译与回归：未开始**。本轮不改源码，故不存在按批迁移后的构建产物；本轮回归是全量迁移前基线。
- M5 清单项 4（“Check T12–T14，重跑场景、PBR 与 Golden。未归属调用不得进入 threaded”）：本轮补齐 T12–T14 复核（`lead-m5c-frame-release`）、Scene/PBR/Golden 重跑与 threaded 闸门实测（见 §4），可勾选；该结论在 threaded 未开放的当前形态下成立。
- **threaded 放行前置（M8）**：B1–B3 与 B4 生产路径完成迁移并由对应批把本表条目改标 `audited`（或删除旧调用）；`gl_inventory_scan.ps1` 的生产源码直接调用归零（仅余 `renderer/rhi/gl/GlExecutor.cpp` 与 T14 自建上下文白名单）；每批迁移后重跑 §4 套件。
- 按 [07 C05](../docs/07-interface-contracts.md) 与 D12：迁移不是把每条 `gl*` 机械改写成命令，而是按 Pass/批次把执行收归唯一所有者（Pass 内部可复用现有 Binder，但必须在 owner 线程执行）；B4 的验证 readback/capture 随 M6 迁移。

## 4. 回归记录（本轮，2026-12-24）

工作区：`HEAD=e0f8899`，无源码改动；exe 哈希同 M5b 提交轮（`A7DD…` / `8A17…`），所有套件以 `-SkipBuild` 运行，结果写入 `audit\run\m5c\`。批量脚本 `audit\run\m5c\run_regressions.ps1`，执行区间 12:13:15–12:18:47，汇总 `audit\run\m5c\regression_summary.txt`。

| 套件 | 命令（每配置） | Release | Debug | 证据 |
|---|---|---|---|---|
| PBR | `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\verify_pbr.ps1 -Configuration <cfg> -SkipBuild -DiscardCaptures` | exit 0；34/34 模式 exit=0；`Result: passed` | 同左 | `audit\run\m5c\pbr-Release.log`、`pbr-Debug.log`（各 570 行） |
| Scene | `... -File tools\verify_scene.ps1 -Configuration <cfg> -SkipBuild` | exit 0；44 次 `[run]`；`Scene verification: passed` | 同左 | `audit\run\m5c\scene-Release.log`、`scene-Debug.log` |
| VFX | `... -File tools\verify_vfx.ps1 -Configuration <cfg> -SkipBuild` | exit 0；5 模式 PASS（core 26 / render 23 / solar 18 / editor 23 / perf 14 checks）；`VFX verify: PASSED (Release)` | 同左（`PASSED (Debug)`） | `audit\run\m5c\vfx-Release.log`、`vfx-Debug.log` |
| PBR Golden | `... -File tools\verify_pbr_golden.ps1 -Configuration <cfg> -SkipBuild -DiscardCaptures -ReportPath audit\run\m5c\mt-golden-<cfg>.md` | passed：`import bd56359a0ae1`、`texture-set be7a22e8e875`、`deferred-texture-set 7d6f486c61d2` | passed，三条 SHA 与 Release 相同 | `audit\run\m5c\mt-golden-Release.md`、`mt-golden-Debug.md`、`pbr_golden_release.log`、`pbr_golden_debug.log` |
| 全量帧验证 | `... -File tools\verify_frame_pipeline.ps1 -Configuration Release -Modes baseline,trace,time,scene,view,rhi -RunId lead-m5c-frame-release -SkipBuild` | 13 行汇总 `T01=Ok;…;T14=Ok`（T02 `last-back`、T06 四组合、T07/T08/T09、T10/T11、T12/T13/T14） | 未跑（M5c 只跑 Release 全量；T12–T14 复核的 Debug 依据为 M5b `lead-m5b-rhi-debug`） | `audit\run\m5c\frame_full_release.log`；manifest 目录 `audit\run\frame\lead-m5c-frame-release\` |

补充观测：

- **T02**（`audit\run\frame\lead-m5c-frame-release\Release\single\trace\T02\manifest.json`）：`exitCode=0`、`traceRows=1081`、`replayMatchesControl=true`、`captureMatchesControl=true`、`captureDiffPixels=1305`、`captureDiffBBox=[8,6,84,22]`、`captureBadgeOnly=true`、`determinism=identical-except-badge`；未再现 M5-3 的 UI 面板边缘偶发差异。
- **T06**：四组合（exact/smooth × impact/escape）各 2600 帧 `Ok`（`rows=2600 emitTick=55 durationTicks=734 retireTick=849 plans=3 anchors=1488 view0Rows=1112 view1Rows=1488 preview=5`）。
- **T10/T11**：`subchecks=22` / `24`，`stats=prepare`/`instances`，`legacy=zero`。
- **T12/T13/T14**：`subchecks=22/10/18`，`execution=single`，`case=rhi/invalid`、`rhi/retire`、`rhi/owner`。
- **threaded 闸门实测**：
  ```
  x64\Release\text2.exe --verify-frame-pipeline=rhi --frame-rhi-case=T12 --render-execution=threaded --frame-trace=off --frame-run-id=lead-m5c-threaded-gate --project=.
  ```
  → exit=2，stdout 空，stderr 为 `Only single execution is currently supported`（`audit\run\m5c\threaded_gate_stderr.log`；来源 `RuntimeFramePipelineVerification.cpp:154-155`）。
- **PBR Golden 失败/重跑记录**：首次 Release Golden 误用默认报告路径写到了 `docs/pbr_golden_verification_report.md`，已 `git checkout --` 还原并把结果复制到 `audit\run\m5c\mt-golden-Release.md`；之后统一用 `-ReportPath audit\run\m5c\...`。当前 `git status` 无 docs 改动痕迹。

## 5. 失败记录

| 编号 | 现象 | 根因 | 处理与复核 |
|---|---|---|---|
| M5-13 | `gl_disposition.ps1` 首跑 `Set-Content : A parameter cannot be found that matches parameter name 'Encoding'`；改用 `[IO.File]::WriteAllText` 后报 `Illegal characters in path` | Windows PowerShell 变量名大小写不敏感：`$OutSummary`（输出路径）被 `$outSummary`（Markdown 正文）覆盖 | 正文变量改名 `$summaryText`，统一用 `[IO.File]::WriteAllText($OutSummary, $summaryText, UTF8-no-BOM)` 写出；重跑成功，CSV 996 行、汇总表与 `gl_calls_raw.csv` 行数一致（脚本断言 total=996） |
| M5-14 | 首次 PBR Golden Release 跑把报告写进跟踪文档 `docs/pbr_golden_verification_report.md` | lead 初次调用未带 `-ReportPath`/`-DiscardCaptures` | `git checkout -- docs/pbr_golden_verification_report.md` 还原；报告复制到 `audit\run\m5c\mt-golden-Release.md`；Debug 与后续均显式 `-ReportPath audit\run\m5c\...` |
| M5-15 | M5c frame 全量轮 T02 未再现偶发 UI 差异 | 既有 UI 面板边缘偶发（M5-3/M5-12），负载相关；非 M5 改动 | 本轮 T02 `captureBadgeOnly=true`；未改阈值；根治留 M6 UI 冻结 |
| M5-16 | 全量回归期间无失败；`scene-Release.log` 中 44 次 `[run]` 与脚本 36 个 Mode 条目不同 | 脚本在 36 个模式外另有 8 次严格重开（3 个场景文件 × 后缀，`wa_a03_deleted_first` 少一次） | 计数已核对（36+8=44），非缺失/重复 |

## 6. 未测项与限制

- **B1–B4 代码迁移未开始**：无迁移后按批构建/回归；本轮仅为迁移前基线。
- **threaded 未开放**：`--render-execution=threaded` 在 CLI 被拒（见 §4）；“未归属调用不得进入 threaded”以闸门 + 归属表双保证；M8 放行前需按 §3 条件重审并重跑。
- **扫描口径限制**（沿用 M5b §1）：不含静态/间接构造、函数指针、静态析构、构造器触发的 GL；`GL_CALL` 等宏内按文本行计一次；`renderer/rhi/`（含 `GlExecutor.cpp`）与 T14 自建上下文窗口在白名单内，不计入 996。
- **本轮未重新编译**：无源码改动，exe 哈希与 M5b 提交轮一致；证据与 `e0f8899` 及 `A7DD…`/`8A17…` 绑定。PBR/scene/VFX/Golden 的 Debug 成绩来自同一 Debug 二进制（11:41:16 构建），未重编。
- `RuntimeVfxPerfVerification`、`RuntimeSolarSystemVerification` 的 readback/timing 仍为仅同步；`tools/legacyExperiments/LegacyExperimentRunner.cpp` 为实验工具，不参与产品路径。
- T02 的 UI 偶发差异（M5-3/M5-12）未根治，本轮未复现；M6 UI 冻结后应消除。

## 7. 复现

```
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\gl_inventory\gl_inventory_scan.ps1
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\gl_inventory\gl_disposition.ps1
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\verify_pbr.ps1 -Configuration Release -SkipBuild -DiscardCaptures
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\verify_scene.ps1 -Configuration Release -SkipBuild
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\verify_vfx.ps1 -Configuration Release -SkipBuild
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\verify_pbr_golden.ps1 -Configuration Release -SkipBuild -DiscardCaptures -ReportPath audit\run\m5c\mt-golden-Release.md
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\verify_frame_pipeline.ps1 -Configuration Release -Modes baseline,trace,time,scene,view,rhi -RunId lead-m5c-frame-release -SkipBuild
```
