#Requires -Version 5.1
# Builds and runs the M6 standalone GL self-test for GL_RHI::GlUiDraw
# (tools/test_gl_ui_draw.cpp + application/RuntimeUiPacket.cpp
# + renderer/rhi/gl/GlUiDraw.cpp + third_party/src/glad.c, linked with
# third_party/lib/glfw3.lib). Needs MSVC cl (vcvars64.bat); creates a hidden
# GLFW OpenGL 4.6 core window.
# Exit codes: 0 passed, 1 build/test failure, 2 toolchain or usage problem.
[CmdletBinding()]
param(
    [string]$Repo = '',
    [string]$OutDir = ''
)
$ErrorActionPreference = 'Stop'
if (!$Repo) { $Repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path }
if (!(Test-Path -LiteralPath $Repo -PathType Container)) {
    Write-Error "Repository not found: $Repo" -ErrorAction Continue
    exit 2
}
$Repo = (Resolve-Path -LiteralPath $Repo).Path
if (!$OutDir) { $OutDir = Join-Path $Repo 'audit\run\m6' }
New-Item -ItemType Directory -Path $OutDir -Force | Out-Null
$OutDir = (Resolve-Path -LiteralPath $OutDir).Path

$source = Join-Path $Repo 'tools\test_gl_ui_draw.cpp'
$packetSource = Join-Path $Repo 'application\RuntimeUiPacket.cpp'
$drawSource = Join-Path $Repo 'renderer\rhi\gl\GlUiDraw.cpp'
$gladSource = Join-Path $Repo 'third_party\src\glad.c'
$glfwLib = Join-Path $Repo 'third_party\lib\glfw3.lib'
foreach ($path in @($source, $packetSource, $drawSource, $gladSource, $glfwLib)) {
    if (!(Test-Path -LiteralPath $path -PathType Leaf)) {
        Write-Error "Missing source: $path" -ErrorAction Continue
        exit 2
    }
}

$vcvars = Join-Path ${env:ProgramFiles} 'Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat'
if (!(Test-Path -LiteralPath $vcvars -PathType Leaf)) {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    $install = $null
    if (Test-Path -LiteralPath $vswhere -PathType Leaf) {
        $install = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
    }
    if ($install) { $vcvars = Join-Path $install 'VC\Auxiliary\Build\vcvars64.bat' }
}
if (!(Test-Path -LiteralPath $vcvars -PathType Leaf)) {
    Write-Error 'MSVC vcvars64.bat was not found; the standalone GL harness needs the MSVC toolchain.' -ErrorAction Continue
    exit 2
}

$exe = Join-Path $OutDir 'test_gl_ui_draw.exe'
$objDir = Join-Path $OutDir 'test_gl_ui_draw.obj'
$buildLog = Join-Path $OutDir 'test_gl_ui_draw.build.log'
$runLog = Join-Path $OutDir 'test_gl_ui_draw.log'
$stderrLog = Join-Path $OutDir 'test_gl_ui_draw.stderr.log'
$buildCmd = Join-Path $OutDir 'build_test_gl_ui_draw.cmd'
foreach ($stale in @($exe, $buildLog, $runLog, $stderrLog)) {
    if (Test-Path -LiteralPath $stale) { Remove-Item -LiteralPath $stale -Force }
}
if (Test-Path -LiteralPath $objDir) { Remove-Item -LiteralPath $objDir -Recurse -Force }
New-Item -ItemType Directory -Path $objDir -Force | Out-Null

$batch = @(
    '@echo off',
    "call `"$vcvars`" >nul 2>&1",
    'if errorlevel 1 exit /b 90',
    'where cl >nul 2>&1',
    'if errorlevel 1 exit /b 91',
    "cl /nologo /std:c++20 /EHsc /MDd /D_DEBUG /D_CONSOLE /D_CRT_SECURE_NO_WARNINGS /W3 /Fe:`"$exe`" /Fo:`"$objDir\\`" /I `"$Repo`" /I `"$Repo\third_party`" `"$source`" `"$packetSource`" `"$drawSource`" `"$gladSource`" /link `"$glfwLib`" opengl32.lib gdi32.lib user32.lib shell32.lib > `"$buildLog`" 2>&1",
    'exit /b %errorlevel%'
)
[IO.File]::WriteAllLines($buildCmd, [string[]]$batch, [Text.UTF8Encoding]::new($false))
& $env:ComSpec /c "`"$buildCmd`"" | Out-Null
$buildExit = $LASTEXITCODE
if ($buildExit -eq 90 -or $buildExit -eq 91) {
    Write-Error "MSVC toolchain unavailable (vcvars exit $buildExit)." -ErrorAction Continue
    exit 2
}
if ($buildExit -ne 0 -or !(Test-Path -LiteralPath $exe -PathType Leaf)) {
    if (Test-Path -LiteralPath $buildLog) { Get-Content -LiteralPath $buildLog -Encoding UTF8 | ForEach-Object { Write-Host $_ } }
    Write-Host "test_gl_ui_draw build failed (exit $buildExit)."
    exit 1
}

$psi = New-Object System.Diagnostics.ProcessStartInfo
$psi.FileName = $exe
$psi.Arguments = ''
$psi.WorkingDirectory = $OutDir
$psi.UseShellExecute = $false
$psi.CreateNoWindow = $true
$psi.RedirectStandardOutput = $true
$psi.RedirectStandardError = $true
$process = [System.Diagnostics.Process]::Start($psi)
$stdoutTask = $process.StandardOutput.ReadToEndAsync()
$stderrTask = $process.StandardError.ReadToEndAsync()
$process.WaitForExit()
$runExit = $process.ExitCode
$process.Dispose()
[IO.File]::WriteAllText($runLog, $stdoutTask.Result, [Text.UTF8Encoding]::new($false))
[IO.File]::WriteAllText($stderrLog, $stderrTask.Result, [Text.UTF8Encoding]::new($false))
$output = ''
if (Test-Path -LiteralPath $runLog) { $output = [IO.File]::ReadAllText($runLog) }
$errorText = ''
if (Test-Path -LiteralPath $stderrLog) { $errorText = [IO.File]::ReadAllText($stderrLog) }
$passed = ($runExit -eq 0) -and ($output -match 'GL_UI_DRAW summary: checks=\d+ passed=\d+ failed=0 result=PASS') -and ($errorText.Length -eq 0)
$summary = "test_gl_ui_draw exit=$runExit passed=$(if ($passed) { 'yes' } else { 'no' })"
[IO.File]::AppendAllText($runLog, $summary + "`n", [Text.UTF8Encoding]::new($false))
if ($output) { Write-Host $output.TrimEnd() }
if ($errorText) { Write-Host $errorText.TrimEnd() }
Write-Host $summary
if (!$passed) {
    if (Test-Path -LiteralPath $buildLog) { Write-Host '--- build log ---'; Get-Content -LiteralPath $buildLog -Encoding UTF8 | ForEach-Object { Write-Host $_ } }
    exit 1
}
exit 0
