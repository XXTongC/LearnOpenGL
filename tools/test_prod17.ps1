# Run against the real entry point in disposable working directories.
param([string]$Configuration='Release', [switch]$TimeoutCase)
$ErrorActionPreference='Stop'
$repo=Split-Path $PSScriptRoot
$root=Join-Path $repo 'audit/run/p17'
$exe=Join-Path $repo "x64/$Configuration/text2.exe"
$previous=$env:DSH_TEST_PROD17
function Invoke-ResourceTest([string]$mode,[string]$fault,[int]$exitCode=0) {
    $case="$mode-$fault"
    $work=Join-Path $root "$case-$([guid]::NewGuid().ToString('N'))"
    New-Item -ItemType Directory -Path "$work/out","$work/Log","$work/Saved" -Force | Out-Null
    foreach ($name in 'Content','shaders','Texture','fbx','scene','config') {
        New-Item -ItemType Junction -Path "$work/$name" -Target "$repo/$name" | Out-Null
    }
    $ini=if (Test-Path "$repo/audit/run/imgui.ini") { "$repo/audit/run/imgui.ini" } else { "$repo/imgui.ini" }
    Copy-Item $ini "$work/imgui.ini"
    $options=@("--render-execution=$mode",'--verify-frame-limit=12',('--project="'+$repo+'"'))
    $env:DSH_TEST_PROD17=$fault
    $log="$root/$case.log"
    $p=Start-Process -FilePath $exe -WorkingDirectory $work -ArgumentList $options -PassThru -WindowStyle Hidden -RedirectStandardOutput $log -RedirectStandardError "$log.err"
    $null=$p.Handle
    $timer=[Diagnostics.Stopwatch]::StartNew()
    $last=0
    $warned=$false
    try {
        while (!$p.WaitForExit(100)) {
            $progress=@(Select-String -Path $log -Pattern '^PresentedFrame ').Count
            if ($progress -gt $last) { $last=$progress; $warned=$false; $timer.Restart() }
            if (!$warned -and $timer.ElapsedMilliseconds -ge 5000) {
                Write-Warning "$case no progress for 5s after $last swaps"
                $warned=$true
            }
            if ($timer.ElapsedMilliseconds -ge 30000) {
                if ($fault -eq 'hang' -and $warned -and $last -gt 0) {
                    Write-Output "$case PASS external watchdog after $last swaps, 30s"
                    return
                }
                throw "$case no progress for 30s"
            }
        }
        $p.WaitForExit()
        if ($fault -eq 'hang' -or $p.ExitCode -ne $exitCode) { throw "$case exit $($p.ExitCode) expected $exitCode, see $log.err" }
    } finally {
        if (!$p.HasExited) { $p.Kill(); $p.WaitForExit() }
        $p.Dispose()
    }
    $lines=Get-Content $log,"$log.err"
    $summary=$lines -match '^ResourceSummary '
    if (@($summary).Count -ne 1 -or $summary[0] -notmatch 'retiring=0 ' -or $summary[0] -notmatch 'cpuLive=0 .*pagesLive=0 .*captureLive=0 .*pending=0' -or
        !($lines -match '^ProductionSummary published=(\d+) collected=\1 swapped=\d+ outstanding=0 rejected=0 .*pendingFences=0$')) { throw "$case incomplete cleanup" }
    if ($summary[0] -notmatch 'cpuPeak=(\d+) .*uploadPeak=(\d+) ' -or [long]$Matches[1] -le 0 -or
        [long]$Matches[1] -gt 16777216 -or [long]$Matches[2] -le 0 -or [long]$Matches[2] -gt 16777216) { throw "$case invalid peak" }
    if ($exitCode) {
        $swaps=if ($fault -eq 'page-timeout') {3} else {2}
        if (!($lines -match "^ProductionSummary .* swapped=$swaps ")) { throw "$case unexpected swap" }
    } else {
        $expected=if ($fault -in 'cpu','upload') {11} else {12}
        if (!($lines -match "^ProductionSummary published=$expected collected=$expected swapped=$expected ") -or
            !($lines -match '^PresentedFrame id=12 ')) { throw "$case lost progress" }
    }
    switch ($fault) {
        'cpu'    { if (!($lines -match 'FrameRejected id=3 reason=cpu .*dirty=1') -or !($lines -match 'FrameRecovered id=4 dirty=0')) { throw 'dirty lost' } }
        'upload' { if (!($lines -match 'FrameRejected id=3 reason=upload')) { throw 'upload overflow' } }
        'pages'  { if (!($summary -match 'pagesPeak=3 pageWait=[1-9]')) { throw 'page wait missing' } }
        'page-timeout' { if (!($lines -match 'PageWait stopped or timed out') -or !($summary -match 'pagesPeak=3 pageWait=1 pageWaitNs=[1-9]')) { throw 'timeout not detected' } }
        'late-upload' { if (!($lines -match 'upload page overflow') -or ($lines -match '^PresentedFrame id=3 ')) { throw 'partial swap' } }
        'rt'     { if (!($lines -match 'injected RT exception') -or ($lines -match '^PresentedFrame id=3 ')) { throw 'RT exception' } }
        'capture'{ if (!($lines -match 'CaptureRecovery overflow=1 busy=1 writeFailure=1')) { throw 'capture reservation' } }
        'epoch'  {
            if (@($lines -match '^EpochDrain .*cpuLive=0 pagesLive=0 pending=0').Count -ne 2) { throw 'epoch leak' }
            if (!($lines -match '^PresentedFrame id=1 .* epoch=1 .* pointDraws=[1-9]') -or
                !($lines -match '^PresentedFrame id=6 .* epoch=2 .* pointDraws=0 ') -or
                !($lines -match '^PresentedFrame id=14 .* epoch=3 .* pointDraws=[1-9]')) { throw 'scene not replaced and restored' }
        }
        'query'  { if (!($lines -match 'QuerySaturated pending=8')) { throw 'query overflow' } }
    }
    Write-Output "$case PASS $summary"
}
try {
    foreach ($mode in 'single','threaded') {
        foreach ($fault in 'cpu','upload','pages','capture','epoch','query') { Invoke-ResourceTest $mode $fault }
        Invoke-ResourceTest $mode 'page-timeout' 1
        Invoke-ResourceTest $mode 'late-upload' 1
        Invoke-ResourceTest $mode 'rt' 1
        Invoke-ResourceTest $mode 'restart'
    }
    if ($TimeoutCase) { Invoke-ResourceTest 'threaded' 'hang' }
} finally { $env:DSH_TEST_PROD17=$previous }
