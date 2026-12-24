# M3 关闭记录 · 只读帧包与增量场景代理（2026-12-24）

[计划](../docs/03-plan-and-progress.md) · [验收](../docs/06-verification.md) · [决定](../docs/04-decisions.md) · [M2 记录](m2-frame-time.md)

## 运行身份

- 开发线 `codex/multithread-render`；前一通过提交 `4ea1dbe`（M2，`feat(frame): 分离世界模拟与流星表现采样`）。M3 提交 `b8c6cd6`（`feat(render): 加入只读帧包和增量场景代理`，19 files +8092 / −22；提交号见 [03 进度表](../docs/03-plan-and-progress.md) 的 M3 行与 git log）。
- 构建：MSBuild v143（MSVC 1938），Debug/Release x64，`text2.vcxproj`。M3 最终二进制 SHA-256：Release `DD237464BAEEC0C558E1287D0986E01F2F18021AC1C5718AD643958FB13548BC`，Debug `303A23B120BA41C53F90AC330118F1B1EB2494C81CF2B7E065021B4A053DC35B`（`x64/Release/text2.exe` 02:06:11、`x64/Debug/text2.exe` 02:05:50）。
- 证据产生时工作树为 `4ea1dbe` + 未提交 M3 改动（见各 manifest 的 `worktree` 字段）；证据先于提交产生，提交由集成人完成后回填 03 表。机器 `LAPTOP-VGABM6H2`。
- 证据目录（`audit/run/frame/`）：Debug `m3-scene-debug-final/`、Release `m3-scene-release-final/`（f56 实机）；集成人复核 `lead-m3-scene-release/`、`lead-m3-scene-debug/`（02:17，`-SkipBuild`，2.4 s / 2.8 s，exit 0）。每个 case 独立进程，产物在 `<RunId>/<Config>/single/scene/<T07|T08|T09>/{stdout.log,stderr.log,manifest.json}`。中间轮 `m3-scene-debug-1` 已作废。原始日志不入 Git。
- 回归日志：`audit/run/m3-reg-world-authority.log`、`audit/run/m3-reg-world-authority-perf.log`（Release exe 02:06:11）。

## 修改范围

- 只读帧包：新增 `engine/frame/FramePacket.h`（C03 `FramePacket`/`ViewPacket`/`ViewCameraData`/`FrameBlocks`/`RenderProxy`/`FrozenInstanceSource`/`FrozenUpload` 与 packet/scene 摘要；消歧头、定长数组与 `std::shared_ptr<const Block>` 切片；`packetDigestSceneInto(h, delta)` 等摘要函数）。
- RT 侧代理：新增 `renderer/scene/RenderScene.h`、`renderer/scene/RenderScene.cpp`（702 行；代理集合 `apply/clear/list/find/summary`；`sceneEpoch`/`generation`/全量导出计数；增删改与摘要、ID 复用防护、整批验证/原子拒绝、失败不破坏旧状态）。
- GT 导出与冻结：新增 `application/RuntimeFrameExtraction.h`、`application/RuntimeFrameExtraction.cpp`（495 行；`ProjectedNode`/`FrameExtractionResult`/`extractFrame`/`prepareFrame`/`freeze`；全量与增量包、父子依赖、共享材质、版本与序号、尾部校验、空包、失败保持旧水位）。
- 验证：新增 `application/RuntimeFrameSceneVerification.h/.cpp`（2320 行；T07 `runSceneCaseFreeze` :610、T08 `runSceneCaseDelta` :953、T09 `runSceneCaseIdle` :1932、`runFrameSceneVerification` :2293；`emitFrameCheck` :106、`legacyCountersZero` :116）。走真实 `RuntimeFrameExtraction::freeze` + `PublicationStub`（M3 的不依赖并发的发布水位测试替身）+ `RenderScene::apply` + `EditorDocument` 四计数；scene 模式在窗口/GL 前分发，无 GL 上下文。
- 驱动与工具：`application/RuntimeFramePipelineVerification.h/.cpp` 增加 `request()` 访问器与 `scene` 模式（`--verify-frame-pipeline=scene`、`--frame-scene-case=T07|T08|T09`）；`application/RuntimeApplicationEntry.cpp` 分发；新增 `tools/scene_evidence.psm1`（`Get-FrameSceneRequiredSubchecks` :37、`Read-FrameSceneLog` :44、`Test-FrameSceneSubchecks` :167、`Test-FrameSceneCheck` :197、`Test-FrameSceneCase` :226）、`tools/test_scene_evidence.ps1`（36 个正/负用例）；`tools/verify_frame_pipeline.ps1` 增加 `-Modes scene`/`-Cases T07,T08,T09`（`Invoke-SceneCase` :681、主循环分发 :831；`-Execution threaded`、`-Fixture editor`、`-BeltShadows`、`-Cases T10` 等负例 exit 2 且不建 run 目录；校验失败 1、超时 3）。
- 纯 CPU 单测：新增 `tools/test_render_scene.cpp/.ps1`（RenderScene，463 checks）、`tools/test_frame_extraction.cpp/.ps1`（FrameExtraction，702 checks）、`tools/test_scene_evidence.ps1`（36 用例）。
- 项目文件：`text2.vcxproj`、`text2.vcxproj.filters` 登记 M3 新编译单元与头文件。工作副本出现未跟踪 `project.ini`（运行产物，不入提交）。

## 关联 T 号

- T07 scene / freeze：`--verify-frame-pipeline=scene --frame-scene-case=T07`。固定 5 节点场景：单字段切片、冻结旧摘要、别名防护、切片延迟释放、新包全量对照、旧路径计数为零。
- T08 scene / delta：`--frame-scene-case=T08`。6 节点场景、12 帧：父移动、共享材质、删除重建、重建稳定、过期版本/键、序号缺口、尾部无效句柄与 NaN、冻结后修改原对象、取消后复用序号、空包、新 epoch 全量恢复、旧 epoch 忽略、旧路径计数为零。
- T09 scene / idle：`--frame-scene-case=T09`。编辑器夹具 128 节点、300 帧静止后移动叶并回滚：冷首帧全量、静止仅一次全量、299 空包、静止无增删改、序号单调、内容摘要稳定、叶移动/回滚、无旧路径归档、旧路径计数为零。
- 回归：`--verify-world-authority`、`--verify-world-authority-perf`（Release）。
- 单测：`tools/test_render_scene.ps1`、`tools/test_frame_extraction.ps1`、`tools/test_scene_evidence.ps1`（均 Debug 配置，g++ 纯 CPU）。

## 失败记录

- **`m3-scene-debug-1` 作废**：f56 开发中间轮，由 `m3-scene-debug-final` 取代；不计入通过证据。
- **接口联调阶段**：三个模块（`FramePacket.h`/`RenderScene`/`RuntimeFrameExtraction`）由三位实现者并行落盘，集成人先用独立探针 `%TEMP%\m3_probe.cpp`（v3，`M3 PROBE: ALL OK`）核对头文件契约与全量/增量/空包/回滚语义，并修正了摘要函数中的移位强转与 `packetDigestSceneInto` 包装，再放行到验证器。探针与工作副本均不作为交付证据，仅用于提前发现契约偏差。
- **T05/T06 的 M2 遗留问题**已在 M2 关闭前修复（`RuntimeVerificationFrameCaptureLifecycle.cpp` 的 captureFrame 条件、T05 `TestEjectionProvider` 样本发到 stop tick）；M3 未重跑 time 模式，M4 的 T06 回归覆盖其未被 M3 破坏。
- **证据使用提醒**：`tools/scene_evidence.psm1` 单独 `Import-Module` 时找不到 `Test-FrameSubchecks` 属正常（需 `verify_frame_pipeline.ps1` 上下文或点源）；psm1 内 `[IO.File]::ReadAllLines(相对路径)` 依赖调用方 PWSH 当前目录，须在 `audit\run` 下运行或传绝对路径。

## 成功记录

- **单元测试（纯 CPU，Debug）**：
  - `tools/test_render_scene.ps1` → `RenderScene tests: 463 checks, 0 failures`；`test_render_scene exit=0 passed=yes`（6 s）。
  - `tools/test_frame_extraction.ps1` → `FrameExtraction tests passed (702 checks)`；`test_frame_extraction exit=0 passed=yes`（8 s；日志中 `apply rejected at line 1018: reason=full-in-existing-epoch` 为负例预期拒绝）。
  - `tools/test_scene_evidence.ps1` → `scene evidence self-test passed=yes`（36 个正/负用例，1 s）。
- **T07（Debug `m3-scene-debug-final`、Release `m3-scene-release-final`，集成人复核 `lead-m3-scene-*`）**：通过，`Frame verification Ok - T07/freeze execution=single subchecks=6 stats=freeze legacy=zero`，exit 0、stderr 0 字节、manifest `expectedFrames=2`。6 子项全 yes：
  - `single-field-slice`：切片 `camera.eyeWorld` 后 `sliceDiff=camera.eyeWorld,digestChanged=yes,headerDigestSame=yes,viewDigestChanged=yes,blocksDigestSame=yes,sceneDeltaDigestSame=yes,sliceSceneChanges=5`。
  - `frozen-old-summary`：冻结后旧摘要 `digest=8a61316a60f81b13`、camera=`2,3,5,fov60`、light=`1.2/0.2/2.5`、blocks=`v1_ready/rev1/worldRev1`、header=`10.5/tick10/gen10/in101`、proxies=`5gen1` 保持不变。
  - `aliasing`：`blocksOwnerCount=1,privateCopy=yes,text=v1_ready,digestKept=yes`。
  - `deferred-release`：`slices=3,firstSecondEqual=yes,aliveBeforeLastConsume=yes,releasedAfterLastConsume=yes`，签名 `digest=8a61316a60f81b13|blocks=377fe1e4620d2278|text=v1_ready|capture=captures/v1|eye=2,3,5|fov=60|proxies=5|firstWorldX=0`。
  - `new-packet`：新包 `digestChanged=yes,header=11.0/tick20/gen11,camera=3.5,3.25,5/fov72,lights=1.6/0.35/2pts,post=1.25/mode2/bloomOff,blocks=v2_edited/rev2/worldRev21`；增量 `changes=4/keys=1+2+3+5/masks=8,masks=0x8/0xf/0xb/0xb`；应用 `inc/5proxies/updates4`、`applyParts=sumok/p1ok/p2ok/p3ok/p4ok/p5ok`、`firstSceneOk=yes`。
  - `legacy-counters-zero`：`worldStage=0,worldPublish=0,worldVersion=0,docFullExport=0`。
  - `FrameSceneStats case=freeze nodes=5 frames=2 fullApplies=1 deltaApplies=1 emptyDeltas=0 creates=5 updates=4 removes=0`。
- **T08（同上）**：通过，`T08/delta execution=single subchecks=14 stats=delta legacy=zero`，exit 0、stderr 0 字节、manifest `expectedFrames=12`。14 子项全 yes（13 必需 + 额外 `recreate-stable`）：
  - `parent-move`：父 10 移动带动子 11/12，`updates=3,keys=10+11+12,masks=0x3/0x3/0x3,world10=1,3,0,world11=1,5,0,world12=1,5,3,childrenUpdated=yes,appliedSeq=2,appliedUpdates=3,digestChanged=yes`。
  - `shared-material`：共享材质只更新一次 `updates=3,keys=10+11+12,mask=0x8,material=1/1,version=2,flags=5,unrelatedNode20Kept=yes,appliedSeq=3,appliedUpdates=6`。
  - `delete-recreate`：`changes=2,removeKey=30/1,removeMask=0,createKey=30/2,createMask=0x7ff,generation=2,newWorld=-6,1,0,newMesh=8/1,newMaterial=4/1,oldLookup=none,byIdentity=30/2,appliedSeq=4,creates=7,updates=6,removes=1`。
  - `recreate-stable`：无增量时 `changes=0,kind=none,generation=2,key=30/2,lookupOld1=none,lookupOld3=none,appliedSeq=5,emptyDeltas=1,creates=7,updates=6,removes=1,visited=6,digestUnchanged=yes`。
  - `stale-version`/`stale-key`/`base-seq-gap`/`invalid-tail`：分别 `faulted=yes,stateUnchanged=yes,appliedSeq=6,digestUnchanged=yes,rejected=yes`；`invalid-tail` 覆盖 `tailNaNTransform:invalid-value/values` 与 `tailMeshHandle:invalid-handle/values` 两条。
  - `changed-after-freeze`：`serial1=1,afterFreezePending=1,publish41Pending=1,cleared41=1,serial2=2,publish42Pending=0,cleared42=2,frame41Changes=1,frame41MeshVersion=4,frame42Changes=1,frame42MeshVersion=5,reissuedFull=no,appliedSeq=9`。
  - `cancel`：`abandonedFrame=43,abandonedSeq=10,extractionNotified=yes,notificationCleared=no,frame43DeltaChanges=1,frame43MaterialVersion=9,reservationReleased=yes,reusedSeq=10,frame44Key=21/1,frame44Changes=1,abandonedNeverApplied=yes,staleEditLeaked=no,publishedSeq=10,publishedFrame=44,appliedSeq=10`。
  - `empty-delta`：`changes=0,kind=none,baseSeq=10,nextSeq=11,publicationSeq=11,appliedSeq=11,lastFrameId=45,emptyDeltas=2,deltaApplies=10,fullApplies=1,digestUnchanged=yes,visited=6,extEmptyPackets=2`。
  - `new-epoch-recovery`：`bogus1=base-seq-gap/sequence,bogus2=epoch-faulted/epoch,faulted=yes,faultReason=epoch-faulted,appliedSeq=11,rejected=2,digestUnchanged=yes,newEpoch=2,fullPacket=yes,creates=6,allGen=1,oldEpochLookups=none,byIdentity30=2/30/1,node12MaterialVersion=3,flags=5,appliedSeq=1,fullApplies=2`。
  - `stale-epoch-ignored`：`reason=stale-epoch/epoch,faulted=no,appliedSeq=1,lastFrameId=48,sceneEpoch=2,rejected=3,digestUnchanged=yes,node10Version=2,node10Flags=5,oldEpochLookup=none,listSame=yes`。
  - `legacy-counters-zero`：四计数全 0。
  - `FrameSceneStats case=delta nodes=6 frames=12 fullApplies=2 deltaApplies=10 emptyDeltas=2 creates=13 updates=11 removes=1`。
- **T09（同上）**：通过，`T09/idle execution=single subchecks=9 stats=idle legacy=zero`，exit 0、stderr 0 字节、manifest `expectedFrames=302`。9 子项全 yes（8 必需 + 额外 `idle-leaf-move`）：
  - `cold-first-frame-builds-only-what-needed`：`coldFrames=1,coldVisited=128,nodeCount=128,coldCreates=128,coldUpdates=0,coldRemoves=0,coldChanges=128,changesKey=1..128/1,mask=0x7ff,keyOrderAscending=yes,fullPacket=yes,blocksAttached=yes,digestNonZero=yes`。
  - `idle-only-one-full`/`idle-empty-299`/`idle-no-changes`/`idle-seq-monotonic`/`idle-content-stable`：`fullApplies=1,totalFrames=300,extFullPackets=1,fullPacketCreates=128`；`emptyDeltas=299,deltaApplies=299,extEmptyPackets=299`；`creates=128,updates=0,removes=0,extCreates=128,extUpdates=0,extRemoves=0,firstChangeCount=128,idleChanges=0`；`appliedSeq=300,lastFrameId=300,seqFrames=300,publishedSeq=300,publishedFrame=300,baseSeqNext=ok,baseSeqLast=299`；`digest=efdd567ec0057dd1,stableFrames=300,computeMatch=yes,nodeCount=128,uniqueDigests=1`。
  - `idle-leaf-move`（额外，帧 301/302）：`leaf=128,leafTraversalOrder=127,leafBeforeX=34.25,leafAfterX=35.25,moveChanges=1,moveMask=0x3,moveKey=128/1,extVisited=128,appliedSeq=301,updates=1,othersUnchanged=yes,digestChanged=yes,rollbackChanges=1,rollbackOrder=302,appliedSeq=302,updates2=yes,digestRestored=yes,proxyCount=128`。
  - `idle-no-archives`/`legacy-counters-zero`：四计数全 0、`archives=0,idleFullExports=0`。
  - 注意：`FrameSceneStats case=idle ... frames=300 ...` 在 300 帧 idle 循环结束时打印；随后帧 301（叶移动）与帧 302（回滚）由 `idle-leaf-move` 覆盖，manifest `expectedFrames=302`，`appliedSeq` 终值 302。
- **world-authority 回归（Release）**：`--verify-world-authority` exit 0：editor/render/document/integration/session 各 `passed=yes`，`World authority integration stats: ... stateChecks=77/77, passed=yes`。
- **world-authority perf 回归（Release）**：`--verify-world-authority-perf` exit 0：`idleFrames=300, sceneNodes=128, visitedNodes=38400, childListCopies=38700, idleStageDelta=0, idlePublishDelta=0, idleVersionDelta=0, idleFullExports=0, recordUsMean=64.283333, rebuildStageDelta=1, rebuildPublishDelta=1, rebuildVersionDelta=1, postSnapshotFullExports=1, passed=yes`。
- **驱动全套**：`tools\verify_frame_pipeline.ps1 -Configuration Release -SkipBuild -Modes scene -RunId lead-m3-scene-release` → `Frame verification Ok - T07=Ok;T08=Ok;T09=Ok`，exit 0（2.4 s）；Debug 同命令 `lead-m3-scene-debug` exit 0（2.8 s）。

## 与计划的差异和决定（详见 [04 D09](../docs/04-decisions.md)）

- **接入形态：纯 CPU 影子验证，不改旧运行时循环**。计划 M3 文件列表中的 `RuntimeFrameRunner.cpp`、`RuntimeFrameRenderResourceAdapter.cpp`、`VfxSession.h`、`tools/sceneSetup/WorldSceneBuilder.cpp`、`mesh/mesh.cpp` 在 M3 未修改；`RuntimeFrameExtraction` 与 `RenderScene` 作为独立可测模块落盘，由 `--verify-frame-pipeline=scene` 在窗口/GL 前驱动（真实 `RuntimeFrameExtraction::freeze` + `PublicationStub` + `RenderScene::apply` + `EditorDocument`），旧运行时帧循环与渲染绘制保持原样（`legacy-counters-zero` 只表示该验证链路不走旧路径重导出，生产默认仍是旧路径）。真实运行时的影子并行对照与生产切换留到后续里程碑（M6/M7）。
- **影子对照口径**：T07 `new-packet` 以同一 GT 冻结包应用后的 RT 代理逐项对照期望值（world/网格/材质/版本/掩码/摘要）；T09 `idle-content-stable` 以逐帧重算对照 `computeMatch=yes`；T08 以旧查找必须不存在（`oldLookup=none`、`lookupOld1=none`、`oldEpochLookups=none`）与状态摘要不变来证明没有旧 ID 别名。未在 `RuntimeFrameRunner` 内并行跑新旧两套列表。
- **发布水位替身**：`PublicationStub` 为不依赖并发的 M3 测试替身（计划：M7 替换为真实 Lease）。`RenderScene` 的 generation/epoch 规则由 T08 的 `delete-recreate`、`new-epoch-recovery`、`stale-epoch-ignored` 固定。
- **T08/T09 额外子项**：除 06 列出的必需子体外，验证器还固定了 `T08/recreate-stable`、`T09/idle-leaf-move`、`T09/idle-no-archives` 等观察；`FrameSceneStats` 的 `frames` 只统计到 300 帧 idle 循环（manifest `expectedFrames=302` 包含叶移动与回滚两帧）。
- **`-Modes` 校验**：`verify_frame_pipeline.ps1` 的 `-Modes` 是手写字符串校验而非 `ValidateSet`，scene 模式下拒绝 `-Execution threaded`、`-Fixture editor`、`-BeltShadows` 等不适用组合（exit 2），不建 run 目录；T10 尚未实现时 `-Cases T10` 拒绝。
- **旧路径计数**：T07/T08/T09 均要求 `worldProjectionStage=0,worldProjectionPublish=0,worldProjectionVersion=0` 且 `EditorDocument::fullExportCount=0`；这是验证链路不走旧导出的断言，不代表旧路径被禁用。

## 复现

```
tools\verify_frame_pipeline.ps1 -Configuration Release -SkipBuild -Modes scene -RunId <RunId>-scene
tools\verify_frame_pipeline.ps1 -Configuration Debug -SkipBuild -Modes scene -RunId <RunId>-scene
tools\verify_frame_pipeline.ps1 -Configuration Release -SkipBuild -Cases T07,T08,T09 -RunId <RunId>-scene
tools\test_render_scene.ps1
tools\test_frame_extraction.ps1
tools\test_scene_evidence.ps1
```

单 run 直接入口（在 `audit\run` 下）：`..\..\x64\Release\text2.exe --verify-frame-pipeline=scene --frame-scene-case=T09 --frame-run-id=<id>-idle --render-execution=single --frame-trace=off --project=.`。场景证据校验：`Import-Module tools\scene_evidence.psm1; Test-FrameSceneCase ...`（在 `verify_frame_pipeline.ps1` 的调用上下文内使用；单独使用时需先点源脚本以取得 `Test-FrameSubchecks`）。`-Modes scene` 的 runId 由驱动拼装成 `<RunId>/<Config>/single/scene/<Txx>` 目录。

## 未测项与限制

- T01–T06 未在 M3 重跑（M4 的 T06 回归覆盖 M3 未破坏 time 模式）；T10 及以后未做。
- 真实并发（T15–T17）、真实 Lease、独立 RT、设备上传与 GL 路径未在 M3 接入；`PublicationStub` 为测试替身。
- 影子对照发生在验证驱动链路内，不是 `RuntimeFrameRunner` 生产循环；`RenderScene` 尚未接管绘制。
- T09 的 `FrameSceneStats` 只覆盖 300 帧 idle 循环；叶移动/回滚两帧仅以 `idle-leaf-move` 子断言与 manifest `expectedFrames=302` 覆盖。
- 数据不构成性能或帧率结论；`world-authority-perf` 仅作未退化回归。
- 固定图像基线未涉及（T07–T09 为纯 CPU 结构断言，无 GL 截图）。
