# Solar-system test launcher.
#
# Keeps every test scene addressable by name: the console title and the GLFW
# window title both carry the scene name, so several windows stay distinguishable
# in the taskbar. Verification presets also convert the captured PPM to PNG and
# open it when the run finishes.
#
# interactive is the Debug entry (debugging / step-through); interactive-release
# runs the same scene, arguments and menu with the optimized Release build
# (x64\Release\text2.exe) for performance comparison.
#
# Usage (the .bat files in this folder are thin wrappers):
#   powershell -NoProfile -ExecutionPolicy Bypass -File launchsolar.ps1 -Preset earth

[CmdletBinding()]
param(
    [ValidateSet('menu', 'interactive', 'interactive-release', 'overview', 'earth', 'jupiter', 'focus', 'orbit', 'regression')]
    [string]$Preset = 'menu',
    [switch]$NoOpen
)

$ErrorActionPreference = 'Stop'

# The launchers ship inside the engine checkout (scene/solar/launcher), but the
# same folder can also live next to the design docs; resolve whichever applies.
$candidate = Resolve-Path (Join-Path $PSScriptRoot '..\..\..') -ErrorAction SilentlyContinue
$root = if ($candidate -and (Test-Path (Join-Path $candidate 'text2.vcxproj'))) { $candidate.Path } else { 'C:\Code\CodeOfC++\OpenGL_test\text2-refactor' }
$runDir = Join-Path $root 'audit\run'
$debugExe = Join-Path $root 'x64\Debug\text2.exe'
$releaseExe = Join-Path $root 'x64\Release\text2.exe'
$out = Join-Path $runDir 'out'

$scenes = [ordered]@{
    interactive = @{
        Name       = '太阳系 · 场景编辑器（Debug）'
        Hint       = 'Debug 调试入口 · 1-8 聚焦行星 / 9 跟随流星（出现时） / 0 太阳 / Esc 回概览 / F5 恢复初始场景 / File > Save As 保存副本'
        Args       = @('--project=../..', '--scene=game:/scene/samples/solar_system.scene', '--strict-scene-load', '--use-world-scene-builder')
        Verify     = $null
        Executable = 'Debug'
        BuildHint  = 'Debug|x64'
    }
    'interactive-release' = @{
        Name       = '太阳系 · 场景编辑器（Release）'
        Hint       = 'Release 性能入口 · 优化构建 / 性能对照（同场景、同菜单、同参数）· 1-8 聚焦行星 / 9 跟随流星（出现时） / 0 太阳 / Esc 回概览 / F5 恢复初始场景 / File > Save As 保存副本'
        Args       = @('--project=../..', '--scene=game:/scene/samples/solar_system.scene', '--strict-scene-load', '--use-world-scene-builder')
        Verify     = $null
        Executable = 'Release'
        BuildHint  = 'Release|x64'
    }
    overview = @{
        Name  = '验证 · 太阳系概览'
        Hint  = '一次出图：太阳 + 8 行星全景'
        Args  = @('--verify-solar-system')
        Verify = 'solar_system_verification'
    }
    earth = @{
        Name  = '验证 · 地球特写'
        Hint  = '晨昏线 + 夜面城市灯光（校验日/夜双球）'
        Args  = @('--verify-solar-system-earth')
        Verify = 'solar_system_earth_verification'
    }
    jupiter = @{
        Name  = '验证 · 木星特写'
        Hint  = '木星云带贴图'
        Args  = @('--verify-solar-system-jupiter')
        Verify = 'solar_system_jupiter_verification'
    }
    focus = @{
        Name  = '验证 · 过渡终点（地球）'
        Hint  = '概览→地球聚焦动画结束帧'
        Args  = @('--verify-solar-system-focus')
        Verify = 'solar_system_focus_verification'
    }
    orbit = @{
        Name  = '验证 · 地球轨道视角'
        Hint  = '叠加 40° 轨道偏移的地球视角'
        Args  = @('--verify-solar-system-orbit')
        Verify = 'solar_system_orbit_verification'
    }
}

function Write-Banner([string]$title, [string]$hint) {
    Write-Host ''
    Write-Host ('=' * 68) -ForegroundColor DarkCyan
    Write-Host ("  $title") -ForegroundColor Cyan
    if ($hint) { Write-Host ("  $hint") -ForegroundColor DarkGray }
    Write-Host ('=' * 68) -ForegroundColor DarkCyan
    Write-Host ''
}

function Get-AppWindow([int]$processId) {
    if (-not ('SolarLauncher.Win32' -as [type])) {
        Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;

namespace SolarLauncher {
    public static class Win32 {
        public delegate bool EnumProc(IntPtr hWnd, IntPtr lParam);

        [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc callback, IntPtr lParam);
        [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr hWnd, out uint processId);
        [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr hWnd);
        [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr hWnd, out RECT rect);
        [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern bool SetWindowTextW(IntPtr hWnd, string text);

        [StructLayout(LayoutKind.Sequential)]
        public struct RECT { public int Left, Top, Right, Bottom; }

        public static IntPtr FindMainWindow(int processId) {
            IntPtr found = IntPtr.Zero;
            EnumWindows(delegate (IntPtr hWnd, IntPtr lParam) {
                uint pid;
                GetWindowThreadProcessId(hWnd, out pid);
                if (pid != (uint)processId || !IsWindowVisible(hWnd)) { return true; }
                RECT rect;
                if (!GetWindowRect(hWnd, out rect)) { return true; }
                if (rect.Right - rect.Left >= 1000) { found = hWnd; return false; }
                return true;
            }, IntPtr.Zero);
            return found;
        }
    }
}
"@
    }

    $deadline = (Get-Date).AddSeconds(20)
    while ((Get-Date) -lt $deadline) {
        $window = [SolarLauncher.Win32]::FindMainWindow($processId)
        if ($window -ne [IntPtr]::Zero) { return $window }
        Start-Sleep -Milliseconds 200
    }
    return [IntPtr]::Zero
}

function Start-Scene([string]$key) {
    $scene = $scenes[$key]
    $exe = if ($scene.Executable -eq 'Release') { $releaseExe } else { $debugExe }
    $buildHint = if ($scene.BuildHint) { $scene.BuildHint } else { 'Debug|x64' }
    if (-not (Test-Path $exe)) {
        Write-Host "找不到 $exe" -ForegroundColor Red
        Write-Host "先构建 $buildHint：msbuild text2.vcxproj /p:Configuration=$($buildHint.Split('|')[0]) /p:Platform=x64" -ForegroundColor Yellow
        return
    }

    $Host.UI.RawUI.WindowTitle = "太阳系测试 · $($scene.Name)"
    Write-Banner $scene.Name $scene.Hint

    $process = Start-Process -FilePath $exe -ArgumentList $scene.Args -WorkingDirectory $runDir -PassThru

    # Rename the GLFW window so several scenes are distinguishable in the taskbar.
    $window = Get-AppWindow $process.Id
    if ($window -ne [IntPtr]::Zero) {
        [void][SolarLauncher.Win32]::SetWindowTextW($window, $scene.Name)
    }

    $process.WaitForExit()
    $code = $process.ExitCode

    if ($scene.Verify) {
        $ppm = Join-Path $out "$($scene.Verify).ppm"
        $png = Join-Path $out "$($scene.Verify).png"
        if (Test-Path $ppm) {
            & python (Join-Path $root 'audit\ppm2png.py') $ppm $png | Out-Null
            if (Test-Path $png) {
                Write-Host "截图已生成: $png" -ForegroundColor Green
                if (-not $NoOpen) { Start-Process $png }
            }
        }
    }

    if ($code -ne 0) { Write-Host "退出码: $code" -ForegroundColor Yellow }
}

function Show-Menu {
    $Host.UI.RawUI.WindowTitle = '太阳系测试 · 启动菜单'
    Write-Host ''
    Write-Host '  太阳系测试场景' -ForegroundColor Cyan
    Write-Host '  1  太阳系场景编辑器（Debug 调试 / 动态示例 / F5 恢复 / 另存副本）' -ForegroundColor White
    Write-Host '  2  验证：太阳系概览' -ForegroundColor Gray
    Write-Host '  3  验证：地球特写（晨昏线 + 夜灯）' -ForegroundColor Gray
    Write-Host '  4  验证：木星特写' -ForegroundColor Gray
    Write-Host '  5  验证：过渡终点（地球聚焦）' -ForegroundColor Gray
    Write-Host '  6  验证：地球轨道视角' -ForegroundColor Gray
    Write-Host '  7  回归：verify_pbr.ps1 全 34 模式（约 1 分钟）' -ForegroundColor Yellow
    Write-Host '  8  太阳系场景编辑器（Release 性能版 / 同场景同菜单 / 性能对照）' -ForegroundColor Green
    Write-Host '     （Debug 入口用于调试；Release 入口用优化构建，日常体验与性能对照请选 8）' -ForegroundColor DarkGray
    Write-Host '  0  退出' -ForegroundColor DarkGray
    Write-Host ''
}

function Invoke-Regression {
    $Host.UI.RawUI.WindowTitle = '太阳系测试 · 34 模式回归'
    Write-Banner '回归 · verify_pbr.ps1（34 模式）' '只跑验证不重建；结果写入 out/pbr_verification_summary.txt'
    & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $root 'tools\verify_pbr.ps1') -SkipBuild -DiscardCaptures
    $summary = Join-Path $out 'pbr_verification_summary.txt'
    if (Test-Path $summary) {
        Write-Host ''
        Write-Host '--- summary tail ---' -ForegroundColor DarkGray
        Get-Content $summary -Tail 6
    }
}

function Read-Preset([string]$text) {
    switch ($text.Trim()) {
        '1' { 'interactive' }
        '2' { 'overview' }
        '3' { 'earth' }
        '4' { 'jupiter' }
        '5' { 'focus' }
        '6' { 'orbit' }
        '7' { 'regression' }
        '8' { 'interactive-release' }
        default { $null }
    }
}

if ($Preset -eq 'menu') {
    Show-Menu
    $choice = Read-Host '输入编号'
    $picked = Read-Preset $choice
    if (-not $picked) { return }
    if ($picked -eq 'regression') { Invoke-Regression }
    else { Start-Scene $picked }
    return
}

if ($Preset -eq 'regression') { Invoke-Regression }
else { Start-Scene $Preset }
