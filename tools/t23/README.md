# T23 原生回放与计时

适用于 Windows、MSVC v143、Release x64。在仓库根目录运行。保留 A0 和冻结 A 的原始二进制，冻结文件的 SHA-256 由 analyze.py 核对。B 与 C 只切换执行模式。使用新的本机目录，预留约 8 GB 空间。测量器在各次运行的工作目录中建立资源联接，只调整自己创建的 GLFW 测试窗口。

## 编译

在 VS 2022 开发者 PowerShell 中执行。使用同一份场景、着色器、配置与 audit/run/imgui.ini。复测历史版本时优先使用归档的 candidate.exe。重新编译会产生新的散列，应保留版本信息。

```powershell
$run = 'D:/RenderEngineWork/t23-repeat'
New-Item -ItemType Directory $run
msbuild text2.vcxproj /p:Configuration=Release /p:Platform=x64
Copy-Item x64/Release/text2.exe "$run/candidate.exe"
msbuild text2.vcxproj /p:Configuration=Release /p:Platform=x64 /p:T23Probe=true "/p:OutDir=$run/bin/" "/p:IntDir=$run/obj/"
$a0 = 'D:/RenderEngineWork/mt-A0-389ee34/x64/Release/text2.exe'
$a = 'D:/RenderEngineWork/mt-A-candidate/Release/bin/text2.exe'
```

## 串行采集

输入、暂停、内存、CPU 和 GPU 组使用独立的 Probe 构建。该构建会记录验证窗口的光标事件，在内存模式中统计分配并记录 GL 缓冲区上传。常规构建不编译 Probe.cpp。避免在同一机器上并发采集。

```powershell
python -B tools/t23/test_evidence.py
python -B tools/t23/measure.py $run control --a0 $a0 --a $a
foreach ($phase in 'wall','small') {
    python -B tools/t23/measure.py $run $phase --a $a --candidate "$run/candidate.exe"
    if ($LASTEXITCODE) { throw $phase }
}
foreach ($phase in 'pause','memory','cpu','gpu','input') {
    python -B tools/t23/measure.py $run $phase --probe "$run/bin/text2.exe"
    if ($LASTEXITCODE) { throw $phase }
}
python -B tools/t23/measure.py $run soak --candidate "$run/candidate.exe"
python -B tools/t23/analyze.py $run
```

可用 `--cases editor solar shadows` 和 `--cases pressure` 分批采集。同一负载保持六轮，禁止覆盖原轮。分析器可用 `--groups wall input` 只检查已经完成的组。结果保存在 results 下。wall 的首末截图位于第 1、721 帧，冻结 A 仅提供末帧。wall-intervals.csv 的 intervalMs 是相邻交换返回差值，其余时间列以 ns 计。wall-slow.csv 的 before 包含上一交换返回至场景开始的整个区间，不能全部计为等待。A 的 frameBody 和 B/C 的 scene 覆盖范围不同。

输入测试给当前 GLFW 窗口定向投递鼠标移动消息。时间戳起于引擎回调，止于首次消费该次输入的帧交换返回。只测软件路径，未测鼠标硬件、物理显示或画面响应。真实帧时钟与按帧编号重放的场景动作分开。GPU 查询统计仅采用异步返回并带来源编号的结果。内存模式记录渲染槽构建、绘制和截图各阶段普通 C++ new 的存活请求字节峰值，包括在该阶段创建的缓存。未覆盖驱动内部、直接 malloc 与过对齐分配。GL 上传量仅统计有数据的 glBufferData 和 glBufferSubData 调用。

## 如何判定

分析器成功退出仅表示指定组的原始证据通过结构检查。逐项检查 [项目验收门槛](../../docs/multithread-render/docs/05-issues.md) 和 [本次报告](../../docs/multithread-render/acceptance/t23-native-20261226.md)。历史 v1 比较器要求三种负载、与墙钟同次的完整输入数组及第 720 帧截图。冻结程序无输入回调数组，太阳系保留两种投影负载。禁止用帧起点代填回调时间、把第 721 帧标为第 720 帧，或给独立测量填入虚构的同轮字段。
