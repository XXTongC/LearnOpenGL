#Requires -Version 5.1
# Compiles and runs the M9 DisplayHistory pure-CPU unit test
# (tools/test_display_history.cpp + application/RuntimeDisplayHistory.cpp +
# engine/frame/FrameExchange.cpp). No GL, no ImGui, no window, no engine link.
# Logs default to audit\run\m9. Prefers the MSYS2 g++ toolchain
# (C:\msys64\mingw64\bin\g++.exe) and falls back to MSVC cl when g++ is not
# installed.
# Exit codes: 0 passed, 1 build/test failure, 2 toolchain or usage problem.
[CmdletBinding()]
param(
    [string]$Repo = '',
    [string]$OutDir = '',
    [string]$Configuration = 'Debug'
)
$ErrorActionPreference = 'Stop'
if (!$Repo) { $Repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path }
if (!(Test-Path -LiteralPath $Repo -PathType Container)) {
    Write-Error "Repository not found: $Repo" -ErrorAction Continue
    exit 2
}
$Repo = (Resolve-Path -LiteralPath $Repo).Path
if (!$OutDir) { $OutDir = Join-Path $Repo 'audit\run\m9' }
New-Item -ItemType Directory -Path $OutDir -Force | Out-Null
$OutDir = (Resolve-Path -LiteralPath $OutDir).Path
$source = Join-Path $Repo 'tools\test_display_history.cpp'
$historySource = Join-Path $Repo 'application\RuntimeDisplayHistory.cpp'
$exchangeSource = Join-Path $Repo 'engine\frame\FrameExchange.cpp'
foreach ($path in @($source, $historySource, $exchangeSource)) {
    if (!(Test-Path -LiteralPath $path -PathType Leaf)) {
        Write-Error "Missing source: $path" -ErrorAction Continue
        exit 2
    }
}

$exe = Join-Path $OutDir 'test_display_history.exe'
$buildLog = Join-Path $OutDir 'test_display_history.build.log'
$runLog = Join-Path $OutDir 'test_display_history.log'
$stderrLog = Join-Path $OutDir 'test_display_history.stderr.log'
$buildCmd = Join-Path $OutDir 'build_test_display_history.cmd'
foreach ($stale in @($exe, $buildLog, $runLog, $stderrLog)) {
    if (Test-Path -LiteralPath $stale) { Remove-Item -LiteralPath $stale -Force }
}

$gxx = 'C:\msys64\mingw64\bin\g++.exe'
if (!(Test-Path -LiteralPath $gxx -PathType Leaf)) { $gxx = '' }
if ($gxx) {
    # g++ 12 needs -std=c++20; FrameExchange uses std::jthread / std::stop_token (needs -pthread).
    $batch = @(
        '@echo off',
        "`"$gxx`" -std=c++20 -O2 -Wall -Wextra -pthread -I `"$Repo`" -I `"$Repo\third_party`" `"$exchangeSource`" `"$historySource`" `"$source`" -o `"$exe`" > `"$buildLog`" 2>&1",
        'exit /b %errorlevel%'
    )
    [IO.File]::WriteAllLines($buildCmd, [string[]]$batch, [Text.UTF8Encoding]::new($false))
    & $env:ComSpec /c "`"$buildCmd`"" | Out-Null
    $buildExit = $LASTEXITCODE
} else {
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
        Write-Error 'Neither g++ (C:\msys64\mingw64\bin\g++.exe) nor vcvars64.bat was found; a C++20 toolchain is required.' -ErrorAction Continue
        exit 2
    }
    $batch = @(
        '@echo off',
        "call `"$vcvars`" >nul 2>&1",
        'if errorlevel 1 exit /b 90',
        'where cl >nul 2>&1',
        'if errorlevel 1 exit /b 91',
        "cl /nologo /std:c++20 /EHsc /W3 /O2 /Fe:`"$exe`" /Fo:`"$OutDir\\`" `"$exchangeSource`" `"$historySource`" `"$source`" /I `"$Repo`" /I `"$Repo\third_party`" > `"$buildLog`" 2>&1",
        'exit /b %errorlevel%'
    )
    [IO.File]::WriteAllLines($buildCmd, [string[]]$batch, [Text.UTF8Encoding]::new($false))
    & $env:ComSpec /c "`"$buildCmd`"" | Out-Null
    $buildExit = $LASTEXITCODE
    if ($buildExit -eq 90 -or $buildExit -eq 91) {
        Write-Error "C++ toolchain unavailable (vcvars exit $buildExit)." -ErrorAction Continue
        exit 2
    }
}
if ($buildExit -ne 0 -or !(Test-Path -LiteralPath $exe -PathType Leaf)) {
    if (Test-Path -LiteralPath $buildLog) { Get-Content -LiteralPath $buildLog -Encoding UTF8 | ForEach-Object { Write-Host $_ } }
    Write-Host "test_display_history build failed (exit $buildExit)."
    exit 1
}

# Run the test exe through System.Diagnostics.Process with async stream reads (same pattern as
# tools\test_frame_exchange.ps1: Start-Process -Wait with redirected output stalled once on PS 5.1).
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
# The test is pure CPU and non-blocking; the external limit only guards a lost process.
if (!$process.WaitForExit(120000)) {
    try { $process.Kill() } catch { }
    Write-Host 'test_display_history timed out after 120 s (external limit).'
    exit 1
}
$runExit = $process.ExitCode
$process.Dispose()
[IO.File]::WriteAllText($runLog, $stdoutTask.Result, [Text.UTF8Encoding]::new($false))
[IO.File]::WriteAllText($stderrLog, $stderrTask.Result, [Text.UTF8Encoding]::new($false))
$output = ''
if (Test-Path -LiteralPath $runLog) { $output = [IO.File]::ReadAllText($runLog) }
$errorText = ''
if (Test-Path -LiteralPath $stderrLog) { $errorText = [IO.File]::ReadAllText($stderrLog) }
$passed = ($runExit -eq 0) -and ($output -match 'DisplayHistory test: checks=\d+ passed=yes') -and ($errorText.Length -eq 0)
$failCount = 0
if ($output) { $failCount = ([regex]::Matches($output, '(?m)^FAIL ')).Count }
$summary = "test_display_history exit=$runExit passed=$(if ($passed) { 'yes' } else { 'no' }) fails=$failCount"
[IO.File]::AppendAllText($runLog, $summary + "`n", [Text.UTF8Encoding]::new($false))
if ($output) { Write-Host $output.TrimEnd() }
if ($errorText) { Write-Host $errorText.TrimEnd() }
Write-Host $summary
if (!$passed) {
    if (Test-Path -LiteralPath $buildLog) { Write-Host '--- build log ---'; Get-Content -LiteralPath $buildLog -Encoding UTF8 | ForEach-Object { Write-Host $_ } }
    exit 1
}
exit 0
