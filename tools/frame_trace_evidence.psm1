# Evidence validators for the M1 frame trace (T02 CPU order trace, T03 late GPU trace).
# Every function is pure: it reads files/stdout and returns
# [pscustomobject]@{ Code = 'Ok' | '<FailureCode>'; Detail = '...' }.
#
# M6 frame-end order: each frame k owns every span it produces and ends with its own Swap(k):
#   Poll(k) .. InputBatch(k) .. World(k) .. Extract(k) .. Publish(k) .. Prepare(k) .. UI(k) .. Receipt(k)
#   [Capture(k)] Swap(k)
# Swap(k) happens at the end of frame k, after Receipt(k) and after Capture(k) when frame k is captured.
# Captured frames: T02 captures frame 1 and the last frame; T03 captures the last frame only.
# Every span of frame k+1 starts after Swap(k) returned. The cross-frame rules enforced below are:
#   Poll(k).begin >= Receipt(k-1).end
#   first non-Poll span of frame k .begin >= Swap(k-1).end
#   Poll(k).begin >= Swap(k-1).end      (the next frame starts only after the previous swap returned)
#   Swap(k).begin >= Receipt(k).end     (and >= Capture(k).end when frame k is captured)
# Frame 1's first span is Poll and is the earliest span of the run.

function ConvertTo-TraceTokenMap {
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

function Test-FrameTraceCsv {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory)][string]$Path,
        [Parameter(Mandatory)][string]$RunId,
        [Parameter(Mandatory)][ValidateSet('T02', 'T03')][string]$CaseId,
        [Parameter(Mandatory)][int]$ExpectedFrames,
        [Parameter(Mandatory)][datetime]$StartedUtc
    )
    function Result([string]$Code, [string]$Detail = '', $Stats = $null) {
        [pscustomobject]@{ Code = $Code; Detail = $Detail; Stats = $Stats }
    }
    $expectedHeader = 'runId,frameId,viewId,stage,thread,beginNs,endNs,waitReason,gpuDurationNs,readAtFrame,displayTimeNs,pass,gpuStatus,reason'
    if (!(Test-Path -LiteralPath $Path -PathType Leaf)) { return (Result 'MissingTrace' $Path) }
    if ((Get-Item -LiteralPath $Path).LastWriteTimeUtc -lt $StartedUtc.ToUniversalTime()) {
        return (Result 'StaleTrace' $Path)
    }
    $header = Get-Content -LiteralPath $Path -Encoding UTF8 -TotalCount 1
    if ($header -cne $expectedHeader) { return (Result 'TraceHeader' $header) }
    $rows = @(Import-Csv -LiteralPath $Path -Encoding UTF8)
    if ($rows.Count -eq 0) { return (Result 'TraceEmpty') }

    $requiredStages = @('Poll', 'InputBatch', 'World', 'Extract', 'Publish', 'Prepare', 'UI', 'Receipt', 'Swap')
    $optionalStages = @('AcquireWait', 'ConsumeWait', 'Encode', 'Execute', 'PageWait')
    $allStages = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
    foreach ($stage in ($requiredStages + $optionalStages + @('Capture'))) { $null = $allStages.Add($stage) }

    $frames = @{}
    $frameOrder = [System.Collections.Generic.List[int]]::new()
    $currentFrame = 0
    $spanRows = 0
    $gpuRows = 0
    $totalRows = 0
    $ready = 0
    $missing = 0
    $firstSpanRow = $null
    $minSpanBegin = $null
    $minSpanBeginFrame = 0

    for ($index = 0; $index -lt $rows.Count; ++$index) {
        $row = $rows[$index]
        $lineNo = $index + 2
        $totalRows++
        if ($row.runId -cne $RunId) { return (Result 'TraceRunId' "line=$lineNo") }
        [long]$frameId = 0
        if (![long]::TryParse($row.frameId, [ref]$frameId) -or $frameId -le 0) {
            return (Result 'TraceFrameId' "line=$lineNo")
        }
        if ($frameId -gt $ExpectedFrames) { return (Result 'TraceExtraFrame' "frame=$frameId") }
        if ($frameId -lt $currentFrame) { return (Result 'TraceRowOrder' "frame=$frameId after $currentFrame") }
        if ($frameId -ne $currentFrame) {
            if ($frameId -ne $currentFrame + 1) {
                return (Result 'TraceMissingFrame' "frame=$frameId after $currentFrame")
            }
            $currentFrame = $frameId
            $state = [pscustomobject]@{
                FrameId = $frameId
                Stages = @{}
                SpanRows = 0
                GpuRows = 0
                Ready = 0
                Missing = 0
                HasVfx = $false
                HasGeneric = $false
                GpuKeys = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
                FirstSpanBegin = $null
                FirstNonPollBegin = $null
                LastSpanBegin = $null
                PollBegin = $null
                ReceiptEnd = $null
                SwapBegin = $null
                SwapEnd = $null
                CaptureEnd = $null
                SwapReason = ''
                FrameRow = $false
                SawGpu = $false
            }
            $frames["$frameId"] = $state
            $frameOrder.Add([int]$frameId)
        }
        $state = $frames["$currentFrame"]
        $stage = $row.stage

        if ($stage -ceq 'Frame') {
            if ($state.SpanRows -ne 0 -or $state.GpuRows -ne 0 -or $state.FrameRow) {
                return (Result 'TraceFrameRow' "frame=$frameId")
            }
            if ($row.viewId -cne '0') { return (Result 'TraceFrameRow' "frame=$frameId viewId") }
            foreach ($field in 'thread', 'beginNs', 'endNs', 'waitReason', 'gpuDurationNs', 'readAtFrame', 'displayTimeNs', 'pass', 'gpuStatus', 'reason') {
                if ($row.$field -ne '') { return (Result 'TraceFrameRow' "frame=$frameId field=$field") }
            }
            $state.FrameRow = $true
            continue
        }

        if ($stage -ceq 'GpuPass') {
            if ($CaseId -ceq 'T02') { return (Result 'TraceUnexpectedGpu' "frame=$frameId line=$lineNo") }
            $state.SawGpu = $true
            $state.GpuRows++
            $gpuRows++
            if ($row.viewId -cne '1') { return (Result 'TraceGpuView' "frame=$frameId") }
            if ($row.thread -cne 'GPU') { return (Result 'TraceGpuThread' "frame=$frameId") }
            $passName = $row.pass
            if ($passName -eq '') { return (Result 'TraceGpuPass' "frame=$frameId empty pass") }
            if (!$state.GpuKeys.Add("$($row.viewId)|$passName")) {
                return (Result 'TraceGpuDuplicate' "frame=$frameId pass=$passName")
            }
            if ($passName -ceq 'VFX') { $state.HasVfx = $true } else { $state.HasGeneric = $true }
            $status = $row.gpuStatus
            if ($status -ceq 'Ready') {
                [long]$duration = 0
                if (![long]::TryParse($row.gpuDurationNs, [ref]$duration) -or $duration -le 0) {
                    return (Result 'TraceGpuDuration' "frame=$frameId pass=$passName ready")
                }
                [long]$readAt = 0
                if (![long]::TryParse($row.readAtFrame, [ref]$readAt) -or $readAt -lt $frameId) {
                    return (Result 'TraceGpuReadAt' "frame=$frameId pass=$passName")
                }
                $state.Ready++
                $ready++
            } elseif ($status -ceq 'Missing') {
                if ($row.gpuDurationNs -ne '') {
                    return (Result 'TraceGpuDuration' "frame=$frameId pass=$passName missing")
                }
                if ($row.reason -eq '') { return (Result 'TraceGpuReason' "frame=$frameId pass=$passName") }
                if ($row.readAtFrame -ne '') {
                    [long]$readAt = 0
                    if (![long]::TryParse($row.readAtFrame, [ref]$readAt) -or $readAt -lt 0) {
                        return (Result 'TraceGpuReadAt' "frame=$frameId pass=$passName")
                    }
                }
                $state.Missing++
                $missing++
            } else {
                return (Result 'TraceGpuStatus' "frame=$frameId pass=$passName status=$status")
            }
            continue
        }

        # Span row.
        if ($state.SawGpu) { return (Result 'TraceRowOrder' "span after GPU frame=$frameId") }
        if (!$allStages.Contains($stage)) { return (Result 'TraceStage' "frame=$frameId stage=$stage") }
        if ($row.viewId -cne '1') { return (Result 'TraceSpanView' "frame=$frameId stage=$stage") }
        if ($row.thread -cne 'main') { return (Result 'TraceSpanThread' "frame=$frameId stage=$stage") }
        foreach ($field in 'gpuDurationNs', 'readAtFrame', 'pass', 'gpuStatus', 'reason') {
            if ($row.$field -ne '') { return (Result 'TraceSpanField' "frame=$frameId stage=$stage field=$field") }
        }
        [long]$begin = 0
        [long]$end = 0
        if (![long]::TryParse($row.beginNs, [ref]$begin) -or ![long]::TryParse($row.endNs, [ref]$end)) {
            return (Result 'TraceTime' "frame=$frameId stage=$stage parse")
        }
        if ($begin -le 0) { return (Result 'TraceTime' "frame=$frameId stage=$stage begin") }
        if ($end -lt $begin) { return (Result 'TraceTime' "frame=$frameId stage=$stage end") }
        if ($null -ne $state.LastSpanBegin -and $begin -lt $state.LastSpanBegin) {
            return (Result 'TraceSpanOrder' "frame=$frameId stage=$stage")
        }
        $state.LastSpanBegin = $begin
        if ($null -eq $state.FirstSpanBegin) { $state.FirstSpanBegin = $begin }
        if ($stage -cne 'Poll' -and ($null -eq $state.FirstNonPollBegin -or $begin -lt $state.FirstNonPollBegin)) {
            $state.FirstNonPollBegin = $begin
        }

        $count = 0
        if ($state.Stages.ContainsKey($stage)) { $count = $state.Stages[$stage] }
        if ($count -ge 1) { return (Result 'TraceDuplicateStage' "frame=$frameId stage=$stage") }
        $state.Stages[$stage] = $count + 1

        if ($stage -ceq 'Swap') {
            if ($row.waitReason -eq '') { return (Result 'TraceSwapReason' "frame=$frameId") }
            if ($row.displayTimeNs -eq '') { return (Result 'TraceDisplayTime' "frame=$frameId swap missing") }
            [long]$display = 0
            if (![long]::TryParse($row.displayTimeNs, [ref]$display) -or $display -ne $end) {
                return (Result 'TraceDisplayTime' "frame=$frameId swap")
            }
            $state.SwapBegin = $begin
            $state.SwapEnd = $end
            $state.SwapReason = $row.waitReason
        }
        if ($stage -ceq 'Poll') { $state.PollBegin = $begin }
        if ($stage -ceq 'Receipt') { $state.ReceiptEnd = $end }
        if ($stage -ceq 'Capture') { $state.CaptureEnd = $end }

        $state.SpanRows++
        $spanRows++
        if ($null -eq $firstSpanRow) {
            $firstSpanRow = [pscustomobject]@{ FrameId = $frameId; Stage = $stage; Begin = $begin }
        }
        if ($null -eq $minSpanBegin -or $begin -lt $minSpanBegin) {
            $minSpanBegin = $begin
            $minSpanBeginFrame = $frameId
        }
    }

    if ($frameOrder.Count -ne $ExpectedFrames) {
        return (Result 'TraceMissingFrame' "frames=$($frameOrder.Count) expected=$ExpectedFrames")
    }
    for ($frame = 1; $frame -le $ExpectedFrames; ++$frame) {
        if (!$frames.ContainsKey("$frame")) { return (Result 'TraceMissingFrame' "frame=$frame") }
    }
    if ($CaseId -ceq 'T02' -and $gpuRows -ne 0) { return (Result 'TraceUnexpectedGpu' "gpu=$gpuRows") }
    if ($CaseId -ceq 'T03' -and $ready -le 0) { return (Result 'TraceGpuNoReady' 'no Ready GPU sample') }

    for ($frame = 1; $frame -le $ExpectedFrames; ++$frame) {
        $state = $frames["$frame"]
        if ($state.FrameRow) { return (Result 'TraceFrameRow' "frame=$frame has spans") }
        foreach ($stage in $requiredStages) {
            $count = 0
            if ($state.Stages.ContainsKey($stage)) { $count = $state.Stages[$stage] }
            if ($count -ne 1) { return (Result 'TraceStage' "frame=$frame stage=$stage count=$count") }
        }
        $captureCount = 0
        if ($state.Stages.ContainsKey('Capture')) { $captureCount = $state.Stages['Capture'] }
        # M6: T02 captures frame 1 and the last frame before swapping; T03 captures the last frame only.
        $needsCapture = ($frame -eq $ExpectedFrames) -or ($CaseId -ceq 'T02' -and $frame -eq 1)
        if ($needsCapture) {
            if ($captureCount -ne 1) { return (Result 'TraceCapture' "frame=$frame count=$captureCount") }
            if ($state.CaptureEnd -gt $state.SwapBegin) { return (Result 'TraceCaptureOrder' "frame=$frame") }
        } elseif ($captureCount -ne 0) {
            return (Result 'TraceCapture' "frame=$frame unexpected")
        }
        # Swap(k) is frame k's own frame-end swap; it starts after Receipt(k) (and after Capture(k)
        # when frame k is captured).
        $swapFloor = $state.ReceiptEnd
        if ($state.CaptureEnd -gt $swapFloor) { $swapFloor = $state.CaptureEnd }
        if ($state.SwapBegin -lt $swapFloor) { return (Result 'TraceSwapOrder' "frame=$frame") }
        if ($CaseId -ceq 'T03') {
            if (!$state.HasVfx) { return (Result 'TraceGpuPass' "frame=$frame missing VFX") }
            if (!$state.HasGeneric) { return (Result 'TraceGpuPass' "frame=$frame missing generic pass") }
        }
        if ($frame -ge 2) {
            $previous = $frames["$($frame - 1)"]
            # Frame k only starts after Swap(k-1) returned: Poll(k) and every other span begin at or
            # after the previous swap end; Poll(k) also cannot precede Receipt(k-1).
            if ($state.PollBegin -lt $previous.ReceiptEnd) { return (Result 'TracePollOrder' "frame=$frame") }
            if ($state.FirstNonPollBegin -lt $previous.SwapEnd) { return (Result 'TraceFrameOverlap' "frame=$frame") }
            if ($state.PollBegin -lt $previous.SwapEnd) { return (Result 'TraceSwapPollOrder' "frame=$frame") }
        }
    }

    if ($null -eq $firstSpanRow -or $firstSpanRow.FrameId -ne 1 -or $firstSpanRow.Stage -cne 'Poll') {
        return (Result 'TraceFirstPoll' 'first span is not frame 1 Poll')
    }
    if ($minSpanBeginFrame -ne 1) {
        return (Result 'TraceFirstPoll' "earliest span frame=$minSpanBeginFrame")
    }

    $stats = [pscustomobject]@{
        Frames = $ExpectedFrames
        SpanRows = $spanRows
        GpuRows = $gpuRows
        TotalRows = $totalRows
        Ready = $ready
        Missing = $missing
    }
    return (Result 'Ok' "frames=$ExpectedFrames spans=$spanRows gpu=$gpuRows ready=$ready missing=$missing rows=$totalRows" $stats)
}

function Test-FrameTraceSummary {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory)][string]$Stdout,
        [Parameter(Mandatory)][string]$RunId,
        [Parameter(Mandatory)][ValidateSet('cpu', 'gpu')][string]$Mode,
        [Parameter(Mandatory)][ValidateSet('editor', 'pressure')][string]$Fixture,
        [Parameter(Mandatory)][int]$ExpectedFrames,
        [int]$ExpectedSpans = -1,
        [int]$ExpectedGpu = -1,
        [int]$ExpectedReady = -1,
        [int]$ExpectedMissing = -1,
        [int]$ExpectedRows = -1
    )
    function Result([string]$Code, [string]$Detail = '') {
        [pscustomobject]@{ Code = $Code; Detail = $Detail }
    }
    if (!(Test-Path -LiteralPath $Stdout -PathType Leaf)) { return (Result 'MissingLog' $Stdout) }
    $lines = @(Get-Content -LiteralPath $Stdout -Encoding UTF8)

    $configLines = @($lines | Where-Object { $_.StartsWith('FrameConfig ', [StringComparison]::Ordinal) })
    if ($configLines.Count -ne 1) { return (Result 'TraceConfig' "count=$($configLines.Count)") }
    $config = ConvertTo-TraceTokenMap $configLines[0]
    if ($null -eq $config) { return (Result 'TraceConfig' 'malformed') }
    $expectedConfig = [ordered]@{
        requested = 'single'; effective = 'single'; sampling = 'exact'; trace = $Mode
        backend = 'OpenGL'; contextOwner = 'main'; fixture = $Fixture
    }
    foreach ($key in $expectedConfig.Keys) {
        if (!$config.ContainsKey($key) -or $config[$key] -cne [string]$expectedConfig[$key]) {
            return (Result 'TraceConfig' "$key=$($config[$key])")
        }
    }

    $traceLines = @($lines | Where-Object { $_.StartsWith('FrameTrace ', [StringComparison]::Ordinal) })
    if ($traceLines.Count -ne 1) { return (Result 'TraceSummaryMalformed' "count=$($traceLines.Count)") }
    $trace = ConvertTo-TraceTokenMap $traceLines[0]
    if ($null -eq $trace) { return (Result 'TraceSummaryMalformed' 'malformed') }
    $numericKeys = @('frames', 'spans', 'gpu', 'ready', 'missing', 'pending', 'duplicate', 'unknown', 'expired',
        'invalid', 'runMismatch', 'pendingLimit', 'spanLimit', 'gpuLimit', 'frameEvictions', 'exportErrors')
    $values = @{}
    foreach ($key in $numericKeys) {
        if (!$trace.ContainsKey($key)) { return (Result 'TraceSummaryMalformed' "missing $key") }
        [long]$value = 0
        if (![long]::TryParse($trace[$key], [ref]$value) -or $value -lt 0) {
            return (Result 'TraceSummaryMalformed' "$key=$($trace[$key])")
        }
        $values[$key] = $value
    }
    if (!$trace.ContainsKey('runId') -or $trace['runId'] -cne $RunId) { return (Result 'TraceSummaryRunId' "$($trace['runId'])") }
    if (!$trace.ContainsKey('mode') -or $trace['mode'] -cne $Mode) { return (Result 'TraceSummaryMode' "$($trace['mode'])") }
    if ($values['frames'] -ne $ExpectedFrames) { return (Result 'TraceSummaryCount' "frames=$($values['frames'])") }
    if ($ExpectedSpans -ge 0 -and $values['spans'] -ne $ExpectedSpans) {
        return (Result 'TraceSummaryCount' "spans=$($values['spans']) expected=$ExpectedSpans")
    }
    if ($ExpectedGpu -ge 0 -and $values['gpu'] -ne $ExpectedGpu) {
        return (Result 'TraceSummaryCount' "gpu=$($values['gpu']) expected=$ExpectedGpu")
    }
    if ($ExpectedReady -ge 0 -and $values['ready'] -ne $ExpectedReady) {
        return (Result 'TraceSummaryCount' "ready=$($values['ready']) expected=$ExpectedReady")
    }
    if ($ExpectedMissing -ge 0 -and $values['missing'] -ne $ExpectedMissing) {
        return (Result 'TraceSummaryCount' "missing=$($values['missing']) expected=$ExpectedMissing")
    }
    if ($values['ready'] + $values['missing'] -ne $values['gpu']) {
        return (Result 'TraceSummaryCount' "ready+missing!=$($values['gpu'])")
    }
    if ($values['pending'] -ne 0) { return (Result 'TraceSummaryPending' "pending=$($values['pending'])") }
    foreach ($key in 'duplicate', 'unknown', 'expired', 'invalid', 'runMismatch', 'pendingLimit', 'spanLimit', 'gpuLimit', 'frameEvictions', 'exportErrors') {
        if ($values[$key] -ne 0) { return (Result 'TraceSummaryCounter' "$key=$($values[$key])") }
    }

    $exportLines = @($lines | Where-Object { $_.StartsWith('FrameTraceExport ', [StringComparison]::Ordinal) })
    if ($exportLines.Count -ne 1) { return (Result 'TraceExport' "count=$($exportLines.Count)") }
    $export = ConvertTo-TraceTokenMap $exportLines[0]
    if ($null -eq $export) { return (Result 'TraceExport' 'malformed') }
    if (!$export.ContainsKey('path') -or $export['path'] -cne 'out/frame-trace.csv') {
        return (Result 'TraceExport' "path=$($export['path'])")
    }
    if (!$export.ContainsKey('ok') -or $export['ok'] -cne 'yes') { return (Result 'TraceExportFailed' "ok=$($export['ok'])") }
    [long]$rows = 0
    if (!$export.ContainsKey('rows') -or ![long]::TryParse($export['rows'], [ref]$rows) -or $rows -lt 0) {
        return (Result 'TraceExport' "rows=$($export['rows'])")
    }
    if ($ExpectedRows -ge 0 -and $rows -ne $ExpectedRows) {
        return (Result 'TraceExportRows' "rows=$rows expected=$ExpectedRows")
    }
    return (Result 'Ok' "spans=$($values['spans']) gpu=$($values['gpu']) ready=$($values['ready']) missing=$($values['missing']) rows=$rows")
}

function Test-FrameSubchecks {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory)][string]$Stdout,
        [Parameter(Mandatory)][string]$CaseId,
        [string[]]$Required = @(),
        [switch]$Filtered
    )
    function Result([string]$Code, [string]$Detail = '', $Passed = $null) {
        [pscustomobject]@{ Code = $Code; Detail = $Detail; Passed = $Passed }
    }
    if (!(Test-Path -LiteralPath $Stdout -PathType Leaf)) { return (Result 'MissingLog' $Stdout) }
    $lines = @(Get-Content -LiteralPath $Stdout -Encoding UTF8)
    $seen = [System.Collections.Generic.Dictionary[string, bool]]::new([StringComparer]::Ordinal)
    $order = [System.Collections.Generic.List[string]]::new()
    foreach ($line in $lines) {
        if (!$line.StartsWith('FrameSubcheck ', [StringComparison]::Ordinal)) { continue }
        if ($line -cnotmatch '^FrameSubcheck id=(T[0-9]{2}) sub=([a-z0-9-]+) passed=(yes|no)$') {
            return (Result 'TraceSubcheckMalformed' $line)
        }
        $id = $Matches[1]
        $sub = $Matches[2]
        $passed = $Matches[3] -ceq 'yes'
        if ($id -cne $CaseId) { return (Result 'TraceSubcheckForeign' $line) }
        $key = "$id/$sub"
        if ($seen.ContainsKey($key)) { return (Result 'TraceSubcheckDuplicate' $key) }
        $seen[$key] = $passed
        $order.Add($key)
    }
    if ($Required.Count -eq 0) {
        if ($order.Count -eq 0) { return (Result 'TraceSubcheckMissing' "$CaseId/*") }
        foreach ($key in $order) {
            if (!$seen[$key]) { return (Result 'TraceSubcheckFailed' $key) }
        }
        return (Result 'Ok' ($order -join ',') @($order))
    }
    foreach ($sub in $Required) {
        $key = "$CaseId/$sub"
        if (!$seen.ContainsKey($key)) { return (Result 'TraceSubcheckMissing' $key) }
        if (!$seen[$key]) { return (Result 'TraceSubcheckFailed' $key) }
    }
    if (!$Filtered) {
        foreach ($key in $order) {
            if (!$seen[$key]) { return (Result 'TraceSubcheckFailed' $key) }
        }
    }
    $passedKeys = @($Required | ForEach-Object { "$CaseId/$_" })
    return (Result 'Ok' ($passedKeys -join ',') $passedKeys)
}

Export-ModuleMember -Function Test-FrameTraceCsv, Test-FrameTraceSummary, Test-FrameSubchecks
