param([string]$ModulePath = (Join-Path $PSScriptRoot 'scene_evidence.psm1'))
$ErrorActionPreference = 'Stop'
$fixtureRoot = Join-Path ([IO.Path]::GetTempPath()) ('scene-evidence-' + [guid]::NewGuid())
New-Item -ItemType Directory -Path $fixtureRoot | Out-Null
try {
    Import-Module $ModulePath -Force
    $identity = 'fixture-scene'
    $start = [DateTime]::UtcNow.AddSeconds(-1)
    $stdout = Join-Path $fixtureRoot 'stdout.log'
    $stderr = Join-Path $fixtureRoot 'stderr.log'
    [IO.File]::WriteAllText($stderr, '')
    $script:exitCode = 0

    $statsLine = @{
        T07 = 'FrameSceneStats case=freeze nodes=5 frames=2 fullApplies=1 deltaApplies=1 emptyDeltas=0 creates=5 updates=4 removes=0'
        T08 = 'FrameSceneStats case=delta nodes=6 frames=12 fullApplies=2 deltaApplies=10 emptyDeltas=2 creates=13 updates=11 removes=1'
        T09 = 'FrameSceneStats case=idle nodes=128 frames=300 fullApplies=1 deltaApplies=299 emptyDeltas=299 creates=128 updates=0 removes=0'
    }
    $caseName = @{ T07 = 'freeze'; T08 = 'delta'; T09 = 'idle' }
    $extraSubcheck = @{
        T07 = @(); T08 = @('recreate-stable'); T09 = @('idle-leaf-move')
    }
    $legacyLine = 'FrameSceneLegacyCounters worldStage=0,worldPublish=0,worldVersion=0,docFullExport=0'

    function New-SceneLines([string]$CaseId) {
        $lines = @(
            "FrameRun runId=$identity execution=single"
            'FrameConfig requested=single effective=single sampling=exact trace=off backend=OpenGL contextOwner=main fixture=solar'
        )
        foreach ($sub in @(Get-FrameSceneRequiredSubchecks -CaseId $CaseId)) {
            $lines += "FrameSubcheck id=$CaseId sub=$sub passed=yes observed=key=1"
        }
        foreach ($sub in @($extraSubcheck[$CaseId])) {
            $lines += "FrameSubcheck id=$CaseId sub=$sub passed=yes observed=extra=1"
        }
        $lines += $statsLine[$CaseId]
        $lines += $legacyLine
        $lines += "FrameCheck id=$CaseId case=$($caseName[$CaseId]) execution=single passed=yes"
        return $lines
    }
    function Set-Log([string[]]$Lines) {
        [IO.File]::WriteAllText($stdout, (($Lines -join "`n") + "`n"))
    }
    function Check-Case([string]$Name, [string]$CaseId, [string]$ExpectedCode) {
        $actual = Test-FrameSceneCase -CaseId $CaseId -RunId $identity -StartedUtc $start -ExitCode $script:exitCode -Stdout $stdout -Stderr $stderr -Execution 'single'
        if ($actual.Code -cne $ExpectedCode) { throw "$Name expected $ExpectedCode, got $($actual.Code) ($($actual.Detail))" }
        if ($actual.Passed -ne ($ExpectedCode -ceq 'Ok')) { throw "$Name passed flag mismatch" }
        Write-Host "FrameScene case=$Name passed=yes"
    }

    foreach ($caseId in @('T07', 'T08', 'T09')) {
        Set-Log (New-SceneLines $caseId)
        Check-Case "complete-$caseId" $caseId 'Ok'
    }
    # T09 evidence carries one extra passing scenario subcheck (leaf move/rollback).
    $t09 = @(New-SceneLines 'T09')
    $subOk = Test-FrameSceneSubchecks -Log $stdout -CaseId 'T09'
    if ($subOk.Code -cne 'Ok' -or $subOk.Detail -cne 'required=8,present=9') { throw "direct-subchecks expected Ok required=8,present=9, got $($subOk.Code) $($subOk.Detail)" }
    Write-Host 'FrameScene case=direct-subchecks passed=yes'
    $chkOk = Test-FrameSceneCheck -Log $stdout -CaseId 'T09'
    if ($chkOk.Code -cne 'Ok') { throw "direct-check expected Ok, got $($chkOk.Code) $($chkOk.Detail)" }
    Write-Host 'FrameScene case=direct-check passed=yes'
    $parsed = Read-FrameSceneLog -Path $stdout
    if (@($parsed.Subchecks).Count -ne 9 -or @($parsed.Checks).Count -ne 1 -or @($parsed.Legacy).Count -ne 1) { throw 'parsed-record-counts mismatch' }
    Write-Host 'FrameScene case=parse-counts passed=yes'

    $t07 = @(New-SceneLines 'T07')
    $t08 = @(New-SceneLines 'T08')

    # Subcheck coverage failures.
    Set-Log @($t07 | Where-Object { $_ -notmatch 'sub=aliasing ' })
    Check-Case 'missing-subcheck' 'T07' 'MissingSubcheck'
    $actual = Test-FrameSceneCase -CaseId 'T07' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $stdout -Stderr $stderr
    if ($actual.Detail -notmatch 'aliasing') { throw 'missing-subcheck detail lacks aliasing' }
    Set-Log @($t07 | ForEach-Object { if ($_ -match 'sub=frozen-old-summary ') { $_ -replace 'passed=yes', 'passed=no' } else { $_ } })
    Check-Case 'failed-subcheck' 'T07' 'FailedSubcheck'
    Set-Log ($t07 + @('FrameSubcheck id=T07 sub=new-packet passed=yes observed=key=1'))
    Check-Case 'duplicate-subcheck' 'T07' 'DuplicateSubcheck'
    Set-Log ($t07 + @('FrameSubcheck id=T08 sub=parent-move passed=yes observed=key=1'))
    Check-Case 'wrong-subcheck-id' 'T07' 'WrongSubcheckId'
    Set-Log @($t09 | ForEach-Object { if ($_ -match 'sub=idle-leaf-move ') { $_ -replace 'passed=yes', 'passed=no' } else { $_ } })
    Check-Case 'failed-extra-subcheck' 'T09' 'FailedSubcheck'

    # FrameCheck identity failures.
    Set-Log @($t07 | Where-Object { $_ -notmatch '^FrameCheck ' })
    Check-Case 'missing-check' 'T07' 'MissingCheck'
    Set-Log ($t07 + @($t07[-1]))
    Check-Case 'duplicate-check' 'T07' 'DuplicateCheck'
    Set-Log @($t07 | ForEach-Object { if ($_ -match '^FrameCheck ') { $_ -replace 'passed=yes', 'passed=no' } else { $_ } })
    Check-Case 'failed-check' 'T07' 'FailedCheck'
    Set-Log @($t07 | ForEach-Object { if ($_ -match '^FrameCheck ') { $_ -replace 'case=freeze', 'case=delta' } else { $_ } })
    Check-Case 'wrong-case' 'T07' 'WrongCase'
    Set-Log @($t07 | ForEach-Object { if ($_ -match '^FrameCheck ') { $_ -replace 'id=T07', 'id=T08' } else { $_ } })
    Check-Case 'wrong-check-id' 'T07' 'WrongCheckId'

    # Process / stream failures.
    Set-Log $t07
    $script:exitCode = 1
    Check-Case 'nonzero-exit' 'T07' 'ProcessFailure'
    $script:exitCode = 0
    [IO.File]::WriteAllText($stderr, 'unexpected')
    Check-Case 'stderr' 'T07' 'UnexpectedStderr'
    [IO.File]::WriteAllText($stderr, '')
    [IO.File]::SetLastWriteTimeUtc($stdout, $start.AddSeconds(-60))
    Check-Case 'stale-log' 'T07' 'StaleLog'
    Set-Log $t07
    $missing = Join-Path $fixtureRoot 'absent.log'
    $actual = Test-FrameSceneCase -CaseId 'T07' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $missing -Stderr $stderr
    if ($actual.Code -cne 'MissingLog') { throw "missing-log expected MissingLog, got $($actual.Code)" }
    Write-Host 'FrameScene case=missing-log passed=yes'
    Set-Log $t07
    # Run identity failures.
    Set-Log @($t07 | ForEach-Object { $_ -replace "runId=$identity", 'runId=other-run' })
    Check-Case 'wrong-run' 'T07' 'WrongRun'
    Set-Log @($t07 | ForEach-Object { if ($_ -match '^FrameRun ') { $_ -replace 'execution=single', 'execution=threaded' } else { $_ } })
    Check-Case 'wrong-execution' 'T07' 'WrongRun'
    Set-Log ($t07 | Select-Object -Skip 1)
    Check-Case 'missing-run' 'T07' 'WrongRun'

    # Output-stream content failures.
    Set-Log ($t07 + @('GL_INVALID_OPERATION'))
    Check-Case 'gl-error' 'T07' 'GraphicsError'
    Set-Log ($t07 + @('unexpected chatter'))
    Check-Case 'unexpected-line' 'T07' 'UnexpectedOutput'
    Set-Log ($t07 + @('FrameSubcheck id=T07 broken'))
    Check-Case 'malformed-subcheck' 'T07' 'MalformedOutput'
    Set-Log ($t07 + @('FrameCheck id=T07 case=freeze execution=single passed=yes extra=1'))
    Check-Case 'malformed-check' 'T07' 'MalformedOutput'

    # Stats failures.
    Set-Log @($t07 | Where-Object { $_ -notmatch '^FrameSceneStats ' })
    Check-Case 'missing-stats' 'T07' 'MissingStats'
    Set-Log @($t07 | ForEach-Object { if ($_ -match '^FrameSceneStats ') { $_ -replace 'case=freeze', 'case=delta' } else { $_ } })
    Check-Case 'wrong-stats-case' 'T07' 'MissingStats'
    Set-Log @($t07 | ForEach-Object { if ($_ -match '^FrameSceneStats ') { $_ -replace 'creates=5 ', '' } else { $_ } })
    Check-Case 'malformed-stats' 'T07' 'MalformedStats'
    Set-Log @($t07 | ForEach-Object { if ($_ -match '^FrameSceneStats ') { $_ -replace 'frames=2 ', 'frames=3 ' } else { $_ } })
    Check-Case 'stats-identity' 'T07' 'StatsMismatch'
    Set-Log @((New-SceneLines 'T09') | ForEach-Object { if ($_ -match '^FrameSceneStats ') { $_ -replace 'updates=0', 'updates=1' } else { $_ } })
    Check-Case 'stats-expectation' 'T09' 'StatsMismatch'
    $badRange = @(New-SceneLines 'T08')
    $badRange = @($badRange | ForEach-Object { if ($_ -match '^FrameSceneStats ') { $_ -replace 'nodes=6 ', 'nodes=0 ' } else { $_ } })
    Set-Log $badRange
    # nodes=0 violates the T08 expectation as well; the first reason must be the range check.
    Check-Case 'stats-range' 'T08' 'StatsRange'

    # Legacy counter failures.
    Set-Log @($t07 | Where-Object { $_ -notmatch '^FrameSceneLegacyCounters ' })
    Check-Case 'missing-legacy' 'T07' 'LegacyCounters'
    Set-Log @($t07 | ForEach-Object { if ($_ -match '^FrameSceneLegacyCounters ') { $_ -replace 'docFullExport=0', 'docFullExport=1' } else { $_ } })
    Check-Case 'legacy-nonzero' 'T07' 'LegacyCounters'
    Set-Log @($t07 | ForEach-Object { if ($_ -match '^FrameSceneLegacyCounters ') { $_ -replace 'docFullExport=0', 'docFullExport=2' } else { $_ } })
    Check-Case 'legacy-doubled' 'T07' 'LegacyCounters'
    Set-Log ($t07 + @($legacyLine))
    Check-Case 'legacy-duplicate' 'T07' 'LegacyCounters'
    Set-Log @($t07 | ForEach-Object { if ($_ -match '^FrameSceneLegacyCounters ') { $_ -replace ',worldVersion=0', '' } else { $_ } })
    Check-Case 'legacy-missing-key' 'T07' 'LegacyCounters'
    Set-Log @($t07 | ForEach-Object { if ($_ -match '^FrameSceneLegacyCounters ') { $_ -replace ',', ' ' } else { $_ } })
    Check-Case 'legacy-space-separated' 'T07' 'MalformedOutput'

    # Unknown case id.
    Set-Log $t07
    $actual = Test-FrameSceneCase -CaseId 'T10' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $stdout -Stderr $stderr
    if ($actual.Code -cne 'UnknownCase') { throw "unknown-case expected UnknownCase, got $($actual.Code)" }
    Write-Host 'FrameScene case=unknown-case passed=yes'

    Write-Host 'scene evidence self-test passed=yes'
} finally {
    Remove-Item -LiteralPath $fixtureRoot -Recurse -Force -ErrorAction SilentlyContinue
}
