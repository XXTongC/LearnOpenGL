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
} finally {
    foreach ($file in Get-ChildItem -LiteralPath $fixtureRoot -File) {
        Remove-Item -LiteralPath $file.FullName
    }
    Remove-Item -LiteralPath $fixtureRoot
}
