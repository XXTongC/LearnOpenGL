# M0 开工记录 · 2026-12-22

[计划](../docs/03-plan-and-progress.md) · [二次审查](../docs/12-second-review.md)

## 运行身份

- 开发线 codex/multithread-render，设计基线 d855db4，原版源码 389ee34。
- 原版 A0 独立检出 D:\RenderEngineWork\mt-A0-389ee34，MSBuild v143，Debug/Release x64。新入口候选构建目录 D:\RenderEngineWork\mt-A-candidate。运行证据 D:\RenderEngineWork\evidence。
- D 盘承载构建和大体积证据。原有 project.ini 保持不变。A0 原源码未修改。

## 初版交付

- tools/frame_evidence.psm1 校验证据时间、进程状态、运行身份、检查项覆盖/重复、GL 错误及二进制 P6 图像长度。
- tools/test_frame_evidence.ps1 在有效样本及 11 个失败样本上通过。红测先让简化实现误接受缺图，补充 GL 错误拒绝时再现红测。
- application/RuntimeFramePipelineVerification.h/.cpp 接入 baseline 模式，使用原有太阳系带计时路径。tools/test_frame_verification_args.cpp 的 C++20 /Od 与 /O2 独立验证均通过（3 组正常输入、13 组拒绝输入）。旧命令行继续走原分发。
- tools/verify_frame_pipeline.ps1 生成独立运行目录与 manifest，校验本轮捕获与实际运行身份；未实现的模式退出 2。支持外部构建目录的 -SkipBuild -ExePath 与 -RunRoot。当前仅有 solar baseline 入口。
- 二审 C++20 探针已重新用 MSVC 1938 编译，两个优化设置的三类边界测试分别通过 100 次。

## A0 观测

原版 Release 从源码构建成功。verify_vfx（104/104）、verify_scene、verify_pbr、verify_pbr_golden 的退出码均为 0。证据位于 A0 检出的 audit/regression-Release-final。第一次试运行仅凭 EXE 文件存在就启动，遇到链接器占用，四套脚本失败；最终轮在 MSBuild 输出成功后启动，原失败日志保留。

同配置三次 1280×720、120 帧的太阳系捕获均生成有效 PPM。第 2、3 次相对第 1 次均有 114 个像素变化，最大通道差 17，MAE 0.00046224。随后分别打开和关闭 GPU 计时查询复测，关闭时也有 103 个像素差异，打开时两次分别为 114、103 个。保持差分阻断状态，不能据此设定宽松容差。原版 Release 没有因本轮测试改变渲染算法。

## 候选 Release

从源码构建成功。m0-Release-candidate3 的实际子进程 exit=0，单线程、exact、1280×720、120 帧，太阳系可见 948/1200。T01/manifest 检查通过，stderr 为零，PPM SHA-256 为 08554D3D5C964FA315CB01A9D888E7E9C814A22091738FC87665C6504578BCD0。完整 manifest 在外部证据目录。前两次候选测试的 PowerShell 5.1 manifest 序列化未完成，保留失败目录，不能用其中的图片判定成功。修正为只序列化基础值并保留子进程句柄后，第三次通过。

## 尚待关闭

M0 未完成。需要候选 Debug 入口与原版 Debug 回归证据、完善 128 节点交互与 4096 对象压力回放、可见稳定 ID 与时间输入观测、图像基线归因，最终冻结 A 提交及输入版本。当前不使用 T01 单独通过代替整个 M0 或后续多线程验收。
