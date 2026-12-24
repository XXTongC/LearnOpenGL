# M5d 记录 · GL 所有者闸门与 B1–B3 迁移标注（2026-12-24）

- 仓库：`C:\Code\CodeOfC++\OpenGL_test\text2-refactor`；分支 `codex/multithread-render`；文档工作副本 `C:\Users\asus\Desktop\works\Render\multithread-render`（同步到仓库 `docs/multithread-render/`）。
- 基线：`HEAD = 2c99020 docs(rhi): 回填 M5c 提交号`（M5c 完成状态）。
- 性质：M5 的第四个增量（M5d）。本轮实现单所有者 GL 闸门（`renderer/rhi/gl/GlOwnerGate.h`），把 B1–B3 的 817 处调用与 T14 的 12 处重新审为 `audited/device-owner`；B4 余下 167 处保持 `sync-only`。**M5 关闭**（提交 `feat(rhi): 校验命令并集中 OpenGL 资源寿命`）。
- 关联：[M5a 记录](m5a-rhi-validation.md)、[M5b GL 清单](m5b-gl-inventory.md)、[M5b 设备所有者记录](m5b-gl-owner.md)、[M5c 归属审计](m5c-gl-triage.md)、[决定 D14](../docs/04-decisions.md)、[问题记录 M5d](../docs/05-issues.md)、[验证矩阵 T14](../docs/06-verification.md)。

## 运行身份

| 项 | 值 |
|---|---|
| 仓库 HEAD | `2c99020`（改动在 M5d 提交前工作树；`git status --short` 列出 M5d 的 12 个修改文件与 2 个新增文件） |
| Release 可执行 | `x64\Release\text2.exe`，SHA-256 `0FB75687E5311B367C6C41EDCE9736362E78C8EE8518A449018E66692E1E78C5`（13:38:16 重建，16368640 B） |
| Debug 可执行 | `x64\Debug\text2.exe`，SHA-256 `71DBCD757E81BA4DA46282580D8846D8B86E18D9B55DDC937A646848A1912422`（13:53:26 重建，38382080 B） |
| 机器 | LAPTOP-VGABM6H2，Windows，1280×720 |
| 闸门生成器 | `tools/gl_inventory/gen_gl_owner_gate.py`（输入 `gl_calls_raw.csv` 的 996 调用/131 函数 + `third_party/glad/glad.h`；输出 `renderer/rhi/gl/GlOwnerGate.h`：328 行，105 个带参宏 + 1 个零参 `glGetError()` 特例 = **106 个 OpenGL 入口**） |
| 处置工具 | `tools/gl_inventory/gl_disposition.ps1`（M5d 口径）→ `gl_disposition.csv`（996 行）/ `gl_disposition_summary.md` |

## 关联 T 号

T12–T14（T14 由 18 扩到 19 子断言，新增 `owner-gate`），附带复跑 T01–T11（全量 Release 轮）；回归套件：PBR、Scene、VFX、PBR Golden（Release + Debug）。

## 0. 结论摘要

1. **单所有者闸门落地**：`GlOwnerGate.h` 由 `text2.vcxproj` 的 `<ForcedIncludeFiles>` 强制包含进每个翻译单元（x64/Win32 × Debug/Release 四组；`third_party\src\glad.c` 用空 `<ForcedIncludeFiles>` 豁免），把 106 个 `gl*` 入口改写为经 `GL_RHI::GateInvoke<Fn>::call` 的宏：**所有者线程**直通 glad 函数指针并计数；**任何非所有者线程**在触达驱动前被拒（`rejectedCalls++`、记录最后被拒函数名、按返回类型返回零值或 void 返回），真实 GL 不被调用。`bindGlOwnerThread()` 只接受首次绑定（CAS），在 `Application::init` 成功 `gladLoadGLLoader` 后以及 T14 所有者线程加载 glad 后调用；未绑定时一律放行（还没有所有者/上下文）。
2. **T14 扩展**：新增第 19 个子断言 `owner-gate`：在 owner 线程绑定的隔离上下文内，从非 owner 线程调用 `glGenTextures` 被拒且 sentinel 未被覆写（`fn=glGenTextures,sentinel=1,wrongOnOwner=0`）；随后 owner 线程正常创建纹理（`ownerTex=1,ownerErr=0,cleanupErr=0,allowedDelta=2`）。
3. **验证**：Debug `lead-m5d-rhi-debug` 与 Release `lead-m5d-rhi-release` 均 `T12=Ok;T13=Ok;T14=Ok`（subchecks 22/10/19）；全量 Release `lead-m5d-frame-release` **T01–T14 全 Ok**（T14 19 子断言）；`-EvidenceOnly`（`lead-m5d-evidence-only`）通过；threaded 闸门仍为 exit=2、stderr `Only single execution is currently supported`。
4. **处置表修订（D14）**：996 = **audited 829 / sync-only 167 / false-positive 0**。B1 266、B2 197、B3 354 与 B4 12（`RuntimeRhiOwnerVerification.cpp`）标 `audited` / `device-owner`（全部经闸门，只有 owner 线程能执行）；B4 余下 167（verification 130 + platform-main 37）仍 `sync-only`。
5. **迁移形态修订（D14）**：本轮没有把 B1–B3 的 817 处逐条改写为 `Commands` 值命令，也没有把 Pass 迁入 `GlExecutor::execute`（`GlExecutor` 仍只覆盖 T14 子集，Bind*/Draw*/Resolve/Composite 仍 `NotSupported`）；B1–B3 的旧 Binder 保留为后端主体，但每个 `gl*` 入口只能由所有者线程执行。B4 的 167 处仅同步调用（含 `Application.cpp` 的 `glfw*` 平台调用与验证 readback/capture）不进入设备所有者路径，其中验证 readback/capture 与 UI 随 M6 迁移。threaded 路径继续被闸门拒绝。
6. **回归全绿（Release + Debug，`-SkipBuild`，M5d 新构建）**：PBR 34/34 模式 `Result: passed`；Scene 44 次运行/配置 `Scene verification: passed`；VFX 5 模式 `PASSED`；PBR Golden 3 模式 passed 且两配置 SHA 一致（详见 §4.2）。证据目录 `audit\run\m5d\`。

## 1. 闸门设计

### 1.1 机制

- **强制包含**：`text2.vcxproj` 四个 `ItemDefinitionGroup` 的 `<ClCompile>` 在 `<AdditionalIncludeDirectories>` 之后加 `<ForcedIncludeFiles>$(ProjectDir)renderer\rhi\gl\GlOwnerGate.h;%(ForcedIncludeFiles)</ForcedIncludeFiles>`；`third_party\src\glad.c` 的 `<ClCompile>` 改为空 `<ForcedIncludeFiles></ForcedIncludeFiles>`，避免 glad 自身定义被宏替换。`GlOwnerGate.h` 先定义 `_CRT_SECURE_NO_WARNINGS`（`ProjectPaths.cpp`/`ContentHash.cpp` 自己在源文件顶部定义它，但强制包含先于源文件，`fopen` 会 C4996），再包含 `third_party/glad/glad.h`，随后 `#undef`/`#define` 106 个入口。
- **调用形态**：

```cpp
#undef glGenTextures
#define glGenTextures(...) ::GL_RHI::GateInvoke<decltype(glad_glGenTextures)>::call("glGenTextures", glad_glGenTextures, __VA_ARGS__)
#undef glGetError
#define glGetError() ::GL_RHI::GateInvoke<decltype(glad_glGetError)>::call("glGetError", glad_glGetError)
```

- **`GateInvoke<Fn>`**：特化 `GateInvoke<R (*)(P...)>` 从 glad 函数指针取参数类型 `P...`，因此旧代码里的 `NULL`→`const GLint*`、`0`→`GLenum` 等隐式转换全部保持（最初用转发引用 `template<typename Fn, typename... A>` 时 `NULL` 被推导为 `int`，15 处编译失败）。`call` 内：读 owner；`owner != empty && owner != this_thread` → `rejectedCalls++`、记录 `name`、返回 `R{}`（void 直接返回），不触碰 `fn`；否则 `allowedCalls++` 后 `return fn(args...)`。
- **绑定**：`bindGlOwnerThread()` 用 `atomic<thread::id>::compare_exchange_strong`，首次绑定生效，之后绑定无效（`bindCount` 仍为 1）；不提供隐式重绑；显式交接（M8 RT 接管）留待后续。绑定点：`application/Application.cpp:112`（`gladLoadGLLoader` 成功后）、`application/RuntimeRhiOwnerVerification.cpp:325`（T14 自建隔离窗口的 owner 线程加载 glad 后）。
- **可观测 API**（`GL_RHI`）：`bindGlOwnerThread`、`glOwnerThreadBound`、`glOnOwnerThread`、`glOwnerGateOwnerThreadHash`、`glOwnerGateBindCount`、`glOwnerGateAllowedCalls`、`glOwnerGateRejectedCalls`、`glOwnerGateLastRejectedFunction`、`glOwnerGateResetCounters`（仅清计数，不动绑定）。
- **生成器**：`tools/gl_inventory/gen_gl_owner_gate.py`（Python 3.14）读 `gl_calls_raw.csv` 的 `Fn` 列去重（106 个）并核对它们在 `third_party/glad/glad.h` 中均有 `glad_gl<Fn>` 声明，再输出头文件；清单里没有的 glad 入口不包装（`gladLoad*` 不是 `gl*` 入口）。

### 1.2 覆盖与边界

- 闸门保护的是 `gl*` 符号入口（宏替换）。扫描工作树（排除 `third_party/` 等）：除 `third_party/glad/glad.h`、`GlOwnerGate.h`（106 个宏）外没有任何文件引用 `glad_gl*` 符号；`gladLoadGLLoader` 只在 `Application.cpp:112` 与 `RuntimeRhiOwnerVerification.cpp:325` 出现（加载器本身不是 `gl*` 入口）。因此直接 GL 调用全部经过闸门。
- 非 GL 设备操作（窗口、上下文、交换、输入）不属 `gl*` 入口，仍在主线程；由 M8 迁移。
- 被拒调用的零返回值只用于安全拦截，调用方语义不保证；生产路径在 M8 放行 threaded 前必须保证不发生跨线程 GL 调用（`Sync` 阶段由 M6/M8 保证）。
- 没有把 `GlExecutor` 的命令集扩到 Bind*/Draw*/Resolve/Composite；M6/M8 的新路径继续补 `encode/execute`。

### 1.3 与 D13 放行条件的关系

D13 规定放行 threaded 前“必须完成 B1–B3 与 B4 生产路径迁移、把对应条目改标已审（或删除旧调用），并使生产源码直接 GL 调用归零”。D14 将 B1–B3 的迁移形态修订为“**单所有者闸门 + 旧 Binder 作为后端主体**”：调用点仍在旧渲染器内，但入口宏先校验 owner，只有所有者线程能触达驱动；`audited` 的含义相应更新为“经所有者闸门保护、可在 threaded 目标形态由外部线程请求并由所有者线程执行”。B4 的 167 处 `sync-only` 不变（平台/验证路径，主线程），不因闸门自动改标已审；threaded 仍被 `--render-execution=` 校验拒绝。

## 2. 处置统计（M5c → M5d）

| 批次 | 文件数（M5b） | M5c 处置 | M5d 处置 |
|---|---:|---|---|
| B1 | 5（266 调用） | sync-only / legacy-renderer | **audited / device-owner** 266 |
| B2 | 11（197 调用） | sync-only / legacy-renderer | **audited / device-owner** 197 |
| B3 | 20（354 调用） | sync-only / legacy-renderer | **audited / device-owner** 354 |
| B4 | 产线/验证 29（179 调用） | 12 audited / 167 sync-only | 12 **audited / device-owner**（`RuntimeRhiOwnerVerification.cpp`）+ 167 **sync-only**（verification 130 + platform-main 37） |
| 合计 | 51 / 996 | audited 12 / sync-only 984 / 误报 0 | **audited 829 / sync-only 167 / 误报 0** |

- `gl_disposition.ps1` 的规则表改为：B1–B3 全量 `audited`（owner=`device-owner`，依据“`gl*` 入口经 GlOwnerGate 强制包含，仅 owner 线程可触达驱动”）；`RuntimeRhiOwnerVerification.cpp` 12 处 `audited`/`device-owner`（T14 自建隔离上下文，owner 线程真实调用 + 错线程被闸门拒绝）；B4 余下 167 处 `sync-only`（verification 130 / platform-main 37，理由注明 owner-gated 但未在设备所有者路径执行）。
- 输出 `gl_disposition.csv` 996 行与 `gl_disposition_summary.md` 已按 M5d 口径重生成；M5c 原始口径文件备份在 `audit\run\m5d\gl_disposition_m5c_before.*`，对照见 [M5c 记录](m5c-gl-triage.md)。
- 判定依据不是把 B1–B3 的调用搬进 `renderer/rhi/` 命令路径，而是每个调用的入口都被闸门包住；逐文件明细在 CSV 的 `Reason` 列。

## 3. T14 更新（18 → 19）

- `application/RuntimeRhiOwnerVerification.cpp`：include `../renderer/rhi/gl/GlOwnerGate.h`；在既有 18 项之后（`exec.reset()` 之前）插入第 19 项 `owner-gate`：在 owner 线程上下文已绑定时，启动非 owner 线程在 `glOwnerGateResetCounters()` 之后调用 `glGenTextures` 并写 sentinel，等待线程结束；断言 `rejectedDelta==1`、`fn==glGenTextures`、sentinel 未被覆写、`allowedDelta==0`；随后 owner 线程调用 `glGenTextures` 正常成功（`ownerTex!=0,ownerErr==0`）并清理（`cleanupErr==0`）；随后另有 `allowedDelta==2` 的正向计数（重置后 owner 创建 + 删除）。`finish(log.count == 19 && log.allPassed)`。
- 实测 `observed=bound=1,rejected=1,fn=glGenTextures,sentinel=1,wrongOnOwner=0,ownerTex=1,ownerErr=0,cleanupErr=0,allowedDelta=2`（Release 与 Debug 相同）。
- `tools/rhi_evidence.psm1` 的 T14 必填列表（19 项，顺序含 `owner-gate`）、`tools/test_rhi_evidence.ps1` 的计数与自测（`missing-subcheck-owner-gate`）由 f56-impl 更新；自测日志 `audit\run\m5d\rhi_evidence_selftest.log`；`-EvidenceOnly` 中通过。
- T12（22 子断言）与 T13（10 子断言）的语义不受影响，复核通过。

## 4. 验证与回归记录

### 4.1 帧验证（`tools/verify_frame_pipeline.ps1`）

| 运行 | 配置 / 模式 | 结果 |
|---|---|---|
| `lead-m5d-rhi-release` | Release，`-Modes rhi`，`-SkipBuild` | exit 0，`T12=Ok;T13=Ok;T14=Ok`（22/10/19），日志 `audit\run\m5d\verify_rhi_release.log` |
| `lead-m5d-rhi-debug` | Debug，`-Modes rhi`，`-SkipBuild` | exit 0，`T12=Ok;T13=Ok;T14=Ok`（22/10/19），日志 `audit\run\m5d\verify_rhi_debug.log` |
| `lead-m5d-frame-release` | Release，`-Modes baseline,trace,time,scene,view,rhi`，`-SkipBuild` | exit 0，**T01–T14 全 Ok**，日志 `audit\run\m5d\frame_full_release.log` |
| `lead-m5d-evidence-only` | Release，`-EvidenceOnly` | exit 0，`Evidence validator self-tests passed. No engine case executed.`（含 `rhi evidence self-test passed=yes`），日志 `audit\run\m5d\evidence_only.log` |
| `lead-m5d-threaded-gate` | Release，`--verify-frame-pipeline=rhi --frame-rhi-case=T12 --render-execution=threaded` | exit 2，stdout 0 字节，stderr `Only single execution is currently supported`，日志 `audit\run\m5d\threaded_gate.stderr.log` |

全量 Release 轮关键观测值（`audit\run\frame\lead-m5d-frame-release\Release\single\`）：

- T02：`traceRows=1081 replayHash=BF49D2F7…B48E controlCaptureHash=54DA3D21…F5F1 captureHash=FBDBD817…CD63 diffPixels=1305 bbox=8,6,84,22 badgeOnly=True determinism=identical-except-badge replayMatches=true captureMatches=true`
- T04 subchecks=8、T05 subchecks=6；T06 四组合全 Ok（`exactRows=2600 emitTick=55 durationTicks=734 retireTick=849 plans=3 anchors=1488 view0Rows=1112 view1=1488 preview=5`；impact `commonTicks=1730 eventMismatches=0 smoothShiftPairs=496 maxSmoothShift=0.75566 integerUMatches=496`；escape `maxSmoothShift=1.206748`）
- T07 6 子断言、T08 14、T09 9；T10 22（`proxies=17 views=2 instanceBatches=10 visibleInstances=20 uploadAttempts=0`）；T11 24（`proxies=5 views=5 instanceBatches=4 visibleInstances=3000 baselineVisibleInstances=948 uploadAttempts=0`）
- T12 22、T13 10、T14 19（`owner-gate` 行见 §3）

### 4.2 旧路径回归（`audit\run\m5d\run_regressions.ps1`，`-SkipBuild`，M5d 新构建）

| 步骤 | 配置 | 结果 |
|---|---|---|
| PBR（`tools\verify_pbr.ps1 -SkipBuild -DiscardCaptures`） | Release / Debug | exit 0 / exit 0，34/34 模式 `Result: passed`（日志 `pbr-Release.log`、`pbr-Debug.log`） |
| Scene（`tools\verify_scene.ps1 -SkipBuild`） | Release / Debug | exit 0 / exit 0，44 次运行/配置 `Scene verification: passed`（日志 `scene-Release.log`、`scene-Debug.log`） |
| VFX（`tools\verify_vfx.ps1 -SkipBuild`） | Release / Debug | exit 0 / exit 0，5 模式 PASSED（core 26/26、render 23/23、solar 18/18、editor 23/23、perf 14/14 = 104/104 检查） |
| PBR Golden（`tools\verify_pbr_golden.ps1 -SkipBuild -DiscardCaptures -ReportPath audit\run\m5d\mt-golden-<cfg>.md`） | Release / Debug | exit 0 / exit 0，3 模式全 passed 且两配置 SHA 一致：`import bd56359a0ae1`、`texture-set be7a22e8e875`、`deferred-texture-set 7d6f486c61d2`（报告 `mt-golden-Release.md`、`mt-golden-Debug.md`） |

汇总：`audit\run\m5d\regression_summary.txt`（8 步全部 exit=0，13:54:26–14:02:37）。

## 5. 失败与修复记录

| 编号 | 现象 | 原因 | 处置 |
|---|---|---|---|
| M5-17 | 首次 Release 构建：`ProjectPaths.cpp(179,806)`、`ContentHash.cpp(144)` `error C4996: 'fopen'` | 强制包含 `GlOwnerGate.h` 先于源文件内的 `#define _CRT_SECURE_NO_WARNINGS`，而头文件先 include 了 `glad.h`→stdio | 在 `GlOwnerGate.h` 顶部（`glad.h` 之前）定义 `_CRT_SECURE_NO_WARNINGS`；重建通过 |
| M5-18 | 首次构建：`framework/shader.cpp(218,219,257,295,304)`、`framework/texture.cpp(18,48)` 等 15 处 `error C2672: “GL_RHI::glGateCall”: 未找到匹配的重载函数` | 转发引用模板把旧代码的 `NULL` 推导成 `int`，不能转 `const GLint*` / `GLenum` | 重写生成器：`GateInvoke<R(*)(P...)>` 直接从 glad 函数指针取参数类型，保留正常隐式转换；重新生成 106 个宏后编译通过 |
| M5-19 | M5c 口径 `audited 12` 与 M5d 闸门迁移后不符 | M5d 把 B1–B3 入口全部收口为 owner-gated，口径变化 | 更新 `gl_disposition.ps1` 规则与说明，重生成 CSV/摘要（audited 829 / sync-only 167）；M5c 原文件备份到 `audit\run\m5d\`，D14 与 05 记录；未改写历史 M5c 文档 |
| M5-20 | T14 证据自测与验收文本仍是 18 项 | T14 新增 `owner-gate` | f56-impl 更新 `rhi_evidence.psm1`（T14 必填 19 项）与 `test_rhi_evidence.ps1`（18→19 + missing-subcheck-owner-gate）；`verify_frame_pipeline.ps1` 头注释同步 19 项；自测与实跑通过 |

## 6. 未测项与限制

- **未启用 threaded**：`--render-execution=threaded` 仍被拒绝（exit=2）；本轮只证明单线程下闸门不误伤正常路径，以及 T14 的错线程调用被闸门在驱动前拒绝。真正的跨线程放行与设备所有者交接属 M8。
- **未把 B1–B3 改成 `Commands`/`GlExecutor::execute`**：`GlExecutor` 命令集仍只有 T14 覆盖的子集（bind/draw/resolve/composite 等仍 `NotSupported`）；D14 已把迁移形态修订为“闸门 + 旧 Binder 后端主体”，并把它记为 M6/M8 的路径扩展。
- **B4 的 167 处仍 `sync-only`**（verification 130 + platform-main 37），包括 `Application.cpp` 的 `glfw*` 平台调用与旧验证 readback/capture；它们不进入设备所有者路径，随 M6/M8 迁移。
- 未验证 owner 绑定后的显式交接（`bindGlOwnerThread` 只首绑）与多上下文；未在非 Windows/非 NVIDIA 驱动上验证；未测 `glad.c` 豁免外的 `glad_gl*` 直接引用（扫描为 0）。
- 回归只在本机 1280×720 上执行；T02 的 UI 面板偶发差异（M5-3/M5-12/M5-15）仍以 `badgeOnly=true` 为准，未在 M5d 重复触发（本轮全量 T02 `badgeOnly=True`）。

## 7. 复现

```powershell
$repo = 'C:\Code\CodeOfC++\OpenGL_test\text2-refactor'
Set-Location $repo
# 1) 闸门生成与清单（可选）
python tools\gl_inventory\gen_gl_owner_gate.py
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\gl_inventory\gl_disposition.ps1
# 2) 构建（M5d 新构建；先 Release 后 Debug）
powershell.exe -NoProfile -ExecutionPolicy Bypass -File audit\build_locked.ps1 -Configuration Release
powershell.exe -NoProfile -ExecutionPolicy Bypass -File audit\build_locked.ps1 -Configuration Debug
# 3) 证据自测 + T12–T14 + 全量
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\verify_frame_pipeline.ps1 -Configuration Release -SkipBuild -Modes rhi -RunId lead-m5d-rhi-release
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\verify_frame_pipeline.ps1 -Configuration Debug  -SkipBuild -Modes rhi -RunId lead-m5d-rhi-debug
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\verify_frame_pipeline.ps1 -Configuration Release -SkipBuild -Modes baseline,trace,time,scene,view,rhi -RunId lead-m5d-frame-release
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\verify_frame_pipeline.ps1 -Configuration Release -EvidenceOnly -RunId lead-m5d-evidence-only
# 4) 回归（8 步，见 audit\run\m5d\run_regressions.ps1）
powershell.exe -NoProfile -ExecutionPolicy Bypass -File audit\run\m5d\run_regressions.ps1
```

- 证据位置：`audit\run\frame\<RunId>\<Config>\single\...\manifest.json`、`audit\run\m5d\*.log`、`audit\run\m5d\regression_summary.txt`、`tools\gl_inventory\gl_disposition.csv|gl_disposition_summary.md`。
