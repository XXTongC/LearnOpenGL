# 05　风险、资源上限与晋级条件

[项目设计书](../README.md) · [验收](06-verification.md) · [现有版本预检](../acceptance/README.md)

## 失效模式

| 编号 | 触发方式与可见症状 | 阻断、处置与验证 |
|---|---|---|
| I01 | 帧内修改引用对象，上一帧出现下一帧位置 | 包内值与只读深层数据，冻结后覆写原对象并销毁，T07、T08 |
| I02 | 合并丢增量或对象 ID 复用，错误几何复活 | generation、序号、整批验证和全量恢复，T08 |
| I03 | 相机裁掉离屏投影者，双视图互相污染 | 独立的光照视角候选和输出缓冲，T09–T11 |
| I04 | 未绑定 Context 上析构，上传覆盖上一帧 | 设备线程断言、版本租约和 GPU 完成标记，T12–T14 |
| I05 | 满队列关机、相互等待、控制消息被普通帧阻塞 | 独立控制路径、回执占原槽、停止唤醒，T15–T17 |
| I06 | 交换返回被误作屏幕已显示，旧投影参与编辑 | 保留来源和票据，过期拒绝，T03、T18 |
| I07 | 异步预备的候选覆盖更新的文档 | 复核 session stamp、投影和代次，T19、T20 |
| I08 | 最小化创建零尺寸 FBO，DPI 变化后拾取错位 | 尺寸确认、挂起、取消手势、重置时钟，T21 |
| I09 | ImGui 下一帧覆盖前一帧指针或字体纹理 | 深拷贝和版本租约，后台禁止访问 UI 上下文，T22 |
| I10 | 性能报告误归因或自动测试跑错模式 | 检查 effective、来源帧、交换、等待和 GPU 采集状态，T01–T03、T23 |
| I11 | 平滑化改变旧存档或终点事件 | exact 默认，模拟和表现分开，T04–T06、T20 |
| I12 | 高 FPS 掩盖交互延迟和 P99 退化 | 交错试验、交互轨迹、独立显示观测，T23、T24 |

## 起始限额

以下值是本项目选择的首轮门槛，M0 以基线高水位复核。需改时写清样本和理由再改预算，不通过时不能就地放宽。

| 项 | 初值 | 达限策略 |
|---|---|---|
| CPU 槽 | single 1、threaded 2，每槽动态包 16 MiB | 按实际 capacity 计，含所有新增帧内分配，冻结的共享静态资产另计。提前检查，拒绝整帧并保留脏范围 |
| 流式上传 | 3 页，每页 16 MiB | 单帧同页，先校验总大小。三页均忙时有限等待并记录 PageWait。超大静态资产另走分批预备 |
| 验证截图 | 同时最多一份，32 MiB，RGB8 | 尺寸乘法先查溢出。读回前预留，写完或失败后归还。只限验证检查点，禁用时零占用 |
| 拾取记录 | 最多 4 份 | 索引按提交共享，旧手势结束释放。超限取消旧手势并报告 |
| 控制队列 | 32 条，候选场景最多 1 份 | 同类待处理尺寸合并。可靠命令未接受返回 Busy，停止标记与错误不占队列 |
| 诊断 | 最近 512 帧，延后查询至多 8 组 | 先导出再覆写，缺样计数。禁止查询阻塞业务，验证缺必测数据失败 |
| 等待 | GT 单次最多 2 ms 后检查事件，自动测试无进展 5 s 告警，30 s 超时 | 时间按单调时钟，驱动挂起由外部测试进程报错，不能释放仍在使用的上下文 |

帧包与流式页两类满配共 80 MiB，分属 CPU/设备分配，按需分配。此数不覆盖验证截图、既有纹理、静态资产、驱动副本、候选世界、诊断和拾取历史。分别统计 used、capacity、peak、retiring。每次换景完成和排空后活跃计数应回到同场景稳态。溢出、资源预备失败保持旧场景，无部分提交。控制端与渲染端都要报告峰值。

## 性能试验及结论

1. 机器、驱动、电源、构建、窗口、VSync、刷新率、渲染分辨率、缩放、图形配置、输入脚本和种子固定。记录实际值，未知写 unknown。主测试 Release x64、1920×1080，另保留 1280×720 对照。Debug 用于诊断。
2. A0 是未修改的 389ee34，只作既有回归和可重复的外部观测。A 是 M0 为旧同步路径接入同一回放夹具、且未改动帧顺序和算法的冻结提交，B 为候选 single，C 为同一候选 threaded。先确认 A0/A 在共有夹具的输出和统计等价，再测 A/B 和 B/C。A 使用原有场景对象构造等价负载，不得依赖代理、线程或新增诊断开关。A/B 只比较共同的外部观测或相同驱动计时。新功能没有旧实现时只做 B/C 对照并注明原因。每对 6 轮，奇数轮前者先，偶数轮反序。每次新进程，预热 120 帧、测量 600 帧，单独做 10 分钟耐久。重测注明原因，保留原轮。按轮取最近秩 P50/P95/P99，再取 6 个配对百分比变化的中位数。基数为 0 的指标用绝对差。不得把 CPU 和 GPU 时间相加。
3. 三个负载必须分别报告。普通编辑器 128 节点及固定拖动脚本，太阳系 1200 实例开关阴影并跟随流星，通用压力场景 4096 个绘制对象其中 256 个运动加四组可见特效。每一对运行复用同一时间与输入序列。另跑真实交互时钟测试交换和输入，固定步验证不能代替真实时间。
4. 只比较相同采样模式。采集关闭的墙钟、开启 cpu 的等待分解、启用 gpu 的异步查询分轮。自动性能用禁用强制限速的条件，人工体验另测正常同步设置。记录节流与交换等待，未能确认条件则不宣称吞吐上限。
5. **正确性门**　T01–T22 与 T24 的必需自动项全部通过，T23 的运行身份、重叠、证据完整及资源上限检查通过，T24 人工记录齐备。任何死锁、错线程 GL 或错误选择都停止放行。**同步开销门**　关闭详细追踪，B 相对 A 的共同基准 P50、P95 回退不得超过 5%，超过先拆解提取、编码、上传和统计开销。
6. **性能晋级门**　先满足正确性和同步开销门。C 相对 B 在压力场景 P50 或 P95 至少改善 10%，相同指标至少 5/6 轮方向一致。所有必测场景 P95、P99 回退均不超过 5%，输入回调到首次对应交换返回 P95 增量不超过 2 ms，不能有增长的未完成队列。steady-state 重叠须有追踪证据。指标未覆盖或未达标则保持 single 默认，threaded 只作实验。即使通过也由后续独立变更决定是否改默认。
7. 完整输入到显示延迟需外部交叉测量。缺失时仅评价输入到交换返回，不承诺实际显示改善。独立 RHIT 进入条件另见 04。

## 可比较的统计口径

- 对 A、B、C 在同一个测试驱动边界记相邻有效交换返回间隔。预热最后一张只提供起点，随后 600 次返回对应 600 个样本。拒绝跳过、合并、重复、负间隔和样本不足的轮次，记录失败原因。采集关闭指关闭细分区域和 GPU 计时，基础边界计时仍保留。按测试区间总耗时计算吞吐，不平均单帧 FPS。
- 固定输入对照在 M0 固化每帧时间表、摄像机、运动曲线、种子、有效几何与可见特效数。校验实际工作量，隐藏窗口、少画一层、漏掉 UI、失去跟随的帧不能算作提速。A 的交换先于下一轮 tick，明确记录其对应的上一轮图像，检查最后一次交换。
- B/C 对每条已消费测试输入记录 callbackNs、sampledAt、frameId、swapReturnedAt。主门槛按该输入**首次实际影响**的交换返回减 callbackNs，含背压等待，单位 ms。另报 sampledAt 至交换时间及输入排队时间。若未产生画面、输入被合并或过期须单列计数并判定脚本是否符合预期。每一对需有相同数量的可匹配动作。不得用轮询前的时间冒充物理输入时刻。
- 回退率为 100 × (新值 − 旧值) / 旧值，改善率取负。输入 P95 增量是逐对相减再取 6 个差值的中位数。任一必测条件不具备时记录未测，不用平均值抵消其他负载失败。

## 本轮问题记录（M2）

| 编号 | 现象 | 根因 | 处理与复核 |
|---|---|---|---|
| M2-1 | T05 `time/samples` 失败：`advanceTo(16/17/24/25/26)` 缺 source sample；`-Modes time` 整轮非零 | `RuntimeFrameTimeVerification.cpp` 的 `TestEjectionProvider.sourcesAt` 只在 `tick <= kEmitThrough(8)` 发样本；`EffectWorld` 要求 live 非 draining slot 每步有样本；`onAfterStep` 在 tick 9 请求 Drain stop，stop 当步仍需样本（与 `VfxSolarHost.cpp` 的 `tick <= endTick()`、`RuntimeVfxCoreCases.cpp` 的约定一致） | 删除 `kEmitThrough`，`sourcesAt` 改为 `tick <= kStopTick`（保留 `kStopTick = 9`）；`f56-t05-fix1` 单跑 T05 4.1 s 通过（6 子项 yes）；`f56-time-3`、`lead-m2-time-release` 全套 T04–T06 通过 |
| M2-2 | T06 四组合与 compare 全部 Ok，但 time 进程退出码为 1 | `RuntimeVerificationFrameCaptureLifecycle.cpp` 的 captureFrame 对 fixture=solar 无条件调用 `RuntimeSolarSystemVerification::reportBaselineFrame()`；time 模式未开 baseline replay，F5 重建后 sourceIds 不匹配，`markFailed` 使进程失败 | 该报告仅在 `config.framePipelineBaseline && !config.framePipelineTime` 时执行；复核 `f56-time-3`、`lead-m2-time-release` 全套 exit 0、stderr 0 字节 |

## 本轮问题记录（M3）

| 编号 | 现象 | 根因 | 处理与复核 |
|---|---|---|---|
| M3-1 | 集成探针 g++ 编译 `engine/frame/FramePacket.h` 失败并报摘要包装缺失 | 头文件初稿的 64 位摘要移位未先转成无符号宽整型，且缺少 `packetDigestSceneInto(h, delta)` 包装 | 移位前显式强转（与 `packetDigest*` 其余函数一致）并补 `packetDigestSceneInto`；探针 v3 `M3 PROBE: ALL OK`；T07 `frozen-old-summary` digest `8a61316a60f81b13` 与 T09 digest `efdd567ec0057dd1` 在实现者单测与验证器中一致 |
| M3-2 | 早期 scene 调试轮 `audit/run/frame/m3-scene-debug-1` 未通过 | 开发中间状态（验证器与证据模块尚在落盘） | 以 `m3-scene-debug-final` / `m3-scene-release-final` 及集成人 `lead-m3-scene-*` 复核为准；旧轮仅留本机，不计入通过证据 |
| M3-3 | `tools/scene_evidence.psm1` 被单独 `Import-Module` 后调用 `Test-FrameSceneCase` 报缺 `Test-FrameSubchecks`；psm1 读相对路径日志时依赖调用方目录 | 模块依赖 `verify_frame_pipeline.ps1` 上下文中的公共函数；`[IO.File]::ReadAllLines` 解析相对路径基于调用方 PWSH 当前目录 | 独立复用时点源脚本或在 `audit\run` 下运行/传绝对路径；`test_scene_evidence.ps1` 自带 stub 通过 36 用例；驱动 `-Modes scene` 全套 exit 0 |

## 本轮问题记录（M4）

| 编号 | 现象 | 根因 | 处理与复核 |
|---|---|---|---|
| M4-1 | task-54（`SolarSystemScene` 拆分 + `instancedMesh.h` 上传探针）三次尝试均以 `PI_AI_ERROR` 结束、无落盘 | 子代理运行失败（非代码/环境问题） | 集成人接手完成 `scene/solar/SolarSystemScene.*`、`mesh/instancedMesh.h`、`renderer/scene/InstanceUploadProbe.h`；`--verify-instanced-mesh`、`--verify-editor-picking`、belt timing 回归通过（`audit/run/m4-task54/`：`passed=yes`、`Belt culling: visible 948 / 1200 instances`）；task-53 首次失败重派后完成，`test_view_preparation` 667 checks |
| M4-2 | 开发中间轮 `f56-m4-view-release`、`f56-m4-view-filter`、`f56-m4-view-evidence` 不计入通过证据 | 中间状态（验证器/证据模块/驱动陆续落盘） | 以 `f56-m4-view-dbg2`（Debug）、`f56-m4-view-rel2`（Release）与集成人干净全量轮 `lead-m5-full-release2` 为准，均 `T10=Ok;T11=Ok` |
| M4-3 | 仓库 `docs/multithread-render/` 缺少 M3 关闭记录（桌面工作副本已更新，仓库仍为 M2 状态） | M3 提交 `b8c6cd6` 只含代码，未同步文档 | M4 提交时把桌面工作副本同步进仓库（`acceptance/m3-scene.md` 与 03/04/05/06 的 M3 内容），并逐文件比对一致 |

## 本轮问题记录（M5a）

| 编号 | 现象 | 根因 | 处理与复核 |
|---|---|---|---|
| M5-1 | `lead-m5a-rhi-release` 首轮 T12=Ok、T13 失败 5 子断言（`upload-pages-busy`、`upload-page-reuse`、`upload-page-capacity`、`uploading-version-blocked`、`retire-full`）；同一 `runFrameRhiVerification("retire")` 在 g++ harness 10 项全 yes | `ResourceRegistry::view()` 按值返回 `RegistryView`（内部 `std::vector<ResourceInfo> resources`），T13 多处写 `b.registry.view().findVersion(...)`/`find(...)`，对临时对象调用后返回的 `VersionInfo*`/`ResourceInfo*` 在整条表达式结束时悬垂（UB）；g++ 侥幸通过，MSVC Release 内存被重用后暴露 | `RegistryView::resources` 改 `std::shared_ptr<const std::vector<ResourceInfo>>`，`ResourceRegistry` 缓存共享快照（`viewStorage_`/`viewDigest_`/`viewValid_`，状态摘要变化时重建）；重建后 `lead-m5a-rhi-release2`、`lead-m5a-rhi-debug`、`lead-m5-full-release2` 均 `T12=Ok;T13=Ok`（22/10 子断言全 yes） |
| M5-2 | 首次 Release 构建 `RuntimeRhiVerification.obj` 报 20 个 `LNK2001` 未解析符号 | `renderer\rhi\Commands.cpp`、`ResourceRegistry.cpp` 未登记进 `text2.vcxproj` | 在 `text2.vcxproj` 与 `.filters` 登记 `renderer\rhi\Commands.cpp`、`ResourceRegistry.cpp`、`Commands.h`、`ResourceRegistry.h`；重建 exit 0 |
| M5-3 | `lead-m5-full-release` 全量轮 T02 `TraceOffMismatch`：仅 control（关追踪）捕获与 M1 基线差 2,568 px（bbox 8,6–1267,710），差异集中在 inspector 面板底边 3 行（708–710）的蓝色渐变；trace-on 哈希与 M1 相同 | 既有 UI 面板边缘偶发差异，该轮与 Debug 构建、单测并发负载重叠；与 M4/M5a 改动无关 | 未改阈值/遮罩；单独复跑 `lead-m5-t02-rerun` 与干净全量轮 `lead-m5-full-release2` 均 Ok（`captureDiffPixels=1305`、`captureDiffBBox=[8,6,84,22]`、`captureBadgeOnly=true`）；保留记录待 M6 UI 冻结时根治 |
| M5-4 | 中间轮 `lead-m5a-rhi-release`（T13 失败）、`lead-m5a-commit-rhi-release`（恢复后未重编，见 M5-5）、`lead-m5-full-release`（T02 偶发）不计入通过证据 | 见 M5-1、M5-3、M5-5 | 以 `lead-m5a-rhi-release2`、`lead-m5a-rhi-debug`、`lead-m5-full-release2` 与提交前重建复核 `lead-m5a-commit-rhi-release2`、`lead-m5a-commit-rhi-debug2`、`lead-m5-final-release` 为准 |
| M5-5 | `lead-m5a-commit-rhi-release`（M4 提交后还原完整共享文件后的首轮 rhi）T12/T13 exit=2、stderr `Unsupported frame verification mode`（37 字节）、stdout 空 | M4 提交后从 `audit/run/m5a/full/` 用 `Copy-Item` 还原 6 个共享文件时保留了备份时的旧 mtime（07:45–07:52），早于 M4-only 中间产物（08:38–08:39 的 .obj/.exe），MSBuild 增量判断无需重编，实际运行的仍是 M4-only 二进制 | `(Get-Item <6 文件>).LastWriteTime = Get-Date` 后重建 Release（`build_m5a_final_release2.log`）与 Debug（`build_m5a_final_debug2.log`）；`lead-m5a-commit-rhi-release2`、`lead-m5a-commit-rhi-debug2` 与全量轮 `lead-m5-final-release` 均 `T12=Ok;T13=Ok`；该作废轮不计入通过证据 |

## 本轮问题记录（M5b）

| 编号 | 现象 | 根因 | 处理与复核 |
|---|---|---|---|
| M5-6 | T14 首轮真实 GL 实跑 16/18：`execute-replay issuedDelta=0`（应 4）、`rollback-path issuedDelta=0`（应 2） | save-p1 的 `GlExecutor::execute()` 命令循环漏累加 `stats_->commandsIssued` | save-p1 在 `GlExecutor.cpp` 循环内 switch 之后加 `++stats_->commandsIssued;`；复跑 18/18（`lead-m5b-rhi-release`/`lead-m5b-rhi-debug`/`lead-m5b-full-release` 均 T14 18 子断言全 yes） |
| M5-7 | e41-impl 多个任务（task-58 后续、task-60）以 `PI_AI_ERROR` 中断；save-p1 一次 `PI_AI_ERROR` 后恢复 | 子代理运行环境/配额不稳定，非代码问题 | T14 模块（`RuntimeRhiOwnerVerification.h/.cpp`）与 `GlExecutor.cpp` 均已落盘并由 lead 重建、实跑、收口；`tools/rhi_evidence.psm1`/`test_rhi_evidence.ps1` 由 lead 扩展 |
| M5-8 | T14 的 `ownerHash` 在两次运行不同（harness `4c9d2e6b983602a8` vs exe `bda93532cb8fed86`） | `ownerThreadHash()` 为 `std::hash<std::thread::id>`，进程/运行间不稳定；子断言只要求 `ownerHash==mainHash` 且 `gtDiff=rtDiff=gtRtDiff=1` | 非缺陷；口径写入 `GlExecutor.h` 注释与 D12；不跨运行比较哈希 |
| M5-9 | f56 的 `f56-m5b-cache-smoke`/`f56-m5b-cache-time` 用的是 11:23 构建的 Release（早于 11:26:33 的 `commandsIssued` 修复） | 构建早于 save-p1 最后修复 | 仅作参考，不计为通过证据；通过证据以 lead 重建的 `A7DD…`/`8A17…` 为准（`lead-m5b-full-release` 等） |
| M5-10 | T14 `readback`/`Capture` 是否翻转行与 task 文字不一致 | 设计口径：RGBA8 top-left origin 直通、digest=FNV-1a64(pixels)，上传/回读同向；T14 断言依赖此点 | 采信实现与 T14 契约；D12 与 `GlExecutor.h` 注释记录；task 文字中“翻转”作废 |
| M5-11 | 迁移 `gl_inventory_scan.ps1` 到 `tools/gl_inventory/` 后默认 RepoRoot 指到仓库父目录，且 OutDir 不存在时 `Export-Csv` 报 `DirectoryNotFoundException` | 脚本原默认 `..\..\..`（原位于 `audit\run\m5b`） | 默认改为 `..\..`（仓库根）；复跑 `-OutDir audit\run\m5b\rescan`（先建目录）→ `calls=996 files=51 distinct=131 unclassified=0`，与原冻结 CSV 一致 |
| M5-12 | M5b 全量轮 T02 未再现偶发差异 | 与 M5-3 相同：既有 UI 面板边缘偶发，负载相关 | 未改阈值；`lead-m5b-full-release` T02 Ok（`captureDiffPixels=1305`、`captureDiffBBox=[8,6,84,22]`、`captureBadgeOnly=true`）；根治留 M6 UI 冻结 |

## 本轮问题记录（M5c）

| 编号 | 现象 | 根因 | 处理与复核 |
|---|---|---|---|
| M5-13 | `gl_disposition.ps1` 首跑 `Set-Content : A parameter cannot be found that matches parameter name 'Encoding'`；改用 `[IO.File]::WriteAllText` 后报 `Illegal characters in path` | Windows PowerShell 变量名大小写不敏感：`$OutSummary`（输出路径）被 `$outSummary`（Markdown 正文）覆盖 | 正文变量改名 `$summaryText` 并用 `[IO.File]::WriteAllText` 写出；重跑成功，CSV 996 行，脚本断言 total=996 |
| M5-14 | 首次 PBR Golden Release 跑把报告写进跟踪文档 `docs/pbr_golden_verification_report.md` | lead 初次调用未带 `-ReportPath`/`-DiscardCaptures` | `git checkout --` 还原并把结果复制到 `audit\run\m5c\mt-golden-Release.md`；之后统一 `-ReportPath audit\run\m5c\...`；`git status` 无 docs 残留 |
| M5-15 | M5c 全量帧验证 T02 未再现 UI 偶发差异 | 既有 UI 面板边缘偶发（M5-3/M5-12），负载相关；非 M5 改动 | T02 Ok（`captureDiffPixels=1305`、`captureDiffBBox=[8,6,84,22]`、`captureBadgeOnly=true`）；未改阈值；根治留 M6 UI 冻结 |
| M5-16 | `scene-Release.log` 的 44 次 `[run]` 与脚本 36 个 Mode 条数不一致 | 脚本在 36 模式外另有 8 次严格重开（3 个场景文件×后缀，`wa_a03_deleted_first` 少一次） | 核对 36+8=44，非缺失/重复；口径见 [M5c 记录](../acceptance/m5c-gl-triage.md) |
| M5-17 | M5d 首次 Release 构建报 `error C4996: 'fopen': This function or variable may be unsafe`（`PortalVoxelScene.cpp`、`LegacyExperimentRunner.cpp` 等） | `GlOwnerGate.h` 被强制包含在源文件顶部，早于源文件内 `#define _CRT_SECURE_NO_WARNINGS` | 在 `GlOwnerGate.h` 顶部（系统头之前）定义 `_CRT_SECURE_NO_WARNINGS`/`NOMINMAX`/`WIN32_LEAN_AND_MEAN` 守卫后再包含头文件；重建通过 |
| M5-18 | 构建报 `error C2672: 'GateInvoke<...>::call': no matching overloaded function found`（`glClearColor` 等） | 转发引用模板把 `NULL`/整数字面量推成 `int` 等非指针类型，而 glad 参数为 `const GLint*`/`GLfloat` | 生成器改为 `GateInvoke<R(*)(P...)>`，参数类型直接取自 glad 原型（`R = decltype(&glad_glX)`）；重建通过 |
| M5-19 | 迁移后 `gl_disposition.csv` 仍显示 `audited 12 / sync-only 984` | B1–B3 未改写成 Commands，仅加了强制包含闸门 | 修订归属口径（D14）：`gl_disposition.ps1` 加 `-M5d` 开关，`audited 829 / sync-only 167 / 误报 0`；备份 M5c 结果；同步更新 06/08 与 M5d 记录 |
| M5-20 | T14 原要求 18 子断言，新增 `owner-gate` 后证据自测计数不符 | `rhi_evidence.psm1` 必填列表与 `test_rhi_evidence.ps1` 计数未更新 | f56 更新必填列表（19）与自测（19）；重新 `-EvidenceOnly` 通过；`lead-m5d-rhi-release`/`-debug` T14 19 子项全 yes |

## 本轮问题记录（M6）

| 编号 | 现象 | 根因 | 处理与复核 |
|---|---|---|---|
| M6-1 | 首次 T02 跑 `TraceOffMismatch`：`outside-badge=1305`，差异落在图像下部 y 697–713 | `writePpm` 与 `captureDefaultFramebuffer` 各翻转一次（capture 已把 GL 自下而上像素翻成 top-down，`writePpm` 又倒序写并误称 PPM 底行在前）→ 两图整体上下颠倒、badge 落到下部 | `writePpm` 改为行 0..h-1 正序写（PPM 自上而下）；重跑 T02 `captureDiffPixels=1305`、`captureDiffBBox=[8,6,84,22]`、`badgeOnly=true`、`identical-except-badge` |
| M6-2 | T03 trace gpu `ProcessFailure` exit 1（`T03/mixed-clock` 通过但 `FrameCheck id=T03 passed=no`） | `finish()` 无条件要求 `firstCaptureOk`；T03 为 gpu trace，不产生首帧捕获 | `RuntimeFramePipelineVerification` 增 `firstCaptureExpected`（baseline 或 trace+cpu 为 true；trace+gpu 为 false），`finish` 仅在该值下要求首帧捕获；T03 通过 |
| M6-3 | T01 baseline exit 1：`Runtime verification capture failed: GL readback error for out/solar_system_belt_timing_verification.ppm`；首帧捕获文件缺失 | ① 旧 capture 不检查 `glGetError`，新校验读回撞到渲染路径残留 GL 错误；② solar 夹具走 legacy `--verify-solar-system-belt-timing` 分支，`captureFirstFrame` 只在非 legacy 分支设置 | ① 读回前 `while (glGetError() != GL_NO_ERROR) {}` drain，读回后仍检查并返回 `gl-error`；② `RuntimeVerificationArgs` 把 `captureFirstFrame = mode=="baseline" || (mode=="trace" && traceMode=="cpu")` 移到 legacy 分支之后统一设置；T01 通过并写出首/末帧两个捕获文件 |
| M6-4 | T24 首次 `-Subcases T24/write-fail`：`Frame verification MissingSubcheck - MissingSubcheck: write-fail` | 驱动把 subcase 名 `write-fail` 当作必填 subcheck 名（应为 4 个 `write-fail-*`） | `Invoke-UiCase` 对 T24 用 `Get-FrameUiRequiredSubchecks -CaseId T24`；manifest.subcheck 仍记 `T24/write-fail`；完善 `-Subcases` 语义：不带 `-Cases` 只跑拥有该子例的 case，`-Modes ui` 下 T24 仅经 `-Subcases T24/write-fail` 运行，`-Cases T24` 明确拒绝，`T24/full` 为 Unknown subcase；负例日志 `driver_neg_full_t24.log`、`driver_neg_badsub.log`、`driver_neg_modes_sub.log` |
| M6-5 | `RuntimeCaptureVerification.cpp` 构建警告 `C4005: 'APIENTRY': macro redefinition` | `GlOwnerGate.h` 强制包含先引入 glad（定义 `APIENTRY`），`<windows.h>`→`winnt.h` 重新定义 | 该文件在 `#include <windows.h>` 前 `#ifdef APIENTRY #undef APIENTRY #endif`；重建干净 |

## 本轮问题记录（M7）

| 编号 | 现象 | 原因 | 处置 |
|---|---|---|---|
| M7-1 | 首次 `-Modes queue` 多例失败：Single 模式 `tryAcquire→publish→pollReceipt` 取不到回执；`building-throw`/`moved-from` 与 T16 `ordering` 的 Single 运行失败 | `runInline_` 未置 `Executing` 即调用消费者，`completeSlotLocked_` 早退；`publicationSeq` 在 publish 才递增（应领取时预约、放弃回滚、换代重开）；`beginSceneEpoch` 后旧代 Building 槽未回收 | `runInline_` 持锁 Ready→Executing 后解锁消费再 `complete`；领取时 `++nextPublicationSeq_`、失败/放弃/换代回滚；旧代 Building 释放并作废旧票；`publish` 先判旧代；`pollReceipt` 收取后 `notify_all` |
| M7-2 | `m7-queue-release-1`（20:20）：`T15=Ok;T16=ProcessFailure`，`FailedSubcheck: receipt-gap`，`observed=failed:acquire-43,ticket-44-new-epoch,receipt-44-swapped,accounting` | Release exe（20:16:42）早于 e41 对 `FrameTestExecutor.cpp` 的改动（20:17:52） | 重建 Release（20:22:34）后 `m7-queue-release-2` 通过；中间轮不作通过证据 |
| M7-3 | `FramePacket` 仅移动后 `RuntimeFrameSceneVerification.cpp:1033` 编译失败 | 旧同步路径按值拷贝包 | 新增 `cloneFramePacket`；Scene/View 验证与 `test_view_preparation` 改显式克隆 |
| M7-4 | `test_frame_exchange` 7 处期望失败 | 测试沿用旧“publish 才占号/已 poll 不记录”口径 | save-p2 按新预约语义改断言（未改 engine）后 1032 checks 全绿 |

## 本轮问题记录（M8）

| 编号 | 现象 | 根因 | 结论 / 处理 |
|---|---|---|---|
| M8-1 | 重生成 `GlOwnerGate.h` 时生成器报 `missing glad defines: glOwnerThreadBound, glOnOwnerThread` | 生成器把 `GlUiDraw.cpp` 调用的 gate helper 误当外部 glad 导出 | 生成器扫描前排除 8 个 gate helper 名后重生成；wrappers=106 不变 |
| M8-2 | Threaded 下 RT 线程无法成为 GL owner：`bindGlOwnerThread` 首绑后拒绝异线程 | GTOwnerGate 只有首绑，没有移交接口 | 新增 `unbindGlOwnerThread()`（仅当前 owner 线程可解绑）；`RuntimeFrameExecution::start` 在 Threaded 时先解绑 GT owner 并清 current，RT 的 `threadStart` 再 bind；重生成闸门（+12/−1） |
| M8-3 | T17 `execution-failure` 的 `detail`/`lastFailure` 观察不成立 | `FrameExchange::failureDetail_` 对消费者异常保持为空 | `completeSlotLocked_` fatal 分支为空时回退 `slot.receipt.status`（`consumer-exception: injected-execution-failure`） |
| M8-4 | 证据校验把 T17/T21 stdout 判 `UnexpectedOutput` | `writePpm` 每次成功写文件都向 stdout 打印 `Wrote PPM …` | `writePpm` 增 `bool announce = true`；`RuntimeFrameExecution` 捕获传 false，其它调用者行为不变 |
| M8-5 | 首轮 T21 manifest `captures=0` | `Invoke-RuntimeCase` 未把 `out/rt-t21-*.ppm` 登进 manifest | 增加扫描 `out\rt-*.ppm` 写 `manifest.captures`（name/bytes/sha256）；重跑 `-v2` 四轮后 `captures=23` |
| M8-6 | 首次 Release 构建失败（22:58，`build_release.log`） | `RuntimeRuntimeLifecycleVerification.cpp(1263,6): error C3861: “execution_finish_observations”: 找不到标识符`（e41 中间版本） | e41 修复后重建（23:01:24，`build_release2.log`）；旧 exe 不作通过证据 |
| M8-7 | 首轮 runtime 运行（23:01–23:02）早于 manifest captures 登记；T24 未在 M8 复核 | 驱动捕获登记补丁未落盘；T24 需显式 `-Subcases T24/write-fail` | 补 `patch_driver_captures.py` 并重跑 4 轮（`-v2`）；另跑 `lead-m8-t24-{release,debug}` 通过 |

## 本轮问题记录（M9）

| 编号 | 问题 | 根因 | 处理 |
|---|---|---|---|
| M9-1 | g++ 下 T19+T20 threaded 约 1/10 概率挂死 | `FrameExchange` 消费者等待用 `cv_.wait(lock, token, pred)`，libstdc++ 的 `stop_callback` 注册/注销与 `requestStop`/`join` 的 `stop_source::request_stop` 互等 | `consumerLoop_` 改普通谓词等待 `fatal_ \|\| closing_ \|\| token.stop_requested() \|\| firstReadyIndexLocked_() != kNoSlot`；所有 stop 路径都先在锁内置 `closing_`/`fatal_` 再 `notify_all`；`decideWake` 仍按 `token.stop_requested()`；e41 复测 threaded 连续 10 次全 exit 0；MSVC 路径同语义（`test_frame_exchange` 1032 checks 通过） |
| M9-2 | save-p1 g++ 语法检查 `EditorPicking.h` 报按值返回类型未声明 | 头文件缺 `PickFrame`/`EditorPickResult` 前置声明 | `EditorPicking.h` 增 `struct PickFrame; struct EditorPickResult;`（+2 行） |
| M9-3 | save-p2 的 T18 harness MSVC 构建报 C2110 | `"acquire_" + const char*` 拼接 | 改为 `std::string("acquire_") + …` |
| M9-4 | 首轮回归命令未带 `-Modes` 列表时 exit=2 | 驱动 `All-mode verification is not yet implemented`（需显式列模式） | 改用显式 `-Modes baseline,trace,time,scene,view,rhi,ui,queue,runtime,editor` 重跑（`m9-regress-release`，T01–T22 全 Ok） |
| M9-5 | T20 `switch-100` threaded 偶发失败（旧代帧被取消） | harness 直接 `publish` 旧代帧被 `FrameExchange` 世代切换取消 | harness 用 `ExchangeDriver(ctx.mode,false)` 条件变量栅栏驱动进入/放行；single/threaded 观测同值 |
| M9-6 | 02:27 复跑 `test_frame_exchange.ps1 -OutDir audit\run\m9` 时 exit=1（`Remove-Item` 无法删除 `test_frame_exchange.log`） | 调用方把 stdout 重定向到脚本自己要删除/重建的同名日志文件（文件被占用） | 不重定向到该文件、由脚本自己写日志；重跑 `FrameExchange test: checks=1032 passed=yes`、exit 0 |

## 本轮问题记录（M10）

| 编号 | 问题 | 根因 | 处理 |
|---|---|---|---|
| M10-1 | 首轮 8 步旧路径回归中 4 个 Debug 步骤 1 s 内 exit=1 | 与 Debug 重建并发，`x64\Debug\text2.exe` 正被 MSBuild 重写/锁定 | 等 Debug 重建 exit 0（04:00:20）后重跑 `run_regressions.ps1`，8 步全 exit 0（`audit\run\m10\regression_summary.txt`、`run_regressions2.log`）；首轮失败日志保留 |
| M10-2 | 独立重建 exe SHA-256 与 M9 提交构建不同（Release `2D3C10CC…` vs `24913D9E…`；Debug `7F277D73…` vs `3A6AD739…`） | MSVC 链接器写入 PE 时间戳与 PDB GUID，每次重建不同；源码与大小一致（17,190,912 B / 40,153,600 B） | 非缺陷；manifest 记录本轮 `executableHash`，报告记录重建散列，不宣称二进制可复现 |
| M10-3 | save-p2 开发中首轮比较器自测 `fails=18`（121 checks） | 比较器实现与自测断言未对齐（合成 bundle 校验/报告门槛/退出码） | save-p2 修正后 `test_compare_frame_runs.ps1` 61 用例/121 checks 全过（exit 0，118.6 s），CLI exit 0/1/2 符合 |
| M10-4 | T23 性能对照无法执行 | 生产主循环仍 single；无 A/B、B/C 真实配对、耐久与稳态重叠证据 | 保留未测/不达标；按 05 第 6 条保持 single 默认、threaded 仅实验；未放宽门槛、未用平均值抵消 |
| M10-5 | `-Execution both` 下 T22 等非 runtime/editor 模式无 threaded 语义 | `both` 对非 runtime/editor 只跑 single（设计） | 与 06/07 记录一致；显式 `-Execution threaded` 对其它模式仍 exit=2 |

## 正式管线补验与修复（2026-12-25 至 26）

原计划 [02 §4](02-design.md#4正常时序与背压) 允许两个 CPU 帧同时在途。[06 T23](06-verification.md) 要求下一帧 GT 与上一帧 RT 存在实际工作重叠。M10 记录的专用验证结果保留，以下内容补充正式入口的实现和独立检查。仍默认使用 single。

| 编号 | 问题与影响 | 根因 | 解决方案与防回归检查 |
|---|---|---|---|
| PROD-01 | GT 每帧结束都等到 RT 交换完成，两个槽实际只用了一个 | 旧版在更新世界之后才申请帧槽，发布后无条件等待本票，同时只保存一份视图、UI 和结果 | 在时钟采样、太阳系推进和 World Tick 之前取得许可。正常循环先收已完成回执，两槽全满只等最早需要归还的票。同步、末帧、换景、尺寸变化和退出保留必要的同步点。未收票据不允许被新帧覆盖。 |
| PROD-02 | 直接去掉等待会让下一帧覆盖上一帧的模型、灯光、矩阵与 UI | 旧代码整体交换 renderResources，图中仍存在可变对象的共享引用 | GT 用 RuntimeFrameExtraction 冻结增量，RT 用 RenderScene 按序应用，再把代理矩阵和投影用到该槽的独立场景树。相机、灯光与阴影参数、材质、屏幕输入、实例列表、VFX、UI、统计各自分槽。静态几何、纹理及实例 VBO 用强引用保活。上传在 RT 进行，阴影缓存读取提交时的变换版本。 |
| PROD-03 | 上下文在两线程间逐帧来回切换，旧资源创建和销毁代码依赖 GT 上的 GL | 把设备所有权的移交当成每帧步骤 | 进入双线程时让 RT 一次取得上下文，退出排空、解绑、join 后由 GT 进行旧系统清理。仅在当前生产线程上安装同步的设备维护通道，由所有者在已接收任务之后执行。其他错误线程仍被闸门拒绝。检查运行内重新绑定次数和拒绝次数均为零。维护调用会等待，仍需逐步迁移高频资源操作。 |
| PROD-04 | 延迟回执会使拾取、编辑器拖动证据和当前模拟帧错配 | 过去用当前相机、世界索引和当前回放进度解释刚显示的帧 | 发布时冻结拾取矩阵、世界索引和版本，只对有效交换回执提交。旧尺寸帧先应用增量再跳过展示。更换场景根时排空旧票、放弃未发布许可、换代并从全量开始，旧票不复用。回放动作、位置和摘要按两槽保留，使用对应帧的渲染统计写 CSV。 |
| PROD-05 | 原检查把本帧整理 UI 和收集输入的时间交集当成跨帧证据 | 专用队列测试没有穿过正式入口，platformSceneOverlapNs 也没检查帧号 | tools/test_production_frames.ps1 在普通编辑器、太阳系和流星场景验证。原程序在“发布 42 并阻塞 43”断言失败。修复后让 RT 停在 41，GT 完成 42 并尝试领取 43，当时世界更新计数必须为 42。释放后帧 41 图像与同步版逐字节相同。逐帧用相邻票据的 worldNs 和 sceneNs 求严格正交集，停等时间排除在外。 |
| PROD-06 | 主循环耗时和真实交换间隔可能出现不同的长短帧分布 | GT 在发布后可以立刻开始下一帧，GT 返回时刻不再标志完成交换 | 同一候选程序通过 production 回放输出 swapNs。第 120 帧返回为起点，计算第 121 至 720 帧的 600 个间隔。首帧和第 721 帧的截图不进入样本。主循环计时另表，仅用于连接上次的版本比较。 |

### 复验方法

在源码根目录的 PowerShell 中执行，分析器使用 Python 3.11 或更新版本。测试输出写入 audit/run，每次性能采样使用未占用的 RunId。前两项专门通过正式渲染主循环。完整验证驱动保留原有 T01～T22 的模式分工。

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools/test_production_frames.ps1 -Configuration Release
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools/test_production_replay.ps1 -Configuration Release
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools/test_frame_exchange.ps1 -Configuration Release
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools/verify_frame_pipeline.ps1 -Configuration Release -SkipBuild -Execution both
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools/verify_frame_pipeline.ps1 -Configuration Release -SkipBuild -Modes ui -Subcases T24/write-fail
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools/measure_production_frames.ps1 -Rounds 6 -RunId paired-new
python -B tools/analyze_production_frames.py audit/run/async/paired-new
```

Release x64 的 T01～T22 通过，T24/write-fail 通过，队列独立单测 1,041 项通过。普通入口测试在 120 帧流星回放中实测 108 对跨帧工作重叠，最后一次在独立工作目录复测为 107 对，另一次 90 帧的本地插桩运行通过两次窗口缩放和两次 F5，场景和窗口代次均从 1 增至 3。该次运行 90 个已接受票据全部收齐，峰值 2，退出时积压与 GL 拒绝均为 0。T24 人工清单仍须独立签验。


### 性能复核与未关闭项

正式回放使用同一 Release 可执行文件（SHA-256 以 7F409769C5DE7631 开头）。每组交替顺序配对 6 轮，每轮去掉预热和截图帧后取 600 个交换间隔，共 28,800 个。24 对运行的首尾图逐字节相同，12 对编辑器和压力回放的逐帧 CSV 也相同。下表各列分别取六轮中位数，百分比先逐轮计算配对比值再取中位数。重叠指下一帧 GT 世界更新与上一帧 RT 提交场景在时间上有正交集，不能用重叠帧数估算节省的毫秒数。

| 正式回放场景 | single FPS | threaded FPS | FPS 变化 | P95 耗时变化 | P99 耗时变化 | 双线程重叠帧数 |
|---|---:|---:|---:|---:|---:|---:|
| 128 节点编辑器，12 次拖动 | 170.69 | 208.09 | +22.73% | −8.57% | −5.45% | 600 / 600 |
| 流星跟随，1,200 颗小行星 | 218.06 | 219.68 | +0.74% | +0.43% | −5.49% | 551 / 600 |
| 流星跟随，加小行星阴影 | 135.33 | 135.65 | +0.52% | +5.60% | +5.31% | 556 / 600 |
| 4,096 个对象，256 个运动，4 个特效 | 8.52 | 10.59 | +25.28% | −18.84% | −18.95% | 600 / 600 |

**PROD-07　阴影场景慢帧超过预算，待优化。** 每轮取最慢 30 帧，各段先取均值再取六轮中位数。上次交换返回至本次提交开始从 2.12 降至 1.20 ms，场景提交从 0.57 增至 1.05 ms，提交结束至交换返回从 12.55 增至 14.02 ms。最后一段六轮都增加，包含 UI 和交换等待，尚无 GPU 独立耗时。后续应分开计时，并检查复制代理、材质与实例数据的 CPU 成本。

**修复前后的普通入口。** 用上次的主循环计时方法同机复跑，两版均为 threaded，实际帧缓冲 1920 × 1061。相对逐帧等待版，空闲编辑器 FPS −4.61%，太阳系总览 −0.45%，小行星带 +2.02%，带阴影 +1.23%。普通入口和脚本回放的负载与计时边界不同。正式回放请求并读回 1920 × 1080，实际客户区未逐轮独立核实。

**耐久结果。** 压力场景首末交换间隔合计 666.9 秒，7,100 帧均已交换、收回，峰值在途 2，跳帧、拒绝、积压均为 0。预热后句柄数为 616～623，进程私有内存峰值 1,103.5 MiB，第 60～120 秒和最后一分钟的中位数分别为 994.4 和 998.9 MiB。首尾 600 个有效间隔分别为 10.66 和 10.63 FPS。一次耐久测试不能排除缓慢泄漏。

**PROD-08　历史画面对照仍受运行条件影响。** 编辑器 721 帧同机复跑，1280 × 720 下冻结版 M0、当前 baseline、正式 single 和 threaded 的末帧一致。请求 1920 × 1080 时当前三条路径彼此一致，与 M0 差 172,212 像素。当前这次末帧与前一日六轮批次的末帧散列也不同，回放 CSV 相同。另以 720 帧插桩复核，修复前 baseline 和修复后正式双线程的首尾图及回放 CSV 一致，实际帧缓冲均为 1920 × 1061。尚未证明尺寸是全部差异的原因。后续应记录每次实际尺寸，并用不会被窗口系统裁减的分辨率做跨版本验收。

**结论。** 正式入口的并行、背压、帧隔离和回收检查通过。T23 仍未达标，阴影 P95/P99 超出 5% 的上限，冻结基线同轮配对、端到端输入延迟与完整资源预算也尚缺。T24 人工项未签验。保持 single 默认，需要试用时指定 `--render-execution=threaded`。本轮复核范围为 Release x64。交互报告和原始证据包位于 Render 的性能目录，文件名为 `GT-RT跨帧异步渲染验收与对比-20261226.html` 和同名 ZIP。

## 快照复制与点光源阴影复验（2026-12-26）

[完整诊断、复现实验与验收表](../acceptance/snapshot-shadow-20261226.md) 补充了 PROD-07 与 PROD-08 的处理结果。原始记录保留，避免把两种分辨率的测试混在一起。

| 编号 | 现象与定位 | 修改及验收 | 状态 |
|---|---|---|---|
| PROD-09 | 4,096 对象压力场景的稳定帧只移动 256 个对象，GT 仍复制全部代理与代次表，RT 又重建索引、验证层级并排序 | 相同 ID、代次、顺序下只暂存变化，发布成功才写回。RT 的变换与包围盒更新整批预检后原位提交。其余走原验证路径。独立诊断中候选写入 4,097 → 256，RT 应用均值 40.225 → 0.969 ms。覆盖放弃发布与坏批次回滚 | 本轮通过 |
| PROD-10 | 场景树复制中重复持有子节点、冻结同一材质，实例流还带上拾取数据 | 只读遍历，代理独立维护层级。按槽每帧为同源材质冻结一次。渲染槽只带可见矩阵，GT 保持拾取快照。压力诊断中树和资源冻结均值 6.899 → 3.890 ms | 本轮通过 |
| PROD-11 | PROD-07 的阴影慢帧。旧队列有对象即生成旧点光源贴图，另有 PBR 六面图集。整批实例投到每个面，GPU 工作增加，慢帧等待集中在交换调用 | 检查旧贴图实际接收材质和全局覆盖。PBR 不透明实例逐面剔除，独立矩阵缓冲防止改写相机流。六面平均提交约 1,232 个实例，诊断 GPU 阴影均值 2.775 → 0.270 ms。正式六轮双线程相对旧双线程 P95 −34.36%、P99 −33.92%，对新同步 +0.92%、−2.59% | 阴影项回到 5% 预算内 |
| PROD-12 | PROD-08 的 PPM 头不能代表真实帧缓冲 | 首帧新增 FrameSurface 记录。主对比改为 1920 × 1040，逐次校验新版实际尺寸，旧版仍只核对读回。未追认历史 1080p 差异原因 | 本轮规避，历史差异保留 |
| PROD-13 | 编辑器六轮中三轮在提交完成至交换返回处出现周期性长帧，新双线程相对新同步 P95 +21.08%、P99 +22.21% | 保留原始慢轮，另做独立复测，详见验收表。继续检查驱动排队、交换等待和提交节奏，保持 single 默认 | 待定位 |
| PROD-14 | 通用场景回放文件写入 castShadow=0，仍有点光源绘制 | SceneAssetWorldBuilder::createMesh 未将普通网格的存档投影标志传给运行时对象。保留原、新版相同负载，单列加载兼容性与基线重建工作。太阳系生成器独立设置投影开关 | 待修复 |

复验仍按原门槛判断。T23 不作整体通过，T24 人工项未签验。两个结果文件在 Render 的性能目录，文件名为 `快照复制与小行星阴影优化复验-20261226.html` 和同名 ZIP。

## 编辑器长帧与场景投影复验（2026-12-26）

[复验记录与复测命令](../acceptance/editor-pacing-cast-shadow-20261226.md)。上节 PROD-13 和 PROD-14 的待办状态由本节更新，保留原始测量。

| 编号 | 定位与处理 | 验证 |
|---|---|---|
| PROD-13 | CPU 帧槽已回收时，GPU 命令仍可能积压。复现轮有 3 个更早标记未完成时，63 次交换中有 61 次超过 3 ms。提交本帧绘制后仅检查上一帧的标记，退出前在 GL 所有者释放。 | 已修复本机复现。编辑器保持原有投影负载时，新双线程相对旧双线程的 FPS 变化 -0.42%，P95 耗时变化 -6.86%，P99 变化 -4.46%。超过 8 ms 的间隔从 27 个变为 6 个，每版共 3,600 个。 新双线程对同版单线程 P95 -18.51%、P99 -13.40%。小行星投影组对旧双线程 FPS -4.63%、P99 -34.99%。 |
| PROD-14 | 场景工厂遗漏了网格的 castShadow。创建 Mesh 时应用存档值，增加普通子网格、导入模型、默认开启及实际绘制验证。 | 已修复。编辑器存档关闭时点光源投影绘制逐帧为零。与旧版比较需用 -FixtureCastShadow 保持相同负载，关闭组独立统计。 |

本次回放各组 P95 和 P99 相对新单线程的回退都未超过 5%。 T23 完整门槛与 T24 人工交互尚未全部验证，保持 single 默认。Render/性能 目录提供《编辑器长帧与场景投影复验-20261226》HTML 与 ZIP。

## T23 原生复验与待处理问题（2026-12-26）

[T23 原生复验](../acceptance/t23-native-20261226.md)　候选 a9b8d2b。下列结果更新上文 T23 未测项，保留历史测试记录。四个负载均完成六轮 A/B 和 B/C。压力场景 C 对 B 的 P50、P95 分别降低 25.97% 和 24.25%，各 6/6 轮同向。四个负载 C 对 B 的 P95、P99 均满足 5% 上限。

| 编号 | 本轮观察 | 后续验收条件 |
|---|---|---|
| PROD-15 | 冻结 A 到新单线程 B 的 P50 回退 17.85%～84.22%。压力 P95 回退 18.41%。编辑器和压力末帧点光源绘制数均增加，A/B 有 17～25 个差异像素 | 分离阴影更新、命令提交与呈现节奏的影响，再测同步开销。原有 P50、P95 5% 门槛不变 |
| PROD-16 | 实际回调关联到首次对应交换返回，编辑器、无投影小行星、有投影小行星、压力四组 C 对 B 的 P95 增量分别为 2.282、8.218、8.753、26.711 ms。压力场景的主要耗时在采样后 | 缺槽时当前采用 4 ms 等待，超过 2 ms 设计上限。分别核查事件泵、采样位置、在途工作与实际场景执行时间。须四组延迟增量均 ≤2 ms |
| PROD-17 | 观测到的帧槽构建峰值为 15.64 MiB，接近 16 MiB。直接 GL 上传量无法证明三页资源池行为，仍缺完整容量与换景回落证据 | 覆盖申请前限额、超限回退、PageWait、拾取和控制饱和、关停及无进展告警。保留 T23 未通过结论 |

**耐久。** 双线程编辑器连续完成 200,000 帧，首尾交换间隔 934.2 秒。在途峰值 2，退出时未收回帧、残留呈现标记、跳帧和 GL 所有者拒绝均为零。预热后与结束前各 600 个间隔分别为 211.39 和 211.97 FPS。首分钟后句柄数 448～452，进程私有内存峰值 752.8 MiB，第 60～120 秒与末分钟中位数分别为 752.6 和 752.6 MiB。 单次固定场景耐久无法证明换景或全部资源类型没有泄漏。

T23 本轮不晋级，T24 人工交互未签验。Render/性能 下的《T23跨帧渲染性能与输入延迟验收-20261226》提供完整报告、交互图表和原始证据包。

## 2026-12-27　PROD-16 输入延迟与渲染重叠

[PROD-16 输入延迟复验](../acceptance/prod16-latency-20261227.md)。前一版测量随 759789f 提交。保留上文历史结论，本次单独更新 PROD-16。

**现象。** 按编辑器、无小行星投影、有小行星投影和压力场景排序，旧版双线程回调至交换的 P95 比同版单线程分别增加 2.282、8.218、8.753 和 26.711 ms。

**原因与处理。** 轻载时 GT 把两个帧槽用满，回调后还要等旧票回收。改为基于交换节拍和 RT 工作时间估算下一次轮询时机，消息可唤醒。压力场景的旧慢帧在采样前只耗约 0.038 ms，重点在采样后的串行依赖。先恢复原生 Release 库、修复轮换槽导致的阴影缓存失效、复用同布局几何并合批不透明阴影。仅靠缩短并行窗口的两次六轮结果仍超标，分别为 +2.268 和 +2.400 ms。最后把拾取索引移出 RT 必须等待的路径，在 GT 发布冻结包后、处理下一次输入前完成，仍按票号和成功回执提交。

**复验。** 四组同轮差值中位数为 +0.781、+1.424、+1.062、−5.761 ms。正式压力场景 3,600 对帧中 3,444 对有真实跨帧交集，P95 帧耗时下降 30.44%。事件等待按最多 1.2 ms 切片，等待槽位优先使用 0.5 ms，定时器不可用时退回 1 ms 条件等待。最长观测为 3.7224 ms，调度唤醒没有硬上界。高频独立消息投递下太阳系相对同版单线程仍有额外延迟，部分轻载轮次没有世界更新和绘制交集。详见报告，暂不晋级。

**回归环境。** 48 帧独立回放曾出现 1,089 个差异像素，全部落在层级窗口右侧 x=338～340、y=29～391 的 ImGui 悬停边框。仅隐藏控制台没有隔离 GLFW 窗口。测试驱动按本次进程和标题隐藏测试窗口后，投影开关两组均通过整图逐像素检查。未裁切或忽略该区域。

## 2026-12-27　PROD-17　资源保护与异常恢复

[PROD-17 资源饱和与异常恢复](../acceptance/prod17-resources-20261227.md)。在 75cb877 基础上复验，保留上方历史测量。验收范围不含 T23 晋级或 T24 人工签验。

**容量与回落。** 原先只有 GL 直接上传的总量，无法判断占满与复用。生产入口使用独立完成标记保护三页，帧槽按分配来源计费，验证截图原地交换行。首次排空仍有 4,920 B 引用，追踪到绘制队列持有上一帧网格。解绑槽时清掉绘制列表后，原场景、空渲染根、原场景两次切换均归零。

**中途失败。** 代办抛错原本会返回失败，但交换器没有同步进入关闭状态并记录原因。收取一批回执时遇到第一个失败也可能遗漏后续取消记录。已修正失败状态、关停次序与批内清算。冻结期超限保留脏标记和已发布基线，下一次发布时清理。执行期致命错误停止交换并退出，设备只在所有者退出后交还。

**验证失配。** 合并邻接尺寸更新后旧 T17 无法填满通道，改用一条合并后的尺寸和七条可靠通知保留原来的满载拒绝测试。截图从两张 RGB 缓冲改为一张，分析器按生产计数和独立采样交叉验证，历史日志继续执行原检查。
