# M0 开工与关闭记录 · 2026-12-22 至 2026-12-23

[计划](../docs/03-plan-and-progress.md) · [二次审查](../docs/12-second-review.md) · [图像对照](m0-image-samples.csv)

## 运行身份

- 开发线 codex/multithread-render，设计基线 d855db4，原版源码 389ee34（A0）。
- 原版 A0 独立检出 D:\RenderEngineWork\mt-A0-389ee34，MSBuild v143（MSVC 1938），Debug/Release x64，`stdcpp20`、`ConformanceMode=true`。新入口候选构建目录 D:\RenderEngineWork\mt-A-candidate。运行证据 D:\RenderEngineWork\evidence。
- D 盘承载构建和大体积证据。原有未跟踪 project.ini 保持不变，未加入提交。A0 原源码未修改。
- 候选 A 冻结提交：`test(frame): 建立同步基线和证据校验`（提交号见 [03 进度表](../docs/03-plan-and-progress.md) 的 M0 行与 git log）。输入版本：每轮 manifest.json 的 `shaderHashes`、`inputs`、`executableHash` 记录当轮 shaders、Content/VFX、scene/samples、Config 与 EXE 的散列；A 冻结后不再改动这些输入和 A 的渲染路径。

## 工具集与 C++20 探针

- `text2.vcxproj` 两配置 PlatformToolset=v143、LanguageStandard=stdcpp20、ConformanceMode=true；实际编译器 MSVC 1938。
- 探针 D:\RenderEngineWork\mt-Cpp20Probe\probe.cpp 使用 `<latch>`、`<stop_token>`、`<atomic>`、`<condition_variable>`、`<thread>`、`<chrono>` 等 C++20 设施；`/std:c++20` 下 `/Od` 与 `/O2` 两个二进制（probe-Od.exe、probe-O2.exe）各跑三类边界测试 100 次通过。探针二进制与工程二进制分开记录，不混用证据。

## 初版交付

- tools/frame_evidence.psm1 校验证据时间、进程状态、运行身份、检查项覆盖/重复、GL 错误及二进制 P6 图像长度。
- tools/test_frame_evidence.ps1 在有效样本及 11 个失败样本上通过。红测先让简化实现误接受缺图，补充 GL 错误拒绝时再现红测。
- application/RuntimeFramePipelineVerification.h/.cpp 接入 baseline 模式，使用原有太阳系带计时路径。tools/test_frame_verification_args.cpp 的 C++20 /Od 与 /O2 独立验证均通过（3 组正常输入、13 组拒绝输入）。旧命令行继续走原分发。
- tools/verify_frame_pipeline.ps1 生成独立运行目录与 manifest，校验本轮捕获与实际运行身份；未实现的模式退出 2。支持外部构建目录的 -SkipBuild -ExePath 与 -RunRoot。
- 二审 C++20 探针已重新用 MSVC 1938 编译，两个优化设置的三类边界测试分别通过 100 次。

## 证据驱动（M0 最终）

- `tools/verify_frame_pipeline.ps1`：`-Configuration Debug|Release`、`-Execution single`、`-Modes`、`-Cases`、`-RunId`、`-SkipBuild`、`-ExePath`、`-RunRoot`。每个运行目录独立，写 `manifest.json`（runId、configuration、requested、sampling、commit、worktree、executable、executableHash、arguments、workingDirectory、machine、fixture、expectedFrames、requestedWidth/Height、shaderHashes、inputs、startedUtc、exitCode、result、completedUtc、captureHash、boundariesHash、replayHash、generatedSceneHash、observations）。未实现模式退出 2。
- 回放夹具（`application/RuntimeFrameBaselineReplay.h/.cpp`）：
  - **editor**：128 节点、721 帧；13 drag-begin / 696 drag-update / 12 drag-end，12 次 drag commit；稳定 ID 1..128；opaqueDraws=128；tick 0..720；cameraFov 50；无 VFX。
  - **pressure**：4096 对象、721 帧；animate 721；稳定 ID 1..4096；opaqueDraws=4096；visibleEffects/activeEffects=4、vfxDraws=9、vfxSeeds 1 个；tick 0..720；cameraFov 50。
  - 逐帧动作、种子、计数与可见范围写入 `out/frame-baseline-replay.csv`；生成场景 `out/frame-baseline.scene`；边界 `out/frame-boundaries.csv`（frameId,beginNs,drawDoneNs,swapReturnedNs,intervalNs）；捕获 `out/frame_baseline_verification.ppm`（1920×1080，6220817 B）。
  - A 基准进程保留旧循环顺序与调用方式：Poll → swap 上轮 → tick → render → capture；每帧 swap 后记录边界，末帧显式 swap 后收尾。
- `tools/frame_replay_evidence.psm1` 与 `tools/test_frame_replay_evidence.ps1`：14 个有效/负例全部通过（editor-valid、pressure-valid、stale、frame-count、frame-order、missing-draws、missing-vfx、motion-count、stable-id、drag-action、drag-position、camera-nan、stationary-pose、seed-change）。
- `tools/test_frame_evidence.ps1`：12 个 FrameEvidence case + 5 个 FrameBoundary case 全部通过。FrameEvidence：complete、missing-image、stale-image、duplicate-id、nonzero-exit、wrong-run、wrong-mode、failed-check、missing-check、gl-error、truncated-image、stderr；FrameBoundary：complete、missing-tail、duplicate-frame、bad-interval、bad-order。
- `renderer/StableMaterialOrder.h` + `tools/test_stable_material_order.cpp`：按稳定材质键排序，不改变绘制结果；测试通过。

## A0 观测

原版 Release 从源码构建成功。verify_vfx（104/104）、verify_scene、verify_pbr、verify_pbr_golden 的退出码均为 0。证据位于 A0 检出的 audit/regression-Release-final。第一次试运行仅凭 EXE 文件存在就启动，遇到链接器占用，四套脚本失败；最终轮在 MSBuild 输出成功后启动，原失败日志保留。原版 Debug 完整构建与 VFX 104/104、Scene、PBR、Golden 全套回归同样通过（audit/regression-Debug-final）。

同配置三次 1280×720、120 帧的太阳系捕获均生成有效 PPM。第 2、3 次相对第 1 次均有 114 个像素变化，最大通道差 17，MAE 0.00046224。随后分别打开和关闭 GPU 计时查询复测，关闭时也有 103 个像素差异，打开时两次分别为 114、103 个。保持差分阻断状态，不能据此设定宽松容差。原版 Release 没有因本轮测试改变渲染算法。

## 候选 Debug / Release

两配置均从源码构建成功。m0-Release-candidate3 和 m0-Debug-candidate1 的实际子进程 exit=0，单线程、exact、1280×720、120 帧，太阳系可见 948/1200。T01/manifest 检查通过，stderr 为零。完整 manifest 在外部证据目录。前两次 Release 候选测试的 PowerShell 5.1 manifest 序列化未完成，保留失败目录，不能用其中的图片判定成功。修正为只序列化基础值并保留子进程句柄后，第三次通过。

| 配置 | EXE SHA-256 | 成功运行 PPM SHA-256 |
|---|---|---|
| Release | C60734421FCEB90C7716F37C502BE6869EFBFD8A4697D114CB07A0C708B5E9A1 | 08554D3D5C964FA315CB01A9D888E7E9C814A22091738FC87665C6504578BCD0 |
| Debug | 1191E092A971DCC3656504A957C99A2DB9D24A57C130108F37712805CD91A4B5 | 4D93F7A10A30A720EF4975A811E0001000A7217316A6080EF055FB51508F2438 |

候选每配置各三轮正式入口均通过。新增 [图像对照记录](m0-image-samples.csv) 载有 A0、A0 查询开关、候选的 24 条样本。比较工具 tools/compare_frame_images.ps1 输出完整文件散列、差异像素、最大通道差、MAE 与包围框，并验证了人工构造的单像素差异及截断图拒绝。全部候选太阳系截图散列均出现在同配置的原版样本集合中。严格逐字节基线仍受原版本身波动限制；目前只确认本轮未出现新的已观测图像版本。

## 新入口双配置回放（A 候选）

A 候选 EXE：Release `A06962CA20B5A8E12B227C07D5E3C8750B07022D302B8F178F07B38725676566`，Debug `9188DC28B4DE56DE571D506272A644642D7AF98DD1197C752F1E43CAFE46BE00`。每配置各跑 editor、pressure 两个 721 帧夹具，单线程、exact、1920×1080，exit=0，stderr 零字节，manifest/T01 检查通过。证据位于 D:\RenderEngineWork\evidence\m0-v3-<cfg>-<fixture>-721。

| 夹具 | 配置 | 帧数 | 捕获 PPM SHA-256 | 回放 CSV | 边界 CSV |
|---|---|---|---|---|---|
| editor | Release | 721 | `19D438DF97F9AA952CC7BEBFB7E1CFF1A899E7CBA11AE2026A329F8ED4509D78` | 722 行 | 722 行 |
| editor | Debug | 721 | `19D438DF97F9AA952CC7BEBFB7E1CFF1A899E7CBA11AE2026A329F8ED4509D78` | 722 行 | 722 行 |
| pressure | Release | 721 | `8B104861FFD10940F99D08CF4E77501E9BCD488370C9956961DF1F9E78230AC2` | 722 行 | 722 行 |
| pressure | Debug | 721 | `8B104861FFD10940F99D08CF4E77501E9BCD488370C9956961DF1F9E78230AC2` | 722 行 | 722 行 |

editor 与 pressure 的 721 帧捕获在 Release 与 Debug 下逐字节相同，可作为后续 M1+ 的同步基线对照。另保留 5 帧 smoke 运行（m0-v3-Release-editor-smoke、m0-v3-Release-pressure-smoke、m0-replay-agent-editor-smoke-1、m0-replay-agent-pressure-smoke-1），只用于快速冒烟，不计入正式样本。

## 固定图像夹具（120 帧太阳系）

- m0-image-fixed-release-1/2/3：三次 PPM 均为 `1C1C9F2887FA226B7E45763FA24182ADB274C3796BB12F895A79FAE8218C4BDA`，逐字节相同（1280×720，2764816 B）。
- m0-image-fixed-debug-1/2/3：三次 PPM 均为 `4D8E81CF9983C36D83864501D9930C21F1B51FEF25A90CEC2F70F27046263DB5`，逐字节相同。
- 两个固定图像散列分别等于 A0 同配置已观测到的散列（Release 的 A0 第 2/3 轮、Debug 的 A0 第 1/3 轮），说明固定相机+固定种子+固定 120 帧的夹具在同配置内可重复，且未产生新的图像版本。跨配置不同（Release 1C1C9F28… vs Debug 4D8E81CF…），按同配置比较。
- m0-image-release-follow-shadow-off：1920×1080、722 帧边界、关闭带阴影的跟随相机观察运行，PPM `61599F223B915D226269C63BA571F573EF23AC4CD9670BEA7297C3E8CE2A1D5C`；分辨率与固定图像夹具不同，不做逐像素比较。

## 共有场景检查（A0 与 A）

A0 与 A 候选在两配置下均通过同一套原有场景检查（exit=0）：verify_vfx 104/104（core 26、render 23、solar 18、editor 23、perf 14）、verify_scene（Scene verification: passed）、verify_pbr（Result: passed）、verify_pbr_golden（Result: passed）。A 候选 Release/Debug 各三轮 `--verify-solar-system-belt-timing`：Release 三次均为 `1C1C9F2887FA226B7E45763FA24182ADB274C3796BB12F895A79FAE8218C4BDA`（与 A0 Release 第 2/3 轮相同）；Debug 三次均为 `4D8E81CF9983C36D83864501D9930C21F1B51FEF25A90CEC2F70F27046263DB5`（与 A0 Debug 第 1/3 轮相同）。A 候选未跑旧 VFX perf 之外的性能改善结论，未测性能改善。

注：A 候选首次回归时隔离运行目录缺少 shaders 联接，日志出现 `Shader Load Error: unable to open file: shaders/ibl/capture.vert`，该轮太阳系散列无效；补齐 shaders/Texture/fbx/Content 联接后重跑，上表为有效结果。

## 图像基线归因与阻塞

- A0 自身同构建三次太阳系捕获存在 103–157 像素、最大通道差 17–19 的波动（见 [m0-image-samples.csv](m0-image-samples.csv)）；GPU 查询开关不消除波动。因此不设宽松容差，不把该图作为严格逐字节回归基准。严格逐字节基线仍阻塞，只允许继续与受影响图像无关的工作。
- 新入口的 editor/pressure 721 帧捕获在 Release 与 Debug 下逐字节相同，可作为后续同步基线对照。
- 固定图像夹具同配置 3 次逐字节相同；跨配置不同，按同配置比较。
- 候选 A 太阳系截图散列均出现在同配置原版样本集合中（1C1C9F28…、4D8E81CF…、4D93F7A1…、F35BD5DD…、62FCA778… 等）。

## 冻结与未关闭项

- A 提交：M0 提交 `test(frame): 建立同步基线和证据校验`（提交号见 03 进度表 M0 行）。输入版本：manifest 中 `shaderHashes`/`inputs` 记录（shaders、Content/VFX、scene/samples、Config）。
- 后续 M1+ 只能在 A 之上追加，不得回改 A 的渲染路径来构造对照。
- 未关闭项：原版太阳系捕获逐字节不稳定（阻塞严格图像基线）；未做真 GPU 延迟/显示延迟测量；T04–T24 未执行。
