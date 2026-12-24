#Requires -Version 5.1
# Frame pipeline verification driver (M0 baseline + M1 trace + M2 time + M3 scene + M4 view + M5a/M5b rhi + M6 ui/capture + M7 queue + M8 runtime + M9 editor).
#
# Modes:   baseline (T01 manifest), trace (T02 CPU order trace, T03 late GPU trace),
#          time (T04 clocks, T05 samples, T06 meteor presentation), scene (T07 freeze,
#          T08 delta, T09 idle; CPU-only, no GL context or capture), view (T10 view
#          preparation, T11 instance batching/upload plan; CPU-only, no GL context or capture),
#          rhi (T12 invalid command tables, T13 resource retirement, T14 real device owner;
#          T12/T13 are pure CPU without GL context/window/frame loop, T14 opens a hidden GL
#          window on the main thread; validates stdout through rhi_evidence.psm1).
#          ui (T22 UI packet freeze/draw: 30 sub-assertions; opens a hidden GL window and draws
#          frozen packets through the production RuntimeGuiHost/GlUiDraw path; validates stdout
#          through ui_evidence.psm1. T24 "write-fail" subcase only: pure-CPU capture writer failure
#          tokens (unwritable target, interrupted write, cancelled target) and capture-only frame-end
#          delivery policy, 4 sub-assertions; run it with -Subcases T24/write-fail. T24 is not part of
#          the automatic ui cases: the full T24 integration case lands in M8).
#          queue (T15 bounded frame exchange: capacity, building-throw, stop-ready, moved-from,
#          control-full, consumer-throw; T16 fifo ordering (10000 tickets, seeds 1337/2468) and
#          receipt-gap; pure CPU, no window/GL/frame loop; validates stdout through
#          queue_evidence.psm1).
#          editor (T18 frozen pick, T19 scene reload, T20 preview protocol; pure CPU harness, no
#          window/GL/frame loop; execution single or threaded; validates stdout through
#          editor_evidence.psm1).
# RHI:     T12/T13/T14 run "--verify-frame-pipeline=rhi --frame-rhi-case=<case>" in a single
#          process and validate stdout through rhi_evidence.psm1: every required
#          FrameRhiSubcheck exactly once and passing, one matching FrameCheck
#          (case rhi/invalid|rhi/retire|rhi/owner, execution single), one FrameRun and one FrameConfig.
#          T12 covers command-table validation (22 sub-assertions), T13 resource retirement
#          on the injected completion clock (10 sub-assertions), both execute no frame loop,
#          capture or GL work. T14 covers the real GL device owner (19 sub-assertions):
#          owner-thread serial execution, wrong-thread rejection before any GL call, failed
#          submission isolation/rollback, retirement/release order, static texture cache exit
#          and construction failures without leaks; it runs real GL in a hidden GLFW window.
#          Sub-assertion 19 (owner-gate) exercises the GlOwnerGate wrappers: a legacy
#          glGenTextures on a non-owner thread is rejected before glad is touched (name
#          sentinel unchanged, rejected counter +1, function name recorded) while the
#          owner-thread call succeeds with glGetError == GL_NO_ERROR.
# Time:    T04/T05 run one 3-frame exact-sampling solar frame at the fixed 1/60 s
#          verification step with vectors.json in the case directory; T04 requires the
#          FrameTimeVectors line (clock=5 interpolation=1 rates=5 tick240=9 advance=4) and
#          T04/time/clocks, T05 requires T05/time/samples. T06 runs the 2x2 matrix
#          exact|smooth x impact|escape (2600 frames each, out/time-meteor.csv + FrameTimeSample
#          lines); both impact runs must agree on events and on positions at integer u, exact
#          must hold one anchor per tick, smooth must move the anchor inside a tick.
#          -BeltShadows and -Fixture are baseline-only; T06 always uses the solar fixture.
#          T06 needs "-RunId" short enough for its sub-run ids (<RunId>-exact-impact).
# Scene:   T07/T08/T09 run "--verify-frame-pipeline=scene --frame-scene-case=<case>" in a
#          single CPU process and validate stdout through scene_evidence.psm1: every
#          required FrameSubcheck exactly once and passing, one matching FrameCheck
#          (case freeze|delta|idle, execution single), the FrameSceneStats record and
#          zero FrameSceneLegacyCounters. T07/T08/T09 freeze 2/12/302 frames; T09 prints
#          its idle-loop stats (frames=300) before the leaf-move and rollback probe frames.
# View:    T10/T11 run "--verify-frame-pipeline=view --frame-view-case=<case>" in a single
#          CPU process and validate stdout through view_evidence.psm1: every required
#          FrameViewSubcheck exactly once and passing, one matching FrameCheck
#          (case view/prepare|view/instances, execution single), the FrameViewStats record
#          (T10 proxies=17 views=2 batches=10 visible=20; T11 proxies=5 views=5 batches=4
#          visible=3000 baselineVisible=948; uploadAttempts=legacySyncViolations=0) and zero
#          FrameViewLegacyCounters. T10/T11 execute no frame loop, capture or GL work.
# Trace timing model (M6 frame-end order): every frame k owns its spans and ends with Swap(k):
#          Poll(k) .. InputBatch(k) .. World(k) .. Extract(k) .. Publish(k) .. Prepare(k) .. UI(k) ..
#          Receipt(k) [Capture(k)] Swap(k). Frame k's Swap presents frame k itself and starts after
#          Receipt(k) (and after Capture(k) when frame k is captured). Captured frames: T02 captures
#          frame 1 (waitReason "presents-first-frame") and the last frame (waitReason
#          "presents-final-frame"); T03 captures the last frame only; other frames have no Capture
#          span and swap with a non-empty waitReason ("presents-frame").
#          Cross-frame rules: Poll(k+1).begin >= Receipt(k).end; the first non-Poll span of frame
#          k+1 begins after Swap(k).end; Poll(k+1).begin >= Swap(k).end (the next frame starts only
#          after the previous swap returned); Swap(k).begin >= Receipt(k).end and >= Capture(k).end.
#          Frame 1's first span is Poll and the earliest span of the run.
# Cases:   T01, T02, T03, T04, T05, T06, T07, T08, T09, T10, T11, T12, T13, T14, T15, T16, T17, T18, T19, T20, T21, T22, T24. Without -Cases every automatic case of the selected modes
#          runs (baseline -> T01, trace -> T02, T03, time -> T04, T05, T06, scene -> T07, T08, T09, view -> T10, T11, rhi -> T12, T13, T14, queue -> T15, T16, runtime -> T17, T21, editor -> T18, T19, T20, ui -> T22). Without -Modes
#          the modes are inferred from -Cases / -Subcases. Cases that do not belong to the selected modes are rejected.
#          T24 has no automatic run at M6 (only its write-fail subcase is executed early); select it as -Subcases T24/write-fail.
# Subcases: T02/last-back, T02/first-back, T03/mixed-clock, T24/write-fail, T15/<sub>, T16/<sub>, T17/<sub>, T21/<sub>, T18/<sub>, T19/<sub>, T20/<sub>. A filtered case only requires and reports its
#          subcheck (manifest.result becomes "Subcheck <case>/<sub>"); it never counts as the
#          main case passing. Without -Subcases every applicable subcheck must pass. With -Subcases and no
#          -Cases only the cases that own the selected subcases run (e.g. -Modes ui -Subcases T24/write-fail).
# T02 also runs a trace=off baseline control (control-off/) with the same fixture and frame
# limit. Events (frame-baseline-replay.csv) must be byte-identical between trace-on and
# trace-off; the captured last-frame picture must be identical too, except for the T02/last-back
# frameId badge that only the trace-on run draws in the top-left corner (badge-only pixel diff).
# T02 and T01 additionally prove T02/first-back: the first produced frame is captured from the
# back buffer before the swap that presents it (out/frame_baseline_first_verification.ppm).
# -Frames: applies to baseline (T01) only. T02 always runs 120 frames and T03 always runs
#          50 frames; T04/T05 run 3 frames, T06 runs 2600 frames per run, T07/T08/T09
#          run 2/12/302 frames, T10/T11/T18/T19/T20 run one CPU process with no frame loop and T14 runs one process with a hidden GL window;
#          -Frames is ignored for trace/time/scene/view/rhi/queue/runtime/editor cases (recorded as framesArgument).
# -Fixture: applies to baseline only. T02 always uses the editor fixture, T03 the
#          pressure fixture and T04/T05/T06/T07/T08/T09/T10/T11/T12/T13/T14/T15/T16/T17/T18/T19/T20/T21/T22/T24 the solar fixture. -BeltShadows is
#          baseline-only and rejected with trace/time/scene/view/rhi/queue/runtime/editor.
# -Execution: single (default), threaded or both. threaded applies to the runtime and editor modes
#          only (other modes are rejected with exit 2). both runs runtime and editor cases twice
#          (single and threaded) and the remaining modes once (single); in the final summary those
#          cases are labelled T17/single, T17/threaded, ..., others keep Txx=Code. The default
#          execution remains single and the production application always runs single.
# Exit:    0 passed, 1 assertion/missing evidence, 2 usage/unsupported, 3 timeout.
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

if (!$RunId) { $RunId = 'm0-' + [guid]::NewGuid().ToString('N') }
if ($RunId -cnotmatch '^[A-Za-z0-9_-]{1,64}$') { exit 2 }
if (!$RunRoot) { $RunRoot = Join-Path $repo 'audit\run\frame' }
if ($ExePath -and !$SkipBuild -and !$EvidenceOnly) {
    Write-Error 'Use -SkipBuild when selecting an external executable.' -ErrorAction Continue
    exit 2
}
if (!$ExePath) { $ExePath = Join-Path $repo "x64\$Configuration\text2.exe" }

if ($EvidenceOnly) {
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
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'test_frame_evidence.ps1') *> (Join-Path $dir 'evidence-tests.log')
    $selfTestExit = $LASTEXITCODE
    Get-Content (Join-Path $dir 'evidence-tests.log')
    if ($selfTestExit -ne 0) {
        Write-Error "Evidence validator self-tests failed (exit $selfTestExit)." -ErrorAction Continue
        exit 1
    }
    $sceneDir = Join-Path $run "$Configuration\single\scene"
    New-Item -ItemType Directory -Path $sceneDir -Force | Out-Null
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'test_scene_evidence.ps1') *> (Join-Path $sceneDir 'scene-evidence-tests.log')
    $sceneTestExit = $LASTEXITCODE
    Get-Content (Join-Path $sceneDir 'scene-evidence-tests.log')
    if ($sceneTestExit -ne 0) {
        Write-Error "Scene evidence validator self-tests failed (exit $sceneTestExit)." -ErrorAction Continue
        exit 1
    }
    $viewDir = Join-Path $run "$Configuration\single\view"
    New-Item -ItemType Directory -Path $viewDir -Force | Out-Null
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'test_view_evidence.ps1') *> (Join-Path $viewDir 'view-evidence-tests.log')
    $viewTestExit = $LASTEXITCODE
    Get-Content (Join-Path $viewDir 'view-evidence-tests.log')
    if ($viewTestExit -ne 0) {
        Write-Error "View evidence validator self-tests failed (exit $viewTestExit)." -ErrorAction Continue
        exit 1
    }
    $rhiDir = Join-Path $run "$Configuration\single\rhi"
    New-Item -ItemType Directory -Path $rhiDir -Force | Out-Null
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'test_rhi_evidence.ps1') *> (Join-Path $rhiDir 'rhi-evidence-tests.log')
    $rhiTestExit = $LASTEXITCODE
    Get-Content (Join-Path $rhiDir 'rhi-evidence-tests.log')
    if ($rhiTestExit -ne 0) {
        Write-Error "RHI evidence validator self-tests failed (exit $rhiTestExit)." -ErrorAction Continue
        exit 1
    }
    $uiDir = Join-Path $run "$Configuration\single\ui"
    New-Item -ItemType Directory -Path $uiDir -Force | Out-Null
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'test_ui_evidence.ps1') *> (Join-Path $uiDir 'ui-evidence-tests.log')
    $uiTestExit = $LASTEXITCODE
    Get-Content (Join-Path $uiDir 'ui-evidence-tests.log')
    if ($uiTestExit -ne 0) {
        Write-Error "UI evidence validator self-tests failed (exit $uiTestExit)." -ErrorAction Continue
        exit 1
    }
    $queueDir = Join-Path $run "$Configuration\single\queue"
    New-Item -ItemType Directory -Path $queueDir -Force | Out-Null
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'test_queue_evidence.ps1') *> (Join-Path $queueDir 'queue-evidence-tests.log')
    $queueTestExit = $LASTEXITCODE
    Get-Content (Join-Path $queueDir 'queue-evidence-tests.log')
    if ($queueTestExit -ne 0) {
        Write-Error "Queue evidence validator self-tests failed (exit $queueTestExit)." -ErrorAction Continue
        exit 1
    }
    $runtimeDir = Join-Path $run "$Configuration\single\runtime"
    New-Item -ItemType Directory -Path $runtimeDir -Force | Out-Null
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'test_runtime_evidence.ps1') *> (Join-Path $runtimeDir 'runtime-evidence-tests.log')
    $runtimeTestExit = $LASTEXITCODE
    Get-Content (Join-Path $runtimeDir 'runtime-evidence-tests.log')
    if ($runtimeTestExit -ne 0) {
        Write-Error "Runtime evidence validator self-tests failed (exit $runtimeTestExit)." -ErrorAction Continue
        exit 1
    }
    $editorDir = Join-Path $run "$Configuration\single\editor"
    New-Item -ItemType Directory -Path $editorDir -Force | Out-Null
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'test_editor_evidence.ps1') *> (Join-Path $editorDir 'editor-evidence-tests.log')
    $editorTestExit = $LASTEXITCODE
    Get-Content (Join-Path $editorDir 'editor-evidence-tests.log')
    if ($editorTestExit -ne 0) {
        Write-Error "Editor evidence validator self-tests failed (exit $editorTestExit)." -ErrorAction Continue
        exit 1
    }
    Write-Host 'Evidence validator self-tests passed. No engine case executed.'
    exit 0
}

# ---- Argument validation (usage errors exit 2) ----
$knownCases = @('T01', 'T02', 'T03', 'T04', 'T05', 'T06', 'T07', 'T08', 'T09', 'T10', 'T11', 'T12', 'T13', 'T14', 'T15', 'T16', 'T17', 'T18', 'T19', 'T20', 'T21', 'T22', 'T24')
$caseMode = @{ T01 = 'baseline'; T02 = 'trace'; T03 = 'trace'; T04 = 'time'; T05 = 'time'; T06 = 'time'; T07 = 'scene'; T08 = 'scene'; T09 = 'scene'; T10 = 'view'; T11 = 'view'; T12 = 'rhi'; T13 = 'rhi'; T14 = 'rhi'; T15 = 'queue'; T16 = 'queue'; T17 = 'runtime'; T18 = 'editor'; T19 = 'editor'; T20 = 'editor'; T21 = 'runtime'; T22 = 'ui'; T24 = 'ui' }
$autoCases = @{ baseline = @('T01'); trace = @('T02', 'T03'); time = @('T04', 'T05', 'T06'); scene = @('T07', 'T08', 'T09'); view = @('T10', 'T11'); rhi = @('T12', 'T13', 'T14'); queue = @('T15', 'T16'); runtime = @('T17', 'T21'); editor = @('T18', 'T19', 'T20'); ui = @('T22') }
$knownSubcases = @{ T02 = @('last-back', 'first-back'); T03 = @('mixed-clock'); T24 = @('write-fail'); T15 = @('capacity', 'building-throw', 'stop-ready', 'moved-from', 'control-full', 'consumer-throw'); T16 = @('ordering', 'receipt-gap'); T17 = @('unbound', 'device-start-failure', 'content-prepare-failure', 'empty-queue-close', 'full-queue-close', 'execution-failure', 'shutdown-handshake'); T21 = @('resize-rounds', 'allocation-failure', 'lost-surface', 'capture-chain'); T18 = @('press-pins-ticket', 'moving-hit', 'box-hit', 'stale-projection', 'same-id-reuse', 'no-first-frame', 'miss-clears'); T19 = @('prepare-failure', 'edit-during-prepare', 'duplicate-submit', 'late-old-receipt', 'post-commit-failure', 'post-swap', 'first-swap-gate'); T20 = @('clock-freeze', 'param-change', 'apply', 'save-reopen', 'undo-redo', 'f5-cancel', 'f5-confirm', 'switch-100') }

if ($Execution -ne 'single' -and $Execution -ne 'threaded' -and $Execution -ne 'both') {
    Write-Error "Execution '$Execution' is not supported; use single, threaded or both." -ErrorAction Continue
    exit 2
}
$modeList = @()
if ($Modes) {
    foreach ($token in ($Modes -split ',')) {
        $mode = $token.Trim()
        if ($mode -cne 'baseline' -and $mode -cne 'trace' -and $mode -cne 'time' -and $mode -cne 'scene' -and $mode -cne 'view' -and $mode -cne 'rhi' -and $mode -cne 'queue' -and $mode -cne 'runtime' -and $mode -cne 'editor' -and $mode -cne 'ui') {
            Write-Error "Unknown or unsupported mode '$mode'. Supported: baseline, trace, time, scene, view, rhi, queue, runtime, editor, ui." -ErrorAction Continue
            exit 2
        }
        if ($modeList -contains $mode) {
            Write-Error "Duplicate mode '$mode'." -ErrorAction Continue
            exit 2
        }
        $modeList += $mode
    }
}
$caseList = @()
if ($Cases) {
    foreach ($token in ($Cases -split ',')) {
        $case = $token.Trim()
        if ($knownCases -cnotcontains $case) {
            Write-Error "Unknown case '$case'. Supported: T01, T02, T03, T04, T05, T06, T07, T08, T09, T10, T11, T12, T13, T14, T15, T16, T17, T18, T19, T20, T21, T22, T24 (T24 only as -Subcases T24/write-fail)." -ErrorAction Continue
            exit 2
        }
        if ($caseList -contains $case) {
            Write-Error "Duplicate case '$case'." -ErrorAction Continue
            exit 2
        }
        $caseList += $case
    }
}
$subMap = @{}
if ($Subcases) {
    foreach ($token in ($Subcases -split ',')) {
        $sub = $token.Trim()
        if ($sub -cnotmatch '^(T[0-9]{2})/([a-z0-9-]+)$') {
            Write-Error "Unknown subcase '$sub'. Supported: T02/last-back, T02/first-back, T03/mixed-clock, T24/write-fail, T15/capacity, T15/building-throw, T15/stop-ready, T15/moved-from, T15/control-full, T15/consumer-throw, T16/ordering, T16/receipt-gap, T17/unbound, T17/device-start-failure, T17/content-prepare-failure, T17/empty-queue-close, T17/full-queue-close, T17/execution-failure, T17/shutdown-handshake, T21/resize-rounds, T21/allocation-failure, T21/lost-surface, T21/capture-chain, T18/press-pins-ticket, T18/moving-hit, T18/box-hit, T18/stale-projection, T18/same-id-reuse, T18/no-first-frame, T18/miss-clears, T19/prepare-failure, T19/edit-during-prepare, T19/duplicate-submit, T19/late-old-receipt, T19/post-commit-failure, T19/post-swap, T19/first-swap-gate, T20/clock-freeze, T20/param-change, T20/apply, T20/save-reopen, T20/undo-redo, T20/f5-cancel, T20/f5-confirm, T20/switch-100." -ErrorAction Continue
            exit 2
        }
        $subCase = $Matches[1]
        $subName = $Matches[2]
        if (!$knownSubcases.ContainsKey($subCase) -or ($knownSubcases[$subCase] -notcontains $subName)) {
            Write-Error "Unknown subcase '$sub'. Supported: T02/last-back, T02/first-back, T03/mixed-clock, T24/write-fail, T15/capacity, T15/building-throw, T15/stop-ready, T15/moved-from, T15/control-full, T15/consumer-throw, T16/ordering, T16/receipt-gap, T17/unbound, T17/device-start-failure, T17/content-prepare-failure, T17/empty-queue-close, T17/full-queue-close, T17/execution-failure, T17/shutdown-handshake, T21/resize-rounds, T21/allocation-failure, T21/lost-surface, T21/capture-chain, T18/press-pins-ticket, T18/moving-hit, T18/box-hit, T18/stale-projection, T18/same-id-reuse, T18/no-first-frame, T18/miss-clears, T19/prepare-failure, T19/edit-during-prepare, T19/duplicate-submit, T19/late-old-receipt, T19/post-commit-failure, T19/post-swap, T19/first-swap-gate, T20/clock-freeze, T20/param-change, T20/apply, T20/save-reopen, T20/undo-redo, T20/f5-cancel, T20/f5-confirm, T20/switch-100." -ErrorAction Continue
            exit 2
        }
        if (!$subMap.ContainsKey($subCase)) { $subMap[$subCase] = @() }
        if ($subMap[$subCase] -contains $subName) {
            Write-Error "Duplicate subcase '$sub'." -ErrorAction Continue
            exit 2
        }
        $subMap[$subCase] += $subName
    }
}
if (!$Modes -and !$Cases -and !$Subcases) {
    Write-Error 'All-mode verification is not yet implemented. Select -Modes baseline, trace, time, scene, view, rhi, queue, runtime, editor or ui (or -Cases T01..T22, or -Subcases T24/write-fail).' -ErrorAction Continue
    exit 2
}
if ($modeList.Count -eq 0) {
    $inferred = @()
    foreach ($case in $caseList) { if ($inferred -notcontains $caseMode[$case]) { $inferred += $caseMode[$case] } }
    foreach ($subCase in @($subMap.Keys)) { if ($inferred -notcontains $caseMode[$subCase]) { $inferred += $caseMode[$subCase] } }
    $modeList = $inferred
}
if ($Execution -eq 'threaded') {
    foreach ($m in $modeList) {
        if ($m -cne 'runtime' -and $m -cne 'editor') {
            Write-Error "Threaded execution is only supported by -Modes runtime and editor." -ErrorAction Continue
            exit 2
        }
    }
}
if ($caseList.Count -eq 0) {
    if ($Subcases) {
        foreach ($subCase in @($subMap.Keys)) { if ($caseList -notcontains $subCase) { $caseList += $subCase } }
    } else {
        foreach ($mode in $modeList) {
            foreach ($case in $autoCases[$mode]) { if ($caseList -notcontains $case) { $caseList += $case } }
        }
    }
}
foreach ($case in $caseList) {
    if ($modeList -notcontains $caseMode[$case]) {
        Write-Error "Case $case belongs to mode '$($caseMode[$case])', which is not selected (-Modes $($modeList -join ','))." -ErrorAction Continue
        exit 2
    }
}
foreach ($subCase in @($subMap.Keys)) {
    if ($caseList -notcontains $subCase) {
        Write-Error "Subcase $subCase/* does not belong to the selected cases ($($caseList -join ','))." -ErrorAction Continue
        exit 2
    }
}
if (($caseList -contains 'T24') -and !$subMap.ContainsKey('T24')) {
    Write-Error 'T24 full automated run is not implemented at M6; only its write-fail subcase runs early: use -Subcases T24/write-fail.' -ErrorAction Continue
    exit 2
}
if ($BeltShadows -and (($modeList -contains 'trace') -or ($modeList -contains 'time') -or ($modeList -contains 'scene') -or ($modeList -contains 'view') -or ($modeList -contains 'rhi') -or ($modeList -contains 'queue') -or ($modeList -contains 'editor') -or ($modeList -contains 'ui'))) {
    Write-Error '-BeltShadows is only supported in baseline mode.' -ErrorAction Continue
    exit 2
}
if (($modeList -contains 'time') -and $Fixture -ne 'solar') {
    Write-Error '-Fixture applies to baseline only; time cases always use the solar fixture.' -ErrorAction Continue
    exit 2
}
if (($modeList -contains 'scene') -and $Fixture -ne 'solar') {
    Write-Error '-Fixture applies to baseline only; scene cases always use the solar fixture.' -ErrorAction Continue
    exit 2
}
if (($modeList -contains 'view') -and $Fixture -ne 'solar') {
    Write-Error '-Fixture applies to baseline only; view cases always use the solar fixture.' -ErrorAction Continue
    exit 2
}
if (($modeList -contains 'rhi') -and $Fixture -ne 'solar') {
    Write-Error '-Fixture applies to baseline only; rhi cases always use the solar fixture.' -ErrorAction Continue
    exit 2
}
if (($modeList -contains 'ui') -and $Fixture -ne 'solar') {
    Write-Error '-Fixture applies to baseline only; ui cases always use the solar fixture.' -ErrorAction Continue
    exit 2
}
if (($modeList -contains 'queue') -and $Fixture -ne 'solar') {
    Write-Error '-Fixture applies to baseline only; queue cases always use the solar fixture.' -ErrorAction Continue
    exit 2
}
if (($modeList -contains 'editor') -and $Fixture -ne 'solar') {
    Write-Error '-Fixture applies to baseline only; editor cases always use the solar fixture.' -ErrorAction Continue
    exit 2
}
if (($modeList -contains 'trace') -and (($RunId + '-off').Length -gt 64)) {
    Write-Error 'RunId is too long for the trace control run (<RunId>-off must be at most 64 characters).' -ErrorAction Continue
    exit 2
}
if (($modeList -contains 'time') -and (($RunId + '-exact-impact').Length -gt 64)) {
    Write-Error 'RunId is too long for the T06 sub-runs (<RunId>-exact-impact must be at most 64 characters).' -ErrorAction Continue
    exit 2
}

if (!$SkipBuild) {
    $msbuild = & (Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe') -latest -products * -requires Microsoft.Component.MSBuild -find 'MSBuild\**\Bin\MSBuild.exe' | Select-Object -First 1
    if (!$msbuild) { throw 'MSBuild not found' }
    & $msbuild (Join-Path $repo 'text2.vcxproj') "/p:Configuration=$Configuration" /p:Platform=x64 /m /v:minimal /nologo
    if ($LASTEXITCODE) { exit 1 }
}
$ExePath = (Resolve-Path -LiteralPath $ExePath).Path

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

Import-Module (Join-Path $PSScriptRoot 'frame_evidence.psm1') -Force
Import-Module (Join-Path $PSScriptRoot 'frame_trace_evidence.psm1') -Force
Import-Module (Join-Path $PSScriptRoot 'frame_time_evidence.psm1') -Force
Import-Module (Join-Path $PSScriptRoot 'scene_evidence.psm1') -Force
Import-Module (Join-Path $PSScriptRoot 'view_evidence.psm1') -Force
Import-Module (Join-Path $PSScriptRoot 'rhi_evidence.psm1') -Force
Import-Module (Join-Path $PSScriptRoot 'ui_evidence.psm1') -Force
Import-Module (Join-Path $PSScriptRoot 'queue_evidence.psm1') -Force
Import-Module (Join-Path $PSScriptRoot 'runtime_evidence.psm1') -Force
Import-Module (Join-Path $PSScriptRoot 'editor_evidence.psm1') -Force

$script:Repo = $repo
$script:ExePath = $ExePath
$script:Configuration = $Configuration
$script:Width = $Width
$script:Height = $Height
$script:TimeoutSeconds = $TimeoutSeconds
$script:BeltShadows = [bool]$BeltShadows
$script:Frames = $Frames
$script:TimeChecks = @{ T04 = 'time/clocks'; T05 = 'time/samples'; T06 = 'time/meteor' }
$script:SceneChecks = @{ T07 = 'freeze'; T08 = 'delta'; T09 = 'idle' }
$script:SceneExpectedFrames = @{ T07 = 2; T08 = 12; T09 = 302 }
$script:ViewChecks = @{ T10 = 'view/prepare'; T11 = 'view/instances' }
$script:RhiChecks = @{ T12 = 'rhi/invalid'; T13 = 'rhi/retire'; T14 = 'rhi/owner' }
$script:UiChecks = @{ T22 = 'ui/T22'; T24 = 'capture/T24' }
$script:QueueChecks = @{ T15 = 'queue/capacity'; T16 = 'queue/ordering' }
$script:RuntimeChecks = @{ T17 = 'runtime/lifecycle'; T21 = 'runtime/resize' }
$script:EditorChecks = @{ T18 = 'editor/pick'; T19 = 'editor/reload'; T20 = 'editor/preview' }

function Save-Manifest($Manifest, [string]$Path) {
    $Manifest | ConvertTo-Json -Depth 8 | Set-Content -Encoding UTF8 $Path
}

function New-CaseDirectory([string]$Dir) {
    foreach ($name in 'Log','out','Config','Saved','Content','scene') {
        New-Item -ItemType Directory -Path (Join-Path $Dir $name) | Out-Null
    }
    foreach ($name in 'shaders','Texture','fbx') {
        New-Item -ItemType Junction -Path (Join-Path $Dir $name) -Target (Join-Path $script:Repo $name) | Out-Null
    }
    Copy-Item -Recurse -LiteralPath (Join-Path $script:Repo 'Content\VFX') -Destination (Join-Path $Dir 'Content')
    Copy-Item -Recurse -LiteralPath (Join-Path $script:Repo 'scene\samples') -Destination (Join-Path $Dir 'scene')
    Copy-Item -Path (Join-Path $script:Repo 'config\*.example.ini') -Destination (Join-Path $Dir 'Config')
    [IO.File]::WriteAllText((Join-Path $Dir 'project.ini'), '# Project root marker')
}

function New-CaseManifest {
    param([string]$Dir, [string]$CaseRunId, [string[]]$Arguments, [string]$FixtureName, [int]$CaseFrames, [string]$Mode, [string]$CaseId, [string]$TraceMode, [string]$Sampling = 'exact')
    return [ordered]@{
        runId = $CaseRunId; configuration = $script:Configuration; requested = 'single'; sampling = $Sampling
        mode = $Mode; case = $CaseId; trace = $TraceMode
        commit = (& git -C $script:Repo rev-parse HEAD); worktree = @(& git -C $script:Repo status --porcelain)
        executable = $script:ExePath; executableHash = (Get-FileHash -LiteralPath $script:ExePath).Hash
        arguments = $Arguments; workingDirectory = $Dir; machine = $env:COMPUTERNAME
        fixture = $FixtureName; expectedFrames = $CaseFrames; requestedWidth = $script:Width; requestedHeight = $script:Height
        shaderHashes = @(Get-ChildItem -LiteralPath (Join-Path $script:Repo 'shaders') -File -Recurse | ForEach-Object {
            [ordered]@{ path = $_.FullName.Substring($script:Repo.Length + 1); sha256 = (Get-FileHash $_.FullName).Hash }
        })
        inputs = @(Get-ChildItem -LiteralPath (Join-Path $Dir 'Content'),(Join-Path $Dir 'scene'),(Join-Path $Dir 'Config') -File -Recurse | ForEach-Object {
            [ordered]@{ path = $_.FullName.Substring($Dir.Length + 1); sha256 = (Get-FileHash $_.FullName).Hash }
        })
    }
}

function Invoke-EngineRun {
    param([string]$Dir, [string[]]$Arguments, [string]$Stdout, [string]$Stderr)
    $oldWidth = $env:DSH_VFX_VERIFY_WIDTH
    $oldHeight = $env:DSH_VFX_VERIFY_HEIGHT
    try {
        $env:DSH_VFX_VERIFY_WIDTH = "$($script:Width)"
        $env:DSH_VFX_VERIFY_HEIGHT = "$($script:Height)"
        $child = Start-Process -FilePath $script:ExePath -ArgumentList $Arguments -WorkingDirectory $Dir -WindowStyle Hidden -PassThru -RedirectStandardOutput $Stdout -RedirectStandardError $Stderr
    } finally {
        $env:DSH_VFX_VERIFY_WIDTH = $oldWidth
        $env:DSH_VFX_VERIFY_HEIGHT = $oldHeight
    }
    # Keep the process handle alive to preserve the actual exit code on Windows
    # PowerShell after the child has exited.
    $null = $child.Handle
    Write-Host "Started process $($child.Id)"
    try {
        Wait-Process -Id $child.Id -Timeout $script:TimeoutSeconds -ErrorAction Stop
    } catch {
        # Wait-Process can race a fast exit. Only stop the child if it remains live.
    }
    if (!$child.HasExited) {
        Stop-Process -Id $child.Id -ErrorAction SilentlyContinue
        return 'Timeout'
    }
    $exitCode = $child.ExitCode
    if ($null -eq $exitCode) { throw 'Child exit code unavailable' }
    Write-Host "Process exited $exitCode"
    return [int]$exitCode
}

function Invoke-BaselineCase {
    param([string]$Dir, [string]$CaseRunId, [string]$FixtureName, [int]$CaseFrames)
    New-CaseDirectory $Dir
    $argsList = @('--verify-frame-pipeline=baseline', "--frame-run-id=$CaseRunId",
        '--render-execution=single','--render-sampling=exact','--frame-trace=off',
        "--frame-baseline-fixture=$FixtureName","--verify-frame-limit=$CaseFrames",'--project=.')
    if ($script:BeltShadows) { $argsList += '--belt-shadows' }
    $manifest = New-CaseManifest -Dir $Dir -CaseRunId $CaseRunId -Arguments $argsList -FixtureName $FixtureName -CaseFrames $CaseFrames -Mode 'baseline' -CaseId 'T01' -TraceMode 'off'
    $manifestPath = Join-Path $Dir 'manifest.json'
    $started = [DateTime]::UtcNow
    $manifest.startedUtc = $started.ToString('o')
    Save-Manifest $manifest $manifestPath
    $stdout = Join-Path $Dir 'stdout.log'
    $stderr = Join-Path $Dir 'stderr.log'
    $captureName = if ($FixtureName -like 'solar*') { 'solar_system_belt_timing_verification.ppm' } else { 'frame_baseline_verification.ppm' }
    $capture = Join-Path (Join-Path $Dir 'out') $captureName
    $replayPath = Join-Path $Dir 'out\frame-baseline-replay.csv'
    $scenePath = Join-Path $Dir 'out\frame-baseline.scene'
    $exitCode = Invoke-EngineRun -Dir $Dir -Arguments $argsList -Stdout $stdout -Stderr $stderr
    if ($exitCode -eq 'Timeout') {
        $manifest.result = @{ code = 'Timeout'; detail = '' }
        $manifest.completedUtc = [DateTime]::UtcNow.ToString('o')
        Save-Manifest $manifest $manifestPath
        return [pscustomobject]@{ Code = 'Timeout'; Detail = ''; Passed = $false; ManifestPath = $manifestPath; Manifest = $manifest; ExitCode = 'Timeout'; Dir = $Dir; Capture = $capture; Replay = $replayPath; Stdout = $stdout }
    }
    $result = Test-FrameEvidence -RunId $CaseRunId -Execution single -StartedUtc $started -ExitCode $exitCode -Stdout $stdout -Stderr $stderr -Capture $capture -RequiredChecks @('T01/manifest')
    Write-Host "Evidence checked $($result.Code)"
    $manifest.exitCode = [int]$exitCode
    # M6: baseline runs capture frame 1 before its own swap (first-back). The manifest records the
    # first-frame capture so T01 proves capture-before-swap on the first produced frame too.
    if ($result.Code -eq 'Ok') {
        $firstCapture = Join-Path $Dir 'out\frame_baseline_first_verification.ppm'
        if (!(Test-Path -LiteralPath $firstCapture)) {
            $result = [pscustomobject]@{ Code = 'MissingFirstCapture'; Detail = 'out/frame_baseline_first_verification.ppm' }
        } else {
            $firstItem = Get-Item -LiteralPath $firstCapture
            $manifest.captureFirstHash = (Get-FileHash -LiteralPath $firstCapture).Hash
            $manifest.captureFirstBytes = [long]$firstItem.Length
            if ($firstItem.Length -le 0) {
                $result = [pscustomobject]@{ Code = 'EmptyFirstCapture'; Detail = "$($firstItem.Length)" }
            }
        }
    }
    $manifest.result = @{ code = [string]$result.Code; detail = [string]$result.Detail }
    $manifest.completedUtc = [DateTime]::UtcNow.ToString('o')
    if (Test-Path -LiteralPath $capture) { $manifest.captureHash = (Get-FileHash -LiteralPath $capture).Hash }
    $boundaryPath = Join-Path $Dir 'out\frame-boundaries.csv'
    if ($result.Code -eq 'Ok') {
        $result = Test-FrameBoundaries -Path $boundaryPath -StartedUtc $started -ExpectedFrames $CaseFrames
        if ($result.Code -eq 'Ok') {
            $manifest.boundariesHash = (Get-FileHash -LiteralPath $boundaryPath).Hash
        }
    }
    if ($FixtureName -eq 'editor' -or $FixtureName -eq 'pressure') {
        if ($result.Code -eq 'Ok' -and (!(Test-Path -LiteralPath $replayPath) -or !(Test-Path -LiteralPath $scenePath))) {
            $result = [pscustomobject]@{ Code = 'MissingReplay'; Detail = $FixtureName }
        } elseif ($result.Code -eq 'Ok') {
            $replayRows = @(Import-Csv -LiteralPath $replayPath)
            if ($replayRows.Count -ne $CaseFrames) {
                $result = [pscustomobject]@{ Code = 'WrongReplayCount'; Detail = "$($replayRows.Count)" }
            }
            $manifest.replayHash = (Get-FileHash -LiteralPath $replayPath).Hash
            $manifest.generatedSceneHash = (Get-FileHash -LiteralPath $scenePath).Hash
        }
    }
    $manifest.result = @{ code = [string]$result.Code; detail = [string]$result.Detail }
    if (Test-Path -LiteralPath $stdout) {
        $manifest.observations = @([IO.File]::ReadAllLines($stdout) | Where-Object { $_ -match '^(FrameConfig |FrameCheck |FrameBaselineSolar|FrameBaselineReplay|Capture GL renderer:|Belt culling:|Runtime engine lifecycle snapshot stats:)' })
    }
    Save-Manifest $manifest $manifestPath
    return [pscustomobject]@{ Code = [string]$result.Code; Detail = [string]$result.Detail; Passed = ([string]$result.Code -eq 'Ok'); ManifestPath = $manifestPath; Manifest = $manifest; ExitCode = $exitCode; Dir = $Dir; Capture = $capture; Replay = $replayPath; Stdout = $stdout }
}

function Read-PpmImage {
    param([string]$Path)
    $bytes = [IO.File]::ReadAllBytes($Path)
    $pos = 0
    $tokens = New-Object System.Collections.Generic.List[string]
    while ($tokens.Count -lt 4) {
        while ($pos -lt $bytes.Length -and ($bytes[$pos] -eq 32 -or $bytes[$pos] -eq 10 -or $bytes[$pos] -eq 13 -or $bytes[$pos] -eq 9)) { $pos++ }
        if ($pos -ge $bytes.Length) { break }
        if ($bytes[$pos] -eq 35) { while ($pos -lt $bytes.Length -and $bytes[$pos] -ne 10) { $pos++ }; continue }
        $start = $pos
        while ($pos -lt $bytes.Length -and !($bytes[$pos] -eq 32 -or $bytes[$pos] -eq 10 -or $bytes[$pos] -eq 13 -or $bytes[$pos] -eq 9)) { $pos++ }
        $tokens.Add([Text.Encoding]::ASCII.GetString($bytes, $start, $pos - $start))
    }
    $pos++
    return [pscustomobject]@{ Magic = $tokens[0]; Width = [int]$tokens[1]; Height = [int]$tokens[2]; Max = [int]$tokens[3]; Offset = $pos; Bytes = $bytes }
}

function Test-BadgeOnlyCaptureDiff {
    # T02/last-back draws the frameId badge in the top-left corner of the captured frame.
    # The trace-on capture must therefore equal the trace-off control capture everywhere
    # except inside that badge region (scaled with the capture size), and the badge must
    # actually be present (at least one differing pixel).
    param([string]$TracePath, [string]$ControlPath)
    $out = [ordered]@{ Ok = $false; Detail = ''; DiffPixels = 0; BBox = $null; BadgeOnly = $false }
    if (!(Test-Path -LiteralPath $TracePath) -or !(Test-Path -LiteralPath $ControlPath)) { $out.Detail = 'missing-capture'; return [pscustomobject]$out }
    $a = Read-PpmImage $TracePath
    $b = Read-PpmImage $ControlPath
    if ($a.Magic -ne 'P6' -or $b.Magic -ne 'P6' -or $a.Width -ne $b.Width -or $a.Height -ne $b.Height -or $a.Max -ne 255 -or $b.Max -ne 255) { $out.Detail = 'header-mismatch'; return [pscustomobject]$out }
    $w = $a.Width
    $h = $a.Height
    $len = $w * $h * 3
    if (($a.Bytes.Length - $a.Offset) -lt $len -or ($b.Bytes.Length - $b.Offset) -lt $len) { $out.Detail = 'truncated'; return [pscustomobject]$out }
    $badgeRight = [int][Math]::Ceiling(200.0 * $w / 1280.0)
    $badgeBottom = [int][Math]::Ceiling(64.0 * $h / 720.0)
    $ab = $a.Bytes
    $bb = $b.Bytes
    $ao = $a.Offset
    $bo = $b.Offset
    $diff = 0
    $outside = 0
    $minX = $w
    $minY = $h
    $maxX = -1
    $maxY = -1
    for ($i = 0; $i -lt $len; $i += 3) {
        if ($ab[$ao + $i] -ne $bb[$bo + $i] -or $ab[$ao + $i + 1] -ne $bb[$bo + $i + 1] -or $ab[$ao + $i + 2] -ne $bb[$bo + $i + 2]) {
            $diff++
            $px = [int](($i / 3) % $w)
            $py = [int][Math]::Floor(($i / 3) / $w)
            if ($px -lt $minX) { $minX = $px }
            if ($px -gt $maxX) { $maxX = $px }
            if ($py -lt $minY) { $minY = $py }
            if ($py -gt $maxY) { $maxY = $py }
            if ($px -gt $badgeRight -or $py -gt $badgeBottom) { $outside++ }
        }
    }
    $out.DiffPixels = $diff
    if ($diff -gt 0) { $out.BBox = @($minX, $minY, $maxX, $maxY) }
    $out.BadgeOnly = ($diff -gt 0 -and $outside -eq 0)
    $out.Ok = $out.BadgeOnly
    if ($diff -eq 0) { $out.Detail = 'badge-missing' }
    elseif ($outside -gt 0) { $out.Detail = "outside-badge=$outside" }
    else { $out.Detail = "badge-only diff=$diff bbox=$minX,$minY-$maxX,$maxY" }
    return [pscustomobject]$out
}

function Invoke-TraceCase {
    param([string]$Dir, [string]$CaseRunId, [string]$CaseId, [string[]]$RequiredSubs = @(), [switch]$Filtered)
    $mode = if ($CaseId -eq 'T02') { 'cpu' } else { 'gpu' }
    $fixtureName = if ($CaseId -eq 'T02') { 'editor' } else { 'pressure' }
    $caseFrames = if ($CaseId -eq 'T02') { 120 } else { 50 }
    New-CaseDirectory $Dir
    $argsList = @('--verify-frame-pipeline=trace', "--frame-run-id=$CaseRunId",
        '--render-execution=single','--render-sampling=exact',"--frame-trace=$mode",
        "--frame-baseline-fixture=$fixtureName","--verify-frame-limit=$caseFrames",'--project=.')
    $manifest = New-CaseManifest -Dir $Dir -CaseRunId $CaseRunId -Arguments $argsList -FixtureName $fixtureName -CaseFrames $caseFrames -Mode 'trace' -CaseId $CaseId -TraceMode $mode
    $manifest.framesArgument = $script:Frames
    $manifest.subcases = @($RequiredSubs)
    $manifest.filtered = [bool]$Filtered
    $manifestPath = Join-Path $Dir 'manifest.json'
    $started = [DateTime]::UtcNow
    $manifest.startedUtc = $started.ToString('o')
    Save-Manifest $manifest $manifestPath
    $stdout = Join-Path $Dir 'stdout.log'
    $stderr = Join-Path $Dir 'stderr.log'
    $capture = Join-Path $Dir 'out\frame_baseline_verification.ppm'
    $tracePath = Join-Path $Dir 'out\frame-trace.csv'
    $replayPath = Join-Path $Dir 'out\frame-baseline-replay.csv'
    $scenePath = Join-Path $Dir 'out\frame-baseline.scene'
    $exitCode = Invoke-EngineRun -Dir $Dir -Arguments $argsList -Stdout $stdout -Stderr $stderr
    if ($exitCode -eq 'Timeout') {
        $manifest.result = @{ code = 'Timeout'; detail = '' }
        $manifest.completedUtc = [DateTime]::UtcNow.ToString('o')
        Save-Manifest $manifest $manifestPath
        return [pscustomobject]@{ Code = 'Timeout'; Detail = ''; Passed = $false; ManifestPath = $manifestPath; Manifest = $manifest; ExitCode = 'Timeout'; Dir = $Dir }
    }
    $result = Test-FrameEvidence -RunId $CaseRunId -Execution single -StartedUtc $started -ExitCode $exitCode -Stdout $stdout -Stderr $stderr -Capture $capture -RequiredChecks @("$CaseId/trace")
    Write-Host "Evidence checked $($result.Code)"
    $manifest.exitCode = [int]$exitCode

    # Trace CSV (T02/T03 layout and cross-frame timing relations; see the timing model in the help).
    $stats = $null
    if ($result.Code -eq 'Ok') {
        $csvResult = Test-FrameTraceCsv -Path $tracePath -RunId $CaseRunId -CaseId $CaseId -ExpectedFrames $caseFrames -StartedUtc $started
        if ($csvResult.Code -ne 'Ok') {
            $result = [pscustomobject]@{ Code = [string]$csvResult.Code; Detail = [string]$csvResult.Detail }
        } else {
            $stats = $csvResult.Stats
            $manifest.traceHash = (Get-FileHash -LiteralPath $tracePath).Hash
            $manifest.traceRows = $stats.TotalRows
            $manifest.traceSpans = $stats.SpanRows
            $manifest.traceGpu = $stats.GpuRows
            $manifest.traceReady = $stats.Ready
            $manifest.traceMissing = $stats.Missing
        }
    }
    # FrameTrace summary line and FrameTraceExport line.
    if ($result.Code -eq 'Ok') {
        $summaryResult = Test-FrameTraceSummary -Stdout $stdout -RunId $CaseRunId -Mode $mode -Fixture $fixtureName -ExpectedFrames $caseFrames -ExpectedSpans $stats.SpanRows -ExpectedGpu $stats.GpuRows -ExpectedReady $stats.Ready -ExpectedMissing $stats.Missing -ExpectedRows $stats.TotalRows
        if ($summaryResult.Code -ne 'Ok') {
            $result = [pscustomobject]@{ Code = [string]$summaryResult.Code; Detail = [string]$summaryResult.Detail }
        }
    }
    # FrameSubcheck lines.
    if ($result.Code -eq 'Ok') {
        $subResult = Test-FrameSubchecks -Stdout $stdout -CaseId $CaseId -Required $RequiredSubs -Filtered:$Filtered
        if ($subResult.Code -ne 'Ok') {
            $result = [pscustomobject]@{ Code = [string]$subResult.Code; Detail = [string]$subResult.Detail }
        } else {
            $manifest.subcheckResult = [string]$subResult.Detail
            $manifest.subchecksPassed = @($subResult.Passed)
        }
    }
    # Replay CSV and generated scene.
    if ($result.Code -eq 'Ok') {
        if (!(Test-Path -LiteralPath $replayPath) -or !(Test-Path -LiteralPath $scenePath)) {
            $result = [pscustomobject]@{ Code = 'MissingReplay'; Detail = $fixtureName }
        } else {
            $replayRows = @(Import-Csv -LiteralPath $replayPath)
            if ($replayRows.Count -ne $caseFrames) {
                $result = [pscustomobject]@{ Code = 'WrongReplayCount'; Detail = "$($replayRows.Count)" }
            }
            $manifest.replayHash = (Get-FileHash -LiteralPath $replayPath).Hash
            $manifest.generatedSceneHash = (Get-FileHash -LiteralPath $scenePath).Hash
        }
    }

    if ($CaseId -eq 'T03') {
        # FrameTrace unit test (compiled and run through tools/test_frame_trace.ps1).
        $unitDir = Join-Path $Dir 'unit'
        New-Item -ItemType Directory -Path $unitDir -Force | Out-Null
        $unitConsole = Join-Path $unitDir 'console.log'
        $unitLog = Join-Path $unitDir 'test_frame_trace.log'
        $unitScript = Join-Path $PSScriptRoot 'test_frame_trace.ps1'
        $unitExit = 1
        $unitOutput = ''
        try {
            & powershell.exe -NoProfile -ExecutionPolicy Bypass -File $unitScript -Repo $script:Repo -OutDir $unitDir -Configuration $script:Configuration *> $unitConsole
            $unitExit = $LASTEXITCODE
            if (Test-Path -LiteralPath $unitConsole) { $unitOutput = [IO.File]::ReadAllText($unitConsole) }
        } catch {
            $unitExit = 1
            $unitOutput = $_.Exception.Message
        }
        $unitPassed = ($unitExit -eq 0) -and ($unitOutput -match 'FrameTrace T02/T03 tests passed')
        $manifest.unitTest = [ordered]@{
            exitCode = $unitExit; passed = $unitPassed; log = 'unit/test_frame_trace.log'; console = 'unit/console.log'
        }
        if (!$unitPassed -and $result.Code -eq 'Ok') {
            $result = [pscustomobject]@{ Code = 'UnitTestFailed'; Detail = "exit=$unitExit" }
        }
    }

    if ($CaseId -eq 'T02') {
        # Trace-off determinism control: same fixture/limit, baseline mode, trace=off.
        # Events (replay CSV) must be byte-identical between trace-on and trace-off.
        # The picture must be identical too, except for the T02/last-back frameId badge
        # that only the trace-on run draws in the top-left corner of the captured frame.
        $controlDir = Join-Path $Dir 'control-off'
        $controlRunId = "$CaseRunId-off"
        $control = Invoke-BaselineCase -Dir $controlDir -CaseRunId $controlRunId -FixtureName 'editor' -CaseFrames 120
        $controlReplayHash = $null
        $controlCaptureHash = $null
        $replayMatch = $false
        $captureMatch = $false
        $badgeDiff = $null
        if (Test-Path -LiteralPath $control.Replay) { $controlReplayHash = (Get-FileHash -LiteralPath $control.Replay).Hash }
        if (Test-Path -LiteralPath $control.Capture) { $controlCaptureHash = (Get-FileHash -LiteralPath $control.Capture).Hash }
        if ($control.Code -eq 'Ok' -and $controlReplayHash -and (Test-Path -LiteralPath $replayPath)) {
            $replayMatch = ($controlReplayHash -eq (Get-FileHash -LiteralPath $replayPath).Hash)
        }
        if ($control.Code -eq 'Ok' -and (Test-Path -LiteralPath $capture) -and (Test-Path -LiteralPath $control.Capture)) {
            $badgeDiff = Test-BadgeOnlyCaptureDiff -TracePath $capture -ControlPath $control.Capture
            $captureMatch = [bool]$badgeDiff.Ok
        }
        $manifest.controlRunId = $controlRunId
        $manifest.control = [ordered]@{
            manifest = 'control-off/manifest.json'
            runId = $controlRunId
            exitCode = $control.ExitCode
            result = @{ code = [string]$control.Code; detail = [string]$control.Detail }
            replayHash = $controlReplayHash
            captureHash = $controlCaptureHash
            replayMatches = $replayMatch
            captureMatches = $captureMatch
            captureDiffPixels = if ($badgeDiff) { [int]$badgeDiff.DiffPixels } else { $null }
            captureDiffBBox = if ($badgeDiff -and $badgeDiff.BBox) { @($badgeDiff.BBox) } else { @() }
            captureBadgeOnly = if ($badgeDiff) { [bool]$badgeDiff.BadgeOnly } else { $false }
            captureDiffDetail = if ($badgeDiff) { [string]$badgeDiff.Detail } else { 'not-compared' }
        }
        $manifest.controlReplayHash = $controlReplayHash
        $manifest.controlCaptureHash = $controlCaptureHash
        $manifest.replayMatchesControl = $replayMatch
        $manifest.captureMatchesControl = $captureMatch
        $manifest.captureDiffPixels = if ($badgeDiff) { [int]$badgeDiff.DiffPixels } else { $null }
        $manifest.captureDiffBBox = if ($badgeDiff -and $badgeDiff.BBox) { @($badgeDiff.BBox) } else { @() }
        $manifest.captureBadgeOnly = if ($badgeDiff) { [bool]$badgeDiff.BadgeOnly } else { $false }
        $manifest.determinism = if ($replayMatch -and $captureMatch) { 'identical-except-badge' } else { 'mismatch' }
        if ($result.Code -eq 'Ok') {
            if ($control.Code -ne 'Ok') {
                $result = [pscustomobject]@{ Code = "Control$($control.Code)"; Detail = [string]$control.Detail }
            } elseif (!$replayMatch -or !$captureMatch) {
                $badgeDetail = if ($badgeDiff) { [string]$badgeDiff.Detail } else { 'not-compared' }
                $result = [pscustomobject]@{ Code = 'TraceOffMismatch'; Detail = "replay=$replayMatch capture=$captureMatch ($badgeDetail)" }
            }
        }
    }

    if ($result.Code -eq 'Ok' -and $CaseId -eq 'T02') {
        # M6: T02/first-back - frame 1 is captured before the swap that presents it.
        $firstCapture = Join-Path $Dir 'out\frame_baseline_first_verification.ppm'
        if (!(Test-Path -LiteralPath $firstCapture)) {
            $result = [pscustomobject]@{ Code = 'MissingFirstCapture'; Detail = 'out/frame_baseline_first_verification.ppm' }
        } else {
            $firstItem = Get-Item -LiteralPath $firstCapture
            $manifest.firstCaptureHash = (Get-FileHash -LiteralPath $firstCapture).Hash
            $manifest.firstCaptureBytes = [long]$firstItem.Length
            if ($firstItem.Length -le 0) {
                $result = [pscustomobject]@{ Code = 'EmptyFirstCapture'; Detail = "$($firstItem.Length)" }
            }
        }
    }

    $finalCode = [string]$result.Code
    $finalDetail = [string]$result.Detail
    $passed = ($finalCode -eq 'Ok')
    if ($Filtered -and $passed) {
        $finalCode = "Subcheck $CaseId/$($RequiredSubs[0])"
        $finalDetail = 'passed'
        $manifest.subcheck = "$CaseId/$($RequiredSubs[0])"
        $manifest.subcheckPassed = $true
    }
    $manifest.result = @{ code = $finalCode; detail = $finalDetail }
    $manifest.completedUtc = [DateTime]::UtcNow.ToString('o')
    if (Test-Path -LiteralPath $capture) { $manifest.captureHash = (Get-FileHash -LiteralPath $capture).Hash }
    if (Test-Path -LiteralPath $stdout) {
        $manifest.observations = @([IO.File]::ReadAllLines($stdout) | Where-Object { $_ -match '^(FrameConfig |FrameRun |FrameTrace |FrameTraceExport |FrameCheck |FrameSubcheck |Capture GL renderer:)' })
    }
    Save-Manifest $manifest $manifestPath
    return [pscustomobject]@{ Code = $finalCode; Detail = $finalDetail; Passed = $passed; ManifestPath = $manifestPath; Manifest = $manifest; ExitCode = $exitCode; Dir = $Dir }
}

# ---- time cases (T04 clocks, T05 samples, T06 meteor presentation) ----
function Invoke-TimeSingleRun {
    param([string]$Dir, [string]$CaseRunId, [string]$CaseId)
    New-CaseDirectory $Dir
    $vectorsSource = Join-Path $script:Repo 'docs\multithread-render\examples\vectors.json'
    $vectorsCopy = Join-Path $Dir 'vectors.json'
    Copy-Item -LiteralPath $vectorsSource -Destination $vectorsCopy -Force
    $caseFrames = 3
    $argsList = @('--verify-frame-pipeline=time', "--frame-time-case=$CaseId", '--render-sampling=exact',
        '--frame-baseline-fixture=solar', "--verify-frame-limit=$caseFrames", "--frame-run-id=$CaseRunId",
        '--render-execution=single', '--frame-trace=off', '--project=.')
    $manifest = New-CaseManifest -Dir $Dir -CaseRunId $CaseRunId -Arguments $argsList -FixtureName 'solar' -CaseFrames $caseFrames -Mode 'time' -CaseId $CaseId -TraceMode 'off'
    $manifest.framesArgument = $script:Frames
    $manifest.vectors = 'vectors.json'
    $manifest.vectorsSource = 'docs/multithread-render/examples/vectors.json'
    $manifest.vectorsSha256 = (Get-FileHash -LiteralPath $vectorsCopy).Hash
    $manifestPath = Join-Path $Dir 'manifest.json'
    $started = [DateTime]::UtcNow
    $manifest.startedUtc = $started.ToString('o')
    Save-Manifest $manifest $manifestPath
    $stdout = Join-Path $Dir 'stdout.log'
    $stderr = Join-Path $Dir 'stderr.log'
    $exitCode = Invoke-EngineRun -Dir $Dir -Arguments $argsList -Stdout $stdout -Stderr $stderr
    if ($exitCode -eq 'Timeout') {
        $manifest.result = @{ code = 'Timeout'; detail = '' }
        $manifest.completedUtc = [DateTime]::UtcNow.ToString('o')
        Save-Manifest $manifest $manifestPath
        return [pscustomobject]@{ Code = 'Timeout'; Detail = ''; Passed = $false; ManifestPath = $manifestPath; Manifest = $manifest; ExitCode = 'Timeout'; Dir = $Dir; Stdout = $stdout }
    }
    $checkName = $script:TimeChecks[$CaseId]
    $result = Test-FrameEvidence -RunId $CaseRunId -Execution single -StartedUtc $started -ExitCode $exitCode -Stdout $stdout -Stderr $stderr -RequiredChecks @("$CaseId/$checkName")
    Write-Host "Evidence checked $($result.Code)"
    $manifest.exitCode = [int]$exitCode
    if ($result.Code -eq 'Ok') {
        $result = Test-TimeVectors -Stdout $stdout -CaseId $CaseId
    }
    $manifest.result = @{ code = [string]$result.Code; detail = [string]$result.Detail }
    if ($result.PSObject.Properties['Stats'] -and $result.Stats) { $manifest.stats = $result.Stats }
    $manifest.completedUtc = [DateTime]::UtcNow.ToString('o')
    if (Test-Path -LiteralPath $stdout) {
        $manifest.observations = @([IO.File]::ReadAllLines($stdout) | Where-Object { $_ -match '^(FrameConfig |FrameRun |FrameTime|FrameCheck |FrameSubcheck |Capture GL renderer:)' })
    }
    Save-Manifest $manifest $manifestPath
    return [pscustomobject]@{ Code = [string]$result.Code; Detail = [string]$result.Detail; Passed = ([string]$result.Code -eq 'Ok'); ManifestPath = $manifestPath; Manifest = $manifest; ExitCode = $exitCode; Dir = $Dir; Stdout = $stdout }
}

# ---- scene cases (T07 freeze, T08 delta, T09 idle) ----
function Invoke-SceneCase {
    param([string]$Dir, [string]$CaseRunId, [string]$CaseId)
    New-CaseDirectory $Dir
    $caseFrames = $script:SceneExpectedFrames[$CaseId]
    $argsList = @('--verify-frame-pipeline=scene', "--frame-scene-case=$CaseId", "--frame-run-id=$CaseRunId",
        '--render-execution=single', '--frame-trace=off', '--project=.')
    $manifest = New-CaseManifest -Dir $Dir -CaseRunId $CaseRunId -Arguments $argsList -FixtureName 'solar' -CaseFrames $caseFrames -Mode 'scene' -CaseId $CaseId -TraceMode 'off'
    $manifestPath = Join-Path $Dir 'manifest.json'
    $started = [DateTime]::UtcNow
    $manifest.startedUtc = $started.ToString('o')
    Save-Manifest $manifest $manifestPath
    $stdout = Join-Path $Dir 'stdout.log'
    $stderr = Join-Path $Dir 'stderr.log'
    $exitCode = Invoke-EngineRun -Dir $Dir -Arguments $argsList -Stdout $stdout -Stderr $stderr
    if ($exitCode -eq 'Timeout') {
        $manifest.result = @{ code = 'Timeout'; detail = '' }
        $manifest.completedUtc = [DateTime]::UtcNow.ToString('o')
        Save-Manifest $manifest $manifestPath
        return [pscustomobject]@{ Code = 'Timeout'; Detail = ''; Passed = $false; ManifestPath = $manifestPath; Manifest = $manifest; ExitCode = 'Timeout'; Dir = $Dir; Stdout = $stdout }
    }
    $result = Test-FrameSceneCase -CaseId $CaseId -RunId $CaseRunId -StartedUtc $started -ExitCode ([int]$exitCode) -Stdout $stdout -Stderr $stderr -Execution single
    Write-Host "Evidence checked $($result.Code)"
    $manifest.exitCode = [int]$exitCode
    $manifest.result = @{ code = [string]$result.Code; detail = [string]$result.Detail }
    if ($result.Stats) { $manifest.stats = $result.Stats }
    if ($result.Legacy) { $manifest.legacyCounters = $result.Legacy }
    $manifest.completedUtc = [DateTime]::UtcNow.ToString('o')
    if (Test-Path -LiteralPath $stdout) {
        $manifest.observations = @([IO.File]::ReadAllLines($stdout) | Where-Object { $_ -match '^(FrameConfig |FrameRun |FrameSubcheck |FrameSceneStats |FrameSceneLegacyCounters |FrameCheck )' })
    }
    Save-Manifest $manifest $manifestPath
    return [pscustomobject]@{ Code = [string]$result.Code; Detail = [string]$result.Detail; Passed = [bool]$result.Passed; ManifestPath = $manifestPath; Manifest = $manifest; ExitCode = $exitCode; Dir = $Dir; Stdout = $stdout }
}

# ---- view cases (T10 view preparation, T11 instance batching/upload plan) ----
function Invoke-ViewCase {
    param([string]$Dir, [string]$CaseRunId, [string]$CaseId)
    New-CaseDirectory $Dir
    $argsList = @('--verify-frame-pipeline=view', "--frame-view-case=$CaseId", "--frame-run-id=$CaseRunId",
        '--render-execution=single', '--frame-trace=off', '--project=.')
    $manifest = New-CaseManifest -Dir $Dir -CaseRunId $CaseRunId -Arguments $argsList -FixtureName 'solar' -CaseFrames 0 -Mode 'view' -CaseId $CaseId -TraceMode 'off'
    $manifest.framesArgument = $script:Frames
    $manifestPath = Join-Path $Dir 'manifest.json'
    $started = [DateTime]::UtcNow
    $manifest.startedUtc = $started.ToString('o')
    Save-Manifest $manifest $manifestPath
    $stdout = Join-Path $Dir 'stdout.log'
    $stderr = Join-Path $Dir 'stderr.log'
    $exitCode = Invoke-EngineRun -Dir $Dir -Arguments $argsList -Stdout $stdout -Stderr $stderr
    if ($exitCode -eq 'Timeout') {
        $manifest.result = @{ code = 'Timeout'; detail = '' }
        $manifest.completedUtc = [DateTime]::UtcNow.ToString('o')
        Save-Manifest $manifest $manifestPath
        return [pscustomobject]@{ Code = 'Timeout'; Detail = ''; Passed = $false; ManifestPath = $manifestPath; Manifest = $manifest; ExitCode = 'Timeout'; Dir = $Dir; Stdout = $stdout }
    }
    $result = Test-FrameViewCase -CaseId $CaseId -RunId $CaseRunId -StartedUtc $started -ExitCode ([int]$exitCode) -Stdout $stdout -Stderr $stderr -Execution single
    Write-Host "Evidence checked $($result.Code)"
    $manifest.exitCode = [int]$exitCode
    $manifest.result = @{ code = [string]$result.Code; detail = [string]$result.Detail }
    $manifest.check = $script:ViewChecks[$CaseId]
    if ($result.Stats) { $manifest.stats = $result.Stats }
    if ($result.Legacy) { $manifest.legacyCounters = $result.Legacy }
    $manifest.completedUtc = [DateTime]::UtcNow.ToString('o')
    if (Test-Path -LiteralPath $stdout) {
        $manifest.observations = @([IO.File]::ReadAllLines($stdout) | Where-Object { $_ -match '^(FrameConfig |FrameRun |FrameViewSubcheck |FrameViewStats |FrameViewLegacyCounters |FrameCheck )' })
    }
    Save-Manifest $manifest $manifestPath
    return [pscustomobject]@{ Code = [string]$result.Code; Detail = [string]$result.Detail; Passed = [bool]$result.Passed; ManifestPath = $manifestPath; Manifest = $manifest; ExitCode = $exitCode; Dir = $Dir; Stdout = $stdout }
}

# ---- rhi cases (T12 invalid command tables, T13 resource retirement, T14 real device owner) ----
function Invoke-RhiCase {
    param([string]$Dir, [string]$CaseRunId, [string]$CaseId)
    New-CaseDirectory $Dir
    $argsList = @('--verify-frame-pipeline=rhi', "--frame-rhi-case=$CaseId", "--frame-run-id=$CaseRunId",
        '--render-execution=single', '--frame-trace=off', '--project=.')
    $manifest = New-CaseManifest -Dir $Dir -CaseRunId $CaseRunId -Arguments $argsList -FixtureName 'solar' -CaseFrames 0 -Mode 'rhi' -CaseId $CaseId -TraceMode 'off'
    $manifest.framesArgument = $script:Frames
    $manifestPath = Join-Path $Dir 'manifest.json'
    $started = [DateTime]::UtcNow
    $manifest.startedUtc = $started.ToString('o')
    Save-Manifest $manifest $manifestPath
    $stdout = Join-Path $Dir 'stdout.log'
    $stderr = Join-Path $Dir 'stderr.log'
    $exitCode = Invoke-EngineRun -Dir $Dir -Arguments $argsList -Stdout $stdout -Stderr $stderr
    if ($exitCode -eq 'Timeout') {
        $manifest.result = @{ code = 'Timeout'; detail = '' }
        $manifest.completedUtc = [DateTime]::UtcNow.ToString('o')
        Save-Manifest $manifest $manifestPath
        return [pscustomobject]@{ Code = 'Timeout'; Detail = ''; Passed = $false; ManifestPath = $manifestPath; Manifest = $manifest; ExitCode = 'Timeout'; Dir = $Dir; Stdout = $stdout }
    }
    $result = Test-FrameRhiCase -CaseId $CaseId -RunId $CaseRunId -StartedUtc $started -ExitCode ([int]$exitCode) -Stdout $stdout -Stderr $stderr -Execution single
    Write-Host "Evidence checked $($result.Code)"
    $manifest.exitCode = [int]$exitCode
    $manifest.result = @{ code = [string]$result.Code; detail = [string]$result.Detail }
    $manifest.check = $script:RhiChecks[$CaseId]
    if ($result.Subchecks) { $manifest.subcheckCount = @($result.Subchecks).Count }
    $manifest.completedUtc = [DateTime]::UtcNow.ToString('o')
    if (Test-Path -LiteralPath $stdout) {
        $manifest.observations = @([IO.File]::ReadAllLines($stdout) | Where-Object { $_ -match '^(FrameConfig |FrameRun |FrameRhiSubcheck |FrameCheck )' })
    }
    Save-Manifest $manifest $manifestPath
    return [pscustomobject]@{ Code = [string]$result.Code; Detail = [string]$result.Detail; Passed = [bool]$result.Passed; ManifestPath = $manifestPath; Manifest = $manifest; ExitCode = $exitCode; Dir = $Dir; Stdout = $stdout }
}

function Invoke-UiCase {
    param([string]$Dir, [string]$CaseRunId, [string]$CaseId, [string[]]$RequiredSubs = @(), [switch]$Filtered)
    New-CaseDirectory $Dir
    $argsList = @('--verify-frame-pipeline=ui', "--frame-ui-case=$CaseId", "--frame-run-id=$CaseRunId",
        '--render-execution=single', '--frame-trace=off', '--project=.')
    $manifest = New-CaseManifest -Dir $Dir -CaseRunId $CaseRunId -Arguments $argsList -FixtureName 'solar' -CaseFrames 0 -Mode 'ui' -CaseId $CaseId -TraceMode 'off'
    $manifest.framesArgument = $script:Frames
    if ($CaseId -ceq 'T24') {
        $manifest.subcases = @($RequiredSubs)
        $manifest.filtered = [bool]$Filtered
    }
    $manifestPath = Join-Path $Dir 'manifest.json'
    $started = [DateTime]::UtcNow
    $manifest.startedUtc = $started.ToString('o')
    Save-Manifest $manifest $manifestPath
    $stdout = Join-Path $Dir 'stdout.log'
    $stderr = Join-Path $Dir 'stderr.log'
    $exitCode = Invoke-EngineRun -Dir $Dir -Arguments $argsList -Stdout $stdout -Stderr $stderr
    if ($exitCode -eq 'Timeout') {
        $manifest.result = @{ code = 'Timeout'; detail = '' }
        $manifest.completedUtc = [DateTime]::UtcNow.ToString('o')
        Save-Manifest $manifest $manifestPath
        return [pscustomobject]@{ Code = 'Timeout'; Detail = ''; Passed = $false; ManifestPath = $manifestPath; Manifest = $manifest; ExitCode = 'Timeout'; Dir = $Dir; Stdout = $stdout }
    }
    # Filtered subcases (e.g. T24/write-fail) still require every sub-assertion of the case;
    # only the reported subcase token is narrowed.
    $requiredChecks = @()
    if ($CaseId -ceq 'T24') { $requiredChecks = @(Get-FrameUiRequiredSubchecks -CaseId $CaseId) }
    $result = Test-FrameUiCase -CaseId $CaseId -RunId $CaseRunId -StartedUtc $started -ExitCode ([int]$exitCode) -Stdout $stdout -Stderr $stderr -Execution single -RequiredSubchecks $requiredChecks
    Write-Host "Evidence checked $($result.Code)"
    $manifest.exitCode = [int]$exitCode
    if ($result.Subchecks) { $manifest.subcheckCount = @($result.Subchecks).Count }
    if ($result.Stats -and $result.Stats.ContainsKey($CaseId)) { $manifest.stats = [ordered]@{ raw = $result.Stats[$CaseId].Raw; values = $result.Stats[$CaseId].Values } }
    if ($CaseId -ceq 'T24') {
        # The write-fail probe directory (out/t24-write-fail) holds the probe files;
        # only the successfully written capture is evidence.
        $captureOnly = Join-Path $Dir 'out\t24-write-fail\capture-only.ppm'
        if (Test-Path -LiteralPath $captureOnly) {
            $item = Get-Item -LiteralPath $captureOnly
            $manifest.captures = @([ordered]@{ name = 'out/t24-write-fail/capture-only.ppm'; bytes = [long]$item.Length; sha256 = (Get-FileHash -LiteralPath $item.FullName).Hash })
        }
    } else {
        $captures = @(Get-ChildItem -LiteralPath $Dir -Filter 'ui-t22-*.ppm' -File -ErrorAction SilentlyContinue)
        if ($captures.Count -gt 0) {
            $manifest.captures = @($captures | Sort-Object Name | ForEach-Object { [ordered]@{ name = $_.Name; bytes = [long]$_.Length; sha256 = (Get-FileHash -LiteralPath $_.FullName).Hash } })
        }
    }
    $finalCode = [string]$result.Code
    $finalDetail = [string]$result.Detail
    $passed = [bool]$result.Passed
    if ($Filtered -and $passed) {
        $finalCode = "Subcheck $CaseId/$($RequiredSubs[0])"
        $finalDetail = 'passed'
        $manifest.subcheck = "$CaseId/$($RequiredSubs[0])"
        $manifest.subcheckPassed = $true
    }
    $manifest.result = @{ code = $finalCode; detail = $finalDetail }
    $manifest.check = $script:UiChecks[$CaseId]
    $manifest.completedUtc = [DateTime]::UtcNow.ToString('o')
    if (Test-Path -LiteralPath $stdout) {
        $manifest.observations = @([IO.File]::ReadAllLines($stdout) | Where-Object { $_ -match '^(FrameConfig |FrameRun |FrameUiSubcheck |FrameUiStats |FrameCaptureSubcheck |FrameCaptureStats |FrameCheck )' })
    }
    Save-Manifest $manifest $manifestPath
    return [pscustomobject]@{ Code = $finalCode; Detail = $finalDetail; Passed = $passed; ManifestPath = $manifestPath; Manifest = $manifest; ExitCode = $exitCode; Dir = $Dir; Stdout = $stdout }
}


# ---- queue cases (T15 bounded exchange, T16 fifo ordering/receipts; pure CPU, no window/GL) ----
function Invoke-QueueCase {
    param([string]$Dir, [string]$CaseRunId, [string]$CaseId, [string[]]$RequiredSubs = @(), [switch]$Filtered)
    New-CaseDirectory $Dir
    $argsList = @('--verify-frame-pipeline=queue', "--frame-queue-case=$CaseId", "--frame-run-id=$CaseRunId",
        '--render-execution=single', '--frame-trace=off', '--project=.')
    $manifest = New-CaseManifest -Dir $Dir -CaseRunId $CaseRunId -Arguments $argsList -FixtureName 'solar' -CaseFrames 0 -Mode 'queue' -CaseId $CaseId -TraceMode 'off'
    $manifest.framesArgument = $script:Frames
    if ($Filtered) {
        $manifest.subcases = @($RequiredSubs)
        $manifest.filtered = $true
    }
    $manifestPath = Join-Path $Dir 'manifest.json'
    $started = [DateTime]::UtcNow
    $manifest.startedUtc = $started.ToString('o')
    Save-Manifest $manifest $manifestPath
    $stdout = Join-Path $Dir 'stdout.log'
    $stderr = Join-Path $Dir 'stderr.log'
    $exitCode = Invoke-EngineRun -Dir $Dir -Arguments $argsList -Stdout $stdout -Stderr $stderr
    if ($exitCode -eq 'Timeout') {
        $manifest.result = @{ code = 'Timeout'; detail = '' }
        $manifest.completedUtc = [DateTime]::UtcNow.ToString('o')
        Save-Manifest $manifest $manifestPath
        return [pscustomobject]@{ Code = 'Timeout'; Detail = ''; Passed = $false; ManifestPath = $manifestPath; Manifest = $manifest; ExitCode = 'Timeout'; Dir = $Dir; Stdout = $stdout }
    }
    # A filtered subcase (e.g. T15/moved-from) still requires every sub-assertion of
    # its case; only the reported subcase token is narrowed (same rule as T24/write-fail).
    $requiredChecks = @()
    if ($Filtered) { $requiredChecks = @(Get-FrameQueueRequiredSubchecks -CaseId $CaseId) }
    $result = Test-FrameQueueCase -CaseId $CaseId -RunId $CaseRunId -StartedUtc $started -ExitCode ([int]$exitCode) -Stdout $stdout -Stderr $stderr -Execution single -RequiredSubchecks $requiredChecks
    Write-Host "Evidence checked $($result.Code)"
    $manifest.exitCode = [int]$exitCode
    if ($result.Subchecks) { $manifest.subcheckCount = @($result.Subchecks).Count }
    if ($result.Stats -and $result.Stats.ContainsKey($CaseId)) { $manifest.stats = $result.Stats[$CaseId] }
    $finalCode = [string]$result.Code
    $finalDetail = [string]$result.Detail
    $passed = [bool]$result.Passed
    if ($Filtered -and $passed) {
        $finalCode = "Subcheck $CaseId/$($RequiredSubs[0])"
        $finalDetail = 'passed'
        $manifest.subcheck = "$CaseId/$($RequiredSubs[0])"
        $manifest.subcheckPassed = $true
    }
    $manifest.result = @{ code = $finalCode; detail = $finalDetail }
    $manifest.check = $script:QueueChecks[$CaseId]
    $manifest.completedUtc = [DateTime]::UtcNow.ToString('o')
    if (Test-Path -LiteralPath $stdout) {
        $manifest.observations = @([IO.File]::ReadAllLines($stdout) | Where-Object { $_ -match '^(FrameConfig |FrameRun |FrameQueueSubcheck |FrameQueueStats |FrameCheck )' })
    }
    Save-Manifest $manifest $manifestPath
    return [pscustomobject]@{ Code = $finalCode; Detail = $finalDetail; Passed = $passed; ManifestPath = $manifestPath; Manifest = $manifest; ExitCode = $exitCode; Dir = $Dir; Stdout = $stdout }
}

# ---- runtime cases (T17 device/thread handshake + shutdown, T21 resize/lost surface/capture chain;
#      dedicated hidden-window runtime; execution single or threaded) ----
function Invoke-RuntimeCase {
    param([string]$Dir, [string]$CaseRunId, [string]$CaseId, [string[]]$RequiredSubs = @(), [switch]$Filtered, [ValidateSet('single','threaded')][string]$Execution = 'single')
    New-CaseDirectory $Dir
    $argsList = @('--verify-frame-pipeline=runtime', "--frame-runtime-case=$CaseId", "--frame-run-id=$CaseRunId",
        "--render-execution=$Execution", '--render-sampling=exact', '--frame-trace=off', '--project=.')
    $manifest = New-CaseManifest -Dir $Dir -CaseRunId $CaseRunId -Arguments $argsList -FixtureName 'solar' -CaseFrames 0 -Mode 'runtime' -CaseId $CaseId -TraceMode 'off'
    $manifest.requested = $Execution
    $manifest.execution = $Execution
    $manifest.framesArgument = $script:Frames
    if ($Filtered) {
        $manifest.subcases = @($RequiredSubs)
        $manifest.filtered = $true
    }
    $manifestPath = Join-Path $Dir 'manifest.json'
    $started = [DateTime]::UtcNow
    $manifest.startedUtc = $started.ToString('o')
    Save-Manifest $manifest $manifestPath
    $stdout = Join-Path $Dir 'stdout.log'
    $stderr = Join-Path $Dir 'stderr.log'
    $exitCode = Invoke-EngineRun -Dir $Dir -Arguments $argsList -Stdout $stdout -Stderr $stderr
    if ($exitCode -eq 'Timeout') {
        $manifest.result = @{ code = 'Timeout'; detail = '' }
        $manifest.completedUtc = [DateTime]::UtcNow.ToString('o')
        Save-Manifest $manifest $manifestPath
        return [pscustomobject]@{ Code = 'Timeout'; Detail = ''; Passed = $false; ManifestPath = $manifestPath; Manifest = $manifest; ExitCode = 'Timeout'; Dir = $Dir; Stdout = $stdout }
    }
    # A filtered subcase (e.g. T17/unbound) still runs the full case; only the
    # reported subcase token is narrowed. The engine always prints every
    # sub-assertion, so stats describe the full set.
    $requiredChecks = @()
    if ($Filtered) { $requiredChecks = @($RequiredSubs) }
    $result = Test-FrameRuntimeCase -CaseId $CaseId -RunId $CaseRunId -StartedUtc $started -ExitCode ([int]$exitCode) -Stdout $stdout -Stderr $stderr -Execution $Execution -RequiredSubchecks $requiredChecks
    Write-Host "Evidence checked $($result.Code)"
    $manifest.exitCode = [int]$exitCode
    if ($result.Subchecks) { $manifest.subcheckCount = @($result.Subchecks).Count }
    if ($result.Stats -and $result.Stats.ContainsKey($CaseId)) { $manifest.stats = $result.Stats[$CaseId] }
    $finalCode = [string]$result.Code
    $finalDetail = [string]$result.Detail
    $passed = [bool]$result.Passed
    if ($Filtered -and $passed) {
        $finalCode = "Subcheck $CaseId/$($RequiredSubs[0])"
        $finalDetail = 'passed'
        $manifest.subcheck = "$CaseId/$($RequiredSubs[0])"
        $manifest.subcheckPassed = $true
    }
    $manifest.result = @{ code = $finalCode; detail = $finalDetail }
    $manifest.check = $script:RuntimeChecks[$CaseId]
    $manifest.completedUtc = [DateTime]::UtcNow.ToString('o')
    if (Test-Path -LiteralPath $stdout) {
        $manifest.observations = @([IO.File]::ReadAllLines($stdout) | Where-Object { $_ -match '^(FrameConfig |FrameRun |FrameRuntimeSubcheck |FrameRuntimeStats |FrameCheck )' })
    }
    $outDir = Join-Path $Dir 'out'
    if (Test-Path -LiteralPath $outDir) {
        $captures = @(Get-ChildItem -LiteralPath $outDir -Filter 'rt-*.ppm' -File -ErrorAction SilentlyContinue | Sort-Object Name)
        if ($captures.Count -gt 0) {
            $manifest | Add-Member -NotePropertyName captures -NotePropertyValue @($captures | ForEach-Object { [ordered]@{ name = 'out/' + $_.Name; bytes = [long]$_.Length; sha256 = (Get-FileHash -LiteralPath $_.FullName).Hash } }) -Force
        }
    }
    Save-Manifest $manifest $manifestPath
    return [pscustomobject]@{ Code = $finalCode; Detail = $finalDetail; Passed = $passed; ManifestPath = $manifestPath; Manifest = $manifest; ExitCode = $exitCode; Dir = $Dir; Stdout = $stdout }
}

# ---- editor cases (T18 pick, T19 reload, T20 preview; pure CPU harness, no window/GL/frame loop;
#      execution single or threaded) ----
function Invoke-EditorCase {
    param([string]$Dir, [string]$CaseRunId, [string]$CaseId, [string[]]$RequiredSubs = @(), [switch]$Filtered, [ValidateSet('single','threaded')][string]$Execution = 'single')
    New-CaseDirectory $Dir
    $argsList = @('--verify-frame-pipeline=editor', "--frame-editor-case=$CaseId", "--frame-run-id=$CaseRunId",
        "--render-execution=$Execution", '--render-sampling=exact', '--frame-trace=off', '--project=.')
    $manifest = New-CaseManifest -Dir $Dir -CaseRunId $CaseRunId -Arguments $argsList -FixtureName 'solar' -CaseFrames 0 -Mode 'editor' -CaseId $CaseId -TraceMode 'off'
    $manifest.requested = $Execution
    $manifest.execution = $Execution
    $manifest.framesArgument = $script:Frames
    if ($Filtered) {
        $manifest.subcases = @($RequiredSubs)
        $manifest.filtered = $true
    }
    $manifestPath = Join-Path $Dir 'manifest.json'
    $started = [DateTime]::UtcNow
    $manifest.startedUtc = $started.ToString('o')
    Save-Manifest $manifest $manifestPath
    $stdout = Join-Path $Dir 'stdout.log'
    $stderr = Join-Path $Dir 'stderr.log'
    $exitCode = Invoke-EngineRun -Dir $Dir -Arguments $argsList -Stdout $stdout -Stderr $stderr
    if ($exitCode -eq 'Timeout') {
        $manifest.result = @{ code = 'Timeout'; detail = '' }
        $manifest.completedUtc = [DateTime]::UtcNow.ToString('o')
        Save-Manifest $manifest $manifestPath
        return [pscustomobject]@{ Code = 'Timeout'; Detail = ''; Passed = $false; ManifestPath = $manifestPath; Manifest = $manifest; ExitCode = 'Timeout'; Dir = $Dir; Stdout = $stdout }
    }
    # A filtered subcase (e.g. T18/moving-hit, T19/post-swap) still runs the whole
    # case; only the reported subcase token is narrowed (same rule as T24/write-fail:
    # it never counts as the main case passing). The validator accepts either the
    # full log (stats N = 7/7/8) or a focused log that printed only the selected
    # sub-assertions (stats N = printed subset).
    $requiredChecks = @()
    if ($Filtered) { $requiredChecks = @($RequiredSubs) }
    $result = Test-FrameEditorCase -CaseId $CaseId -RunId $CaseRunId -StartedUtc $started -ExitCode ([int]$exitCode) -Stdout $stdout -Stderr $stderr -Execution $Execution -RequiredSubchecks $requiredChecks
    Write-Host "Evidence checked $($result.Code)"
    $manifest.exitCode = [int]$exitCode
    if ($result.Subchecks) { $manifest.subcheckCount = @($result.Subchecks).Count }
    if ($result.Stats -and $result.Stats.ContainsKey($CaseId)) { $manifest.stats = $result.Stats[$CaseId] }
    $manifest.captures = @()
    $finalCode = [string]$result.Code
    $finalDetail = [string]$result.Detail
    $passed = [bool]$result.Passed
    if ($Filtered -and $passed) {
        $finalCode = "Subcheck $CaseId/$($RequiredSubs[0])"
        $finalDetail = 'passed'
        $manifest.subcheck = "$CaseId/$($RequiredSubs[0])"
        $manifest.subcheckPassed = $true
    }
    $manifest.result = @{ code = $finalCode; detail = $finalDetail }
    $manifest.check = $script:EditorChecks[$CaseId]
    $manifest.completedUtc = [DateTime]::UtcNow.ToString('o')
    if (Test-Path -LiteralPath $stdout) {
        $manifest.observations = @([IO.File]::ReadAllLines($stdout) | Where-Object { $_ -match '^(FrameConfig |FrameRun |FrameEditorSubcheck |FrameEditorStats |FrameCheck )' })
    }
    Save-Manifest $manifest $manifestPath
    return [pscustomobject]@{ Code = $finalCode; Detail = $finalDetail; Passed = $passed; ManifestPath = $manifestPath; Manifest = $manifest; ExitCode = $exitCode; Dir = $Dir; Stdout = $stdout }
}

function Invoke-TimeMeteorRun {
    param([string]$ParentDir, [string]$CaseRunId, [string]$Name, [string]$Sampling, [string]$Outcome)
    $dir = Join-Path $ParentDir $Name
    New-CaseDirectory $dir
    $caseFrames = 2600
    $argsList = @('--verify-frame-pipeline=time', '--frame-time-case=T06', "--frame-time-outcome=$Outcome", "--render-sampling=$Sampling",
        '--frame-baseline-fixture=solar', "--verify-frame-limit=$caseFrames", "--frame-run-id=$CaseRunId",
        '--render-execution=single', '--frame-trace=off', '--project=.')
    $manifest = New-CaseManifest -Dir $dir -CaseRunId $CaseRunId -Arguments $argsList -FixtureName 'solar' -CaseFrames $caseFrames -Mode 'time' -CaseId 'T06' -TraceMode 'off' -Sampling $Sampling
    $manifest.outcome = $Outcome
    $manifest.subRun = $Name
    $manifest.framesArgument = $script:Frames
    $manifestPath = Join-Path $dir 'manifest.json'
    $started = [DateTime]::UtcNow
    $manifest.startedUtc = $started.ToString('o')
    Save-Manifest $manifest $manifestPath
    $stdout = Join-Path $dir 'stdout.log'
    $stderr = Join-Path $dir 'stderr.log'
    $exitCode = Invoke-EngineRun -Dir $dir -Arguments $argsList -Stdout $stdout -Stderr $stderr
    $csvPath = Join-Path $dir 'out\time-meteor.csv'
    if ($exitCode -eq 'Timeout') {
        $result = [pscustomobject]@{ Code = 'Timeout'; Detail = ''; Stats = $null }
    } else {
        $result = Test-FrameEvidence -RunId $CaseRunId -Execution single -StartedUtc $started -ExitCode $exitCode -Stdout $stdout -Stderr $stderr -RequiredChecks @('T06/time/meteor')
        Write-Host "Evidence checked $($result.Code)"
        if ($result.Code -eq 'Ok') {
            $result = Test-TimeMeteorCsv -Path $csvPath -Stdout $stdout -RunId $CaseRunId -Sampling $Sampling -Outcome $Outcome -ExpectedFrames $caseFrames -StartedUtc $started
        }
    }
    $manifest.exitCode = if ($exitCode -eq 'Timeout') { $null } else { [int]$exitCode }
    $manifest.result = @{ code = [string]$result.Code; detail = [string]$result.Detail }
    if ($result.Stats) {
        $manifest.stats = $result.Stats
        $manifest.observations = @([IO.File]::ReadAllLines($stdout) | Where-Object { $_ -match '^(FrameConfig |FrameRun |FrameTimePlan|FrameTimeExport|FrameCheck |FrameSubcheck |Capture GL renderer:)' })
    }
    if (Test-Path -LiteralPath $csvPath) { $manifest.csvHash = (Get-FileHash -LiteralPath $csvPath).Hash }
    $manifest.completedUtc = [DateTime]::UtcNow.ToString('o')
    Save-Manifest $manifest $manifestPath
    return [pscustomobject]@{ Name = $Name; Sampling = $Sampling; Outcome = $Outcome; Code = [string]$result.Code; Detail = [string]$result.Detail; Passed = ([string]$result.Code -eq 'Ok'); ManifestPath = $manifestPath; Manifest = $manifest; Dir = $dir; Stdout = $stdout; CsvPath = $csvPath; Stats = $result.Stats }
}

function Invoke-TimeMeteorSuite {
    param([string]$Dir, [string]$CaseRunId)
    New-Item -ItemType Directory -Path $Dir -Force | Out-Null
    $manifestPath = Join-Path $Dir 'manifest.json'
    $started = [DateTime]::UtcNow
    $manifest = [ordered]@{
        runId = $CaseRunId; configuration = $script:Configuration; requested = 'single'; sampling = 'exact+smooth'
        mode = 'time'; case = 'T06'; trace = 'off'; outcome = 'impact+escape'
        commit = (& git -C $script:Repo rev-parse HEAD); worktree = @(& git -C $script:Repo status --porcelain)
        executable = $script:ExePath; executableHash = (Get-FileHash -LiteralPath $script:ExePath).Hash
        workingDirectory = $Dir; machine = $env:COMPUTERNAME; framesArgument = $script:Frames
    expectedFramesPerRun = 2600; startedUtc = $started.ToString('o'); runs = @(); comparisons = @(); result = $null
    }
    Save-Manifest $manifest $manifestPath
    $runResults = @{}
    $runOrder = @('exact-impact', 'exact-escape', 'smooth-impact', 'smooth-escape')
    foreach ($name in $runOrder) {
        $parts = $name -split '-'
        $subRunId = "$CaseRunId-$name"
        $runResult = Invoke-TimeMeteorRun -ParentDir $Dir -CaseRunId $subRunId -Name $name -Sampling $parts[0] -Outcome $parts[1]
        $runResults[$name] = $runResult
        $entry = [ordered]@{ name = $name; runId = $subRunId; sampling = $runResult.Sampling; outcome = $runResult.Outcome; code = $runResult.Code; detail = $runResult.Detail; manifest = "time\T06\$name\manifest.json"; csv = "time\T06\$name\out\time-meteor.csv"; passed = $runResult.Passed }
        $manifest['runs'] = @($manifest['runs']) + @($entry)
        Save-Manifest $manifest $manifestPath
        Write-Host "Frame verification $($runResult.Code) - $name $($runResult.Detail) - $($runResult.ManifestPath)"
    }
    $firstFailure = $null
    foreach ($name in $runOrder) {
        $runResult = $runResults[$name]
        if (!$runResult.Passed -and $null -eq $firstFailure) { $firstFailure = [pscustomobject]@{ Code = $runResult.Code; Detail = "run $name failed: $($runResult.Detail)" } }
    }
    $comparisonOrder = @(
        @{ name = 'impact'; exact = 'exact-impact'; smooth = 'smooth-impact' },
        @{ name = 'escape'; exact = 'exact-escape'; smooth = 'smooth-escape' }
    )
    foreach ($spec in $comparisonOrder) {
        $exactRun = $runResults[$spec.exact]
        $smoothRun = $runResults[$spec.smooth]
        if (!$exactRun.Passed -or !$smoothRun.Passed) {
            $code = 'Skipped'
            $detail = 'run failed'
            $stats = $null
        } else {
            $comparison = Compare-TimeMeteorRuns -ExactPath $exactRun.CsvPath -SmoothPath $smoothRun.CsvPath
            $code = [string]$comparison.Code
            $detail = [string]$comparison.Detail
            $stats = $comparison.Stats
            if ($comparison.Code -ne 'Ok' -and $null -eq $firstFailure) {
                $firstFailure = [pscustomobject]@{ Code = $code; Detail = "comparison $($spec.name): $detail" }
            }
        }
        $entry = [ordered]@{ outcome = $spec.name; exact = "time\T06\$($spec.exact)\out\time-meteor.csv"; smooth = "time\T06\$($spec.smooth)\out\time-meteor.csv"; code = $code; detail = $detail; stats = $stats }
        $manifest['comparisons'] = @($manifest['comparisons']) + @($entry)
        Write-Host "Frame comparison $($spec.name) $code - $detail"
    }
    $comparisonSummary = (@($manifest['comparisons']) | ForEach-Object { "$($_.outcome)=$($_.code)" }) -join ';'
    $runSummary = (@($manifest['runs']) | ForEach-Object { "$($_.name)=$($_.code)" }) -join ';'
    if ($null -eq $firstFailure) {
        $overallCode = 'Ok'
        $overallDetail = "runs: $runSummary; comparisons: $comparisonSummary"
    } else {
        $overallCode = [string]$firstFailure.Code
        $overallDetail = "$($firstFailure.Detail) (runs: $runSummary; comparisons: $comparisonSummary)"
    }
    $manifest['result'] = @{ code = $overallCode; detail = $overallDetail }
    $manifest['completedUtc'] = [DateTime]::UtcNow.ToString('o')
    Save-Manifest $manifest $manifestPath
    return [pscustomobject]@{ Code = $overallCode; Detail = $overallDetail; Passed = ($overallCode -eq 'Ok'); ManifestPath = $manifestPath; Manifest = $manifest; Dir = $Dir }
}

$results = @()
foreach ($case in $caseList) {
    $caseExecutions = @('single')
    if ($Execution -eq 'both' -and ($caseMode[$case] -eq 'runtime' -or $caseMode[$case] -eq 'editor')) {
        $caseExecutions = @('single', 'threaded')
    } elseif ($Execution -eq 'threaded') {
        $caseExecutions = @('threaded')
    }
    foreach ($exec in $caseExecutions) {
        if ($case -eq 'T01') {
            $dir = Join-Path $run "$Configuration\single\baseline"
            $caseResult = Invoke-BaselineCase -Dir $dir -CaseRunId $RunId -FixtureName $Fixture -CaseFrames $Frames
        } elseif ($case -eq 'T07' -or $case -eq 'T08' -or $case -eq 'T09') {
            $dir = Join-Path $run "$Configuration\single\scene\$case"
            $caseResult = Invoke-SceneCase -Dir $dir -CaseRunId $RunId -CaseId $case
        } elseif ($case -eq 'T10' -or $case -eq 'T11') {
            $dir = Join-Path $run "$Configuration\single\view\$case"
            $caseResult = Invoke-ViewCase -Dir $dir -CaseRunId $RunId -CaseId $case
        } elseif ($case -eq 'T12' -or $case -eq 'T13' -or $case -eq 'T14') {
            $dir = Join-Path $run "$Configuration\single\rhi\$case"
            $caseResult = Invoke-RhiCase -Dir $dir -CaseRunId $RunId -CaseId $case
        } elseif ($case -eq 'T17' -or $case -eq 'T21') {
            $dir = Join-Path $run "$Configuration\$exec\runtime\$case"
            $subs = @()
            $filtered = $false
            if ($subMap.ContainsKey($case)) {
                $subs = @($subMap[$case])
                $filtered = $true
            }
            $caseResult = Invoke-RuntimeCase -Dir $dir -CaseRunId $RunId -CaseId $case -RequiredSubs $subs -Filtered:$filtered -Execution $exec
        } elseif ($case -eq 'T15' -or $case -eq 'T16') {
            $dir = Join-Path $run "$Configuration\single\queue\$case"
            $subs = @()
            $filtered = $false
            if ($subMap.ContainsKey($case)) {
                $subs = @($subMap[$case])
                $filtered = $true
            }
            $caseResult = Invoke-QueueCase -Dir $dir -CaseRunId $RunId -CaseId $case -RequiredSubs $subs -Filtered:$filtered
        } elseif ($case -eq 'T22') {
            $dir = Join-Path $run "$Configuration\single\ui\$case"
            $caseResult = Invoke-UiCase -Dir $dir -CaseRunId $RunId -CaseId $case
        } elseif ($case -eq 'T18' -or $case -eq 'T19' -or $case -eq 'T20') {
            $dir = Join-Path $run "$Configuration\$exec\editor\$case"
            $subs = @()
            $filtered = $false
            if ($subMap.ContainsKey($case)) {
                $subs = @($subMap[$case])
                $filtered = $true
            }
            $caseResult = Invoke-EditorCase -Dir $dir -CaseRunId $RunId -CaseId $case -RequiredSubs $subs -Filtered:$filtered -Execution $exec
        } elseif ($case -eq 'T24') {
            $dir = Join-Path $run "$Configuration\single\ui\$case"
            $subs = @()
            $filtered = $false
            if ($subMap.ContainsKey($case)) {
                $subs = @($subMap[$case])
                $filtered = $true
            }
            $caseResult = Invoke-UiCase -Dir $dir -CaseRunId $RunId -CaseId $case -RequiredSubs $subs -Filtered:$filtered
        } elseif ($case -eq 'T04' -or $case -eq 'T05') {
            $dir = Join-Path $run "$Configuration\single\time\$case"
            $caseResult = Invoke-TimeSingleRun -Dir $dir -CaseRunId $RunId -CaseId $case
        } elseif ($case -eq 'T06') {
            $dir = Join-Path $run "$Configuration\single\time\$case"
            $caseResult = Invoke-TimeMeteorSuite -Dir $dir -CaseRunId $RunId
        } else {
            $dir = Join-Path $run "$Configuration\single\trace\$case"
            $subs = @()
            $filtered = $false
            if ($subMap.ContainsKey($case)) {
                $subs = @($subMap[$case])
                $filtered = $true
            }
            $caseResult = Invoke-TraceCase -Dir $dir -CaseRunId $RunId -CaseId $case -RequiredSubs $subs -Filtered:$filtered
        }

        $resultLabel = $case
        if ($caseExecutions.Count -gt 1) { $resultLabel = "$case/$exec" }
        $results += [pscustomobject]@{ Case = $resultLabel; Code = [string]$caseResult.Code; Detail = [string]$caseResult.Detail; Passed = [bool]$caseResult.Passed; ManifestPath = $caseResult.ManifestPath }
        Write-Host "Frame verification $($caseResult.Code) - $($caseResult.Detail) - $($caseResult.ManifestPath)"
    }
}

$firstFailure = $null
foreach ($entry in $results) {
    if (!$entry.Passed) { $firstFailure = $entry; break }
}
if ($results.Count -gt 1) {
    $overallCode = if ($firstFailure) { $firstFailure.Code } else { 'Ok' }
    $overallDetail = ($results | ForEach-Object { "$($_.Case)=$($_.Code)" }) -join ';'
    Write-Host "Frame verification $overallCode - $overallDetail - $run"
}
if ($firstFailure) {
    if ($firstFailure.Code -eq 'Timeout') { exit 3 }
    exit 1
}
exit 0
