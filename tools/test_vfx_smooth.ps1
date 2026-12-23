#Requires -Version 5.1
# Compiles and runs the M2 VfxSmooth unit test (tools/test_vfx_smooth.cpp +
# renderer/vfx/VfxViewBuilder.cpp + engine/vfx/EffectWorld.cpp +
# engine/vfx/EffectRecipe.cpp). Pure CPU, no GL context.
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
if (!$OutDir) { $OutDir = Join-Path $Repo 'audit\run\vfx-smooth-unit' }
New-Item -ItemType Directory -Path $OutDir -Force | Out-Null
$OutDir = (Resolve-Path -LiteralPath $OutDir).Path
$source = Join-Path $Repo 'tools\test_vfx_smooth.cpp'
$builderSource = Join-Path $Repo 'renderer\vfx\VfxViewBuilder.cpp'
$worldSource = Join-Path $Repo 'engine\vfx\EffectWorld.cpp'
$recipeSource = Join-Path $Repo 'engine\vfx\EffectRecipe.cpp'
$trajectorySource = Join-Path $Repo 'engine\trajectory\Trajectory.cpp'
foreach ($path in @($source, $builderSource, $worldSource, $recipeSource, $trajectorySource)) {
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
    Write-Error 'vcvars64.bat not found; Visual Studio 2022 C++ toolchain is required.' -ErrorAction Continue
    exit 2
}

$exe = Join-Path $OutDir 'test_vfx_smooth.exe'
$buildLog = Join-Path $OutDir 'test_vfx_smooth.build.log'
$runLog = Join-Path $OutDir 'test_vfx_smooth.log'
$stderrLog = Join-Path $OutDir 'test_vfx_smooth.stderr.log'
$buildCmd = Join-Path $OutDir 'build_test_vfx_smooth.cmd'
foreach ($stale in @($exe, $buildLog, $runLog, $stderrLog)) {
    if (Test-Path -LiteralPath $stale) { Remove-Item -LiteralPath $stale -Force }
}
$batch = @(
    '@echo off',
    "call `"$vcvars`" >nul 2>&1",
    'if errorlevel 1 exit /b 90',
    'where cl >nul 2>&1',
    'if errorlevel 1 exit /b 91',
    "cl /nologo /std:c++20 /EHsc /W3 /O2 /Fe:`"$exe`" /Fo:`"$OutDir\\`" `"$source`" `"$builderSource`" `"$worldSource`" `"$recipeSource`" `"$trajectorySource`" /I `"$Repo`" /I `"$Repo\third_party`" /I `"$Repo\wrapper`" /I `"$Repo\framework`" /I `"$Repo\renderer`" /I `"$Repo\materials`" /I `"$Repo\mesh`" > `"$buildLog`" 2>&1",
    'exit /b %errorlevel%'
)
[IO.File]::WriteAllLines($buildCmd, [string[]]$batch, [Text.UTF8Encoding]::new($false))
# Invoke cmd directly (no Start-Process -Wait): the batch already redirects compiler output to $buildLog.
& $env:ComSpec /c "`"$buildCmd`"" | Out-Null
$buildExit = $LASTEXITCODE
if ($buildExit -eq 90 -or $buildExit -eq 91) {
    Write-Error "C++ toolchain unavailable (vcvars exit $buildExit)." -ErrorAction Continue
    exit 2
}
if ($buildExit -ne 0 -or !(Test-Path -LiteralPath $exe -PathType Leaf)) {
    if (Test-Path -LiteralPath $buildLog) { Get-Content -LiteralPath $buildLog -Encoding UTF8 | ForEach-Object { Write-Host $_ } }
    Write-Host "test_vfx_smooth build failed (exit $buildExit)."
    exit 1
}

# Run the test exe through System.Diagnostics.Process with async stream reads.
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
$passed = ($runExit -eq 0) -and ($output -match 'VfxSmooth tests passed') -and ($errorText.Length -eq 0)
$summary = "test_vfx_smooth exit=$runExit passed=$(if ($passed) { 'yes' } else { 'no' })"
[IO.File]::AppendAllText($runLog, $summary + "`n", [Text.UTF8Encoding]::new($false))
if ($output) { Write-Host $output.TrimEnd() }
if ($errorText) { Write-Host $errorText.TrimEnd() }
Write-Host $summary
if (!$passed) {
    if (Test-Path -LiteralPath $buildLog) { Write-Host '--- build log ---'; Get-Content -LiteralPath $buildLog -Encoding UTF8 | ForEach-Object { Write-Host $_ } }
    exit 1
}
exit 0
