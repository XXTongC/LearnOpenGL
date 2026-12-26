param([string]$Configuration = 'Release', [int]$Frames = 48)
$ErrorActionPreference = 'Stop'
$repo=Split-Path $PSScriptRoot
$cwd=Join-Path $repo 'audit/run'
$logs=Join-Path $cwd "production-$Configuration"
New-Item -ItemType Directory -Path $logs -Force | Out-Null
foreach ($fixture in 'editor','solar-follow','pressure') {
    foreach ($mode in 'single','threaded') {
        $id = "replay-$fixture-$mode"
        $log = Join-Path $logs "$id.log"
        $options = @('--verify-frame-pipeline=production',"--frame-baseline-fixture=$fixture","--frame-run-id=$id","--render-execution=$mode","--verify-frame-limit=$Frames")
        $work = Join-Path $logs "$id-$([guid]::NewGuid().ToString('N'))"
        New-Item -ItemType Directory -Path "$work/out","$work/Log","$work/Saved" -Force | Out-Null
        foreach ($folder in 'Content','shaders','Texture','fbx','scene','config') {
            New-Item -ItemType Junction -Path "$work/$folder" -Target "$repo/$folder" | Out-Null
        }
        $ini = if (Test-Path "$cwd/imgui.ini") { "$cwd/imgui.ini" } else { "$repo/imgui.ini" }
        Copy-Item $ini "$work/imgui.ini"
        $options += '--project="' + $repo + '"'
        $p=Start-Process -FilePath "$repo/x64/$Configuration/text2.exe" -WorkingDirectory $work -ArgumentList $options -PassThru -WindowStyle Hidden -RedirectStandardOutput $log -RedirectStandardError "$log.err"
        $null=$p.Handle
        if (!$p.WaitForExit(180000)) { $p.Kill(); throw "$id timeout" }
        $p.WaitForExit()
        if ($p.ExitCode) { throw "$id exit $($p.ExitCode) $(Get-Content "$log.err" -Tail 3)" }
        $rows=Get-Content $log
        if (!($rows -match "FrameConfig requested=$mode effective=$mode .*fixture=$fixture")) {throw "$id mode"}
        if (!($rows -match "ProductionSummary published=$Frames collected=$Frames swapped=$Frames outstanding=0 rejected=0")) {throw "$id lifetime"}
        if ($fixture -ne 'solar-follow' -and !($rows -match "FrameReplay complete=$Frames ")) {throw "$id incomplete replay"}
        $receipts=@($rows -match '^PresentedFrame ')
        if ($receipts.Count -ne $Frames -or $receipts -match 'ownerRebinds=[1-9]') {throw "$id receipts"}
        if ($fixture -ne 'solar-follow') {
            $cast = [int]($env:DSH_TEST_FIXTURE_CAST_SHADOW -eq '1')
            $pattern = if ($cast) { ' pointDraws=[1-9]\d* ' } else { ' pointDraws=0 ' }
            if (!($rows -match "^FrameFixture castShadow=$cast ") -or @($receipts -match $pattern).Count -ne $Frames) {
                throw "$id incorrect point shadow workload"
            }
        }
        if ($fixture -eq 'pressure' -and @($receipts -match 'opaque=4096 effects=4 ').Count -ne $Frames) {throw "$id pressure workload"}
        if ($fixture -eq 'editor' -and @($receipts -match 'opaque=128 effects=0 ').Count -ne $Frames) {throw "$id editor workload"}
        foreach ($place in 'first','last') {
            $out=Join-Path $logs "$id-$place.ppm"
            Move-Item "$work/out/production-$place.ppm" $out -Force
            if ($mode -eq 'threaded' -and (Get-FileHash $out).Hash -ne (Get-FileHash "$logs/replay-$fixture-single-$place.ppm").Hash) {throw "$id $place image differs"}
        }
        Write-Output "$id passed"
    }
}
