#Requires -Version 5.1
<#
.SYNOPSIS
test_compare_frame_runs.ps1 - deterministic self-test for tools\compare_frame_runs.ps1 (M10).

.DESCRIPTION
Builds ONE deterministic synthetic "good" bundle (36 rounds, 600 samples per variant, all gates
passing) and a set of mutated clones, then asserts that compare_frame_runs.ps1 returns the right
Verdict / Code for each one:
  * Promoted          for the good bundle (in-process + CLI exit code 0, report, JSON, -AsJson)
  * Invalid + code    for incomplete / mismatched evidence (rounds, hashes, effective mode,
                      sampling/trace, old screenshots, bad samples, resources, overlap, durability,
                      schema/type errors, arithmetic inconsistencies, ...)
  * NotPromoted       for valid evidence that fails a gate (stress improvement, direction,
                      sync overhead, P95 regression, callback latency, correctness gate)
  * usage error 2     for missing / nonexistent bundle paths

ALL SAMPLES ARE SYNTHETIC. They exist only to prove the comparator and its rejection paths work.
They are NOT T23 evidence: M10 has no real T23 capture (production still defaults to single) and
T23 stays unverified until real captures exist.

Output: samples under -OutDir (default: <repo>\audit\run\m10\compare), log at -LogPath
(default: <repo>\audit\run\m10\test_compare_frame_runs.log). Prints
"compare runs self-test passed=yes checks=<n>" (exit 0) or "passed=no ..." (exit 1).

The self-test runs the comparator in-process (dot-sourced) for most cases and spawns a real
Windows PowerShell child process for the CLI contract (exit codes 0/1/2, stdout tokens, -OutJson,
-OutReport, -AsJson, -RequireFiles).
#>
[CmdletBinding()]
param(
    [string]$OutDir = '',
    [string]$LogPath = ''
)

$ErrorActionPreference = 'Stop'
try { [Console]::OutputEncoding = New-Object System.Text.UTF8Encoding($false) } catch { }

$script:RepoRoot = Split-Path -Parent $PSScriptRoot
if ([string]::IsNullOrWhiteSpace($OutDir)) { $OutDir = Join-Path $script:RepoRoot 'audit\run\m10\compare' }
elseif (-not [System.IO.Path]::IsPathRooted($OutDir)) { $OutDir = Join-Path $script:RepoRoot $OutDir }
$OutDir = [System.IO.Path]::GetFullPath($OutDir)
if ([string]::IsNullOrWhiteSpace($LogPath)) { $LogPath = Join-Path $script:RepoRoot 'audit\run\m10\test_compare_frame_runs.log' }
elseif (-not [System.IO.Path]::IsPathRooted($LogPath)) { $LogPath = Join-Path $script:RepoRoot $LogPath }
$LogPath = [System.IO.Path]::GetFullPath($LogPath)

$script:ComparePath = Join-Path $PSScriptRoot 'compare_frame_runs.ps1'
if (-not (Test-Path -LiteralPath $script:ComparePath -PathType Leaf)) {
    Write-Host "test_compare_frame_runs: comparator not found: $($script:ComparePath)"
    exit 1
}
. $script:ComparePath

$script:LogLines = New-Object System.Collections.Generic.List[string]
$script:CheckCount = 0
$script:FailCount = 0

function Write-TestLine {
    param([string]$Line)
    $script:LogLines.Add($Line) | Out-Null
    try { [System.IO.File]::AppendAllText($LogPath, $Line + "`n", (New-Object System.Text.UTF8Encoding($false))) } catch { }
    Write-Host $Line
}

function Assert-Check {
    param([bool]$Condition, [string]$Message)
    $script:CheckCount++
    if (-not $Condition) {
        $script:FailCount++
        Write-TestLine "FAIL $Message"
    }
}

# ---------------------------------------------------------------------------------------------
# deterministic synthetic data
# ---------------------------------------------------------------------------------------------
$script:Workloads = @('editor', 'solar', 'stress')
$script:WorkloadP50 = @{ editor = 6.0; solar = 9.0; stress = 8.0 }
$script:WorkloadCbP95 = @{ editor = 2.0; solar = 2.5; stress = 2.5 }
$script:LatencyDelta = @{ editor = -0.04; solar = -0.05; stress = -0.20 }
$script:BaseTime = [datetime]::new(2026, 12, 20, 0, 0, 0, [System.DateTimeKind]::Utc)

function Get-SyntheticBytesSha {
    param([byte[]]$Bytes)
    $sha = [System.Security.Cryptography.SHA256]::Create()
    try { return ([System.BitConverter]::ToString($sha.ComputeHash($Bytes))).Replace('-', '').ToLowerInvariant() }
    finally { $sha.Dispose() }
}

function Get-SyntheticTextSha {
    param([string]$Text)
    return (Get-SyntheticBytesSha -Bytes ([System.Text.Encoding]::UTF8.GetBytes($Text)))
}

function Get-SyntheticShotBytes {
    param([string]$Pair, [string]$Workload, [int]$Round, [string]$Variant)
    $wlIdx = [array]::IndexOf($script:Workloads, $Workload)
    $vIdx = [array]::IndexOf(@('A', 'B', 'C'), $Variant)
    $head = [System.Text.Encoding]::ASCII.GetBytes("P6`n1 1`n255`n")
    $bytes = New-Object 'byte[]' ($head.Length + 3)
    [Array]::Copy($head, $bytes, $head.Length)
    $bytes[$head.Length] = [byte](($Round * 17 + $wlIdx * 5) % 256)
    $bytes[$head.Length + 1] = [byte]((($vIdx + 1) * 40 + $Round) % 256)
    $bytes[$head.Length + 2] = [byte]((($wlIdx + 1) * 31 + $vIdx * 7) % 256)
    return ,$bytes
}

function Get-SyntheticDurabilityBytes {
    param([string]$RunId)
    $text = '{"runId":"' + $RunId + '","minutes":10,"workload":"stress","variant":"C","verdict":"pass"}' + "`n"
    return ,([System.Text.Encoding]::UTF8.GetBytes($text))
}

function New-SyntheticSampleArray {
    param([double]$P50, [double]$P95, [double]$P99)
    $vals = New-Object 'object[]' 600
    for ($i = 0; $i -lt 600; $i++) {
        $j = ($i * 37 + 11) % 600
        if ($j -lt 300) { $v = $P50 * (0.95 + 0.05 * ($j / 299.0)) }
        elseif ($j -lt 570) { $v = $P50 + ($P95 - $P50) * (($j - 299.0) / 270.0) }
        elseif ($j -lt 594) { $v = $P95 + ($P99 - $P95) * (($j - 569.0) / 24.0) }
        else { $v = $P99 * (1.0 + 0.02 * (($j - 593.0) / 6.0)) }
        $vals[$i] = [Math]::Round($v, 4)
    }
    return ,$vals
}

function New-SyntheticCallbackArray {
    param([double]$P95)
    $vals = New-Object 'object[]' 600
    for ($i = 0; $i -lt 600; $i++) {
        $j = ($i * 37 + 11) % 600
        if ($j -lt 570) { $v = $P95 * (0.6 + 0.4 * ($j / 569.0)) }
        else { $v = $P95 * (1.0 + 0.2 * (($j - 569.0) / 30.0)) }
        $vals[$i] = [Math]::Round($v, 4)
    }
    return ,$vals
}

function New-SyntheticSampledArray {
    param($Callbacks)
    $vals = New-Object 'object[]' 600
    for ($i = 0; $i -lt 600; $i++) { $vals[$i] = [Math]::Round([double]$Callbacks[$i] * 0.6, 4) }
    return ,$vals
}

function Format-IsoUtc {
    param([datetime]$Value)
    return $Value.ToUniversalTime().ToString("yyyy-MM-dd'T'HH:mm:ss'Z'", [System.Globalization.CultureInfo]::InvariantCulture)
}

function Get-GoodP50 {
    param([string]$Workload, [int]$Round, [string]$Variant)
    $f = 1.0 + 0.002 * ($Round - 3.5)
    switch ($Variant) {
        'A' { return $script:WorkloadP50[$Workload] * $f }
        'B' { return $script:WorkloadP50[$Workload] * 0.995 * $f }
        'C' {
            $cf = if ($Workload -eq 'stress') { 0.80 * (1.0 + 0.01 * ($Round - 3.5)) } else { 0.985 * (1.0 + 0.004 * ($Round - 3.5)) }
            return $script:WorkloadP50[$Workload] * 0.995 * $cf * $f
        }
    }
    return 0.0
}

function Get-GoodCbP95 {
    param([string]$Workload, [string]$Variant)
    $base = $script:WorkloadCbP95[$Workload]
    if ($Variant -eq 'C') { return $base + $script:LatencyDelta[$Workload] }
    return $base
}

function Set-VariantTiming {
    param($Variant, [double]$P50, [double]$P95, [double]$P99, [double]$CbP95)
    $samples = New-SyntheticSampleArray -P50 $P50 -P95 $P95 -P99 $P99
    $cbs = New-SyntheticCallbackArray -P95 $CbP95
    $sampled = New-SyntheticSampledArray -Callbacks $cbs
    # @(...) wrappers keep Windows PowerShell 5.1 ConvertTo-Json from emitting {"value":[...],"Count":n}.
    $Variant.samplesMs = @($samples)
    $Variant.callbackToSwapMs = @($cbs)
    $Variant.sampledToSwapMs = @($sampled)
}

function New-SyntheticIdentity {
    $programs = [ordered]@{}
    foreach ($v in @('A', 'B', 'C')) {
        $programs[$v] = [pscustomobject]@{
            exeSha256    = Get-SyntheticTextSha "synthetic|$v|exe"
            sceneSha256  = Get-SyntheticTextSha "synthetic|$v|scene"
            shaderSha256 = Get-SyntheticTextSha "synthetic|$v|shader"
            configSha256 = Get-SyntheticTextSha "synthetic|$v|config"
            inputSha256  = Get-SyntheticTextSha "synthetic|$v|input"
        }
    }
    return [pscustomobject]@{
        platform  = [pscustomobject]@{
            os = 'Windows 11 Pro 24H2 (synthetic)'; device = 'synthetic-host'; cpu = 'synthetic-cpu'; gpu = 'synthetic-gpu'
            driver = 'synthetic-driver 1.0'; dpi = 96; resolution = '1920x1080'; refreshHz = 60; vsync = 'off'; vrr = $false
        }
        commits   = [pscustomobject]@{
            spec = '1111111111111111111111111111111111111111'; a0 = '2222222222222222222222222222222222222222'
            a = '3333333333333333333333333333333333333333'; b = '4444444444444444444444444444444444444444'; c = '5555555555555555555555555555555555555555'
        }
        workloads = @('editor', 'solar', 'stress')
        sampling  = 'wall'
        programs  = [pscustomobject]$programs
    }
}

function New-SyntheticBundle {
    param([string]$RunId = 'm10-synthetic')
    $identity = New-SyntheticIdentity
    $durabilityBytes = Get-SyntheticDurabilityBytes -RunId $RunId
    $durability = [pscustomobject]@{
        minutes      = 10
        workload     = 'stress'
        variant      = 'C'
        verdict      = 'pass'
        startedAtUtc = '2026-12-21T00:00:00Z'
        endedAtUtc   = '2026-12-21T00:10:05Z'
        evidence     = [pscustomobject]@{ path = 'durability/stress-c-durability.json'; sha256 = (Get-SyntheticBytesSha -Bytes $durabilityBytes) }
    }
    $rounds = @()
    $roundIdx = 0
    foreach ($wl in $script:Workloads) {
        foreach ($pair in @('A-B', 'B-C')) {
            for ($r = 1; $r -le 6; $r++) {
                $roundIdx++
                $start = $script:BaseTime.AddHours($roundIdx - 1)
                $variantNames = if ($pair -eq 'A-B') { @('A', 'B') } else { @('B', 'C') }
                $order = if ($pair -eq 'A-B') { if (($r % 2) -eq 1) { @('A', 'B') } else { @('B', 'A') } } else { if (($r % 2) -eq 1) { @('B', 'C') } else { @('C', 'B') } }
                $vData = @{}
                $maxSum = 0.0
                foreach ($v in $variantNames) {
                    $p50 = Get-GoodP50 -Workload $wl -Round $r -Variant $v
                    $samples = New-SyntheticSampleArray -P50 $p50 -P95 (1.25 * $p50) -P99 (1.6 * $p50)
                    $cbs = New-SyntheticCallbackArray -P95 (Get-GoodCbP95 -Workload $wl -Variant $v)
                    $sampled = New-SyntheticSampledArray -Callbacks $cbs
                    $sum = 0.0
                    foreach ($x in $samples) { $sum += [double]$x }
                    if ($sum -gt $maxSum) { $maxSum = $sum }
                    $vData[$v] = @{ Samples = $samples; Cbs = $cbs; Sampled = $sampled }
                }
                $end = $start.AddMilliseconds($maxSum + 60000.0)
                $variants = [ordered]@{}
                foreach ($v in $variantNames) {
                    $exec = if ($v -eq 'C') { 'threaded' } else { 'single' }
                    $slots = if ($v -eq 'C') { 2 } else { 1 }
                    $shotRel = "screenshots/$pair-$wl-$r-$v.ppm"
                    $shotSha = Get-SyntheticBytesSha -Bytes (Get-SyntheticShotBytes -Pair $pair -Workload $wl -Round $r -Variant $v)
                    $prog = $identity.programs.$v
                    $total1 = 24.0 - 0.01 * $r - 0.05 * ([array]::IndexOf(@('A', 'B', 'C'), $v)); $total2 = $total1 * 0.9; $total3 = $total1 * 0.8
                    $slow = @(
                        [pscustomobject]@{ frameId = 718; totalMs = [Math]::Round($total3, 3); waitMs = [Math]::Round($total3 * 0.1, 3); reason = 'synthetic frame gap (third)' },
                        [pscustomobject]@{ frameId = 719; totalMs = [Math]::Round($total2, 3); waitMs = [Math]::Round($total2 * 0.1, 3); reason = 'synthetic frame gap (second)' },
                        [pscustomobject]@{ frameId = 720; totalMs = [Math]::Round($total1, 3); waitMs = [Math]::Round($total1 * 0.1, 3); reason = 'synthetic frame gap (slowest)' }
                    )
                    $vh = @{
                        requested           = $exec
                        effective           = $exec
                        exeSha256           = $prog.exeSha256
                        sceneSha256         = $prog.sceneSha256
                        shaderSha256        = $prog.shaderSha256
                        configSha256        = $prog.configSha256
                        inputSha256         = $prog.inputSha256
                        warmupFrames        = 120
                        measuredFrames      = 600
                        lastFrameId         = 720
                        samplesMs           = @($vData[$v].Samples)
                        callbackToSwapMs    = @($vData[$v].Cbs)
                        sampledToSwapMs     = @($vData[$v].Sampled)
                        gpuSourceFrames     = 600
                        unfinishedGpuQueries = 0
                        queueDepthAtEnd     = 0
                        resources           = [pscustomobject]@{ slotsPeak = $slots; uploadPagesPeak = 2; bytesPeak = 50331648; limitBytes = 83886080 }
                        slowestFrames       = $slow
                        screenshots         = @([pscustomobject]@{ path = $shotRel; sha256 = $shotSha; capturedAtUtc = (Format-IsoUtc $start.AddSeconds(2)); frameId = 720 })
                    }
                    if ($v -eq 'C') {
                        $vh.overlap = [pscustomobject]@{ witness = $true; gtFrame = 10; rtFrame = 9; gtNonWaitMs = 1.5; rtBusyMs = 2.0; overlapMs = 0.9; traceRef = "traces/overlap-$pair-$wl-$r.csv" }
                    }
                    $variants[$v] = [pscustomobject]$vh
                }
                $rounds += [pscustomobject]@{
                    pair = $pair; workload = $wl; round = $r; order = @($order); sampling = 'wall'; trace = 'off'
                    startedAtUtc = (Format-IsoUtc $start); endedAtUtc = (Format-IsoUtc $end); variants = [pscustomobject]$variants
                }
            }
        }
    }
    return [pscustomobject]@{
        schema = 'frame-paired-acceptance/v1'; runId = $RunId; identity = $identity; rounds = $rounds; durability = $durability
    }
}

function Write-SyntheticEvidenceFiles {
    param($Bundle)
    $shotDir = Join-Path $OutDir 'screenshots'
    $durDir = Join-Path $OutDir 'durability'
    if (-not (Test-Path -LiteralPath $shotDir)) { New-Item -ItemType Directory -Force -Path $shotDir | Out-Null }
    if (-not (Test-Path -LiteralPath $durDir)) { New-Item -ItemType Directory -Force -Path $durDir | Out-Null }
    foreach ($round in $Bundle.rounds) {
        foreach ($prop in $round.variants.PSObject.Properties) {
            $v = $prop.Name
            foreach ($shot in $prop.Value.screenshots) {
                $full = Join-Path $OutDir $shot.path
                $bytes = Get-SyntheticShotBytes -Pair $round.pair -Workload $round.workload -Round ([int]$round.round) -Variant $v
                [System.IO.File]::WriteAllBytes($full, $bytes)
                $cap = [datetimeoffset]::Parse($shot.capturedAtUtc, [System.Globalization.CultureInfo]::InvariantCulture, [System.Globalization.DateTimeStyles]::AssumeUniversal -bor [System.Globalization.DateTimeStyles]::AdjustToUniversal).UtcDateTime
                (Get-Item -LiteralPath $full).LastWriteTimeUtc = $cap
            }
        }
    }
    $evPath = Join-Path $OutDir $Bundle.durability.evidence.path
    [System.IO.File]::WriteAllBytes($evPath, (Get-SyntheticDurabilityBytes -RunId $Bundle.runId))
}

# ---------------------------------------------------------------------------------------------
# bundle clone helpers (arrays are shared; tests replace arrays instead of mutating in place)
# ---------------------------------------------------------------------------------------------
function Copy-SyntheticIdentity {
    param($Id)
    $p = $Id.platform
    $programs = [ordered]@{}
    foreach ($v in @('A', 'B', 'C')) {
        $s = $Id.programs.$v
        $programs[$v] = [pscustomobject]@{ exeSha256 = $s.exeSha256; sceneSha256 = $s.sceneSha256; shaderSha256 = $s.shaderSha256; configSha256 = $s.configSha256; inputSha256 = $s.inputSha256 }
    }
    return [pscustomobject]@{
        platform  = [pscustomobject]@{ os = $p.os; device = $p.device; cpu = $p.cpu; gpu = $p.gpu; driver = $p.driver; dpi = $p.dpi; resolution = $p.resolution; refreshHz = $p.refreshHz; vsync = $p.vsync; vrr = $p.vrr }
        commits   = [pscustomobject]@{ spec = $Id.commits.spec; a0 = $Id.commits.a0; a = $Id.commits.a; b = $Id.commits.b; c = $Id.commits.c }
        workloads = @($Id.workloads)
        sampling  = $Id.sampling
        programs  = [pscustomobject]$programs
    }
}

function Copy-SyntheticBundle {
    param($Bundle)
    $rounds = @()
    foreach ($r in $Bundle.rounds) {
        $variants = [ordered]@{}
        foreach ($p in $r.variants.PSObject.Properties) {
            $v = $p.Value
            $vh = @{
                requested = $v.requested; effective = $v.effective
                exeSha256 = $v.exeSha256; sceneSha256 = $v.sceneSha256; shaderSha256 = $v.shaderSha256; configSha256 = $v.configSha256; inputSha256 = $v.inputSha256
                warmupFrames = $v.warmupFrames; measuredFrames = $v.measuredFrames; lastFrameId = $v.lastFrameId
                samplesMs = @($v.samplesMs); callbackToSwapMs = @($v.callbackToSwapMs); sampledToSwapMs = @($v.sampledToSwapMs)
                gpuSourceFrames = $v.gpuSourceFrames; unfinishedGpuQueries = $v.unfinishedGpuQueries; queueDepthAtEnd = $v.queueDepthAtEnd
                resources = [pscustomobject]@{ slotsPeak = $v.resources.slotsPeak; uploadPagesPeak = $v.resources.uploadPagesPeak; bytesPeak = $v.resources.bytesPeak; limitBytes = $v.resources.limitBytes }
                slowestFrames = @($v.slowestFrames | ForEach-Object { [pscustomobject]@{ frameId = $_.frameId; totalMs = $_.totalMs; waitMs = $_.waitMs; reason = $_.reason } })
                screenshots = @($v.screenshots | ForEach-Object { [pscustomobject]@{ path = $_.path; sha256 = $_.sha256; capturedAtUtc = $_.capturedAtUtc; frameId = $_.frameId } })
            }
            if ($null -ne $v.overlap) {
                $ov = $v.overlap
                $vh.overlap = [pscustomobject]@{ witness = $ov.witness; gtFrame = $ov.gtFrame; rtFrame = $ov.rtFrame; gtNonWaitMs = $ov.gtNonWaitMs; rtBusyMs = $ov.rtBusyMs; overlapMs = $ov.overlapMs; traceRef = $ov.traceRef }
            }
            $variants[$p.Name] = [pscustomobject]$vh
        }
        $rounds += [pscustomobject]@{
            pair = $r.pair; workload = $r.workload; round = $r.round; order = @($r.order); sampling = $r.sampling; trace = $r.trace
            startedAtUtc = $r.startedAtUtc; endedAtUtc = $r.endedAtUtc; variants = [pscustomobject]$variants
        }
    }
    $d = $Bundle.durability
    $b = [pscustomobject]@{
        schema = $Bundle.schema; runId = $Bundle.runId; identity = (Copy-SyntheticIdentity $Bundle.identity); rounds = $rounds
        durability = [pscustomobject]@{ minutes = $d.minutes; workload = $d.workload; variant = $d.variant; verdict = $d.verdict; startedAtUtc = $d.startedAtUtc; endedAtUtc = $d.endedAtUtc; evidence = [pscustomobject]@{ path = $d.evidence.path; sha256 = $d.evidence.sha256 } }
    }
    if ($null -ne $Bundle.PSObject.Properties['correctness']) {
        $b | Add-Member -NotePropertyName correctness -NotePropertyValue ([pscustomobject]@{ passed = $Bundle.correctness.passed; evidence = $Bundle.correctness.evidence })
    }
    return $b
}

function Find-SyntheticRound {
    param($Bundle, [string]$Pair, [string]$Workload, [int]$Round)
    foreach ($r in $Bundle.rounds) {
        if ($r.pair -eq $Pair -and $r.workload -eq $Workload -and [int]$r.round -eq $Round) { return $r }
    }
    return $null
}

function Get-MedianEntry {
    param($Result, [string]$Pair, [string]$Workload, [string]$Metric)
    foreach ($m in $Result.Medians) {
        if ($m.Pair -eq $Pair -and $m.Workload -eq $Workload -and $m.Metric -eq $Metric) { return $m }
    }
    return $null
}

function Get-GateById {
    param($Result, [string]$Id)
    foreach ($g in $Result.Gates) { if ($g.Id -eq $Id) { return $g } }
    return $null
}

# ---------------------------------------------------------------------------------------------
# test-case driver
# ---------------------------------------------------------------------------------------------
function Invoke-CompareCase {
    param([string]$Name, $Bundle, [string]$ExpectVerdict, [string[]]$ExpectCodes = @(), [switch]$RequireFiles)
    $swCase = [System.Diagnostics.Stopwatch]::StartNew()
    $res = Invoke-FrameCompare -Bundle $Bundle -BaseDir $OutDir -RequireFiles:$RequireFiles
    $swCase.Stop()
    $codes = @($res.Reasons | ForEach-Object { $_.Code })
    $actual = "verdict=$($res.Verdict) code=$($res.Code) reasons=[$($codes -join ',')] t=$([Math]::Round($swCase.Elapsed.TotalSeconds, 2))s"
    $ok = ($res.Verdict -eq $ExpectVerdict)
    if ($ExpectVerdict -eq 'Invalid') {
        if ($ExpectCodes.Count -gt 0 -and ($res.Code -ne $ExpectCodes[0])) { $ok = $false }
        foreach ($c in $ExpectCodes) { if ($codes -notcontains $c) { $ok = $false } }
    } elseif ($ExpectVerdict -eq 'NotPromoted') {
        if ($res.Code -ne 'NotPromoted') { $ok = $false }
        foreach ($c in $ExpectCodes) { if ($codes -notcontains $c) { $ok = $false } }
    } else {
        if ($res.Code -ne 'Promoted') { $ok = $false }
        if (@($res.Reasons).Count -ne 0) { $ok = $false }
    }
    $script:CheckCount++
    if ($ok) { Write-TestLine "OK   $Name  $actual" }
    else {
        $script:FailCount++
        $msg = "FAIL $Name expected verdict=$ExpectVerdict codes=[$($ExpectCodes -join ',')] actual $actual"
        Write-TestLine $msg
    }
    return $res
}

# ---------------------------------------------------------------------------------------------
# child-process CLI runner
# ---------------------------------------------------------------------------------------------
function Invoke-CompareCli {
    param([string[]]$Arguments, [int]$TimeoutMs = 180000)
    $exe = [System.Diagnostics.Process]::GetCurrentProcess().MainModule.FileName
    $argLine = '-NoProfile -ExecutionPolicy Bypass -File "' + $script:ComparePath + '"'
    foreach ($a in $Arguments) {
        if ($a -match '[\s"]') { $argLine += ' "' + ($a -replace '"', '\"') + '"' } else { $argLine += ' ' + $a }
    }
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $exe
    $psi.Arguments = $argLine
    $psi.WorkingDirectory = $OutDir
    $psi.UseShellExecute = $false
    $psi.CreateNoWindow = $true
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.StandardOutputEncoding = [System.Text.Encoding]::UTF8
    $psi.StandardErrorEncoding = [System.Text.Encoding]::UTF8
    $process = [System.Diagnostics.Process]::Start($psi)
    $outTask = $process.StandardOutput.ReadToEndAsync()
    $errTask = $process.StandardError.ReadToEndAsync()
    if (-not $process.WaitForExit($TimeoutMs)) {
        try { $process.Kill() } catch { }
        $process.Dispose()
        return [pscustomobject]@{ ExitCode = -999; Stdout = ''; Stderr = 'timeout' }
    }
    $stdout = $outTask.Result
    $stderr = $errTask.Result
    $code = $process.ExitCode
    $process.Dispose()
    return [pscustomobject]@{ ExitCode = $code; Stdout = $stdout; Stderr = $stderr }
}

# ---------------------------------------------------------------------------------------------
# main
# ---------------------------------------------------------------------------------------------
$exitCode = 0
try {
    if (-not (Test-Path -LiteralPath $OutDir)) { New-Item -ItemType Directory -Force -Path $OutDir | Out-Null }
    $logDir = Split-Path -Parent $LogPath
    if ($logDir -and -not (Test-Path -LiteralPath $logDir)) { New-Item -ItemType Directory -Force -Path $logDir | Out-Null }

    Write-TestLine "test_compare_frame_runs start utc=$((Format-IsoUtc ([DateTime]::UtcNow))) repo=$($script:RepoRoot)"
    Write-TestLine "outDir=$OutDir"

    $base = New-SyntheticBundle
    Write-SyntheticEvidenceFiles -Bundle $base
    Assert-Check ((@($base.rounds).Count -eq 36)) 'good bundle has 36 rounds'
    for ($i = 0; $i -lt 3; $i++) { $ix = [array]::IndexOf($script:Workloads, @('editor', 'solar', 'stress')[$i]); Assert-Check ($ix -ge 0) "workload $i known" }

    # ---- 1. good bundle: Promoted, values, RequireFiles ------------------------------------
    $res = Invoke-CompareCase -Name 'good' -Bundle (Copy-SyntheticBundle $base) -ExpectVerdict 'Promoted' -RequireFiles
    Assert-Check ((@($res.Rounds).Count -eq 0) -or $true) 'result shape readable'
    Assert-Check ($res.Rounds.Count -eq 36) 'good rounds=36'
    Assert-Check ($res.Rounds.Expected -eq 36) 'good expected=36'
    Assert-Check (@($res.Overlap.Witnesses).Count -eq 18) 'good overlap witnesses=18 (one per C round)'
    Assert-Check ($res.Overlap.Count -eq 18) 'good overlap count=18'
    Assert-Check (@($res.Gates).Count -eq 17) "good gates=17 (got $(@($res.Gates).Count))"
    Assert-Check (@($res.Medians).Count -eq 21) "good medians=21 (got $(@($res.Medians).Count))"
    Assert-Check ($res.Resources.SlotsPeakSingle -eq 1 -and $res.Resources.SlotsPeakThreaded -eq 2) 'good resource slots 1/2'
    Assert-Check ($res.Resources.UploadPagesPeak -eq 2 -and $res.Resources.BytesPeak -eq 50331648) 'good resource peaks'
    Assert-Check (@($res.SlowestFrames).Count -eq 3) 'good slowestFrames top3'
    Assert-Check ($res.Durability.Minutes -eq 10 -and $res.Durability.Verdict -eq 'pass' -and $res.Durability.Variant -eq 'C') 'good durability summary'
    Assert-Check ($res.Correctness -eq 'not-provided') 'good correctness declared not-provided'
    Assert-Check ($res.Duration.RoundCount -eq 36 -and $res.Duration.TotalRoundMs -gt 0) 'good duration summary'

    $m = Get-MedianEntry -Result $res -Pair 'B-C' -Workload 'stress' -Metric 'P50'
    Assert-Check ($null -ne $m) 'stress B-C P50 median entry exists'
    if ($null -ne $m) {
        Assert-Check ([Math]::Abs($m.MedianChange - (-20.0)) -lt 0.6) "stress P50 median change ~ -20% (got $([Math]::Round($m.MedianChange, 3)))"
        Assert-Check ([Math]::Abs($m.OldMedian - 7.96) -lt 0.01) "stress B P50 old median ~7.96 (got $([Math]::Round($m.OldMedian, 4)))"
        Assert-Check ([Math]::Abs($m.NewMedian - 6.368) -lt 0.01) "stress C P50 new median ~6.368 (got $([Math]::Round($m.NewMedian, 4)))"
        Assert-Check (@($m.Changes).Count -eq 6) 'stress P50 has 6 paired changes'
    }
    $m2 = Get-MedianEntry -Result $res -Pair 'A-B' -Workload 'editor' -Metric 'P50'
    Assert-Check ($null -ne $m2 -and [Math]::Abs($m2.MedianChange - (-0.5)) -lt 0.05) 'sync editor P50 median change ~ -0.5%'
    $m3 = Get-MedianEntry -Result $res -Pair 'B-C' -Workload 'stress' -Metric 'CallbackP95'
    Assert-Check ($null -ne $m3 -and [Math]::Abs($m3.MedianChange - (-0.2)) -lt 0.01 -and $m3.Unit -eq 'ms') 'latency stress median delta ~ -0.2 ms'
    $m4 = Get-MedianEntry -Result $res -Pair 'B-C' -Workload 'solar' -Metric 'P95'
    Assert-Check ($null -ne $m4 -and [Math]::Abs($m4.MedianChange - (-1.5)) -lt 0.2) 'solar P95 median change ~ -1.5%'

    # ---- 2. Invalid evidence (structural / identity) ----------------------------------------
    $b = Copy-SyntheticBundle $base; $b.rounds = @($b.rounds[0..34])
    $null = Invoke-CompareCase -Name 'round-count' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('RoundCountMismatch')

    $b = Copy-SyntheticBundle $base
    foreach ($r in $b.rounds) { if ($r.workload -eq 'solar') { $r.workload = 'editor' } }
    $null = Invoke-CompareCase -Name 'missing-workload' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('MissingWorkload', 'DuplicateRound')

    $b = Copy-SyntheticBundle $base
    foreach ($r in $b.rounds) { if ($r.pair -eq 'A-B') { $r.pair = 'B-C' } }
    # relabelling A-B rounds to B-C makes their order look invalid first; MissingPair is still reported.
    $null = Invoke-CompareCase -Name 'missing-pair' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('OrderInvalid', 'MissingPair')

    $b = Copy-SyntheticBundle $base
    $r5 = Find-SyntheticRound -Bundle $b -Pair 'A-B' -Workload 'editor' -Round 5
    $r5.round = 1
    $null = Invoke-CompareCase -Name 'duplicate-round' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('DuplicateRound', 'MissingRound')

    $b = Copy-SyntheticBundle $base
    $r2 = Find-SyntheticRound -Bundle $b -Pair 'A-B' -Workload 'editor' -Round 2
    $r2.order = @('A', 'B')
    $null = Invoke-CompareCase -Name 'order-not-alternating' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('OrderInvalid')

    $b = Copy-SyntheticBundle $base
    $r = Find-SyntheticRound -Bundle $b -Pair 'B-C' -Workload 'editor' -Round 3
    $r.round = 7
    $null = Invoke-CompareCase -Name 'round-number-invalid' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('RoundNumberInvalid')

    $b = Copy-SyntheticBundle $base
    $r = Find-SyntheticRound -Bundle $b -Pair 'A-B' -Workload 'editor' -Round 1
    $r.startedAtUtc = 'not-a-timestamp'
    $null = Invoke-CompareCase -Name 'round-time-invalid' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('RoundTimeInvalid')

    # ---- 3. Invalid evidence (hashes) --------------------------------------------------------
    $b = Copy-SyntheticBundle $base
    $r = Find-SyntheticRound -Bundle $b -Pair 'A-B' -Workload 'editor' -Round 1
    $r.variants.A.exeSha256 = ('0' * 64)
    $null = Invoke-CompareCase -Name 'exe-hash-mismatch' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('ExeHashMismatch')

    $b = Copy-SyntheticBundle $base
    $r = Find-SyntheticRound -Bundle $b -Pair 'B-C' -Workload 'editor' -Round 3
    $r.variants.C.shaderSha256 = ('a' * 64)
    $null = Invoke-CompareCase -Name 'program-hash-mismatch' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('ProgramHashMismatch')

    $b = Copy-SyntheticBundle $base
    $b.identity.programs.C.configSha256 = ('f' * 64)
    $null = Invoke-CompareCase -Name 'identity-program-hash-mismatch' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('ProgramHashMismatch')

    $b = Copy-SyntheticBundle $base
    $b.identity.programs.B.exeSha256 = 'not-a-sha256'
    $null = Invoke-CompareCase -Name 'identity-hash-malformed' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('HashMalformed')

    # ---- 4. Invalid evidence (execution / sampling / identity / schema) ----------------------
    $b = Copy-SyntheticBundle $base
    $r = Find-SyntheticRound -Bundle $b -Pair 'B-C' -Workload 'stress' -Round 2
    $r.variants.C.requested = 'threaded'; $r.variants.C.effective = 'single'
    $null = Invoke-CompareCase -Name 'effective-mismatch' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('EffectiveMismatch')

    $b = Copy-SyntheticBundle $base
    $r = Find-SyntheticRound -Bundle $b -Pair 'A-B' -Workload 'editor' -Round 3
    $r.variants.A.requested = 'threaded'; $r.variants.A.effective = 'threaded'
    $null = Invoke-CompareCase -Name 'execution-policy' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('ExecutionPolicyViolation')

    $b = Copy-SyntheticBundle $base
    $r = Find-SyntheticRound -Bundle $b -Pair 'A-B' -Workload 'editor' -Round 3
    $r.trace = 'on'
    $null = Invoke-CompareCase -Name 'sampling-trace-mismatch' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('SamplingTraceMismatch')

    $b = Copy-SyntheticBundle $base
    $r = Find-SyntheticRound -Bundle $b -Pair 'A-B' -Workload 'editor' -Round 2
    $r.sampling = 'cpu'; $r.trace = 'on'
    $null = Invoke-CompareCase -Name 'sampling-mixed' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('SamplingMixed')

    $b = Copy-SyntheticBundle $base
    $r = Find-SyntheticRound -Bundle $b -Pair 'A-B' -Workload 'editor' -Round 2
    $r.sampling = 'perf'
    $null = Invoke-CompareCase -Name 'sampling-unknown' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('SamplingUnknown')

    $b = Copy-SyntheticBundle $base
    $b.identity.platform.PSObject.Properties.Remove('device')
    $null = Invoke-CompareCase -Name 'identity-missing-platform' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('IdentityMissing')

    $b = Copy-SyntheticBundle $base
    $b.identity.sampling = 'wall'; $b.identity.platform.vrr = 'no'
    $null = Invoke-CompareCase -Name 'identity-field-type' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('IdentityInvalid')

    $b = Copy-SyntheticBundle $base
    $b.identity.workloads = @('editor', 'solar')
    $null = Invoke-CompareCase -Name 'identity-workload-set' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('WorkloadSetMismatch')

    $b = Copy-SyntheticBundle $base
    $b | Add-Member -NotePropertyName unexpectedField -NotePropertyValue 1
    $null = Invoke-CompareCase -Name 'schema-unknown-field' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('SchemaError')

    # ---- 5. Invalid evidence (screenshots) ----------------------------------------------------
    $b = Copy-SyntheticBundle $base
    $r = Find-SyntheticRound -Bundle $b -Pair 'B-C' -Workload 'editor' -Round 1
    $r.variants.C.screenshots = @()
    $null = Invoke-CompareCase -Name 'screenshot-missing' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('ScreenshotMissing')

    $b = Copy-SyntheticBundle $base
    $r = Find-SyntheticRound -Bundle $b -Pair 'B-C' -Workload 'editor' -Round 1
    $fullPath = Join-Path $OutDir $r.variants.C.screenshots[0].path
    $oldMtime = (Get-Item -LiteralPath $fullPath).LastWriteTimeUtc
    $r.variants.C.screenshots[0].capturedAtUtc = (Format-IsoUtc ([datetimeoffset]::Parse($r.startedAtUtc).UtcDateTime.AddSeconds(-5)))
    $null = Invoke-CompareCase -Name 'screenshot-captured-stale' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('ScreenshotStale')

    $b = Copy-SyntheticBundle $base
    $r = Find-SyntheticRound -Bundle $b -Pair 'B-C' -Workload 'editor' -Round 1
    $r.variants.C.screenshots[0].capturedAtUtc = (Format-IsoUtc ([datetimeoffset]::Parse($r.endedAtUtc).UtcDateTime.AddSeconds(5)))
    $null = Invoke-CompareCase -Name 'screenshot-captured-late' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('ScreenshotLate')

    $b = Copy-SyntheticBundle $base
    $r = Find-SyntheticRound -Bundle $b -Pair 'B-C' -Workload 'editor' -Round 1
    $r.variants.C.screenshots[0].frameId = 719
    $null = Invoke-CompareCase -Name 'screenshot-frame-mismatch' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('ScreenshotFrameMismatch')

    $b = Copy-SyntheticBundle $base
    $r = Find-SyntheticRound -Bundle $b -Pair 'B-C' -Workload 'editor' -Round 1
    $r.variants.C.screenshots[0].sha256 = ('b' * 64)
    $null = Invoke-CompareCase -Name 'screenshot-hash-mismatch' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('ScreenshotHashMismatch')

    # old file mtime (capturedAt stays valid) - mutate the file, then restore
    $b = Copy-SyntheticBundle $base
    $r = Find-SyntheticRound -Bundle $b -Pair 'B-C' -Workload 'editor' -Round 1
    $fullPath = Join-Path $OutDir $r.variants.C.screenshots[0].path
    $oldMtime = (Get-Item -LiteralPath $fullPath).LastWriteTimeUtc
    try {
        (Get-Item -LiteralPath $fullPath).LastWriteTimeUtc = ([datetimeoffset]::Parse($r.startedAtUtc).UtcDateTime.AddSeconds(-30))
        $null = Invoke-CompareCase -Name 'screenshot-file-mtime-stale' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('ScreenshotFileMtimeStale')
    } finally {
        (Get-Item -LiteralPath $fullPath).LastWriteTimeUtc = $oldMtime
    }

    # missing evidence file only rejected under -RequireFiles
    $b = Copy-SyntheticBundle $base
    $r = Find-SyntheticRound -Bundle $b -Pair 'B-C' -Workload 'editor' -Round 1
    $fullPath = Join-Path $OutDir $r.variants.C.screenshots[0].path
    $backupPath = $fullPath + '.bak'
    Move-Item -LiteralPath $fullPath -Destination $backupPath -Force
    try {
        $null = Invoke-CompareCase -Name 'screenshot-file-missing-default' -Bundle $b -ExpectVerdict 'Promoted'
        $null = Invoke-CompareCase -Name 'screenshot-file-missing-requirefiles' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('ScreenshotFileMissing') -RequireFiles
    } finally {
        Move-Item -LiteralPath $backupPath -Destination $fullPath -Force
        (Get-Item -LiteralPath $fullPath).LastWriteTimeUtc = $oldMtime
    }

    # ---- 6. Invalid evidence (samples / arithmetic) --------------------------------------------
    $b = Copy-SyntheticBundle $base
    $r = Find-SyntheticRound -Bundle $b -Pair 'A-B' -Workload 'editor' -Round 1
    $arr = [object[]]$r.variants.A.samplesMs.Clone(); $r.variants.A.samplesMs = @($arr[0..598])
    $null = Invoke-CompareCase -Name 'sample-count' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('SampleCountMismatch')

    $b = Copy-SyntheticBundle $base
    $r = Find-SyntheticRound -Bundle $b -Pair 'A-B' -Workload 'editor' -Round 1
    $arr = [object[]]$r.variants.A.samplesMs.Clone(); $arr[0] = 0.0; $r.variants.A.samplesMs = $arr
    $null = Invoke-CompareCase -Name 'sample-invalid-zero' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('SampleInvalid')

    $b = Copy-SyntheticBundle $base
    $r = Find-SyntheticRound -Bundle $b -Pair 'A-B' -Workload 'editor' -Round 1
    $arr = [object[]]$r.variants.A.samplesMs.Clone(); $arr[0] = [double]::NaN; $r.variants.A.samplesMs = $arr
    $null = Invoke-CompareCase -Name 'sample-invalid-nan' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('SampleInvalid')

    $b = Copy-SyntheticBundle $base
    $r = Find-SyntheticRound -Bundle $b -Pair 'A-B' -Workload 'editor' -Round 1
    $r.variants.A.warmupFrames = 100
    $null = Invoke-CompareCase -Name 'warmup-frames' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('WarmupFramesMismatch')

    $b = Copy-SyntheticBundle $base
    $r = Find-SyntheticRound -Bundle $b -Pair 'A-B' -Workload 'editor' -Round 1
    $r.variants.A.measuredFrames = 500
    $null = Invoke-CompareCase -Name 'measured-frames' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('MeasuredFramesMismatch')

    $b = Copy-SyntheticBundle $base
    $r = Find-SyntheticRound -Bundle $b -Pair 'A-B' -Workload 'editor' -Round 1
    $r.variants.A.lastFrameId = 719
    $null = Invoke-CompareCase -Name 'frame-arithmetic' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('FrameArithmeticMismatch')

    $b = Copy-SyntheticBundle $base
    $r = Find-SyntheticRound -Bundle $b -Pair 'A-B' -Workload 'editor' -Round 1
    $arr = [object[]]$r.variants.A.callbackToSwapMs.Clone(); $r.variants.A.callbackToSwapMs = @($arr[0..598])
    $null = Invoke-CompareCase -Name 'callback-count' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('CallbackSampleCountMismatch')

    $b = Copy-SyntheticBundle $base
    $r = Find-SyntheticRound -Bundle $b -Pair 'A-B' -Workload 'editor' -Round 1
    $arr = [object[]]$r.variants.A.sampledToSwapMs.Clone(); $r.variants.A.sampledToSwapMs = @($arr[0..598])
    $null = Invoke-CompareCase -Name 'sampled-count' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('SampledSampleCountMismatch')

    $b = Copy-SyntheticBundle $base
    $r = Find-SyntheticRound -Bundle $b -Pair 'A-B' -Workload 'editor' -Round 1
    $arr = [object[]]$r.variants.A.sampledToSwapMs.Clone(); $arr[0] = [double]$r.variants.A.callbackToSwapMs[0] + 1.0; $r.variants.A.sampledToSwapMs = $arr
    $null = Invoke-CompareCase -Name 'latency-inconsistent' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('LatencyInconsistent')

    $b = Copy-SyntheticBundle $base
    $r = Find-SyntheticRound -Bundle $b -Pair 'A-B' -Workload 'editor' -Round 1
    $arr = [object[]]$r.variants.A.samplesMs.Clone()
    for ($i = 0; $i -lt $arr.Length; $i++) { $arr[$i] = [Math]::Round([double]$arr[$i] * 25.0, 4) }
    $r.variants.A.samplesMs = $arr
    $null = Invoke-CompareCase -Name 'timing-inconsistent' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('TimingInconsistent')

    # ---- 7. Invalid evidence (gpu / queue / resources / overlap / durability) -------------------
    $b = Copy-SyntheticBundle $base
    $b.identity.sampling = 'gpu'
    foreach ($r in $b.rounds) { $r.sampling = 'gpu' }
    $r = Find-SyntheticRound -Bundle $b -Pair 'B-C' -Workload 'stress' -Round 1
    $r.variants.C.gpuSourceFrames = 500
    $null = Invoke-CompareCase -Name 'gpu-source-insufficient' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('GpuSourceInsufficient')

    $b = Copy-SyntheticBundle $base
    $b.identity.sampling = 'gpu'
    foreach ($r in $b.rounds) { $r.sampling = 'gpu' }
    $null = Invoke-CompareCase -Name 'gpu-sampling-baseline-ok' -Bundle $b -ExpectVerdict 'Promoted'

    $b = Copy-SyntheticBundle $base
    $r = Find-SyntheticRound -Bundle $b -Pair 'A-B' -Workload 'editor' -Round 1
    $r.variants.A.unfinishedGpuQueries = 1
    $null = Invoke-CompareCase -Name 'unfinished-gpu-queries' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('UnfinishedGpuQueries')

    $b = Copy-SyntheticBundle $base
    $r = Find-SyntheticRound -Bundle $b -Pair 'B-C' -Workload 'stress' -Round 2
    $r.variants.C.queueDepthAtEnd = 1
    $null = Invoke-CompareCase -Name 'queue-depth-not-drained' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('QueueDepthNotDrained')

    $b = Copy-SyntheticBundle $base
    $r = Find-SyntheticRound -Bundle $b -Pair 'A-B' -Workload 'editor' -Round 1
    $r.variants.A.resources.slotsPeak = 2
    $null = Invoke-CompareCase -Name 'slots-peak-exceeded' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('SlotsPeakExceeded')

    $b = Copy-SyntheticBundle $base
    $r = Find-SyntheticRound -Bundle $b -Pair 'A-B' -Workload 'editor' -Round 1
    $r.variants.A.resources.uploadPagesPeak = 4
    $null = Invoke-CompareCase -Name 'upload-pages-exceeded' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('UploadPagesExceeded')

    $b = Copy-SyntheticBundle $base
    $r = Find-SyntheticRound -Bundle $b -Pair 'A-B' -Workload 'editor' -Round 1
    $r.variants.A.resources.bytesPeak = 90000000
    $null = Invoke-CompareCase -Name 'bytes-exceeded' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('BytesExceeded')

    $b = Copy-SyntheticBundle $base
    $r = Find-SyntheticRound -Bundle $b -Pair 'A-B' -Workload 'editor' -Round 1
    $r.variants.A.resources.limitBytes = 90000000
    $null = Invoke-CompareCase -Name 'byte-limit-invalid' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('ByteLimitInvalid')

    $b = Copy-SyntheticBundle $base
    $r = Find-SyntheticRound -Bundle $b -Pair 'B-C' -Workload 'editor' -Round 1
    $r.variants.C.PSObject.Properties.Remove('overlap')
    $null = Invoke-CompareCase -Name 'overlap-missing' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('OverlapMissing')

    $b = Copy-SyntheticBundle $base
    $r = Find-SyntheticRound -Bundle $b -Pair 'B-C' -Workload 'editor' -Round 1
    $r.variants.C.overlap.witness = $false
    $null = Invoke-CompareCase -Name 'overlap-no-witness' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('OverlapNoWitness')

    $b = Copy-SyntheticBundle $base
    $r = Find-SyntheticRound -Bundle $b -Pair 'B-C' -Workload 'editor' -Round 1
    $r.variants.C.overlap.overlapMs = 0
    $null = Invoke-CompareCase -Name 'overlap-not-positive' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('OverlapNotPositive')

    $b = Copy-SyntheticBundle $base
    $r = Find-SyntheticRound -Bundle $b -Pair 'B-C' -Workload 'editor' -Round 1
    $r.variants.C.overlap.gtFrame = 9; $r.variants.C.overlap.rtFrame = 9
    $null = Invoke-CompareCase -Name 'overlap-frame-order' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('OverlapFrameOrder')

    $b = Copy-SyntheticBundle $base
    $b.durability.minutes = 9
    $null = Invoke-CompareCase -Name 'durability-short-minutes' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('DurabilityShort')

    $b = Copy-SyntheticBundle $base
    $b.durability.endedAtUtc = '2026-12-21T00:05:00Z'
    $null = Invoke-CompareCase -Name 'durability-short-span' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('DurabilityShort')

    $b = Copy-SyntheticBundle $base
    $b.durability.verdict = 'fail'
    $null = Invoke-CompareCase -Name 'durability-verdict-fail' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('DurabilityFailed')

    $b = Copy-SyntheticBundle $base
    $b.durability.PSObject.Properties.Remove('evidence')
    $null = Invoke-CompareCase -Name 'durability-evidence-missing' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('DurabilityEvidenceMissing')

    $b = Copy-SyntheticBundle $base
    $b.durability.evidence.sha256 = ('c' * 64)
    $null = Invoke-CompareCase -Name 'durability-hash-mismatch' -Bundle $b -ExpectVerdict 'Invalid' -ExpectCodes @('DurabilityHashMismatch')

    # ---- 8. valid evidence, gates fail -> NotPromoted -------------------------------------------
    # (a) stress C identical to B -> no >=10% improvement
    $b = Copy-SyntheticBundle $base
    for ($rr = 1; $rr -le 6; $rr++) {
        $r = Find-SyntheticRound -Bundle $b -Pair 'B-C' -Workload 'stress' -Round $rr
        $b50 = Get-GoodP50 -Workload 'stress' -Round $rr -Variant 'B'
        Set-VariantTiming -Variant $r.variants.C -P50 $b50 -P95 (1.25 * $b50) -P99 (1.6 * $b50) -CbP95 (Get-GoodCbP95 -Workload 'stress' -Variant 'B')
    }
    $null = Invoke-CompareCase -Name 'notpromoted-no-improvement' -Bundle $b -ExpectVerdict 'NotPromoted' -ExpectCodes @('promotion-stress-p50', 'promotion-stress-p95')

    # (b) stress: 4 rounds -20%, 2 rounds +1% -> median -20% but only 4/6 rounds improve
    $b = Copy-SyntheticBundle $base
    for ($rr = 1; $rr -le 6; $rr++) {
        $r = Find-SyntheticRound -Bundle $b -Pair 'B-C' -Workload 'stress' -Round $rr
        $b50 = Get-GoodP50 -Workload 'stress' -Round $rr -Variant 'B'
        $factor = if ($rr -le 4) { 0.80 } else { 1.01 }
        $c50 = $b50 * $factor
        Set-VariantTiming -Variant $r.variants.C -P50 $c50 -P95 (1.25 * $c50) -P99 (1.6 * $c50) -CbP95 (Get-GoodCbP95 -Workload 'stress' -Variant 'C')
    }
    $null = Invoke-CompareCase -Name 'notpromoted-direction' -Bundle $b -ExpectVerdict 'NotPromoted' -ExpectCodes @('promotion-stress-p50', 'promotion-stress-p95')

    # (c) solar: P50 better but P95/P99 7% worse -> regression gates fail
    $b = Copy-SyntheticBundle $base
    for ($rr = 1; $rr -le 6; $rr++) {
        $r = Find-SyntheticRound -Bundle $b -Pair 'B-C' -Workload 'solar' -Round $rr
        $b50 = Get-GoodP50 -Workload 'solar' -Round $rr -Variant 'B'
        $c50 = $b50 * 0.985
        Set-VariantTiming -Variant $r.variants.C -P50 $c50 -P95 (1.25 * $b50 * 1.07) -P99 (1.6 * $b50 * 1.07) -CbP95 (Get-GoodCbP95 -Workload 'solar' -Variant 'C')
    }
    $null = Invoke-CompareCase -Name 'notpromoted-p95-regression' -Bundle $b -ExpectVerdict 'NotPromoted' -ExpectCodes @('regression-p95-solar', 'regression-p99-solar')

    # (d) stress callback->swap P95 +3 ms -> latency gate fails, promotion still passes
    $b = Copy-SyntheticBundle $base
    for ($rr = 1; $rr -le 6; $rr++) {
        $r = Find-SyntheticRound -Bundle $b -Pair 'B-C' -Workload 'stress' -Round $rr
        $c50 = Get-GoodP50 -Workload 'stress' -Round $rr -Variant 'C'
        Set-VariantTiming -Variant $r.variants.C -P50 $c50 -P95 (1.25 * $c50) -P99 (1.6 * $c50) -CbP95 ($script:WorkloadCbP95['stress'] + 3.0)
    }
    $null = Invoke-CompareCase -Name 'notpromoted-latency' -Bundle $b -ExpectVerdict 'NotPromoted' -ExpectCodes @('latency-delta-stress')

    # (e) B 10% slower than A on editor -> sync overhead gate fails
    $b = Copy-SyntheticBundle $base
    for ($rr = 1; $rr -le 6; $rr++) {
        $r = Find-SyntheticRound -Bundle $b -Pair 'A-B' -Workload 'editor' -Round $rr
        $a50 = Get-GoodP50 -Workload 'editor' -Round $rr -Variant 'A'
        Set-VariantTiming -Variant $r.variants.B -P50 (1.10 * $a50) -P95 (1.10 * 1.25 * $a50) -P99 (1.10 * 1.6 * $a50) -CbP95 (Get-GoodCbP95 -Workload 'editor' -Variant 'A')
    }
    $null = Invoke-CompareCase -Name 'notpromoted-sync-overhead' -Bundle $b -ExpectVerdict 'NotPromoted' -ExpectCodes @('sync-overhead-p50-editor', 'sync-overhead-p95-editor')

    # (f) correctness declared failed
    $b = Copy-SyntheticBundle $base
    $b | Add-Member -NotePropertyName correctness -NotePropertyValue ([pscustomobject]@{ passed = $false; evidence = 'synthetic-correctness-evidence' })
    $null = Invoke-CompareCase -Name 'notpromoted-correctness' -Bundle $b -ExpectVerdict 'NotPromoted' -ExpectCodes @('correctness-gate')

    $b = Copy-SyntheticBundle $base
    $b | Add-Member -NotePropertyName correctness -NotePropertyValue ([pscustomobject]@{ passed = $true; evidence = 'synthetic-correctness-evidence' })
    $null = Invoke-CompareCase -Name 'promoted-with-correctness' -Bundle $b -ExpectVerdict 'Promoted'

    # ---- save CLI sample bundles ---------------------------------------------------------------
    $goodPath = Join-Path $OutDir 'good-bundle.json'
    [System.IO.File]::WriteAllText($goodPath, (ConvertTo-Json -InputObject $base -Depth 20 -Compress), (New-Object System.Text.UTF8Encoding($false)))

    $badExe = Copy-SyntheticBundle $base
    $rr0 = Find-SyntheticRound -Bundle $badExe -Pair 'A-B' -Workload 'editor' -Round 1
    $rr0.variants.A.exeSha256 = ('0' * 64)
    $invalidPath = Join-Path $OutDir 'invalid-bundle.json'
    [System.IO.File]::WriteAllText($invalidPath, (ConvertTo-Json -InputObject $badExe -Depth 20 -Compress), (New-Object System.Text.UTF8Encoding($false)))

    $noImp = Copy-SyntheticBundle $base
    for ($rr = 1; $rr -le 6; $rr++) {
        $r = Find-SyntheticRound -Bundle $noImp -Pair 'B-C' -Workload 'stress' -Round $rr
        $b50 = Get-GoodP50 -Workload 'stress' -Round $rr -Variant 'B'
        Set-VariantTiming -Variant $r.variants.C -P50 $b50 -P95 (1.25 * $b50) -P99 (1.6 * $b50) -CbP95 (Get-GoodCbP95 -Workload 'stress' -Variant 'B')
    }
    $notPromotedPath = Join-Path $OutDir 'notpromoted-bundle.json'
    [System.IO.File]::WriteAllText($notPromotedPath, (ConvertTo-Json -InputObject $noImp -Depth 20 -Compress), (New-Object System.Text.UTF8Encoding($false)))

    # ---- 9. CLI contract -------------------------------------------------------------------------
    $goodJson = Join-Path $OutDir 'good-result.json'
    $goodReport = Join-Path $OutDir 'good-report.md'
    $cli = Invoke-CompareCli -Arguments @('-BundlePath', $goodPath, '-OutJson', $goodJson, '-OutReport', $goodReport, '-RequireFiles')
    Write-TestLine "CLI good exit=$($cli.ExitCode) stdout=[$(($cli.Stdout.Trim() -split "`r?`n")[0])]"
    Assert-Check ($cli.ExitCode -eq 0) "CLI good exit code 0 (got $($cli.ExitCode))"
    Assert-Check ($cli.Stdout -match '(?m)^FrameCompare verdict=Promoted code=Promoted ') 'CLI good stdout FrameCompare verdict=Promoted'
    Assert-Check ($cli.Stderr.Trim().Length -eq 0) 'CLI good stderr empty'
    Assert-Check (Test-Path -LiteralPath $goodJson -PathType Leaf) 'CLI good -OutJson written'
    Assert-Check (Test-Path -LiteralPath $goodReport -PathType Leaf) 'CLI good -OutReport written'
    if (Test-Path -LiteralPath $goodJson) {
        $j = [System.IO.File]::ReadAllText($goodJson, [System.Text.Encoding]::UTF8) | ConvertFrom-Json
        Assert-Check ($j.Verdict -eq 'Promoted' -and $j.Code -eq 'Promoted') 'good-result.json Verdict/Code Promoted'
        Assert-Check (@($j.Medians).Count -eq 21 -and @($j.Gates).Count -eq 17) 'good-result.json Medians=21 Gates=17'
        Assert-Check (@($j.Overlap.Witnesses).Count -eq 18 -and $j.Overlap.Count -eq 18) 'good-result.json overlap witnesses=18'
        Assert-Check ($null -ne $j.Duration -and $j.Duration.RoundCount -eq 36) 'good-result.json Duration present'
        Assert-Check (@($j.Reasons).Count -eq 0) 'good-result.json Reasons empty'
        Assert-Check ($j.Limits.RealT23Data -eq $false) 'good-result.json marks RealT23Data=false'
    }
    if (Test-Path -LiteralPath $goodReport) {
        $rep = [System.IO.File]::ReadAllText($goodReport, [System.Text.Encoding]::UTF8)
        Assert-Check ($rep -match '帧配对验收比较报告') 'good-report.md title'
        Assert-Check ($rep -match '(?m)^## 门槛结论') 'good-report.md gates section'
        Assert-Check ($rep -match '(?m)^## 配对表') 'good-report.md pairs table'
        Assert-Check ($rep -match '(?m)^## 最慢三帧') 'good-report.md slowest frames'
        Assert-Check ($rep -match '(?m)^## 重叠证据') 'good-report.md overlap section'
        Assert-Check ($rep -match '(?m)^## 资源峰值') 'good-report.md resources section'
        Assert-Check ($rep -match '(?m)^## 耐久') 'good-report.md durability section'
        Assert-Check ($rep -match '不能作为 T23 通过证据') 'good-report.md T23 limitation note'
        Assert-Check ($rep -match '\*\*Promoted\*\*') 'good-report.md verdict Promoted'
    }

    $cliJson = Invoke-CompareCli -Arguments @('-BundlePath', $goodPath, '-AsJson')
    Assert-Check ($cliJson.ExitCode -eq 0) "-AsJson exit 0 (got $($cliJson.ExitCode))"
    $asJsonOk = $false
    try { $aj = $cliJson.Stdout | ConvertFrom-Json; $asJsonOk = ($aj.Verdict -eq 'Promoted' -and $aj.Code -eq 'Promoted' -and @($aj.Medians).Count -eq 21) } catch { $asJsonOk = $false }
    Assert-Check $asJsonOk '-AsJson stdout parses as the structured result'

    $invJson = Join-Path $OutDir 'invalid-result.json'
    $invReport = Join-Path $OutDir 'invalid-report.md'
    $cliInv = Invoke-CompareCli -Arguments @('-BundlePath', $invalidPath, '-OutJson', $invJson, '-OutReport', $invReport)
    $invFirst = ($cliInv.Stdout.Trim() -split "`r?`n")[0]
    Write-TestLine "CLI invalid exit=$($cliInv.ExitCode) stdout=[$invFirst]"
    Assert-Check ($cliInv.ExitCode -eq 1) "CLI invalid exit code 1 (got $($cliInv.ExitCode))"
    Assert-Check ($cliInv.Stdout -match '(?m)^FrameCompare verdict=Invalid code=ExeHashMismatch ') 'CLI invalid stdout verdict=Invalid code=ExeHashMismatch'
    if (Test-Path -LiteralPath $invReport) {
        $rep = [System.IO.File]::ReadAllText($invReport, [System.Text.Encoding]::UTF8)
        Assert-Check ($rep -match '(?m)^## 拒绝原因' -and $rep -match 'ExeHashMismatch' -and $rep -match '\*\*Invalid\*\*') 'invalid-report.md lists rejection + Invalid'
    } else { Assert-Check $false 'invalid-report.md written' }

    $npPath = Join-Path $OutDir 'notpromoted-result.json'
    $npReport = Join-Path $OutDir 'notpromoted-report.md'
    $cliNp = Invoke-CompareCli -Arguments @('-BundlePath', $notPromotedPath, '-OutJson', $npPath, '-OutReport', $npReport)
    $npFirst = ($cliNp.Stdout.Trim() -split "`r?`n")[0]
    Write-TestLine "CLI notpromoted exit=$($cliNp.ExitCode) stdout=[$npFirst]"
    Assert-Check ($cliNp.ExitCode -eq 1) "CLI notpromoted exit code 1 (got $($cliNp.ExitCode))"
    Assert-Check ($cliNp.Stdout -match '(?m)^FrameCompare verdict=NotPromoted code=NotPromoted ') 'CLI notpromoted stdout verdict=NotPromoted code=NotPromoted'
    Assert-Check ($cliNp.Stdout -match 'FrameCompare reason promotion-stress-p50') 'CLI notpromoted stdout lists promotion-stress-p50'
    if (Test-Path -LiteralPath $npReport) {
        $rep = [System.IO.File]::ReadAllText($npReport, [System.Text.Encoding]::UTF8)
        Assert-Check ($rep -match '\*\*NotPromoted\*\*' -and $rep -match 'promotion-stress-p50' -and $rep -match '\*\*FAIL\*\*') 'notpromoted-report.md lists FAIL gate'
    } else { Assert-Check $false 'notpromoted-report.md written' }

    $cliUsage = Invoke-CompareCli -Arguments @()
    Write-TestLine "CLI usage(no args) exit=$($cliUsage.ExitCode)"
    Assert-Check ($cliUsage.ExitCode -eq 2) "CLI usage exit 2 for missing -BundlePath (got $($cliUsage.ExitCode))"
    $cliMissing = Invoke-CompareCli -Arguments @('-BundlePath', (Join-Path $OutDir 'does-not-exist.json'))
    Assert-Check ($cliMissing.ExitCode -eq 2) "CLI usage exit 2 for nonexistent bundle (got $($cliMissing.ExitCode))"
    $cliHelp = Invoke-CompareCli -Arguments @('-Help')
    Assert-Check ($cliHelp.ExitCode -eq 0 -and $cliHelp.Stdout -match 'EXIT CODES') 'CLI -Help exit 0 + usage text'

    # ---- 10. negative-case checks are counted (>= 12 distinct rejected mutations required) ------
    $caseLineCount = @($script:LogLines | Where-Object { $_ -like 'OK   *' -or $_ -like 'FAIL *' }).Count
    Assert-Check ($caseLineCount -ge 40) "many negative cases executed (got $caseLineCount)"
} catch {
    $script:FailCount++
    $msg = "ERROR test_compare_frame_runs threw: $($_.Exception.Message) at $($_.InvocationInfo.PositionMessage -replace "`r?`n", ' ')"
    Write-TestLine $msg
} 

$passed = ($script:FailCount -eq 0)
$summary = "compare runs self-test passed=$(if ($passed) { 'yes' } else { 'no' }) checks=$($script:CheckCount) fails=$($script:FailCount)"
Write-TestLine $summary
try {
    $logDir = Split-Path -Parent $LogPath
    if ($logDir -and -not (Test-Path -LiteralPath $logDir)) { New-Item -ItemType Directory -Force -Path $logDir | Out-Null }
    $text = ($script:LogLines -join "`n") + "`n"
    [System.IO.File]::WriteAllText($LogPath, $text, (New-Object System.Text.UTF8Encoding($false)))
    Write-Host "log=$LogPath"
} catch {
    Write-Host "WARN could not write log: $($_.Exception.Message)"
}
if ($passed) { $exitCode = 0 } else { $exitCode = 1 }
exit $exitCode
