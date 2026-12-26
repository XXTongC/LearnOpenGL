# Exercise the normal application entry, including ImGui and the forward renderer.
param([ValidateSet('Release','Debug')][string]$Configuration = 'Release')
$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot
$exe = Join-Path $repo "x64\$Configuration\text2.exe"
$logRoot = Join-Path $repo "audit\run\production-$Configuration"
$cwd = Join-Path $logRoot ('probe-'+[guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path "$cwd/out","$cwd/Log","$cwd/Saved" -Force | Out-Null
foreach ($folder in 'Content','shaders','Texture','fbx','scene','config') {
    New-Item -ItemType Junction -Path "$cwd/$folder" -Target "$repo/$folder" | Out-Null
}
$ini = Join-Path $repo 'audit/run/imgui.ini'
if (!(Test-Path $ini)) { $ini = Join-Path $repo 'imgui.ini' }
$project = '--project="' + $repo + '"'
function Invoke-FrameProbe([string]$name, [string[]]$options, [int]$expected) {
    $log = Join-Path $logRoot "$name.log"
    $err = Join-Path $logRoot "$name.err"
    Copy-Item $ini "$cwd/imgui.ini" -Force
    $process = Start-Process -FilePath $exe -ArgumentList $options -WorkingDirectory $cwd -WindowStyle Hidden -RedirectStandardOutput $log -RedirectStandardError $err -PassThru
    $null = $process.Handle
    if (!$process.WaitForExit(60000)) {
        $process.Kill()
        throw "$name timed out"
    }
    $process.WaitForExit()
    if ($process.ExitCode -ne $expected) { throw "$name exit $($process.ExitCode) expected $expected. See $err" }
    Get-Content $log,$err
}
$rejected = Invoke-FrameProbe 'unsupported' @('--verify-editor-picking','--render-execution=threaded') 2
if (!($rejected -match 'Unsupported')) { throw 'Missing capability diagnostic' }
$sample = Get-Content (Join-Path $repo 'scene/samples/solar_system.scene') -Raw
$meteor = $sample.Replace('beltEnabled=0','beltEnabled=1').Replace('[scene.settings]',@'
[scene.settings]
ejectVersion=1
ejectEnabled=1
ejectSeed=2468
'@)
Set-Content -LiteralPath (Join-Path $cwd 'meteor.scene') -Value $meteor -Encoding ascii
foreach ($scene in 'editor','solar','meteor') {
    $limit = if ($scene -eq 'meteor') { 120 } else { 12 }
    foreach ($mode in 'single','threaded') {
        $name = "$scene-$mode"
        $options = @("--render-execution=$mode","--verify-frame-limit=$limit")
        if ($scene -eq 'solar') {
            $options += @($project,'--scene=game:/scene/samples/solar_system.scene','--strict-scene-load','--use-world-scene-builder')
        }
        if ($scene -eq 'meteor') {
            $options += @($project,'--scene=meteor.scene','--strict-scene-load','--use-world-scene-builder')
        }
        $probe = $mode -eq 'threaded' -and $scene -eq 'meteor'
        $oldProbe = $env:DSH_TEST_FRAME_BACKPRESSURE
        if ($scene -eq 'meteor') { $env:DSH_TEST_FRAME_BACKPRESSURE = '41' }
        try { $lines = Invoke-FrameProbe $name $options 0 }
        finally { if ($scene -eq 'meteor') { $env:DSH_TEST_FRAME_BACKPRESSURE = $oldProbe } }
        if (!($lines -match "FrameConfig requested=$mode effective=$mode")) { throw "$name missing mode" }
        if ($scene -eq 'solar' -and !($lines -match 'Solar system stats:')) { throw "$name missing solar scene" }
        $frames = @($lines | Where-Object { $_ -match '^PresentedFrame ' })
        if (!($lines -match "ProductionSummary published=$limit collected=$limit swapped=$limit outstanding=0 rejected=0")) { throw "$name retirement failed" }
        if ($frames.Count -ne $limit) { throw "$name missing receipts" }
        if (!($lines -match '^ProductionSummary .* pendingFences=0$')) { throw "$name presentation fence lifetime" }
        if ($frames[0] -notmatch ' fenceChecked=0 ' -or @($frames -match ' fenceChecked=1 ').Count -ne ($limit-1) -or
            @($frames -match ' presentWaitNs=\d+ swapCallNs=\d+').Count -ne $limit) { throw "$name presentation timing" }
        $id = 0
        foreach ($line in $frames) {
            $id++
            if ($line -notmatch "^PresentedFrame id=$id gt=(\d+) owner=(\d+) passes=[1-9]\d* ui=1 rejected=0") { throw "$name invalid receipt $line" }
            if (($Matches[1] -ne $Matches[2]) -ne ($mode -eq 'threaded')) { throw "$name wrong owner" }
        }
        if ($probe) {
            if (!($lines -match '^FramePressure held=41 published=42 blocked=43 worldCount=42 ')) {
                throw "$name did not publish 42 and block 43 before releasing 41"
            }
            if ($frames -match 'ownerRebinds=[1-9]' -or $frames[-1] -notmatch 'ownerRebinds=0') {
                throw "$name GL ownership changed during production"
            }
            $overlaps = 0
            for ($i=1; $i -lt $frames.Count; ++$i) {
                if ($frames[$i-1] -notmatch 'sceneNs=(\d+),(\d+)') {throw 'Missing RT timestamps'}
                $start=[long]$Matches[1]
                $end=[long]$Matches[2]
                if ($frames[$i] -notmatch 'worldNs=(\d+),(\d+)') {throw 'Missing GT timestamps'}
                if ([long]$Matches[1] -lt $end -and [long]$Matches[2] -gt $start) { ++$overlaps }
            }
            if (!$overlaps) { throw "$name no GT(N+1) / RT(N) overlap" }
            Write-Output "$overlaps cross-frame world/scene overlaps"
        }
        if ($scene -eq 'meteor' -and !($lines -match 'Belt culling: visible [1-9]')) { throw "$name missing belt" }
        if ($scene -eq 'meteor' -and !($frames -match 'vfxDraws=[1-9]')) { throw "$name missing VFX draw" }
        if ($frames[0] -notmatch 'capture=1' -or $frames[-1] -notmatch 'capture=1') { throw "$name missing capture receipt" }
        $slots = @('first','last')
        if ($scene -eq 'meteor') {
            if ($frames[40] -notmatch 'capture=1') { throw "$name missing blocked frame capture" }
            $slots += 'held'
        }
        foreach ($slot in $slots) {
            $source = Join-Path $cwd "out\production-$slot.ppm"
            if (!(Test-Path $source) -or (Get-Item $source).Length -lt 100000) { throw "$name missing $slot capture" }
            $destination = Join-Path $logRoot "$name-$slot.ppm"
            Move-Item -LiteralPath $source -Destination $destination -Force
            if ($mode -eq 'threaded') {
                $reference = Join-Path $logRoot "$scene-single-$slot.ppm"
                if ((Get-FileHash $reference).Hash -ne (Get-FileHash $destination).Hash) { throw "$name $slot image differs" }
            }
        }
        Write-Output "$name passed $limit frames"
    }
}
