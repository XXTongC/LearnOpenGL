# Evidence validators for the M2 time checks (T04 clocks, T05 sampling, T06 meteor
# presentation). Every function is pure: it reads files/stdout and returns
# [pscustomobject]@{ Code = 'Ok' | '<FailureCode>'; Detail = '...' ; Stats = ... }.
#
# T04/T05 (tools/verify_frame_pipeline.ps1 -Modes time, Cases T04/T05):
#   FrameTimeVectors source=vectors.json clock=5 interpolation=1 rates=5 tick240=9 advance=4
#   FrameSubcheck id=T04 sub=<vectors|first-frame|clamp-025|scale-zero|pause-resume|negative-anomaly|tick-reverse|fixed-verification-clock> passed=yes|no
#   FrameCheck id=T04 case=time/clocks execution=single passed=yes|no
#   FrameSubcheck id=T05 sub=<interpolation-47ms|rates|tick240|advance-paths|same-tick-no-replay|resync-limit> passed=yes|no
#   FrameCheck id=T05 case=time/samples execution=single passed=yes|no
#   FrameTimeInfo ... lines are failure diagnostics and must be absent.
#
# T06 (four runs: exact|smooth x impact|escape, 2600 frames each at 1/90 s):
#   out/time-meteor.csv with the 32-column header below and exactly 2600 rows.
#   FrameTimeSample frame=<n> sampling=<exact|smooth> phase=<phase> view=<0|1> tick=<t>
#                   worldTime=<w> u=<u> anchorValid=<0|1> eventHash=<16 hex>   (one per frame)
#   FrameTimePlan emitTick=<t> durationTicks=<d> retireTick=<r> outcome=<impact|escape> planKey=<16 hex>  (once)
#   FrameSubcheck id=T06 sub=<anchor-body-target|end-trail|list-exit-once|focus-9|two-views|f5-reset|preview-freeze|outcome> passed=yes|no
#   FrameCheck id=T06 case=time/meteor execution=single passed=yes|no
#   FrameTimeExport path=out/time-meteor.csv ok=yes rows=<N>
#
# The CSV rows are authoritative for the comparison between the exact and the smooth
# run of the same outcome (Compare-TimeMeteorRuns): events agree on every shared tick,
# exact keeps one anchor per tick (u == tick), smooth moves the anchor inside a tick,
# and the smooth anchor/body at an integer u equal the exact anchor/body at that tick.

$script:TimeMeteorColumns = @(
    'runId', 'frameId', 'sampling', 'phase', 'view', 'focusIndex', 'tick', 'u', 'worldTime', 'planKey',
    'anchorValid', 'anchorX', 'anchorY', 'anchorZ', 'bodyX', 'bodyY', 'bodyZ', 'targetX', 'targetY', 'targetZ',
    'anchorPx', 'anchorPy', 'bodyPx', 'bodyPy', 'targetPx', 'targetPy', 'coreActive', 'centerlinePoints',
    'eventCount', 'eventHash', 'listExitCount', 'reset'
)
$script:TimeMeteorHeader = $script:TimeMeteorColumns -join ','
$script:TimeMeteorPhases = @('focus', 'follow', 'end', 'f5', 'preview', 'idle')
$script:TimeVectorsLine = 'FrameTimeVectors source=vectors.json clock=5 interpolation=1 rates=5 tick240=9 advance=4'
$script:TimeMeteorStage = @{ focus = 0; follow = 1; end = 2; f5 = 3; preview = 4; idle = 5 }
$script:TimeSubchecks = @{
    T04 = @('vectors', 'first-frame', 'clamp-025', 'scale-zero', 'pause-resume', 'negative-anomaly', 'tick-reverse', 'fixed-verification-clock')
    T05 = @('interpolation-47ms', 'rates', 'tick240', 'advance-paths', 'same-tick-no-replay', 'resync-limit')
    T06 = @('anchor-body-target', 'end-trail', 'list-exit-once', 'focus-9', 'two-views', 'f5-reset', 'preview-freeze', 'outcome')
}
$script:TimeCheckNames = @{ T04 = 'time/clocks'; T05 = 'time/samples'; T06 = 'time/meteor' }

function New-TimeResult {
    param([string]$Code, [string]$Detail = '', $Stats = $null)
    return [pscustomobject]@{ Code = $Code; Detail = $Detail; Stats = $Stats }
}

function ConvertTo-TimeTokens {
    param([string]$Line)
    $map = [System.Collections.Generic.Dictionary[string, string]]::new([StringComparer]::Ordinal)
    $parts = @($Line -split '\s+' | Where-Object { $_ -ne '' })
    for ($index = 1; $index -lt $parts.Count; ++$index) {
        $token = $parts[$index]
        $equals = $token.IndexOf('=')
        if ($equals -le 0) { return $null }
        $key = $token.Substring(0, $equals)
        $value = $token.Substring($equals + 1)
        if ($map.ContainsKey($key)) { return $null }
        $map[$key] = $value
    }
    return $map
}

function Parse-TimeDouble {
    param([string]$Text)
    $value = 0.0
    if ([double]::TryParse($Text, [Globalization.NumberStyles]::Float, [Globalization.CultureInfo]::InvariantCulture, [ref]$value)) {
        return $value
    }
    switch -Exact ($Text.ToLowerInvariant()) {
        'nan' { return [double]::NaN }
        '-nan' { return [double]::NaN }
        '+nan' { return [double]::NaN }
        'inf' { return [double]::PositiveInfinity }
        '+inf' { return [double]::PositiveInfinity }
        'infinity' { return [double]::PositiveInfinity }
        'infinityf' { return [double]::PositiveInfinity }
        '-inf' { return [double]::NegativeInfinity }
        '-infinity' { return [double]::NegativeInfinity }
    }
    return $null
}

function Parse-TimeInt {
    param([string]$Text)
    $value = [long]0
    if ([long]::TryParse($Text, [Globalization.NumberStyles]::Integer, [Globalization.CultureInfo]::InvariantCulture, [ref]$value)) {
        return $value
    }
    return $null
}

function Test-TimeFinite {
    param($Value)
    if ($null -eq $Value) { return $false }
    return (![double]::IsNaN([double]$Value) -and ![double]::IsInfinity([double]$Value))
}

function Get-TimeDistance3 {
    param($A, $B)
    $dx = [double]$A[0] - [double]$B[0]
    $dy = [double]$A[1] - [double]$B[1]
    $dz = [double]$A[2] - [double]$B[2]
    return [Math]::Sqrt($dx * $dx + $dy * $dy + $dz * $dz)
}

function ConvertTo-TimeMeteorRows {
    param([string]$Path)
    $errors = [System.Collections.Generic.List[string]]::new()
    $rows = [System.Collections.Generic.List[object]]::new()
    $lines = @([IO.File]::ReadAllLines($Path))
    if ($lines.Count -eq 0) {
        $errors.Add('empty CSV')
        return [pscustomobject]@{ Rows = $rows; Errors = $errors; HeaderError = 'empty CSV' }
    }
    $header = $lines[0].TrimEnd("`r")
    if ($header -cne $script:TimeMeteorHeader) {
        return [pscustomobject]@{ Rows = $rows; Errors = $errors; HeaderError = $header }
    }
    for ($lineIndex = 1; $lineIndex -lt $lines.Count; ++$lineIndex) {
        $line = $lines[$lineIndex].TrimEnd("`r")
        $f = $line.Split(',')
        if ($f.Count -ne 32) {
            $errors.Add("line $($lineIndex + 1): expected 32 columns, got $($f.Count)")
            continue
        }
        $ints = @{}
        $bad = $null
        foreach ($pair in @(@('frameId', 1), @('view', 4), @('focusIndex', 5), @('tick', 6), @('anchorValid', 10), @('coreActive', 26), @('centerlinePoints', 27), @('eventCount', 28), @('listExitCount', 30), @('reset', 31))) {
            $parsed = Parse-TimeInt $f[$pair[1]]
            if ($null -eq $parsed) { $bad = "$($pair[0])='$($f[$pair[1]])'"; break }
            $ints[$pair[0]] = [long]$parsed
        }
        if ($bad) { $errors.Add("line $($lineIndex + 1): bad integer $bad"); continue }
        $doubles = @{}
        foreach ($pair in @(@('u', 7), @('worldTime', 8), @('anchorX', 11), @('anchorY', 12), @('anchorZ', 13), @('bodyX', 14), @('bodyY', 15), @('bodyZ', 16), @('targetX', 17), @('targetY', 18), @('targetZ', 19), @('anchorPx', 20), @('anchorPy', 21), @('bodyPx', 22), @('bodyPy', 23), @('targetPx', 24), @('targetPy', 25))) {
            $parsed = Parse-TimeDouble $f[$pair[1]]
            if ($null -eq $parsed) { $bad = $pair[0]; break }
            $doubles[$pair[0]] = [double]$parsed
        }
        if ($bad) { $errors.Add("line $($lineIndex + 1): bad number $bad"); continue }
        $rows.Add(@{
            runId = $f[0]; frameId = $ints['frameId']; sampling = $f[2]; phase = $f[3]; view = $ints['view']; focusIndex = $ints['focusIndex']
            tick = $ints['tick']; u = $doubles['u']; worldTime = $doubles['worldTime']; planKey = $f[9]; anchorValid = $ints['anchorValid']
            anchor = @($doubles['anchorX'], $doubles['anchorY'], $doubles['anchorZ'])
            body = @($doubles['bodyX'], $doubles['bodyY'], $doubles['bodyZ'])
            target = @($doubles['targetX'], $doubles['targetY'], $doubles['targetZ'])
            anchorPx = @($doubles['anchorPx'], $doubles['anchorPy'])
            bodyPx = @($doubles['bodyPx'], $doubles['bodyPy'])
            targetPx = @($doubles['targetPx'], $doubles['targetPy'])
            coreActive = $ints['coreActive']; centerlinePoints = $ints['centerlinePoints']; eventCount = $ints['eventCount']
            eventHash = $f[29]; listExitCount = $ints['listExitCount']; reset = $ints['reset']
        })
    }
    return [pscustomobject]@{ Rows = $rows; Errors = $errors; HeaderError = $null }
}

function Test-TimeVectors {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory)][string]$Stdout,
        [Parameter(Mandatory)][string]$CaseId,
        [string[]]$RequiredSubs = @(),
        [string]$ExpectedVectors = $script:TimeVectorsLine
    )
    if (!(Test-Path -LiteralPath $Stdout -PathType Leaf)) { return (New-TimeResult 'TimeMissingLog' $Stdout) }
    if ($script:TimeSubchecks.ContainsKey($CaseId) -and $RequiredSubs.Count -eq 0) { $RequiredSubs = @($script:TimeSubchecks[$CaseId]) }
    $lines = @(Get-Content -LiteralPath $Stdout -Encoding UTF8)
    $vectorsLines = @($lines | Where-Object { $_.StartsWith('FrameTimeVectors ', [StringComparison]::Ordinal) })
    if ($vectorsLines.Count -eq 0) { return (New-TimeResult 'TimeVectorsMissing' $CaseId) }
    if ($vectorsLines.Count -gt 1) { return (New-TimeResult 'TimeVectorsDuplicate' "$($vectorsLines.Count) lines") }
    if ($vectorsLines[0] -ne $ExpectedVectors) {
        if ($vectorsLines[0] -match ' error=') { return (New-TimeResult 'TimeVectorsError' $vectorsLines[0]) }
        return (New-TimeResult 'TimeVectorsMismatch' $vectorsLines[0])
    }
    $info = @($lines | Where-Object { $_.StartsWith('FrameTimeInfo ', [StringComparison]::Ordinal) })
    if ($info.Count -gt 0) { return (New-TimeResult 'TimeInfoFailure' $info[0]) }
    $subResult = Test-FrameSubchecks -Stdout $Stdout -CaseId $CaseId -Required $RequiredSubs
    if ($subResult.Code -ne 'Ok') { return (New-TimeResult ([string]$subResult.Code) ([string]$subResult.Detail)) }
    if (!$script:TimeCheckNames.ContainsKey($CaseId)) { return (New-TimeResult 'TimeCheckUnknownCase' $CaseId) }
    $checkName = $script:TimeCheckNames[$CaseId]
    $checks = @($lines | Where-Object { $_.StartsWith('FrameCheck ', [StringComparison]::Ordinal) })
    if ($checks.Count -eq 0) { return (New-TimeResult 'TimeCheckMissing' "$CaseId/$checkName") }
    if ($checks.Count -gt 1) { return (New-TimeResult 'TimeCheckDuplicate' "$($checks.Count) lines") }
    $expectedCheck = "FrameCheck id=$CaseId case=$checkName execution=single passed=yes"
    if ($checks[0] -cne $expectedCheck) {
        if ($checks[0] -match ' passed=no$') { return (New-TimeResult 'TimeCheckFailed' $checks[0]) }
        return (New-TimeResult 'TimeCheckMalformed' $checks[0])
    }
    $stats = [ordered]@{
        vectors = 'vectors.json'; caseId = $CaseId; check = "$CaseId/$checkName"
        subchecks = @($subResult.Passed)
    }
    return (New-TimeResult 'Ok' ("vectors=ok subchecks=$($subResult.Passed.Count) check=$CaseId/$checkName") $stats)
}

function Test-TimeMeteorCsv {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory)][string]$Path,
        [Parameter(Mandatory)][string]$Stdout,
        [Parameter(Mandatory)][string]$RunId,
        [Parameter(Mandatory)][ValidateSet('exact', 'smooth')][string]$Sampling,
        [Parameter(Mandatory)][ValidateSet('impact', 'escape')][string]$Outcome,
        [int]$ExpectedFrames = 2600,
        [datetime]$StartedUtc = [datetime]::MinValue
    )
    function Fail([string]$Code, [string]$Detail = '') { return (New-TimeResult $Code $Detail $null) }
    if (!(Test-Path -LiteralPath $Path -PathType Leaf)) { return (Fail 'TimeCsvMissing' $Path) }
    if (!(Test-Path -LiteralPath $Stdout -PathType Leaf)) { return (Fail 'TimeMissingLog' $Stdout) }
    if ($StartedUtc -ne [datetime]::MinValue -and (Get-Item -LiteralPath $Path).LastWriteTimeUtc -lt $StartedUtc) {
        return (Fail 'TimeCsvStale' $Path)
    }
    $loaded = ConvertTo-TimeMeteorRows -Path $Path
    if ($loaded.HeaderError) { return (Fail 'TimeCsvHeader' $loaded.HeaderError) }
    if ($loaded.Errors.Count -gt 0) { return (Fail 'TimeCsvMalformed' ([string]$loaded.Errors[0])) }
    $rows = $loaded.Rows
    if ($rows.Count -ne $ExpectedFrames) { return (Fail 'TimeCsvRowCount' "$($rows.Count) != $ExpectedFrames") }

    $phaseCounts = @{}
    foreach ($phase in $script:TimeMeteorPhases) { $phaseCounts[$phase] = 0 }
    $anchorRows = 0
    $viewZeroAnchors = 0
    $viewOneAnchors = 0
    $viewZeroRows = 0
    $focusIndexes = [System.Collections.Generic.HashSet[int]]::new()
    $focusStable = @{}
    $focusRows = 0
    $previewRows = 0
    $previewTick = [long]-1
    $previewWorld = 0.0
    $previewU = 0.0
    $viewOneRows = 0
    $previousStage = -1

    for ($i = 0; $i -lt $rows.Count; ++$i) {
        $row = $rows[$i]
        $where = "frame $($i + 1)"
        if ($row.runId -cne $RunId) { return (Fail 'TimeCsvRunId' "$where runId='$($row.runId)'") }
        if ($row.frameId -ne ($i + 1)) { return (Fail 'TimeCsvFrameId' "$where frameId=$($row.frameId)") }
        if ($row.sampling -cne $Sampling) { return (Fail 'TimeCsvSampling' "$where sampling='$($row.sampling)'") }
        if ($script:TimeMeteorPhases -notcontains $row.phase) { return (Fail 'TimeCsvPhase' "$where phase='$($row.phase)'") }
        if ($row.view -ne 0 -and $row.view -ne 1) { return (Fail 'TimeCsvView' "$where view=$($row.view)") }
        if ($row.view -eq 1) { ++$viewOneRows }
        if ($row.view -eq 0) { ++$viewZeroRows }
        if ($row.focusIndex -lt -1 -or $row.focusIndex -gt 8) { return (Fail 'TimeCsvFocusIndex' "$where focusIndex=$($row.focusIndex)") }
        foreach ($flag in @('anchorValid', 'coreActive', 'reset')) {
            if ($row[$flag] -ne 0 -and $row[$flag] -ne 1) { return (Fail 'TimeCsvFlag' "$where $flag=$($row[$flag])") }
        }
        if ($row.tick -lt 0) { return (Fail 'TimeCsvTick' "$where tick=$($row.tick)") }
        if ($row.centerlinePoints -lt 0 -or $row.eventCount -lt 0 -or $row.listExitCount -lt 0) {
            return (Fail 'TimeCsvCount' "$where negative count")
        }
        if ($row.planKey -cnotmatch '^[0-9a-fA-F]{16}$') { return (Fail 'TimeCsvPlanKey' "$where planKey='$($row.planKey)'") }
        if ($row.eventHash -cnotmatch '^[0-9a-fA-F]{16}$') { return (Fail 'TimeCsvEventHash' "$where eventHash='$($row.eventHash)'") }
        if (!(Test-TimeFinite $row.worldTime) -or !(Test-TimeFinite $row.u)) { return (Fail 'TimeCsvNonFinite' "$where tick/u/worldTime") }
        if ($row.worldTime -lt 0.0) { return (Fail 'TimeCsvNonFinite' "$where negative worldTime") }
        $anchorFiniteNeeded = ($row.anchorValid -eq 1)
        $trajectoryFiniteNeeded = ($row.anchorValid -eq 1) -or ($row.phase -eq 'focus')
        if ($anchorFiniteNeeded) {
            foreach ($pair in @(@('anchorX', $row.anchor[0]), @('anchorY', $row.anchor[1]), @('anchorZ', $row.anchor[2]), @('anchorPx', $row.anchorPx[0]), @('anchorPy', $row.anchorPx[1]))) {
                if (!(Test-TimeFinite $pair[1])) { return (Fail 'TimeCsvNonFinite' "$where $($pair[0])") }
            }
        }
        if ($trajectoryFiniteNeeded) {
            foreach ($pair in @(
                @('bodyX', $row.body[0]), @('bodyY', $row.body[1]), @('bodyZ', $row.body[2]),
                @('targetX', $row.target[0]), @('targetY', $row.target[1]), @('targetZ', $row.target[2]),
                @('bodyPx', $row.bodyPx[0]), @('bodyPy', $row.bodyPx[1]), @('targetPx', $row.targetPx[0]), @('targetPy', $row.targetPx[1]))) {
                if (!(Test-TimeFinite $pair[1])) { return (Fail 'TimeCsvNonFinite' "$where $($pair[0])") }
            }
        }
        $expectedTick = [long][Math]::Floor($row.worldTime * 60.0 + 0.5 + 1e-9)
        if ($row.tick -ne $expectedTick) { return (Fail 'TimeCsvTickWorldTime' "$where tick=$($row.tick) worldTime=$($row.worldTime)") }
        if ($Sampling -eq 'exact') {
            if ([Math]::Abs($row.u - [double]$row.tick) -gt 1e-6) { return (Fail 'TimeCsvUExact' "$where u=$($row.u) tick=$($row.tick)") }
        } else {
            if ([Math]::Abs($row.u - ($row.worldTime * 60.0)) -gt 1e-4) { return (Fail 'TimeCsvUSmooth' "$where u=$($row.u) worldTime*60=$($row.worldTime * 60.0)") }
        }

        $phase = [string]$row.phase
        $stage = [int]$script:TimeMeteorStage[$phase]
        if ($stage -lt $previousStage) { return (Fail 'TimeCsvPhaseOrder' "$where phase=$phase after $($rows[$i - 1].phase)") }
        $previousStage = $stage
        $phaseCounts[$phase] = $phaseCounts[$phase] + 1
        if ($phase -eq 'focus') {
            ++$focusRows
            $focusIndexes.Add([int]$row.focusIndex) | Out-Null
            if ($row.focusIndex -lt 0 -or $row.focusIndex -gt 8) { return (Fail 'TimeCsvFocusIndex' "$where focus row focusIndex=$($row.focusIndex)") }
            if ($row.view -ne 0) { return (Fail 'TimeCsvFocusView' "$where focus row view=$($row.view)") }
            if ($row.anchorValid -ne 0) { return (Fail 'TimeCsvFocusAnchor' "$where focus row anchorValid=1") }
            # Transition frames move the camera target; each focus index needs at least one
            # settled frame where the meteor body and the camera target coincide.
            $d = Get-TimeDistance3 $row.body $row.target
            $pxDiff = [Math]::Max([Math]::Abs($row.bodyPx[0] - $row.targetPx[0]), [Math]::Abs($row.bodyPx[1] - $row.targetPx[1]))
            if ($d -le 2e-4 -and $pxDiff -le 0.6) {
                $focusStable[[int]$row.focusIndex] = $true
            }
        }
        if ($row.view -eq 1 -and $phase -notin @('follow', 'end', 'f5')) { return (Fail 'TimeCsvViewPhase' "$where view=1 in phase $phase") }
        if ($row.reset -eq 1 -and $row.frameId -ne 1 -and $phase -ne 'f5') { return (Fail 'TimeCsvResetPhase' "$where reset=1 phase=$phase") }
        if ($row.frameId -eq 1 -and $row.reset -ne 1) { return (Fail 'TimeCsvFirstReset' "$where frame 1 reset=0") }
        if ($row.anchorValid -eq 1 -and $phase -ne 'preview') {
            ++$anchorRows
            if ($row.view -eq 1) { ++$viewOneAnchors } else { ++$viewZeroAnchors }
            $ab = Get-TimeDistance3 $row.anchor $row.body
            $at = Get-TimeDistance3 $row.anchor $row.target
            if ($ab -gt 2e-4) { return (Fail 'TimeCsvAnchorMismatch' "$where |anchor-body|=$ab") }
            if ($at -gt 2e-4) { return (Fail 'TimeCsvAnchorMismatch' "$where |anchor-target|=$at") }
            if ([Math]::Abs($row.anchorPx[0] - $row.bodyPx[0]) -gt 0.6 -or [Math]::Abs($row.anchorPx[1] - $row.bodyPx[1]) -gt 0.6) {
                return (Fail 'TimeCsvAnchorPixel' "$where anchorPx!=bodyPx")
            }
            if ([Math]::Abs($row.anchorPx[0] - $row.targetPx[0]) -gt 0.6 -or [Math]::Abs($row.anchorPx[1] - $row.targetPx[1]) -gt 0.6) {
                return (Fail 'TimeCsvAnchorPixel' "$where anchorPx!=targetPx")
            }
        }
        if ($phase -eq 'preview') {
            if ($row.anchorValid -ne 0) { return (Fail 'TimeCsvPreviewAnchor' "$where preview row anchorValid=1") }
            if ($previewRows -eq 0) { $previewTick = $row.tick; $previewWorld = $row.worldTime; $previewU = $row.u }
            if ($row.tick -ne $previewTick -or [Math]::Abs($row.worldTime - $previewWorld) -gt 1e-9 -or [Math]::Abs($row.u - $previewU) -gt 1e-9) {
                return (Fail 'TimeCsvPreviewFrozen' "$where official clock moved during preview")
            }
            ++$previewRows
        }
    }

    # ---- phase coverage ----
    $missing = @($script:TimeMeteorPhases | Where-Object { $phaseCounts[$_] -eq 0 })
    if ($missing.Count -gt 0) { return (Fail 'TimeCsvPhaseCoverage' ("missing: " + ($missing -join ','))) }
    if ($previewRows -ne 5) { return (Fail 'TimeCsvPreviewCoverage' "preview rows=$previewRows (expected 5)") }

    # ---- temporal sequence ----
    for ($i = 1; $i -lt $rows.Count; ++$i) {
        $prev = $rows[$i - 1]; $row = $rows[$i]
        $where = "frame $($row.frameId)"
        $dw = $row.worldTime - $prev.worldTime
        $dt = $row.tick - $prev.tick
        if ($dw -lt -1e-9) { return (Fail 'TimeCsvWorldTimeOrder' "$where worldTime decreased") }
        if ($dt -lt 0) { return (Fail 'TimeCsvTickOrder' "$where tick decreased from $($prev.tick) to $($row.tick)") }
        if ($prev.phase -eq 'preview' -and $row.phase -ne 'preview') {
            if ($dw -le 0.0) { return (Fail 'TimeCsvPreviewResume' "$where preview did not resume") }
            if ($dt -lt 1 -or $dt -gt 12) { return (Fail 'TimeCsvPreviewResume' "$where tick jumped $($prev.tick)->$($row.tick) after preview") }
        } elseif ($row.phase -eq 'preview' -and $prev.phase -ne 'preview') {
            if ([Math]::Abs($dw) -gt 1e-9 -or $dt -ne 0) { return (Fail 'TimeCsvPreviewFreeze' "$where preview did not pause the official clock") }
        } elseif ($row.phase -eq 'preview' -and $prev.phase -eq 'preview') {
            if ([Math]::Abs($dw) -gt 1e-9 -or $dt -ne 0) { return (Fail 'TimeCsvPreviewFreeze' "$where preview clock moved") }
        } else {
            if ([Math]::Abs($dw - (1.0 / 90.0)) -gt 1e-5) { return (Fail 'TimeCsvWorldTimeStep' "$where dw=$dw (expected 1/90)") }
            if ($dt -ne 0 -and $dt -ne 1) { return (Fail 'TimeCsvTickAdvance' "$where tick advanced by $dt") }
        }
    }
    if ($previewRows -eq 0) { return (Fail 'TimeCsvPreviewCoverage' 'no preview rows') }
    $resumed = $false
    foreach ($row in $rows) {
        if ($row.phase -eq 'idle' -and $row.tick -gt $previewTick -and $row.worldTime -gt $previewWorld) { $resumed = $true; break }
    }
    if (!$resumed) { return (Fail 'TimeCsvPreviewResume' 'no idle frame advanced past the frozen preview clock') }

    # ---- focus-9: every target visited and settled at least once ----
    if ($focusRows -lt 9 -or $focusIndexes.Count -ne 9) { return (Fail 'TimeCsvFocusCoverage' "focusRows=$focusRows distinct=$($focusIndexes.Count)") }
    $unsettled = @(0..8 | Where-Object { !$focusStable.ContainsKey($_) })
    if ($unsettled.Count -gt 0) { return (Fail 'TimeCsvFocusSettled' ("focusIndex without a settled body==target frame: " + ($unsettled -join ','))) }

    # ---- two-views ----
    # The follow view carries the anchor frames; the free rig targets a focused body or the
    # overview origin rather than the meteor anchor, so it is evidenced by frame coverage only.
    if ($viewZeroRows -lt 100 -or $viewOneAnchors -lt 10 -or $viewOneRows -lt 20) { return (Fail 'TimeCsvViews' "view0Rows=$viewZeroRows view1=$viewOneAnchors view1Rows=$viewOneRows") }
    if ($anchorRows -lt 100) { return (Fail 'TimeCsvAnchorFrames' "$anchorRows") }

    # ---- stdout: FrameTimePlan / FrameTimeSample / FrameTimeExport / subchecks / check ----
    $lines = @([IO.File]::ReadAllLines($Stdout))
    $planLines = @($lines | Where-Object { $_.StartsWith('FrameTimePlan ', [StringComparison]::Ordinal) })
    if ($planLines.Count -eq 0) { return (Fail 'TimePlanMissing' 'FrameTimePlan') }
    if ($planLines.Count -gt 1) { return (Fail 'TimePlanDuplicate' "$($planLines.Count) lines") }
    $plan = ConvertTo-TimeTokens $planLines[0]
    if ($null -eq $plan -or !$plan.ContainsKey('emitTick') -or !$plan.ContainsKey('durationTicks') -or !$plan.ContainsKey('retireTick') -or !$plan.ContainsKey('outcome') -or !$plan.ContainsKey('planKey')) {
        return (Fail 'TimePlanMalformed' $planLines[0])
    }
    $emitTick = Parse-TimeInt $plan['emitTick']; $durationTicks = Parse-TimeInt $plan['durationTicks']; $retireTick = Parse-TimeInt $plan['retireTick']
    if ($null -eq $emitTick -or $null -eq $durationTicks -or $null -eq $retireTick) { return (Fail 'TimePlanMalformed' $planLines[0]) }
    if ($plan['outcome'] -cne $Outcome) { return (Fail 'TimePlanOutcome' "requested=$Outcome plan=$($plan['outcome'])") }
    if ($plan['planKey'] -cnotmatch '^[0-9a-fA-F]{16}$') { return (Fail 'TimePlanMalformed' "planKey='$($plan['planKey'])'") }
    if ($emitTick -lt 0 -or $durationTicks -le 0) { return (Fail 'TimePlanValue' "emitTick=$emitTick durationTicks=$durationTicks") }
    $endTick = $emitTick + $durationTicks
    if ($retireTick -lt $endTick) { return (Fail 'TimePlanValue' "retireTick=$retireTick endTick=$endTick") }
    $residue = $retireTick - $endTick
    if ($residue -gt 240) { return (Fail 'TimePlanValue' "residue=$residue") }
    $planKeyLower = ([string]$plan['planKey']).ToLowerInvariant()

    # first live plan key in the CSV must be the plan that was printed
    $firstPlanRow = $null
    foreach ($row in $rows) {
        if ($row.planKey -cne '0000000000000000') { $firstPlanRow = $row; break }
    }
    if ($null -eq $firstPlanRow) { return (Fail 'TimePlanNoLiveRows' 'no row carries a live planKey') }
    if ($firstPlanRow.planKey.ToLowerInvariant() -cne $planKeyLower) { return (Fail 'TimePlanKeyMismatch' "plan=$planKeyLower csv=$($firstPlanRow.planKey)") }
    $firstPlanKey = $firstPlanRow.planKey.ToLowerInvariant()
    $planKeys = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    foreach ($row in $rows) { $planKeys.Add($row.planKey) | Out-Null }

    # ---- end phase window and trailing behaviour of the first plan ----
    $endRows = @($rows | Where-Object { $_.phase -eq 'end' })
    if ($endRows.Count -eq 0) { return (Fail 'TimeCsvEndPhase' 'no end rows') }
    $endBefore = 0; $endAfter = 0
    foreach ($row in $endRows) {
        if ($row.tick -lt ($endTick - 2)) { return (Fail 'TimeCsvEndWindow' "frame $($row.frameId) tick=$($row.tick) endTick=$endTick") }
        if ($row.tick -gt ($retireTick + 5)) { return (Fail 'TimeCsvEndWindow' "frame $($row.frameId) tick=$($row.tick) retireTick=$retireTick") }
        if ($row.tick -ge $endTick) {
            ++$endAfter
            if ($row.anchorValid -ne 0) { return (Fail 'TimeCsvEndAnchor' "frame $($row.frameId) tick=$($row.tick)") }
            if ($row.coreActive -ne 0) { return (Fail 'TimeCsvEndCore' "frame $($row.frameId) tick=$($row.tick)") }
        } else {
            ++$endBefore
            if ($row.anchorValid -ne 1) { return (Fail 'TimeCsvEndAnchor' "frame $($row.frameId) tick=$($row.tick) anchor invalid before end") }
        }
    }
    if ($endBefore -eq 0 -or $endAfter -eq 0) { return (Fail 'TimeCsvEndCoverage' "before=$endBefore after=$endAfter") }
    foreach ($row in $rows) {
        if ($row.phase -eq 'follow' -and $row.tick -ge ($endTick - 2)) { return (Fail 'TimeCsvEndPhase' "frame $($row.frameId) tick=$($row.tick) still follow at tick>=endTick-2") }
        if ($row.phase -eq 'f5' -and $row.tick -le ($retireTick + 5)) { return (Fail 'TimeCsvF5Window' "frame $($row.frameId) tick=$($row.tick) <= retireTick+5") }
    }
    $lastCenterline = -1
    foreach ($row in $rows) {
        if ($row.planKey.ToLowerInvariant() -cne $firstPlanKey) { continue }
        if ($row.tick -lt $endTick) { continue }
        if ($lastCenterline -ge 0 -and $row.centerlinePoints -gt $lastCenterline) {
            return (Fail 'TimeCsvEndTrail' "frame $($row.frameId) centerline grew after endTick ($lastCenterline -> $($row.centerlinePoints))")
        }
        $lastCenterline = $row.centerlinePoints
    }

    # ---- f5-reset: reset flag, new plan key, meteor re-follows ----
$f5ResetRows = @($rows | Where-Object { $_.phase -eq 'f5' -and $_.reset -eq 1 })
if ($f5ResetRows.Count -eq 0) { return (Fail 'TimeCsvF5Reset' 'no f5 row with reset=1') }
    if ($planKeys.Count -lt 2) { return (Fail 'TimeCsvF5PlanKey' 'planKey never changed') }
    $refollow = $false
    foreach ($row in $rows) {
        if ($row.phase -eq 'f5' -and $row.planKey.ToLowerInvariant() -cne $firstPlanKey -and $row.planKey -cne '0000000000000000' -and $row.anchorValid -eq 1) { $refollow = $true; break }
    }
    if (!$refollow) { return (Fail 'TimeCsvF5Refollow' 'no anchor-valid frame follows the new plan in the f5 phase') }

    # ---- list-exit-once: the meteor leaves the focus list once, at the end tick ----
    if ($rows[$rows.Count - 1].listExitCount -ne 1) { return (Fail 'TimeCsvListExit' "final=$($rows[$rows.Count - 1].listExitCount)") }
    $previousExit = 0
    for ($i = 0; $i -lt $rows.Count; ++$i) {
        $row = $rows[$i]
        if ($row.listExitCount -lt $previousExit -or $row.listExitCount -gt 1) { return (Fail 'TimeCsvListExit' "frame $($row.frameId) listExitCount=$($row.listExitCount)") }
        if ($row.tick -lt $endTick -and $row.listExitCount -ne 0) { return (Fail 'TimeCsvListExit' "frame $($row.frameId) left the list at tick=$($row.tick) before endTick=$endTick") }
        $previousExit = $row.listExitCount
    }
    $sawExitAfterEnd = $false
    foreach ($row in $rows) { if ($row.tick -ge $endTick -and $row.listExitCount -eq 1) { $sawExitAfterEnd = $true; break } }
    if (!$sawExitAfterEnd) { return (Fail 'TimeCsvListExit' 'no exit recorded at/after endTick') }

    # ---- FrameTimeSample lines: one per frame, equal to the CSV row ----
    $sampleLines = @($lines | Where-Object { $_.StartsWith('FrameTimeSample ', [StringComparison]::Ordinal) })
    if ($sampleLines.Count -ne $ExpectedFrames) { return (Fail 'TimeSampleCount' "$($sampleLines.Count) != $ExpectedFrames") }
    for ($i = 0; $i -lt $sampleLines.Count; ++$i) {
        $row = $rows[$i]
        $where = "frame $($i + 1)"
        $sample = ConvertTo-TimeTokens $sampleLines[$i]
        if ($null -eq $sample) { return (Fail 'TimeSampleMalformed' $sampleLines[$i]) }
        foreach ($key in @('frame', 'sampling', 'phase', 'view', 'tick', 'worldTime', 'u', 'anchorValid', 'eventHash')) {
            if (!$sample.ContainsKey($key)) { return (Fail 'TimeSampleMalformed' "$where missing $key") }
        }
        $sampleFrame = Parse-TimeInt $sample['frame']; $sampleTick = Parse-TimeInt $sample['tick']
        $sampleWorld = Parse-TimeDouble $sample['worldTime']; $sampleU = Parse-TimeDouble $sample['u']
        if ($null -eq $sampleFrame -or $null -eq $sampleTick -or $null -eq $sampleWorld -or $null -eq $sampleU) { return (Fail 'TimeSampleMalformed' $sampleLines[$i]) }
        if ($sampleFrame -ne $row.frameId) { return (Fail 'TimeSampleMismatch' "$where sample frame=$sampleFrame") }
        if ($sample['sampling'] -cne $Sampling) { return (Fail 'TimeSampleMismatch' "$where sampling='$($sample['sampling'])'") }
        if ($sample['phase'] -cne $row.phase) { return (Fail 'TimeSampleMismatch' "$where phase='$($sample['phase'])' csv='$($row.phase)'") }
        if ($sample['view'] -cne [string]$row.view) { return (Fail 'TimeSampleMismatch' "$where view='$($sample['view'])'") }
        if ($sampleTick -ne $row.tick) { return (Fail 'TimeSampleMismatch' "$where tick=$sampleTick csv=$($row.tick)") }
        if ($sample['anchorValid'] -cne [string]$row.anchorValid) { return (Fail 'TimeSampleMismatch' "$where anchorValid='$($sample['anchorValid'])'") }
        if ($sample['eventHash'].ToLowerInvariant() -cne $row.eventHash.ToLowerInvariant()) { return (Fail 'TimeSampleMismatch' "$where eventHash='$($sample['eventHash'])' csv='$($row.eventHash)'") }
        if ([Math]::Abs($sampleWorld - $row.worldTime) -gt 1e-5) { return (Fail 'TimeSampleMismatch' "$where worldTime=$sampleWorld csv=$($row.worldTime)") }
        if ([Math]::Abs($sampleU - $row.u) -gt 1e-5) { return (Fail 'TimeSampleMismatch' "$where u=$sampleU csv=$($row.u)") }
    }

    # ---- FrameTimeExport ----
    $exportLines = @($lines | Where-Object { $_.StartsWith('FrameTimeExport ', [StringComparison]::Ordinal) })
    if ($exportLines.Count -eq 0) { return (Fail 'TimeExportMissing' 'FrameTimeExport') }
    if ($exportLines.Count -gt 1) { return (Fail 'TimeExportDuplicate' "$($exportLines.Count) lines") }
    $export = ConvertTo-TimeTokens $exportLines[0]
    if ($null -eq $export -or !$export.ContainsKey('path') -or !$export.ContainsKey('ok') -or !$export.ContainsKey('rows')) { return (Fail 'TimeExportMalformed' $exportLines[0]) }
    if ($export['path'] -cne 'out/time-meteor.csv') { return (Fail 'TimeExportMalformed' "path='$($export['path'])'") }
    if ($export['ok'] -cne 'yes') { return (Fail 'TimeExportFailed' $exportLines[0]) }
    $exportRows = Parse-TimeInt $export['rows']
    if ($null -eq $exportRows -or $exportRows -ne $rows.Count) { return (Fail 'TimeExportRows' "rows='$($export['rows'])' csv=$($rows.Count)") }

    # ---- subchecks and the T06 FrameCheck line ----
    $info = @($lines | Where-Object { $_.StartsWith('FrameTimeInfo ', [StringComparison]::Ordinal) })
    if ($info.Count -gt 0) { return (Fail 'TimeInfoFailure' $info[0]) }
    $subResult = Test-FrameSubchecks -Stdout $Stdout -CaseId 'T06' -Required @($script:TimeSubchecks['T06'])
    if ($subResult.Code -ne 'Ok') { return (Fail ([string]$subResult.Code) ([string]$subResult.Detail)) }
    $checkLines = @($lines | Where-Object { $_.StartsWith('FrameCheck ', [StringComparison]::Ordinal) })
    if ($checkLines.Count -eq 0) { return (Fail 'TimeCheckMissing' 'T06/time/meteor') }
    if ($checkLines.Count -gt 1) { return (Fail 'TimeCheckDuplicate' "$($checkLines.Count) lines") }
    $expectedCheck = 'FrameCheck id=T06 case=time/meteor execution=single passed=yes'
    if ($checkLines[0] -cne $expectedCheck) {
        if ($checkLines[0] -match ' passed=no$') { return (Fail 'TimeCheckFailed' $checkLines[0]) }
        return (Fail 'TimeCheckMalformed' $checkLines[0])
    }

    $stats = [ordered]@{
        rows = $rows.Count; samples = $sampleLines.Count; emitTick = [long]$emitTick; durationTicks = [long]$durationTicks
        endTick = [long]$endTick; retireTick = [long]$retireTick; residueTicks = [long]$residue
        planKey = $planKeyLower; planKeys = @($planKeys)
        phases = [ordered]@{ focus = $phaseCounts['focus']; follow = $phaseCounts['follow']; end = $phaseCounts['end']; f5 = $phaseCounts['f5']; preview = $phaseCounts['preview']; idle = $phaseCounts['idle'] }
        anchorRows = $anchorRows; viewZeroAnchors = $viewZeroAnchors; viewOneAnchors = $viewOneAnchors; viewZeroRows = $viewZeroRows
        previewRows = $previewRows; previewFrozenTick = [long]$previewTick; endBefore = $endBefore; endAfter = $endAfter
        focusRows = $focusRows; viewOneRows = $viewOneRows; subchecks = @($subResult.Passed)
    }
    $detail = "rows=$($rows.Count) emitTick=$emitTick durationTicks=$durationTicks retireTick=$retireTick plans=$($planKeys.Count) anchors=$anchorRows view0Rows=$viewZeroRows view1=$viewOneAnchors preview=$previewRows"
    return (New-TimeResult 'Ok' $detail $stats)
}

function Compare-TimeMeteorRuns {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory)][string]$ExactPath,
        [Parameter(Mandatory)][string]$SmoothPath,
        [int]$MinIntegerUMatches = 50,
        [int]$MinSmoothShiftPairs = 1
    )
    function Fail([string]$Code, [string]$Detail = '') { return (New-TimeResult $Code $Detail $null) }
    foreach ($path in @($ExactPath, $SmoothPath)) {
        if (!(Test-Path -LiteralPath $path -PathType Leaf)) { return (Fail 'TimeCompareMissing' $path) }
    }
    $exactLoaded = ConvertTo-TimeMeteorRows -Path $ExactPath
    if ($exactLoaded.HeaderError -or $exactLoaded.Errors.Count -gt 0) { return (Fail 'TimeCompareInvalid' ("exact: " + $(if ($exactLoaded.HeaderError) { $exactLoaded.HeaderError } else { $exactLoaded.Errors[0] }))) }
    $smoothLoaded = ConvertTo-TimeMeteorRows -Path $SmoothPath
    if ($smoothLoaded.HeaderError -or $smoothLoaded.Errors.Count -gt 0) { return (Fail 'TimeCompareInvalid' ("smooth: " + $(if ($smoothLoaded.HeaderError) { $smoothLoaded.HeaderError } else { $smoothLoaded.Errors[0] }))) }

    function Group-ByTick($Rows) {
        $map = [System.Collections.Generic.SortedDictionary[long, object]]::new()
        foreach ($row in $Rows) {
            if (!$map.ContainsKey($row.tick)) { $map[$row.tick] = [System.Collections.Generic.List[object]]::new() }
            $map[$row.tick].Add($row)
        }
        return $map
    }
    $exactByTick = Group-ByTick $exactLoaded.Rows
    $smoothByTick = Group-ByTick $smoothLoaded.Rows

    $commonTicks = 0
    $eventMismatches = 0
    $eventFirstDetail = ''
    $planKeyMismatches = 0
    $exactSameTickPairs = 0
    $exactMaxAnchorDelta = 0.0
    $exactMaxBodyDelta = 0.0
    $exactMaxTargetDelta = 0.0
    $exactMaxUDelta = 0.0

    foreach ($tick in $exactByTick.Keys) {
        $list = $exactByTick[$tick]
        if ($list.Count -lt 2) { continue }
        $first = $list[0]
        for ($j = 1; $j -lt $list.Count; ++$j) {
            $row = $list[$j]
            ++$exactSameTickPairs
            $du = [Math]::Abs($row.u - $first.u)
            if ($du -gt $exactMaxUDelta) { $exactMaxUDelta = $du }
            if ($first.anchorValid -eq 1 -and $row.anchorValid -eq 1) {
                $d = Get-TimeDistance3 $row.anchor $first.anchor
                if ($d -gt $exactMaxAnchorDelta) { $exactMaxAnchorDelta = $d }
                $d = Get-TimeDistance3 $row.body $first.body
                if ($d -gt $exactMaxBodyDelta) { $exactMaxBodyDelta = $d }
                $d = Get-TimeDistance3 $row.target $first.target
                if ($d -gt $exactMaxTargetDelta) { $exactMaxTargetDelta = $d }
            }
        }
    }
    if ($exactMaxAnchorDelta -gt 1e-9 -or $exactMaxBodyDelta -gt 1e-9 -or $exactMaxTargetDelta -gt 1e-9) {
        return (Fail 'TimeCompareExactShifted' "exact same-tick anchor=$exactMaxAnchorDelta body=$exactMaxBodyDelta target=$exactMaxTargetDelta")
    }
    if ($exactMaxUDelta -gt 1e-6) { return (Fail 'TimeCompareExactShifted' "exact same-tick u delta=$exactMaxUDelta") }

    # ---- event agreement on shared ticks ----
    $smoothShiftPairs = 0
    $smoothShiftTicks = 0
    $smoothMaxAnchorShift = 0.0
    $smoothMaxBodyShift = 0.0
    $smoothSameTickPairs = 0
    foreach ($tick in $smoothByTick.Keys) {
        $list = $smoothByTick[$tick]
        if ($list.Count -lt 2) { continue }
        $tickShifted = $false
        for ($j = 1; $j -lt $list.Count; ++$j) {
            $prev = $list[$j - 1]; $row = $list[$j]
            ++$smoothSameTickPairs
            if ($row.frameId -ne ($prev.frameId + 1)) { continue }
            if ($prev.anchorValid -eq 1 -and $row.anchorValid -eq 1) {
                $d = Get-TimeDistance3 $row.anchor $prev.anchor
                if ($d -gt $smoothMaxAnchorShift) { $smoothMaxAnchorShift = $d }
                $b = Get-TimeDistance3 $row.body $prev.body
                if ($b -gt $smoothMaxBodyShift) { $smoothMaxBodyShift = $b }
                if ($d -gt 1e-6) { ++$smoothShiftPairs; $tickShifted = $true }
            }
        }
        if ($tickShifted) { ++$smoothShiftTicks }
    }
    if ($smoothShiftPairs -lt $MinSmoothShiftPairs -or $smoothMaxAnchorShift -le 1e-6) {
        return (Fail 'TimeCompareSmoothNoShift' "sameTickAnchorShiftPairs=$smoothShiftPairs maxAnchorShift=$smoothMaxAnchorShift")
    }

    foreach ($tick in $exactByTick.Keys) {
        if (!$smoothByTick.ContainsKey($tick)) { continue }
        ++$commonTicks
        $exactList = $exactByTick[$tick]; $smoothList = $smoothByTick[$tick]
        $exactHash = $exactList[0].eventHash.ToLowerInvariant()
        foreach ($row in $smoothList) {
            if ($row.eventHash.ToLowerInvariant() -cne $exactHash) {
                ++$eventMismatches
                if ($eventMismatches -eq 1) { $eventFirstDetail = "tick=$tick exact=$exactHash smooth=$($row.eventHash)" }
            }
        }
        $exactPlan = $exactList[0].planKey.ToLowerInvariant()
        foreach ($row in $smoothList) {
            if ($row.planKey.ToLowerInvariant() -cne $exactPlan) { ++$planKeyMismatches; break }
        }
    }
    if ($commonTicks -eq 0) { return (Fail 'TimeCompareNoCommonTicks' '') }
    if ($eventMismatches -gt 0) { return (Fail 'TimeCompareEventMismatch' "$eventFirstDetail (total=$eventMismatches)") }

    # ---- same-u agreement at integer u (smooth continuous == exact discrete) ----
    $integerUMatches = 0
    $integerUMaxAnchorDelta = 0.0
    $integerUMaxBodyDelta = 0.0
    foreach ($tick in $smoothByTick.Keys) {
        if (!$exactByTick.ContainsKey($tick)) { continue }
        $exactList = $exactByTick[$tick]
        foreach ($row in $smoothByTick[$tick]) {
            if ($row.anchorValid -ne 1) { continue }
            if ([Math]::Abs($row.u - [double]$tick) -gt 1e-6) { continue }
            $match = $null
            foreach ($candidate in $exactList) {
                if ($candidate.anchorValid -eq 1 -and $candidate.view -eq $row.view) { $match = $candidate; break }
            }
            if ($null -eq $match) {
                foreach ($candidate in $exactList) {
                    if ($candidate.anchorValid -eq 1) { $match = $candidate; break }
                }
            }
            if ($null -eq $match) { continue }
            ++$integerUMatches
            $a = Get-TimeDistance3 $row.anchor $match.anchor
            $b = Get-TimeDistance3 $row.body $match.body
            if ($a -gt $integerUMaxAnchorDelta) { $integerUMaxAnchorDelta = $a }
            if ($b -gt $integerUMaxBodyDelta) { $integerUMaxBodyDelta = $b }
        }
    }
    if ($integerUMatches -lt $MinIntegerUMatches) { return (Fail 'TimeCompareInsufficientSameU' "matches=$integerUMatches (min $MinIntegerUMatches)") }
    if ($integerUMaxAnchorDelta -gt 1e-4) { return (Fail 'TimeCompareSameUAnchorMismatch' "maxAnchorDelta=$integerUMaxAnchorDelta") }
    if ($integerUMaxBodyDelta -gt 1e-4) { return (Fail 'TimeCompareSameUBodyMismatch' "maxBodyDelta=$integerUMaxBodyDelta") }

    $stats = [ordered]@{
        exactRows = $exactLoaded.Rows.Count; smoothRows = $smoothLoaded.Rows.Count
        exactTicks = $exactByTick.Count; smoothTicks = $smoothByTick.Count; commonTicks = $commonTicks
        eventMismatches = $eventMismatches; planKeyMismatches = $planKeyMismatches
        exactSameTickPairs = $exactSameTickPairs; exactMaxAnchorDelta = $exactMaxAnchorDelta
        exactMaxBodyDelta = $exactMaxBodyDelta; exactMaxTargetDelta = $exactMaxTargetDelta
        smoothSameTickPairs = $smoothSameTickPairs; smoothShiftPairs = $smoothShiftPairs; smoothShiftTicks = $smoothShiftTicks
        smoothMaxAnchorShift = $smoothMaxAnchorShift; smoothMaxBodyShift = $smoothMaxBodyShift
        integerUMatches = $integerUMatches; integerUMaxAnchorDelta = $integerUMaxAnchorDelta; integerUMaxBodyDelta = $integerUMaxBodyDelta
    }
    $detail = "commonTicks=$commonTicks eventMismatches=$eventMismatches smoothShiftPairs=$smoothShiftPairs maxSmoothShift=$([Math]::Round($smoothMaxAnchorShift, 6)) integerUMatches=$integerUMatches maxIntegerUAnchorDelta=$([Math]::Round($integerUMaxAnchorDelta, 9))"
    return (New-TimeResult 'Ok' $detail $stats)
}

Export-ModuleMember -Function Test-TimeVectors, Test-TimeMeteorCsv, Compare-TimeMeteorRuns
