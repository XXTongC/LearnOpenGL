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

输入测试给当前 GLFW 窗口定向投递鼠标移动消息。时间戳起于引擎回调，止于首次消费该次输入的帧交换返回。只测软件路径，未测鼠标硬件、物理显示或画面响应。真实帧时钟与按帧编号重放的场景动作分开。GPU 查询统计仅采用异步返回并带来源编号的结果。内存模式记录渲染槽构建、绘制和截图各阶段 C++ new 的存活请求字节峰值，包括在该阶段创建的缓存。未覆盖驱动内部和直接 malloc。PROD-17 起纳入过对齐 new。GL 上传量仅统计有数据的 glBufferData 和 glBufferSubData 调用。

## 如何判定

分析器成功退出仅表示指定组的原始证据通过结构检查。逐项检查 [项目验收门槛](../../docs/multithread-render/docs/05-issues.md) 和 [本次报告](../../docs/multithread-render/acceptance/t23-native-20261226.md)。历史 v1 比较器要求三种负载、与墙钟同次的完整输入数组及第 720 帧截图。冻结程序无输入回调数组，太阳系保留两种投影负载。禁止用帧起点代填回调时间、把第 721 帧标为第 720 帧，或给独立测量填入虚构的同轮字段。

## PROD-16 同版复验

此轮使用原生 Release 依赖。默认仓库仅有调试库，若 third_party/lib 缺少三个 Release 静态库，在仓库根目录用 PowerShell 运行以下命令。脚本从固定版本的上游源码构建 Assimp 5.4.3、随附的 zlib 和 GLFW 3.4。需要 Git、CMake、VS 2022 及空的新工作目录。它不会覆盖已有库。装好后再按本页开头编译两个程序，核实 Release 编译命令使用 /MD，链接行没有调试库。

```powershell
./tools/build_release_dependencies.ps1 -WorkDirectory D:/RenderEngineWork/release-deps
```

使用独立的新目录，以下步骤仅核对本轮 B/C，不补写 A 或 A0 记录。普通版本的 wall 与诊断版本的 input 各执行 48 次，避免并发运行其他图形负载。arrival 需要 Windows Python 3.13 或更高版本，使用进程间一致的性能计数器，注入只发往本次创建的窗口。

```powershell
python -B tools/t23/measure.py $run wall --candidate-only --candidate "$run/candidate.exe"
foreach ($group in 'input','arrival','pause','memory') {
    python -B tools/t23/measure.py $run $group --probe "$run/bin/text2.exe"
    if ($LASTEXITCODE) { throw $group }
}
python -B tools/t23/analyze.py $run --groups wall input pause memory --candidate-only
python -B tools/t23/check_prod16.py $run
python -B tools/t23/arrival.py $run
```

check_prod16.py 检查各负载的配对增量、程序和回执，并按负载要求至少一次稳态场景绘制重叠。追加 `--every-round` 会额外要求每一轮都出现重叠。即使不指定该参数，也会逐项列出无交集的轮次。arrival.py 用独立投递的序号校验慢帧是否把时间转移到回调前。详见 [PROD-16 报告](../../docs/multithread-render/acceptance/prod16-latency-20261227.md)。

## PROD-17　资源保护与故障注入

使用 Release x64。先按前文构建正式版和独立探针，指定一个未使用的测试目录和探针绝对路径。下列命令从仓库根目录执行。

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools/test_prod17.ps1 -TimeoutCase
python -B tools/t23/test_evidence.py
python -B tools/t23/measure.py $run memory --probe $probe
python -B tools/t23/analyze.py $run --groups memory
```

-TimeoutCase 额外执行一次 30 秒外部超时。独立目录保存在 audit/run/p17。脚本按已交换帧数判断无进展，测量工具按日志增长监督进程。退出码 1 只在脚本明确注入的失败场景中有效。对带 ResourceSummary 的新日志，检查单槽峰值、页数、退役、截图和回执。memory.csv 的 managed_ 列来自受管资源，原字段保留按构建阶段统计的含义。详情见 [PROD-17 报告](../../docs/multithread-render/acceptance/prod17-resources-20261227.md)。
