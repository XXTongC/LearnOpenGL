# 开工预检 · 2026-12-22

[项目设计书](../README.md) · [旧程序采样记录](preflight.csv) · [GL 初筛](gl-inventory.csv) · [实施后的验收矩阵](../docs/06-verification.md)

## 范围和可信度

- 原分支 codex/text2-refactor 对应 389ee34。创建 codex/multithread-render 时无已跟踪源码差异，保留既有未跟踪 project.ini。设计分支尚无新运行逻辑。
- 实际使用已有 `x64/Release/text2.exe` 与 `x64/Debug/text2.exe` 的隔离副本，未重编。比对源文件与副本 exe 的 SHA-256，值见 CSV。此次没有从提交重新构建以认证二进制来源。
- 工作目录 `audit/mt-preflight-389ee34-1222b`。shaders、Texture、fbx 联接至当前检出，复制 Content/VFX 和 scene/samples。执行 `tools/verify_vfx.ps1 -SkipBuild -Configuration <cfg> -RepoRoot <隔离目录>` 及三个直接验证入口。首次目录 `audit/mt-preflight-389ee34-1222` 未建 Log，Logger.cpp L37–40 输出 Failed to open logfile，Release 脚本正确判失败。新目录补建 Log 后重跑，无修改程序与校验规则。
- 本机临时目录不作为可移交依赖。交付可复核的配置、摘要和散列，不入库 EXE、大图和机器日志。工作副本中的重复二进制与重复输出可清理。

## 实际观测

| 项 | Release | Debug |
|---|---:|---:|
| VFX core / render / solar / editor / perf | 26 / 23 / 18 / 23 / 14 | 26 / 23 / 18 / 23 / 14 |
| VFX 合计，脚本判定 | 104/104 通过 | 104/104 通过 |
| CPU 更新及构建中位 ms | 0.1720 | 0.9022 |
| 帧 P95 增量 ms | 0.3638 | 2.5793 |
| GPU 通道中位 ms | 0.0019 | 0.0147 |
| 原 VFX 预算，strict=no | within | exceeded |
| --verify-world-authority-perf | passed=yes | passed=yes |
| --verify-scene-reload-failure | passed=yes | passed=yes |
| --verify-solar-system-belt-timing | 948 / 1200 | 948 / 1200 |

设备 AMD Radeon(TM) Graphics，1280×720。VFX 性能模式为旧驱动的完整测试。**Debug 的 CPU 与帧增量超出原预算**，两配置都未开严格预算，脚本通过与性能达标分开登记。以上数据不能与旧 1080p 结果直接比较，也没有任何双线程加速结论。

世界权威静止测试为 300 帧、128 节点，两配置均记录 38400 次访问、38700 次子列表拷贝，idleStageDelta、idlePublishDelta、idleVersionDelta、idleFullExports 均为 0。这里存在诊断遍历成本。坏场景回滚两组都发出两条缺失测试模型 missing_reload_failure_geometry.obj 的诊断，stderr 各 160 字节。与故障夹具一致，保留原文含义，不能普遍忽略 stderr。

## 已发现的图像基线风险

每个配置独立启动三次 `--verify-solar-system-belt-timing`，固定 120 Tick，六次可见实例均为 948。第 2、3 轮各自对比同配置第 1 轮的 PPM RGB 字节。按任意通道不同计一个像素，MAE 按全部 2764800 个通道绝对差平均。

| 配置与轮次 | 差异像素 / 921600 | 最大通道差 / 255 | MAE，0–255 尺度 | 当轮 PPM SHA-256 |
|---|---:|---:|---:|---|
| Release 2 | 54 | 14 | 0.00020544 | `1C1C9F2887FA226B7E45763FA24182ADB274C3796BB12F895A79FAE8218C4BDA` |
| Release 3 | 157 | 17 | 0.00063187 | `A938E01201DCAA8F7CAF50CA8DC678B9321641DCD5A84F12C44431924B26FF1E` |
| Debug 2 | 99 | 19 | 0.00042788 | `B1DBA0EF32F23F25ED48CC678E1B97C3718D45274D99C109D0334B54F9452E13` |
| Debug 3 | 152 | 19 | 0.00060764 | `8A69698AE23942F0C14191101E31A6C8E120D17DC0CC0519833A617087BE7C67` |

第一轮散列见 CSV。无充分证据认定原因，不能直接把差异像素数定为容差。M0 同构建至少三次并隔离时间 Uniform、外部状态与硬件因素。此项阻止把该图作为严格回归基准，仍可用结构计数和可重复的纯 CPU 夹具继续准备。

## 尚未执行

全量干净构建、完整 Scene/PBR/Golden、1080p 新对照、真实显示延迟、人工交互和新增 T01–T24 均未执行。M0、M10 按 [开工手册](../docs/11-handoff.md) 和 [预算](../docs/05-issues.md) 独立补齐。

## 2026-12-27　输入与并行

[PROD-16 复验](prod16-latency-20261227.md) 补充 759789f 之后的同版六轮、外部消息投递、阴影图像和 T01～T22 回归。上文未测项按各自记录日期理解。

## 2026-12-27　PROD-17　资源保护

[PROD-17 资源饱和与异常恢复](prod17-resources-20261227.md) 记录生产故障注入、普通负载独立内存观测、满队列关停与换景排空，附可核对的计数和复测入口。
