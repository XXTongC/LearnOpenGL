param([string]$ModulePath = (Join-Path $PSScriptRoot 'frame_evidence.psm1'))
$ErrorActionPreference = 'Stop'
$fixtureRoot = Join-Path ([IO.Path]::GetTempPath()) ('frame-evidence-' + [guid]::NewGuid())
New-Item -ItemType Directory -Path $fixtureRoot | Out-Null
try {
    Import-Module $ModulePath -Force
    $identity = 'fixture-1'
    $start = [DateTime]::UtcNow.AddSeconds(-1)
    $ppm = Join-Path $fixtureRoot 'capture.ppm'
    $stdout = Join-Path $fixtureRoot 'stdout.log'
    $stderr = Join-Path $fixtureRoot 'stderr.log'
    [IO.File]::WriteAllBytes($ppm, [byte[]]([Text.Encoding]::ASCII.GetBytes("P6`n1 1`n255`n") + @(2, 3, 4)))
    [IO.File]::WriteAllText($stderr, '')
    $valid = "FrameRun runId=$identity execution=single`nFrameCheck id=T01 case=manifest execution=single passed=yes`n"
    [IO.File]::WriteAllText($stdout, $valid)

    function Check-Result([string]$Name, [int]$ExitCode, [string]$Capture, [string]$Expected) {
        $actual = Test-FrameEvidence -RunId $identity -Execution single -StartedUtc $start -ExitCode $ExitCode -Stdout $stdout -Stderr $stderr -Capture $Capture -RequiredChecks @('T01/manifest')
        if ($actual.Code -ne $Expected) { throw "$Name expected $Expected, got $($actual.Code)" }
        Write-Host "FrameEvidence case=$Name passed=yes"
    }

    Check-Result 'complete' 0 $ppm 'Ok'
    Check-Result 'missing-image' 0 (Join-Path $fixtureRoot 'absent.ppm') 'MissingCapture'
    [IO.File]::SetLastWriteTimeUtc($ppm, $start.AddSeconds(-60))
    Check-Result 'stale-image' 0 $ppm 'StaleCapture'
    [IO.File]::SetLastWriteTimeUtc($ppm, [DateTime]::UtcNow)
    [IO.File]::WriteAllText($stdout, $valid + "FrameCheck id=T01 case=manifest execution=single passed=yes`n")
    Check-Result 'duplicate-id' 0 $ppm 'DuplicateCheck'
    [IO.File]::WriteAllText($stdout, $valid)
    Check-Result 'nonzero-exit' 1 $ppm 'ProcessFailure'
    [IO.File]::WriteAllText($stdout, $valid.Replace('fixture-1','old-run'))
    Check-Result 'wrong-run' 0 $ppm 'WrongRun'
    [IO.File]::WriteAllText($stdout, $valid.Replace('execution=single','execution=threaded'))
    Check-Result 'wrong-mode' 0 $ppm 'WrongRun'
    [IO.File]::WriteAllText($stdout, $valid.Replace('passed=yes','passed=no'))
    Check-Result 'failed-check' 0 $ppm 'FailedCheck'
    [IO.File]::WriteAllText($stdout, $valid.Split("`n")[0])
    Check-Result 'missing-check' 0 $ppm 'MissingCheck'
    [IO.File]::WriteAllText($stdout, $valid + "GL_INVALID_OPERATION`n")
    Check-Result 'gl-error' 0 $ppm 'GraphicsError'
    [IO.File]::WriteAllText($stdout, $valid)
    [IO.File]::WriteAllBytes($ppm, [Text.Encoding]::ASCII.GetBytes("P6`n1 1`n255`n"))
    Check-Result 'truncated-image' 0 $ppm 'InvalidCapture'
    [IO.File]::WriteAllText($stderr, 'unexpected')
    Check-Result 'stderr' 0 $ppm 'UnexpectedStderr'
    $boundaries = Join-Path $fixtureRoot 'boundaries.csv'
    $header = "frameId,beginNs,drawDoneNs,swapReturnedNs,intervalNs`n"
    $first = "1,100,110,120,`n"
    $second = "2,130,140,150,30`n"
    function Check-Boundaries([string]$Name, [string]$Data, [string]$Expected) {
        [IO.File]::WriteAllText($boundaries, $Data)
        $actual = Test-FrameBoundaries -Path $boundaries -StartedUtc $start -ExpectedFrames 2
        if ($actual.Code -ne $Expected) { throw "$Name expected $Expected, got $($actual.Code)" }
        Write-Host "FrameBoundary case=$Name passed=yes"
    }
    Check-Boundaries 'complete' ($header + $first + $second) 'Ok'
    Check-Boundaries 'missing-tail' ($header + $first) 'WrongBoundaryCount'
    Check-Boundaries 'duplicate-frame' ($header + $first + $second.Replace('2,','1,')) 'InvalidBoundary'
    Check-Boundaries 'bad-interval' ($header + $first + $second.Replace(',30',',29')) 'InvalidBoundary'
    Check-Boundaries 'bad-order' ($header + $first + $second.Replace(',140,',',170,')) 'InvalidBoundary'

    # ---- M1 trace evidence self-tests (T02/T03 CSV, stdout summary, subchecks) ----
    Import-Module (Join-Path $PSScriptRoot 'frame_trace_evidence.psm1') -Force
    $traceHeader = 'runId,frameId,viewId,stage,thread,beginNs,endNs,waitReason,gpuDurationNs,readAtFrame,displayTimeNs,pass,gpuStatus,reason'
    $traceRun = 'trace-fixture'
    $traceStart = [DateTime]::UtcNow.AddSeconds(-1)
    $tracePath = Join-Path $fixtureRoot 'frame-trace.csv'
    $traceStdout = Join-Path $fixtureRoot 'trace-stdout.log'
    $traceStderr = Join-Path $fixtureRoot 'trace-stderr.log'
    [IO.File]::WriteAllText($traceStderr, '')

    function New-TraceRows([string]$CaseId, [int]$Frames) {
        $rows = [System.Collections.Generic.List[string]]::new()
        $rows.Add($traceHeader)
        # M6 frame-end order: every frame k ends with its own Swap(k), after Receipt(k) and after
        # Capture(k) when frame k is captured. The next frame only starts after Swap(k) returned.
        # T02 captures frame 1 and the last frame; T03 captures the last frame only.
        [long]$pollBegin = 1000000
        $spans = 0; $gpu = 0; $ready = 0; $missing = 0
        for ($frame = 1; $frame -le $Frames; ++$frame) {
            [long]$cursor = $pollBegin
            $stages = @('Poll', 'InputBatch', 'World', 'Extract', 'Publish', 'Prepare', 'UI', 'Receipt')
            if ($frame -eq $Frames -or ($CaseId -eq 'T02' -and $frame -eq 1)) { $stages += 'Capture' }
            foreach ($stage in $stages) {
                $begin = $cursor; $cursor += 100; $end = $cursor; $cursor += 10
                $rows.Add((@($traceRun, $frame, 1, $stage, 'main', $begin, $end, '', '', '', '', '', '', '') -join ','))
                $spans++
            }
            [long]$swapBegin = $cursor + 5
            [long]$swapEnd = $swapBegin + 100
            $swapReason = 'presents-frame'
            if ($frame -eq $Frames) {
                $swapReason = 'presents-final-frame'
            } elseif ($CaseId -eq 'T02' -and $frame -eq 1) {
                $swapReason = 'presents-first-frame'
            }
            $rows.Add((@($traceRun, $frame, 1, 'Swap', 'main', $swapBegin, $swapEnd, $swapReason, '', '', [string]$swapEnd, '', '', '') -join ','))
            $spans++
            $pollBegin = $swapEnd + 10
            if ($CaseId -eq 'T03') {
                $passes = @('BeginFrame', 'ShadowMaps', 'PBRShadowAtlas', 'PBRDepthPrepass', 'LegacyOpaqueScene', 'PBROpaqueScene', 'LegacyTransparentScene', 'PBRTransparentScene', 'VFX')
                foreach ($pass in $passes) {
                    $gpu++
                    if ($pass -eq 'VFX' -and (($frame % 5) -eq 0 -or $frame -eq 3)) {
                        $rows.Add((@($traceRun, $frame, 1, 'GpuPass', 'GPU', '', '', '', '', '', '', $pass, 'Missing', 'query not ready') -join ','))
                        $missing++
                    } else {
                        $rows.Add((@($traceRun, $frame, 1, 'GpuPass', 'GPU', '', '', '', [long](2000 + $frame), ($frame + 3), '', $pass, 'Ready', '') -join ','))
                        $ready++
                    }
                }
            }
        }
        return [pscustomobject]@{ Lines = $rows; Frames = $Frames; Spans = $spans; Gpu = $gpu; Ready = $ready; Missing = $missing; Rows = $rows.Count - 1 }
    }
    function Copy-TraceRows($Lines) {
        $copy = [System.Collections.Generic.List[string]]::new([string[]]$Lines)
        return ,$copy
    }
    function Remove-TraceRows($Lines, [string]$Pattern) {
        $kept = [System.Collections.Generic.List[string]]::new()
        foreach ($line in $Lines) { if ($line -notlike $Pattern) { $kept.Add($line) } }
        return ,$kept
    }
    function Find-TraceRow($Lines, [string]$Pattern, [int]$Start = 0) {
        for ($index = $Start; $index -lt $Lines.Count; ++$index) { if ($Lines[$index] -like $Pattern) { return $index } }
        return -1
    }
    function Set-TraceField($Lines, [int]$Index, [int]$Field, [string]$Value) {
        $fields = $Lines[$Index] -split ','
        $fields[$Field] = $Value
        $Lines[$Index] = $fields -join ','
    }
    function Write-TraceCsv($Lines) {
        [IO.File]::WriteAllLines($tracePath, [string[]]$Lines, [Text.UTF8Encoding]::new($false))
    }
    function Check-TraceCsv([string]$Name, [string]$CaseId, [int]$Frames, [string]$Expected) {
        $actual = Test-FrameTraceCsv -Path $tracePath -RunId $traceRun -CaseId $CaseId -ExpectedFrames $Frames -StartedUtc $traceStart
        if ($actual.Code -ne $Expected) { throw "TraceCsv $Name expected $Expected, got $($actual.Code) ($($actual.Detail))" }
        Write-Host "FrameTraceCsv case=$Name passed=yes"
    }

    $t02 = New-TraceRows 'T02' 4
    $t03 = New-TraceRows 'T03' 4
    $t02Full = New-TraceRows 'T02' 120
    $t03Full = New-TraceRows 'T03' 50

    # Positive fixtures.
    Write-TraceCsv $t02.Lines
    Check-TraceCsv 't02-complete' 'T02' 4 'Ok'
    Write-TraceCsv $t03.Lines
    Check-TraceCsv 't03-complete' 'T03' 4 'Ok'
    Write-TraceCsv $t02Full.Lines
    Check-TraceCsv 't02-120-frames' 'T02' 120 'Ok'
    $fullResult = Test-FrameTraceCsv -Path $tracePath -RunId $traceRun -CaseId 'T02' -ExpectedFrames 120 -StartedUtc $traceStart
    if ($fullResult.Stats.SpanRows -ne $t02Full.Spans -or $fullResult.Stats.TotalRows -ne $t02Full.Rows) { throw 'TraceCsv t02-120-frames stats mismatch' }
    Write-TraceCsv $t03Full.Lines
    Check-TraceCsv 't03-50-frames' 'T03' 50 'Ok'
    $fullResult = Test-FrameTraceCsv -Path $tracePath -RunId $traceRun -CaseId 'T03' -ExpectedFrames 50 -StartedUtc $traceStart
    if ($fullResult.Stats.GpuRows -ne $t03Full.Gpu -or $fullResult.Stats.Ready -ne $t03Full.Ready -or $fullResult.Stats.Missing -ne $t03Full.Missing) { throw 'TraceCsv t03-50-frames stats mismatch' }

    # T02 mutations.
    $m = Copy-TraceRows $t02.Lines
    Write-TraceCsv (Remove-TraceRows $m "$traceRun,3,*")
    Check-TraceCsv 't02-missing-frame' 'T02' 4 'TraceMissingFrame'
    $m = Copy-TraceRows $t02.Lines
    $swapIndex = Find-TraceRow $m "$traceRun,4,1,Swap,*"
    $captureIndex = Find-TraceRow $m "$traceRun,4,1,Capture,*"
    $captureRow = $m[$captureIndex]
    $m.RemoveAt($captureIndex)
    $m.Insert($swapIndex, $captureRow)
    # Capture is now recorded after Swap; keep beginNs monotonic but let it finish after the swap began.
    $swapFields = $m[$swapIndex - 1] -split ','
    Set-TraceField $m $swapIndex 5 $swapFields[5]
    Set-TraceField $m $swapIndex 6 ([string]([long]$swapFields[6] + 10))
    Write-TraceCsv $m
    Check-TraceCsv 't02-swap-capture-order' 'T02' 4 'TraceCaptureOrder'
    $m = Copy-TraceRows $t02.Lines
    $receiptIndex = Find-TraceRow $m "$traceRun,2,1,Receipt,*"
    $receiptFields = $m[$receiptIndex] -split ','
    $earlyCapture = @($traceRun, 2, 1, 'Capture', 'main', $receiptFields[6], ([long]$receiptFields[6] + 10), '', '', '', '', '', '', '') -join ','
    $m.Insert($receiptIndex + 1, $earlyCapture)
    Write-TraceCsv $m
    Check-TraceCsv 't02-capture-early' 'T02' 4 'TraceCapture'
    $m = Copy-TraceRows $t02.Lines
    $m.Insert((Find-TraceRow $m "$traceRun,2,1,Swap,*") + 1, (@($traceRun, 2, 1, 'GpuPass', 'GPU', '', '', '', 2000, 3, '', 'VFX', 'Ready', '') -join ','))
    Write-TraceCsv $m
    Check-TraceCsv 't02-gpu-row' 'T02' 4 'TraceUnexpectedGpu'
    $m = Copy-TraceRows $t02.Lines
    $pollIndex = Find-TraceRow $m "$traceRun,2,1,Poll,*"
    $m.Insert($pollIndex + 1, $m[$pollIndex])
    Write-TraceCsv $m
    Check-TraceCsv 't02-duplicate-stage' 'T02' 4 'TraceDuplicateStage'
    $m = Copy-TraceRows $t02.Lines
    $swapIndex = Find-TraceRow $m "$traceRun,2,1,Swap,*"
    $fields = $m[$swapIndex] -split ','
    Set-TraceField $m $swapIndex 10 ([string]([long]$fields[6] + 1))
    Write-TraceCsv $m
    Check-TraceCsv 't02-display-time' 'T02' 4 'TraceDisplayTime'
    # M6 frame-end order: Swap(k) is the last span of frame k, and frame k+1 only starts after Swap(k)
    # returned. Swap(k) itself may not start before Receipt(k) (or Capture(k) on a captured frame).
    $m = Copy-TraceRows $t02.Lines
    $swapIndex = Find-TraceRow $m "$traceRun,1,1,Swap,*"
    $pollIndex = Find-TraceRow $m "$traceRun,2,1,Poll,*"
    $pollFields = $m[$pollIndex] -split ','
    $lateBegin = [long]$pollFields[5] - 5
    Set-TraceField $m $swapIndex 5 ([string]$lateBegin)
    Set-TraceField $m $swapIndex 6 ([string]($lateBegin + 10))
    Set-TraceField $m $swapIndex 10 ([string]($lateBegin + 10))
    Write-TraceCsv $m
    Check-TraceCsv 't02-swap-before-poll' 'T02' 4 'TraceSwapPollOrder'
    $m = Copy-TraceRows $t02.Lines
    $pollIndex = Find-TraceRow $m "$traceRun,2,1,Poll,*"
    $receiptIndex = Find-TraceRow $m "$traceRun,1,1,Receipt,*"
    $receiptFields = $m[$receiptIndex] -split ','
    Set-TraceField $m $pollIndex 5 ([string]([long]$receiptFields[6] - 5))
    Set-TraceField $m $pollIndex 6 ([string]([long]$receiptFields[6] + 5))
    Write-TraceCsv $m
    Check-TraceCsv 't02-poll-before-receipt' 'T02' 4 'TracePollOrder'
    $m = Copy-TraceRows $t02.Lines
    $pollIndex = Find-TraceRow $m "$traceRun,2,1,Poll,*"
    $inputIndex = Find-TraceRow $m "$traceRun,2,1,InputBatch,*"
    $swapIndex = Find-TraceRow $m "$traceRun,1,1,Swap,*"
    $swapFields = $m[$swapIndex] -split ','
    Set-TraceField $m $pollIndex 5 ([string]([long]$swapFields[6] - 5))
    Set-TraceField $m $inputIndex 5 ([string]([long]$swapFields[6] - 1))
    Write-TraceCsv $m
    Check-TraceCsv 't02-input-before-swap' 'T02' 4 'TraceFrameOverlap'
    $m = Copy-TraceRows $t02.Lines
    $swapIndex = Find-TraceRow $m "$traceRun,2,1,Swap,*"
    $receiptIndex = Find-TraceRow $m "$traceRun,2,1,Receipt,*"
    $receiptFields = $m[$receiptIndex] -split ','
    $lateBegin = [long]$receiptFields[6] - 10
    Set-TraceField $m $swapIndex 5 ([string]$lateBegin)
    Set-TraceField $m $swapIndex 6 ([string]($lateBegin + 5))
    Set-TraceField $m $swapIndex 10 ([string]($lateBegin + 5))
    Write-TraceCsv $m
    Check-TraceCsv 't02-swap-before-receipt' 'T02' 4 'TraceSwapOrder'
    # M6 first-frame capture: frame 1 is captured before its own swap and only frame 1 and the last frame
    # carry a Capture span.
    $m = Copy-TraceRows $t02.Lines
    Write-TraceCsv (Remove-TraceRows $m "$traceRun,1,1,Capture,*")
    Check-TraceCsv 't02-missing-first-capture' 'T02' 4 'TraceCapture'
    $m = Copy-TraceRows $t02.Lines
    $captureIndex = Find-TraceRow $m "$traceRun,1,1,Capture,*"
    $swapIndex = Find-TraceRow $m "$traceRun,1,1,Swap,*"
    $swapFields = $m[$swapIndex] -split ','
    Set-TraceField $m $captureIndex 6 ([string]([long]$swapFields[5] + 10))
    Write-TraceCsv $m
    Check-TraceCsv 't02-first-capture-order' 'T02' 4 'TraceCaptureOrder'
    $m = Copy-TraceRows $t02.Lines
    Write-TraceCsv (Remove-TraceRows $m "$traceRun,4,1,Capture,*")
    Check-TraceCsv 't02-missing-last-capture' 'T02' 4 'TraceCapture'
    $m = Copy-TraceRows $t02.Lines
    $swapIndex = Find-TraceRow $m "$traceRun,1,1,Swap,*"
    Set-TraceField $m $swapIndex 7 ''
    Write-TraceCsv $m
    Check-TraceCsv 't02-swap-reason-empty' 'T02' 4 'TraceSwapReason'
    $m = Copy-TraceRows $t02.Lines
    Write-TraceCsv (Remove-TraceRows $m "$traceRun,3,1,Swap,*")
    Check-TraceCsv 't02-missing-swap' 'T02' 4 'TraceStage'
    $m = Copy-TraceRows $t02.Lines
    $m.Add((@($traceRun, 5, 1, 'Poll', 'main', 9999999, 9999999, '', '', '', '', '', '', '') -join ','))
    Write-TraceCsv $m
    Check-TraceCsv 't02-extra-frame' 'T02' 4 'TraceExtraFrame'
    $m = Copy-TraceRows $t02.Lines
    $m[1] = $m[1].Replace("$traceRun,", 'other-run,')
    Write-TraceCsv $m
    Check-TraceCsv 't02-run-id' 'T02' 4 'TraceRunId'
    $m = Copy-TraceRows $t02.Lines
    $worldIndex = Find-TraceRow $m "$traceRun,2,1,World,*"
    $fields = $m[$worldIndex] -split ','
    Set-TraceField $m $worldIndex 6 ([string]([long]$fields[5] - 1))
    Write-TraceCsv $m
    Check-TraceCsv 't02-bad-time' 'T02' 4 'TraceTime'
    $m = Copy-TraceRows $t02.Lines
    $m = Remove-TraceRows $m "$traceRun,2,*"
    $m.Insert((Find-TraceRow $m "$traceRun,3,*"), (@($traceRun, 2, 0, 'Frame', '', '', '', '', '', '', '', '', '', '') -join ','))
    Write-TraceCsv $m
    Check-TraceCsv 't02-frame-row' 'T02' 4 'TraceFrameRow'
    $m = Copy-TraceRows $t02.Lines
    $lateIndex = Find-TraceRow $m "$traceRun,2,1,Swap,*"
    $lateRow = $m[$lateIndex]
    $m.RemoveAt($lateIndex)
    $m.Insert((Find-TraceRow $m "$traceRun,4,*"), $lateRow)
    Write-TraceCsv $m
    Check-TraceCsv 't02-row-order' 'T02' 4 'TraceRowOrder'
    $m = Copy-TraceRows $t02.Lines
    $m[0] = 'runId,frameId,viewId,stage,thread,beginNs,endNs,waitReason,gpuDurationNs,readAtFrame,displayTimeNs,pass,gpuStatus,reason,extra'
    Write-TraceCsv $m
    Check-TraceCsv 't02-header' 'T02' 4 'TraceHeader'
    Write-TraceCsv $t02.Lines
    [IO.File]::SetLastWriteTimeUtc($tracePath, $traceStart.AddSeconds(-60))
    Check-TraceCsv 't02-stale' 'T02' 4 'StaleTrace'
    Remove-Item -LiteralPath $tracePath -Force
    Check-TraceCsv 't02-missing-file' 'T02' 4 'MissingTrace'

    # T03 mutations.
    Write-TraceCsv (Remove-TraceRows $t03.Lines "*,GpuPass,GPU,*,VFX,*")
    Check-TraceCsv 't03-missing-vfx' 'T03' 4 'TraceGpuPass'
    $m = Copy-TraceRows $t03.Lines
    $readyIndex = Find-TraceRow $m "$traceRun,2,1,GpuPass,GPU,*,Ready,*"
    Set-TraceField $m $readyIndex 9 '1'
    Write-TraceCsv $m
    Check-TraceCsv 't03-read-at-early' 'T03' 4 'TraceGpuReadAt'
    $m = Copy-TraceRows $t03.Lines
    $readyIndex = Find-TraceRow $m "$traceRun,2,1,GpuPass,GPU,*,Ready,*"
    Set-TraceField $m $readyIndex 8 ''
    Write-TraceCsv $m
    Check-TraceCsv 't03-ready-empty-duration' 'T03' 4 'TraceGpuDuration'
    $m = Copy-TraceRows $t03.Lines
    $readyIndex = Find-TraceRow $m "$traceRun,2,1,GpuPass,GPU,*,Ready,*"
    Set-TraceField $m $readyIndex 8 '0'
    Write-TraceCsv $m
    Check-TraceCsv 't03-ready-zero-duration' 'T03' 4 'TraceGpuDuration'
    $m = Copy-TraceRows $t03.Lines
    $missingIndex = Find-TraceRow $m "$traceRun,3,1,GpuPass,GPU,*,Missing,*"
    Set-TraceField $m $missingIndex 8 '123'
    Write-TraceCsv $m
    Check-TraceCsv 't03-missing-with-duration' 'T03' 4 'TraceGpuDuration'
    $m = Copy-TraceRows $t03.Lines
    $missingIndex = Find-TraceRow $m "$traceRun,3,1,GpuPass,GPU,*,Missing,*"
    Set-TraceField $m $missingIndex 13 ''
    Write-TraceCsv $m
    Check-TraceCsv 't03-missing-empty-reason' 'T03' 4 'TraceGpuReason'
    $m = Copy-TraceRows $t03.Lines
    $vfxIndex = Find-TraceRow $m "$traceRun,2,1,GpuPass,GPU,*,VFX,*"
    $m.Insert($vfxIndex + 1, $m[$vfxIndex])
    Write-TraceCsv $m
    Check-TraceCsv 't03-duplicate-pass' 'T03' 4 'TraceGpuDuplicate'
    $m = Copy-TraceRows $t03.Lines
    $swapIndex = Find-TraceRow $m "$traceRun,2,1,Swap,*"
    $swapRow = $m[$swapIndex]
    $m.RemoveAt($swapIndex)
    $m.Insert((Find-TraceRow $m "$traceRun,2,1,GpuPass,GPU,*,VFX,*") + 1, $swapRow)
    Write-TraceCsv $m
    Check-TraceCsv 't03-span-after-gpu' 'T03' 4 'TraceRowOrder'
    $m = Copy-TraceRows $t03.Lines
    $readyIndex = Find-TraceRow $m "$traceRun,2,1,GpuPass,GPU,*,Ready,*"
    Set-TraceField $m $readyIndex 4 'main'
    Write-TraceCsv $m
    Check-TraceCsv 't03-gpu-thread' 'T03' 4 'TraceGpuThread'
    $m = Copy-TraceRows $t03.Lines
    $readyIndex = Find-TraceRow $m "$traceRun,2,1,GpuPass,GPU,*,Ready,*"
    Set-TraceField $m $readyIndex 12 'Pending'
    Write-TraceCsv $m
    Check-TraceCsv 't03-bad-status' 'T03' 4 'TraceGpuStatus'
    $m = Copy-TraceRows $t03.Lines
    $receiptIndex = Find-TraceRow $m "$traceRun,1,1,Receipt,*"
    $receiptFields = $m[$receiptIndex] -split ','
    $earlyCapture = @($traceRun, 1, 1, 'Capture', 'main', $receiptFields[6], ([long]$receiptFields[6] + 10), '', '', '', '', '', '', '') -join ','
    $m.Insert($receiptIndex + 1, $earlyCapture)
    Write-TraceCsv $m
    Check-TraceCsv 't03-first-capture' 'T03' 4 'TraceCapture'
    Write-TraceCsv $t03.Lines
    Check-TraceCsv 't03-as-t02' 'T02' 4 'TraceUnexpectedGpu'

    # Stdout summary tests.
    function Write-TraceStdout([string]$CaseId, $Stats, [string]$ConfigLine = '', [string]$TraceLine = '', [string]$ExportLine = '') {
        $mode = if ($CaseId -eq 'T02') { 'cpu' } else { 'gpu' }
        $fixture = if ($CaseId -eq 'T02') { 'editor' } else { 'pressure' }
        if (!$ConfigLine) { $ConfigLine = "FrameConfig requested=single effective=single sampling=exact trace=$mode backend=OpenGL contextOwner=main fixture=$fixture" }
        if (!$TraceLine) { $TraceLine = "FrameTrace runId=$traceRun mode=$mode frames=$($Stats.Frames) spans=$($Stats.Spans) gpu=$($Stats.Gpu) ready=$($Stats.Ready) missing=$($Stats.Missing) pending=0 duplicate=0 unknown=0 expired=0 invalid=0 runMismatch=0 pendingLimit=0 spanLimit=0 gpuLimit=0 frameEvictions=0 exportErrors=0" }
        if (!$ExportLine) { $ExportLine = "FrameTraceExport path=out/frame-trace.csv ok=yes rows=$($Stats.Rows)" }
        $text = "FrameRun runId=$traceRun execution=single`n$ConfigLine`n$TraceLine`n$ExportLine`n"
        [IO.File]::WriteAllText($traceStdout, $text, [Text.UTF8Encoding]::new($false))
    }
    function Check-TraceSummary([string]$Name, [string]$CaseId, $Stats, [string]$Expected) {
        $mode = if ($CaseId -eq 'T02') { 'cpu' } else { 'gpu' }
        $fixture = if ($CaseId -eq 'T02') { 'editor' } else { 'pressure' }
        $actual = Test-FrameTraceSummary -Stdout $traceStdout -RunId $traceRun -Mode $mode -Fixture $fixture -ExpectedFrames $Stats.Frames -ExpectedSpans $Stats.Spans -ExpectedGpu $Stats.Gpu -ExpectedReady $Stats.Ready -ExpectedMissing $Stats.Missing -ExpectedRows $Stats.Rows
        if ($actual.Code -ne $Expected) { throw "TraceSummary $Name expected $Expected, got $($actual.Code) ($($actual.Detail))" }
        Write-Host "FrameTraceSummary case=$Name passed=yes"
    }
    $t02Summary = [pscustomobject]@{ Frames = 4; Spans = $t02.Spans; Gpu = 0; Ready = 0; Missing = 0; Rows = $t02.Rows }
    $t03Summary = [pscustomobject]@{ Frames = 4; Spans = $t03.Spans; Gpu = $t03.Gpu; Ready = $t03.Ready; Missing = $t03.Missing; Rows = $t03.Rows }
    $t02BaseTrace = "FrameTrace runId=$traceRun mode=cpu frames=4 spans=$($t02.Spans) gpu=0 ready=0 missing=0 pending=0 duplicate=0 unknown=0 expired=0 invalid=0 runMismatch=0 pendingLimit=0 spanLimit=0 gpuLimit=0 frameEvictions=0 exportErrors=0"
    $t03BaseTrace = "FrameTrace runId=$traceRun mode=gpu frames=4 spans=$($t03.Spans) gpu=$($t03.Gpu) ready=$($t03.Ready) missing=$($t03.Missing) pending=0 duplicate=0 unknown=0 expired=0 invalid=0 runMismatch=0 pendingLimit=0 spanLimit=0 gpuLimit=0 frameEvictions=0 exportErrors=0"

    Write-TraceStdout 'T02' $t02Summary
    Check-TraceSummary 't02-complete' 'T02' $t02Summary 'Ok'
    Write-TraceStdout 'T03' $t03Summary
    Check-TraceSummary 't03-complete' 'T03' $t03Summary 'Ok'
    Write-TraceStdout 'T02' $t02Summary -TraceLine ($t02BaseTrace.Replace('pending=0', 'pending=1'))
    Check-TraceSummary 'pending-nonzero' 'T02' $t02Summary 'TraceSummaryPending'
    Write-TraceStdout 'T02' $t02Summary -TraceLine ($t02BaseTrace.Replace('exportErrors=0', 'exportErrors=2'))
    Check-TraceSummary 'export-errors' 'T02' $t02Summary 'TraceSummaryCounter'
    Write-TraceStdout 'T02' $t02Summary -TraceLine ($t02BaseTrace.Replace('duplicate=0', 'duplicate=1'))
    Check-TraceSummary 'duplicate-counter' 'T02' $t02Summary 'TraceSummaryCounter'
    Write-TraceStdout 'T02' $t02Summary -TraceLine ($t02BaseTrace.Replace('frames=4', 'frames=5'))
    Check-TraceSummary 'frame-count' 'T02' $t02Summary 'TraceSummaryCount'
    Write-TraceStdout 'T02' $t02Summary -TraceLine ($t02BaseTrace.Replace('spans=', 'spans=1'))
    Check-TraceSummary 'span-count' 'T02' $t02Summary 'TraceSummaryCount'
    Write-TraceStdout 'T02' $t02Summary -TraceLine ($t02BaseTrace.Replace('mode=cpu', 'mode=gpu'))
    Check-TraceSummary 'mode-mismatch' 'T02' $t02Summary 'TraceSummaryMode'
    Write-TraceStdout 'T02' $t02Summary -TraceLine ($t02BaseTrace.Replace("runId=$traceRun", 'runId=other'))
    Check-TraceSummary 'runid-mismatch' 'T02' $t02Summary 'TraceSummaryRunId'
    Write-TraceStdout 'T02' $t02Summary -TraceLine 'FrameCheck id=T02 case=trace execution=single passed=yes'
    Check-TraceSummary 'missing-trace-line' 'T02' $t02Summary 'TraceSummaryMalformed'
    Write-TraceStdout 'T02' $t02Summary -ConfigLine 'FrameConfig requested=single effective=single sampling=exact trace=gpu backend=OpenGL contextOwner=main fixture=editor'
    Check-TraceSummary 'config-trace' 'T02' $t02Summary 'TraceConfig'
    Write-TraceStdout 'T02' $t02Summary -ConfigLine 'FrameConfig requested=single effective=single sampling=exact trace=cpu backend=OpenGL contextOwner=main fixture=pressure'
    Check-TraceSummary 'config-fixture' 'T02' $t02Summary 'TraceConfig'
    Write-TraceStdout 'T02' $t02Summary -ExportLine 'FrameTraceExport path=out/frame-trace.csv ok=no rows=0'
    Check-TraceSummary 'export-failed' 'T02' $t02Summary 'TraceExportFailed'
    Write-TraceStdout 'T02' $t02Summary -ExportLine "FrameTraceExport path=out/frame-trace.csv ok=yes rows=$($t02.Rows - 1)"
    Check-TraceSummary 'export-rows' 'T02' $t02Summary 'TraceExportRows'
    Write-TraceStdout 'T02' $t02Summary -ExportLine 'FrameTraceExport path=out/other.csv ok=yes rows=1'
    Check-TraceSummary 'export-path' 'T02' $t02Summary 'TraceExport'
    Write-TraceStdout 'T02' $t02Summary -ExportLine 'FrameCheck id=T02 case=trace execution=single passed=yes'
    Check-TraceSummary 'missing-export-line' 'T02' $t02Summary 'TraceExport'

    # Subcheck tests.
    function Write-Subchecks([string[]]$Lines) {
        [IO.File]::WriteAllText($traceStdout, (($Lines -join "`n") + "`n"), [Text.UTF8Encoding]::new($false))
    }
    function Check-Subchecks([string]$Name, [string]$CaseId, [string[]]$Required, [string]$Expected, [switch]$Filtered) {
        $actual = Test-FrameSubchecks -Stdout $traceStdout -CaseId $CaseId -Required $Required -Filtered:$Filtered
        if ($actual.Code -ne $Expected) { throw "Subchecks $Name expected $Expected, got $($actual.Code) ($($actual.Detail))" }
        Write-Host "FrameSubcheck case=$Name passed=yes"
    }
    Write-Subchecks @('FrameSubcheck id=T02 sub=last-back passed=yes')
    Check-Subchecks 't02-last-back' 'T02' @('last-back') 'Ok'
    Write-Subchecks @('FrameSubcheck id=T03 sub=mixed-clock passed=yes')
    Check-Subchecks 't03-mixed-clock' 'T03' @('mixed-clock') 'Ok'
    Write-Subchecks @('FrameSubcheck id=T02 sub=last-back passed=yes')
    Check-Subchecks 'missing-subcheck' 'T02' @('last-back', 'other') 'TraceSubcheckMissing'
    Write-Subchecks @('FrameSubcheck id=T02 sub=last-back passed=no')
    Check-Subchecks 'failed-subcheck' 'T02' @('last-back') 'TraceSubcheckFailed'
    Write-Subchecks @('FrameSubcheck id=T02 sub=last-back passed=yes', 'FrameSubcheck id=T02 sub=last-back passed=yes')
    Check-Subchecks 'duplicate-subcheck' 'T02' @('last-back') 'TraceSubcheckDuplicate'
    Write-Subchecks @('FrameSubcheck id=T03 sub=mixed-clock passed=yes')
    Check-Subchecks 'foreign-subcheck' 'T02' @('last-back') 'TraceSubcheckForeign'
    Write-Subchecks @('FrameSubcheck id=T02 sub=last-back passed=maybe')
    Check-Subchecks 'malformed-subcheck' 'T02' @('last-back') 'TraceSubcheckMalformed'
    Write-Subchecks @()
    Check-Subchecks 'no-subchecks' 'T02' @('last-back') 'TraceSubcheckMissing'
    Write-Subchecks @('FrameSubcheck id=T02 sub=last-back passed=yes', 'FrameSubcheck id=T02 sub=other passed=no')
    Check-Subchecks 'filtered-ignores-other' 'T02' @('last-back') 'Ok' -Filtered
    Check-Subchecks 'unfiltered-fails-other' 'T02' @('last-back') 'TraceSubcheckFailed'
    Write-Subchecks @('FrameSubcheck id=T02 sub=last-back passed=yes', 'FrameSubcheck id=T02 sub=other passed=yes')
    Check-Subchecks 'unfiltered-all-pass' 'T02' @('last-back') 'Ok'
} finally {
    foreach ($file in Get-ChildItem -LiteralPath $fixtureRoot -File) {
        Remove-Item -LiteralPath $file.FullName
    }
    Remove-Item -LiteralPath $fixtureRoot
}
exit 0
