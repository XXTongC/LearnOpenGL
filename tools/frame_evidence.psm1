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
        if ($line -cnotmatch '^FrameCheck id=(T[0-9]{2}) case=([a-z0-9-]+) execution=(single|threaded) passed=(yes|no)$') {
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
Export-ModuleMember -Function Test-FrameEvidence
