# M4 关闭记录 · 多视角与实例准备（2026-12-24）

[计划](../docs/03-plan-and-progress.md) · [验收](../docs/06-verification.md) · [决定](../docs/04-decisions.md) · [M3 记录](m3-scene.md) · [M5a 记录](m5a-rhi-validation.md)

## 运行身份

- 开发线 `codex/multithread-render`；前一通过提交 `b8c6cd6`（M3，`feat(render): 加入只读帧包和增量场景代理`）。M4 提交 `refactor(render): 按视角准备实例与绘制数据`（提交号见 [03 进度表](../docs/03-plan-and-progress.md) 的 M4 行与 git log；本记录随该提交入库）。本次提交同时把此前只在桌面工作副本的 M3 关闭记录与 03/04/05/06 的 M3 内容同步进仓库 `docs/multithread-render/`。
- 构建：MSBuild v143（MSVC 1938），Debug/Release x64，`text2.vcxproj`。M4 最终二进制 SHA-256：Release `CEFD486F6B5FD547A4E64292FA5AD837D0EA1BA0842A604CAF194356C3ADC0C6`，Debug `CAF31195801794122116055065CC454352141E78937D4C9049944DD147F55F7E`（`x64/Release/text2.exe`、`x64/Debug/text2.exe`，与 M5a 功能验证同一构建树）。M4 提交轮仅含 M4 改动的重建二进制：Release `730DD074954C0C957A1AE25C5EA801538B9B695D124834C97CD21BB61F7D8F5E`、Debug `C29B929E13578F0DB506472D88740F7D1F46664E7C8B70A5A11B33B79D00F262`；M4 提交后恢复 M5a 完整共享文件并重建的提交前最终二进制：Release `19F334CDD366DFEEB7F40E99FBF90B5AA624CEED07F1B1303F8180DBE1454875`、Debug `9511FE9D14AA4FF5E5D054EAB749809671D2559C54F858A88FD0BEBDEC83D029`。
- 证据产生时工作树为 `b8c6cd6` + 未提交 M4 改动（见各 manifest 的 `worktree` 字段）；证据先于提交产生，提交由集成人完成后回填 03 表。机器 `LAPTOP-VGABM6H2`。
- 证据目录（`audit/run/frame/`）：f56 实机 `f56-m4-view-dbg2/`（Debug，T10/T11）、`f56-m4-view-rel2/`（Release，T10/T11，二进制 `88B30033F0115473C3414EC863C802705E14A0751F7FD519247633DCFCB3F840`）；集成人复核 `lead-m5-full-release2/`（Release，最终二进制 `CEFD…`，干净全量轮 T01–T13，T10/T11 位于 `<RunId>/Release/single/view/<T10|T11>/`，与 M5a 的 T12/T13 同轮）。每个 case 独立进程，产物为 `{stdout.log,stderr.log,manifest.json}`。中间轮 `f56-m4-view-release`、`f56-m4-view-filter`、`f56-m4-view-evidence` 为开发中间轮，不计入通过证据。提交轮复核：`m4-commit-view-release/`（Release，M4-only 树 `730D…`）、`m4-commit-view-debug/`（Debug，`C29B…`）均 `T10=Ok;T11=Ok`；`lead-m5-final-release/`（Release，最终重建二进制 `19F3…`，全量轮 T01–T13，T10/T11 与 T12/T13 同轮）。
- 回归日志：`audit/run/frame/m4-t06-rel/`（T06 四组合 + compare，Release 中间二进制 `F102BF6C…`）、`audit/run/frame/f56-m4-reg-time/`、`audit/run/frame/f56-m4-reg-scene/`、`audit/run/m4-task54/{instanced-mesh,editor-picking,belt-timing}.log`。

## 修改范围

- 实例准备（纯 CPU）：新增 `renderer/scene/InstancePreparation.h/.cpp`（`.h` 111 行、`.cpp` 186 行；`instanceMatrix`/`instanceMatrixAt` 与旧 `beltRockMatrix` 同式、`prepareInstances`（`compacted=hasCamera && !castShadow`：球体视锥测试、幸存按稳定索引升序；否则 `fullStream` 全量）、`planInstanceUpload`（`clearFrom/clearCount/tailClear/explicitZero`）、`kInstanceVec4PerInstance=3`）。
- 视角准备（纯 CPU）：新增 `renderer/scene/ViewPreparation.h/.cpp`（`.h` 150 行、`.cpp` 409 行；`prepareView`/`prepareFrame`/`prepareFrameInOrder`/`preparedViewDigest`/`preparedFrameDigest`；逐视角 `opaqueIds`/`transparentIds`/`shadowCandidateIds`/`extraOpaqueIndices`/`instanceBatches` 与 `stats`；透明按相机空间 Z 升序排序；instanced 代理代理级不裁剪、无边界保留、`projection==false` 移出颜色列表；`shadowCandidateIds` 只含 `!blend && castShadow` 且不受相机可见性影响；extras 来自 `blocks->opaqueExtraProxies`，空名拒绝；instanceBatches 按 traversal 顺序；负例 `view-not-found`/`invalid-camera`/`instance-source-missing`/`instance-source-malformed`）。
- 上传探针：新增 `renderer/scene/InstanceUploadProbe.h`（32 行；`GL_RUNTIME::instanceUploadAttempts()`/`resetInstanceUploadAttempts()`）；`mesh/instancedMesh.h` 在真实 VBO 上传路径（`uploadVisibleMatrices` 等）计数，供 T10/T11 断言零上传。
- 太阳系实例源拆分：`scene/solar/SolarSystemScene.h/.cpp` 把 `prepareSolarBelt` 拆为 CPU 准备 + 显式上传；删除 `beltRockMatrix` 改用 `InstancePreparation::instanceMatrixAt`；belt 实例源以 `FrozenInstanceSource`/`FrozenUpload` 形态供 view 验证使用。
- 验证：新增 `application/RuntimeFrameViewVerification.h/.cpp`（`.h` 63 行、`.cpp` 1732 行；T10 `runViewCasePrepare`、T11 `runViewCaseInstances`、`runFrameViewVerification`；纯 CPU，无 GL 上下文；`emitFrameCheck`/`emitFrameViewStats`/`emitFrameViewLegacyCounters`）。
- 驱动与工具：`application/RuntimeFramePipelineVerification.h/.cpp` 增加 `viewCase`/`--frame-view-case=`/`view` 模式；`application/RuntimeApplicationEntry.cpp` 在窗口/GL 前分发 view 模式；新增 `tools/view_evidence.psm1`（`Read-FrameViewLog`/`Get-FrameViewRequiredSubchecks`/`Test-FrameViewSubchecks`/`Test-FrameViewCheck`/`Test-FrameViewCase`）、`tools/test_view_evidence.ps1`（45 项自测）；`tools/verify_frame_pipeline.ps1` 增加 `-Modes view`/`-Cases T10,T11`（`Invoke-ViewCase`、主循环分发、`-EvidenceOnly` 自测、`-Fixture`/`-BeltShadows`/`-Execution` 校验）；新增纯 CPU 单测 `tools/test_view_preparation.cpp/.ps1`（667 checks）。
- 项目文件：`text2.vcxproj`、`text2.vcxproj.filters` 登记新增编译单元与头文件。工作副本出现未跟踪 `project.ini`（运行产物，不入提交）。

## 关联 T 号

- T10 view / prepare：`--verify-frame-pipeline=view --frame-view-case=T10`。固定 17 代理包（5 个实例源、3 个 extras、透明、无边界、离屏投影者、空批次等），双视角（A、B 反向相机）准备；断言逐视角稳定 ID 列表、stats、实例批次与矩阵、空批次显式传零、透明同深度稳定、离屏投影者保留阴影候选、无边界保留、extras 不入阴影、视角顺序无关、重复准备稳定、输入不可变、四个负例、探针接线、上传尝试零。
- T11 view / instances：`--frame-view-case=T11`。实例准备/上传分离：compacted/full/no-camera/empty/malformed；upload plan 尾部清零/空/增长/立方体；端到端 belt 夹具（1200 实例、投影开关、0 可见、恢复、阴影+投影关）；948 基线参照；上传探针零。
- 回归：T06（`m4-t06-rel`、`f56-m4-reg-time`）、T07–T09（`f56-m4-reg-scene`）、`--verify-instanced-mesh`、`--verify-editor-picking`、belt timing（`audit/run/m4-task54/*.log`）。
- 单测：`tools/test_view_preparation.ps1`、`tools/test_view_evidence.ps1`。

## 失败记录

- **e41-impl 连续 PI_AI_ERROR**：M4 的 task-54（`SolarSystemScene` 拆分 + `instancedMesh.h` 上传探针）原派给 e41-impl，其三次尝试均以 `PI_AI_ERROR` 结束且未落盘；集成人接手完成（`scene/solar/SolarSystemScene.*`、`mesh/instancedMesh.h`、`renderer/scene/InstanceUploadProbe.h`），并用 `--verify-instanced-mesh`、`--verify-editor-picking`、belt timing 回归（`audit/run/m4-task54/`：instanced-mesh `passed=yes`、editor-picking `passed=yes`、belt `Belt culling: visible 948 / 1200 instances`）。
- **save-p1 首次 PI_AI_ERROR**：task-53（`InstancePreparation`/`ViewPreparation`）首次尝试失败，重派后完成，单测 667 checks 通过。
- **M3 文档未入库**：M3 关闭时只更新了桌面工作副本，仓库 `docs/multithread-render/` 仍为 M2 状态；M4 提交时一并同步（`acceptance/m3-scene.md` 与 03/04/05/06 的 M3 内容）。
- **中间轮**：`f56-m4-view-release`、`f56-m4-view-filter`、`f56-m4-view-evidence` 为 f56 开发中间轮，不计入通过证据；以 `f56-m4-view-dbg2`/`f56-m4-view-rel2` 与集成人 `lead-m5-full-release2` 为准。
- **T02 偶发截图差异（M5 轮发现）**：`lead-m5-full-release` 全量轮 T02 `TraceOffMismatch`——仅 control 捕获（关追踪）与 M1 基线差 2,568 px（bbox 8,6–1267,710），差异集中在 inspector 面板底边 3 行（708–710）的蓝色渐变；trace-on 哈希与 M1 相同，单独复跑 `lead-m5-t02-rerun` 与干净全量轮 `lead-m5-full-release2` 均 Ok。判定为既有的 UI 面板边缘偶发差异（Debug 构建与单测并发负载下），与 M4/M5a 改动无关；未改阈值，保留记录待 M6 UI 冻结时根治（详见 [M5a 记录](m5a-rhi-validation.md)）。

## 成功记录

- **单元测试（纯 CPU，g++）**：
  - `tools/test_view_preparation.ps1` → `View preparation test: checks=667 passed=yes`；`test_view_preparation exit=0 passed=yes`（`audit/run/test_view_preparation.log`）。
  - `tools/test_view_evidence.ps1` → `view evidence self-test passed=yes`（45 项正/负用例）。
- **T10（Debug `f56-m4-view-dbg2`、Release `f56-m4-view-rel2`、集成人 `lead-m5-full-release2` 复核）**：通过，`Frame verification Ok - T10/view/prepare execution=single subchecks=22 stats=prepare legacy=zero`，exit 0、stderr 0 字节。22 子项全 yes：
  - `fixed-packet-applied`：`applied=yes phase=none reason=none appliedSeq=1 fullApplies=1 proxies=17 views=2 instanceSources=5 extras=3`。
  - `view-a-lists`：`opaque=1,3,9,10,11,15 transparent=4,14,5,16,17 shadow=1,2,8,9,11,12 extras=0,2`。
  - `view-b-lists`：`opaque=2,9,10,11,15 transparent=7,6,16,17,14 shadow=1,2,8,9,11,12 extras=0,2`。
  - `view-a-stats`：`tested=10 rejected=4 unbounded=9 notProjected=2 opaque=6 transparent=5 shadowCandidates=6 extras=2 extraRejected=1 instanceProxies=5 testedInstances=13 culledInstances=3 visibleInstances=10`。
  - `view-b-stats`：`tested=10 rejected=5 unbounded=9 notProjected=2 opaque=5 transparent=5 shadowCandidates=6 extras=2 extraRejected=1 instanceProxies=5 testedInstances=13 culledInstances=3 visibleInstances=10`。
  - `view-a-instances`/`view-b-instances`：`batches=101:C:4/v2/t4/c2;102:F:4/v4/t4/c0;103:F:3/v3/t3/c0;105:C:2/v1/t2/c1;106:C:0/v0/t0/c0 matrices=parity`。
  - `empty-batch-explicit-zero`：`batchKey=106 instanceCount=0 visible=0 plan=V0 clearFrom=0 clearCount=4 tailClear=yes explicitZero=yes`。
  - `transparent-tie-stable`：`tie={16,17} orderA=1 orderB=1 orderABack=1 orderBBack=1 orderRepeat=1`。
  - `offscreen-caster-shadow`：`id=8 shadowA=kept opaqueA=absent rejectedA=4 rejectedB=5`。
  - `unbounded-kept`：`id=9 inOpaqueA=yes inOpaqueB=yes unboundedA=9 unboundedB=9`。
  - `extras-not-shadow`：`extras=0,2 extraRejected=1 shadowA=1,2,8,9,11,12 shadowB=1,2,8,9,11,12`。
  - `order-invariance`：`orderAB=A:9baf2f3f44cfda98,B:67b29dec6125c271 orderBA=A:9baf2f3f44cfda98,B:67b29dec6125c271 frameDigestOrderSensitive=yes`。
  - `repeat-prepare-stable`：`frameDigest=92916091b2451831 repeatDigest=92916091b2451831 sameAsFirst=yes`。
  - `inputs-immutable`：`packetBefore=0637732e9b83e62e packetAfter=0637732e9b83e62e blocksBefore=e6a3b4cf9eeb51a3 blocksAfter=e6a3b4cf9eeb51a3 sceneBefore=eba9295886a3aebb sceneAfter=eba9295886a3aebb`。
  - `negative-view-not-found`：`ok=no reason=view-not-found`；`negative-invalid-camera`：`ok=no reason=invalid-camera`；`negative-instance-source-missing`：`ok=no reason=instance-source-missing detail=105`；`negative-instance-source-malformed`：`ok=no reason=instance-source-malformed detail=instances:105: instance-source-malformed`。
  - `probe-wiring`：`start=0 afterRecord=1 afterReset=0`；`upload-probe-zero`：`uploadAttempts=0`；`legacy-sync-violations-zero`：`legacySyncViolations=0 uploadAttempts=0 glContextCreated=0 syncPathInvocations=0`。
  - `FrameViewStats case=prepare proxies=17 views=2 instanceBatches=10 visibleInstances=20 baselineVisibleInstances=0 uploadAttempts=0 legacySyncViolations=0`；`FrameViewLegacyCounters uploadAttempts=0,legacySyncViolations=0,glContextCreated=0`。
- **T11（同上）**：通过，`Frame verification Ok - T11/view/instances execution=single subchecks=24 stats=instances legacy=zero`，exit 0、stderr 0 字节。24 子项全 yes：
  - `instance-compacted-order`：`compacted=yes fullStream=no count=8 visible=0,1,3,5 tested=8 culled=4`。
  - `instance-matrix-parity`：`visible=0,1,3,5 matrices=4 formula=instanceMatrixAt(time=4.000000) bitEqual=yes`。
  - `instance-culled-subset`：`visible=0,1,3,5 culled=2,4,6,7 sphereMatch=yes nearPlaneKept=5 farCulled=6 lateralCulled=7`。
  - `instance-full-stream`：`compacted=no fullStream=yes visible=0,1,2,3,4,5,6,7 tested=8 culled=0 matricesParity=yes`；`instance-no-camera-full` 同上。
  - `instance-empty-explicit-zero`：`emptyCount=0 visible=0 plan(4,empty)=V0 clearFrom=0 clearCount=4 explicitZero=yes plan(4,4visible)=V4 tailClear=no`。
  - `instance-malformed-rejected`：`ok=no error=instance-source-malformed values=5`。
  - `upload-plan-tail-clear`：`prev5->3:V3 clearFrom=3 clearCount=2 tailClear=yes prev4->4:tailClear=no`；`upload-plan-empty`：`prev0->empty:V0 explicitZero=yes tailClear=no clearFrom=0 clearCount=0`；`upload-plan-grow`：`prev2->4:V4 tailClear=no clearFrom=0 clearCount=0 explicitZero=no`；`upload-plan-cube`：`visible=0,1,2,3 tested=6 culled=2 plan(6->4):clearFrom=4 clearCount=2 tailClear=yes matricesParity=yes`。
  - `view-compacted-belt`：`700:700:C:1200/v900/t1200/c300 ; 703:703:C:1200/v900/t1200/c300 visibleRange=0..899 matricesParity=yes`；`view-full-stream-belt`：`701:701:F:1200/v1200/t1200/c0 matricesParity=yes`；`view-no-camera-belt`：`projectionOffShadowCaster 701:701:F:1200/v1200/t1200/c0 matricesParity=yes`；`view-empty-batch-belt`：`702:702:C:0/v0/t0/c0 plan(prev1200,empty):V0 clearFrom=0 clearCount=1200 explicitZero=yes tailClear=yes`；`view-malformed-belt`：`ok=no reason=instance-source-malformed detail=instances:703: instance-source-malformed`。
  - `end-to-end-baseline`：`opaque=1,2,3,4,5 transparent= shadow=2,5 extras=0 tested=1 rejected=0 unbounded=5 notProjected=0 opaque=5 transparent=0 shadowCandidates=2 extras=1 extraRejected=0 instanceProxies=4 testedInstances=3600 culledInstances=600 visibleInstances=3000 batches={700:C:1200/v900/t1200/c300;701:F:1200/v1200/t1200/c0;702:C:0/v0/t0/c0;703:C:1200/v900/t1200/c300}`。
  - `end-to-end-projection-off`：`opaque=2,3,5 transparent= shadow=2,5 extras=0 tested=1 rejected=0 unbounded=5 notProjected=2 opaque=3 transparent=0 shadowCandidates=2 extras=1 extraRejected=0 instanceProxies=2 testedInstances=1200 culledInstances=0 visibleInstances=1200 batches=701:F:1200/v1200/t1200/c0;702:C:0/v0/t0/c0`。
  - `end-to-end-zero-visible`：`opaque=1,2,3,4,5 transparent= shadow=2,5 extras=0 tested=1 rejected=0 unbounded=5 notProjected=0 opaque=5 transparent=0 shadowCandidates=2 extras=1 extraRejected=0 instanceProxies=4 testedInstances=0 culledInstances=0 visibleInstances=0 batches={700:C:0/v0/t0/c0;701:F:0/v0/t0/c0;702:C:0/v0/t0/c0;703:C:0/v0/t0/c0}`。
  - `end-to-end-restore`：`digestBaseline=62899724e7870105 digestRestored=62899724e7870105 identical=yes`。
  - `end-to-end-shadow-projection-off`：`opaque=1,3,4,5 transparent= shadow=2,5 extras=0 tested=1 rejected=0 unbounded=5 notProjected=1 opaque=4 transparent=0 shadowCandidates=2 extras=1 extraRejected=0 instanceProxies=4 testedInstances=3600 culledInstances=600 visibleInstances=3000 batches=700:C:1200/v900/t1200/c300;701:F:1200/v1200/t1200/c0;702:C:0/v0/t0/c0;703:C:1200/v900/t1200/c300`。
  - `baseline-visible-instances-948`：`baselineVisibleInstances=948 source=M0-belt-timing-reference T11BaselineVisibleInstances=3000`。
  - `upload-probe-zero`：`uploadAttempts=0`；`legacy-sync-violations-zero`：`legacySyncViolations=0 uploadAttempts=0 glContextCreated=0 syncPathInvocations=0`。
  - `FrameViewStats case=instances proxies=5 views=5 instanceBatches=4 visibleInstances=3000 baselineVisibleInstances=948 uploadAttempts=0 legacySyncViolations=0`。
- **回归**：
  - T06：`m4-t06-rel`（Release，中间二进制 `F102…`，T06 四组合 exact/smooth × impact/escape + compare 全 Ok，exit 0，17:59–18:00）；`f56-m4-reg-time`（Release，f56 二进制 `88B3…`，T04–T06 Ok）。
  - T07–T09：`f56-m4-reg-scene`（Release，`T07=Ok;T08=Ok;T09=Ok`）。
  - `--verify-instanced-mesh`：`Instanced mesh stats: ... passed=yes`（含 `directUploadMatchesLegacy=yes`、`tailClearsStaleSlots=yes`、`directShrinkClearsTail=yes`、`directEmptyClearsUpload=yes` 等）。
  - `--verify-editor-picking`：`Editor pick stats: ... passed=yes`（`instancedStableIndex=yes`、`instanceOverflowRejected=yes`、`instanceEpoch=yes`、`instanceRevision=yes`）。
  - belt timing：`Solar system stats: ... belt=1200 ...`、`Belt culling: visible 948 / 1200 instances`、`Runtime verification capture written: out/solar_system_belt_timing_verification.ppm`。
  - 提交前最终重建二进制全量 Release 轮 `lead-m5-final-release`（`19F3…`）：`Frame verification Ok - T01=Ok;T02=Ok;T03=Ok;T04=Ok;T05=Ok;T06=Ok;T07=Ok;T08=Ok;T09=Ok;T10=Ok;T11=Ok;T12=Ok;T13=Ok`（exit 0；T10/T11 复核 Ok，详见 [M5a 记录](m5a-rhi-validation.md)）。M4-only 提交轮 `m4-commit-view-release`（`730D…`）/`m4-commit-view-debug`（`C29B…`）均 `T10=Ok;T11=Ok`。
- 干净全量 Release 轮 `lead-m5-full-release2`（M5a 功能验证轮二进制 `CEFD…`）：`Frame verification Ok - T01=Ok;T02=Ok;T03=Ok;T04=Ok;T05=Ok;T06=Ok;T07=Ok;T08=Ok;T09=Ok;T10=Ok;T11=Ok;T12=Ok;T13=Ok`（M4 的 T10/T11 与 M5a 的 T12/T13 同轮复核；详见 [M5a 记录](m5a-rhi-validation.md)）。

## 与计划的差异和决定（详见 [04 D10](../docs/04-decisions.md)）

- **接入形态：纯 CPU 影子验证，不改旧绘制路径**。`prepareView`/`prepareFrame` 与 `InstancePreparation` 作为独立模块落盘，由 `--verify-frame-pipeline=view` 在窗口/GL 前驱动；计划 M4 文件列表中的 `renderer/RenderQueue.cpp`、`renderer/VisibilityView.h`、`renderer/renderer.cpp` 未修改；真实绘制接管留到 M6。`SolarSystemScene` 的 belt 实例准备与上传已拆分，但旧路径仍走显式上传（上传探针在旧路径会非零，T10/T11 的零上传只针对 view 验证链路）。
- **实例可见性口径**：compacted 仅用于 `hasCamera && !castShadow` 的实例代理（球体视锥测试，幸存按稳定索引升序）；`castShadow` 或无相机时用 fullStream 全量（阴影候选不裁剪）。T11 `end-to-end-baseline` 的 `visibleInstances=3000` 是 4 个实例代理（1200+1200+0+1200 测试、900+1200+0+900 可见）合计，与 M0 belt-timing 的 `948/1200` 不是同一口径；948 仅作参照常量（`baseline-visible-instances-948`）。
- **透明排序与阴影候选**：透明按相机空间 Z 升序排序（同深度 `{16,17}` 稳定）；`shadowCandidateIds` 只含 `!blend && castShadow` 且不受相机可见性影响；extras 永不入阴影候选；无边界体保留（`unbounded` 计数）。
- **未改 M3 契约**：`engine/frame/FramePacket.h`、`renderer/scene/RenderScene.*`、`application/RuntimeFrameExtraction.*` 在 M4 未修改；M4 只新增 `InstancePreparation`/`ViewPreparation` 与 `InstanceUploadProbe.h`，并改 `SolarSystemScene`/`instancedMesh.h` 的实例准备与上传探针。
- **证据使用提醒**：`view_evidence.psm1` 单独 `Import-Module` 时同样依赖 `verify_frame_pipeline.ps1` 的公共函数；`test_view_evidence.ps1` 自带 stub 通过 45 项。

## 复现

```
tools\verify_frame_pipeline.ps1 -Configuration Release -SkipBuild -Modes view -RunId <RunId>-view
tools\verify_frame_pipeline.ps1 -Configuration Debug -SkipBuild -Modes view -RunId <RunId>-view
tools\verify_frame_pipeline.ps1 -Configuration Release -SkipBuild -Cases T10,T11 -RunId <RunId>-view
tools\test_view_preparation.ps1
tools\test_view_evidence.ps1
```

单 run 直接入口（在 `audit\run` 下）：`..\..\x64\Release\text2.exe --verify-frame-pipeline=view --frame-view-case=T10 --frame-run-id=<id> --render-execution=single --frame-trace=off --project=.`。`-Modes view` 的 runId 由驱动拼装成 `<RunId>/<Config>/single/view/<Txx>` 目录。

## 未测项与限制

- T10/T11 为纯 CPU 结构断言，无 GL 上下文、无截图；不构成性能或帧率结论。
- 真实绘制路径（`renderer.cpp`/`RenderQueue`/`VisibilityView`）未接入 `prepareView`；旧路径仍用 `SolarSystemScene` 显式上传；M4 不改变默认渲染。
- 948 为 M0 参照常量，不是 T11 的通过条件（T11 自身可见 3000）。
- T12–T14、T15–T24 未在 M4 做（M5a 的 T12/T13 见 [M5a 记录](m5a-rhi-validation.md)）。
- 固定图像基线未涉及。
