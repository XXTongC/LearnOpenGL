#Requires -Version 5.1
[CmdletBinding()]
param(
    [ValidateSet('Debug','Release')][string]$Configuration = 'Debug',
    [ValidateSet('single','threaded','both')][string]$Execution = 'single',
    [string]$Modes = '',
    [string]$Cases = '',
    [string]$Subcases = '',
    [string]$RunId = '',
    [switch]$SkipBuild,
    [string]$ExePath = '',
    [string]$RunRoot = '',
    [ValidateRange(1,1000000)][int]$Frames = 120,
    [ValidateSet('solar','solar-follow','editor','pressure')][string]$Fixture = 'solar',
    [ValidateRange(640,3840)][int]$Width = 1280,
    [ValidateRange(360,2160)][int]$Height = 720,
    [switch]$BeltShadows,
    [ValidateRange(10,3600)][int]$TimeoutSeconds = 600,
    [switch]$EvidenceOnly
)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
if ($Execution -ne 'single' -or ($Modes -and $Modes -cne 'baseline') -or
    ($Cases -and $Cases -cne 'T01') -or $Subcases) {
    Write-Error 'Requested mode or check is not implemented at M0.' -ErrorAction Continue
    exit 2
}
# No unfiltered run is allowed to claim full phase coverage while only M0 exists.
if (!$Modes -and !$Cases -and !$EvidenceOnly) {
    Write-Error 'All-mode verification is not yet implemented. Select -Modes baseline.' -ErrorAction Continue
    exit 2
}
if (!$RunId) { $RunId = 'm0-' + [guid]::NewGuid().ToString('N') }
if ($RunId -cnotmatch '^[A-Za-z0-9_-]{1,64}$') { exit 2 }
if (!$RunRoot) { $RunRoot = Join-Path $repo 'audit\run\frame' }
if ($ExePath -and !$SkipBuild -and !$EvidenceOnly) {
    Write-Error 'Use -SkipBuild when selecting an external executable.' -ErrorAction Continue
    exit 2
}
if (!$ExePath) { $ExePath = Join-Path $repo "x64\$Configuration\text2.exe" }
if (!$SkipBuild -and !$EvidenceOnly) {
    $msbuild = & (Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe') -latest -products * -requires Microsoft.Component.MSBuild -find 'MSBuild\**\Bin\MSBuild.exe' | Select-Object -First 1
    if (!$msbuild) { throw 'MSBuild not found' }
    & $msbuild (Join-Path $repo 'text2.vcxproj') "/p:Configuration=$Configuration" /p:Platform=x64 /m /v:minimal /nologo
    if ($LASTEXITCODE) { exit 1 }
}
if (!$EvidenceOnly) { $ExePath = (Resolve-Path -LiteralPath $ExePath).Path }
$run = Join-Path $RunRoot $RunId
New-Item -ItemType Directory -Path $RunRoot -Force | Out-Null
try {
    New-Item -ItemType Directory -Path $run -ErrorAction Stop | Out-Null
} catch {
    if (!(Test-Path -LiteralPath $run)) { throw }
    Write-Error "RunId already exists: $RunId" -ErrorAction Continue
    exit 2
}
$run = (Resolve-Path -LiteralPath $run).Path
$dir = Join-Path $run "$Configuration\single\baseline"
New-Item -ItemType Directory -Path $dir -Force | Out-Null
& (Join-Path $PSScriptRoot 'test_frame_evidence.ps1') *> (Join-Path $dir 'evidence-tests.log')
Get-Content (Join-Path $dir 'evidence-tests.log')
if ($EvidenceOnly) {
    Write-Host 'Evidence validator self-tests passed. No engine case executed.'
    exit 0
}
Import-Module (Join-Path $PSScriptRoot 'frame_evidence.psm1') -Force
foreach ($name in 'Log','out','Config','Saved','Content','scene') {
    New-Item -ItemType Directory -Path (Join-Path $dir $name) | Out-Null
}
foreach ($name in 'shaders','Texture','fbx') {
    New-Item -ItemType Junction -Path (Join-Path $dir $name) -Target (Join-Path $repo $name) | Out-Null
}
Copy-Item -Recurse -LiteralPath (Join-Path $repo 'Content\VFX') -Destination (Join-Path $dir 'Content')
Copy-Item -Recurse -LiteralPath (Join-Path $repo 'scene\samples') -Destination (Join-Path $dir 'scene')
Copy-Item -Path (Join-Path $repo 'config\*.example.ini') -Destination (Join-Path $dir 'Config')
[IO.File]::WriteAllText((Join-Path $dir 'project.ini'), '# Project root marker')
$argsList = @('--verify-frame-pipeline=baseline', "--frame-run-id=$RunId",
    '--render-execution=single','--render-sampling=exact','--frame-trace=off',
    "--frame-baseline-fixture=$Fixture","--verify-frame-limit=$Frames",'--project=.')
if ($BeltShadows) { $argsList += '--belt-shadows' }
$manifest = [ordered]@{
    runId = $RunId; configuration = $Configuration; requested = 'single'; sampling = 'exact'
    commit = (& git -C $repo rev-parse HEAD); worktree = @(& git -C $repo status --porcelain)
    executable = $ExePath; executableHash = (Get-FileHash -LiteralPath $ExePath).Hash
    arguments = $argsList; workingDirectory = $dir; machine = $env:COMPUTERNAME
    fixture = $Fixture; expectedFrames = $Frames; requestedWidth = $Width; requestedHeight = $Height
    shaderHashes = @(Get-ChildItem -LiteralPath (Join-Path $repo 'shaders') -File -Recurse | ForEach-Object {
        [ordered]@{ path = $_.FullName.Substring($repo.Length + 1); sha256 = (Get-FileHash $_.FullName).Hash }
    })
    inputs = @(Get-ChildItem -LiteralPath (Join-Path $dir 'Content'),(Join-Path $dir 'scene'),(Join-Path $dir 'Config') -File -Recurse | ForEach-Object {
        [ordered]@{ path = $_.FullName.Substring($dir.Length + 1); sha256 = (Get-FileHash $_.FullName).Hash }
    })
}
$manifestPath = Join-Path $dir 'manifest.json'
$started = [DateTime]::UtcNow
$manifest.startedUtc = $started.ToString('o')
$manifest | ConvertTo-Json -Depth 8 | Set-Content -Encoding UTF8 $manifestPath
$stdout = Join-Path $dir 'stdout.log'
$stderr = Join-Path $dir 'stderr.log'
$captureName = if ($Fixture -like 'solar*') { 'solar_system_belt_timing_verification.ppm' } else { 'frame_baseline_verification.ppm' }
$capture = Join-Path (Join-Path $dir 'out') $captureName
$oldWidth = $env:DSH_VFX_VERIFY_WIDTH
$oldHeight = $env:DSH_VFX_VERIFY_HEIGHT
try {
    $env:DSH_VFX_VERIFY_WIDTH = "$Width"
    $env:DSH_VFX_VERIFY_HEIGHT = "$Height"
    $child = Start-Process -FilePath $ExePath -ArgumentList $argsList -WorkingDirectory $dir -WindowStyle Hidden -PassThru -RedirectStandardOutput $stdout -RedirectStandardError $stderr
} finally {
    $env:DSH_VFX_VERIFY_WIDTH = $oldWidth
    $env:DSH_VFX_VERIFY_HEIGHT = $oldHeight
}
# Keep the process handle alive to preserve the actual exit code on Windows
# PowerShell after the child has exited.
$null = $child.Handle
Write-Host "Started process $($child.Id)"
try {
    Wait-Process -Id $child.Id -Timeout $TimeoutSeconds -ErrorAction Stop
} catch {
    # Wait-Process can race a fast exit. Only stop the child if it remains live.
}
if (!$child.HasExited) {
    Stop-Process -Id $child.Id -ErrorAction SilentlyContinue
    $manifest.result = 'Timeout'
    $manifest | ConvertTo-Json -Depth 8 | Set-Content -Encoding UTF8 $manifestPath
    exit 3
}
$exitCode = $child.ExitCode
if ($null -eq $exitCode) { throw 'Child exit code unavailable' }
Write-Host "Process exited $exitCode"
$result = Test-FrameEvidence -RunId $RunId -Execution single -StartedUtc $started -ExitCode $exitCode -Stdout $stdout -Stderr $stderr -Capture $capture -RequiredChecks @('T01/manifest')
Write-Host "Evidence checked $($result.Code)"
$manifest.exitCode = [int]$exitCode
$manifest.result = @{ code = [string]$result.Code; detail = [string]$result.Detail }
$manifest.completedUtc = [DateTime]::UtcNow.ToString('o')
if (Test-Path -LiteralPath $capture) { $manifest.captureHash = (Get-FileHash -LiteralPath $capture).Hash }
$boundaryPath = Join-Path $dir 'out\frame-boundaries.csv'
if ($result.Code -eq 'Ok') {
    $result = Test-FrameBoundaries -Path $boundaryPath -StartedUtc $started -ExpectedFrames $Frames
    if ($result.Code -eq 'Ok') {
        $manifest.boundariesHash = (Get-FileHash -LiteralPath $boundaryPath).Hash
    }
}
if ($Fixture -eq 'editor' -or $Fixture -eq 'pressure') {
    $replayPath = Join-Path $dir 'out\frame-baseline-replay.csv'
    $scenePath = Join-Path $dir 'out\frame-baseline.scene'
    if ($result.Code -eq 'Ok' -and (!(Test-Path -LiteralPath $replayPath) -or !(Test-Path -LiteralPath $scenePath))) {
        $result = [pscustomobject]@{Code='MissingReplay'; Detail=$Fixture}
    } elseif ($result.Code -eq 'Ok') {
        $replayRows = @(Import-Csv -LiteralPath $replayPath)
        if ($replayRows.Count -ne $Frames) {
            $result = [pscustomobject]@{Code='WrongReplayCount'; Detail="$($replayRows.Count)"}
        }
        $manifest.replayHash = (Get-FileHash -LiteralPath $replayPath).Hash
        $manifest.generatedSceneHash = (Get-FileHash -LiteralPath $scenePath).Hash
    }
}
$manifest.result = @{ code = [string]$result.Code; detail = [string]$result.Detail }
if (Test-Path -LiteralPath $stdout) {
    $manifest.observations = @([IO.File]::ReadAllLines($stdout) | Where-Object { $_ -match '^(FrameConfig |FrameCheck |FrameBaselineSolar|FrameBaselineReplay|Capture GL renderer:|Belt culling:|Runtime engine lifecycle snapshot stats:)' })
}
$manifest | ConvertTo-Json -Depth 8 | Set-Content -Encoding UTF8 $manifestPath
Write-Host "Frame verification $($result.Code) - $($result.Detail) - $manifestPath"
if ($result.Code -ne 'Ok') { exit 1 }
exit 0
