# M10 记录 · 双线程独立验收、晋级评估与回退演练（2026-12-25）

> 仓库 `C:\Code\CodeOfC++\OpenGL_test\text2-refactor`，分支 `codex/multithread-render`；文档工作副本 `C:\Users\asus\Desktop\works\Render\multithread-render`（同步到仓库 `docs/multithread-render/`，逐文件 SHA-256 一致）。
> 关联：[M9 记录](m9-editor-transactions.md)、[回退演练记录](m10-rollback.md)、[独立验收报告（模板填写）](lead-m10-accept-release/report.md)、[D19](../docs/04-decisions.md)、[M10 问题记录](../docs/05-issues.md)、[T23/T24 矩阵](../docs/06-verification.md)、[05 性能试验与门槛](../docs/05-issues.md)。

## 摘要

| 条目 | 内容 |
|---|---|
| 日期 / 任务 | 2026-12-25（Asia/Shanghai）；任务板 task-78（比较器）、task-79（回退演练）、task-80（独立验收与报告，lead） |
| 仓库 HEAD（提交前） | `7c53f42dbd7c9412b8cc7dc8a93e71b9faddb864`（M9 关闭）；M10 改动：`tools/verify_frame_pipeline.ps1` 修改（`-Execution both`）、新增 `tools/compare_frame_runs.ps1`、`tools/test_compare_frame_runs.ps1`、验收文档；`?? project.ini` 不入库 |
| 独立重建 | 清空 `x64\Release`、`x64\Debug` 后 `audit\build_locked.ps1` 重建：Release exit 0（988 s，exe 17,190,912 B，2026-12-25 03:33:58，SHA-256 `2D3C10CC30C15FCB7E5D8C86423021DCB1351F0B343D060DB685C8E48FC5F731`）；Debug exit 0（967 s，exe 40,153,600 B，04:00:20，SHA-256 `7F277D735434A21899C89BB7692819624ACCAF9FAC053D514E6833F46BC9A356`）。与 M9 构建（Release `24913D9E…` 17,190,912 B、Debug `3A6AD739…`）同大小但散列不同（PE 时间戳/PDB GUID，见 M10-2） |
| 全量矩阵 | Release `lead-m10-accept-release`、Debug `lead-m10-accept-debug`：`-Execution both`，T01–T22 全部 Ok（32 个 manifest/轮，含 T17/T21/T18/T19/T20 的 single+threaded 各一）；T24/write-fail Release `lead-m10-t24-release`、Debug `lead-m10-t24-debug` 各 4 子断言 passed |
| 旧路径回归与自测 | `audit\run\m10\regression_summary.txt`：PBR/Scene/VFX/Golden × Release/Debug 8 步全 exit 0；`-EvidenceOnly` Release/Debug 通过（8 个证据模块自测，含 queue 166、runtime 245、editor 232 checks） |
| 比较器 | `tools\compare_frame_runs.ps1`（1319 行）+ `tools\test_compare_frame_runs.ps1`（967 行）：61 个合成用例/121 checks 全过（含缺轮次、程序散列不符、effective 错误、旧截图、样本不足、资源超限、耐久不合格等拒绝），exit 0/1/2 语义符合；**全部为合成样本，不是 T23 证据** |
| 回退演练 | [m10-rollback.md](m10-rollback.md)：独立 worktree @ `7c53f42` 干净重建 Release（exit 0，exe `54A0AA38…`），single 子集 T01/T15/T16/T17/T21 全 Ok、T17 threaded Ok，worktree 已清理 |
| 分档结论 | **自动正确性：通过（T01–T22 全量 × 双配置，T24/write-fail 自动子例双配置）**；**T23 性能对照：未测（不达标）**；**T24 人工清单：未签收**；**性能晋级：NotPromoted → 保持 single 默认、threaded 仅验证路径/实验**；独立人员签收：未完成（自动化验收由 lead 代行，I5 建议由独立验收人员按 §7 命令复建） |

## 1. 晋级判定（对照 05《性能试验及结论》第 5–6 条，L44–45）

| 门 | 要求 | 实际 | 判定 |
|---|---|---|---|
| 正确性门（自动） | T01–T22 与 T24 必需自动项全部通过 | Release/Debug 全量 both：T01–T22 全 Ok；T24/write-fail 4 子断言双配置 passed | 通过 |
| 正确性门（T23 运行身份/重叠/证据） | T23 运行身份、重叠、证据完整及资源上限检查通过 | 无真实 A/B/C（A0/A/B/C）运行；比较器仅合成 bundle 验证，未产生真实 T23 数据 | **未测** |
| 正确性门（T24 人工） | T24 人工记录齐备（含截图/录制时间与签收人） | 人工操作、镜头、画面、关闭未执行未签收 | **未签收** |
| 同步开销门 | B 相对 A P50/P95 回退 ≤ 5% | 未采集（无 A/B 真实配对） | **未测** |
| 性能晋级门 | C 相对 B 压力场景 P50 或 P95 改善 ≥ 10%、≥ 5/6 轮同向；各负载 P95/P99 回退 ≤ 5%；输入 P95 增量 ≤ 2 ms；无增长队列；稳态重叠证据 | 未采集（生产主循环仍 single，threaded 仅验证 harness；无 C 真实稳态） | **未测 → 不晋级** |

**结论**：由于 T23 未测、T24 人工未签收、A/B/C 真实配对未采集，**不能判为通过正确性门与性能晋级门**；按 05 L45 性能晋级门第 6 条「指标未覆盖或未达标则保持 single 默认，threaded 只作实验」，**默认执行方式维持 `single`，不合并原分支、不改默认、不启动第三线程**（这些属后续独立变更）。threaded 仍只在验证路径 `-Modes runtime,editor -Execution threaded|both` 可用（M8/M9 的 harness 范围），生产 `Application`/`RuntimeEditorLifecycle` 主循环未切换。**自动正确性证据充分**（T01–T22 全量双配置、T24/write-fail 自动子例双配置）；不能用自动通过代签 T23/T24 人工项。

## 2. T23–T24 比较器负样本验证（task-78）

`tools\compare_frame_runs.ps1` 读取 `frame-paired-acceptance/v1` bundle（身份/快照散列、36 轮配对、采样模式、截图、耐久、资源、重叠），输出 `Promoted` / `NotPromoted` / `Invalid`（exit 0 / 1 / 1，用法错 2；`-AsJson` 结构化结果、`-OutJson`/`-OutReport`、`-RequireFiles`），中文报告含配对表、门槛、最慢三帧、重叠、资源、耐久。

`tools\test_compare_frame_runs.ps1`：确定性合成 bundle（36 轮 = 3 负载 × {A-B,B-C} × 6 轮，每 variant 600 样本）+ 61 个正例/变异用例，逐项断言 Verdict/Code。实际运行（`audit\run\m10\test_compare_frame_runs.log`，EXIT=0，118.6 s）：

- `compare runs self-test passed=yes checks=121 fails=0`
- `CLI good exit=0 stdout=[FrameCompare verdict=Promoted code=Promoted runId=m10-synthetic reasons=0 gatesPassed=17/17 rounds=36]`
- `CLI invalid exit=1 stdout=[FrameCompare verdict=Invalid code=ExeHashMismatch runId=m10-synthetic reasons=1 gatesPassed=0/0 rounds=36]`
- `CLI notpromoted exit=1 stdout=[FrameCompare verdict=NotPromoted code=NotPromoted runId=m10-synthetic reasons=2 gatesPassed=15/17 rounds=36]`
- `CLI usage(no args) exit=2`

拒绝码覆盖：缺轮次/轮数不符/重复轮/顺序不交替/时间非法（RoundCountMismatch、MissingRound、MissingWorkload、OrderInvalid、DuplicateRound、RoundNumberInvalid、RoundTimeInvalid）；exe/程序散列不符或畸形（ExeHashMismatch、ProgramHashMismatch、HashMalformed）；effective 不符/执行政策违规/采样与追踪模式不符或混合/未知采样（EffectiveMismatch、ExecutionPolicyViolation、SamplingTraceMismatch、SamplingMixed、SamplingUnknown）；身份缺失/非法/负载集合不符/schema 错误；截图缺失/过期/迟到/帧号不符/散列不符/文件 mtime 过期/文件缺失（`-RequireFiles`）；样本数不符/样本非法（0、NaN）/预热或测量帧数不符/帧算术不符/回调与采样样数不符/延迟不一致/GPU 来源帧不足/未完成查询/队列未排空；资源峰值超限（槽/页/字节）；重叠证据缺失/无 witness/非正/帧序错误；耐久不足/失败/证据缺失或散列不符；以及 6 类 NotPromoted 门（stress 改善不足、方向不一致、P95/P99 回退、latency、sync-overhead、correctness）。

固定样例产物（未入库，`audit\run\m10\compare\`）：`good-{bundle.json,result.json,report.md}`、`invalid-{...}`、`notpromoted-{...}`、合成截图与耐久文件。

**边界**：全部为合成数据，**不是 T23 证据**；脚本头注释、`-Help`、报告均写明"无真实 T23 采集，需真实采集后才有结论"。默认容忍截图/耐久证据文件缺失（存在才校验散列/mtime），`-RequireFiles` 才强制落盘。

## 3. 独立重建与全量矩阵

### 3.1 重建

- 先清空 `x64\Release`、`x64\Debug`（`audit\run\m10\rebuild.ps1`），再 `audit\build_locked.ps1 -Configuration Release|Debug`（全局互斥锁；无增量），两次 exit 0：
  - Release：988 s，`x64\Release\text2.exe` 17,190,912 B，03:33:58，SHA-256 `2D3C10CC…F5F731`（日志 `audit\run\m10\rebuild-Release.log`）。
  - Debug：967 s，`x64\Debug\text2.exe` 40,153,600 B，04:00:20，SHA-256 `7F277D73…9A356`（日志 `audit\run\m10\rebuild-Debug.log`）。
- 重建后 exe 散列与 M9 提交时构建的 exe（Release `24913D9E0B9BA494…D72BFB6E`、Debug `3A6AD739E8E3CFFF…DDAF9A24`）不同但大小一致：源码未变，差异来自 MSVC 链接的 PE 时间戳与 PDB GUID（见 M10-2）。所有 M10 证据 manifest 记录 `executableHash`（Release `2D3C10CC…`、Debug `7F277D73…`）与 `commit=7c53f42…`、shaderHashes、machine。

### 3.2 全量矩阵（`-Execution both`）

`tools\verify_frame_pipeline.ps1 -Execution both`：对 `runtime`/`editor` case 各跑 single+threaded 两次（结果标签 `T17/single`、`T17/threaded` 等），其余模式（baseline/trace/time/scene/view/rhi/queue/ui）只跑 single（`ui` 的 T22 为单线程 UI 语义、不适用 threaded）。`-Execution threaded` 仍只许 `runtime`/`editor`；其它模式显式 threaded 仍 exit=2（回归验证）。

| runId | 配置 / 执行 | 结果 | 证据 |
|---|---|---|---|
| `lead-m10-accept-release` | Release / `-Execution both -Modes baseline,trace,time,scene,view,rhi,queue,runtime,editor,ui` | exit 0；`T01=Ok;T02=Ok;…;T16=Ok;T17/single=Ok;T17/threaded=Ok;T21/single=Ok;T21/threaded=Ok;T18/single=Ok;T18/threaded=Ok;T19/single=Ok;T19/threaded=Ok;T20/single=Ok;T20/threaded=Ok;T22=Ok`；32 个 manifest 全 `result.code=Ok` | `audit\run\m10\verify_both_release.log`、`audit\run\frame\lead-m10-accept-release\` |
| `lead-m10-accept-debug` | Debug / 同上 | exit 0；同一摘要（T01–T22、含 5 个 threaded 子项）；32 个 manifest 全 Ok | `audit\run\m10\verify_both_debug.log`、`audit\run\frame\lead-m10-accept-debug\` |
| `lead-m10-t24-release` | Release / `-Cases T24 -Subcases T24/write-fail` | exit 0；`Subcheck T24/write-fail - passed`；4 子断言 passed | `audit\run\m10\verify_t24_release.log`、`audit\run\frame\lead-m10-t24-release\` |
| `lead-m10-t24-debug` | Debug / 同上 | exit 0；4 子断言 passed | `audit\run\m10\verify_t24_debug.log`、`audit\run\frame\lead-m10-t24-debug\` |
| `lead-m10-evidence-only-release` | Release / `-EvidenceOnly` | exit 0；`Evidence validator self-tests passed. No engine case executed.` | `audit\run\m10\evidence_only_release.log` |
| `lead-m10-evidence-only-debug` | Debug / `-EvidenceOnly` | exit 0；同上 | `audit\run\m10\evidence_only_debug.log` |
| `m10-rollback-7c53f42`（worktree） | Release / single 子集 + T17 threaded | exit 0；`T01=Ok;T15=Ok;T16=Ok;T17=Ok;T21=Ok`；threaded T17 7/7 | [m10-rollback.md](m10-rollback.md)、`audit\run\m10\rollback\` |

### 3.3 关键观测（Release；Debug 同值）

- T01 baseline：`result.code=Ok`；T01 control-off 回放 `result.code=Ok`；首捕获 `40D25D9378EF22AB…DE86A26`（2,764,816 B）。
- T02：`FrameTrace mode=cpu frames=120 spans=1082`、`FrameTraceExport rows=1082`；`captureDiffPixels=1305`、`captureDiffBBox=[8,6,84,22]`、`captureBadgeOnly=true`、`determinism=identical-except-badge`；`FrameCheck id=T02 case=trace execution=single passed=yes`。
- T03：`FrameTrace mode=gpu frames=50 spans=451 gpu=450 ready=441 missing=9 pending=0 duplicate=0 unknown=0 expired=0 invalid=0`；导出 901 行。
- T04：`vectors=ok subchecks=8`；T05：`vectors=ok subchecks=6`；T06：`exact-impact/exact-escape/smooth-impact/smooth-escape` 各 `rows=2600 emitTick=55 durationTicks=734 retireTick=849 plans=3 anchors=1488 view0Rows=1112 view1=1488 preview=5`，`comparisons: impact=Ok;escape=Ok`。
- T07：`subchecks=6 stats=freeze legacy=zero`；T08：`subchecks=14 stats=delta legacy=zero`；T09：`subchecks=9 stats=idle legacy=zero`。
- T10：`subchecks=22 stats=prepare legacy=zero`；T11：`subchecks=24 stats=instances legacy=zero`。
- T12：`subchecks=22`；T13：`subchecks=10`；T14：`subchecks=19`（`owner-gate observed bound=1,rejected=1,fn=glGenTextures,sentinel=1,wrongOnOwner=0`）。
- T15：`FrameQueueStats case=T15 subchecks=6 passed=6 failed=0 failedChecks=0`（`stop-ready blockedAcquire=Closing,timeout=ok,readyCancelled=1`；`moved-from moveOnly=static,sourceNoop=ok`）；T16：`FrameQueueStats case=T16 subchecks=2 passed=2 failed=0 seeds=2,tickets=10000,modes=2`（`order=41,42,44,42Behind41=hidden,drainTimeout=ok,drainInvalid=4,…`）。
- T17：single `FrameRuntimeStats case=T17 subchecks=7 passed=7 failed=0 iterations=20 execution=single`；threaded 同 7/7；`shutdown-handshake rounds=20,aShutdown=20,bShutdown=20,cDoubleShutdown=20,cRestartSwapped=20,dShutdown=20,dReceipts=20,dBlocksReleased=20,dAcquireClosed=20,eShutdown=20,eAcquireClosed=20,ePublishFailed=20,maxShutdownMs=8`。
- T21：single `subchecks=4 passed=4 failed=0 rounds=100 resizes=515 zero=101 swaps=521 skipped=103 captures=23 targetAllocs=516 allocFailures=1`；threaded 同（`rounds=100/100,resizes=510,zero=100,swaps=510,skipped=100,captures=16`、`lost-surface`、`capture-chain` 同值）。
- T18：single/threaded 各 `FrameEditorStats case=T18 subchecks=7 passed=7 failed=0 scenarios=7`；T19：各 `subchecks=7 passed=7 failed=0 scenarios=20`；T20：各 `subchecks=8 passed=8 failed=0 scenarios=20`。
- T22：`FrameUiStats case=T22 subchecks=30 passed=30 failed=0 draws=13 skippedDraws=1 fontUploads=6 fontEvictions=1 stateRestores=13 wrongThreadRejects=1 cachedTextures=5 captures=14`。
- T24/write-fail：4 子断言 observed `errors=invalid-arguments,create-dir-failed,open-failed,wrongSize=invalid-arguments,state=unwritten,retake=none`；`locked=1,error=flush-failed,bytes=0,onDisk=0,expected=203,state=unwritten,retake=none`；`frame1=first-cancelled,frame2=none,frame3=last-cancelled,frame4=none`；`capture=ok,lastWritten=1,firstWritten=0,lastDeliveredAfterCaptureOnly=2,deliveredAfterSwap=4`；`FrameCaptureStats case=T24 subchecks=4 passed=4 failed=0`。

### 3.4 旧路径回归与证据自测

`audit\run\m10\run_regressions.ps1`（8 步：PBR、Scene、VFX、Golden × Release/Debug，`-SkipBuild`；日志 `audit\run\m10\m10-*.log`、摘要 `audit\run\m10\regression_summary.txt`）——最终重跑全部 exit 0（见 §6 M10-1）。`-EvidenceOnly` 双配置：`scene/view/rhi/ui` 自测 passed；`queue evidence self-test passed=yes checks=166`、`runtime evidence self-test passed=yes checks=245`、`editor evidence self-test passed=yes checks=232`；最后 `Evidence validator self-tests passed. No engine case executed.`。

## 4. 回退演练（task-79 / save-p1）

详见 [m10-rollback.md](m10-rollback.md)。摘要：独立 worktree `C:\Code\CodeOfC++\OpenGL_test\text2-m10-rollback` detached @ `7c53f42`；复制未跟踪 `audit\build_locked.ps1`；Release 重建 exit 0（exe 17,190,912 B、`54A0AA38…`）；`-Modes baseline,queue,runtime -RunId m10-rollback-7c53f42` exit 0（T01/T15/T16/T17/T21 Ok）；`-Modes runtime -Cases T17 -Execution threaded -RunId m10-rollback-7c53f42-threaded` exit 0（7/7）；`git worktree remove --force` 已清理；主仓库未 checkout/stash/commit；`audit\run\m10\rollback\` 保留 6 个 manifest 与日志副本。回退命令：worktree 重建复跑，或主工作树 `git checkout 7c53f42` 后重建；"默认 single" 即不传 `--render-execution=threaded`。

## 5. 未测、未签收与已知限制

- **T23 未测（不达标）**：无真实 Release x64 1920×1080 的 A0/A/B/C 采集（生产仍 single、无 C 稳态；`both` 只是验证 harness 的 single/threaded 两种执行）；无 A/B、B/C 各 6 轮配对、无 10 分钟耐久采集、无真实时间交互时钟测试；无真实 A0/A 等价性复测与 B/C 交叉测量。比较器负样本自测与合成 bundle 只证明"无效结论会被拒"，不构成 T23 证据。**未用平均值或其他负载抵消；未就地放宽任何门槛。**
- **T24 人工清单未签收**：同机切换两模式、普通编辑器高速拖动/框选/属性切换/窗口最小化恢复、太阳系 9 并绕看尾部/切场/退出的人工观察、截图或录像时间、签收人均未提供；自动 T24/write-fail 通过不代签人工。
- **独立签收未完成**：本次自动验收由 lead 执行（I5 建议由独立验收人员按 §7 复建复核）；修复与验收由同一集成人串行完成时，独立复现仍待外部人员执行。
- **threaded 覆盖面**：仅 T17/T21/T18/T19/T20 的真实设备 harness；生产 `Application`/`RuntimeFrameRunner`/`RuntimeEditorLifecycle` 主循环仍 single，`--render-execution=threaded` 仅对 `runtime`/`editor` 开放。T22 UI 为 single 语义。窗口/显示器刷新率/VSync/VRR 等未做真实显示延迟测量（05 L46 第 7 条之外项留未测）。
- **硬件/环境**：`LAPTOP-VGABM6H2`、AMD Radeon(TM) Graphics、Windows x64、16 逻辑核、31.2 GB 内存；实测视口 1280×720（验证默认），未做 1920×1080 性能采集。
- 比较器默认不要求截图/耐久文件落盘（合成自测口径），真实采集时须 `-RequireFiles` 并归档。
- 磁盘：演练前 10.25 GB → Release 重建后 8.04 GB → worktree 清理后 9.52 GB（见回退记录）。

## 6. 失败与修复（详见 [05 M10 问题记录](../docs/05-issues.md)）

| 编号 | 现象 | 根因 | 处理与复核 |
|---|---|---|---|
| M10-1 | 首轮 8 步回归中 4 个 Debug 步骤 exit=1（1 s 内失败） | 与 Debug 重建并发执行，`x64\Debug\text2.exe` 正在被 MSBuild 重写/锁定 | 等 Debug 重建完成（exit 0）后重跑 `run_regressions.ps1`，8 步全 exit 0（`regression_summary.txt`） |
| M10-2 | 独立重建后 exe SHA-256 与 M9 提交构建不同（Release `2D3C10CC…` vs `24913D9E…`；Debug `7F277D73…` vs `3A6AD739…`） | MSVC 链接器写入 PE 时间戳与 PDB GUID，每次重建不同；源码/大小一致（17,190,912 B / 40,153,600 B） | 非缺陷；报告中记录重建后散列并作为本轮 `executableHash`，不宣称二进制可复现 |
| M10-3 | 首轮比较器自测 `fails=18`（121 checks） | save-p2 开发中：合成 bundle 样本数校验/报告门槛与 CLI 退出码不一致等 | 修复后 `test_compare_frame_runs.ps1` 121 checks 全过（exit 0，118.6 s） |
| M10-4 | T23 性能晋级门无法执行 | 生产主循环仍 single；无真实 A/B/C 采集与稳态重叠证据 | 记录未测/不达标；保持 single 默认，threaded 仅实验 |
| M10-5 | `-Execution both` 下 `ui` 等非 runtime/editor 模式（T22）无 threaded 语义 | `both` 对非 runtime/editor 只跑 single（设计）；显式 `-Execution threaded` 对其它模式仍 exit=2 | 驱动与 06/07 记录一致；T22 单线程 30 子断言通过 |

## 7. 复现命令

```powershell
cd C:\Code\CodeOfC++\OpenGL_test\text2-refactor
# 独立重建（先清空 x64\Release、x64\Debug）
powershell.exe -NoProfile -ExecutionPolicy Bypass -File audit\run\m10\rebuild.ps1 -Configuration Release
powershell.exe -NoProfile -ExecutionPolicy Bypass -File audit\run\m10\rebuild.ps1 -Configuration Debug
# 全量双执行矩阵
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\verify_frame_pipeline.ps1 -Configuration Release -SkipBuild -Execution both -Modes baseline,trace,time,scene,view,rhi,queue,runtime,editor,ui -RunId lead-m10-accept-release
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\verify_frame_pipeline.ps1 -Configuration Debug -SkipBuild -Execution both -Modes baseline,trace,time,scene,view,rhi,queue,runtime,editor,ui -RunId lead-m10-accept-debug
# T24/write-fail 与证据自测（两配置）
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\verify_frame_pipeline.ps1 -Configuration Release -SkipBuild -Cases T24 -Subcases T24/write-fail -RunId lead-m10-t24-release
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\verify_frame_pipeline.ps1 -Configuration Debug -SkipBuild -Cases T24 -Subcases T24/write-fail -RunId lead-m10-t24-debug
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\verify_frame_pipeline.ps1 -Configuration Release -SkipBuild -EvidenceOnly -RunId lead-m10-evidence-only-release
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\verify_frame_pipeline.ps1 -Configuration Debug -SkipBuild -EvidenceOnly -RunId lead-m10-evidence-only-debug
# 旧路径回归（8 步）
powershell.exe -NoProfile -ExecutionPolicy Bypass -File audit\run\m10\run_regressions.ps1
# 比较器负样本自测
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\test_compare_frame_runs.ps1 -OutDir audit\run\m10
# 回退演练见 acceptance\m10-rollback.md §2
```

## 8. 证据路径

- 证据根：`audit\run\frame\lead-m10-accept-{release,debug}\{Release,Debug}\{single,threaded}\{baseline,trace,time,scene,view,rhi,queue,runtime,editor,ui}\`（32 个 manifest/轮）；`lead-m10-t24-{release,debug}`；`audit\run\frame\m10-rollback-7c53f42*`（worktree 已删，manifest 副本在 `audit\run\m10\rollback\manifests\`）。
- 日志/构建：`audit\run\m10\verify_both_{release,debug}.log`、`verify_t24_{release,debug}.log`、`evidence_only_{release,debug}.log`、`rebuild-{Release,Debug}.log`、`m10-*.log`、`regression_summary.txt`、`test_compare_frame_runs.log`、`compare\`。
- 脚本：`audit\run\m10\rebuild.ps1`、`run_regressions.ps1`、`patch_driver_both.py`；`audit\run\m10\rollback\ROLLBACK.md`。
- 回退：`audit\run\m10\rollback\`（ROLLBACK.md、build.log/.exit、rollback-run-single/threaded.log/.exit、manifests\）；桌面 `multithread-render\audit-m10-rollback.md` 及副本。
- 提交：`M10_HASH`（`test(frame): 记录双线程独立验收与晋级结论`）。
