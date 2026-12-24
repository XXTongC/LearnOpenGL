param([string]$ModulePath = (Join-Path $PSScriptRoot 'rhi_evidence.psm1'))
$ErrorActionPreference = 'Stop'
$fixtureRoot = Join-Path ([IO.Path]::GetTempPath()) ('rhi-evidence-' + [guid]::NewGuid())
New-Item -ItemType Directory -Path $fixtureRoot | Out-Null
try {
    Import-Module $ModulePath -Force
    $identity = 'fixture-rhi'
    $start = [DateTime]::UtcNow.AddSeconds(-1)
    $stdout = Join-Path $fixtureRoot 'stdout.log'
    $stderr = Join-Path $fixtureRoot 'stderr.log'
    [IO.File]::WriteAllText($stderr, '')
    $script:exitCode = 0

    $caseName = @{ T12 = 'rhi/invalid'; T13 = 'rhi/retire'; T14 = 'rhi/owner' }
    function New-RhiLines([string]$CaseId) {
        $lines = @(
            "FrameRun runId=$identity execution=single"
            'FrameConfig requested=single effective=single sampling=exact trace=off backend=OpenGL contextOwner=main fixture=solar'
        )
        foreach ($sub in @(Get-FrameRhiRequiredSubchecks -CaseId $CaseId)) {
            $lines += "FrameRhiSubcheck id=$CaseId sub=$sub passed=yes observed=key=1"
        }
        $lines += "FrameCheck id=$CaseId case=$($caseName[$CaseId]) execution=single passed=yes"
        return $lines
    }
    function Set-Log([string[]]$Lines) {
        [IO.File]::WriteAllText($stdout, (($Lines -join "`n") + "`n"))
    }
    function Check-Case([string]$Name, [string]$CaseId, [string]$ExpectedCode) {
        $actual = Test-FrameRhiCase -CaseId $CaseId -RunId $identity -StartedUtc $start -ExitCode $script:exitCode -Stdout $stdout -Stderr $stderr -Execution 'single'
        if ($actual.Code -cne $ExpectedCode) { throw "$Name expected $ExpectedCode, got $($actual.Code) ($($actual.Detail))" }
        if ($actual.Passed -ne ($ExpectedCode -ceq 'Ok')) { throw "$Name passed flag mismatch" }
        Write-Host "FrameRhi case=$Name passed=yes"
    }

    foreach ($caseId in @('T12', 'T13', 'T14')) {
        Set-Log (New-RhiLines $caseId)
        Check-Case "complete-$caseId" $caseId 'Ok'
    }
    $t12 = @(New-RhiLines 'T12')
    $t13 = @(New-RhiLines 'T13')
    $t14 = @(New-RhiLines 'T14')

    Set-Log $t12
    $subOk = Test-FrameRhiSubchecks -Log $stdout -CaseId 'T12'
    if ($subOk.Code -cne 'Ok') { throw "direct-subchecks expected Ok, got $($subOk.Code) $($subOk.Detail)" }
    Write-Host 'FrameRhi case=direct-subchecks passed=yes'
    $chkOk = Test-FrameRhiCheck -Log $stdout -CaseId 'T12'
    if ($chkOk.Code -cne 'Ok') { throw "direct-check expected Ok, got $($chkOk.Code) $($chkOk.Detail)" }
    Write-Host 'FrameRhi case=direct-check passed=yes'
    Set-Log $t13
    $parsed = Read-FrameRhiLog -Path $stdout
    if (@($parsed.Subchecks).Count -ne 10 -or @($parsed.Checks).Count -ne 1 -or @($parsed.Runs).Count -ne 1) { throw 'parsed-record-counts mismatch' }
    Write-Host 'FrameRhi case=parse-counts passed=yes'

    # Subcheck coverage failures.
    Set-Log @($t12 | Where-Object { $_ -notmatch 'sub=valid-table ' })
    Check-Case 'missing-subcheck' 'T12' 'MissingSubcheck'
    $actual = Test-FrameRhiCase -CaseId 'T12' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $stdout -Stderr $stderr
    if ($actual.Detail -notmatch 'valid-table') { throw 'missing-subcheck detail lacks valid-table' }
    Set-Log @($t12 | ForEach-Object { if ($_ -match 'sub=reject-stale-handle ') { $_ -replace 'passed=yes', 'passed=no' } else { $_ } })
    Check-Case 'failed-subcheck' 'T12' 'FailedSubcheck'
    Set-Log ($t12 + @('FrameRhiSubcheck id=T12 sub=valid-table passed=yes observed=key=1'))
    Check-Case 'duplicate-subcheck' 'T12' 'DuplicateSubcheck'
    Set-Log ($t12 + @('FrameRhiSubcheck id=T13 sub=retire-full passed=yes observed=key=1'))
    Check-Case 'wrong-subcheck-id' '12' 'UnknownCase'
    Check-Case 'wrong-subcheck-id' 'T12' 'WrongSubcheckId'
    Set-Log @($t13 | ForEach-Object { if ($_ -match 'sub=upload-page-overflow ') { $_ -replace 'passed=yes', 'passed=no' } else { $_ } })
    Check-Case 'failed-subcheck-t13' 'T13' 'FailedSubcheck'
    Set-Log @($t13 | Where-Object { $_ -notmatch 'sub=retire-full ' })
    Check-Case 'missing-subcheck-t13' 'T13' 'MissingSubcheck'
    Set-Log @($t14 | Where-Object { $_ -notmatch 'sub=static-cache-exit ' })
    Check-Case 'missing-subcheck-t14' 'T14' 'MissingSubcheck'
    $actual = Test-FrameRhiCase -CaseId 'T14' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $stdout -Stderr $stderr
    if ($actual.Detail -notmatch 'static-cache-exit') { throw 'missing-subcheck-t14 detail lacks static-cache-exit' }
    Set-Log @($t14 | ForEach-Object { if ($_ -match 'sub=rollback-path ') { $_ -replace 'passed=yes', 'passed=no' } else { $_ } })
    Check-Case 'failed-subcheck-t14' 'T14' 'FailedSubcheck'
    Set-Log ($t14 + @('FrameRhiSubcheck id=T14 sub=context-owner passed=yes observed=key=1'))
    Check-Case 'duplicate-subcheck-t14' 'T14' 'DuplicateSubcheck'
    Set-Log @($t14 | ForEach-Object { if ($_ -match '^FrameCheck ') { $_ -replace 'case=rhi/owner', 'case=rhi/retire' } else { $_ } })
    Check-Case 'wrong-case-t14' 'T14' 'WrongCase'
    Set-Log $t14
    $parsedT14 = Read-FrameRhiLog -Path $stdout
    if (@($parsedT14.Subchecks).Count -ne 19 -or @($parsedT14.Checks).Count -ne 1) { throw 'T14 parsed-record-counts mismatch' }
    Write-Host 'FrameRhi case=parse-counts-t14 passed=yes'
    Set-Log @($t14 | Where-Object { $_ -notmatch 'sub=owner-gate ' })
    $actual = Test-FrameRhiCase -CaseId 'T14' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $stdout -Stderr $stderr
    if ($actual.Code -cne 'MissingSubcheck' -or $actual.Detail -notmatch 'owner-gate') { throw "missing-subcheck-owner-gate expected MissingSubcheck owner-gate, got $($actual.Code) $($actual.Detail)" }
    Write-Host 'FrameRhi case=missing-subcheck-owner-gate passed=yes'
    Set-Log $t14

    # FrameCheck identity failures.
    Set-Log @($t12 | Where-Object { $_ -notmatch '^FrameCheck ' })
    Check-Case 'missing-check' 'T12' 'MissingCheck'
    Set-Log ($t12 + @($t12[-1]))
    Check-Case 'duplicate-check' 'T12' 'DuplicateCheck'
    Set-Log @($t12 | ForEach-Object { if ($_ -match '^FrameCheck ') { $_ -replace 'passed=yes', 'passed=no' } else { $_ } })
    Check-Case 'failed-check' 'T12' 'FailedCheck'
    Set-Log @($t12 | ForEach-Object { if ($_ -match '^FrameCheck ') { $_ -replace 'case=rhi/invalid', 'case=rhi/retire' } else { $_ } })
    Check-Case 'wrong-case' 'T12' 'WrongCase'
    Set-Log @($t12 | ForEach-Object { if ($_ -match '^FrameCheck ') { $_ -replace 'id=T12', 'id=T13' } else { $_ } })
    Check-Case 'wrong-check-id' 'T12' 'WrongCheckId'
    Set-Log @($t12 | ForEach-Object { if ($_ -match '^FrameCheck ') { $_ -replace 'execution=single', 'execution=threaded' } else { $_ } })
    $actual = Test-FrameRhiCase -CaseId 'T12' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $stdout -Stderr $stderr
    if ($actual.Code -cne 'WrongExecution') { throw "wrong-execution expected WrongExecution, got $($actual.Code)" }
    Write-Host 'FrameRhi case=wrong-execution passed=yes'

    # Process / stream failures.
    Set-Log $t12
    $script:exitCode = 1
    Check-Case 'nonzero-exit' 'T12' 'ProcessFailure'
    $script:exitCode = 0
    [IO.File]::WriteAllText($stderr, 'unexpected')
    Check-Case 'stderr' 'T12' 'UnexpectedStderr'
    [IO.File]::WriteAllText($stderr, '')
    [IO.File]::SetLastWriteTimeUtc($stdout, $start.AddSeconds(-60))
    Check-Case 'stale-log' 'T12' 'StaleLog'
    Set-Log $t12
    $missing = Join-Path $fixtureRoot 'absent.log'
    $actual = Test-FrameRhiCase -CaseId 'T12' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $missing -Stderr $stderr
    if ($actual.Code -cne 'MissingLog') { throw "missing-log expected MissingLog, got $($actual.Code)" }
    Write-Host 'FrameRhi case=missing-log passed=yes'
    Set-Log $t12

    # Run identity failures.
    Set-Log @($t12 | ForEach-Object { $_ -replace "runId=$identity", 'runId=other-run' })
    Check-Case 'wrong-run' 'T12' 'WrongRun'
    Set-Log @($t12 | ForEach-Object { if ($_ -match '^FrameRun ') { $_ -replace 'execution=single', 'execution=threaded' } else { $_ } })
    Check-Case 'wrong-execution-run' 'T12' 'WrongRun'
    Set-Log @($t12 | Where-Object { $_ -notmatch '^FrameRun ' })
    Check-Case 'missing-run' '12' 'UnknownCase'
    Check-Case 'missing-run' 'T12' 'WrongRun'
    Set-Log @($t12 | Where-Object { $_ -notmatch '^FrameConfig ' })
    Check-Case 'missing-config' 'T12' 'WrongRun'
    Set-Log ($t12 + @('FrameConfig requested=single effective=single'))
    Check-Case 'duplicate-config' 'T12' 'WrongRun'

    # Output-stream content failures.
    Set-Log ($t12 + @('GL_INVALID_OPERATION'))
    Check-Case 'gl-error' 'T12' 'GraphicsError'
    Set-Log ($t12 + @('unexpected chatter'))
    Check-Case 'unexpected-line' 'T12' 'UnexpectedOutput'
    Set-Log ($t12 + @('FrameRhiSubcheck id=T12 broken'))
    Check-Case 'malformed-subcheck' 'T12' 'MalformedOutput'
    Set-Log ($t12 + @('FrameRhiSubcheck id=T12 sub=valid-table passed=maybe observed=x'))
    Check-Case 'malformed-subcheck-passed' 'T12' 'MalformedOutput'
    Set-Log ($t12 + @('FrameRhiSubcheck id=T12 sub=valid-table passed=yes'))
    Check-Case 'malformed-subcheck-observed' 'T12' 'MalformedOutput'
    Set-Log ($t12 + @('FrameCheck id=T12 case=rhi/invalid execution=single passed=yes extra=1'))
    Check-Case 'malformed-check' 'T12' 'MalformedOutput'
    Set-Log ($t12 + @('FrameCheck id=T12 case=view/prepare execution=single passed=yes'))
    Check-Case 'malformed-check-case' 'T12' 'MalformedOutput'
    Set-Log ($t12 + @('FrameRhiSubcheck id=T12 sub=custom-observed passed=yes observed=key=1 trailing'))
    $parsed = Read-FrameRhiLog -Path $stdout
    $extraObserved = @($parsed.Subchecks | Where-Object { $_.Sub -ceq 'custom-observed' })
    if ($extraObserved.Count -ne 1 -or $extraObserved[0].Observed -cne 'key=1 trailing') { throw 'observed with spaces must be preserved' }
    Write-Host 'FrameRhi case=observed-spaces passed=yes'
    Set-Log $t12

    # Unknown case id.
    $actual = Test-FrameRhiCase -CaseId 'T99' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $stdout -Stderr $stderr
    if ($actual.Code -cne 'UnknownCase') { throw "unknown-case expected UnknownCase, got $($actual.Code)" }
    Write-Host 'FrameRhi case=unknown-case passed=yes'
    if (@(Get-FrameRhiRequiredSubchecks -CaseId 'T99').Count -ne 0) { throw 'unknown case must have no required subchecks' }

    # Explicit required-subcheck override.
    $subs = @(Get-FrameRhiRequiredSubchecks -CaseId 'T13')
    if ($subs.Count -ne 10) { throw "T13 required count expected 10, got $($subs.Count)" }
    if (@(Get-FrameRhiRequiredSubchecks -CaseId 'T12').Count -ne 22) { throw 'T12 required count expected 22' }
    $t14Subs = @(Get-FrameRhiRequiredSubchecks -CaseId 'T14')
    if ($t14Subs.Count -ne 19) { throw 'T14 required count expected 19' }
    if ($t14Subs[18] -cne 'owner-gate') { throw 'T14 required last subcheck expected owner-gate' }

    Write-Host 'rhi evidence self-test passed=yes'
} finally {
    Remove-Item -LiteralPath $fixtureRoot -Recurse -Force -ErrorAction SilentlyContinue
}
