param([string]$ModulePath = (Join-Path $PSScriptRoot 'view_evidence.psm1'))
$ErrorActionPreference = 'Stop'
$fixtureRoot = Join-Path ([IO.Path]::GetTempPath()) ('view-evidence-' + [guid]::NewGuid())
New-Item -ItemType Directory -Path $fixtureRoot | Out-Null
try {
    Import-Module $ModulePath -Force
    $identity = 'fixture-view'
    $start = [DateTime]::UtcNow.AddSeconds(-1)
    $stdout = Join-Path $fixtureRoot 'stdout.log'
    $stderr = Join-Path $fixtureRoot 'stderr.log'
    [IO.File]::WriteAllText($stderr, '')
    $script:exitCode = 0

    $statsLine = @{
        T10 = 'FrameViewStats case=prepare proxies=17 views=2 instanceBatches=10 visibleInstances=20 baselineVisibleInstances=0 uploadAttempts=0 legacySyncViolations=0'
        T11 = 'FrameViewStats case=instances proxies=5 views=5 instanceBatches=4 visibleInstances=3000 baselineVisibleInstances=948 uploadAttempts=0 legacySyncViolations=0'
    }
    $caseName = @{ T10 = 'view/prepare'; T11 = 'view/instances' }
    $legacyLine = 'FrameViewLegacyCounters uploadAttempts=0,legacySyncViolations=0,glContextCreated=0'

    function New-ViewLines([string]$CaseId) {
        $lines = @(
            "FrameRun runId=$identity execution=single"
            'FrameConfig requested=single effective=single sampling=exact trace=off backend=OpenGL contextOwner=main fixture=view'
        )
        foreach ($sub in @(Get-FrameViewRequiredSubchecks -CaseId $CaseId)) {
            $lines += "FrameViewSubcheck id=$CaseId sub=$sub passed=yes observed=key=1"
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
        $actual = Test-FrameViewCase -CaseId $CaseId -RunId $identity -StartedUtc $start -ExitCode $script:exitCode -Stdout $stdout -Stderr $stderr -Execution 'single'
        if ($actual.Code -cne $ExpectedCode) { throw "$Name expected $ExpectedCode, got $($actual.Code) ($($actual.Detail))" }
        if ($actual.Passed -ne ($ExpectedCode -ceq 'Ok')) { throw "$Name passed flag mismatch" }
        Write-Host "FrameView case=$Name passed=yes"
    }

    foreach ($caseId in @('T10', 'T11')) {
        Set-Log (New-ViewLines $caseId)
        Check-Case "complete-$caseId" $caseId 'Ok'
    }
    $t10 = @(New-ViewLines 'T10')
    $t11 = @(New-ViewLines 'T11')

    $subOk = Test-FrameViewSubchecks -Log $stdout -CaseId 'T11'
    if ($subOk.Code -cne 'Ok') { throw "direct-subchecks expected Ok, got $($subOk.Code) $($subOk.Detail)" }
    Write-Host 'FrameView case=direct-subchecks passed=yes'
    $chkOk = Test-FrameViewCheck -Log $stdout -CaseId 'T11'
    if ($chkOk.Code -cne 'Ok') { throw "direct-check expected Ok, got $($chkOk.Code) $($chkOk.Detail)" }
    Write-Host 'FrameView case=direct-check passed=yes'
    $parsed = Read-FrameViewLog -Path $stdout
    if (@($parsed.Subchecks).Count -ne 24 -or @($parsed.Checks).Count -ne 1 -or @($parsed.Legacy).Count -ne 1) { throw 'parsed-record-counts mismatch' }
    Write-Host 'FrameView case=parse-counts passed=yes'

    # Subcheck coverage failures.
    Set-Log @($t10 | Where-Object { $_ -notmatch 'sub=view-a-lists ' })
    Check-Case 'missing-subcheck' 'T10' 'MissingSubcheck'
    $actual = Test-FrameViewCase -CaseId 'T10' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $stdout -Stderr $stderr
    if ($actual.Detail -notmatch 'view-a-lists') { throw 'missing-subcheck detail lacks view-a-lists' }
    Set-Log @($t10 | ForEach-Object { if ($_ -match 'sub=fixed-packet-applied ') { $_ -replace 'passed=yes', 'passed=no' } else { $_ } })
    Check-Case 'failed-subcheck' 'T10' 'FailedSubcheck'
    Set-Log ($t10 + @('FrameViewSubcheck id=T10 sub=view-a-lists passed=yes observed=key=1'))
    Check-Case 'duplicate-subcheck' 'T10' 'DuplicateSubcheck'
    Set-Log ($t10 + @('FrameViewSubcheck id=T11 sub=instance-matrix-parity passed=yes observed=key=1'))
    Check-Case 'wrong-subcheck-id' 'T10' 'WrongSubcheckId'
    Set-Log @($t11 | ForEach-Object { if ($_ -match 'sub=instance-matrix-parity ') { $_ -replace 'passed=yes', 'passed=no' } else { $_ } })
    Check-Case 'failed-subcheck-t11' 'T11' 'FailedSubcheck'

    # FrameCheck identity failures.
    Set-Log @($t10 | Where-Object { $_ -notmatch '^FrameCheck ' })
    Check-Case 'missing-check' 'T10' 'MissingCheck'
    Set-Log ($t10 + @($t10[-1]))
    Check-Case 'duplicate-check' 'T10' 'DuplicateCheck'
    Set-Log @($t10 | ForEach-Object { if ($_ -match '^FrameCheck ') { $_ -replace 'passed=yes', 'passed=no' } else { $_ } })
    Check-Case 'failed-check' 'T10' 'FailedCheck'
    Set-Log @($t10 | ForEach-Object { if ($_ -match '^FrameCheck ') { $_ -replace 'case=view/prepare', 'case=view/instances' } else { $_ } })
    Check-Case 'wrong-case' 'T10' 'WrongCase'
    Set-Log @($t10 | ForEach-Object { if ($_ -match '^FrameCheck ') { $_ -replace 'id=T10', 'id=T11' } else { $_ } })
    Check-Case 'wrong-check-id' 'T10' 'WrongCheckId'
    Set-Log @($t10 | ForEach-Object { if ($_ -match '^FrameCheck ') { $_ -replace 'execution=single', 'execution=threaded' } else { $_ } })
    $actual = Test-FrameViewCase -CaseId 'T10' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $stdout -Stderr $stderr
    if ($actual.Code -cne 'WrongExecution') { throw "wrong-execution expected WrongExecution, got $($actual.Code)" }
    Write-Host 'FrameView case=wrong-execution passed=yes'

    # Process / stream failures.
    Set-Log $t10
    $script:exitCode = 1
    Check-Case 'nonzero-exit' 'T10' 'ProcessFailure'
    $script:exitCode = 0
    [IO.File]::WriteAllText($stderr, 'unexpected')
    Check-Case 'stderr' 'T10' 'UnexpectedStderr'
    [IO.File]::WriteAllText($stderr, '')
    [IO.File]::SetLastWriteTimeUtc($stdout, $start.AddSeconds(-60))
    Check-Case 'stale-log' 'T10' 'StaleLog'
    Set-Log $t10
    $missing = Join-Path $fixtureRoot 'absent.log'
    $actual = Test-FrameViewCase -CaseId 'T10' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $missing -Stderr $stderr
    if ($actual.Code -cne 'MissingLog') { throw "missing-log expected MissingLog, got $($actual.Code)" }
    Write-Host 'FrameView case=missing-log passed=yes'
    Set-Log $t10

    # Run identity failures.
    Set-Log @($t10 | ForEach-Object { $_ -replace "runId=$identity", 'runId=other-run' })
    Check-Case 'wrong-run' 'T10' 'WrongRun'
    Set-Log @($t10 | ForEach-Object { if ($_ -match '^FrameRun ') { $_ -replace 'execution=single', 'execution=threaded' } else { $_ } })
    Check-Case 'wrong-execution-run' 'T10' 'WrongRun'
    Set-Log ($t10 | Select-Object -Skip 1)
    Check-Case 'missing-run' 'T10' 'WrongRun'

    # Output-stream content failures.
    Set-Log ($t10 + @('GL_INVALID_OPERATION'))
    Check-Case 'gl-error' 'T10' 'GraphicsError'
    Set-Log ($t10 + @('unexpected chatter'))
    Check-Case 'unexpected-line' 'T10' 'UnexpectedOutput'
    Set-Log ($t10 + @('FrameViewSubcheck id=T10 broken'))
    Check-Case 'malformed-subcheck' 'T10' 'MalformedOutput'
    Set-Log ($t10 + @('FrameCheck id=T10 case=view/prepare execution=single passed=yes extra=1'))
    Check-Case 'malformed-check' 'T10' 'MalformedOutput'
    Set-Log ($t10 + @('FrameCheck id=T10 case=freeze execution=single passed=yes'))
    Check-Case 'malformed-check-case' 'T10' 'MalformedOutput'

    # Stats failures.
    Set-Log @($t10 | Where-Object { $_ -notmatch '^FrameViewStats ' })
    Check-Case 'missing-stats' 'T10' 'MissingStats'
    Set-Log @($t10 | ForEach-Object { if ($_ -match '^FrameViewStats ') { $_ -replace 'case=prepare', 'case=instances' } else { $_ } })
    Check-Case 'wrong-stats-case' 'T10' 'MissingStats'
    Set-Log @($t10 | ForEach-Object { if ($_ -match '^FrameViewStats ') { $_ -replace 'baselineVisibleInstances=0 ', '' } else { $_ } })
    Check-Case 'malformed-stats' 'T10' 'MalformedStats'
    Set-Log @($t10 | ForEach-Object { if ($_ -match '^FrameViewStats ') { $_ -replace 'visibleInstances=20 ', 'visibleInstances=21 ' } else { $_ } })
    Check-Case 'stats-expectation' 'T10' 'StatsMismatch'
    Set-Log @($t11 | ForEach-Object { if ($_ -match '^FrameViewStats ') { $_ -replace 'baselineVisibleInstances=948', 'baselineVisibleInstances=947' } else { $_ } })
    Check-Case 'stats-baseline-948-t11' 'T11' 'StatsMismatch'
    Set-Log @((New-ViewLines 'T10') | ForEach-Object { if ($_ -match '^FrameViewStats ') { $_ -replace 'proxies=17', 'proxies=0' } else { $_ } })
    Check-Case 'stats-range' 'T10' 'StatsRange'
    Set-Log @((New-ViewLines 'T10') | ForEach-Object { if ($_ -match '^FrameViewStats ') { $_ -replace 'views=2', 'views=99' } else { $_ } })
    Check-Case 'stats-views-range' 'T10' 'StatsMismatch'
    Set-Log @((New-ViewLines 'T10') | ForEach-Object { if ($_ -match '^FrameViewStats ') { $_ -replace 'uploadAttempts=0', 'uploadAttempts=1' } else { $_ } })
    Check-Case 'stats-upload-attempts' 'T10' 'StatsMismatch'
    Set-Log @((New-ViewLines 'T10') | ForEach-Object { if ($_ -match '^FrameViewStats ') { $_ -replace 'legacySyncViolations=0', 'legacySyncViolations=1' } else { $_ } })
    Check-Case 'stats-legacy-violations' 'T10' 'StatsMismatch'

    # Legacy counter failures.
    Set-Log @($t10 | Where-Object { $_ -notmatch '^FrameViewLegacyCounters ' })
    Check-Case 'missing-legacy' 'T10' 'LegacyCounters'
    Set-Log @($t10 | ForEach-Object { if ($_ -match '^FrameViewLegacyCounters ') { $_ -replace 'uploadAttempts=0', 'uploadAttempts=1' } else { $_ } })
    Check-Case 'legacy-upload-nonzero' 'T10' 'LegacyCounters'
    Set-Log @($t10 | ForEach-Object { if ($_ -match '^FrameViewLegacyCounters ') { $_ -replace 'legacySyncViolations=0', 'legacySyncViolations=2' } else { $_ } })
    Check-Case 'legacy-sync-nonzero' 'T10' 'LegacyCounters'
    Set-Log @($t10 | ForEach-Object { if ($_ -match '^FrameViewLegacyCounters ') { $_ -replace 'glContextCreated=0', 'glContextCreated=1' } else { $_ } })
    Check-Case 'legacy-context-created' 'T10' 'LegacyCounters'
    Set-Log ($t10 + @($legacyLine))
    Check-Case 'legacy-duplicate' 'T10' 'LegacyCounters'
    Set-Log @($t10 | ForEach-Object { if ($_ -match '^FrameViewLegacyCounters ') { $_ -replace ',glContextCreated=0', '' } else { $_ } })
    Check-Case 'legacy-missing-key' 'T10' 'LegacyCounters'
    Set-Log @($t10 | ForEach-Object { if ($_ -match '^FrameViewLegacyCounters ') { $_ -replace ',', ' ' } else { $_ } })
    Check-Case 'legacy-space-separated' 'T10' 'MalformedOutput'

    # Unknown case id.
    Set-Log $t10
    $actual = Test-FrameViewCase -CaseId 'T12' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $stdout -Stderr $stderr
    if ($actual.Code -cne 'UnknownCase') { throw "unknown-case expected UnknownCase, got $($actual.Code)" }
    Write-Host 'FrameView case=unknown-case passed=yes'
    if (@(Get-FrameViewRequiredSubchecks -CaseId 'T12').Count -ne 0) { throw 'unknown case must have no required subchecks' }

    Write-Host 'view evidence self-test passed=yes'
} finally {
    Remove-Item -LiteralPath $fixtureRoot -Recurse -Force -ErrorAction SilentlyContinue
}
