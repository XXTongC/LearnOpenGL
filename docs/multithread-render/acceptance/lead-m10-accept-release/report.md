# 多线程渲染 · 独立验收记录

| 条目 | 内容 |
|---|---|
| runId、日期与签收人 | `lead-m10-accept-release`（Release）、`lead-m10-accept-debug`（Debug）、`lead-m10-t24-release`、`lead-m10-t24-debug`、`lead-m10-evidence-only-release`、`lead-m10-evidence-only-debug`；2026-12-25（Asia/Shanghai）；自动化验收执行/签收：lead（集成人代行，独立验收人员尚未签收） |
| A0 原版、A 夹具提交、B/C 候选、规格提交及差异 | A0=`389ee34`，A 夹具=M0 `4f5f5ff`，B=候选 single（HEAD `7c53f42`，相对 A 的差异为 M1–M9 提交），C=同一候选 threaded；规格 M0–M9 已记录。**T23 的 A0/A 复测与 A/B、B/C 真实配对未执行**；本报告仅覆盖自动正确性与回退演练 |
| exe、场景、着色器、配置、输入散列 | 独立重建（清空 `x64\Release`、`x64\Debug` 后）：Release `text2.exe` 17,190,912 B，2026-12-25 03:33:58，SHA-256 `2D3C10CC30C15FCB7E5D8C86423021DCB1351F0B343D060DB685C8E48FC5F731`；Debug 40,153,600 B，04:00:20，SHA-256 `7F277D735434A21899C89BB7692819624ACCAF9FAC053D514E6833F46BC9A356`；配置 Release/Debug；commit `7c53f42dbd7c9412b8cc7dc8a93e71b9faddb864`；fixture=`solar`；各 manifest 记录 `shaderHashes`（92 项）与 `inputs`（14 项），路径见 §证据位置 |
| 平台、设备、驱动、DPI、分辨率、刷新、功耗 | `LAPTOP-VGABM6H2`；AMD Radeon(TM) Graphics；Windows x64；16 逻辑核；31.2 GB 内存；验证视口 1280×720（`requestedWidth/Height`）；驱动版本、DPI、刷新率、功耗策略、VSync/VRR：**unknown（未采集，不宣称）** |
| requested / effective / sampling / trace / VSync / VRR | requested=effective：`single` 或 `threaded`（`both` 下仅 runtime/editor 各执行一次，结果标签 `T17/single`、`T17/threaded` 等；其余模式 single）；sampling=`exact`；trace=`off`（T02 用 `cpu`、T03 用 `gpu` 追踪轮）；VSync/VRR：unknown（隐藏验证窗口，无显示观测） |
| 命令、工作目录、重现路径、证据位置 | 复现命令与工作目录见本文件末节与 [M10 记录](../m10-independent-acceptance.md) §7；每次运行的 `workingDirectory` 为 `audit\run\frame\<runId>\<Config>\<execution>\<mode>\<case>`；证据根 `audit\run\frame\lead-m10-accept-{release,debug}\`、`lead-m10-t24-{release,debug}\` 及 `audit\run\m10\`；本报告路径 `docs\multithread-render\acceptance\lead-m10-accept-release\report.md` |

## 自动检查

| ID | 模式 | 输入或注入点 | 预期 | 实际 | 证据 | 结论 |
|---|---|---|---|---|---|---|
| T01 | baseline | solar，120 帧，首帧/末帧捕获，control-off 回放 | 基线回放与捕获通过 | `result.code=Ok`，首捕获 `40D25D93…`（2,764,816 B）；control-off 回放 Ok（Release/Debug 同） | `lead-m10-accept-{release,debug}/<cfg>/single/baseline/T01/manifest.json` | 通过 |
| T02 | trace | solar，`--frame-trace=cpu`，120 帧，首/尾捕获 | 1082 spans 导出、首尾捕获与帧尾交换、仅角标差异 | `frames=120 spans=1082`、导出行 1082；`captureDiffPixels=1305`、bbox `[8,6,84,22]`、`badgeOnly=true`、`determinism=identical-except-badge` | `…/trace/T02/manifest.json` | 通过 |
| T03 | trace | solar，`--frame-trace=gpu`，50 帧，mixed-clock | GPU 追踪与跨时钟缺失不补零 | `frames=50 spans=451 gpu=450 ready=441 missing=9 pending=0 duplicate=0`；导出行 901 | `…/trace/T03/manifest.json` | 通过 |
| T04 | time | 稳定/精确时间向量 8 子断言 | 精确时间一致 | `vectors=ok subchecks=8` | `…/time/T04/manifest.json` | 通过 |
| T05 | time | 平滑时间向量 6 子断言 | 平滑采样一致 | `vectors=ok subchecks=6` | `…/time/T05/manifest.json` | 通过 |
| T06 | time | 四组合（impact/escape × exact/smooth），2600 行 | 事件与同 u 锚点一致 | 四组 `rows=2600 emitTick=55 durationTicks=734 retireTick=849`；`comparisons: impact=Ok;escape=Ok` | `…/time/T06/manifest.json` | 通过 |
| T07 | scene | 代理冻结 6 子断言 | 只读包冻结 | `subchecks=6 stats=freeze legacy=zero` | `…/scene/T07/manifest.json` | 通过 |
| T08 | scene | 增量替换 14 子断言 | 版本与增量一致 | `subchecks=14 stats=delta legacy=zero` | `…/scene/T08/manifest.json` | 通过 |
| T09 | scene | 空闲/代次 9 子断言 | 无泄漏、代次正确 | `subchecks=9 stats=idle legacy=zero` | `…/scene/T09/manifest.json` | 通过 |
| T10 | view | 多视角候选/发光视角 22 子断言 | 视图互不污染 | `subchecks=22 stats=prepare legacy=zero` | `…/view/T10/manifest.json` | 通过 |
| T11 | view | 实例准备 24 子断言 | 实例与排序一致 | `subchecks=24 stats=instances legacy=zero` | `…/view/T11/manifest.json` | 通过 |
| T12 | rhi | 纯 CPU 命令校验 22 子断言 | 校验拒绝无效命令 | `subchecks=22` | `…/rhi/T12/manifest.json` | 通过 |
| T13 | rhi | 资源代际 10 子断言 | 延迟回收与限额正确 | `subchecks=10` | `…/rhi/T13/manifest.json` | 通过 |
| T14 | rhi | GL 所有者闸门 19 子断言 | 非 owner 线程在 GL 前拒绝 | `subchecks=19`；`owner-gate bound=1,rejected=1,fn=glGenTextures,sentinel=1,wrongOnOwner=0` | `…/rhi/T14/manifest.json` | 通过 |
| T15 | queue | 两槽/许可/停止/控制/异常 6 子断言 | 容量与停止语义正确 | `FrameQueueStats case=T15 subchecks=6 passed=6 failed=0` | `…/queue/T15/manifest.json` | 通过 |
| T16 | queue | 定价有序/票据缺口，种子 1337/2468 各 10000 票据 | 顺序与缺口处理正确 | `subchecks=2 passed=2`；`order=41,42,44,42Behind41=hidden,drainTimeout=ok,drainInvalid=4` | `…/queue/T16/manifest.json` | 通过 |
| T17 | runtime | lifecycle 7 子断言 × 20 轮；single 与 threaded | 两种执行下启停/失败/关闭正确 | single 与 threaded 均 `subchecks=7 passed=7 failed=0 iterations=20`；threaded 标签 `T17/threaded=Ok` | `…/single/runtime/T17/`、`…/threaded/runtime/T17/` | 通过（both） |
| T18 | editor | pick 7 子断言；single 与 threaded | 手势票据/冻结候选/旧代拒绝正确 | 均 `subchecks=7 passed=7 failed=0 scenarios=7` | `…/{single,threaded}/editor/T18/` | 通过（both） |
| T19 | editor | reload 7 子断言 × 20 轮；single 与 threaded | 事务/旧代/回滚正确 | 均 `subchecks=7 passed=7 failed=0 scenarios=20` | `…/{single,threaded}/editor/T19/` | 通过（both） |
| T20 | editor | preview 8 子断言 × 20 轮；single 与 threaded | 预览代次/F5/撤销重做/时钟冻结正确 | 均 `subchecks=8 passed=8 failed=0 scenarios=20` | `…/{single,threaded}/editor/T20/` | 通过（both） |
| T21 | runtime | resize 4 子断言 × 100 轮；single 与 threaded | 尺寸/挂起/丢失/捕获链正确 | 均 `subchecks=4 passed=4 failed=0 rounds=100`；`captures=23`（single）/`16`（threaded） | `…/{single,threaded}/runtime/T21/` | 通过（both） |
| T22 | ui | UI 冻结/字体/裁剪/错线程/捕获 30 子断言（single 语义） | 深拷贝与所有者绘制正确 | `FrameUiStats case=T22 subchecks=30 passed=30 failed=0 draws=13 captures=14` | `…/single/ui/T22/manifest.json` | 通过 |
| T23 | perf / paired | 三类负载 × A/B、B/C 各 6 轮交错 + 10 分钟耐久 + 暂停注入 | 配对表、最慢帧、重叠证据、性能门 | **未运行**：无 A/B、B/C 真实配对，无耐久采集，无稳态重叠证据（生产主循环仍 single） | — | **未测** |
| T24 | integration / regression | 自动 write-fail 子例（不可写/中断/取消/仅捕获）；人工清单 | write-fail 4 子断言；人工体验记录与签收 | 自动：`FrameCaptureStats case=T24 subchecks=4 passed=4 failed=0`（Release 与 Debug 各一轮）；人工：**未执行、未签收** | `audit\run\frame\lead-m10-t24-{release,debug}\…\ui\T24\manifest.json`；`audit\run\m10\verify_t24_{release,debug}.log` | 自动部分通过；人工**未签收** |

**执行集合与差集**：期望 ID 为 T01–T24（24 组）。实际自动执行 T01–T22（含 T17/T18/T19/T20/T21 的 single+threaded 各一）与 T24/write-fail 子例，共 Release 32 个 manifest + T24 1 个 + Debug 32 个 + T24 1 个，全部 `result.code=Ok`。**差集**：T23 未运行；T24 人工项未执行（自动 write-fail 子例不计主项通过）。06 二审子例：T24/write-fail 通过（两配置）；T23/queued-input 等 T23 相关子例未执行；T22 为 single 语义（无 threaded 变体）；T17/T18/T19/T20/T21 在 both 下双执行均有真实设备。旧路径回归：PBR/Scene/VFX/Golden × Release/Debug 8 步全 exit 0（`audit\run\m10\regression_summary.txt`）；`-EvidenceOnly` 双配置通过。

**异常轮次**：首轮 8 步回归中的 4 个 Debug 步骤与 Debug 重建并发执行、1 s 内 exit=1（`x64\Debug\text2.exe` 正被 MSBuild 重写/锁定，M10-1）；重建完成后重跑 8 步全 exit 0；原失败日志与重跑日志均保留（`audit\run\m10\m10-*.log`、`run_regressions.log`、`run_regressions2.log`）。

## 性能与退役

| 负载与轮次 | 顺序 | P50/P95/P99 ms | 回调到交换 / 采样到交换 P95 | GPU 来源帧 | 峰值槽/页/字节 | 终态差额 | 显示证据 |
|---|---|---|---|---|---|---|---|
| 未运行（T23 全部负载与轮次） | — | 未测 | 未测 | 未测 | 未测（真实 A/B/C 采集未做） | 未测 | 未测 |

记录所有 6 轮配对差和中央值、等待最长的三帧、未完成 GPU 查询、重叠区间及十分钟耐久结论：**全部未测**——生产主循环仍 `single`，`--render-execution=threaded` 仅验证 harness 可用；无 A/B、B/C 真实配对采集，无 10 分钟耐久，无真实时间交互时钟测试，无真实稳态重叠证据。验证 harness 自身的资源计数：T17/T21 观测 `dBlocksReleased=20`、`captures=23/16`、`targetAllocs=516`、`allocFailures=1`，均满足既定限额与复位断言（见 [M10 记录](../m10-independent-acceptance.md) §3.3）；这不是 05 的三类负载性能证据。比较器 `tools\compare_frame_runs.ps1` 的 61 用例/121 checks 合成负样本验证通过，但全部是合成 bundle，**不构成 T23 证据**。**未用平均值或其它负载抵消失败，未放宽任何门槛；指标未覆盖 → 不晋级、保持 single 默认。**

## 签收与回退

- 自动正确性　**通过（自动项）**：T01–T22 全量 `-Execution both`（Release `lead-m10-accept-release`、Debug `lead-m10-accept-debug`，各 32 个 manifest 全 Ok）；T24/write-fail 自动子例双配置通过；8 步旧路径回归与 EvidenceOnly 双配置通过。**T23 未测、T24 人工未签收，因此整体正确性门不能判为完全通过**。
- 人工操作、镜头、画面与关闭　**未签收**（未执行同机切换、编辑器高速拖动/框选/属性切换/最小化、太阳系 9 并绕看尾部/切场/退出观察；无截图/录像时间与签收人）。
- 性能晋级　**未测 → 不晋级（NotPromoted）**；保持 `single` 默认，`threaded` 仅验证/实验路径；默认切换、合并原分支、第三线程另行决策。
- 仅同步路径、未解风险、负责人和复测条件　仅同步路径：生产 `Application`/`RuntimeFrameRunner`/`RuntimeEditorLifecycle` 主循环未切 threaded；未解风险：T23 性能与显示延迟、T24 人工体验、真实 1920×1080 采集、独立人员复验均未完成；负责人：lead（自动化部分），独立验收人待指派；复测条件：有真实 A/B/C 采集后按 [05](../docs/05-issues.md) 与 06 重跑 T23/T24 并填写本报告。
- 经验证的回退提交、命令和结果　详见 [回退演练记录](../m10-rollback.md)：`7c53f42` 独立 worktree 重建 Release（exit 0，exe `54A0AA38…`）→ single 子集 T01/T15/T16/T17/T21 全 Ok、T17 threaded 7/7 Ok；worktree 已清理。回退命令：`git worktree add --detach <dir> 7c53f42`（复制 `audit\build_locked.ps1` 后 `-Project <wt>\text2.vcxproj` 构建）或主工作树 `git checkout 7c53f42` 后重建；不传 `--render-execution=threaded` 即默认 single。

## 复现命令

```powershell
cd C:\Code\CodeOfC++\OpenGL_test\text2-refactor
powershell.exe -NoProfile -ExecutionPolicy Bypass -File audit\run\m10\rebuild.ps1 -Configuration Release
powershell.exe -NoProfile -ExecutionPolicy Bypass -File audit\run\m10\rebuild.ps1 -Configuration Debug
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\verify_frame_pipeline.ps1 -Configuration Release -SkipBuild -Execution both -Modes baseline,trace,time,scene,view,rhi,queue,runtime,editor,ui -RunId lead-m10-accept-release
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\verify_frame_pipeline.ps1 -Configuration Debug -SkipBuild -Execution both -Modes baseline,trace,time,scene,view,rhi,queue,runtime,editor,ui -RunId lead-m10-accept-debug
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\verify_frame_pipeline.ps1 -Configuration Release -SkipBuild -Cases T24 -Subcases T24/write-fail -RunId lead-m10-t24-release
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\verify_frame_pipeline.ps1 -Configuration Debug -SkipBuild -Cases T24 -Subcases T24/write-fail -RunId lead-m10-t24-debug
powershell.exe -NoProfile -ExecutionPolicy Bypass -File audit\run\m10\run_regressions.ps1
```

证据位置：`audit\run\frame\lead-m10-accept-{release,debug}\`、`lead-m10-t24-{release,debug}\`、`audit\run\m10\`；详见 [M10 记录](../m10-independent-acceptance.md) §8。
