# 11　开工与版本控制手册

[项目设计书](../README.md) · [任务](03-plan-and-progress.md) · [预检](../acceptance/README.md) · [验收](06-verification.md)

## 当前交付

正式源分支 `codex/text2-refactor` 保持 `389ee34be5788afdad69c99f081dc174cc308b30`。本次从它创建本地 `codex/multithread-render`，首个差异只有 `docs/multithread-render/`。该分支承载后续一期提交。无需重复建同名分支。没有推送或修改远端跟踪。远端若缺这次基线，必须按本地完整提交核对，不能用远端同名分支头替代。

桌面阅读副本位于 `C:\Users\asus\Desktop\works\Render\multithread-render`。正式修订先在仓库改，再核对副本是否被单独编辑，按相对路径和 SHA-256 对比后同步。旧的 vfx-system、world-authority、save-system、edit-system、性能目录和启动脚本维持原状。project.ini 是原有未跟踪根标记，与本次设计无关。

## 接手首日

在源仓库根目录打开 PowerShell。以下检查当前已经可以执行。

~~~powershell
git status --short --branch
git branch --show-current
git merge-base --is-ancestor 389ee34be5788afdad69c99f081dc174cc308b30 HEAD
if ($LASTEXITCODE -ne 0) { throw '源码基线不匹配' }
git log --oneline 389ee34..HEAD
git diff --name-status 389ee34..HEAD
Get-PSDrive -PSProvider FileSystem | Select-Object Name,Free
Get-Item text2.vcxproj,scene/samples/solar_system.scene,Content/VFX/solar-eject.vfx
Get-Item shaders,Texture,fbx
~~~

- 检查分支打印为 codex/multithread-render，首次交接差异仅为本目录。677baa9 是 v1.0 设计提交，接手时使用包含 [12 二次审查](12-second-review.md) 的最新文档版本。遇到其他开发者改动先核对，不清理或覆盖。不要把未跟踪 project.ini 和预检文件一起 add。
- Visual Studio 2022 C++ 工具 v143，x64 Debug/Release，实际 OpenGL 4.6 设备。上一次抽检时 C 盘余量约 1.2 GiB 量级。开始双构建前先检查空间，建议将独立构建树与大批图像、日志放到空间充足的 D 盘。实际容量按产物测算，不在卷满时继续写报告。
- 当前仓库 audit/run 下 shaders、Texture、fbx 是指向本检出的目录联接。新检出或独立基线应重新核对资源指向。禁止 A/B 两套可执行文件读取同一份被修改的着色器。独立运行目录事先建立 Log、out、Config、Saved。verify_vfx 脚本会重建同配置同模式输出，先归档。不要并行共用工作路径。
- 激活自定义环境变量前记录 TEXT2_PROJECT_ROOT 与相关 DSH_* 选项的有效配置，避免记录凭据。明确给出 --project 时以该参数为准。场景用 game:/scene/samples/solar_system.scene。隔离工作目录复制样例和配方，配置不得指向用户正在编辑的文档。
- 代码进入 M0 后以新建干净的基线与候选分别编译。每组场景记录提交、exe、输入、配置、着色器散列、窗口和驱动。现成 exe 抽检无法证明重新构建可重复。

## 现有构建与回归命令

以下是未来执行 M0、M6、M10 时在各自检出根目录使用的原仓库入口。先备份旧证据，确认工作目录和空间。每个命令结束立刻检查退出码。M0 先保留未修改的 A0 对照，在测试夹具接入旧渲染路径后再单独记录对照 A。M10 比较用该标记的构建，不能给 A0 传尚未存在的开关。不要给 Golden 添加 -UpdateBaseline。报告重定向到 out，避免改动跟踪文档。

~~~powershell
foreach ($cfg in 'Debug','Release') {
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\tools\verify_vfx.ps1 -Configuration $cfg
    if ($LASTEXITCODE) { throw "VFX $cfg" }
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\tools\verify_scene.ps1 -Configuration $cfg -SkipBuild
    if ($LASTEXITCODE) { throw "Scene $cfg" }
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\tools\verify_pbr.ps1 -Configuration $cfg -SkipBuild
    if ($LASTEXITCODE) { throw "PBR $cfg" }
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\tools\verify_pbr_golden.ps1 -Configuration $cfg -SkipBuild -ReportPath "out/mt-golden-$cfg.md"
    if ($LASTEXITCODE) { throw "Golden $cfg" }
    # 每轮先归档当前配置的 out 和 audit/run 结果，再复用这些目录。
}
~~~

原验证工具按已有默认模式运行。现有 scene 脚本包含 --verify-world-authority、--verify-world-authority-perf 和 --verify-scene-reload-failure。另在独立工作目录复跑 --verify-solar-system-belt-timing。手动入口为 `scene/solar/launcher/launchsolar.ps1 -Preset interactive-release`。桌面启动器有固定检出路径回退，跨检出实验始终核对真实 exe。旧入口通过只证明同步兼容。

## 新命令举例（实施后才可用）

M0 首先交付 `-Modes baseline -Cases T01` 和旧路径对照能力。到 M1 才有追踪参数，M8 才接受真实设备 threaded。计划中的 `Check Txx` 展开为下列方式。将模式和 Cases 按 06 表替换。单个或多个测试均指定 ID。M7 的 queue 模式在 single 入口内部驱动假消费者，M8 开始验证真实 threaded。M10 不加过滤完整跑两种配置。

~~~powershell
& powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\tools\verify_frame_pipeline.ps1 -Configuration Debug -Execution single -Modes baseline -Cases T01 -RunId m0-debug-01
& powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\tools\verify_frame_pipeline.ps1 -Configuration Debug -Execution single -Modes queue -Cases T15,T16 -RunId m7-queue-01
& powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\tools\verify_frame_pipeline.ps1 -Configuration Release -Execution both -RunId m10-release-01
~~~

新驱动必须首先验证参数、当前 runId 唯一性和证据隔离，再启动子进程。追踪档位、模式和采样由子用例选择。非零立即报错，继续的诊断项不得覆盖原失败。C01 参数未落地前不要用旧程序“测试”这些开关。

## 交接与回退

1. 以 M 号分开审阅，每项写明修改范围、关联 T 号、失败记录、成功记录、未测项和前一个通过的提交。源码、项目文件、相关契约和测试一同提交。03 状态在证据齐全后登记。大图、构建物与原始追踪放隔离目录，Git 只收摘要、清单、散列和必要的小型夹具。
2. 崩溃或延迟退化先结束应用并在下一次启动显式选 single + exact。因两模式共用数据路径，逻辑错误不能仅靠此开关回退。使用已验证的上一个阶段产物，保留失败现场。
3. 代码撤回按依赖逆序逐笔 git revert，遇到冲突先复核。禁止强推、清空工作树或覆盖未提交修改。仅要运行旧版可切回原分支的独立检出，并重建匹配的 exe 和资源。Git 切换不会替换被忽略的二进制。
4. 合入原线前由独立验收人员从头复建，使用相同输入，不复用开发过程截图。确认基线无漂移、T01–T24、场景兼容和人工项。未通过时保留试验分支，原线不动。后续独立 RHIT 需另开实验线。
