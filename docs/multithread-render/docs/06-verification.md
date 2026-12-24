# 06　验收规程

[项目设计书](../README.md) · [实施进度](03-plan-and-progress.md) · [预算](05-issues.md) · [输入](../examples/README.md)

**本期 T01–T14 已执行（M0–M5d；M5d 为 GL 所有者闸门与 B1–B3 迁移标注，T14 19 子断言，见文末执行记录）；T15–T24 尚未执行。** 开工预检只证明旧程序的部分行为，不能替代本矩阵。沿用项目已有 VFX、PBR、场景和世界权威测试，另增独立驱动。用例名是驱动必须核对的覆盖键，不能只统计总数。

## 新驱动约定

未来由 `tools/verify_frame_pipeline.ps1` 接受 `-Configuration Debug|Release`、`-Execution single|threaded|both`、`-Modes` 逗号串、可选 `-Cases` 逗号串、`-RunId`、`-SkipBuild`。不传 Cases 则要求选中模式的全部 ID。不传 Modes 则跑全部自动项。Cases 和 Modes 同时给出时校验从属，每个选中 case 必须属于选中模式。仅给 Cases 时只跑其所属模式。过滤后空集、重复参数、无效值、请求了尚未实现的检查一律非零。每个模式独立进程。启动 CLI 见 07。纯 CPU 和故障注入模式可在窗口启动前分发。

每个主用例输出 `FrameCheck id=T07 case=freeze execution=single passed=yes`，子断言另写观测值。进程返回 0、无意外 stderr、无 GL 调试错误、关联 runId、每个必需键恰一次、图像和结构化记录均为本次输出才算通过。注入负例须匹配错误类型、阶段和旧状态摘要，不以发生异常为通过依据。编译失败、超时、漏项、模式回退、旧图或空日志均失败。T24 自动部分与人工签字分栏。

## 测试矩阵

| ID / 模式 / case | 夹具或故障注入 | 必须满足 |
|---|---|---|
| T01 baseline / manifest | 缺失截图、旧时间戳、重复 ID、非零进程、有效一组各一次 | 驱动先拒绝前四项，接受完整组。记录引擎、构建、设备、配置和输入散列 |
| T02 trace / order | 打开 CPU 追踪，固定 120 帧。测启动首帧、尾帧、暂停以及关采集 | 同一 frameId 的采样、冻结、发布、消费、交换可追踪，Poll 与 Swap 分列。关采集画面和事件不变 |
| T03 trace / late-gpu | 41 的查询到 44 才可读，插入未知与重复 ID，同一视角并开 VFX 和通用查询 | 只回填 41 一次。未就绪不阻塞，不允许同目标嵌套计时。缺失显示数据为 null |
| T04 time / clocks | 运行 vectors.json 的时间组。验证首帧、0.25 上限、倍率 0、负值、暂停、恢复 | 记录 raw 与 applied，暂停不推进，固定验证时钟与旧帧号一致。无双重倍率 |
| T05 time / samples | 步长 20 ms 输入 47 ms。1 s 内以 60/120/144/200/240 Hz 查询。跨 8、9 Tick 和逆向 | 得到 0.027 s，重复间隔符合向量，跨 9 或逆向重建，同 Tick 不重放事件。超过夹具上限返回 NeedsResync |
| T06 time / meteor | 固定发射计划，比较 exact/smooth、两视角、9 聚焦、强制坠日和逃逸、F5、结束点前后 | 同 Tick 权威事件序列相同。有效画面中头部锚点、本体中心、镜头目标投影差 ≤0.5 像素。结束仅留合法尾迹，列表退出一次，无跨段线 |
| T07 scene / freeze | 冻结后立即改变相机、Mesh、灯、材质和 UI，销毁来源。延迟 3 个调度片后消费 | 旧包摘要完全不变，新包恰好反映变化。无原对象读取，最后引用按时释放 |
| T08 scene / delta | 父移动、共享材质变更、删除重建、旧版本、基序号缺口、批末非法数据、取消未发布帧 | 后代与所有引用更新。失败整批无变化，冻结后新写入保留。重建新代后恢复，无 ABA |
| T09 scene / idle | 无太阳系和 VFX 的 128 节点场景跑 300 静止帧，再移动 1 个叶节点 | 无重复全量、增量代理数为 0，移动帧只更新该叶。原 V15 四项静止计数仍为零。另记每帧遍历量 |
| T10 view / views | 两台反向相机交换构建次序。离屏投影者、无边界体、同深度透明、近裁剪点 | 逐视角稳定 ID 列表、排序和投影者与基线一致，无包围体不误剔，同帧一次模拟 |
| T11 view / belt | 带 1200，投影开关、0 可见、恢复、尾部清零。普通立方体光带另跑 | 稳定实例索引与同步相同，光源无漏影，空列表无上帧残像，VFX 不污染阴影候选。948 只用于预检对应条件 |
| T12 rhi / invalid | 未初始化读、同附件冲突、过期句柄、越界上传、索引溢出、未闭 Pass、缺深度与正常表 | 非法表零执行，缺深度按原跳过规则记录。合法表顺序、UI 状态恢复和计数一致 |
| T13 rhi / retire | 延迟模拟 GPU 标记，3 页皆忙，重用旧槽、重复回收、恰达限额和超过 1 字节 | 旧资源不被新任务使用，页未完成不能覆盖。完成后归还一次，代际增长；超限拒绝无部分写 |
| T14 rhi / owner | GT、RT、析构和回滚路径故意错误调用设备，另跑所有者正确路径 | 错线程在进入 GL 前拒绝，正确路径无误报。查询、截图、清屏、字体同样被覆盖；M5d 起 106 个 `gl*` 入口经 `GlOwnerGate.h` 强制包含闸门，非 owner 线程在转发 glad 前即被拒绝（`owner-gate`） |
| T15 queue / capacity | 阻塞首帧消费，第二帧入队，第三次申请并尝试关机。另在 Building 阶段抛错 | 最高 2 槽。第三次申请超时且未推进世界。异常回收，关闭唤醒，已接受数等于终态数 |
| T16 queue / ordering | 假后端 10000 票据，固定种子 1337 与 2468，各自交错 yield、慢消费者、通知早到和伪唤醒 | FIFO、有洞不乱序、无重复终态、无数据竞争迹象，排空归零。记录随机序列可复现 |
| T17 runtime / lifecycle | 未绑定、设备启动失败、内容预备失败、空队列/满队列关闭、执行中失败，各 20 次 | 无死锁，所有等待者有结果，最后一条设备调用早于解绑，join 早于窗口销毁。强制 threaded 不静默转 single |
| T18 editor / pick | 普通编辑器先交付 41，42 未完成时按下，返回后抬起。仅改 projectionVersion 再试，另测框选与撤销 | 第一次用 41 的矩阵和索引，第二次过期不改选择与历史。无首帧不拾取 |
| T19 editor / reload | 候选预备失败、预备时编辑、重复提交、旧代回执迟到、后提交回调异常、另存失败 | 前置失败保留旧文档，重复拒绝，旧记录不激活，后置异常保留新代并隔离输入，失败不清 dirty |
| T20 editor / preview | 预览期间更改参数、取消、应用、保存重开、F5 取消与确认，9 跟随期间切场景 100 次 | 正式时钟冻结与恢复正确，无跨代残影，保存不含瞬态值，样例散列不变。Undo/Redo 有效 |
| T21 runtime / resize | 1280×720 → 0×0 → 多个 DPI/尺寸 → 1920×1080，连续 100 轮，插入一次分配失败 | 不创建零尺寸资源，旧代不更新拾取，恢复首帧尺寸正确。能重试或退出，不追赶挂起时间 |
| T22 runtime / ui | 发布后覆盖原绘制列表、更换字体纹理、剪裁越界、未知回调、菜单/文字与多视口配置 | 深拷贝数据一致，无错误线程 UI 访问。未知回调、未支持能力预检拒绝，下一帧深度混合无污染 |
| T23 perf / paired | 05 规定的三类负载、六轮交错与十分钟耐久。另按 25、90、400 ms 注入暂停 | 产出配对表和最慢帧依赖。追踪至少一次 GT(N+1) 与 RT(N) 的非等待区间重叠。逐项报告性能门和资源上限 |
| T24 integration / regression | 原有全套验证、第一帧与最后一帧捕获、UI 覆盖前后、人工体验 | 各支持模式完整通过，无更新基准，列出仅同步项目、环境限制和人工结论 |

## 执行范围及判定

- M0–M6 按任务仅 single。新驱动另接受 `-Subcases T24/write-fail` 形式的定向调试过滤，单独跑子例只报告该子例，绝不计主项通过。T15/16 为可模拟双端的纯 CPU 用例，M7 起执行。M8 开始真实上下文验证。M9 后新驱动 both 覆盖两种执行方式，线程专属断言在 single 用等价同步顺序作对照。T23 由比较器联合判定。基线 A 不接受新增参数，由外层驱动记录 A 的真实身份，不伪造 effective 或 GPU 字段。未支持与未执行必须分别标明。
- 先比同配置、同设备、同视角、同模拟和同 Shader 时间。对象身份、次序、命令摘要、资源计数、Tick、选中集、历史和错误码精确匹配。摘要不包含指针、进程相关 ID、耗时或 padding。浮点位置按场景单位绝对差 1e−5，矩阵逐元素 1e−5，单独报告 NaN/Inf 为失败。
- 固定夹具先重复 A/A 三次。确定性图像要求同构建逐字节一致，已有 PBR Golden 维持原规程。若 A/A 本身不一致，保留像素数、最大通道差、MAE、差分包围框、着色时间和查询状态。先固定输入并排查，仍有噪声时单独评审该夹具的阈值和遮罩。未经批准标为阻塞，不能临时改成宽松判据。不可用 Debug 对 Release 代替同构建对比。
- T24 人工项要求同机切换两模式，检查普通编辑器高速拖动、框选、属性切换、窗口最小化恢复，太阳系按 9 并绕看尾部、切场及退出，观察跳变、文字裁剪、输入滞后、场景残影。附截图或录像时间和签收人。自动通过不代签人工。
- 现场证据目录 `audit/run/frame/<runId>/<config>/<execution>/<mode>/` 保存 stdout、stderr、manifest、checks、trace、截图、差分和资源水位。归档摘要及散列，一份验证一条原始记录。退出码 0 通过，1 断言/缺证据，2 用法或能力不支持，3 超时或设备失败。性能未晋级时分别报告 correctness 与 promotion。

## 二审追加的强制子例

这些子例并入原主键。每条记录 `FrameSubcheck id=Txx sub=<name> passed=yes`。主项只有在其全部适用子例各出现一次并通过后才通过。区分原版 A0、冻结夹具 A、single B、threaded C 的能力，列明跳过依据。已有验证器保留原输出格式。

| ID / sub | 注入位置 | 断言 |
|---|---|---|
| T01 / old-path | 用 A0 跑已有夹具，用 A 跑同一输入并记录干预 | 旧路径不要求未来接口，原渲染顺序等价，封存 A 提交和激励摘要后再测 A/B |
| T02 / last-back | 目标帧最后画一个带 frameId 的角标，捕获后交换，再在下一帧清除。限制只生产到目标帧 | GL_BACK 在对应交换前读，角标、统计、文件与票据一致。未多画一帧 |
| T03 / mixed-clock | CPU 帧 44 返回来源 41 的 GPU 时长，外部显示未知 | 不算跨时钟延迟，缺失不补零。两个视角相同 Pass 不互相覆盖 |
| T08 / changed-after-freeze | 创建代理后先冻结第 41 帧，随后改变同一字段再发布。另在入队前撤销租约 | 只清已冻结水位。取消只留下 frameId 洞，不消耗 publicationSeq |
| T13 / retire-full | 控制队列已满，第三上传页仍忙，最后引用在 GT 回收，要求停止 | 退役通知无需新队列槽。标记到达前不重用，完成后删除一次。永久不达由监视器判失败 |
| T15 / stop-ready | 在工作可领且 stop 已置位的状态调用带 token 的谓词等待，另测反序、伪唤醒和超时 | 即使返回 true，也不领取新任务。拒绝点前后分别只产生同步失败或唯一终态 |
| T15 / moved-from | 移动后立即销毁源 Lease，收取后重领相同槽，再提交旧 slotVersion 的伪造票据 | 源析构无副作用，旧票不释放新槽。静态断言 Lease 和 FramePacket 不能复制 |
| T16 / receipt-gap | 41 正在执行，42 先取消，43 未发布放弃，44 再次成功 | 收取顺序 41、42、44。43 无终态且 drain 被拒绝。取消 42 以主动换代触发，排空旧代后 43 在新代创建再放弃，44 从新代全量开始 |
| T17 / shutdown-handshake | 唤醒早于 wait、RT 启动失败、满槽关闭、设备执行抛错、重复停止再新建执行器 | 不复用旧 token。未启动 RT 不等待确认。有 RT 时先完成回执和 CPU 引用释放，再解绑、join 和销毁 |
| T18 / moving-hit | 按下后只改变物体的模拟变换，提交版本不变，原射线在新位置已不命中。再测同一物体 ID 删除重用 | 点击与框选都按按下时几何解算。新代同 ID 不接受，Invalid 和 Stale 均不清选择 |
| T19 / post-swap | 在 beginPlay 修改新世界相机或新增对象，再注入投影失败 | 首包使用最终值，不能显示预备场景。失败保留新代、隔离输入，无二次 commit |
| T21 / lost-surface | 41 旧尺寸带增量，42 使用新尺寸且没有变更。另在空槽等待中触发最小化 | 41 应用增量后跳过交换，42 含正确状态；无法应用时显式新代重建，不允许遗漏变更 |
| T23 / queued-input | 让输入等待 8 ms 才获得空槽，随后生产到交换 2 ms | 合成时间线断言回调到交换为 10 ms、采样到交换为 2 ms。实际测量用真实时间戳 |
| T24 / write-fail | 目标路径不可写、写入中断、目标被取消、只截图无交换 | 不得用稍后的帧补拍，失败不置 captureWritten。仅捕获成功不推进 lastDelivered |

## 执行记录

| 日期 | 项 | 结果 | 证据 |
|---|---|---|---|
| 2026-12-23 | M0 / T01 baseline manifest | 通过：FrameEvidence 12 case + FrameBoundary 5 case 全 passed；editor/pressure 721 帧与 image-fixed 120 帧×3 双配置；A0/A 共有场景检查两配置通过；A0 太阳系捕获逐字节不稳定列为阻塞 | [M0 开工与关闭记录](../acceptance/m0-start.md)、[图像对照](../acceptance/m0-image-samples.csv) |
| 2026-12-23 | M1 / T02 trace order、T03 trace late-gpu | 通过（Debug/Release）：T02 120 帧、trace 行 1081、trace-off 回放逐字节相同、捕获仅角标区域差 1305 像素（bbox 8,6–84,22）、T02/last-back；T03 pressure 50 帧、GPU 450（Ready 441、Missing 9）、T03/mixed-clock、单元测试通过；T01 双配置与 VFX Release 104/104 回归通过 | [M1 关闭记录](../acceptance/m1-trace.md)、`audit/run/frame/m1-trace-dbg-3`、`m1-trace-rel-2`、`m1-t01-dbg-2`、`m1-t01-rel-2` |
| 2026-12-24 | M2 / T04 time clocks、T05 time samples、T06 time meteor | 通过（Debug/Release）：T04 8 子项（vectors、first-frame、clamp-025、scale-zero、pause-resume、negative-anomaly、tick-reverse、fixed-verification-clock）；T05 6 子项（interpolation-47ms 0.027 s、rates、tick240、advance-paths、same-tick-no-replay、resync-limit）；T06 四组合（exact/smooth × impact/escape，各 2600 帧）8 子项全 yes；emitTick 55 / durationTicks 734 / retireTick 849、plans 3、anchors 1488、view0 1112 / view1 1488、preview 5；同 Tick 事件不匹配 0、同 u 锚点差 0，smooth 最大位移 0.75566（impact）/ 1.206748（escape）；单测 test_frame_time 16652 checks、test_vfx_smooth 11/11；VFX Release 104/104 | [M2 关闭记录](../acceptance/m2-frame-time.md)、`audit/run/frame/lead-m2-time-release`、`f56-time-3` |
| 2026-12-24 | M3 / T07 scene freeze、T08 scene delta、T09 scene idle | 通过（Debug/Release，纯 CPU 无 GL）：T07 6 子项（single-field-slice、frozen-old-summary、aliasing、deferred-release、new-packet、legacy-counters-zero；冻结摘要 `8a61316a60f81b13` 不变、新包 changes=4 keys=1+2+3+5）；T08 14 子项（13 必需 + recreate-stable：parent-move、shared-material、delete-recreate、stale-version、stale-key、base-seq-gap、invalid-tail、changed-after-freeze、cancel、empty-delta、new-epoch-recovery、stale-epoch-ignored 等）；T09 9 子项（8 必需 + idle-leaf-move：冷首帧全量 128、300 idle 帧 full=1/delta=299/empty=299/creates=128、叶移动与回滚 appliedSeq=301/302、摘要 `efdd567ec0057dd1`）；T07/T08/T09 stats 的 nodes/frames/full/delta/empty/creates/updates/removes=5/2/1/1/0/5/4/0、6/12/2/10/2/13/11/1、128/300/1/299/299/128/0/0；旧路径四计数全 0；单测 test_render_scene 463 checks、test_frame_extraction 702 checks、test_scene_evidence 36 用例；world-authority 与 perf 回归通过 | [M3 关闭记录](../acceptance/m3-scene.md)、`audit/run/frame/lead-m3-scene-release`、`m3-scene-release-final`、`m3-scene-debug-final`、`audit/run/m3-reg-*.log` |
| 2026-12-24 | M4 / T10 view views、T11 view belt | 通过（Debug/Release，纯 CPU 无 GL）：T10 22 子项（固定 17 代理包双视角 A/B：opaque/transparent/shadow/extras 列表、stats、实例批次与矩阵、空批次显式传零、同深度透明稳定、离屏投影者保留阴影候选、无边界保留、extras 不入阴影、视角顺序无关、重复准备稳定、输入不可变、4 负例、探针接线、`uploadAttempts=0`、`legacySyncViolations=0`、`glContextCreated=0`、`syncPathInvocations=0`）；T11 24 子项（compacted/full/no-camera/empty/malformed、upload plan 尾部清零/空/增长/立方体、端到端 belt 4 实例代理 1200+1200+0+1200 测试、900+1200+0+900 可见、投影开关/0 可见/恢复/阴影+投影关、`baselineVisibleInstances=948` 参照、`uploadAttempts=0`）；单测 test_view_preparation 667 checks、test_view_evidence 45 项；回归 T06 四组合 + compare、T07–T09、instanced-mesh、editor-picking、belt timing 全通过；干净全量 Release 轮 `lead-m5-full-release2` 与提交前最终重建全量轮 `lead-m5-final-release` 中 T10/T11 复核 Ok，M4-only 提交轮 `m4-commit-view-release`/`m4-commit-view-debug` 亦 `T10=Ok;T11=Ok` | [M4 关闭记录](../acceptance/m4-view-preparation.md)、`audit/run/frame/f56-m4-view-dbg2`、`f56-m4-view-rel2`、`lead-m5-full-release2`、`lead-m5-final-release`、`m4-commit-view-release`、`m4-commit-view-debug`、`m4-t06-rel`、`f56-m4-reg-scene`、`f56-m4-reg-time` |
| 2026-12-24 | M5a / T12 rhi invalid、T13 rhi retire | 通过（Debug/Release，纯 CPU 无 GL）：T12 22 子项（合法表 21 命令/2 Pass/2 绘制/1 跳过/1 实例化/1 上传 64B/1 解析/1 合成/2 UI/1 捕获/1 呈现/1 常量、合法 beginSubmission 页 0/完成点 1/租约 11、未初始化读/待定版本/附件冲突/附件不匹配/过期句柄/越界上传/上传切片/上传状态/索引溢出/实例溢出/绘制绑定/Pass 规则/Pass 头/顶层规则/捕获源/缺深度跳过/Present 末位/UI 状态恢复/非法表零副作用/尾部无部分执行，拒绝均 `pure=1,state=1`）；T13 10 子项（3 页全忙 PageBusy、页复用、16 MiB 限额、溢出分类、上传中版本阻塞、延迟退役、重复回收、代际增长、旧资源不复用、retire-full 退役队列满不占新槽）；单测 test_rhi_commands 840 checks、test_rhi_evidence 自测通过；`lead-m5a-rhi-release2`/`lead-m5a-rhi-debug`/`lead-m5-full-release2`/`lead-m5a-commit-rhi-release2`/`lead-m5a-commit-rhi-debug2`/`lead-m5-final-release` 均 `T12=Ok;T13=Ok`；T02 既有偶发差异复跑 Ok（`captureDiffPixels=1305`、`captureDiffBBox=[8,6,84,22]`；最终全量轮 `lead-m5-final-release` 同样 Ok） | [M5a 记录](../acceptance/m5a-rhi-validation.md)、`audit/run/frame/lead-m5a-rhi-release2`、`lead-m5a-rhi-debug`、`lead-m5-full-release2`、`lead-m5a-commit-rhi-release2`、`lead-m5a-commit-rhi-debug2`、`lead-m5-final-release`、`audit/run/m5a/test_rhi_commands_rerun.log` |
| 2026-12-24 | M5b / T14 rhi owner（含 T12/T13 复核） | 通过（Debug/Release，真实 GL）：T14 18 子项（context-owner、query-device、create-resources、upload-verify、clear-verify、readback-region、execute-replay、replay-capture、font-atlas、wrong-thread-gt-rejected、wrong-thread-rt-rejected、rollback-nonowner-rejected、rollback-path、release-order、static-cache-exit、destructor-wrong-thread、create-failure-no-context、create-failure-invalid-config；错线程 GT/RT 各 `codes=13/13,glCallsDelta=0,rejectionsDelta=13`；`execute-replay completion=1,issuedDelta=4,capturesDelta=1,leases=2/2`；`replay-capture digest1=digest2=4115856c6a74c325,same=1`；`font-atlas digest=7d2e5097ce140ac8,match=1`；`rollback-path exec=ExecutionFailed@2,issuedDelta=2,rollback=1,leases=6/6,replay=1`；`release-order retired=7/7,reverse=1,backFront=1,violations=0`；`static-cache-exit codes=13/13,afterShutdownDelta=13,glCallsDelta=0,regSame=1`；`destructor-wrong-thread destructorWrongThread=1,glCallsDelta=0`；`create-failure-no-context`→`NoContext`、`create-failure-invalid-config`→`InvalidConfig×3`，均 `glCallsDelta=0`）；T12 22、T13 10 复核全 yes；静态纹理缓存退出修复（`Texture::releaseCache` + `~Texture` 守卫 + `Application::destroy`）；GL 清单 996 调用/51 文件/131 函数（B1–B4 266/197/354/35+144，`OldTestCode.cpp` 无有效调用）；单测 test_rhi_commands 902 checks、test_rhi_evidence 自测通过、`-EvidenceOnly` 通过；`lead-m5b-rhi-release`（`A7DD…`）、`lead-m5b-rhi-debug`（`8A17…`）`T12=Ok;T13=Ok;T14=Ok`，干净全量 Release 轮 `lead-m5b-full-release` T01–T14 全 Ok（含 T02 `badgeOnly=true,captureDiffPixels=1305`、T06 四组合） | [M5b 记录](../acceptance/m5b-gl-owner.md)、`audit/run/frame/lead-m5b-rhi-release`、`lead-m5b-rhi-debug`、`lead-m5b-full-release`、`audit/run/m5b/verify_full_release.log`、`audit/run/m5b/test_rhi_commands.log`、`audit/run/m5b/evidence_only.log` |
| 2026-12-24 | M5c / 归属审计与回归复核（T01–T14 复跑） | 通过：GL 调用 996/51 文件逐点归属（audited 12 / sync-only 984 / false-positive 0；B4 12 device-owner 已审，B1–B3 与余下 984 仅同步）；threaded 闸门 `--render-execution=threaded` exit=2（`Only single execution is currently supported`）；全量帧验证 Release `lead-m5c-frame-release` T01–T14 全 Ok（T02 `captureDiffPixels=1305`、`captureDiffBBox=[8,6,84,22]`、`captureBadgeOnly=true`、`determinism=identical-except-badge`）；回归 PBR 34/34 模式×2 `Result: passed`、Scene 44 次/配置×2 `Scene verification: passed`、VFX 5 模式×2 `PASSED`（104/104）、Golden 3 模式×2 passed 且两配置 SHA 一致（`bd56359a0ae1`/`be7a22e8e875`/`7d6f486c61d2`）；**B1–B4 代码迁移与 M5 总提交未做，M5 未关闭** | [M5c 记录](../acceptance/m5c-gl-triage.md)、`tools/gl_inventory/gl_disposition.csv`、`audit/run/m5c/gl_disposition_summary.md`、`audit/run/m5c/regression_summary.txt`、`audit/run/frame/lead-m5c-frame-release`、`audit/run/m5c/frame_full_release.log`、`audit/run/m5c/threaded_gate_stderr.log` |
| 2026-12-24 | M5d / 所有者闸门（T12–T14 复核 + T01–T11 全量 + 回归） | 通过（Release `0FB75687…` 13:38:16、Debug `71DBCD75…` 13:53:26）：`renderer/rhi/gl/GlOwnerGate.h` 强制包含 106 个 `gl*` 入口（`glad.c` 豁免），`bindGlOwnerThread()` 首绑后非 owner 线程调用被拒且不转发 glad（`owner-gate` observed `bound=1,rejected=1,fn=glGenTextures,sentinel=1,wrongOnOwner=0,ownerTex=1,ownerErr=0,cleanupErr=0,allowedDelta=2`）；T14 19 子断言全 yes；`lead-m5d-rhi-release`/`lead-m5d-rhi-debug` `T12=Ok;T13=Ok;T14=Ok`（22/10/19）；全量 Release `lead-m5d-frame-release` T01–T14 全 Ok（T02 `captureDiffPixels=1305`、`captureDiffBBox=[8,6,84,22]`、`captureBadgeOnly=true`、`determinism=identical-except-badge`；T06 四组合；T10/T11；T12–T14）；`-EvidenceOnly` `lead-m5d-evidence-only` 通过；threaded 闸门 `--render-execution=threaded` exit=2（`Only single execution is currently supported`）；回归 PBR 34/34×2 `Result: passed`、Scene 44 次/配置×2 `Scene verification: passed`、VFX 5 模式×2 `PASSED`（104/104）、Golden 3 模式×2 passed 且两配置 SHA 一致（`bd56359a0ae1`/`be7a22e8e875`/`7d6f486c61d2`）；归属表更新为 audited 829 / sync-only 167 / false-positive 0；**M5 关闭**（总提交 `M5D_HASH`） | [M5d 记录](../acceptance/m5d-gl-owner-gate.md)、`audit/run/m5d/verify_rhi_release.log`、`audit/run/m5d/verify_rhi_debug.log`、`audit/run/m5d/frame_full_release.log`、`audit/run/m5d/evidence_only.log`、`audit/run/m5d/threaded_gate.stderr.log`、`audit/run/m5d/regression_summary.txt`、`audit/run/frame/lead-m5d-frame-release`、`acceptance/m5d-gl-owner-gate.md` |
