# M5b 记录 · 真实设备所有者 GlExecutor、T14 与静态纹理缓存退出（2026-12-24）

[计划](../docs/03-plan-and-progress.md) · [验收](../docs/06-verification.md) · [决定](../docs/04-decisions.md) · [M5a 记录](m5a-rhi-validation.md) · [GL 调用清单](m5b-gl-inventory.md)

> **M5 尚未关闭。** 本记录覆盖 M5 的第二段（M5b）：真实设备所有者 `renderer/rhi/gl/GlExecutor.*` 与失败回滚 `ResourceRegistry::abortSubmission`、T14（`RuntimeRhiOwnerVerification.*`、`-Modes rhi` 的 T14、`rhi_evidence.psm1` 扩展）、`framework::Texture` 静态缓存退出修复、GL 调用清单与 B1–B4 迁移分批。**GL 分批迁移（B1–B4，996 处调用）、PBR/Golden 回归与 M5 总提交 `feat(rhi): 校验命令并集中 OpenGL 资源寿命` 仍未做**；M5 行在 03 表保持“进行中”。

## 运行身份

- 开发线 `codex/multithread-render`；前一通过提交为 M5a 提交 `feat(rhi): 校验命令与资源代际（T12/T13）`（`8fd06b6`）。本记录随 M5b 提交 `feat(rhi): 集中设备所有者与静态纹理缓存退出（T14）`（`d5471e2`）入库。
- 构建：MSBuild v143（MSVC 1938），Debug/Release x64，`text2.vcxproj`；构建日志 `audit/run/m5b/build_release.log`、`build_debug.log`（均 exit 0；`build_locked.ps1` 串行锁）。
- M5b 二进制 SHA-256：Release `A7DD108D53D9C35421A98DE1CAAAE5F09347F474285FA102B4703468ECA1CC0C`，Debug `8A17DBEF593A81A8B3A6CE5DB533C01A0C69207AA2316B7231A0591458C74E6C`。
- 证据目录（`audit/run/frame/`，每个 case 独立进程，产物 `{stdout.log,stderr.log,manifest.json}`）：
  - `lead-m5b-rhi-release/`（Release，`-Modes rhi`：T12/T13/T14，`A7DD…`）→ `T12=Ok;T13=Ok;T14=Ok`；
  - `lead-m5b-rhi-debug/`（Debug，`-Modes rhi`：T12/T13/T14，`8A17…`）→ `T12=Ok;T13=Ok;T14=Ok`；
  - `lead-m5b-full-release/`（Release，干净全量轮 T01–T14，`A7DD…`）→ `T01=Ok;T02=Ok;T03=Ok;T04=Ok;T05=Ok;T06=Ok;T07=Ok;T08=Ok;T09=Ok;T10=Ok;T11=Ok;T12=Ok;T13=Ok;T14=Ok`。
  - 提交 `d5471e2` 后复核（`-Modes rhi -SkipBuild`，源码与上列二进制一致）：`lead-m5b-commit-rhi-release/`（Release）与 `lead-m5b-commit-rhi-debug/`（Debug）均 → `T12=Ok;T13=Ok;T14=Ok`（日志 `audit/run/m5b/verify_rhi_commit_release.log`、`verify_rhi_commit_debug.log`）。
- 单测/自测日志：`audit/run/m5b/test_rhi_commands.log`（`RHI commands test: checks=902 passed=yes`、`test_rhi_commands exit=0 passed=yes`）、`audit/run/m5b/evidence_only.log`（`-EvidenceOnly`，exit 0）。
- 驱动日志：`audit/run/m5b/verify_rhi_release.log`、`verify_rhi_debug.log`、`verify_full_release.log`。
- 开发期核对（不作为交付证据）：`audit/run/m5b/GlExecutor.o`（g++ `-std=c++20 -c -Wall -Wextra` 零警告）、`%TEMP%\t14_harness`（e41 的独立 cl harness）、f56 的 `f56-m5b-cache-smoke`/`f56-m5b-cache-time`（11:23 的旧二进制，仅参考）。

## 修改范围

- **真实设备所有者**：新增 `renderer/rhi/gl/GlExecutor.h`（240 行；`GlExecutor::create(config)` 校验 `width/height∈[1,16384]`→`InvalidConfig`、要求当前线程持有当前 GL 上下文→`NoContext`；`ownerThread()/onOwnerThread()/alive()/ownerThreadHash()/stats()/createdOrder()/releaseOrder()`；`query/create/newVersion/upload/retire/clear/readback/uploadFontAtlas/present/execute/rollback/injectFailureAfter/shutdown` 与 `~GlExecutor()`）、`renderer/rhi/gl/GlExecutor.cpp`（1481 行）：每个公共入口先查调用线程/存活/隔离，再触 GL；错线程返回 `WrongThread`（计 `wrongThreadRejections`，0 次 GL 调用）、shutdown 后返回 `OwnerShutdown`、非 owner 析构只记 `destructorWrongThread` 且不触 GL；真实 GL 覆盖 query/create/upload/clear/readback/font/retire/present 与 `execute` 的 BeginPass（临时 FBO+附件+drawBuffers+viewport+clear+标记初始化）、EndPass、Upload（buffer `glBufferSubData`/全图 RGBA8 `glTexSubImage2D`）、Capture（RGBA8 `glReadPixels`）、UiState（计数）、Present（回调+`glFinish`）；Draw/Resolve/Composite/Bind* 在 M5b 返回 `NotSupported`（留 M5b-2 GlFrameRenderer/M6）；执行中失败/GL 错误→停止后续命令、不 signal completion、`DeviceIsolated`、value 带已启动的 Submission；`rollback()` 仅 owner：`abortSubmission`（租约释放、上传页归还、Uploading→PendingUpload 且不置 Ready）、清隔离、可再 `execute`；`shutdown()` 逆序删全部 GL 对象并清静态资源；`releaseOrderViolations` 须为 0。
- **资源代际补充**：`renderer/rhi/ResourceRegistry.h`（560 行；新增 8 个 `ErrorCode` 与 `abortSubmission` 声明）、`ResourceRegistry.cpp`（762 行；+58：错误码文案、`abortSubmission(sequence)` 实现；页/租约/版本回退、`submissionsCompleted++`、`collectRetiredInternal`、找不到→`AbortInvalid`）。
- **静态纹理缓存退出**：`framework/texture.h`（113 行；新增 `static void releaseCache();`）、`framework/texture.cpp`（519 行；`releaseCache()` 清空 `mTextureCache`；`~Texture()` 仅当 `mTexture != 0 && glfwGetCurrentContext() != nullptr` 才 `glDeleteTextures`）、`application/Application.cpp`（156 行；`destroy()` 在 `glfwTerminate()` 前调用 `GLframework::Texture::releaseCache()`）。保持既有编码/换行。
- **T14 模块**：新增 `application/RuntimeRhiOwnerVerification.h`（36 行；`bool runFrameRhiOwnerVerification(const std::string& runId)`）、`.cpp`（866 行；自建隐藏 GLFW 4.6 core 窗口 64×64 + `gladLoadGLLoader`；18 子断言；输出 `FrameRhiSubcheck`/`FrameCheck`；真实 GL 回放与错误路径均为真实设备调用）。
- **驱动与工具**：`application/RuntimeFramePipelineVerification.h/.cpp` 的 rhi 校验放宽为 `T12|T13|T14`；`application/RuntimeApplicationEntry.cpp` rhi 分支在窗口/GL 前分发 `T14` → `runFrameRhiOwnerVerification(runId)`、`T12`→`runFrameRhiVerification("invalid")`、`T13`→`"retire"`；`tools/rhi_evidence.psm1`（277 行；`T14='rhi/owner'` 及 18 项必填子断言，`Read-FrameRhiLog` 解析 T14 行、`Test-FrameRhiCase` 校验）；`tools/test_rhi_evidence.ps1`（170 行；T14 缺/失败/重复/错 case/数量负例）；`tools/verify_frame_pipeline.ps1`（996 行；`T14` 进 `knownCases`/`caseMode`/`autoCases.rhi`、`RhiChecks.T14='rhi/owner'`、main 分发 T12|T13|T14 → `Invoke-RhiCase`、文档头与 all-mode 文本更新）；`tools/test_rhi_commands.cpp`（2724 行；新增 `testRegistryAbortSubmission` 62 checks）、`tools/test_rhi_commands.ps1`（126 行）→ **902 checks**。
- **项目文件**：`text2.vcxproj`、`text2.vcxproj.filters` 登记 `application\RuntimeRhiOwnerVerification.cpp/.h`、`renderer\rhi\gl\GlExecutor.cpp/.h`。未跟踪 `project.ini` 为运行产物，不入提交。
- **GL 清单**：`acceptance/m5b-gl-inventory.md`（475 行，冻结自 `audit/run/m5b/gl_inventory.md`）+ `tools/gl_inventory/`（`gl_inventory_scan.ps1`、`gl_inventory_tables.ps1`、`gl_calls_raw.csv`、`gl_fn_totals.txt`）用于 B1–B4 后续批次。

## 关联 T 号

- **T14 rhi / owner**：`--verify-frame-pipeline=rhi --frame-rhi-case=T14`（内部 case `rhi/owner`，`rhi` 模式在窗口/GL 前分发，T14 模块自带隐藏 GL 窗口做真实调用）。18 子断言（执行序）：`context-owner`、`query-device`、`create-resources`、`upload-verify`、`clear-verify`、`readback-region`、`execute-replay`、`replay-capture`、`font-atlas`、`wrong-thread-gt-rejected`、`wrong-thread-rt-rejected`、`rollback-nonowner-rejected`、`rollback-path`、`release-order`、`static-cache-exit`、`destructor-wrong-thread`、`create-failure-no-context`、`create-failure-invalid-config`。关键 observed（`lead-m5b-full-release` 的 T14 manifest）：
  - `context-owner`：`alive=1,onOwner=1,ownerHash=mainHash,gtDiff=1,rtDiff=1,gtRtDiff=1`（三个线程身份互异）；
  - `query-device`：`vendorLen=21,rendererLen=23,versionLen=45,glslLen=4,maxTex=16384,maxColor=8,glError=0,queries=1`；
  - `create-resources`：`created=6,live=6,order=6`；`upload-verify`：`uploads=1,uploadBytes=256,w=8,h=8,match=1,digest=9a83a751b19397a5`；`clear-verify`：`clears=1,w=64,h=64,maxDev=0,near=1`；`readback-region`：`w=4,h=4,bytes=64,region=2,1,4,4,maxDev=0,near=1`；
  - `execute-replay`：`completion=1,submits=1,failed=0,rollbacks=0,presents=1,callbacks=1,issuedDelta=4,capturesDelta=1,liveSubmissions=0,pagesInUse=0,leases=2/2`；`replay-capture`：`maxDev=0,near=1,digest1=digest2=4115856c6a74c325,same=1,capturesDelta=2`；
  - `font-atlas`：`fw=512,fh=64,fonts=1,createdDelta=1,liveDelta=1,rbW=512,rbH=64,bytes=131072,digest=7d2e5097ce140ac8,expect=7d2e5097ce140ac8,match=1`；
  - `wrong-thread-gt-rejected` / `wrong-thread-rt-rejected`：各 `codes=13/13,glCallsDelta=0,rejectionsDelta=13,wtRollbacksDelta=1,createdDelta=0,deletedDelta=0,regSame=1,alive=1`（13 次调用全 `WrongThread`，0 次 GL）；`rollback-nonowner-rejected`：`exec=ExecutionFailed@0,failedDelta=1,issuedDelta=0,gt=WrongThread,rt=WrongThread,wtRollbacksDelta=2,glCallsDelta=1,liveAfterRejects=1,ownerRollback=1,liveAfter=0,leases=4/4`；
  - `rollback-path`：`exec=ExecutionFailed@2,completion=3,failedDelta=1,issuedDelta=2,again=DeviceIsolated,isolated=1,rollback=1,rollbacksDelta=1,liveAfterRollback=0,leases=6/6,pages=0,replay=1,submitsDelta=1,maxDev=0,near=1`；
  - `release-order`：`retired=7/7,deletedDelta=7,live=0,created=7,released=7,reverse=1,backFront=1,violations=0`；`static-cache-exit`：`shutdown=1,shutdowns=1,alive=0,live=0,codes=13/13,afterShutdownDelta=13,glCallsDelta=0,regSame=1`（13 次全 `OwnerShutdown`）；`destructor-wrong-thread`：`pre=1,created=2,live=2,deleted=0,destructorWrongThread=1,glCallsDelta=0,shutdowns=0`；`create-failure-no-context`：`code=NoContext,glCallsDelta=0`；`create-failure-invalid-config`：`codes=InvalidConfig×3,glCallsDelta=0`。
- **T12/T13 复核**：`lead-m5b-rhi-release`/`lead-m5b-rhi-debug`/`lead-m5b-full-release` 中 T12 22 子断言、T13 10 子断言全 yes（`Frame verification Ok - T12/rhi/invalid execution=single subchecks=22`、`T13/rhi/retire execution=single subchecks=10`）。
- **T01–T11 回归**：`lead-m5b-full-release` 全 Ok；T02 `captureHash=FBDBD817…`、`captureDiffPixels=1305`、`captureDiffBBox=[8,6,84,22]`、`captureBadgeOnly=true`、`determinism=identical-except-badge`；T06 四组合（exact/smooth × impact/escape）全 Ok；T07/T08/T09/T10/T11 全 Ok。
- **单测**：`tools/test_rhi_commands.ps1` → 902 checks（`testRegistryAbortSubmission` 62 checks：abort 释放本 submission 的页/租约、Uploading→PendingUpload 且逻辑时钟不动、重复/未知 sequence→`AbortInvalid` 且 stateDigest 不变、只释放本 submission 的 lease、孤立完成点只推进时钟并回收 retired、abort 后同版本可重新拿页上传）；`tools/test_rhi_evidence.ps1` → `rhi evidence self-test passed=yes`（含 T14 负例）。

## 失败记录

- **e41-impl 第二次 PI_AI_ERROR（已由集成人收口）**：e41-impl 接手 task-58（`RuntimeRhiVerification.*` 之后）与 task-60（`RuntimeRhiOwnerVerification.*`）期间多次以 `PI_AI_ERROR` 中断；其中 T14 模块最终落盘并 self-host 实跑 18/18。M5b 期间 e41 的 `%TEMP%\t14_harness` 用于真实 GL 实跑，不作为交付证据。
- **save-p1 第二次 PI_AI_ERROR 后成功（task-59）**：`GlExecutor.cpp` 由 save-p1 落盘（1407→1481 行）。
- **`commandsIssued` 计数缺失（已修复）**：e41 首轮 T14 实跑 16/18（`execute-replay issuedDelta=0`、`rollback-path issuedDelta=0`）；根因 `GlExecutor::execute()` 循环内未累加 `stats_->commandsIssued`；save-p1 在 switch 之后加 `++stats_->commandsIssued;`（`GlExecutor.cpp:1364`）后复跑 18/18。
- **T14 的 registryStats 口径分歧（已裁决并写进头注释）**：owner 线程在 `shutdown()` 之后 `registryStats()` 仍返回真实快照（`static-cache-exit` 断言 `regSame=1`）；仅错线程返回默认构造并计 `wrongThreadRejections`。`readback/Capture` 不做行翻转（digest=FNV-1a64(pixels)，与上传字节同向直通）。
- **旧二进制回归无证据力**：f56 的 Release 构建在 11:23，早于 11:26:33 的 `commandsIssued` 修复；其 `f56-m5b-cache-smoke`/`f56-m5b-cache-time` 只作参考，通过证据以 lead 重建后的 `A7DD…`/`8A17…` 为准。

## 成功记录

- **构建**：Release 与 Debug 均 exit 0（`audit/run/m5b/build_release.log`、`build_debug.log`）。
- **T14（`lead-m5b-full-release` Release `A7DD…`、`lead-m5b-rhi-release` Release、`lead-m5b-rhi-debug` Debug `8A17…`）**：通过，18 子断言全 yes、`FrameCheck id=T14 case=rhi/owner execution=single passed=yes`、exit 0、stderr 0 字节、manifest `subcheckCount=18`。
- **T12/T13（同上三组）**：通过，22/10 子断言全 yes。
- **全量 Release 轮（`A7DD…`）**：`tools\verify_frame_pipeline.ps1 -Configuration Release -Modes 'baseline,trace,time,scene,view,rhi' -RunId lead-m5b-full-release -SkipBuild` → `Frame verification Ok - T01=Ok;…;T14=Ok`，exit 0（`audit/run/m5b/verify_full_release.log`）。
- **证据自测**：`-EvidenceOnly`（`lead-m5b-evidence`）exit 0，`scene/view/rhi evidence self-test passed=yes`、`Evidence validator self-tests passed. No engine case executed.`（`audit/run/m5b/evidence_only.log`）。
- **单元测试**：`test_rhi_commands` 902 checks passed=yes。

## 与计划的差异和决定（详见 [04 D12](../docs/04-decisions.md)）

- **M5 分三段交付**：M5a（纯 CPU 校验/代际 + T12/T13，已提交 `8fd06b6`）→ M5b（本记录：真实所有者 T14 + 静态缓存退出 + GL 清单）→ M5c（GL 分批迁移 B1–B4 + PBR/Golden 回归 + M5 总提交）。M5 行保持“进行中”。
- **M5b 的 GlExecutor 覆盖边界**：只执行 T14 覆盖的真实 GL 子集（create/upload/clear/readback/font/retire/present/execute 的 BeginPass/EndPass/Upload/Capture/UiState/Present）；`Bind*/Draw*/Resolve/Composite` 返回 `NotSupported`，真实绘制接管留 M6（不虚报为已迁移）。
- **静态缓存退出修复**：`Texture::mTextureCache` 是唯一会把 GL 资源拖到 `glfwTerminate()` 之后的静态缓存；`Application::destroy()` 先 `releaseCache()` 再 `glfwTerminate()`；`~Texture()` 增加 `glfwGetCurrentContext()!=nullptr` 守卫，防止退出期静态析构触碰已终止上下文。
- **清单口径**：`gl_inventory_scan.ps1` 剥离注释/字符串后用状态机统计 GL 调用（排除 `third_party/`、`renderer/rhi/`、`audit/`、产物目录）；当前 996 调用/51 文件/131 函数；B1 266/5 文件（geometry、texture、framebuffer、shader）、B2 197/11、B3 354/20、B4 35 产线 + 144 验证 = 996；OldTestCode.cpp 整文件块注释无有效调用，建议 B4 删编译。
- **未改项**：`PointLightShadow` 静态共享深度纹理（`SceneSetup.cpp:40`→`pointLightShadow.cpp:39-44`，1024²×2）的退出顺序留 B2/B3 确认；`PerObjectUniformBuffer` 2 个 static UBO 泄漏只记录未改；默认渲染仍走旧 GL 路径。

## 复现

```
powershell.exe -NoProfile -ExecutionPolicy Bypass -File audit\build_locked.ps1 -Configuration Release
powershell.exe -NoProfile -ExecutionPolicy Bypass -File audit\build_locked.ps1 -Configuration Debug
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\verify_frame_pipeline.ps1 -Configuration Release -SkipBuild -Modes rhi -RunId <RunId>-rhi
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\verify_frame_pipeline.ps1 -Configuration Debug -SkipBuild -Modes rhi -RunId <RunId>-rhi
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\verify_frame_pipeline.ps1 -Configuration Release -SkipBuild -Modes 'baseline,trace,time,scene,view,rhi' -RunId <RunId>-full
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\verify_frame_pipeline.ps1 -EvidenceOnly -RunId <RunId>-evidence
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\test_rhi_commands.ps1 -OutDir <repo>\audit\run\m5b
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\test_rhi_evidence.ps1
```

单 run 直接入口（在 `audit\run` 下）：`..\..\x64\Release\text2.exe --verify-frame-pipeline=rhi --frame-rhi-case=T14 --frame-run-id=<id> --render-execution=single --frame-trace=off --project=.`。`-Modes rhi` 的 runId 由驱动拼成 `<RunId>/<Config>/single/rhi/<Txx>`。

## 未测项与限制

- **GL 分批迁移未开始**：B1–B4（996 处 GL 调用）尚未改为 RHI/所有者路径；默认渲染仍走旧 GL 路径；`renderer/rhi/gl/GlExecutor.*` 只被 T14 验证使用，未接入真实帧渲染循环（M6）。
- **PBR/Golden 回归未做**：本轮全量只跑 T01–T14。
- **GlExecutor 的未覆盖能力**：Bind/Draw/Resolve/Composite 真 GL（`NotSupported`）、MSAA resolve、非 RGBA8 readback/HDR capture、`ui` 覆盖层绘制（UiState 仅计数/记录）。
- T14 使用自带隐藏窗口（64×64），与真实主窗口/编辑器路径不同；不构成性能或帧率结论。
- T15–T24 未做。
