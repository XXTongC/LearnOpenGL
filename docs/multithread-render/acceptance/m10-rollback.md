# M10 回退演练记录：回到 7c53f42 独立重建并复跑（2026-12-25）

| 条目 | 内容 |
|---|---|
| 负责人 / 任务 | save-p1 / task-79（M10 独立验收·回退演练） |
| 关联 | [M10 独立验收记录](m10-independent-acceptance.md)、[M9 记录](m9-editor-transactions.md) |
| 日期 | 2026-12-25（Asia/Shanghai；实际运行 02:52–03:11） |
| 回退（最后一个已知良好）提交 | `7c53f42dbd7c9412b8cc7dc8a93e71b9faddb864`（`docs(editor): 回填 M9 提交号`，M9 关闭） |
| 主仓库 | `C:\Code\CodeOfC++\OpenGL_test\text2-refactor`（分支 `codex/multithread-render`，演练期间未 checkout / stash / 切分支 / 提交） |
| 独立 worktree | `C:\Code\CodeOfC++\OpenGL_test\text2-m10-rollback`（detached HEAD @ 7c53f42；演练结束已 `git worktree remove --force` 清理） |
| 配置 / 平台 | Release / x64 / Windows（MSBuild 2022） |
| 结论 | **可执行**：构建 exit=0；single 子集 T01、T15、T16、T17、T21 全 Ok；T17 threaded Ok；worktree 已清理 |

## 1. 步骤与原始结果

### 1.1 建 worktree

```
git -C C:\Code\CodeOfC++\OpenGL_test\text2-refactor worktree add C:\Code\CodeOfC++\OpenGL_test\text2-m10-rollback 7c53f42
```

- 命令 exit=0，`HEAD is now at 7c53f42 docs(editor): 回填 M9 提交号`。
- `git -C <worktree> rev-parse HEAD` → `7c53f42dbd7c9412b8cc7dc8a93e71b9faddb864`。
- 磁盘：演练前 C: 空闲 10.25 GB（9.55 GiB），构建完成后 8.04 GB；worktree 的构建产物与日志都在 worktree 内。
- **异常/适配**：`audit/` 在 `.gitignore` 中，7c53f42 的 worktree 不含未跟踪的 `audit\build_locked.ps1`。因此从主仓库把该未跟踪辅助脚本复制到 `<worktree>\audit\build_locked.ps1`（只写入 worktree 的被忽略目录），并创建 `<worktree>\audit\run\m10\rollback\`；未改任何跟踪文件。

### 1.2 构建 Release（worktree 内）

```
powershell.exe -NoProfile -ExecutionPolicy Bypass -File C:\Code\CodeOfC++\OpenGL_test\text2-m10-rollback\audit\build_locked.ps1 -Project C:\Code\CodeOfC++\OpenGL_test\text2-m10-rollback\text2.vcxproj -Configuration Release *> C:\Code\CodeOfC++\OpenGL_test\text2-m10-rollback\audit\run\m10\rollback\build.log
```

- **exit=0**；日志末行：`text2.vcxproj -> C:\Code\CodeOfC++\OpenGL_test\text2-m10-rollback\x64\Release\text2.exe`。
- exe：`<worktree>\x64\Release\text2.exe`，**17,190,912 bytes**，mtime 2026-12-25 03:08:50。
- **SHA256**：`54A0AA38F17E6846F132D33D7969C47B2A16D014C4A2274783A73B26C68D2566`。
- `build_locked.ps1` 的全局 MSBuild 互斥锁按设计串行化构建；日志完整保存在 `build.log`。

### 1.3 复跑 single 子集（worktree 自带 exe/driver，带 `-SkipBuild`）

```
powershell.exe -NoProfile -ExecutionPolicy Bypass -File C:\Code\CodeOfC++\OpenGL_test\text2-m10-rollback\tools\verify_frame_pipeline.ps1 -Configuration Release -SkipBuild -Modes baseline,queue,runtime -RunId m10-rollback-7c53f42 *> C:\Code\CodeOfC++\OpenGL_test\text2-m10-rollback\audit\run\m10\rollback\rollback-run-single.log
```

- **exit=0**。运行摘要行（`rollback-run-single.log` 末行）：

```
Frame verification Ok - T01=Ok;T15=Ok;T16=Ok;T17=Ok;T21=Ok - C:\Code\CodeOfC++\OpenGL_test\text2-m10-rollback\audit\run\frame\m10-rollback-7c53f42
```

- 各 case 实际输出：

| Case | 执行 | 结果行（日志） | stats 行（manifest） |
|---|---|---|---|
| T01 baseline | single | `Frame verification Ok -  - ...\baseline\manifest.json`（`result.code=Ok`） | — |
| T15 | single | `Frame verification Ok - T15/queue/capacity execution=single subchecks=6 - ...\queue\T15\manifest.json` | `FrameQueueStats case=T15 subchecks=6 passed=6 failed=0 failedChecks=0` |
| T16 | single | `Frame verification Ok - T16/queue/ordering execution=single subchecks=2 - ...\queue\T16\manifest.json` | `FrameQueueStats case=T16 subchecks=2 passed=2 failed=0 seeds=2,tickets=10000,modes=2` |
| T17 | single | `Frame verification Ok - T17/runtime/lifecycle execution=single subchecks=7 - ...\runtime\T17\manifest.json` | `FrameRuntimeStats case=T17 subchecks=7 passed=7 failed=0 iterations=20 execution=single` |
| T21 | single | `Frame verification Ok - T21/runtime/resize execution=single subchecks=4 - ...\runtime\T21\manifest.json` | `FrameRuntimeStats case=T21 subchecks=4 passed=4 failed=0 rounds=100 resizes=515 zero=101 swaps=521 skipped=103 captures=23 targetAllocs=516 allocFailures=1` |

### 1.4 复跑 T17 threaded（worktree 自带 exe/driver）

```
powershell.exe -NoProfile -ExecutionPolicy Bypass -File C:\Code\CodeOfC++\OpenGL_test\text2-m10-rollback\tools\verify_frame_pipeline.ps1 -Configuration Release -SkipBuild -Modes runtime -Cases T17 -Execution threaded -RunId m10-rollback-7c53f42-threaded *> C:\Code\CodeOfC++\OpenGL_test\text2-m10-rollback\audit\run\m10\rollback\rollback-run-threaded.log
```

- **exit=0**。日志末行：

```
Frame verification Ok - T17/runtime/lifecycle execution=threaded subchecks=7 - C:\Code\CodeOfC++\OpenGL_test\text2-m10-rollback\audit\run\frame\m10-rollback-7c53f42-threaded\Release\threaded\runtime\T17\manifest.json
```

- stats：`FrameRuntimeStats case=T17 subchecks=7 passed=7 failed=0 iterations=20 execution=threaded`；对比 single 的 7/7 一致。

### 1.5 worktree 状态与清理

- `git -C <worktree> log --oneline -1` → `7c53f42 docs(editor): 回填 M9 提交号`（全哈希如上）。
- `git -C <worktree> status --short` → 空（构建产物 `x64/` 与 `audit/` 均被忽略，工作树干净）。
- 已先复制证据到主仓库 `audit\run\m10\rollback\` 与桌面 `multithread-render\`。
- 清理：`git -C C:\Code\CodeOfC++\OpenGL_test\text2-refactor worktree remove --force C:\Code\CodeOfC++\OpenGL_test\text2-m10-rollback` → exit=0；`git worktree list` 不再列出该 worktree，目录已删除。
- 清理后主仓库 `git status --short`：`?? project.ini`（演练前即存在）；另有其他成员此刻未提交的 `M tools/verify_frame_pipeline.ps1`、`?? tools/compare_frame_runs.ps1`、`?? tools/test_compare_frame_runs.ps1`（非本次演练产生，未触碰）。演练只写主仓库被忽略的 `audit\run\m10\rollback\`。

## 2. 回退命令（复现/生产回退）

1. 临时验证（不改主工作树，推荐）：

```
git -C C:\Code\CodeOfC++\OpenGL_test\text2-refactor worktree add C:\Code\CodeOfC++\OpenGL_test\text2-m10-rollback 7c53f42
powershell.exe -NoProfile -ExecutionPolicy Bypass -File C:\Code\CodeOfC++\OpenGL_test\text2-m10-rollback\audit\build_locked.ps1 -Project C:\Code\CodeOfC++\OpenGL_test\text2-m10-rollback\text2.vcxproj -Configuration Release
powershell.exe -NoProfile -ExecutionPolicy Bypass -File C:\Code\CodeOfC++\OpenGL_test\text2-m10-rollback\tools\verify_frame_pipeline.ps1 -Configuration Release -SkipBuild -Modes baseline,queue,runtime -RunId m10-rollback-7c53f42
git -C C:\Code\CodeOfC++\OpenGL_test\text2-refactor worktree remove --force C:\Code\CodeOfC++\OpenGL_test\text2-m10-rollback
```

（worktree 的 `audit\build_locked.ps1` 是未跟踪文件，按本记录 1.1 从主仓库复制。）

2. 直接回退主工作树：`git checkout 7c53f42`（或 `git switch --detach 7c53f42`），再以 MSBuild Release/x64 重建即可（7c53f42 不依赖 M10 的任何新文件）。

3. **"默认 single" 回退**：7c53f42 的 `RuntimeFramePipelineVerification.h` 中 `std::string execution{ "single" };`，即不传 `--render-execution=threaded`（driver 不传 `-Execution threaded`）时走同步单线程路径（`execution=single`）。本次 single 子集（T01/T15/T16/T17/T21）与 threaded T17 均通过；7c53f42 的 driver 只接受 `single`/`threaded`，`-Execution both` 是 M10 之后新增，7c53f42 不支持，属预期。

## 3. 异常、限制与未覆盖

- 未改主工作树已跟踪文件、未切分支/checkout/stash/提交；未改 docs。
- 只复跑子集：T01 baseline、T15、T16、T17（single + threaded）、T21；未跑全量 24 组、T23/T24、性能对照与人工清单（属 M10 其余任务，不在本演练范围）。
- 未做 `git diff 7c53f42..HEAD` 等价性方案 B（方案 A 已成功，无需 B）。
- 回退提交 `7c53f42` 与当前 HEAD 相同（演练时主仓库就在该提交）；本次证明的是"从 7c53f42 独立 worktree 干净重建 + 子集复跑通过"，而非跨提交回退差异。
- 其它：`audit\` 为未跟踪忽略目录，故 worktree 需复制 `build_locked.ps1`；其余异常无。

## 4. 证据路径

- 主仓库副本 `C:\Code\CodeOfC++\OpenGL_test\text2-refactor\audit\run\m10\rollback\`：
  - `ROLLBACK.md`（本文件）
  - `build.log`、`build.exit`（exit=0）
  - `rollback-run-single.log`、`rollback-run-single.exit`（exit=0）
  - `rollback-run-threaded.log`、`rollback-run-threaded.exit`（exit=0）
  - `manifests\m10-rollback-7c53f42\Release\single\{baseline,queue\T15,queue\T16,runtime\T17,runtime\T21}\manifest.json`；`manifests\m10-rollback-7c53f42-threaded\Release\threaded\runtime\T17\manifest.json`
- 桌面 `C:\Users\asus\Desktop\works\Render\multithread-render\`：
  - `audit-m10-rollback.md`（本文件副本）、上述日志副本、`rollback-manifests\`（6 个 manifest 副本）
- worktree 内原始证据（清理前）：`C:\Code\CodeOfC++\OpenGL_test\text2-m10-rollback\audit\run\frame\m10-rollback-7c53f42*\...`（worktree 已按任务要求删除，manifest 已复制保留）。