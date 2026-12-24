# M5a 记录 · RHI 命令校验与资源代际（T12/T13 纯 CPU 层）（2026-12-24）

[计划](../docs/03-plan-and-progress.md) · [验收](../docs/06-verification.md) · [决定](../docs/04-decisions.md) · [M4 记录](m4-view-preparation.md)

> **M5 尚未关闭。** 本记录只覆盖 M5 的纯 CPU 校验/代际层与 T12、T13：`renderer/rhi/Commands.*`、`renderer/rhi/ResourceRegistry.*`、`RuntimeRhiVerification.*`、`rhi_evidence.psm1` 与 `-Modes rhi`。T14（真实所有者/错线程）、真实所有者串行回放、GL 分批迁移（`GlExecutor` 与设备路径）与 M5 总提交 `feat(rhi): 校验命令并集中 OpenGL 资源寿命` 仍待做；M5 行在 03 表保持“进行中”。

## 运行身份

- 开发线 `codex/multithread-render`；前一通过提交为 M4 提交 `refactor(render): 按视角准备实例与绘制数据`（见 [03 进度表](../docs/03-plan-and-progress.md) 的 M4 行与 git log）。M5a 提交 `feat(rhi): 校验命令与资源代际（T12/T13）`（提交号见 git log；本记录随该提交入库）。
- 构建：MSBuild v143（MSVC 1938），Debug/Release x64，`text2.vcxproj`。M5a 功能验证轮（M4 提交前的完整工作树）二进制 SHA-256：Release `CEFD486F6B5FD547A4E64292FA5AD837D0EA1BA0842A604CAF194356C3ADC0C6`，Debug `CAF31195801794122116055065CC454352141E78937D4C9049944DD147F55F7E`。M4 提交（`4d72b0e`）后从 `audit/run/m5a/full/` 恢复完整共享文件并重建（`audit/run/m5a/build_m5a_final_release2.log`、`build_m5a_final_debug2.log`）的提交前最终二进制：Release `19F334CDD366DFEEB7F40E99FBF90B5AA624CEED07F1B1303F8180DBE1454875`、Debug `9511FE9D14AA4FF5E5D054EAB749809671D2559C54F858A88FD0BEBDEC83D029`（`lead-m5-final-release` 各 manifest 的 `executableHash` 即 Release 值）。
- 证据目录（`audit/run/frame/`）：`lead-m5a-rhi-release2/`（Release，T12/T13，`CEFD…`）、`lead-m5a-rhi-debug/`（Debug，T12/T13，`CAF3…`）、`lead-m5-full-release2/`（Release，干净全量轮 T01–T13，`CEFD…`）、`lead-m5a-commit-rhi-release2/`（Release，重建二进制 T12/T13，`19F3…`）、`lead-m5a-commit-rhi-debug2/`（Debug，重建二进制 T12/T13，`9511…`）、`lead-m5-final-release/`（Release，提交前最终重建二进制全量轮 T01–T13，`19F3…`，T12/T13 位于 `<RunId>/Release/single/rhi/<T12|T13>/`）。每个 case 独立进程，产物为 `{stdout.log,stderr.log,manifest.json}`。作废轮：`lead-m5a-rhi-release`（T13 失败）、`lead-m5a-commit-rhi-release`（恢复源码后 mtime 早于 `.obj`，MSBuild 增量未重编，实际运行的是 M4 二进制）、`lead-m5-full-release`（T02 偶发），不计入通过证据。
- 单测与工具日志：`audit/run/m5a/test_rhi_commands_rerun.log`（`RHI commands test: checks=840 passed=yes`、`test_rhi_commands exit=0 passed=yes`）、`audit/run/m5a/verify_rhi_release2.log`、`audit/run/m5a/verify_rhi_debug.log`、`audit/run/m5a/verify_full_release2.log`、`audit/run/m5a/verify_rhi_commit_release2.log`、`audit/run/m5a/verify_rhi_commit_debug2.log`、`audit/run/m5a/verify_full_final_release.log`、`audit/run/m5a/evidence_only_final.log`。开发期独立核对：`audit/run/m5a/rhi_harness.cpp/.exe`（g++ 直调 `runFrameRhiVerification`，`rhi_harness_T12.log`、`rhi_harness_T13.log`）与 `audit/run/m5a/e41_syntax.log`，均不作为交付证据。

## 修改范围

- 命令契约与校验：新增 `renderer/rhi/Commands.h`（478 行；命令表/Pass/附件/绘制/上传/解析/合成/捕获/呈现/UI 等命令类型与 `validate` 声明）、`renderer/rhi/Commands.cpp`（1225 行；纯 CPU 校验：未初始化读、待定版本、附件冲突/不匹配、过期句柄/版本、越界上传、切片、上传状态、索引/实例溢出、绘制绑定、Pass 规则/头、顶层规则、捕获源、Present 末位、缺深度跳过、UI 状态恢复、非法表零副作用、尾部无部分执行）。
- 资源代际：新增 `renderer/rhi/ResourceRegistry.h`（545 行）、`renderer/rhi/ResourceRegistry.cpp`（704 行；资源槽、代际/版本、上传页 3 页、页容量 16 MiB、租约、延迟退役、重复回收、代际增长、旧资源不复用、退役队列满不占新槽、`RegistryView` 共享快照）。
- 验证：新增 `application/RuntimeRhiVerification.h`（32 行；`bool runFrameRhiVerification(const std::string& rhiCase, const std::string& runId)`）与 `.cpp`（2014 行；T12 `invalid` 22 子断言、T13 `retire` 10 子断言；输出 `FrameRhiSubcheck`/`FrameCheck`；`"invalid"`→T12、`"retire"`→T13）。
- 驱动与工具：`application/RuntimeFramePipelineVerification.h/.cpp` 增加 `rhiCase`/`--frame-rhi-case=`/`rhi` 模式；`application/RuntimeApplicationEntry.cpp` 在窗口/GL 前分发 rhi 模式（T12→`invalid`、T13→`retire`）；新增 `tools/rhi_evidence.psm1`（264 行；`Read-FrameRhiLog`/`Get-FrameRhiRequiredSubchecks`/`Test-FrameRhiSubchecks`/`Test-FrameRhiCheck`/`Test-FrameRhiCase`）、`tools/test_rhi_evidence.ps1`（154 行自测）；`tools/verify_frame_pipeline.ps1` 增加 `-Modes rhi`/`-Cases T12,T13`（`Invoke-RhiCase`、`-EvidenceOnly` 自测、`-Fixture`/`-BeltShadows`/`-Execution` 校验）；新增纯 CPU 单测 `tools/test_rhi_commands.cpp`（2603 行）+ `tools/test_rhi_commands.ps1`（126 行；840 checks）。
- 项目文件：`text2.vcxproj`、`text2.vcxproj.filters` 登记 `renderer\rhi\Commands.cpp`、`renderer\rhi\ResourceRegistry.cpp`、`renderer\rhi\Commands.h`、`renderer\rhi\ResourceRegistry.h`、`application\RuntimeRhiVerification.cpp/.h`。工作副本出现未跟踪 `project.ini`（运行产物，不入提交）。

## 关联 T 号

- T12 rhi / invalid：`--verify-frame-pipeline=rhi --frame-rhi-case=T12`（内部 case `rhi/invalid`）。22 子断言：合法表 21 条命令/2 Pass/2 绘制/1 跳过/1 实例化/1 上传(64B)/1 解析/1 合成/2 UI/1 捕获/1 呈现/1 常量（`valid-table`：`ok=1,commands=21,passes=2,draws=2,skipped=1,instanced=1,uploads=1,uploadBytes=64,resolves=1,composites=1,ui=2,captures=1,presents=1,constants=1,skips=1,pure=1,deterministic=1`）；合法 beginSubmission（`sequence=1,page=0,completion=1,uploadBytes=64,leases=11,pagesInUse=1,complete=1,repeat=1,released=1,reclaimed=0`）；未初始化读、待定版本、附件冲突、附件不匹配、过期句柄、越界上传、上传切片、上传状态、索引溢出、实例溢出、绘制绑定、Pass 规则、Pass 头、顶层规则、捕获源、缺深度跳过、Present 末位、UI 状态恢复、非法表零副作用、尾部无部分执行。
- T13 rhi / retire：`--frame-rhi-case=T13`（内部 case `rhi/retire`）。10 子断言：`upload-pages-busy`（3 页全忙、第 4 页 PageBusy、状态不变、pending=1）、`upload-page-reuse`（freed=1, reusedPage=0, completion=4, staleAbortIgnored=1, aborted=1, released=3, completed=4, leasesReleased=4）、`upload-page-capacity`（16 MiB 精确、超 1 字节 PageCapacityExceeded、状态不变）、`upload-page-overflow`（fullPlusOne/fullAndOne/huge/overflowSum/overflowSum2→PageCapacityExceeded；offsetOverflow→UploadOutOfBounds；zeroBytes/empty→InvalidArgument）、`uploading-version-blocked`（uploading=1、新版本/使用/上传均 VersionUploadInFlight、abort=1、retryPage=1、retryCompletion=2、final=1）、`retire-delayed`（marked=1, polls=1, blocked=1, reclaimed=1, reclaimedTotal=1, leasesReleased=6, reusedSlot=1, freshCompletion=2）、`retire-double-reclaim`（immediate=1, duplicate=1, reclaimedOnce=1, reclaimedTotal=2, leaseErrors=1, clock=1）、`generation-growth`（slot=6, gen1=1, gen2=2, gen3=3, oldRejected=1, newAccepted=1, generations=1）、`old-resource-not-used`（blocked=1, leasesAcquired=6, reusedSlot=1, oldStale=1, freshCompletion=2）、`retire-full`（started=1, marked=1, noReuse=1, blocked=1, page1=1, page2=1, stillBlocked=1, reclaimed=1, reclaimedTotal=1, reused=1, reusedCompletion=4, never=6, stuck=1, stuckReclaimed=1）。
- 单测：`tools/test_rhi_commands.ps1`（840 checks）、`tools/test_rhi_evidence.ps1`（自测）。

## 失败记录

- **e41-impl 连续 PI_AI_ERROR**：task-58（`RuntimeRhiVerification.*` + `rhi_evidence`/自测）由 e41-impl 承担，其三次尝试均以 `PI_AI_ERROR` 结束；`RuntimeRhiVerification.h/.cpp` 已落盘，`tools/rhi_evidence.psm1` 与 `tools/test_rhi_evidence.ps1` 由集成人接手完成。
- **save-p1 连续 PI_AI_ERROR**：task-57（`renderer/rhi/*` + `test_rhi_commands`）由 save-p1 承担，其两次尝试以 `PI_AI_ERROR` 结束；`Commands.*`/`ResourceRegistry.*`/`test_rhi_commands.*` 已落盘，集成人复核单测 840 checks 通过并收口任务。
- **链接失败（已修复）**：首次 Release 构建 `RuntimeRhiVerification.obj` 报 20 个 `LNK2001` 未解析符号（`GL_RHI` 校验/注册表/提交函数）——`renderer\rhi\Commands.cpp`、`ResourceRegistry.cpp` 未登记进 `text2.vcxproj`；登记后构建通过。
- **T13 在 MSVC Release 失败（已修复，见 05 M5-1）**：`lead-m5a-rhi-release` 首轮 T12=Ok、T13 失败 5 子断言（`upload-pages-busy`、`upload-page-reuse`、`upload-page-capacity`、`uploading-version-blocked`、`retire-full`），而同一 `runFrameRhiVerification("retire")` 在 g++ harness 中 10 项全 yes。根因：`ResourceRegistry::view()` 按值返回 `RegistryView`（内部 `std::vector<ResourceInfo> resources`），T13 多处写 `b.registry.view().findVersion(...)`/`find(...)`，对临时对象调用后返回的 `VersionInfo*`/`ResourceInfo*` 在整条表达式结束时悬垂（UB）；g++ 侥幸通过，MSVC Release 内存被重用后暴露。修复：`RegistryView::resources` 改为 `std::shared_ptr<const std::vector<ResourceInfo>>`，`ResourceRegistry` 缓存共享快照（`viewStorage_`/`viewDigest_`/`viewValid_`，状态摘要变化时重建），使 `find()`/`findVersion()` 返回的指针在注册表下一次变更前保持有效，不再依赖临时 `RegistryView` 的生命周期。重建后 `lead-m5a-rhi-release2` T12=Ok;T13=Ok（22/10 子断言全 yes），Debug `lead-m5a-rhi-debug` 同样 T12=Ok;T13=Ok。提交前重建二进制复核 `lead-m5a-commit-rhi-release2`/`lead-m5a-commit-rhi-debug2` 与全量轮 `lead-m5-final-release` 均 `T12=Ok;T13=Ok`。
- **T02 偶发截图差异（未改阈值，保留记录）**：`lead-m5-full-release` 全量轮 T02 `TraceOffMismatch`——trace-on 哈希 `FBDBD817…` 与 M1 基线一致、回放哈希一致，仅 control（关追踪）捕获与 M1 基线差 2,568 px（bbox 8,6–1267,710，outside-badge=1263），差异集中在 inspector 面板底边 3 行（708–710）的蓝色渐变（正常为灰 `(62,62,71)`/黑）；该轮与 Debug 构建、单测并发负载重叠。单独复跑 `lead-m5-t02-rerun` 与干净全量轮 `lead-m5-full-release2` 均 Ok（`captureDiffPixels=1305`、`captureDiffBBox=[8,6,84,22]`、`captureBadgeOnly=true`、`determinism=identical-except-badge`）。判定为既有的 UI 面板边缘偶发差异，与 M4/M5a 改动无关；未放宽判据，待 M6 UI 冻结时根治。
- **中间轮**：`lead-m5a-rhi-release`（T13 失败）、`lead-m5a-commit-rhi-release`（恢复源码后增量构建未重编，见 05 M5-5）、`lead-m5-full-release`（T02 偶发）不计入通过证据；以 `lead-m5a-rhi-release2`、`lead-m5a-rhi-debug`、`lead-m5-full-release2` 与提交前重建复核 `lead-m5a-commit-rhi-release2`、`lead-m5a-commit-rhi-debug2`、`lead-m5-final-release` 为准。

## 成功记录

- **单元测试（纯 CPU）**：
  - `tools/test_rhi_commands.ps1` → `RHI commands test: checks=840 passed=yes`；`test_rhi_commands exit=0 passed=yes`（`audit/run/m5a/test_rhi_commands_rerun.log`）。
  - `tools/test_rhi_evidence.ps1` → `rhi evidence self-test passed=yes`（exit 0；覆盖缺/失败/重复/错 id 子断言、缺/重复/失败/错 case/错 id/错 execution 的 `FrameCheck`、非零退出/非空 stderr/stale/缺失日志、错 run/错 execution run/缺 FrameRun/缺或重复 FrameConfig、GL 错误/意外行/畸形行、observed 含空格保留、未知 case、T12=22/T13=10 数量）。
- **T12（`lead-m5a-rhi-release2` Release、`lead-m5a-rhi-debug` Debug、`lead-m5-full-release2` 与 `lead-m5-final-release` Release 复核、`lead-m5a-commit-rhi-release2`/`lead-m5a-commit-rhi-debug2` 重建复核）**：通过，`Frame verification Ok - T12/rhi/invalid execution=single subchecks=22`，exit 0、stderr 0 字节、manifest `subcheckCount=22`。22 子项全 yes（关键 observed 见上；非法表均 `pure=1,state=1`，`begin=<Code>@<index>` 定位首条非法命令；`missing-depth-skip`：`noDepth[ok=1,draws=0,skipped=1,reason=NoSceneDepth];zeroInstance[ok=1,draws=0,skipped=1,reason=ZeroInstances]`；`ui-state-restore`：`twoViews[ok=1,ui=2,captures=1,presents=1];noPassView[ok=1,ui=2]`；`invalid-zero-side-effects`：`prefix[code=DrawInvalidIndexRange,index=6,...];unknown[code=StaleHandle,index=1,...]`；`invalid-tail-no-partial`：`tail[code=DrawInvalidIndexRange,index=5,...]`）。
- **T13（同上）**：通过，`Frame verification Ok - T13/rhi/retire execution=single subchecks=10`，exit 0、stderr 0 字节、manifest `subcheckCount=10`。10 子项全 yes（observed 见上）。
- **驱动**：`tools\verify_frame_pipeline.ps1 -Configuration Release -SkipBuild -Modes rhi -RunId lead-m5a-rhi-release2` → `Frame verification Ok - T12=Ok;T13=Ok`，exit 0；Debug 同命令 `lead-m5a-rhi-debug` → `T12=Ok;T13=Ok`，exit 0。
- **提交轮重建复核**：Release `-Modes rhi -RunId lead-m5a-commit-rhi-release2` → `T12=Ok;T13=Ok`（exit 0，`19F3…`）；Debug `lead-m5a-commit-rhi-debug2` → `T12=Ok;T13=Ok`（exit 0，`9511…`）。
- **提交前最终重建二进制全量 Release 轮（`19F3…`）**：`tools\verify_frame_pipeline.ps1 -Configuration Release -Modes 'baseline,trace,time,scene,view,rhi' -RunId lead-m5-final-release -SkipBuild` → `Frame verification Ok - T01=Ok;T02=Ok;T03=Ok;T04=Ok;T05=Ok;T06=Ok;T07=Ok;T08=Ok;T09=Ok;T10=Ok;T11=Ok;T12=Ok;T13=Ok`，exit 0（`audit/run/m5a/verify_full_final_release.log`）；T02 `captureHash=FBDBD817…`、`captureDiffPixels=1305`、`captureDiffBBox=[8,6,84,22]`、`captureBadgeOnly=true`、`determinism=identical-except-badge`；T12 22、T13 10 子断言全 yes。该轮在 M4 提交后还原完整共享文件、重建并复跑，作为 M5a 提交前最终证据。
- **干净全量 Release 轮（M5a 功能验证轮二进制 `CEFD…`）**：`tools\verify_frame_pipeline.ps1 -Configuration Release -Modes 'baseline,trace,time,scene,view,rhi' -RunId lead-m5-full-release2 -SkipBuild` → `Frame verification Ok - T01=Ok;T02=Ok;T03=Ok;T04=Ok;T05=Ok;T06=Ok;T07=Ok;T08=Ok;T09=Ok;T10=Ok;T11=Ok;T12=Ok;T13=Ok`，exit 0（`audit/run/m5a/verify_full_release2.log`）；T02 `captureHash=FBDBD817…`、`captureDiffPixels=1305`、`captureDiffBBox=[8,6,84,22]`、`captureBadgeOnly=true`、`determinism=identical-except-badge`；T10 22 子断言、T11 24 子断言、T12 22 子断言、T13 10 子断言、T07 6、T08 14、T09 9 全 yes。
- **证据自测**：`-EvidenceOnly` 通过（view 45 项 + rhi 自测；`audit/run/m5a/verify_rhi_release2.log`、`evidence_only_final.log` 等）。

## 与计划的差异和决定（详见 [04 D11](../docs/04-decisions.md)）

- **M5 分两步交付**：先落纯 CPU 校验/代际层与 T12/T13（本记录 M5a），再做 T14、真实所有者串行回放、GL 分批迁移与 M5 总提交。M5 行在 03 表保持“进行中”，不因 T12/T13 通过而关闭。
- **T12/T13 为纯 CPU 验证**：`--verify-frame-pipeline=rhi` 在窗口/GL 前分发，无 GL 上下文、无截图；`FrameRun`/`FrameConfig` 由 `RuntimeFramePipelineVerification::begin` 统一输出（`backend=OpenGL contextOwner=main fixture=solar` 为验证配置字段，不表示创建了 GL 上下文）。`rhi_evidence.psm1` 不要求 Stats/Legacy 行（RHI 输出只有 `FrameRhiSubcheck` 与 `FrameCheck`）。
- **资源代际口径**：3 页上传页、每页 16 MiB；`RegistryView` 为共享快照（指针在注册表下一次变更前有效）；`retire-full` 覆盖“退役队列已满、第三上传页仍忙、最后引用在 GT 回收”时退役通知不占新队列槽（`noReuse=1,blocked=1,reclaimed=1,reused=1,never=6,stuck=1,stuckReclaimed=1`）。
- **T02 偶发差异**：未改阈值或遮罩，按 06 的“保留像素数、包围框、归因”要求记录，并复跑确认（见上）。

## 复现

```
tools\verify_frame_pipeline.ps1 -Configuration Release -SkipBuild -Modes rhi -RunId <RunId>-rhi
tools\verify_frame_pipeline.ps1 -Configuration Debug -SkipBuild -Modes rhi -RunId <RunId>-rhi
tools\verify_frame_pipeline.ps1 -Configuration Release -SkipBuild -Cases T12,T13 -RunId <RunId>-rhi
tools\test_rhi_commands.ps1
tools\test_rhi_evidence.ps1
```

单 run 直接入口（在 `audit\run` 下）：`..\..\x64\Release\text2.exe --verify-frame-pipeline=rhi --frame-rhi-case=T12 --frame-run-id=<id> --render-execution=single --frame-trace=off --project=.`。`-Modes rhi` 的 runId 由驱动拼装成 `<RunId>/<Config>/single/rhi/<Txx>` 目录。

## 未测项与限制

- **T14 未做**：错线程调用在进入 GL 前拒绝、真实所有者正确路径、查询/截图/清屏/字体覆盖均未验证；`GlExecutor` 未落盘。
- **真实所有者串行回放、GL 分批迁移、PBR/Golden 回归**未做；当前 `renderer/rhi/*` 为纯 CPU 模块，未接入真实渲染循环（默认渲染仍为旧路径）。
- T12/T13 无 GL 上下文、无截图；不构成性能或帧率结论。
- T15–T24 未做。
- 固定图像基线未涉及（T02 的既有偶发差异见失败记录）。
