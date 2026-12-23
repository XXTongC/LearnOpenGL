function Test-FrameEvidence {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory)][string]$RunId,
        [Parameter(Mandatory)][ValidateSet('single','threaded')][string]$Execution,
        [Parameter(Mandatory)][datetime]$StartedUtc,
        [Parameter(Mandatory)][int]$ExitCode,
        [Parameter(Mandatory)][string]$Stdout,
        [Parameter(Mandatory)][string]$Stderr,
        [string]$Capture,
        [Parameter(Mandatory)][string[]]$RequiredChecks
    )
    function Result([string]$Code, [string]$Detail = '') {
        [pscustomobject]@{ Code = $Code; Detail = $Detail }
    }
    if ($ExitCode -ne 0) { return (Result 'ProcessFailure' "$ExitCode") }
    foreach ($path in @($Stdout, $Stderr)) {
        if (!(Test-Path -LiteralPath $path -PathType Leaf)) { return (Result 'MissingLog' $path) }
        if ((Get-Item -LiteralPath $path).LastWriteTimeUtc -lt $StartedUtc) {
            return (Result 'StaleLog' $path)
        }
    }
    if ((Get-Item -LiteralPath $Stderr).Length -ne 0) { return (Result 'UnexpectedStderr') }
    $lines = @(Get-Content -LiteralPath $Stdout -Encoding UTF8)
    if ($lines -match '^(?:GL_INVALID_[A-Z_]+|GL_OUT_OF_MEMORY|UNKNOWN_ERROR)$') {
        return (Result 'GraphicsError')
    }
    $runLines = @($lines | Where-Object { $_ -like 'FrameRun *' })
    if ($runLines.Count -ne 1 -or $runLines[0] -cne "FrameRun runId=$RunId execution=$Execution") {
        return (Result 'WrongRun')
    }
    $seen = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
    foreach ($line in $lines) {
        if (!$line.StartsWith('FrameCheck ')) { continue }
        # case ids may be slash-separated (T04/time/clocks, T05/time/samples, T06/time/meteor)
        if ($line -cnotmatch '^FrameCheck id=(T[0-9]{2}) case=([a-z0-9/-]+) execution=(single|threaded) passed=(yes|no)$') {
            return (Result 'MalformedCheck' $line)
        }
        $key = "$($Matches[1])/$($Matches[2])"
        if ($Matches[3] -cne $Execution) { return (Result 'WrongRun' $line) }
        if (!$seen.Add($key)) { return (Result 'DuplicateCheck' $key) }
        if ($Matches[4] -cne 'yes') { return (Result 'FailedCheck' $key) }
    }
    foreach ($check in $RequiredChecks) {
        if (!$seen.Contains($check)) { return (Result 'MissingCheck' $check) }
    }
    if ($Capture) {
        if (!(Test-Path -LiteralPath $Capture -PathType Leaf)) { return (Result 'MissingCapture' $Capture) }
        $file = Get-Item -LiteralPath $Capture
        if ($file.LastWriteTimeUtc -lt $StartedUtc) { return (Result 'StaleCapture' $Capture) }
        # The engine writes a P6 header with LF delimiters and tightly packed RGB8.
        # Read only the bounded header and validate length without copying the image.
        $stream = [IO.File]::OpenRead($file.FullName)
        try {
            $header = New-Object System.Collections.Generic.List[byte]
            $newlines = 0
            while ($header.Count -lt 128 -and $newlines -lt 3) {
                $byte = $stream.ReadByte()
                if ($byte -eq -1) { break }
                $header.Add([byte]$byte)
                if ($byte -eq 10) { $newlines++ }
            }
            $value = [Text.Encoding]::ASCII.GetString($header.ToArray())
            if ($value -cnotmatch '^P6\r?\n([1-9][0-9]{0,4}) ([1-9][0-9]{0,4})\r?\n255\r?\n$') {
                return (Result 'InvalidCapture' 'header')
            }
            $payloadSize = [long]$Matches[1] * [long]$Matches[2] * 3
            if ($stream.Length -ne $header.Count + $payloadSize) {
                return (Result 'InvalidCapture' 'RGB8 length')
            }
        } finally {
            $stream.Dispose()
        }
    }
    return (Result 'Ok')
}
function Test-FrameBoundaries {
    param([string]$Path, [datetime]$StartedUtc, [int]$ExpectedFrames)
    function BoundaryResult([string]$Code, [string]$Detail = '') {
        [pscustomobject]@{ Code = $Code; Detail = $Detail }
    }
    if (!(Test-Path -LiteralPath $Path -PathType Leaf)) { return (BoundaryResult 'MissingBoundaries') }
    if ((Get-Item -LiteralPath $Path).LastWriteTimeUtc -lt $StartedUtc) { return (BoundaryResult 'StaleBoundaries') }
    $rows = @(Import-Csv -LiteralPath $Path)
    if ($rows.Count -ne $ExpectedFrames) { return (BoundaryResult 'WrongBoundaryCount' "$($rows.Count)") }
    [long]$previousSwap = 0
    for ($i = 0; $i -lt $rows.Count; ++$i) {
        $row = $rows[$i]
        [long]$begin = 0; [long]$draw = 0; [long]$swap = 0; [long]$interval = 0
        if ($row.frameId -cne [string]($i+1) -or ![long]::TryParse($row.beginNs, [ref]$begin) -or
            ![long]::TryParse($row.drawDoneNs, [ref]$draw) -or ![long]::TryParse($row.swapReturnedNs, [ref]$swap) -or
            $begin -le 0 -or $begin -lt $previousSwap -or $draw -lt $begin -or $swap -lt $draw) {
            return (BoundaryResult 'InvalidBoundary' "frame $($i+1)")
        }
        if ($i -eq 0) {
            if ($row.intervalNs -ne '') { return (BoundaryResult 'InvalidBoundary' 'first interval') }
        } elseif (![long]::TryParse($row.intervalNs,[ref]$interval) -or $interval -le 0 -or $interval -ne $swap - $previousSwap) {
            return (BoundaryResult 'InvalidBoundary' "interval $($i+1)")
        }
        $previousSwap = $swap
    }
    return (BoundaryResult 'Ok')
}
Export-ModuleMember -Function Test-FrameEvidence, Test-FrameBoundaries
