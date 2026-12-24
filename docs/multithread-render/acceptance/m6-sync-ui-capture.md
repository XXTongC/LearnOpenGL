# M6 记录 · 同步接通 UI 冻结、首尾捕获与帧尾交换（2026-12-24）

- 仓库：`C:\Code\CodeOfC++\OpenGL_test\text2-refactor`；分支 `codex/multithread-render`；文档工作副本 `C:\Users\asus\Desktop\works\Render\multithread-render`（同步到仓库 `docs/multithread-render/`）。
- 基线：`HEAD = c467601 docs(rhi): 回填 M5d 提交号`（M5 关闭状态）。
- 性质：M6（同步全链回放、UI 冻结与所有者绘制、T02 首尾捕获、T24/write-fail 子例提前执行、帧尾交换）。**M6 只完成同步形态**：不拆线程、不开放 threaded（仍 exit=2），UI 平台半与所有者半仍同线程；两级渲染计划/设备执行器与平台线程拆分按 D15 并入 M8。最后同步安全点即 M6 提交 `M6_HASH`。
- 关联：[M5d 记录](m5d-gl-owner-gate.md)、[M5a 记录](m5a-rhi-validation.md)、[决定 D15](../docs/04-decisions.md)、[问题记录 M6](../docs/05-issues.md)、[验证矩阵 T02/T22/T24](../docs/06-verification.md)。

## 运行身份

| 项 | 值 |
|---|---|
| 仓库 HEAD | `c467601`（M6 改动在提交前工作树：`git status --short` 列出 M6 的 24 个修改文件与 14 个新增文件，另有未跟踪 `project.ini` 不入库） |
| Release 可执行 | `x64\Release\text2.exe`，SHA-256 `87AE423E9670B35D8B8B16BD27EC1A2AB4D8867671A9B68121597A368462CD32`（18:02:07 重建，16538112 B） |
| Debug 可执行 | `x64\Debug\text2.exe`，SHA-256 `E85CCD50E39B5ABD925B59F3C28F9E0EC94B650233916DB9CFC55583FF5C81FB`（18:06:57 重建，38799360 B） |
| 机器 | LAPTOP-VGABM6H2，Windows，1280×720 |
| 驱动 | `tools\verify_frame_pipeline.ps1` 1139 行；新增 `-Modes ui`（T22 整例、T24/write-fail 子例）与 `frame_trace_evidence.psm1` M6 帧尾模型（431 行） |
| 证据目录 | `audit\run\frame\lead-m6-*\`、`audit\run\m6\*.log`、`audit\run\m6\regression_summary.txt`、`audit\run\m6\mt-golden-<cfg>.md` |

## 关联 T 号

T22（UI 冻结与所有者绘制，30 子断言）、T02（trace off/cpu，首尾捕获与帧尾交换，`T02/first-back` + `T02/last-back`）、T03（trace gpu 复核，`T03/mixed-clock`）、T01（baseline 首帧+末帧捕获）、T24/write-fail（4 子断言，提前执行）；附带全量 Release `lead-m6-regress-release` 的 T01–T14、T22；回归套件：PBR、Scene、VFX、PBR Golden（Release + Debug）。

## 0. 结论摘要

1. **UI 冻结包（纯 CPU）**：`application/RuntimeUiPacket.h/.cpp` 把 ImGui 当前帧绘制列表深拷贝为 `UiPacket`（顶点/索引/命令/裁剪/纹理引用/字体图集摘要）；`freezeUi` 不触碰 GL/ImGui/平台；字体图集仅在摘要与设备已知摘要不同时随包携带（`knownFontDigest`）；不支持的回调、多视口、未知纹理与畸形输入在分配前拒绝。冻结后源数据被改写或下一帧重用内存，不影响已冻结包。
2. **所有者绘制**：`renderer/rhi/gl/GlUiDraw.h/.cpp` 用自己的 GL 程序、VBO/IBO 与最多 4 张字体纹理（按摘要 LRU）绘制冻结包；支持裁剪（scissor）、混合/深度与全部触及状态的保存/恢复；每个 GL 入口都经 `GlOwnerGate`；错线程在 ImGui/GL 之前被拒。`RuntimeGuiHost` 拆为 `freezeFrame`（无 GL）与 `drawFrozen`（仅 GL），`renderFrame` 保留为同线程便捷入口；`Application::destroy` 在 `Texture::releaseCache()`/`glfwTerminate()` 之前 `RuntimeGuiHost::shutdown()`。
3. **捕获先于交换、帧尾一次交换**：`RuntimeVerificationStopPolicy` 选择首帧/末帧捕获目标（失败不置已写、绝不用后续帧补拍；到达末帧后停止）；`RuntimeVerificationCapture::writePpm` 逐步校验 header/行长/`flush`/`close`/最终大小；`RuntimeFrameLifecycle` 的 baseline 模式在 `shouldContinue` 只 poll 不 swap，帧内顺序为 `…→Capture→Swap→onSwapSpan/onSwap`，末帧捕获后紧接交换，然后 `finish`。
4. **T02（trace off/cpu，120 帧）**：`T02/first-back` 与 `T02/last-back` 均通过（首帧与末帧各一次捕获，均在 Swap 前）；trace 1082 行；trace-off 回放与 trace-on 逐字节一致（`BF49D2F7…B48E`）；捕获与 control-off 仅角标区域差 1305 像素（bbox `8,6–84,22`、`badgeOnly=true`），`determinism=identical-except-badge`；首帧捕获两侧均已写出（trace `FE1E0AD0…`、control-off `04448ACB…`，各 2764816 B）。
5. **T01（baseline，120 帧，solar 夹具）**：首帧写 `out/frame_baseline_first_verification.ppm` 并记 `captureFirstHash=40D25D93…`（Release）/`7AC2EFE8…`（Debug）；末帧写 `out/solar_system_belt_timing_verification.ppm`，哈希 `1C1C9F28…` 与 M5d 基线一致。solar 夹具走 legacy 模式 `--verify-solar-system-belt-timing`，`captureFirstFrame` 在 legacy 分支之后统一设置，避免漏设。
6. **T03（trace gpu，pressure 50 帧）**：`T03/mixed-clock` 通过，trace 901 行 / 451 span / gpu 450 / ready 441 / missing 9；gpu trace 不要求首帧捕获（`firstCaptureExpected=false`），末帧捕获 `FD6D2402…`。
7. **T22 与 T24/write-fail**：T22 30/30 子断言（含 `freeze-*`、`validate-rejects-malformed`、`font-*`、`*-state-restore`、`wrong-thread-*`、`render-frame-sync` 等），14 张捕获图，`FrameUiStats case=T22 subchecks=30 passed=30 failed=0`；T24/write-fail 4 子断言（不可写目标、写入中断、取消目标、仅捕获不推进交付）全 `passed=yes`，`-Subcases T24/write-fail` 定向运行通过且 `-Cases T24` 被明确拒绝（"T24 full automated run is not implemented at M6; only its write-fail subcase runs early: use -Subcases T24/write-fail."）。
8. **验证与回归**：最终 Release `lead-m6-final-release` 与 Debug `lead-m6-final-debug` 均 `T01=Ok;T02=Ok;T03=Ok;T22=Ok`（exit 0）；T24 两配置 `Subcheck T24/write-fail - passed`；全量 Release `lead-m6-regress-release` T01–T14、T22 全 Ok；`-EvidenceOnly` 通过；8 步回归（PBR、Scene、VFX、PBR Golden × Release/Debug）全 exit 0；单测 `test_ui_packet` 283 checks、`test_gl_ui_draw` 27/27、`test_ui_evidence` 57 case 自测、`test_frame_evidence` 自测均通过。

## 1. 设计

### 1.1 UI 冻结包与所有者绘制

- **冻结包**（`application/RuntimeUiPacket.h`，纯 CPU，无 GL/ImGui/平台头）：
  - `UiSourceView{frameId, displayWidth, displayHeight, vertices, vertexCount, indices, indexCount, commands, commandCount, fontPixels, fontWidth, fontHeight, multiViewport, unsupportedCallback, unknownTexture, unsupportedReason}`；`UiVertex{x,y,u,v,color}`、`UiDrawCommand{texture, indexOffset, indexCount, clipX, clipY, clipWidth, clipHeight}`、`UiFontAtlas{width, height, rgba, digest, valid()}`、`UiPacket{frameId, displayWidth, displayHeight, vertices, indices, commands, hasFontAtlas, fontAtlas, fontDigest, digest}`。
  - `kNoTexture = 0`、`kFontAtlasTexture = 1`；`UiFreezeOptions{knownFontDigest}`；`UiFreezeResult{ok, error, packet, fontDigest}`；`uiFontAtlasDigest(rgba,w,h)`、`uiPacketDigest(packet)`、`freezeUi(const UiSourceView&, const UiFreezeOptions& = {})`、`validateUiPacket(const UiPacket&) -> std::string`。
  - 冻结深拷贝顶点/索引/命令与裁剪；字体图集仅在摘要与 `knownFontDigest` 不同（或未知）时随包携带；源被改写或下一帧重用内存后旧包仍可用（T22 `freeze-deepcopy-source-mutated`、`freeze-overwrite-next-frame`、`next-frame-no-pollution`）。
  - 拒绝 token：freeze `unsupported-callback`、`unsupported-viewport`、`unknown-texture`、`invalid-display`、`invalid-command`、`invalid-clip`、`invalid-index`、`invalid-font`、`missing-font`、`too-large`；validate `invalid-display`、`invalid-command`、`invalid-clip`、`invalid-index`、`missing-font-digest`。
- **宿主拆分**（`application/RuntimeGuiHost.h/.cpp`、`RuntimeGuiHostTypes.h`）：
  - `initialize(RuntimeGuiInitContext{window, glslVersion})`：建 ImGui 上下文与 GLFW/OpenGL3 后端（验证时 `IniFilename=nullptr`）。
  - `freezeFrame(RuntimeGuiFrameContext{window, drawPanels, gpuSourceFrameId, frameId})`：**无 GL**；`NewFrame→面板回调→trace badge→Render→freezeUi`，返回 `RuntimeGuiFrameResult`。
  - `drawFrozen(const UI::UiPacket&)`：仅 GL，委托 `GlUiDraw::draw(packet, fbW, fbH)`（当前 framebuffer 尺寸）。
  - `renderFrame(context)`：同步便捷入口，同一线程先后 `freezeFrame` + `drawFrozen`（当前 framebuffer 尺寸）——保留旧后端同步兼容；`RuntimeEditorLifecycle` 传入 `frameId = FrameTrace::instance().currentFrameId()`（badge 仍用 `gpuSourceFrameId`）。
  - `shutdown()`：双调安全，先清 `GlUiDraw` 字体缓存与 ImGui 后端/上下文；`initialized()`、`lastFrameError()`。
  - `Application::destroy()` 开头先 `GL_RUNTIME::RuntimeGuiHost::shutdown()`，再 `Texture::releaseCache()`、`glfwTerminate()`。
- **所有者绘制**（`renderer/rhi/gl/GlUiDraw.h/.cpp`，`GL_RHI`）：`kMaxFontTextures = 4`；`UiDrawStats{draws, skippedDraws, vertices, indices, fontUploads, fontEvictions, stateRestores, wrongThreadRejects}`；`ensureInitialized()`、`draw(packet, framebufferWidth, framebufferHeight)`、`release()`、`released()`、`initialized()`、`stats()`、`lastError()`、`cachedFontTextures()`；错误 token `wrong-thread`、`no-context`、`gl-init-failed`、`invalid-packet`、`font-missing`、`gl-error`。
  - 自有 GL 程序 / VAO / VBO / IBO；正交投影按 framebuffer 尺寸；纹理 0 为白、1 为字体图集；裁剪写 scissor；混合/深度按命令设置；每帧结束恢复全部触及的 GL 状态（program、VAO、array buffer、active texture + 2D binding、viewport、scissor box、blend/scissor/depth enable + 参数），由 `stateRestores` 计数；字体纹理按摘要上传并按 LRU（最多 4 张）淘汰；错线程在任何 ImGui/GL 访问前拒绝（`wrong-thread-freeze`/`wrong-thread-draw`/`wrong-thread-shutdown-safe`）。

### 1.2 捕获目标、写入校验与帧尾交换

- **目标与状态**（`application/RuntimeVerificationStopPolicy.h/.cpp`）：`RuntimeCaptureTargets{bool first; bool last;}`、`RuntimeVerificationCaptureState{bool firstWritten; bool lastWritten;}`；`selectCaptureTargets(config, renderedFrameCount, firstWritten, lastWritten)`（首帧：`config.captureFirstFrame && count==1 && !firstWritten`；末帧：`count==config.captureFrame && !lastWritten`）；`recordCaptureAttempt(targets, captured, state)`（仅成功才置已写，失败不补拍）；`capturePathFor(config, targets)`（首帧→`captureFirstPath`，否则 `capturePath`）；`shouldStopAfterFrames(config, renderedFrameCount)`。
- **配置**（`RuntimeVerificationConfig.h`）：新增 `captureFirstFrame`、`captureFirstPath`（默认 `out/frame_baseline_first_verification.ppm`）；`RuntimeVerificationArgs.cpp` 在 legacy 模式分支之后统一设 `captureFirstFrame = mode=="baseline" || (mode=="trace" && traceMode=="cpu")`——solar 夹具会走 legacy `--verify-solar-system-belt-timing` 分支，若不放到分支外会漏设。
- **写入校验**（`application/RuntimeVerificationCapture.h/.cpp`）：`CaptureWriteResult{ok, error, bytes}`，错误 token `invalid-arguments`、`create-dir-failed`、`open-failed`、`write-failed`、`flush-failed`、`close-failed`、`size-mismatch`、`gl-error`；`writePpm(path, w, h, rgbTopDown)` 校验参数/header/行长，`flush`、`close` 后核对最终文件大小；`captureDefaultFramebuffer` 先 drain 残留 `glGetError`，读回 `GL_BACK` 后检查 GL 错误（`gl-error`），把 GL 自下而上像素翻为 top-down 交给 `writePpm`，`writePpm` 按行 0..h-1 正序写出（PPM 自上而下）。
- **帧内顺序**（`RuntimeFrameLifecycle.cpp` + `RuntimeVerificationFrameCaptureLifecycle.cpp`）：
  - `shouldContinue` 的 baseline 分支只 `GL_APP->shouldClose()/pollEvents()` + `onPoll(...)`，**不再 swap**。
  - 帧内：`waitReason = finalFrame ? "presents-final-frame" : (renderedFrames == 1 ? "presents-first-frame" : "presents-frame")`；`captureFrameIfNeeded(...)`（成功才 `reportBaselineFrame`/`reportFirstCapture`/`reportCapture`，失败 `markFailed` 并带 `Runtime verification capture failed: <path> (<token>)`）→ `swapBuffers()` → `onSwapSpan(...)` → `onSwap(...)` → 若 `shouldStopAfterFrames` 则 `finish(maxFrames)`。
  - `RuntimeFramePipelineVerification` 记录 `capturedOk`/`firstCaptureOk`/`firstCaptureExpected`；`finish` 仅在 `firstCaptureExpected` 时要求首帧捕获成功（baseline 与 trace+cpu 要求；trace+gpu 不要求）。
- **证据模型**（`tools/frame_trace_evidence.psm1`，431 行）：`$needsCapture = ($frame -eq $ExpectedFrames) -or ($CaseId -ceq 'T02' -and $frame -eq 1)`；Swap floor = `max(ReceiptEnd, CaptureEnd)`；跨帧检查 `PollBegin < prev.ReceiptEnd` → `TracePollOrder`、`FirstNonPollBegin < prev.SwapEnd` → `TraceFrameOverlap`、`PollBegin < prev.SwapEnd` → `TraceSwapPollOrder`（旧 `Poll<Swap` 检查删除）。`tools/test_frame_evidence.ps1` 同步更新，自测通过（`audit\run\m6\test_frame_evidence_m6.log`）。

### 1.3 驱动与证据

- `tools/verify_frame_pipeline.ps1`：`$knownCases` 加 T22；`$caseMode` T22=`ui`；`$autoCases` ui=`@('T22')`；`$knownSubcases` T02=`@('last-back','first-back')`，T24=`@('write-fail')`；`-Modes` 接受 `ui`；`-Subcases` 不带 `-Cases` 时只跑拥有该子例的 case；`-Cases T24` 报错并提示改用 `-Subcases T24/write-fail`；仅由 `-Subcases` 选中的 case（`$filtered`）走子例判定，绝不计主项通过。
- baseline/trace 首帧捕获核对：`Invoke-BaselineCase` 在 `Test-FrameEvidence` Ok 后检查 `out\frame_baseline_first_verification.ppm` 非空，写 manifest `captureFirstHash`/`captureFirstBytes`；`Invoke-TraceCase` 对 T02 同样记录 `firstCaptureHash`/`firstCaptureBytes`。
- 新增 `Invoke-UiCase`：`--verify-frame-pipeline=ui --frame-ui-case=T22|T24 --frame-run-id=<id> --render-execution=single --frame-trace=off --project=.`；`Test-FrameUiCase` 校验 `ui_evidence.psm1`（`FrameUiSubcheck`/`FrameUiStats`/`FrameCheck`，T24 期望 capture 诊断）；manifest 记 `check`、`stats`、`captures`（T22 14 张 `ui-t22-*.ppm`；T24 `out/t24-write-fail/capture-only.ppm`）、`subcheck`/`subcheckPassed`（T24）。
- 证据自测：`-EvidenceOnly` 追加 `tools\test_ui_evidence.ps1`；`test_ui_evidence.ps1` 57 个 case（含 T24 各 case）全过。
- 单测：`tools/test_ui_packet.cpp` 283 checks（`audit\run\m6\test_ui_packet.log`）、`tools/test_gl_ui_draw.cpp` 27/27 checks（`test_gl_ui_draw.log`）。

### 1.4 形态边界（并入 M8 的部分）

- M6 不拆线程、不开放 threaded（`--render-execution=threaded` 仍 exit=2 `Only single execution is currently supported`）；UI 平台半（ImGui `NewFrame`/`Render`、GLFW）与所有者半仍同一线程（`renderFrame`），`freezeFrame`/`drawFrozen` 是为 M8 独立 RT 准备的接口。
- 计划里“拆平台与设备初始化、接通两级渲染计划和设备执行器”未在 M6 落成独立文件：`RuntimeFramePipeline.cpp`、`RuntimeFramePasses.cpp`、`RuntimeRendererFrameBridgeAdapter.cpp` 未落盘；场景渲染继续由旧后端同步执行（经 `GlOwnerGate`）。真正的设备执行器调度与平台/设备线程拆分随 M8 落地（D15）。
- T24 只提前执行 `write-fail` 子例（自动）；完整 T24 自动化、T24 人工体验签收、A/B/C 同机对照留 M10；“只捕获成功不推进 lastDelivered”在 T24 用策略替身验证，真票据链在 M7/M8。
- A/B 对照：本轮未另跑归档 M0 二进制 A 的逐字节对照（按计划归 M10 的 `compare_frame_runs.ps1`）；以 T01 末帧捕获哈希 `1C1C9F28…` 与 M5d 基线一致、T02 trace-on/off 回放逐字节一致作为不回转核对。

## 2. 新增与变更文件

新增 14 个文件（6855 行）：

| 文件 | 行数 | 作用 |
|---|---:|---|
| `application/RuntimeUiPacket.h/.cpp` | 156 / 382 | 纯 CPU 冻结包 `freezeUi`/`validateUiPacket`/摘要 |
| `application/RuntimeUiVerification.h/.cpp` | 44 / 1712 | T22 30 子断言（隐藏 GLFW 320×180 GL4.6 core） |
| `application/RuntimeCaptureVerification.h/.cpp` | 49 / 421 | T24/write-fail 4 子断言（纯 CPU，策略替身） |
| `renderer/rhi/gl/GlUiDraw.h/.cpp` | 88 / 824 | 所有者 UI 绘制（自有程序/缓冲、字体 LRU、状态恢复） |
| `tools/ui_evidence.psm1` | 366 | T22/T24 证据必填子断言与校验 |
| `tools/test_ui_evidence.ps1` | 255 | 证据校验自测（57 case） |
| `tools/test_ui_packet.cpp/.ps1` | 1327 / 125 | `UiPacket` 单测（283 checks） |
| `tools/test_gl_ui_draw.cpp/.ps1` | 992 / 114 | `GlUiDraw` 单测（27 checks） |

修改 24 个文件（`git diff --numstat` +1005/−180）：`Application.cpp` +4；`RuntimeApplicationEntry.cpp` +13；`RuntimeEditorLifecycle.cpp` +8/−1；`RuntimeFrameLifecycle.cpp` +38/−31；`RuntimeFrameLifecycleState.cpp` +3/−8、`.h` +4/−2；`RuntimeFramePipelineVerification.cpp` +85/−6、`.h` +4；`RuntimeGuiHost.cpp` +248/−12、`.h` +31/−4、`RuntimeGuiHostTypes.h` +18；`RuntimeVerificationArgs.cpp` +5；`RuntimeVerificationCapture.cpp` +112/−32、`.h` +32/−1；`RuntimeVerificationConfig.h` +4；`RuntimeVerificationFrameCaptureLifecycle.cpp` +44/−12、`.h` +2/−1；`RuntimeVerificationStopPolicy.cpp` +42、`.h` +44；`text2.vcxproj` +8、`text2.vcxproj.filters` +24；`tools/frame_trace_evidence.psm1` +19/−17、`tools/test_frame_evidence.ps1` +46/−25、`tools/verify_frame_pipeline.ps1` +167/−28。

## 3. T22 与 T24/write-fail 记录

- **T22 子断言（30，按序）**：`not-initialized-reject, freeze-basic, freeze-deepcopy-source-mutated, freeze-overwrite-next-frame, freeze-font-included, freeze-known-digest, freeze-unsupported-callback, freeze-unsupported-viewport, freeze-unknown-texture, freeze-reject-malformed, validate-rejects-malformed, pixel-opaque-and-blend, clip-fully-outside-skipped, clip-partial-inside-only, empty-packet-draw-ok, reject-malformed-draw, font-first-upload-and-pixels, font-same-digest-no-reupload, font-new-digest-reupload-old-still-draws, font-lru-evict-and-missing, drawer-state-restore, host-drawfrozen, host-state-restore, wrong-thread-freeze, wrong-thread-draw, wrong-thread-shutdown-safe, render-frame-sync, next-frame-no-pollution, empty-panels-frame, post-shutdown-reject`。
- T22 统计（Release 与 Debug 相同）：`FrameUiStats case=T22 subchecks=30 passed=30 failed=0 draws=13 skippedDraws=1 fontUploads=6 fontEvictions=1 stateRestores=13 wrongThreadRejects=1 cachedTextures=5 captures=14`。
- T22 捕获（14 张，`ui-t22-*.ppm`，共 14 项 manifest.captures 带 bytes+sha256）：`clip-fully-outside-skipped`、`clip-partial-inside-only`、`empty-panels-frame`、`font-first-upload-and-pixels`、`font-lru-evict-and-missing`、`font-new-digest-reupload`、`font-old-digest-still-draws`、`font-same-digest-no-reupload`、`host-drawfrozen`、`host-state-restore`、`next-frame-a`、`next-frame-b`、`pixel-opaque-and-blend`、`render-frame-sync`。
- **T24/write-fail 子断言（4）**：
  - `write-fail-unwritable-target`：`errors=invalid-arguments,create-dir-failed,open-failed,wrongSize=invalid-arguments,state=unwritten,retake=none`
  - `write-fail-interrupted-write`：`locked=1,error=flush-failed,bytes=0,onDisk=0,expected=203,state=unwritten,retake=none`
  - `write-fail-cancelled-target`：`frame1=first-cancelled,frame2=none,frame3=last-cancelled,frame4=none,state=unwritten,stopAtLimit=yes`
  - `write-fail-capture-only-no-delivery`：`capture=ok,lastWritten=1,firstWritten=0,lastDeliveredAfterCaptureOnly=2,deliveredAfterSwap=4`
  - `FrameCaptureStats case=T24 subchecks=4 passed=4 failed=0`；`FrameCheck id=T24 case=capture/T24 execution=single passed=yes`；`capture=out/t24-write-fail/capture-only.ppm`（59 B，SHA-256 `31D27BB56ACA6B64A7497544E748A9D6AE6CD879070F437EE0F3483FDA231480`，Release/Debug 相同）。

## 4. 验证与回归记录

### 4.1 帧验证（`tools/verify_frame_pipeline.ps1`）

| 运行 | 配置 / 模式 | 结果 |
|---|---|---|
| `lead-m6-final-release` | Release，`-Modes baseline,trace,ui`（T01/T02/T03/T22），`-SkipBuild` | exit 0，`T01=Ok;T02=Ok;T03=Ok;T22=Ok`，日志 `audit\run\m6\verify_final_release.log` |
| `lead-m6-final-debug` | Debug，同上 | exit 0，`T01=Ok;T02=Ok;T03=Ok;T22=Ok`，日志 `audit\run\m6\verify_final_debug.log` |
| `lead-m6-final-release-t24` | Release，`-Modes ui -Subcases T24/write-fail` | exit 0，`Frame verification Subcheck T24/write-fail - passed`，日志 `verify_final_release_t24.log` |
| `lead-m6-final-debug-t24` | Debug，`-Modes ui -Subcases T24/write-fail` | exit 0，`Subcheck T24/write-fail - passed`，日志 `verify_final_debug_t24.log` |
| `lead-m6-regress-release` | Release，`-Modes baseline,trace,time,scene,view,rhi,ui`（全量 T01–T14、T22），`-SkipBuild` | exit 0，**T01–T14、T22 全 Ok**，日志 `audit\run\m6\regress_release.log` |
| `lead-m6-evidence-only`（`evidence_only_m6.log`） | Release，`-EvidenceOnly` | exit 0，`Evidence validator self-tests passed. No engine case executed.`（含 `ui evidence self-test passed=yes`） |
| `lead-m6-t24-release` / `-release2` / `-release3` | Release，T24 修复迭代轮 | `release3` exit 0（`verify_t24_release3.log`）；前两轮失败记录见 §5 |
| `lead-m6-trace-release`、`lead-m6-baseline-release`、`lead-m6-trace-release2`、`lead-m6-baseline-release2`、`lead-m6-ui-release`、`lead-m6-debug2` | 16:53–17:20 修复过程轮 | 见 `audit\run\m6\verify_*.log`；`lead-m6-debug2` 为修复后 Debug 首次全绿（T01–T03、T22） |

关键观测值（`audit\run\frame\lead-m6-final-release\Release\single\`）：

- T01：`expectedFrames=120`、`captureFirstHash=40D25D9378EF22ABE92139DFCD491EEECD541E3E3D10A7B5F390E7084DE86A26`、`captureFirstBytes=2764816`、`captureHash=1C1C9F2887FA226B7E45763FA24182ADB274C3796BB12F895A79FAE8218C4BDA`、`boundariesHash=EE73DC86…CF26`；`out\` 有 `frame-boundaries.csv`、`frame_baseline_first_verification.ppm`、`solar_system_belt_timing_verification.ppm`。
- T02：`traceRows=1082`、`subcheckResult=T02/first-back,T02/last-back`、`subchecksPassed=[T02/first-back, T02/last-back]`、`replayHash=BF49D2F7F7DB92931419018EBBCCB5D85446AC5B59A2412FDFB21830E3E4B48E`、`replayMatchesControl=true`、`captureMatchesControl=true`、`captureHash=FBDBD817FFBC1D96DF68BB4FC708921868B15EE4647060C584A644B7A22ECD63`、`controlCaptureHash=54DA3D21…F5F1`、`captureDiffPixels=1305`、`captureDiffBBox=[8,6,84,22]`、`captureBadgeOnly=true`、`determinism=identical-except-badge`、`firstCaptureHash=FE1E0AD0FD7971236EDB4666416162F03AACE296AB120DB3FCB32B8B98D0748E`、`firstCaptureBytes=2764816`；control-off（`lead-m6-final-release-off`，`out\frame_baseline_first_verification.ppm` 首帧 `04448ACB…`、`out\frame_baseline_verification.ppm`）。
- T03：`traceRows=901`、`traceSpans=451`、`traceGpu=450`、`traceReady=441`、`traceMissing=9`、`subcheckResult=T03/mixed-clock`、`unitTest.passed=true`、`captureHash=FD6D2402FCE6B5AEA83074ED947A39AA2C18E057C6DECCE29258BAD0BB524E29`；traceHash Release `D10FC6F5…8D76`。
- T22：`check=ui/T22`、`subcheckCount=30`、`stats` 见 §3、`captures` 14 项。
- Debug 配置（`lead-m6-final-debug`）：T01 `captureFirstHash=7AC2EFE8…C3CF`、`captureHash=4D8E81CF…3DB5`；T02 `firstCaptureHash`、`captureHash`、`replayHash` 与 Release 相同；T03 `captureHash=FD6D2402…4E29`；T22 统计相同。

### 4.2 旧路径回归（`audit\run\m6\run_regressions.ps1`，`-SkipBuild`，M6 新构建）

| 步骤 | 配置 | 结果 |
|---|---|---|
| PBR（`tools\verify_pbr.ps1 -SkipBuild -DiscardCaptures`） | Release / Debug | exit 0 / exit 0，34/34 模式 `Result: passed`（`pbr-Release.log`、`pbr-Debug.log`，各 530 KB） |
| Scene（`tools\verify_scene.ps1 -SkipBuild`） | Release / Debug | exit 0 / exit 0，44 次运行/配置 `Scene verification: passed`（`scene-Release.log`、`scene-Debug.log`） |
| VFX（`tools\verify_vfx.ps1 -SkipBuild`） | Release / Debug | exit 0 / exit 0，5 模式 PASSED（core 26/26、render 23/23、solar 18/18、editor 23/23、perf 14/14 = 104/104） |
| PBR Golden（`tools\verify_pbr_golden.ps1 -SkipBuild -DiscardCaptures -ReportPath audit\run\m6\mt-golden-<cfg>.md`） | Release / Debug | exit 0 / exit 0，3 模式全 passed 且两配置 SHA 一致：`import bd56359a0ae1`、`texture-set be7a22e8e875`、`deferred-texture-set 7d6f486c61d2`（`mt-golden-Release.md`、`mt-golden-Debug.md`） |

汇总：`audit\run\m6\regression_summary.txt`（8 步全部 exit=0，18:17:42–18:26:42）。

### 4.3 单测与自测

| 项 | 结果 | 日志 |
|---|---|---|
| `test_ui_packet` | `checks=283 passed=yes` | `audit\run\m6\test_ui_packet.log` |
| `test_gl_ui_draw` | `checks=27 passed=27 failed=0 result=PASS` | `audit\run\m6\test_gl_ui_draw.log` |
| `test_ui_evidence.ps1` | 57 case 全 passed，`ui evidence self-test passed=yes` | `audit\run\m6\test_ui_evidence.log`（`-EvidenceOnly` 中亦通过） |
| `test_frame_evidence.ps1` | 自测通过（M6 帧尾模型） | `audit\run\m6\test_frame_evidence_m6.log` |

## 5. 失败与修复记录

| 编号 | 现象 | 原因 | 处置 |
|---|---|---|---|
| M6-1 | 首次 T02 跑 `TraceOffMismatch`：`outside-badge=1305`，trace-on 与 control-off 捕获差 1305 px 但差异在图像下部 y 697–713 | `writePpm` 与 `captureDefaultFramebuffer` 各翻转一次（capture 已把 GL 自下而上翻成 top-down，`writePpm` 又倒序写并误称 PPM 底行在前）→ 两图整体上下颠倒、badge 落到下部 | `writePpm` 改为行 0..h-1 正序写（PPM 自上而下）；重跑 T02 `captureDiffPixels=1305`、`captureDiffBBox=[8,6,84,22]`、`badgeOnly=true`、`identical-except-badge` |
| M6-2 | T03 trace gpu `ProcessFailure` exit 1（`gpu=450 ready=441 missing=9`；`T03/mixed-clock` yes，但 `FrameCheck id=T03 passed=no`） | `finish()` 无条件要求 `firstCaptureOk`；T03 为 gpu trace，不产生首帧捕获 | `RuntimeFramePipelineVerification` 增 `firstCaptureExpected`（baseline 或 trace+cpu 为 true；trace+gpu 为 false），`finish` 仅在该值下要求首帧捕获；T03 通过 |
| M6-3 | T01 baseline exit 1：`Runtime verification capture failed: GL readback error for out/solar_system_belt_timing_verification.ppm`；且未写首帧捕获文件 | ① 旧 capture 不检查 `glGetError`，新校验读回时撞到渲染路径残留的 GL 错误；② solar 夹具走 legacy `--verify-solar-system-belt-timing` 分支，`captureFirstFrame` 只在非 legacy 分支设置 | ① 读回前 `while (glGetError() != GL_NO_ERROR) {}` drain，读回后仍检查并返回 `gl-error`；② `RuntimeVerificationArgs` 把 `captureFirstFrame = mode=="baseline" || (mode=="trace" && traceMode=="cpu")` 移到 legacy 分支之后统一设置；T01 通过并写出两个捕获文件（末帧哈希与 M5d 一致） |
| M6-4 | T24 首次 `-Subcases T24/write-fail`：`MissingSubcheck: write-fail` | 驱动把 subcase 名 `write-fail` 当成必填 subcheck 名传给 `Test-FrameUiCase`（必填项应为 4 个 `write-fail-*`） | `Invoke-UiCase` 对 T24 用 `Get-FrameUiRequiredSubchecks -CaseId T24` 得 4 项作为 required，manifest.subcheck 仍记 `T24/write-fail`；并完善 `-Subcases` 语义：不带 `-Cases` 时只跑拥有该子例的 case、`-Modes ui` 下 T24 仅经 `-Subcases T24/write-fail` 运行、`-Cases T24` 明确拒绝（`driver_neg_full_t24.log`）、`T24/full` 为 Unknown subcase（`driver_neg_badsub.log`）、`-Modes ui -Cases T22 -Subcases T24/write-fail` 被拒（`driver_neg_modes_sub.log` 记录） |
| M6-5 | `RuntimeCaptureVerification.cpp` 构建警告 `C4005: 'APIENTRY': macro redefinition` | `GlOwnerGate.h` 强制包含先引入 glad（定义 `APIENTRY`），`<windows.h>`→`winnt.h` 重新定义 | 在该文件 `#include <windows.h>` 前 `#ifdef APIENTRY #undef APIENTRY #endif`（注释说明 glad 经强制包含定义），构建干净 |

## 6. 未测项与限制

- **未启用 threaded**：`--render-execution=threaded` 仍 exit=2 `Only single execution is currently supported`；M6 只证明同步顺序（捕获先于交换、UI 冻结后所有者同线程绘制）与 T22 的错线程拒绝/状态恢复；真实 RT 线程、窗口与关闭（T14/T17/T21–T22）在 M8。
- **UI 平台半与所有者半仍同线程**：`renderFrame` 先 `freezeFrame` 后 `drawFrozen`；`freezeFrame`/`drawFrozen` 已按无 GL/仅 GL 分开，但未在 M6 跨线程调度（M8）。
- **两级渲染计划 / 设备执行器未接**：`RuntimeFramePipeline.cpp`、`RuntimeFramePasses.cpp`、`RuntimeRendererFrameBridgeAdapter.cpp` 未落盘；场景继续由旧后端（经 `GlOwnerGate`）在所有者线程同步绘制；D15 把这一步并入 M8。
- **T24 只提前 write-fail 子例**：完整 T24 自动化、T24 人工体验签收（拖动/框选/最小化恢复/太阳系尾部/切场/退出）未做（M10）；`-Cases T24` 被驱动拒绝；`write-fail` 的“仅捕获成功不推进交付”由策略替身验证，不含真票据链。
- **T02 首尾捕获只在 trace off 与 cpu 两种方式下**（`captureFirstFrame` 对 trace gpu 为 false）；gpu 下 `gpu missing=9` 保持原口径未变。
- T03 的 trace gpu `missing=9` 为既有口径（`gpu=450 ready=441`），非 M6 回归；全量轮只在 Release 跑（`lead-m6-regress-release`），Debug 只跑 T01/T02/T03/T22/T24 四轮。
- 早期 M5-3/M5-12/M5-15 的 UI 面板边缘偶发差异本轮三次 T02（final-release、final-debug、regress-release）均 `badgeOnly=true`，未再触发；未做负载复现。

## 7. 复现

```powershell
$repo = 'C:\Code\CodeOfC++\OpenGL_test\text2-refactor'
Set-Location $repo
# 1) 构建（M6 新构建；先 Release 后 Debug）
powershell.exe -NoProfile -ExecutionPolicy Bypass -File audit\build_locked.ps1 -Configuration Release
powershell.exe -NoProfile -ExecutionPolicy Bypass -File audit\build_locked.ps1 -Configuration Debug
# 2) 证据自测
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\verify_frame_pipeline.ps1 -Configuration Release -EvidenceOnly -RunId lead-m6-evidence-only
# 3) 最终帧验证（Release + Debug）
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\verify_frame_pipeline.ps1 -Configuration Release -SkipBuild -Modes baseline,trace,ui -RunId lead-m6-final-release
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\verify_frame_pipeline.ps1 -Configuration Debug  -SkipBuild -Modes baseline,trace,ui -RunId lead-m6-final-debug
# 4) T24/write-fail 子例（Release + Debug）
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\verify_frame_pipeline.ps1 -Configuration Release -SkipBuild -Modes ui -Subcases T24/write-fail -RunId lead-m6-final-release-t24
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\verify_frame_pipeline.ps1 -Configuration Debug  -SkipBuild -Modes ui -Subcases T24/write-fail -RunId lead-m6-final-debug-t24
# 5) 全量 + 回归（8 步）
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\verify_frame_pipeline.ps1 -Configuration Release -SkipBuild -Modes baseline,trace,time,scene,view,rhi,ui -RunId lead-m6-regress-release
powershell.exe -NoProfile -ExecutionPolicy Bypass -File audit\run\m6\run_regressions.ps1
```

- 证据位置：`audit\run\frame\<RunId>\<Config>\single\<baseline|trace|ui>\...\manifest.json` 与 stdout/stderr/trace/捕获图；`audit\run\m6\*.log`、`audit\run\m6\regression_summary.txt`、`audit\run\m6\mt-golden-<cfg>.md`。
