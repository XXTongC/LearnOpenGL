# 太阳系测试场景（Solar System）项目文档

> 目标工程：`C:\Code\CodeOfC++\OpenGL_test\text2-refactor`（自研 OpenGL 渲染引擎）
> 文档目录：`C:\Users\asus\Desktop\works\Render`
> 太阳系阶段 3 完成，阶段 4 进度参见本目录 docs。编辑系统第 643 轮已补齐 F1–F6 遗留项及 M2 框选。Debug 与 Release 各通过 34 个场景和 34 个渲染模式。详见 [编辑系统](edit-system/docs/README.md)。

## 启动动态示例

交互示例提供 Debug 与 Release 两个入口：双击 **启动-太阳系-交互.bat**（或在 **启动-菜单.bat** 中选 1）运行 Debug 调试入口；双击 **启动-太阳系-交互-Release.bat**（或菜单选 8）运行 Release 性能入口。两者严格打开同一份 `scene/samples/solar_system.scene`，使用同一套参数、菜单与操作，只有可执行文件不同；运行界面右上角显示平均 FPS，左侧选择天体，右侧调整生成器、镜头过渡与后处理。播放本身不会让文档变成未保存状态。

| 操作 | 效果 |
|---|---|
| 左键拖动、滚轮 | 环绕、缩放 |
| 1–8、0、Esc | 聚焦行星、聚焦太阳、回到概览。Esc 保留模拟参数 |
| F5 或 Restore Initial Scene | 回到本次打开时的镜头、模拟时间、速度、尺度、小行星带与后处理，随后继续播放。未保存时可另存后恢复、放弃或取消 |
| File → Save As | 另存完整动态场景。内置示例禁止覆盖，建议路径是运行目录下的 \`out/solar_copy.scene\`，重名时自动递增 |
| File → Open | 可以打开自己的副本。重新打开后，F5 以该副本的打开状态为准 |
| File → New | 切到普通 World 编辑器。原有面板若堆叠，使用 Edit → Reset Panel Layout |

**Debug 与 Release 入口对照**

| 入口 | 启动方式 | 可执行文件与构建 | 适用场景 |
|---|---|---|---|
| Debug 调试入口 | **启动-太阳系-交互.bat**，或 **启动-菜单.bat** 选 1 | `x64\Debug\text2.exe`（/Od，未优化） | 调试、断点与逐步排查；功能与文档读写验证 |
| Release 性能入口 | **启动-太阳系-交互-Release.bat**，或 **启动-菜单.bat** 选 8 | `x64\Release\text2.exe`（/O2 /GL 优化构建） | 日常体验与性能对照；右上角平均 FPS 可直接与 Debug 入口比较 |

两个入口的场景、参数（`--project=../.. --scene=game:/scene/samples/solar_system.scene --strict-scene-load --use-world-scene-builder`）、菜单、操作与存档格式完全一致，只是替换可执行文件；找不到对应程序时启动器会提示先构建 `Debug|x64` 或 `Release|x64`。以下操作对两个入口均适用。

太阳系以生成器为单位，天体列表用于聚焦。原有概览、地球、木星、过渡、轨道五个出图脚本继续用于自动验证；验证预设与菜单 7 的 34 模式回归仍按 Debug 构建运行，不受 Release 交互入口影响。

## 1. 项目一句话

在当前自研引擎上，搭建一个可交互的太阳系运行模拟测试场景：太阳 + 八大行星 + 月球，压缩尺度以可视；UI 选择天体后相机以电影式运镜过渡到该天体，并支持鼠标环绕、缩放观察；行星呈现面向太阳的明暗面，地球暗面显示城市灯光。

## 2. 文档索引

| 文档 | 内容 | 维护时机 |
|---|---|---|
| [docs/01-requirements.md](docs/01-requirements.md) | 需求、场景规格、验收标准 | 需求变更时 |
| [docs/02-design.md](docs/02-design.md) | 技术方案：渲染路径、材质、相机、尺度参数 | 方案变更时 |
| [docs/03-plan-and-progress.md](docs/03-plan-and-progress.md) | 任务分解、状态标记、进度日志 | **每完成一个任务/每次提交后** |
| [docs/04-decisions.md](docs/04-decisions.md) | 架构决策记录（ADR），含双球位移 hack 评估 | 做技术选择时 |
| [docs/05-issues.md](docs/05-issues.md) | 问题登记：现象 / 原因 / 方案 / 状态 | **遇到问题立即登记** |
| [docs/06-verification.md](docs/06-verification.md) | 验证模式、基线、回归要求 | 验证方案变更时 |
| [docs/08-render-submission-plan.md](docs/08-render-submission-plan.md) | 渲染提交（submission）分层改造：UE 对照、P0–P5 阶段、实测数据 | 提交路径变更时 |
| [save-system/docs/07-scene-authoring-and-extensibility.md](save-system/docs/07-scene-authoring-and-extensibility.md) | 场景保存系统设计（序列化/资产/编辑器/世界分区） | 保存方案变更时 |
| [edit-system/docs/README.md](edit-system/docs/README.md) | 编辑系统（选择/拾取/命令式撤销/文档写回/gizmo）设计总览与索引 | 编辑方案变更时 |
| [edit-system/docs/01-requirements.md](edit-system/docs/01-requirements.md) | 编辑系统需求（FR-E1…E15）、用户故事、非功能指标、验收标准（AC-E1…E10） | 需求变更时 |
| [edit-system/docs/02-design.md](edit-system/docs/02-design.md) | 编辑系统设计：现状事实（file:line）、所有权图、选择/拾取、命令栈（stateRevision/operationSerial）、手势状态机、两区重载、staged registry、LoadPolicy、字段矩阵、4x4 world 矩阵 | 方案变更时 |
| [edit-system/docs/03-plan-and-progress.md](edit-system/docs/03-plan-and-progress.md) | 编辑系统执行阶段 F0–F6（能力编号 E0–E7）、依赖矩阵、需求→契约→任务→验收→里程碑矩阵、进度日志 | 每完成一个任务后 |
| [edit-system/docs/04-decisions.md](edit-system/docs/04-decisions.md) | 编辑系统 ADR-E001…E020（权威数据、两标识状态身份、两区重载与 Engine adopt、手势状态机、LoadPolicy、结构快照、4x4 world 矩阵等） | 做技术选择时 |
| [edit-system/docs/05-issues.md](edit-system/docs/05-issues.md) | 编辑系统问题/风险 ISS-E01…E36（文档/源码/测试三列状态，含两轮评审 P1/P2） | 遇到问题立即登记 |
| [edit-system/docs/06-verification.md](edit-system/docs/06-verification.md) | 编辑系统验证模式（含 properties/structure/gizmo/load-policy）、失败注入、回归要求、GUI 手工清单 | 验证方案变更时 |
| [edit-system/edit/selection-design.md](edit-system/edit/selection-design.md) | **选中功能设计书 v1.0**：交互规则、身份解析、输入仲裁、拾取、高亮、验收 S01–S18 | 选择/拾取交互变更时 |
| [edit-system/docs/07-ue5-reference-mapping.md](edit-system/docs/07-ue5-reference-mapping.md) | UE5 机制 → 本项目落点映射（借什么、裁什么；视觉拾取归 M3、材质归 M4） | 参考对标时 |
| [edit-system/docs/08-review-response.md](edit-system/docs/08-review-response.md) | 专家评审（首轮）逐条响应矩阵 | 每次评审后 |
| [edit-system/docs/09-review-second-response.md](edit-system/docs/09-review-second-response.md) | 二审逐条响应矩阵（5 P1 / 9 P2 / P3 + 落差表 + 通过条件证据） | 每次评审后 |
| [性能/太阳系小行星带性能分析-2026-12-17.md](性能/太阳系小行星带性能分析-2026-12-17.md) | 小行星带性能分析：Debug / Release 实测基线、GPU 成本与优化建议（Release 性能入口的依据） | 性能方案变更时 |

## 3. 状态速览

| 阶段 | 内容 | 状态 |
|---|---|---|
| 0 | 文档与方案定稿、工程入口确认 | ☑ 已完成 |
| 1 | 天体材质 + 太阳系静态装配（能看） | ☑ 已完成 |
| 2 | 轨道相机 + 电影式过渡 + 聚焦 UI | ☑ 已完成 |
| 3 | 地球夜景/晨昏线、土星环、轨道线、曝光、大气、小行星带 | ☑ 已完成 |
| 4 | 验证模式 + 回归 + 文档收尾 | ◐ 进行中 |
| 编辑系统 F0 | 两轮评审后的契约修订 | ☑ 已完成 |
| 编辑系统 F1/F2 | 命令基座（EditCommand/手势/UI）、生命周期与所有权基座（两区重载/generation/稳定 ID/world 矩阵/Level play） | ☑ 已完成 |
| 编辑系统 F5 | 选中/拾取：计划已按 `edit/selection-design.md` v1.0 重排为 F5-1…F5-6 + F5-G + F5-V | ◐ 进行中 |

状态图例：☐ 未开始 / ◐ 进行中 / ☑ 已完成 / ⚠ 阻塞

交互入口：Debug 调试入口（菜单 1 / **启动-太阳系-交互.bat**，`x64\Debug\text2.exe`，/Od）与 Release 性能入口（菜单 8 / **启动-太阳系-交互-Release.bat**，`x64\Release\text2.exe`，/O2 /GL）并存，共用同一份场景、菜单与操作；右上角平均 FPS 用于两者对照。

## 4. 关键约束

1. **不改动现有验证场景的行为**：`verify_pbr.ps1` 的 34 个模式必须继续全 pass，PPM 与基线逐字节一致。
2. **太阳系场景独立入口**：新增验证/运行模式，不污染默认 SceneSetup 分支。
3. **确定性**：动画由引擎 tick 驱动，验证模式下用固定时间步长，保证 PPM 可复现。
4. **文档先行**：任务完成必须回写 `03-plan-and-progress.md`；遇到的问题必须进 `05-issues.md`。
5. **双入口同场景**：Debug 与 Release 交互入口只替换可执行文件，共用 `scene/samples/solar_system.scene`、菜单、操作与存档格式；新增入口不改变 Debug 行为。
