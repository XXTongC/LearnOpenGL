#Requires -Version 5.1
<#
.SYNOPSIS
compare_frame_runs.ps1 - M10 paired-acceptance comparator (T23 evidence check + promotion gates).

.DESCRIPTION
Reads a "frame-paired-acceptance/v1" bundle (JSON), validates the evidence (identity, round
coverage, order, hashes, effective execution mode, sampling/trace consistency, sample counts and
values, resources, overlap witnesses, screenshots, durability), computes the paired statistics,
applies the gates from docs/05-issues.md and prints Promoted / NotPromoted / Invalid.

This comparator only checks a recorded bundle. It never launches the engine, never recomputes
frame times and never inspects image contents. The M10 run that exercises this tool uses
synthetic bundles; synthetic data does NOT count as evidence for T23. T23 stays unverified until
real Release x64 / 1920x1080 / frozen A0-A-B-C captures exist.

EXIT CODES
  0  Promoted      all gates passed
  1  NotPromoted   bundle is valid evidence but at least one gate failed
     Invalid       bundle is not valid evidence (Code names the first rejection; Reasons lists all)
  2  usage error   (missing/unreadable bundle path, bad command line)

USAGE
  powershell -NoProfile -ExecutionPolicy Bypass -File tools\compare_frame_runs.ps1 `
      -BundlePath <bundle.json> [-OutJson <result.json>] [-OutReport <report.md>]
      [-AsJson] [-RequireFiles] [-Help]

  -OutJson     write the structured result (Verdict/Code/Reasons/Gates/Medians/Overlap/Duration/...)
  -OutReport   write the Chinese markdown report
  -AsJson      print the structured result JSON to stdout instead of the FrameCompare lines
  -RequireFiles  also require that every declared screenshot / durability evidence file exists on
               disk (default: files that exist are hashed and mtime-checked; missing files are
               tolerated so synthetic bundles without files can be validated)

SCHEMA "frame-paired-acceptance/v1" (summary; strict: unknown keys are rejected as SchemaError)
  schema, runId, identity, rounds, durability, [correctness]
  identity:
    platform { os, device, cpu, gpu, driver, dpi, resolution, refreshHz, vsync, vrr }
    commits  { spec, a0, a, b, c }                40-hex commit ids
    workloads [ "editor", "solar", "stress" ]
    sampling "wall" | "cpu" | "gpu"
    programs { A|B|C: { exeSha256, sceneSha256, shaderSha256, configSha256, inputSha256 } }
  rounds: 36 entries = 3 workloads x {pair "A-B", pair "B-C"} x round 1..6
    pair, workload, round, order [2 variant names], sampling, trace ("on"|"off"),
    startedAtUtc, endedAtUtc (UTC, ...Z), variants { A|B|C }
    order rule: odd rounds put the old/pair-first variant first, even rounds reverse it
      A-B: round 1 [A,B], round 2 [B,A], ... ;  B-C: round 1 [B,C], round 2 [C,B], ...
    variants.<V>:
      requested, effective ("single"|"threaded"; A/B must be single, C must be threaded,
        requested must equal effective)
      exeSha256, sceneSha256, shaderSha256, configSha256, inputSha256 (must equal identity.programs.<V>)
      warmupFrames=120, measuredFrames=600, lastFrameId=720 (= warmupFrames+measuredFrames)
      samplesMs[600] (>0 finite), callbackToSwapMs[600] (>0 finite), sampledToSwapMs[600]
        (>0 finite; per sample sampledToSwapMs <= callbackToSwapMs; sum(samplesMs) may not
        exceed the round duration startedAtUtc..endedAtUtc)
      gpuSourceFrames (>=600 when sampling=gpu), unfinishedGpuQueries=0, queueDepthAtEnd=0
      resources { slotsPeak (<=1 single / <=2 threaded), uploadPagesPeak (<=3),
                  bytesPeak, limitBytes (default 83886080; may not exceed 83886080) }
      overlap { witness, gtFrame, rtFrame, gtNonWaitMs, rtBusyMs, overlapMs, traceRef }
        required for the threaded variant C: witness=true, overlapMs>0, gtFrame=rtFrame+1,
        overlapMs <= min(gtNonWaitMs, rtBusyMs); traceRef is the independent trace evidence of
        the steady-state overlap (sampling=wall/gpu keeps trace=off in the round itself)
      slowestFrames [3 x { frameId, totalMs, waitMs, reason }] (top 3 slowest frames of the round)
      screenshots [>=1 x { path, sha256, capturedAtUtc, frameId }] with frameId=lastFrameId and
        capturedAtUtc inside [startedAtUtc, endedAtUtc]; when the file exists its sha256 and
        mtime (>= startedAtUtc) are also checked; relative paths resolve against the bundle dir
    sampling vs trace: sampling wall/gpu => trace "off"; sampling cpu => trace "on"
    every round's sampling must equal identity.sampling (no mixed sampling modes)
  durability: minutes (>=10), workload, variant ("C"), verdict ("pass"), startedAtUtc,
    endedAtUtc (ended-started >= 10 min), evidence { path, sha256 }
  correctness (optional): { passed: bool, evidence: string } - if present and passed=false the
    correctness gate fails (NotPromoted); if absent the report states it is external/not-provided.

STATISTICS (docs/05-issues.md, 3. 性能口径)
  percentile: nearest-rank, rank = ceil(p*N) (1-based), N = measuredFrames = 600
  per round and pair: change = 100*(new-old)/old percent; if the old baseline is 0 the metric
  switches to an absolute difference in ms; the 6 paired changes are reduced with the ordinary
  median (mean of the 3rd and 4th sorted values).
  sync gate (pair A->B, every workload): median P50 and median P95 regression <= +5 %
  promotion gate (pair B->C):
    - workload "stress": median P50 OR median P95 improves by >= 10 % AND that metric improves
      in >= 5 of 6 rounds (change < 0)
    - every workload: median P95 and median P99 regression <= +5 %
    - every workload: median of the 6 paired callbackToSwapMs P95 differences (new-old, ms) <= +2 ms
  validity already required: no growing queue, overlap witnesses, 10-minute durability pass.
  NotPromoted is emitted only for a valid bundle whose gates fail; invalid evidence is Invalid.

REJECTION CODES (first reason becomes Code; all reasons in Reasons)
  SchemaError, IdentityMissing, IdentityInvalid, HashMalformed, WorkloadSetMismatch, SamplingUnknown,
  RoundCountMismatch, PairUnknown, WorkloadUnknown, RoundNumberInvalid, RoundTimeInvalid, OrderInvalid,
  MissingPair, MissingWorkload, DuplicateRound, MissingRound, VariantMissing, ExecutionFieldInvalid,
  EffectiveMismatch, ExecutionPolicyViolation, ProgramHashMalformed, ExeHashMismatch,
  ProgramHashMismatch, WarmupFramesMismatch, MeasuredFramesMismatch, FrameArithmeticMismatch,
  SamplingTraceMismatch, SamplingMixed, SampleCountMismatch, CallbackSampleCountMismatch,
  SampledSampleCountMismatch, SampleInvalid, LatencyInconsistent, TimingInconsistent,
  GpuSourceInsufficient, UnfinishedGpuQueries, QueueDepthNotDrained, ResourceMissing,
  ResourceInvalid, ByteLimitInvalid, SlotsPeakExceeded, UploadPagesExceeded, BytesExceeded,
  SlowestFramesInvalid, ScreenshotMissing, ScreenshotMalformed, ScreenshotFrameMismatch,
  ScreenshotStale, ScreenshotLate, ScreenshotFileMtimeStale, ScreenshotHashMismatch,
  ScreenshotFileMissing, OverlapMissing, OverlapMalformed, OverlapNoWitness, OverlapNotPositive,
  OverlapFrameOrder, OverlapInconsistent, DurabilityShort, DurabilityFailed, DurabilityInvalid,
  DurabilityEvidenceMissing, DurabilityHashMismatch

GATE IDs (NotPromoted Reasons / Gates[].Id)
  sync-overhead-p50-<wl>, sync-overhead-p95-<wl>, promotion-stress-p50, promotion-stress-p95,
  regression-p95-<wl>, regression-p99-<wl>, latency-delta-<wl>, correctness-gate

NOTE: the file is saved as UTF-8 with BOM on purpose so Windows PowerShell 5.1 reads the Chinese
report strings correctly.
#>
[CmdletBinding()]
param(
    [string]$BundlePath = '',
    [string]$OutJson = '',
    [string]$OutReport = '',
    [switch]$AsJson,
    [switch]$RequireFiles,
    [switch]$Help
)

$ErrorActionPreference = 'Stop'
try { [Console]::OutputEncoding = New-Object System.Text.UTF8Encoding($false) } catch { }

$script:FrameCompareSchema = 'frame-paired-acceptance/v1'
$script:FrameCompareRoundsExpected = 36
$script:FrameCompareWarmupFrames = 120
$script:FrameCompareMeasuredFrames = 600
$script:FrameCompareLastFrameId = 720
$script:FrameCompareSampleCount = 600
$script:FrameCompareByteLimit = 83886080
$script:FrameCompareUploadPageLimit = 3
$script:FrameCompareDurabilityMinutes = 10
$script:FrameCompareWorkloads = @('editor', 'solar', 'stress')
$script:FrameComparePairs = @('A-B', 'B-C')
$script:FrameCompareVariantKeys = @(
    'requested', 'effective', 'exeSha256', 'sceneSha256', 'shaderSha256', 'configSha256', 'inputSha256',
    'warmupFrames', 'measuredFrames', 'lastFrameId', 'samplesMs', 'callbackToSwapMs', 'sampledToSwapMs',
    'gpuSourceFrames', 'unfinishedGpuQueries', 'queueDepthAtEnd', 'resources', 'overlap',
    'slowestFrames', 'screenshots'
)

# ---------------------------------------------------------------------------------------------
# small helpers
# ---------------------------------------------------------------------------------------------
function Add-FrameReason {
    param($Reasons, [string]$Code, [string]$Detail = '', [string]$Kind = 'invalid')
    $Reasons.Add([pscustomobject]@{ Code = $Code; Kind = $Kind; Detail = $Detail }) | Out-Null
}

function Test-FrameIsNumber {
    param($Value)
    return (($Value -is [int]) -or ($Value -is [long]) -or ($Value -is [double]) -or ($Value -is [decimal]) -or ($Value -is [single]) -or ($Value -is [int16]) -or ($Value -is [byte]) -or ($Value -is [uint32]) -or ($Value -is [uint64]))
}

function Test-FrameIsFiniteNumber {
    param($Value)
    if (-not (Test-FrameIsNumber $Value)) { return $false }
    $d = [double]$Value
    if ([double]::IsNaN($d) -or [double]::IsInfinity($d)) { return $false }
    return $true
}

function Test-FrameIsInteger {
    param($Value)
    return (($Value -is [int]) -or ($Value -is [long]) -or ($Value -is [int16]) -or ($Value -is [byte]) -or ($Value -is [uint32]) -or ($Value -is [uint64]))
}

function Test-FrameIsObject {
    param($Value)
    return ($null -ne $Value) -and ($Value -is [System.Management.Automation.PSCustomObject])
}

function Test-FrameKeys {
    param($Object, [string[]]$Allowed, [string]$Path, $Reasons)
    if (-not (Test-FrameIsObject $Object)) { return }
    foreach ($prop in $Object.PSObject.Properties) {
        if ($Allowed -notcontains $prop.Name) {
            Add-FrameReason $Reasons 'SchemaError' "$Path.unknownField=$($prop.Name)"
        }
    }
}

function ConvertTo-FrameUtc {
    param($Value)
    if ($Value -is [datetime]) {
        $d = [datetime]$Value
        if ($d.Kind -eq [System.DateTimeKind]::Utc) { return $d }
        return $d.ToUniversalTime()
    }
    if ($Value -isnot [string]) { return $null }
    $s = $Value.Trim()
    if ($s -notmatch '^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}(\.\d+)?Z$') { return $null }
    try {
        return [datetimeoffset]::Parse($s, [System.Globalization.CultureInfo]::InvariantCulture, [System.Globalization.DateTimeStyles]::AssumeUniversal -bor [System.Globalization.DateTimeStyles]::AdjustToUniversal).UtcDateTime
    } catch {
        return $null
    }
}

function Resolve-FrameEvidencePath {
    param([string]$BaseDir, [string]$Path)
    if ([System.IO.Path]::IsPathRooted($Path)) { return $Path }
    return (Join-Path $BaseDir $Path)
}

function Get-FrameFileSha256 {
    param([string]$Path)
    $sha = [System.Security.Cryptography.SHA256]::Create()
    try {
        $stream = [System.IO.File]::OpenRead($Path)
        try {
            $hash = $sha.ComputeHash($stream)
            return ([System.BitConverter]::ToString($hash)).Replace('-', '').ToLowerInvariant()
        } finally { $stream.Dispose() }
    } finally { $sha.Dispose() }
}

function Format-FrameNumber {
    param([double]$Value, [int]$Digits = 2, [switch]$Signed)
    $fmt = if ($Digits -le 0) { '0' } else { '0.' + ('0' * $Digits) }
    $s = [Math]::Round($Value, $Digits, [System.MidpointRounding]::AwayFromZero).ToString($fmt, [System.Globalization.CultureInfo]::InvariantCulture)
    if ($Signed -and $Value -gt 0) { $s = '+' + $s }
    return $s
}

function Format-FrameChangeList {
    param($Changes, [int]$Digits = 2)
    $parts = @()
    foreach ($c in $Changes) { $parts += (Format-FrameNumber -Value ([double]$c) -Digits $Digits -Signed) }
    return ($parts -join ', ')
}

function Get-FramePercentile {
    param([double[]]$Values, [double]$P)
    $n = $Values.Length
    $sorted = New-Object 'double[]' $n
    [Array]::Copy($Values, $sorted, $n)
    [Array]::Sort($sorted)
    $rank = [int][Math]::Ceiling($P * $n - 1e-9)
    if ($rank -lt 1) { $rank = 1 }
    if ($rank -gt $n) { $rank = $n }
    return [double]$sorted[$rank - 1]
}

function Get-FrameMedian {
    param([double[]]$Values)
    $n = $Values.Length
    $sorted = New-Object 'double[]' $n
    [Array]::Copy($Values, $sorted, $n)
    [Array]::Sort($sorted)
    if (($n % 2) -eq 1) { return [double]$sorted[[int](($n - 1) / 2)] }
    return ([double]$sorted[[int]($n / 2 - 1)] + [double]$sorted[[int]($n / 2)]) / 2.0
}

function New-FrameEmptyResult {
    return [pscustomobject]@{
        Verdict        = 'Invalid'
        Code           = 'SchemaError'
        RunId          = ''
        Schema         = $script:FrameCompareSchema
        GeneratedAtUtc = [DateTime]::UtcNow.ToString('yyyy-MM-ddTHH:mm:ssZ')
        RequireFiles   = $false
        Reasons        = @()
        Gates          = @()
        Medians        = @()
        Rounds         = [pscustomobject]@{ Count = 0; Expected = $script:FrameCompareRoundsExpected; Workloads = @(); Pairs = @() }
        Overlap        = [pscustomobject]@{ Count = 0; Witnesses = @() }
        Duration       = [pscustomobject]@{ TotalRoundMs = 0.0; RoundCount = 0; MinRoundMs = 0.0; MaxRoundMs = 0.0 }
        Resources      = [pscustomobject]@{ SlotsPeakSingle = 0; SlotsPeakThreaded = 0; UploadPagesPeak = 0; BytesPeak = 0; LimitBytes = $script:FrameCompareByteLimit }
        Durability     = [pscustomobject]@{ Minutes = 0; Verdict = ''; Workload = ''; Variant = '' }
        SlowestFrames  = @()
        Correctness    = 'not-provided'
        Limits         = [pscustomobject]@{
            RealT23Data = $false
            Note        = '比较器只核对样本包与门槛；本轮（M10）为合成样本，不能作为 T23 真实性能通过证据。'
        }
    }
}

function New-FrameMedianEntry {
    param([string]$Pair, [string]$Workload, [string]$Metric, [string]$OldVariant, [string]$NewVariant, [double[]]$OldValues, [double[]]$NewValues, [string]$ChangeMode, $Medians)
    $changes = New-Object System.Collections.Generic.List[double]
    if ($ChangeMode -eq 'difference') {
        $unit = 'ms'
        for ($i = 0; $i -lt $OldValues.Length; $i++) { $changes.Add([double]$NewValues[$i] - [double]$OldValues[$i]) }
    } else {
        $allOldZero = $true
        foreach ($x in $OldValues) { if ([Math]::Abs([double]$x) -gt 1e-12) { $allOldZero = $false; break } }
        if ($allOldZero) { $unit = 'ms' } else { $unit = '%' }
        for ($i = 0; $i -lt $OldValues.Length; $i++) {
            if ($allOldZero) { $changes.Add([double]$NewValues[$i] - [double]$OldValues[$i]) }
            else { $changes.Add(100.0 * ([double]$NewValues[$i] - [double]$OldValues[$i]) / [double]$OldValues[$i]) }
        }
    }
    $entry = [pscustomobject]@{
        Pair         = $Pair
        Workload     = $Workload
        Metric       = $Metric
        OldVariant   = $OldVariant
        NewVariant   = $NewVariant
        Unit         = $unit
        OldValues    = @($OldValues)
        NewValues    = @($NewValues)
        Changes      = @($changes.ToArray())
        OldMedian    = (Get-FrameMedian -Values $OldValues)
        NewMedian    = (Get-FrameMedian -Values $NewValues)
        MedianChange = (Get-FrameMedian -Values $changes.ToArray())
    }
    $Medians.Add($entry) | Out-Null
    return $entry
}

# ---------------------------------------------------------------------------------------------
# validation: identity
# ---------------------------------------------------------------------------------------------
function Test-FrameIdentity {
    param($Identity, $Reasons)
    $info = @{ Programs = @{}; Sampling = ''; Workloads = @() }
    if (-not (Test-FrameIsObject $Identity)) {
        Add-FrameReason $Reasons 'IdentityMissing' 'identity'
        return $info
    }
    Test-FrameKeys $Identity @('platform', 'commits', 'workloads', 'sampling', 'programs') 'identity' $Reasons

    $platform = $Identity.platform
    if (-not (Test-FrameIsObject $platform)) {
        Add-FrameReason $Reasons 'IdentityMissing' 'identity.platform'
    } else {
        Test-FrameKeys $platform @('os', 'device', 'cpu', 'gpu', 'driver', 'dpi', 'resolution', 'refreshHz', 'vsync', 'vrr') 'identity.platform' $Reasons
        foreach ($key in @('os', 'device', 'cpu', 'gpu', 'driver', 'resolution', 'vsync')) {
            $val = $platform.$key
            if ($null -eq $val) { Add-FrameReason $Reasons 'IdentityMissing' "identity.platform.$key" }
            elseif (($val -isnot [string]) -or ($val.Trim().Length -eq 0)) { Add-FrameReason $Reasons 'IdentityInvalid' "identity.platform.$key must be a non-empty string" }
        }
        if (($platform.resolution -is [string]) -and ($platform.resolution -notmatch '^[1-9][0-9]{1,4}x[1-9][0-9]{1,4}$')) {
            Add-FrameReason $Reasons 'IdentityInvalid' "identity.platform.resolution=$($platform.resolution) expected WxH"
        }
        foreach ($key in @('dpi', 'refreshHz')) {
            $val = $platform.$key
            if ($null -eq $val) { Add-FrameReason $Reasons 'IdentityMissing' "identity.platform.$key" }
            elseif (-not (Test-FrameIsFiniteNumber $val) -or ([double]$val -le 0)) { Add-FrameReason $Reasons 'IdentityInvalid' "identity.platform.$key must be > 0" }
        }
        if ($null -eq $platform.vrr) { Add-FrameReason $Reasons 'IdentityMissing' 'identity.platform.vrr' }
        elseif ($platform.vrr -isnot [bool]) { Add-FrameReason $Reasons 'IdentityInvalid' 'identity.platform.vrr must be a boolean' }
    }

    $commits = $Identity.commits
    if (-not (Test-FrameIsObject $commits)) {
        Add-FrameReason $Reasons 'IdentityMissing' 'identity.commits'
    } else {
        Test-FrameKeys $commits @('spec', 'a0', 'a', 'b', 'c') 'identity.commits' $Reasons
        foreach ($key in @('spec', 'a0', 'a', 'b', 'c')) {
            $val = $commits.$key
            if ($null -eq $val) { Add-FrameReason $Reasons 'IdentityMissing' "identity.commits.$key" }
            elseif (($val -isnot [string]) -or ($val -notmatch '^[0-9a-f]{40}$')) { Add-FrameReason $Reasons 'IdentityInvalid' "identity.commits.$key must be a 40-hex commit id" }
        }
    }

    $wls = $Identity.workloads
    if ($null -eq $wls -or ($wls -isnot [array])) {
        Add-FrameReason $Reasons 'IdentityMissing' 'identity.workloads'
    } else {
        $names = @()
        foreach ($w in $wls) { if ($w -is [string]) { $names += $w } }
        $missing = @()
        foreach ($req in $script:FrameCompareWorkloads) { if ($names -notcontains $req) { $missing += $req } }
        $extra = @()
        foreach ($n in $names) { if ($script:FrameCompareWorkloads -notcontains $n) { $extra += $n } }
        if (($missing.Count -gt 0) -or ($extra.Count -gt 0) -or ($names.Count -ne 3)) {
            Add-FrameReason $Reasons 'WorkloadSetMismatch' "identity.workloads=[$($names -join ',')] expected=editor,solar,stress"
        }
        $info.Workloads = $names
    }

    $sampling = $Identity.sampling
    if ($null -eq $sampling) {
        Add-FrameReason $Reasons 'IdentityMissing' 'identity.sampling'
    } elseif (($sampling -isnot [string]) -or ($sampling -notin @('wall', 'cpu', 'gpu'))) {
        Add-FrameReason $Reasons 'SamplingUnknown' "identity.sampling=$sampling"
    } else {
        $info.Sampling = $sampling
    }

    $programs = $Identity.programs
    if (-not (Test-FrameIsObject $programs)) {
        Add-FrameReason $Reasons 'IdentityMissing' 'identity.programs'
    } else {
        Test-FrameKeys $programs @('A', 'B', 'C') 'identity.programs' $Reasons
        foreach ($v in @('A', 'B', 'C')) {
            $prog = $programs.$v
            if (-not (Test-FrameIsObject $prog)) { Add-FrameReason $Reasons 'IdentityMissing' "identity.programs.$v"; continue }
            Test-FrameKeys $prog @('exeSha256', 'sceneSha256', 'shaderSha256', 'configSha256', 'inputSha256') "identity.programs.$v" $Reasons
            $hashes = @{}
            foreach ($key in @('exeSha256', 'sceneSha256', 'shaderSha256', 'configSha256', 'inputSha256')) {
                $val = $prog.$key
                if ($null -eq $val) { Add-FrameReason $Reasons 'IdentityMissing' "identity.programs.$v.$key" }
                elseif (($val -isnot [string]) -or ($val -notmatch '^[0-9a-f]{64}$')) { Add-FrameReason $Reasons 'HashMalformed' "identity.programs.$v.$key" }
                else { $hashes[$key] = $val }
            }
            $info.Programs[$v] = $hashes
        }
    }
    return $info
}

# ---------------------------------------------------------------------------------------------
# validation: sample array
# ---------------------------------------------------------------------------------------------
function Test-FrameSampleArray {
    param($Raw, [string]$Path, [string]$CountCode, $Reasons)
    if ($null -eq $Raw) { Add-FrameReason $Reasons $CountCode "$Path missing"; return $null }
    if ($Raw -isnot [array]) { Add-FrameReason $Reasons $CountCode "$Path must be an array"; return $null }
    if ($Raw.Length -ne $script:FrameCompareSampleCount) { Add-FrameReason $Reasons $CountCode "$Path count=$($Raw.Length) expected=$($script:FrameCompareSampleCount)"; return $null }
    # Hot loop: inline the numeric/NaN checks (no per-element function call).
    $bad = 0
    $firstBad = ''
    $idx = 0
    foreach ($x in $Raw) {
        if (($x -is [double]) -or ($x -is [int]) -or ($x -is [long]) -or ($x -is [decimal]) -or ($x -is [single])) {
            $d = [double]$x
            if ([double]::IsNaN($d) -or [double]::IsInfinity($d)) {
                $bad++
                if ($bad -eq 1) { $firstBad = "index=$idx value=$x (not a finite number)" }
            } elseif ($d -le 0.0) {
                $bad++
                if ($bad -eq 1) { $firstBad = "index=$idx value=$x (<= 0)" }
            }
        } else {
            $bad++
            if ($bad -eq 1) { $firstBad = "index=$idx value=$x (not a finite number)" }
        }
        $idx++
    }
    if ($bad -gt 0) { Add-FrameReason $Reasons 'SampleInvalid' "$Path $bad invalid sample(s), first $firstBad" }
    return ,$Raw
}

# ---------------------------------------------------------------------------------------------
# validation: one variant of one round
# ---------------------------------------------------------------------------------------------
function Test-FrameVariant {
    param(
        $Variant, [string]$Name, [string]$Pair, [string]$Workload, [int]$RoundNumber,
        $IdentityInfo, [datetime]$RoundStart, [datetime]$RoundEnd, [string]$RoundSampling,
        [string]$BaseDir, [bool]$RequireFiles, $Reasons, $Observed
    )
    $path = "rounds[$Pair/$Workload#$RoundNumber].$Name"
    if (-not (Test-FrameIsObject $Variant)) { Add-FrameReason $Reasons 'VariantMissing' $path; return }
    Test-FrameKeys $Variant $script:FrameCompareVariantKeys $path $Reasons

    # --- execution mode ---------------------------------------------------------------
    $requested = $Variant.requested
    $effective = $Variant.effective
    $execValid = $true
    if (($requested -isnot [string]) -or ($requested -notin @('single', 'threaded'))) { Add-FrameReason $Reasons 'ExecutionFieldInvalid' "$path.requested=$requested"; $execValid = $false }
    if (($effective -isnot [string]) -or ($effective -notin @('single', 'threaded'))) { Add-FrameReason $Reasons 'ExecutionFieldInvalid' "$path.effective=$effective"; $execValid = $false }
    $expectedEffective = if ($Name -eq 'C') { 'threaded' } else { 'single' }
    if ($execValid) {
        if ($requested -ne $effective) { Add-FrameReason $Reasons 'EffectiveMismatch' "$path requested=$requested effective=$effective" }
        if ($effective -ne $expectedEffective) { Add-FrameReason $Reasons 'ExecutionPolicyViolation' "$path variant=$Name effective=$effective expected=$expectedEffective" }
    }
    if (-not $execValid) { $effective = $expectedEffective }

    # --- program hashes ---------------------------------------------------------------
    $declared = $null
    if ($null -ne $IdentityInfo -and $IdentityInfo.Programs.ContainsKey($Name)) { $declared = $IdentityInfo.Programs[$Name] }
    foreach ($key in @('exeSha256', 'sceneSha256', 'shaderSha256', 'configSha256', 'inputSha256')) {
        $val = $Variant.$key
        if (($val -isnot [string]) -or ($val -notmatch '^[0-9a-f]{64}$')) { Add-FrameReason $Reasons 'ProgramHashMalformed' "$path.$key"; continue }
        if ($null -ne $declared -and $declared.ContainsKey($key)) {
            if ($val -ne $declared[$key]) {
                if ($key -eq 'exeSha256') { Add-FrameReason $Reasons 'ExeHashMismatch' "$path.exeSha256 != identity.programs.$Name.exeSha256" }
                else { Add-FrameReason $Reasons 'ProgramHashMismatch' "$path.$key != identity.programs.$Name.$key" }
            }
        }
    }

    # --- frame arithmetic ---------------------------------------------------------------
    $warm = $Variant.warmupFrames
    $meas = $Variant.measuredFrames
    if (-not (Test-FrameIsInteger $warm) -or ([int]$warm -ne $script:FrameCompareWarmupFrames)) { Add-FrameReason $Reasons 'WarmupFramesMismatch' "$path.warmupFrames=$warm expected=$($script:FrameCompareWarmupFrames)" }
    if (-not (Test-FrameIsInteger $meas) -or ([int]$meas -ne $script:FrameCompareMeasuredFrames)) { Add-FrameReason $Reasons 'MeasuredFramesMismatch' "$path.measuredFrames=$meas expected=$($script:FrameCompareMeasuredFrames)" }
    $last = $Variant.lastFrameId
    if (-not (Test-FrameIsInteger $last) -or ([int]$last -ne $script:FrameCompareLastFrameId)) { Add-FrameReason $Reasons 'FrameArithmeticMismatch' "$path.lastFrameId=$last expected=$($script:FrameCompareLastFrameId) (= warmupFrames+measuredFrames)" }

    # --- sampling mode (validated per round; used here for the gpu-source check) --------
    $sampling = $RoundSampling

    # --- sample arrays ------------------------------------------------------------------
    $samples = Test-FrameSampleArray -Raw $Variant.samplesMs -Path "$path.samplesMs" -CountCode 'SampleCountMismatch' -Reasons $Reasons
    $callbacks = Test-FrameSampleArray -Raw $Variant.callbackToSwapMs -Path "$path.callbackToSwapMs" -CountCode 'CallbackSampleCountMismatch' -Reasons $Reasons
    $sampled = Test-FrameSampleArray -Raw $Variant.sampledToSwapMs -Path "$path.sampledToSwapMs" -CountCode 'SampledSampleCountMismatch' -Reasons $Reasons

    if ($null -ne $callbacks -and $null -ne $sampled) {
        # Hot loop: both arrays already passed the numeric checks above; compare directly.
        for ($i = 0; $i -lt $script:FrameCompareSampleCount; $i++) {
            $cb = $callbacks[$i]; $st = $sampled[$i]
            if (($cb -is [double]) -and ($st -is [double])) {
                if (($st -gt ($cb + 1e-6)) -and -not [double]::IsNaN($cb) -and -not [double]::IsNaN($st)) {
                    Add-FrameReason $Reasons 'LatencyInconsistent' "$path.sampledToSwapMs[$i]=$st > callbackToSwapMs[$i]=$cb"
                    break
                }
            } else {
                $cbD = [double]$cb; $stD = [double]$st
                if ([double]::IsNaN($cbD) -or [double]::IsNaN($stD)) { continue }
                if ($stD -gt ($cbD + 1e-6)) {
                    Add-FrameReason $Reasons 'LatencyInconsistent' "$path.sampledToSwapMs[$i]=$st > callbackToSwapMs[$i]=$cb"
                    break
                }
            }
        }
    }

    $roundMs = ($RoundEnd - $RoundStart).TotalMilliseconds
    if ($null -ne $samples) {
        $sum = 0.0
        foreach ($x in $samples) {
            if (($x -is [double]) -or ($x -is [int]) -or ($x -is [long]) -or ($x -is [decimal]) -or ($x -is [single])) {
                $xd = [double]$x
                if (-not [double]::IsNaN($xd) -and -not [double]::IsInfinity($xd)) { $sum += $xd }
            }
        }
        if ($sum -gt ($roundMs + 1.0)) {
            Add-FrameReason $Reasons 'TimingInconsistent' "$path sum(samplesMs)=$([Math]::Round($sum, 1))ms exceeds round duration=$([Math]::Round($roundMs, 1))ms"
        }
    }

    # --- gpu / queue --------------------------------------------------------------------
    $gpuFrames = $Variant.gpuSourceFrames
    if (-not (Test-FrameIsInteger $gpuFrames) -or ([int]$gpuFrames -lt 0)) {
        Add-FrameReason $Reasons 'GpuSourceInsufficient' "$path.gpuSourceFrames=$gpuFrames"
    } elseif ($sampling -eq 'gpu' -and ([int]$gpuFrames -lt $script:FrameCompareMeasuredFrames)) {
        Add-FrameReason $Reasons 'GpuSourceInsufficient' "$path.gpuSourceFrames=$gpuFrames < measuredFrames=$($script:FrameCompareMeasuredFrames) with sampling=gpu"
    }
    $unfinished = $Variant.unfinishedGpuQueries
    if (-not (Test-FrameIsInteger $unfinished) -or ([int]$unfinished -ne 0)) { Add-FrameReason $Reasons 'UnfinishedGpuQueries' "$path.unfinishedGpuQueries=$unfinished" }
    $qd = $Variant.queueDepthAtEnd
    if (-not (Test-FrameIsInteger $qd) -or ([int]$qd -ne 0)) { Add-FrameReason $Reasons 'QueueDepthNotDrained' "$path.queueDepthAtEnd=$qd" }

    # --- resources ----------------------------------------------------------------------
    $res = $Variant.resources
    if (-not (Test-FrameIsObject $res)) {
        Add-FrameReason $Reasons 'ResourceMissing' "$path.resources"
    } else {
        Test-FrameKeys $res @('slotsPeak', 'uploadPagesPeak', 'bytesPeak', 'limitBytes') "$path.resources" $Reasons
        $slots = $res.slotsPeak
        $pages = $res.uploadPagesPeak
        $bytes = $res.bytesPeak
        $limit = $res.limitBytes
        $limitBytes = [long]$script:FrameCompareByteLimit
        if ($null -ne $limit) {
            if (-not (Test-FrameIsInteger $limit) -or ([long]$limit -le 0) -or ([long]$limit -gt [long]$script:FrameCompareByteLimit)) {
                Add-FrameReason $Reasons 'ByteLimitInvalid' "$path.resources.limitBytes=$limit (allowed 1..$($script:FrameCompareByteLimit))"
            } else { $limitBytes = [long]$limit }
        }
        $slotsOk = Test-FrameIsInteger $slots
        $pagesOk = Test-FrameIsInteger $pages
        $bytesOk = Test-FrameIsInteger $bytes
        if (-not $slotsOk -or ([int]$slots -lt 0)) { Add-FrameReason $Reasons 'ResourceInvalid' "$path.resources.slotsPeak=$slots"; $slotsOk = $false }
        if (-not $pagesOk -or ([int]$pages -lt 0)) { Add-FrameReason $Reasons 'ResourceInvalid' "$path.resources.uploadPagesPeak=$pages"; $pagesOk = $false }
        if (-not $bytesOk -or ([long]$bytes -lt 0)) { Add-FrameReason $Reasons 'ResourceInvalid' "$path.resources.bytesPeak=$bytes"; $bytesOk = $false }
        if ($slotsOk) {
            $slotLimit = if ($effective -eq 'threaded') { 2 } else { 1 }
            if ([int]$slots -gt $slotLimit) { Add-FrameReason $Reasons 'SlotsPeakExceeded' "$path.resources.slotsPeak=$slots limit=$slotLimit effective=$effective" }
            if ($effective -eq 'threaded') { if ([int]$slots -gt $Observed.SlotsThreaded) { $Observed.SlotsThreaded = [int]$slots } }
            else { if ([int]$slots -gt $Observed.SlotsSingle) { $Observed.SlotsSingle = [int]$slots } }
        }
        if ($pagesOk) {
            if ([int]$pages -gt $script:FrameCompareUploadPageLimit) { Add-FrameReason $Reasons 'UploadPagesExceeded' "$path.resources.uploadPagesPeak=$pages limit=$($script:FrameCompareUploadPageLimit)" }
            if ([int]$pages -gt $Observed.UploadPeak) { $Observed.UploadPeak = [int]$pages }
        }
        if ($bytesOk) {
            if ([long]$bytes -gt $limitBytes) {
                Add-FrameReason $Reasons 'BytesExceeded' "$path.resources.bytesPeak=$bytes > limitBytes=$limitBytes"
            } elseif ([long]$bytes -gt [long]$script:FrameCompareByteLimit) {
                Add-FrameReason $Reasons 'BytesExceeded' "$path.resources.bytesPeak=$bytes > budget=$($script:FrameCompareByteLimit)"
            }
            if ([long]$bytes -gt [long]$Observed.BytesPeak) { $Observed.BytesPeak = [long]$bytes }
        }
    }

    # --- slowest frames -----------------------------------------------------------------
    $slow = $Variant.slowestFrames
    if ($null -eq $slow -or ($slow -isnot [array]) -or ($slow.Length -ne 3)) {
        $cnt = if ($null -eq $slow) { 0 } elseif ($slow -is [array]) { $slow.Length } else { -1 }
        Add-FrameReason $Reasons 'SlowestFramesInvalid' "$path.slowestFrames count=$cnt expected=3"
    } else {
        $si = 0
        foreach ($sf in $slow) {
            $sp = "$path.slowestFrames[$si]"
            $si++
            if (-not (Test-FrameIsObject $sf)) { Add-FrameReason $Reasons 'SlowestFramesInvalid' "$sp must be an object"; continue }
            Test-FrameKeys $sf @('frameId', 'totalMs', 'waitMs', 'reason') $sp $Reasons
            $fid = $sf.frameId; $total = $sf.totalMs; $wait = $sf.waitMs; $reason = $sf.reason
            $ok = $true
            if (-not (Test-FrameIsInteger $fid) -or ([int]$fid -lt 1) -or ([int]$fid -gt $script:FrameCompareLastFrameId)) { Add-FrameReason $Reasons 'SlowestFramesInvalid' "$sp.frameId=$fid"; $ok = $false }
            if (-not (Test-FrameIsFiniteNumber $total) -or ([double]$total -le 0)) { Add-FrameReason $Reasons 'SlowestFramesInvalid' "$sp.totalMs=$total"; $ok = $false }
            if (-not (Test-FrameIsFiniteNumber $wait) -or ([double]$wait -lt 0) -or ((Test-FrameIsFiniteNumber $total) -and ([double]$wait -gt ([double]$total + 1e-9)))) { Add-FrameReason $Reasons 'SlowestFramesInvalid' "$sp.waitMs=$wait"; $ok = $false }
            if (($reason -isnot [string]) -or ($reason.Trim().Length -eq 0)) { Add-FrameReason $Reasons 'SlowestFramesInvalid' "$sp.reason"; $ok = $false }
            if ($ok) {
                $Observed.Slowest.Add([pscustomobject]@{ Workload = $Workload; Pair = $Pair; Round = $RoundNumber; Variant = $Name; FrameId = [int]$fid; TotalMs = [double]$total; WaitMs = [double]$wait; Reason = $reason }) | Out-Null
            }
        }
    }

    # --- screenshots --------------------------------------------------------------------
    $shots = $Variant.screenshots
    if ($null -eq $shots -or ($shots -isnot [array]) -or ($shots.Length -lt 1)) {
        Add-FrameReason $Reasons 'ScreenshotMissing' "$path.screenshots"
    } else {
        $hi = 0
        foreach ($shot in $shots) {
            $sp = "$path.screenshots[$hi]"
            $hi++
            if (-not (Test-FrameIsObject $shot)) { Add-FrameReason $Reasons 'ScreenshotMalformed' "$sp must be an object"; continue }
            Test-FrameKeys $shot @('path', 'sha256', 'capturedAtUtc', 'frameId') $sp $Reasons
            $p = $shot.path
            $sha = $shot.sha256
            $cap = ConvertTo-FrameUtc $shot.capturedAtUtc
            $fid = $shot.frameId
            $pOk = ($p -is [string]) -and ($p.Trim().Length -gt 0)
            $shaOk = ($sha -is [string]) -and ($sha -match '^[0-9a-f]{64}$')
            if (-not $pOk) { Add-FrameReason $Reasons 'ScreenshotMalformed' "$sp.path" }
            if (-not $shaOk) { Add-FrameReason $Reasons 'ScreenshotMalformed' "$sp.sha256" }
            if ($null -eq $cap) { Add-FrameReason $Reasons 'ScreenshotMalformed' "$sp.capturedAtUtc" }
            if (-not (Test-FrameIsInteger $fid)) { Add-FrameReason $Reasons 'ScreenshotMalformed' "$sp.frameId" }
            elseif ([int]$fid -ne $script:FrameCompareLastFrameId) { Add-FrameReason $Reasons 'ScreenshotFrameMismatch' "$sp.frameId=$fid expected=$($script:FrameCompareLastFrameId)" }
            if ($null -ne $cap) {
                if ($cap -lt $RoundStart) { Add-FrameReason $Reasons 'ScreenshotStale' "$sp.capturedAtUtc=$($shot.capturedAtUtc) is before round startedAtUtc=$($RoundStart.ToString('yyyy-MM-ddTHH:mm:ssZ'))" }
                elseif ($cap -gt $RoundEnd) { Add-FrameReason $Reasons 'ScreenshotLate' "$sp.capturedAtUtc=$($shot.capturedAtUtc) is after round endedAtUtc=$($RoundEnd.ToString('yyyy-MM-ddTHH:mm:ssZ'))" }
            }
            if ($pOk) {
                $full = Resolve-FrameEvidencePath -BaseDir $BaseDir -Path $p
                $exists = Test-Path -LiteralPath $full -PathType Leaf
                if ($exists) {
                    $fi = Get-Item -LiteralPath $full
                    if ($fi.LastWriteTimeUtc -lt $RoundStart) { Add-FrameReason $Reasons 'ScreenshotFileMtimeStale' "$sp file mtime=$($fi.LastWriteTimeUtc.ToString('yyyy-MM-ddTHH:mm:ssZ')) is before round startedAtUtc=$($RoundStart.ToString('yyyy-MM-ddTHH:mm:ssZ'))" }
                    if ($shaOk) {
                        $actual = Get-FrameFileSha256 -Path $full
                        if ($actual -ne $sha) { Add-FrameReason $Reasons 'ScreenshotHashMismatch' "$sp sha256 declared=$sha actual=$actual" }
                    }
                } elseif ($RequireFiles) {
                    Add-FrameReason $Reasons 'ScreenshotFileMissing' "$sp file not found: $full"
                }
            }
        }
    }

    # --- overlap witness -----------------------------------------------------------------
    $overlap = $Variant.overlap
    $needsOverlap = ($Name -eq 'C')
    if (-not (Test-FrameIsObject $overlap)) {
        if ($needsOverlap) { Add-FrameReason $Reasons 'OverlapMissing' "$path.overlap" }
    } else {
        Test-FrameKeys $overlap @('witness', 'gtFrame', 'rtFrame', 'gtNonWaitMs', 'rtBusyMs', 'overlapMs', 'traceRef') "$path.overlap" $Reasons
        $witness = $overlap.witness
        $gtF = $overlap.gtFrame
        $rtF = $overlap.rtFrame
        $gtNW = $overlap.gtNonWaitMs
        $rtB = $overlap.rtBusyMs
        $ov = $overlap.overlapMs
        $tref = $overlap.traceRef
        $wOk = ($witness -is [bool])
        $gtOk = Test-FrameIsInteger $gtF
        $rtOk = Test-FrameIsInteger $rtF
        $numOk = (Test-FrameIsFiniteNumber $gtNW) -and (Test-FrameIsFiniteNumber $rtB) -and (Test-FrameIsFiniteNumber $ov)
        $refOk = ($tref -is [string]) -and ($tref.Trim().Length -gt 0)
        if (-not ($wOk -and $gtOk -and $rtOk -and $numOk -and $refOk)) {
            if ($needsOverlap) { Add-FrameReason $Reasons 'OverlapMalformed' "$path.overlap has missing/invalid fields (witness/gtFrame/rtFrame/gtNonWaitMs/rtBusyMs/overlapMs/traceRef)" }
        } elseif ($needsOverlap) {
            if ($witness -ne $true) { Add-FrameReason $Reasons 'OverlapNoWitness' "$path.overlap.witness=$witness expected=true" }
            if (([double]$ov -le 0.0) -or ([double]$gtNW -le 0.0) -or ([double]$rtB -le 0.0)) { Add-FrameReason $Reasons 'OverlapNotPositive' "$path overlapMs=$ov gtNonWaitMs=$gtNW rtBusyMs=$rtB" }
            if ([int]$gtF -ne ([int]$rtF + 1)) { Add-FrameReason $Reasons 'OverlapFrameOrder' "$path gtFrame=$gtF rtFrame=$rtF expected gtFrame=rtFrame+1" }
            $capMs = [Math]::Min([double]$gtNW, [double]$rtB)
            if ([double]$ov -gt ($capMs + 1e-9)) { Add-FrameReason $Reasons 'OverlapInconsistent' "$path overlapMs=$ov > min(gtNonWaitMs=$gtNW, rtBusyMs=$rtB)=$capMs" }
            if ($witness -eq $true -and ([double]$ov -gt 0.0) -and ([int]$gtF -eq ([int]$rtF + 1))) {
                $Observed.Witnesses.Add([pscustomobject]@{ Workload = $Workload; Round = $RoundNumber; Pair = $Pair; GtFrame = [int]$gtF; RtFrame = [int]$rtF; GtNonWaitMs = [double]$gtNW; RtBusyMs = [double]$rtB; OverlapMs = [double]$ov; TraceRef = $tref }) | Out-Null
            }
        }
    }
}

# ---------------------------------------------------------------------------------------------
# gate statistics
# ---------------------------------------------------------------------------------------------
function Get-FrameGateStats {
    param($Bundle)
    $medians = New-Object System.Collections.Generic.List[object]
    $gates = New-Object System.Collections.Generic.List[object]
    $failures = New-Object System.Collections.Generic.List[object]
    $sync = @{}
    $promotion = @{}
    $callback = @{}
    $pct = @{ P50 = 0.50; P95 = 0.95; P99 = 0.99 }

    foreach ($pairDef in @(
        [pscustomobject]@{ Pair = 'A-B'; Old = 'A'; New = 'B' },
        [pscustomobject]@{ Pair = 'B-C'; Old = 'B'; New = 'C' }
    )) {
        foreach ($wl in $script:FrameCompareWorkloads) {
            $rounds = @($Bundle.rounds | Where-Object { $_.pair -eq $pairDef.Pair -and $_.workload -eq $wl } | Sort-Object { [int]$_.round })
            $oldList = @{ P50 = (New-Object System.Collections.Generic.List[double]); P95 = (New-Object System.Collections.Generic.List[double]); P99 = (New-Object System.Collections.Generic.List[double]); CallbackP95 = (New-Object System.Collections.Generic.List[double]) }
            $newList = @{ P50 = (New-Object System.Collections.Generic.List[double]); P95 = (New-Object System.Collections.Generic.List[double]); P99 = (New-Object System.Collections.Generic.List[double]); CallbackP95 = (New-Object System.Collections.Generic.List[double]) }
            foreach ($r in $rounds) {
                $oldVar = $r.variants.($pairDef.Old)
                $newVar = $r.variants.($pairDef.New)
                $oldSamples = [double[]]@($oldVar.samplesMs)
                $newSamples = [double[]]@($newVar.samplesMs)
                foreach ($metric in @('P50', 'P95', 'P99')) {
                    $oldList[$metric].Add((Get-FramePercentile -Values $oldSamples -P $pct[$metric])) | Out-Null
                    $newList[$metric].Add((Get-FramePercentile -Values $newSamples -P $pct[$metric])) | Out-Null
                }
                if ($pairDef.Pair -eq 'B-C') {
                    $oldCb = [double[]]@($oldVar.callbackToSwapMs)
                    $newCb = [double[]]@($newVar.callbackToSwapMs)
                    $oldList.CallbackP95.Add((Get-FramePercentile -Values $oldCb -P 0.95)) | Out-Null
                    $newList.CallbackP95.Add((Get-FramePercentile -Values $newCb -P 0.95)) | Out-Null
                }
            }
            foreach ($metric in @('P50', 'P95', 'P99')) {
                $entry = New-FrameMedianEntry -Pair $pairDef.Pair -Workload $wl -Metric $metric -OldVariant $pairDef.Old -NewVariant $pairDef.New -OldValues $oldList[$metric].ToArray() -NewValues $newList[$metric].ToArray() -ChangeMode 'percent' -Medians $medians
                if ($pairDef.Pair -eq 'A-B') { $sync["$wl|$metric"] = $entry } else { $promotion["$wl|$metric"] = $entry }
            }
            if ($pairDef.Pair -eq 'B-C') {
                $cbEntry = New-FrameMedianEntry -Pair 'B-C' -Workload $wl -Metric 'CallbackP95' -OldVariant 'B' -NewVariant 'C' -OldValues $oldList.CallbackP95.ToArray() -NewValues $newList.CallbackP95.ToArray() -ChangeMode 'difference' -Medians $medians
                $callback[$wl] = $cbEntry
            }
        }
    }

    $addGate = {
        param($Id, $Kind, $Passed, $Detail)
        $gate = [pscustomobject]@{ Id = $Id; Kind = $Kind; Passed = [bool]$Passed; Detail = $Detail }
        $gates.Add($gate) | Out-Null
        if (-not $Passed) { $failures.Add([pscustomobject]@{ Code = $Id; Kind = 'gate'; Detail = $Detail }) | Out-Null }
    }

    # sync overhead: B vs A, P50 and P95 <= +5%
    foreach ($wl in $script:FrameCompareWorkloads) {
        foreach ($metric in @('P50', 'P95')) {
            $e = $sync["$wl|$metric"]
            $passed = ([double]$e.MedianChange -le (5.0 + 1e-9))
            $id = "sync-overhead-$($metric.ToLower())-$wl"
            $detail = "B vs A $metric 中位变化=$(Format-FrameNumber $e.MedianChange 2 -Signed)%（上限 +5.00%）；6 轮=[$(Format-FrameChangeList $e.Changes 2)]"
            & $addGate $id 'sync-overhead' $passed $detail
        }
    }

    # promotion: stress P50 or P95 improves >= 10% with >= 5/6 rounds improving
    foreach ($metric in @('P50', 'P95')) {
        $e = $promotion["stress|$metric"]
        $dir = 0
        foreach ($c in $e.Changes) { if ([double]$c -lt 0.0) { $dir++ } }
        $passed = ([double]$e.MedianChange -le (-10.0 + 1e-9)) -and ($dir -ge 5)
        $id = "promotion-stress-$($metric.ToLower())"
        $detail = "stress C vs B $metric 中位变化=$(Format-FrameNumber $e.MedianChange 2 -Signed)%（要求 ≤-10.00% 且 ≥5/6 轮改善；改善轮数=$dir/6）；6 轮=[$(Format-FrameChangeList $e.Changes 2)]"
        & $addGate $id 'promotion' $passed $detail
    }

    # regression: every workload, P95 and P99 <= +5%
    foreach ($wl in $script:FrameCompareWorkloads) {
        foreach ($metric in @('P95', 'P99')) {
            $e = $promotion["$wl|$metric"]
            $passed = ([double]$e.MedianChange -le (5.0 + 1e-9))
            $id = "regression-$($metric.ToLower())-$wl"
            $detail = "$wl C vs B $metric 中位变化=$(Format-FrameNumber $e.MedianChange 2 -Signed)%（上限 +5.00%）；6 轮=[$(Format-FrameChangeList $e.Changes 2)]"
            & $addGate $id 'regression' $passed $detail
        }
    }

    # latency: callback -> first swap P95 paired increment <= +2 ms (median of 6 paired differences)
    foreach ($wl in $script:FrameCompareWorkloads) {
        $e = $callback[$wl]
        $passed = ([double]$e.MedianChange -le (2.0 + 1e-9))
        $id = "latency-delta-$wl"
        $detail = "$wl callback→swap P95 逐对差值中位=$(Format-FrameNumber $e.MedianChange 3 -Signed) ms（上限 +2.000 ms）；6 轮=[$(Format-FrameChangeList $e.Changes 3)] ms"
        & $addGate $id 'latency' $passed $detail
    }

    return @{ Medians = $medians.ToArray(); Gates = $gates.ToArray(); Failures = $failures.ToArray() }
}

# ---------------------------------------------------------------------------------------------
# main validation + result
# ---------------------------------------------------------------------------------------------
function Invoke-FrameCompare {
    param(
        $Bundle,
        [string]$BaseDir = '.',
        [switch]$RequireFiles
    )
    $reasons = New-Object System.Collections.Generic.List[object]
    $result = New-FrameEmptyResult
    $result.RequireFiles = [bool]$RequireFiles
    $result.RunId = ''
    if ($null -eq $Bundle -or $Bundle -isnot [array]) {
        if (-not (Test-FrameIsObject $Bundle)) {
            Add-FrameReason $reasons 'SchemaError' 'bundle root must be a JSON object'
            $result.Reasons = $reasons.ToArray()
            $result.Code = $reasons[0].Code
            $result.Verdict = 'Invalid'
            return $result
        }
    }

    $runId = $Bundle.runId
    if ($runId -is [string] -and $runId -match '^[A-Za-z0-9._-]{1,128}$') { $result.RunId = $runId }
    else { Add-FrameReason $reasons 'SchemaError' 'runId must match ^[A-Za-z0-9._-]{1,128}$' }
    if ($Bundle.schema -ne $script:FrameCompareSchema) { Add-FrameReason $reasons 'SchemaError' "schema=$($Bundle.schema) expected=$($script:FrameCompareSchema)" }
    Test-FrameKeys $Bundle @('schema', 'runId', 'identity', 'rounds', 'durability', 'correctness') '' $reasons

    $identityInfo = Test-FrameIdentity -Identity $Bundle.identity -Reasons $reasons

    $observed = @{
        Witnesses    = (New-Object System.Collections.Generic.List[object])
        Slowest      = (New-Object System.Collections.Generic.List[object])
        RoundMs      = (New-Object System.Collections.Generic.List[double])
        SlotsSingle  = 0
        SlotsThreaded = 0
        UploadPeak   = 0
        BytesPeak    = [long]0
    }

    $roundsRaw = $Bundle.rounds
    $roundsList = @()
    if ($null -eq $roundsRaw -or ($roundsRaw -isnot [array])) {
        Add-FrameReason $reasons 'SchemaError' 'rounds must be an array'
    } else { $roundsList = @($roundsRaw) }
    if ($roundsList.Count -ne $script:FrameCompareRoundsExpected) { Add-FrameReason $reasons 'RoundCountMismatch' "rounds=$($roundsList.Count) expected=$($script:FrameCompareRoundsExpected)" }

    $seenKeys = New-Object 'System.Collections.Generic.HashSet[string]' ([System.StringComparer]::Ordinal)
    $dupList = New-Object System.Collections.Generic.List[string]
    $seenRounds = @{}
    $pairSeen = New-Object 'System.Collections.Generic.HashSet[string]' ([System.StringComparer]::Ordinal)
    $wlSeen = New-Object 'System.Collections.Generic.HashSet[string]' ([System.StringComparer]::Ordinal)
    $roundInfos = New-Object System.Collections.Generic.List[object]
    $idx = 0
    foreach ($round in $roundsList) {
        $rp = "rounds[$idx]"
        $idx++
        if (-not (Test-FrameIsObject $round)) { Add-FrameReason $reasons 'SchemaError' "$rp must be an object"; continue }
        Test-FrameKeys $round @('pair', 'workload', 'round', 'order', 'sampling', 'trace', 'startedAtUtc', 'endedAtUtc', 'variants') $rp $reasons
        $pair = $round.pair
        $wl = $round.workload
        $rn = $round.round
        $pairOk = ($pair -is [string]) -and ($pair -in @('A-B', 'B-C'))
        if (-not $pairOk) { Add-FrameReason $reasons 'PairUnknown' "$rp.pair=$pair" }
        $wlOk = ($wl -is [string]) -and ($wl -in $script:FrameCompareWorkloads)
        if (-not $wlOk) { Add-FrameReason $reasons 'WorkloadUnknown' "$rp.workload=$wl" }
        $rnOk = (Test-FrameIsInteger $rn) -and ([int]$rn -ge 1) -and ([int]$rn -le 6)
        if (-not $rnOk) { Add-FrameReason $reasons 'RoundNumberInvalid' "$rp.round=$rn expected 1..6" }

        $start = ConvertTo-FrameUtc $round.startedAtUtc
        $end = ConvertTo-FrameUtc $round.endedAtUtc
        $timeOk = $true
        if ($null -eq $start -or $null -eq $end) {
            Add-FrameReason $reasons 'RoundTimeInvalid' "$rp startedAtUtc/endedAtUtc must be UTC timestamps like 2026-12-20T00:00:00Z"
            $timeOk = $false
        } elseif ($end -le $start) {
            Add-FrameReason $reasons 'RoundTimeInvalid' "$rp endedAtUtc=$($round.endedAtUtc) <= startedAtUtc=$($round.startedAtUtc)"
            $timeOk = $false
        }

        $roundSampling = $round.sampling
        $roundTrace = $round.trace
        $sampValid = ($roundSampling -is [string]) -and ($roundSampling -in @('wall', 'cpu', 'gpu'))
        if (-not $sampValid) { Add-FrameReason $reasons 'SamplingUnknown' "$rp.sampling=$roundSampling (expected wall|cpu|gpu)" }
        if (($roundTrace -isnot [string]) -or ($roundTrace -notin @('on', 'off'))) {
            Add-FrameReason $reasons 'SamplingTraceMismatch' "$rp.trace=$roundTrace (expected on|off)"
        } elseif ($sampValid) {
            if ((($roundSampling -in @('wall', 'gpu')) -and ($roundTrace -ne 'off')) -or (($roundSampling -eq 'cpu') -and ($roundTrace -ne 'on'))) {
                Add-FrameReason $reasons 'SamplingTraceMismatch' "$rp sampling=$roundSampling trace=$roundTrace (wall/gpu require trace=off, cpu requires trace=on)"
            }
        }
        if ($sampValid -and ($identityInfo.Sampling -ne '') -and ($roundSampling -ne $identityInfo.Sampling)) {
            Add-FrameReason $reasons 'SamplingMixed' "$rp sampling=$roundSampling != identity.sampling=$($identityInfo.Sampling)"
        }

        if ($pairOk -and $rnOk) {
            $expectedOrder = if ($pair -eq 'A-B') { if (([int]$rn % 2) -eq 1) { @('A', 'B') } else { @('B', 'A') } } else { if (([int]$rn % 2) -eq 1) { @('B', 'C') } else { @('C', 'B') } }
            $orderArr = $round.order
            $orderOk = ($orderArr -is [array]) -and ($orderArr.Length -eq 2) -and ($orderArr[0] -is [string]) -and ($orderArr[1] -is [string]) -and ($orderArr[0] -ceq $expectedOrder[0]) -and ($orderArr[1] -ceq $expectedOrder[1])
            if (-not $orderOk) {
                $actualOrder = if ($orderArr -is [array]) { ($orderArr -join ',') } else { [string]$orderArr }
                Add-FrameReason $reasons 'OrderInvalid' "$rp.order=$actualOrder expected=$($expectedOrder -join ',') (odd round: pair-first variant first, even round: reversed)"
            }
        }
        if ($pairOk -and $wlOk -and $rnOk) {
            $null = $pairSeen.Add($pair)
            $null = $wlSeen.Add($wl)
            $key = "$pair|$wl|$rn"
            if (-not $seenKeys.Add($key)) { $dupList.Add($key) }
            $groupKey = "$pair|$wl"
            if (-not $seenRounds.ContainsKey($groupKey)) { $seenRounds[$groupKey] = New-Object 'System.Collections.Generic.HashSet[int]' }
            $null = $seenRounds[$groupKey].Add([int]$rn)
        }
        if ($pairOk -and $wlOk -and $rnOk -and $timeOk) {
            $expectedVariants = if ($pair -eq 'A-B') { @('A', 'B') } else { @('B', 'C') }
            $roundInfos.Add([pscustomobject]@{ Pair = $pair; Workload = $wl; Round = [int]$rn; Start = $start; End = $end; Object = $round; Index = $idx - 1; ExpectedVariants = $expectedVariants }) | Out-Null
        }
    }

    # coverage first (so a missing workload reports MissingWorkload before the duplicate side-effects)
    foreach ($pair in $script:FrameComparePairs) { if (-not $pairSeen.Contains($pair)) { Add-FrameReason $reasons 'MissingPair' "pair=$pair" } }
    foreach ($wl in $script:FrameCompareWorkloads) { if (-not $wlSeen.Contains($wl)) { Add-FrameReason $reasons 'MissingWorkload' "workload=$wl" } }
    foreach ($d in $dupList) { Add-FrameReason $reasons 'DuplicateRound' $d }
    foreach ($pair in $script:FrameComparePairs) {
        if (-not $pairSeen.Contains($pair)) { continue }
        foreach ($wl in $script:FrameCompareWorkloads) {
            if (-not $wlSeen.Contains($wl)) { continue }
            $groupKey = "$pair|$wl"
            $missing = @()
            for ($n = 1; $n -le 6; $n++) {
                if (-not $seenRounds.ContainsKey($groupKey) -or -not $seenRounds[$groupKey].Contains($n)) { $missing += $n }
            }
            if ($missing.Count -gt 0) { Add-FrameReason $reasons 'MissingRound' "$groupKey missing round(s): $($missing -join ',')" }
        }
    }

    # variants
    foreach ($ri in $roundInfos) {
        $round = $ri.Object
        $rp = "rounds[$($ri.Pair)/$($ri.Workload)#$($ri.Round)]"
        $roundMs = ($ri.End - $ri.Start).TotalMilliseconds
        $observed.RoundMs.Add($roundMs) | Out-Null
        $variants = $round.variants
        if (-not (Test-FrameIsObject $variants)) {
            Add-FrameReason $reasons 'VariantMissing' "$rp.variants"
            continue
        }
        Test-FrameKeys $variants $ri.ExpectedVariants "$rp.variants" $reasons
        foreach ($v in $ri.ExpectedVariants) {
            $variant = $variants.$v
            if ($null -eq $variant) { Add-FrameReason $reasons 'VariantMissing' "$rp.variants.$v"; continue }
            Test-FrameVariant -Variant $variant -Name $v -Pair $ri.Pair -Workload $ri.Workload -RoundNumber $ri.Round -IdentityInfo $identityInfo -RoundStart $ri.Start -RoundEnd $ri.End -RoundSampling ([string]$round.sampling) -BaseDir $BaseDir -RequireFiles $RequireFiles -Reasons $reasons -Observed $observed
        }
    }

    # durability
    $dur = $Bundle.durability
    $durOut = [pscustomobject]@{ Minutes = 0; Verdict = ''; Workload = ''; Variant = '' }
    if (-not (Test-FrameIsObject $dur)) {
        Add-FrameReason $reasons 'DurabilityMissing' 'durability'
    } else {
        Test-FrameKeys $dur @('minutes', 'workload', 'variant', 'verdict', 'startedAtUtc', 'endedAtUtc', 'evidence') 'durability' $reasons
        $minutes = $dur.minutes
        $dStart = ConvertTo-FrameUtc $dur.startedAtUtc
        $dEnd = ConvertTo-FrameUtc $dur.endedAtUtc
        if (-not (Test-FrameIsFiniteNumber $minutes) -or ([double]$minutes -lt $script:FrameCompareDurabilityMinutes)) { Add-FrameReason $reasons 'DurabilityShort' "durability.minutes=$minutes expected >= $($script:FrameCompareDurabilityMinutes)" }
        if ($null -eq $dStart -or $null -eq $dEnd -or $dEnd -le $dStart) {
            Add-FrameReason $reasons 'DurabilityShort' 'durability.startedAtUtc/endedAtUtc missing or invalid; cannot prove >= 10 minutes'
        } else {
            $span = ($dEnd - $dStart).TotalMinutes
            if ($span -lt ($script:FrameCompareDurabilityMinutes - 1e-9)) { Add-FrameReason $reasons 'DurabilityShort' "durability span=$([Math]::Round($span, 2)) min < $($script:FrameCompareDurabilityMinutes) min" }
        }
        if (($dur.variant -isnot [string]) -or ($dur.variant -ne 'C')) { Add-FrameReason $reasons 'DurabilityInvalid' "durability.variant=$($dur.variant) expected=C (threaded candidate)" }
        if (($dur.workload -isnot [string]) -or ($dur.workload -notin $script:FrameCompareWorkloads)) { Add-FrameReason $reasons 'DurabilityInvalid' "durability.workload=$($dur.workload)" }
        if (($dur.verdict -isnot [string]) -or ($dur.verdict -ne 'pass')) { Add-FrameReason $reasons 'DurabilityFailed' "durability.verdict=$($dur.verdict) expected=pass" }
        $ev = $dur.evidence
        if (-not (Test-FrameIsObject $ev)) {
            Add-FrameReason $reasons 'DurabilityEvidenceMissing' 'durability.evidence'
        } else {
            Test-FrameKeys $ev @('path', 'sha256') 'durability.evidence' $reasons
            $evp = $ev.path; $evs = $ev.sha256
            $evpOk = ($evp -is [string]) -and ($evp.Trim().Length -gt 0)
            $evsOk = ($evs -is [string]) -and ($evs -match '^[0-9a-f]{64}$')
            if (-not $evpOk -or -not $evsOk) { Add-FrameReason $reasons 'DurabilityEvidenceMissing' 'durability.evidence.path/sha256 missing or malformed' }
            elseif ($evpOk) {
                $evFull = Resolve-FrameEvidencePath -BaseDir $BaseDir -Path $evp
                if (Test-Path -LiteralPath $evFull -PathType Leaf) {
                    $actual = Get-FrameFileSha256 -Path $evFull
                    if ($actual -ne $evs) { Add-FrameReason $reasons 'DurabilityHashMismatch' "durability.evidence sha256 declared=$evs actual=$actual" }
                } elseif ($RequireFiles) {
                    Add-FrameReason $reasons 'DurabilityEvidenceMissing' "durability.evidence file not found: $evFull"
                }
            }
        }
        $durOut = [pscustomobject]@{
            Minutes    = if (Test-FrameIsFiniteNumber $minutes) { [double]$minutes } else { 0 }
            Verdict    = if ($dur.verdict -is [string]) { $dur.verdict } else { '' }
            Workload   = if ($dur.workload -is [string]) { $dur.workload } else { '' }
            Variant    = if ($dur.variant -is [string]) { $dur.variant } else { '' }
            StartedAtUtc = if ($null -ne $dStart) { $dStart.ToString('yyyy-MM-ddTHH:mm:ssZ') } else { '' }
            EndedAtUtc   = if ($null -ne $dEnd) { $dEnd.ToString('yyyy-MM-ddTHH:mm:ssZ') } else { '' }
        }
    }

    # optional correctness declaration
    $correctnessPassed = $null
    if ($null -ne $Bundle.PSObject.Properties['correctness']) {
        $corr = $Bundle.correctness
        if (-not (Test-FrameIsObject $corr)) { Add-FrameReason $reasons 'SchemaError' 'correctness must be an object' }
        else {
            Test-FrameKeys $corr @('passed', 'evidence') 'correctness' $reasons
            if ($corr.passed -isnot [bool]) { Add-FrameReason $reasons 'SchemaError' 'correctness.passed must be a boolean' }
            else { $correctnessPassed = [bool]$corr.passed }
            if (($null -ne $corr.evidence) -and ($corr.evidence -isnot [string])) { Add-FrameReason $reasons 'SchemaError' 'correctness.evidence must be a string' }
        }
    }

    # --- common observed summary ---------------------------------------------------------
    $roundDurations = @($observed.RoundMs.ToArray())
    $durTotal = 0.0; $durMin = 0.0; $durMax = 0.0
    if ($roundDurations.Length -gt 0) {
        $durMin = [double]$roundDurations[0]; $durMax = [double]$roundDurations[0]
        foreach ($d in $roundDurations) { $durTotal += [double]$d; if ([double]$d -lt $durMin) { $durMin = [double]$d }; if ([double]$d -gt $durMax) { $durMax = [double]$d } }
    }
    $result.Rounds = [pscustomobject]@{
        Count     = $roundsList.Count
        Expected  = $script:FrameCompareRoundsExpected
        Workloads = @($script:FrameCompareWorkloads | Where-Object { $wlSeen.Contains($_) })
        Pairs     = @($script:FrameComparePairs | Where-Object { $pairSeen.Contains($_) })
    }
    $result.Duration = [pscustomobject]@{ TotalRoundMs = [Math]::Round($durTotal, 1); RoundCount = $roundDurations.Length; MinRoundMs = [Math]::Round($durMin, 1); MaxRoundMs = [Math]::Round($durMax, 1) }
    $result.Overlap = [pscustomobject]@{ Count = $observed.Witnesses.Count; Witnesses = @($observed.Witnesses.ToArray()) }
    $result.Resources = [pscustomobject]@{ SlotsPeakSingle = $observed.SlotsSingle; SlotsPeakThreaded = $observed.SlotsThreaded; UploadPagesPeak = $observed.UploadPeak; BytesPeak = [long]$observed.BytesPeak; LimitBytes = [long]$script:FrameCompareByteLimit }
    $result.Durability = $durOut
    $slowTop = @($observed.Slowest.ToArray() | Sort-Object { [double]$_.TotalMs } -Descending | Select-Object -First 3)
    $result.SlowestFrames = @($slowTop)

    if ($reasons.Count -gt 0) {
        $result.Verdict = 'Invalid'
        $result.Reasons = $reasons.ToArray()
        $result.Code = $reasons[0].Code
        return $result
    }

    # --- valid: statistics + gates --------------------------------------------------------
    $stats = Get-FrameGateStats -Bundle $Bundle
    $medians = $stats.Medians
    $gates = New-Object System.Collections.Generic.List[object]
    $failures = New-Object System.Collections.Generic.List[object]
    foreach ($g in $stats.Gates) { $gates.Add($g) | Out-Null }
    foreach ($f in $stats.Failures) { $failures.Add($f) | Out-Null }

    if ($null -ne $correctnessPassed) {
        $detail = if ($correctnessPassed) { '样本包声明正确性门（T01–T22 与 T24 必需自动项）通过；证据详见 correctness.evidence' } else { '样本包声明正确性门未通过（correctness.passed=false）' }
        $gate = [pscustomobject]@{ Id = 'correctness-gate'; Kind = 'correctness'; Passed = $correctnessPassed; Detail = $detail }
        $gates.Add($gate) | Out-Null
        if (-not $correctnessPassed) { $failures.Add([pscustomobject]@{ Code = 'correctness-gate'; Kind = 'gate'; Detail = $detail }) | Out-Null }
        $result.Correctness = if ($correctnessPassed) { 'passed' } else { 'failed' }
    }

    $result.Medians = @($medians)
    $result.Gates = @($gates.ToArray())
    if ($failures.Count -eq 0) {
        $result.Verdict = 'Promoted'
        $result.Code = 'Promoted'
        $result.Reasons = @()
    } else {
        $result.Verdict = 'NotPromoted'
        $result.Code = 'NotPromoted'
        $result.Reasons = @($failures.ToArray())
    }
    return $result
}

# ---------------------------------------------------------------------------------------------
# report (Chinese markdown)
# ---------------------------------------------------------------------------------------------
function Get-FrameCompareReport {
    param($Result)
    $sb = New-Object System.Text.StringBuilder
    $add = { param([string]$line) [void]$sb.AppendLine($line) }
    & $add '# 帧配对验收比较报告（frame-paired-acceptance/v1）'
    & $add ''
    & $add "- 样本 runId：``$($Result.RunId)``"
    & $add "- 生成时间（UTC）：$($Result.GeneratedAtUtc)"
    & $add "- 结论：**$($Result.Verdict)**（code=``$($Result.Code)``）"
    if ($Result.Verdict -eq 'Promoted') { & $add '- 说明：证据合法，且同步开销门、晋级门全部通过。' }
    elseif ($Result.Verdict -eq 'NotPromoted') { & $add '- 说明：证据合法，但至少一项门槛未通过；不得据此晋级。' }
    else { & $add '- 说明：样本证据不合法，结论无效；不得据此晋级，也不得引用为 T23 证据。' }
    & $add ''
    & $add '> 限制：本报告由 `tools/compare_frame_runs.ps1` 只读核对样本包生成；未重新执行引擎、未校验截图内容、未解析 trace 文件内容。'
    & $add '> 本轮（M10）生产路径仍默认 single，T23 的真实性能数据未采集；合成样本只用于验证比较器与负样本拒绝能力，**不能作为 T23 通过证据**。T23 仍需真实 Release x64 / 1920×1080 / 冻结 A0-A-B-C 的采集结果。'
    & $add ''

    if ($Result.Verdict -eq 'Invalid') {
        & $add '## 拒绝原因（Invalid）'
        & $add ''
        & $add '| # | Code | 详情 |'
        & $add '|---|------|------|'
        $ni = 0
        foreach ($r in $Result.Reasons) {
            $ni++
            $det = ([string]$r.Detail).Replace('|', '\|').Replace("`r", ' ').Replace("`n", ' ')
            & $add "| $ni | $($r.Code) | $det |"
        }
        & $add ''
    } else {
        & $add '## 门槛结论'
        & $add ''
        & $add '| 门槛 ID | 类别 | 结果 | 说明 |'
        & $add '|---------|------|------|------|'
        foreach ($g in $Result.Gates) {
            $resTxt = if ($g.Passed) { 'pass' } else { '**FAIL**' }
            $det = ([string]$g.Detail).Replace('|', '\|').Replace("`r", ' ').Replace("`n", ' ')
            & $add "| $($g.Id) | $($g.Kind) | $resTxt | $det |"
        }
        & $add ''

        & $add '## 配对表（6 轮差 + 中位）'
        & $add ''
        & $add '变化 = 100×(new−old)/old（%；old=0 时改用绝对差 ms）。6 轮差的中位取排序后第 3、4 值均值。'
        & $add ''
        & $add '| 配对 | 负载 | 指标 | R1 | R2 | R3 | R4 | R5 | R6 | 中位 | 单位 | 门槛 |'
        & $add '|------|------|------|----|----|----|----|----|----|------|------|------|'
        foreach ($m in $Result.Medians) {
            $ch = @($m.Changes)
            $cells = @()
            foreach ($c in $ch) { $cells += (Format-FrameNumber ([double]$c) 2 -Signed) }
            while ($cells.Count -lt 6) { $cells += '' }
            $gateTxt = '信息'
            if ($m.Pair -eq 'A-B' -and $m.Metric -in @('P50', 'P95')) { $gateTxt = 'sync ≤+5%' }
            elseif ($m.Pair -eq 'A-B' -and $m.Metric -eq 'P99') { $gateTxt = '信息' }
            elseif ($m.Pair -eq 'B-C' -and $m.Metric -eq 'P50' -and $m.Workload -eq 'stress') { $gateTxt = 'stress ≥10% 且 ≥5/6 轮改善' }
            elseif ($m.Pair -eq 'B-C' -and $m.Metric -eq 'P95' -and $m.Workload -eq 'stress') { $gateTxt = 'stress ≥10% 且 ≥5/6 轮改善；regression ≤+5%' }
            elseif ($m.Pair -eq 'B-C' -and $m.Metric -in @('P95', 'P99')) { $gateTxt = 'regression ≤+5%' }
            elseif ($m.Pair -eq 'B-C' -and $m.Metric -eq 'CallbackP95') { $gateTxt = '差值中位 ≤+2ms' }
            & $add "| $($m.Pair) | $($m.Workload) | $($m.Metric) | $($cells -join ' | ') | $(Format-FrameNumber ([double]$m.MedianChange) 2 -Signed) | $($m.Unit) | $gateTxt |"
        }
        & $add ''

        & $add '## 绝对中位值（原始单位：samplesMs 为 ms，CallbackP95 为 ms）'
        & $add ''
        & $add '| 配对 | 负载 | 指标 | Old 中位 | New 中位 | 变化中位 | 单位 |'
        & $add '|------|------|------|---------|---------|----------|------|'
        foreach ($m in $Result.Medians) {
            & $add "| $($m.Pair) | $($m.Workload) | $($m.Metric) | $(Format-FrameNumber ([double]$m.OldMedian) 3) | $(Format-FrameNumber ([double]$m.NewMedian) 3) | $(Format-FrameNumber ([double]$m.MedianChange) 2 -Signed) | $($m.Unit) |"
        }
        & $add ''

        & $add '## 最慢三帧（全样本包按 totalMs 降序前 3）'
        & $add ''
        if (@($Result.SlowestFrames).Count -gt 0) {
            & $add '| 负载 | 配对 | 轮 | 变体 | frameId | totalMs | waitMs | 原因 |'
            & $add '|------|------|----|------|---------|---------|--------|------|'
            foreach ($s in $Result.SlowestFrames) {
                $rs = ([string]$s.Reason).Replace('|', '\|')
                & $add "| $($s.Workload) | $($s.Pair) | $($s.Round) | $($s.Variant) | $($s.FrameId) | $(Format-FrameNumber ([double]$s.TotalMs) 2) | $(Format-FrameNumber ([double]$s.WaitMs) 2) | $rs |"
            }
        } else { & $add '_无_' }
        & $add ''

        & $add '## 重叠证据（threaded C 的稳态重叠见证；来自独立 traceRef）'
        & $add ''
        if (@($Result.Overlap.Witnesses).Count -gt 0) {
            & $add '| 负载 | 轮 | GT frame (N+1) | RT frame (N) | GT 非等待 ms | RT 忙 ms | 重叠 ms | traceRef |'
            & $add '|------|----|----------------|--------------|--------------|----------|---------|----------|'
            foreach ($w in $Result.Overlap.Witnesses) {
                & $add "| $($w.Workload) | $($w.Round) | $($w.GtFrame) | $($w.RtFrame) | $(Format-FrameNumber ([double]$w.GtNonWaitMs) 2) | $(Format-FrameNumber ([double]$w.RtBusyMs) 2) | $(Format-FrameNumber ([double]$w.OverlapMs) 2) | $($w.TraceRef) |"
            }
            & $add ''
            & $add "重叠见证数：$($Result.Overlap.Count)（C 轮每轮至少 1 条；本表列出已验证通过的见证）。"
        } else { & $add '_无_' }
        & $add ''

        & $add '## 资源峰值'
        & $add ''
        & $add '| 项 | 观测峰值 | 上限 |'
        & $add '|----|----------|------|'
        & $add "| slotsPeak（single） | $($Result.Resources.SlotsPeakSingle) | 1 |"
        & $add "| slotsPeak（threaded） | $($Result.Resources.SlotsPeakThreaded) | 2 |"
        & $add "| uploadPagesPeak | $($Result.Resources.UploadPagesPeak) | 3 |"
        & $add "| bytesPeak | $($Result.Resources.BytesPeak) | $($Result.Resources.LimitBytes) |"
        & $add ''

        & $add '## 耐久'
        & $add ''
        & $add "| 项 | 值 |"
        & $add '|----|----|'
        & $add "| 分钟数 | $($Result.Durability.Minutes)（要求 ≥10） |"
        & $add "| 负载 / 变体 | $($Result.Durability.Workload) / $($Result.Durability.Variant) |"
        & $add "| verdict | $($Result.Durability.Verdict)（要求 pass） |"
        & $add "| 时间窗（UTC） | $($Result.Durability.StartedAtUtc) → $($Result.Durability.EndedAtUtc) |"
        & $add ''
        & $add '## 运行统计'
        & $add ''
        & $add "- 轮次数：$($Result.Rounds.Count)/$($Result.Rounds.Expected)；负载：$($Result.Rounds.Workloads -join ', ')；配对：$($Result.Rounds.Pairs -join ', ')"
        & $add "- 轮次时间窗合计：$($Result.Duration.TotalRoundMs) ms（$($Result.Duration.RoundCount) 轮，min=$($Result.Duration.MinRoundMs) ms，max=$($Result.Duration.MaxRoundMs) ms）"
        & $add "- 正确性门：$($Result.Correctness)"
        & $add ''
    }

    & $add '## 未验证项与限制'
    & $add ''
    & $add '- 真实 T23 性能数据（Release x64、1920×1080、冻结 A0/A/B/C、真实显示观测）尚未采集；本样本为合成数据，仅证明比较器工作与负样本会被拒绝。'
    & $add '- 比较器不重新运行引擎、不核对截图内容、不解析 trace 文件；T24 的视觉/实机验收需独立人工确认。'
    & $add '- A/B/C 的程序身份散列与正确性门（T01–T22、T24 必需自动项）依赖样本包 `identity` 与 `correctness` 字段；未提供或外部证据缺失时由负责人另行核对。'
    & $add '- 证据文件缺失：默认容忍不存在的截图/耐久文件（仅校验声明字段）；使用 `-RequireFiles` 可强制要求文件存在并核对 mtime 与 sha256。'
    & $add ''
    return $sb.ToString()
}

# ---------------------------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------------------------
function Show-FrameCompareHelp {
    $text = @'
compare_frame_runs.ps1 - M10 paired-acceptance comparator (frame-paired-acceptance/v1)

USAGE
  powershell -NoProfile -ExecutionPolicy Bypass -File tools\compare_frame_runs.ps1 -BundlePath <bundle.json> [options]

OPTIONS
  -BundlePath <path>   input bundle JSON (required unless -Help)
  -OutJson <path>      write structured result JSON (Verdict/Code/Reasons/Gates/Medians/Overlap/Duration/...)
  -OutReport <path>    write Chinese markdown report
  -AsJson              print the structured result JSON to stdout instead of FrameCompare lines
  -RequireFiles        require declared screenshot / durability evidence files to exist on disk
  -Help                show help

EXIT CODES
  0  Promoted      evidence valid, all gates passed
  1  NotPromoted   evidence valid, at least one gate failed (Reasons = failed gate ids)
     Invalid       evidence invalid (Code = first rejection code, Reasons = all rejections)
  2  usage error

STDOUT (default)
  FrameCompare verdict=<Promoted|NotPromoted|Invalid> code=<code> runId=<id> reasons=<n> gatesPassed=<p>/<t> rounds=<n>
  FrameCompare reason <Code>
  FrameCompare gate <Id> passed=<yes|no>

GATES
  sync-overhead-p50-<wl>, sync-overhead-p95-<wl>   B vs A median paired change <= +5%
  promotion-stress-p50, promotion-stress-p95      C vs B stress median <= -10% AND >= 5/6 rounds improve
  regression-p95-<wl>, regression-p99-<wl>        C vs B median paired change <= +5%
  latency-delta-<wl>                              median paired callback->swap P95 delta <= +2 ms
  correctness-gate                                only when bundle.correctness is present

SAMPLE SCHEMA / REJECTION CODES / STATISTICS: see the comment header of this file.

NOTE: M10 has no real T23 capture (production path still defaults to single). Synthetic bundles
prove the comparator and the rejection paths only; they are NOT T23 evidence. T23 stays unverified.
'@
    [Console]::Out.WriteLine($text)
}

function Invoke-FrameCompareCli {
    if ($Help) { Show-FrameCompareHelp; return 0 }
    if ([string]::IsNullOrWhiteSpace($BundlePath)) {
        [Console]::Out.WriteLine('compare_frame_runs: -BundlePath is required (use -Help for usage).')
        return 2
    }
    if (-not (Test-Path -LiteralPath $BundlePath -PathType Leaf)) {
        [Console]::Out.WriteLine("compare_frame_runs: bundle not found: $BundlePath")
        return 2
    }
    $resolved = (Resolve-Path -LiteralPath $BundlePath).Path
    $baseDir = Split-Path -Parent $resolved
    $text = ''
    try { $text = [System.IO.File]::ReadAllText($resolved, [System.Text.Encoding]::UTF8) }
    catch { [Console]::Out.WriteLine("compare_frame_runs: cannot read bundle: $($_.Exception.Message)"); return 2 }

    $bundle = $null
    $parseError = ''
    try { $bundle = $text | ConvertFrom-Json } catch { $parseError = $_.Exception.Message }
    if ($null -eq $bundle -and [string]::IsNullOrEmpty($parseError)) { $parseError = 'empty JSON document' }

    if ($parseError) {
        $result = New-FrameEmptyResult
        $reasons = New-Object System.Collections.Generic.List[object]
        Add-FrameReason $reasons 'SchemaError' ("JSON parse: " + ($parseError -replace '\r?\n', ' '))
        $result.Reasons = $reasons.ToArray()
        $result.Code = 'SchemaError'
        $result.Verdict = 'Invalid'
    } else {
        $result = Invoke-FrameCompare -Bundle $bundle -BaseDir $baseDir -RequireFiles:$RequireFiles
    }

    if (-not [string]::IsNullOrWhiteSpace($OutJson)) {
        try {
            $outFull = if ([System.IO.Path]::IsPathRooted($OutJson)) { $OutJson } else { Join-Path (Get-Location).Path $OutJson }
            $outDir = Split-Path -Parent $outFull
            if ($outDir -and -not (Test-Path -LiteralPath $outDir)) { New-Item -ItemType Directory -Force -Path $outDir | Out-Null }
            [System.IO.File]::WriteAllText($outFull, ((ConvertTo-Json -InputObject $result -Depth 20) + "`n"), (New-Object System.Text.UTF8Encoding($false)))
        } catch {
            [Console]::Out.WriteLine("compare_frame_runs: cannot write -OutJson: $($_.Exception.Message)")
            return 2
        }
    }
    if (-not [string]::IsNullOrWhiteSpace($OutReport)) {
        try {
            $repFull = if ([System.IO.Path]::IsPathRooted($OutReport)) { $OutReport } else { Join-Path (Get-Location).Path $OutReport }
            $repDir = Split-Path -Parent $repFull
            if ($repDir -and -not (Test-Path -LiteralPath $repDir)) { New-Item -ItemType Directory -Force -Path $repDir | Out-Null }
            [System.IO.File]::WriteAllText($repFull, (Get-FrameCompareReport -Result $result), (New-Object System.Text.UTF8Encoding($false)))
        } catch {
            [Console]::Out.WriteLine("compare_frame_runs: cannot write -OutReport: $($_.Exception.Message)")
            return 2
        }
    }

    if ($AsJson) {
        [Console]::Out.WriteLine((ConvertTo-Json -InputObject $result -Depth 20))
    } else {
        $gateTotal = @($result.Gates).Count
        $gatePassed = 0
        foreach ($g in @($result.Gates)) { if ($g.Passed) { $gatePassed++ } }
        [Console]::Out.WriteLine("FrameCompare verdict=$($result.Verdict) code=$($result.Code) runId=$($result.RunId) reasons=$(@($result.Reasons).Count) gatesPassed=$gatePassed/$gateTotal rounds=$($result.Rounds.Count)")
        foreach ($r in @($result.Reasons)) {
            if ($result.Verdict -eq 'Invalid') { [Console]::Out.WriteLine("FrameCompare reason $($r.Code)") }
            else { [Console]::Out.WriteLine("FrameCompare reason $($r.Code)") }
        }
        foreach ($g in @($result.Gates)) {
            $p = if ($g.Passed) { 'yes' } else { 'no' }
            [Console]::Out.WriteLine("FrameCompare gate $($g.Id) passed=$p")
        }
        if (-not [string]::IsNullOrWhiteSpace($OutJson)) { [Console]::Out.WriteLine("FrameCompare outJson=$OutJson") }
        if (-not [string]::IsNullOrWhiteSpace($OutReport)) { [Console]::Out.WriteLine("FrameCompare outReport=$OutReport") }
    }

    if ($result.Verdict -eq 'Promoted') { return 0 }
    return 1
}

if ($MyInvocation.InvocationName -ne '.') {
    exit (Invoke-FrameCompareCli)
}
