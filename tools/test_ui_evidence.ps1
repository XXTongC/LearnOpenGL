param([string]$ModulePath = (Join-Path $PSScriptRoot 'ui_evidence.psm1'))
$ErrorActionPreference = 'Stop'
$fixtureRoot = Join-Path ([IO.Path]::GetTempPath()) ('ui-evidence-' + [guid]::NewGuid())
New-Item -ItemType Directory -Path $fixtureRoot | Out-Null
try {
    Import-Module $ModulePath -Force
    $identity = 'fixture-ui'
    $start = [DateTime]::UtcNow.AddSeconds(-1)
    $stdout = Join-Path $fixtureRoot 'stdout.log'
    $stderr = Join-Path $fixtureRoot 'stderr.log'
    [IO.File]::WriteAllText($stderr, '')
    $script:exitCode = 0

    function New-UiLines([string]$CaseId, [switch]$NoStats) {
        $lines = @(
            "FrameRun runId=$identity execution=single"
            'FrameConfig requested=single effective=single fixture=ui'
        )
        foreach ($sub in @(Get-FrameUiRequiredSubchecks -CaseId $CaseId)) {
            $lines += "FrameUiSubcheck id=$CaseId sub=$sub passed=yes observed=ok=1,size=320x180"
        }
        if (!$NoStats) { $lines += "FrameUiStats case=$CaseId subchecks=30 passed=30 failed=0 draws=12" }
        $lines += "FrameCheck id=$CaseId case=ui/$CaseId execution=single passed=yes"
        return $lines
    }
    function Set-Log([string[]]$Lines) {
        [IO.File]::WriteAllText($stdout, (($Lines -join "`n") + "`n"))
    }
    function Check-Case([string]$Name, [string]$CaseId, [string]$ExpectedCode) {
        $actual = Test-FrameUiCase -CaseId $CaseId -RunId $identity -StartedUtc $start -ExitCode $script:exitCode -Stdout $stdout -Stderr $stderr -Execution 'single'
        if ($actual.Code -cne $ExpectedCode) { throw "$Name expected $ExpectedCode, got $($actual.Code) ($($actual.Detail))" }
        if ($actual.Passed -ne ($ExpectedCode -ceq 'Ok')) { throw "$Name passed flag mismatch" }
        Write-Host "FrameUi case=$Name passed=yes"
    }

    Set-Log (New-UiLines 'T22')
    Check-Case 'complete-T22' 'T22' 'Ok'

    $required = @(Get-FrameUiRequiredSubchecks -CaseId 'T22')
    if ($required.Count -ne 30) { throw "T22 required count expected 30, got $($required.Count)" }
    if ($required[0] -cne 'not-initialized-reject') { throw 'T22 first required subcheck mismatch' }
    if ($required[-1] -cne 'post-shutdown-reject') { throw 'T22 last required subcheck mismatch' }
    Write-Host 'FrameUi case=required-list passed=yes'

    $t22 = @(New-UiLines 'T22')
    $t22NoStats = @($t22 | Where-Object { $_ -notmatch '^FrameUiStats ' })
    $subOk = Test-FrameUiSubchecks -Log $stdout -CaseId 'T22'
    if ($subOk.Code -cne 'Ok') { throw "direct-subchecks expected Ok, got $($subOk.Code) $($subOk.Detail)" }
    Write-Host 'FrameUi case=direct-subchecks passed=yes'
    $chkOk = Test-FrameUiCheck -Log $stdout -CaseId 'T22'
    if ($chkOk.Code -cne 'Ok') { throw "direct-check expected Ok, got $($chkOk.Code) $($chkOk.Detail)" }
    Write-Host 'FrameUi case=direct-check passed=yes'
    $parsed = Read-FrameUiLog -Path $stdout
    if (@($parsed.Subchecks).Count -ne 30 -or @($parsed.Checks).Count -ne 1 -or @($parsed.Runs).Count -ne 1 -or @($parsed.Configs).Count -ne 1) {
        throw 'parsed-record-counts mismatch'
    }
    if (!$parsed.Stats.ContainsKey('T22') -or $parsed.Stats['T22'].Values['subchecks'] -cne '30') { throw 'parsed stats mismatch' }
    Write-Host 'FrameUi case=parse-counts passed=yes'

    # Stats line is optional, but when present it must be well formed.
    Set-Log (New-UiLines 'T22' -NoStats)
    Check-Case 'stats-absent' 'T22' 'Ok'
    Set-Log ($t22NoStats + @('FrameUiStats case=T22 subchecks=30 passed=30'))
    Check-Case 'stats-ok' 'T22' 'Ok'
    Set-Log ($t22NoStats + @('FrameUiStats case=T22'))
    Check-Case 'malformed-stats' 'T22' 'MalformedOutput'
    Set-Log ($t22NoStats + @('FrameUiStats case=T22 subchecks 30'))
    Check-Case 'malformed-stats-words' 'T22' 'MalformedOutput'
    Set-Log ($t22 + @('FrameUiStats case=T22 subchecks=30 passed=30 failed=0 draws=12'))
    Check-Case 'duplicate-stats' 'T22' 'MalformedOutput'

    # Subcheck coverage failures.
    Set-Log @($t22 | Where-Object { $_ -notmatch 'sub=freeze-basic ' })
    Check-Case 'missing-subcheck' 'T22' 'MissingSubcheck'
    $actual = Test-FrameUiCase -CaseId 'T22' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $stdout -Stderr $stderr
    if ($actual.Detail -notmatch 'freeze-basic') { throw 'missing-subcheck detail lacks freeze-basic' }
    Set-Log @($t22 | ForEach-Object { if ($_ -match 'sub=pixel-opaque-and-blend ') { $_ -replace 'passed=yes', 'passed=no' } else { $_ } })
    Check-Case 'failed-subcheck' 'T22' 'FailedSubcheck'
    $actual = Test-FrameUiCase -CaseId 'T22' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $stdout -Stderr $stderr
    if ($actual.Detail -notmatch 'pixel-opaque-and-blend') { throw 'failed-subcheck detail lacks subcheck name' }
    Set-Log ($t22 + @('FrameUiSubcheck id=T22 sub=freeze-basic passed=yes observed=ok=1,size=320x180'))
    Check-Case 'duplicate-subcheck' 'T22' 'DuplicateSubcheck'
    Set-Log ($t22 + @('FrameUiSubcheck id=T21 sub=freeze-basic passed=yes observed=ok=1'))
    Check-Case 'wrong-subcheck-id' 'T22' 'WrongSubcheckId'
    Set-Log @($t22 | Where-Object { $_ -notmatch 'sub=post-shutdown-reject ' })
    $actual = Test-FrameUiCase -CaseId 'T22' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $stdout -Stderr $stderr
    if ($actual.Code -cne 'MissingSubcheck' -or $actual.Detail -notmatch 'post-shutdown-reject') { throw "missing-subcheck-last expected MissingSubcheck post-shutdown-reject, got $($actual.Code) $($actual.Detail)" }
    Write-Host 'FrameUi case=missing-subcheck-last passed=yes'

    # FrameCheck identity failures.
    Set-Log @($t22 | Where-Object { $_ -notmatch '^FrameCheck ' })
    Check-Case 'missing-check' 'T22' 'MissingCheck'
    Set-Log ($t22 + @($t22[-1]))
    Check-Case 'duplicate-check' 'T22' 'DuplicateCheck'
    Set-Log @($t22 | ForEach-Object { if ($_ -match '^FrameCheck ') { $_ -replace 'passed=yes', 'passed=no' } else { $_ } })
    Check-Case 'failed-check' 'T22' 'FailedCheck'
    Set-Log @($t22 | ForEach-Object { if ($_ -match '^FrameCheck ') { $_ -replace 'case=ui/T22', 'case=ui/T21' } else { $_ } })
    Check-Case 'wrong-case' 'T22' 'WrongCase'
    Set-Log @($t22 | ForEach-Object { if ($_ -match '^FrameCheck ') { $_ -replace 'id=T22', 'id=T21' } else { $_ } })
    Check-Case 'wrong-check-id' 'T22' 'WrongCheckId'
    Set-Log @($t22 | ForEach-Object { if ($_ -match '^FrameCheck ') { $_ -replace 'execution=single', 'execution=threaded' } else { $_ } })
    $actual = Test-FrameUiCase -CaseId 'T22' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $stdout -Stderr $stderr
    if ($actual.Code -cne 'WrongExecution') { throw "wrong-execution expected WrongExecution, got $($actual.Code)" }
    Write-Host 'FrameUi case=wrong-execution passed=yes'

    # Process / stream failures.
    Set-Log $t22
    $script:exitCode = 1
    Check-Case 'nonzero-exit' 'T22' 'ProcessFailure'
    $script:exitCode = 0
    [IO.File]::WriteAllText($stderr, 'unexpected')
    Check-Case 'stderr' 'T22' 'UnexpectedStderr'
    [IO.File]::WriteAllText($stderr, '')
    [IO.File]::SetLastWriteTimeUtc($stdout, $start.AddSeconds(-60))
    Check-Case 'stale-log' 'T22' 'StaleLog'
    Set-Log $t22
    $missing = Join-Path $fixtureRoot 'absent.log'
    $actual = Test-FrameUiCase -CaseId 'T22' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $missing -Stderr $stderr
    if ($actual.Code -cne 'MissingLog') { throw "missing-log expected MissingLog, got $($actual.Code)" }
    Write-Host 'FrameUi case=missing-log passed=yes'
    Set-Log $t22

    # Run identity failures.
    Set-Log @($t22 | ForEach-Object { $_ -replace "runId=$identity", 'runId=other-run' })
    Check-Case 'wrong-run' 'T22' 'WrongRun'
    Set-Log @($t22 | ForEach-Object { if ($_ -match '^FrameRun ') { $_ -replace 'execution=single', 'execution=threaded' } else { $_ } })
    Check-Case 'wrong-execution-run' 'T22' 'WrongRun'
    Set-Log @($t22 | Where-Object { $_ -notmatch '^FrameRun ' })
    Check-Case 'missing-run' 'T22' 'WrongRun'
    Set-Log @($t22 | Where-Object { $_ -notmatch '^FrameConfig ' })
    Check-Case 'missing-config' 'T22' 'WrongRun'
    Set-Log ($t22 + @('FrameConfig requested=single effective=single fixture=ui'))
    Check-Case 'duplicate-config' 'T22' 'WrongRun'

    # Output-stream content failures.
    Set-Log ($t22 + @('GL_INVALID_OPERATION'))
    Check-Case 'gl-error' 'T22' 'GraphicsError'
    Set-Log ($t22 + @('GL_INVALID_VALUE'))
    Check-Case 'gl-error-value' 'T22' 'GraphicsError'
    Set-Log ($t22 + @('unexpected chatter'))
    Check-Case 'unexpected-line' 'T22' 'UnexpectedOutput'
    Set-Log ($t22 + @('FrameUiSubcheck id=T22 broken'))
    Check-Case 'malformed-subcheck' 'T22' 'MalformedOutput'
    Set-Log ($t22 + @('FrameUiSubcheck id=T22 sub=freeze-basic passed=maybe observed=x'))
    Check-Case 'malformed-subcheck-passed' 'T22' 'MalformedOutput'
    Set-Log ($t22 + @('FrameUiSubcheck id=T22 sub=freeze-basic passed=yes'))
    Check-Case 'malformed-subcheck-observed' 'T22' 'MalformedOutput'
    Set-Log ($t22 + @('FrameUiSubcheck id=T22 sub=freeze-basic passed=yes observed=key=1 trailing'))
    Check-Case 'malformed-subcheck-observed-spaces' 'T22' 'MalformedOutput'
    Set-Log ($t22 + @('FrameUiSubcheck id=T22 sub=Bad_Name passed=yes observed=x'))
    Check-Case 'malformed-subcheck-name' 'T22' 'MalformedOutput'
    Set-Log ($t22 + @('FrameCheck id=T22 case=ui/T22 execution=single passed=yes extra=1'))
    Check-Case 'malformed-check' 'T22' 'MalformedOutput'
    Set-Log ($t22 + @('FrameCheck id=T22 case=ui/T22 execution=single passed=yes'))
    Check-Case 'duplicate-check-exact' 'T22' 'DuplicateCheck'
    Set-Log ($t22 + @('FrameCheck id=T22 case=T22 execution=single passed=yes'))
    Check-Case 'malformed-check-case' 'T22' 'MalformedOutput'
    Set-Log $t22

    # Observed token is preserved verbatim (single token, punctuation allowed).
    Set-Log ($t22 + @('FrameUiSubcheck id=T22 sub=custom-observed passed=yes observed=pixel=127/128/0,delta=+1'))
    $parsed = Read-FrameUiLog -Path $stdout
    $extraObserved = @($parsed.Subchecks | Where-Object { $_.Sub -ceq 'custom-observed' })
    if ($extraObserved.Count -ne 1 -or $extraObserved[0].Observed -cne 'pixel=127/128/0,delta=+1') { throw 'observed token must be preserved' }
    if (@($parsed.FormatErrors).Count -ne 0) { throw 'escaped observed token flagged as format error' }
    Write-Host 'FrameUi case=observed-token passed=yes'
    Set-Log $t22

    # Unknown case id.
    $actual = Test-FrameUiCase -CaseId 'T99' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $stdout -Stderr $stderr
    if ($actual.Code -cne 'UnknownCase') { throw "unknown-case expected UnknownCase, got $($actual.Code)" }
    Write-Host 'FrameUi case=unknown-case passed=yes'
    if (@(Get-FrameUiRequiredSubchecks -CaseId 'T99').Count -ne 0) { throw 'unknown case must have no required subchecks' }

    # Explicit required-subcheck override allows a focused sub-run.
    $focused = @(
        "FrameRun runId=$identity execution=single"
        'FrameConfig requested=single effective=single fixture=ui'
        'FrameUiSubcheck id=T22 sub=freeze-basic passed=yes observed=ok=1'
        'FrameCheck id=T22 case=ui/T22 execution=single passed=yes'
    )
    Set-Log $focused
    $actual = Test-FrameUiCase -CaseId 'T22' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $stdout -Stderr $stderr -RequiredSubchecks @('freeze-basic')
    if ($actual.Code -cne 'Ok') { throw "required-override expected Ok, got $($actual.Code) ($($actual.Detail))" }
    Write-Host 'FrameUi case=required-override passed=yes'
    Set-Log $focused
    $actual = Test-FrameUiCase -CaseId 'T22' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $stdout -Stderr $stderr
    if ($actual.Code -cne 'MissingSubcheck') { throw "required-override-negative expected MissingSubcheck, got $($actual.Code)" }
    Write-Host 'FrameUi case=required-override-negative passed=yes'

    # ---- T24 write-fail subcase (capture/T24) ----
    function New-CaptureLines {
        $lines = @(
            "FrameRun runId=$identity execution=single"
            'FrameConfig requested=single effective=single sampling=exact trace=off backend=OpenGL contextOwner=main fixture=solar'
            'Runtime verification capture failed: invalid arguments for '
            'Runtime verification capture failed: cannot create out/t24-write-fail/blocker.txt'
            'Runtime verification capture failed: flush error for out/t24-write-fail/locked-first.ppm'
        )
        foreach ($sub in @(Get-FrameUiRequiredSubchecks -CaseId 'T24')) {
            $lines += "FrameCaptureSubcheck id=T24 sub=$sub passed=yes observed=ok=1"
        }
        $lines += 'Runtime verification capture written: out/t24-write-fail/capture-only.ppm'
        $lines += 'FrameCaptureStats case=T24 subchecks=4 passed=4 failed=0'
        $lines += 'FrameCheck id=T24 case=capture/T24 execution=single passed=yes'
        return $lines
    }
    $t24 = @(New-CaptureLines)
    Set-Log $t24
    Check-Case 'complete-T24' 'T24' 'Ok'
    $req24 = @(Get-FrameUiRequiredSubchecks -CaseId 'T24')
    if ($req24.Count -ne 4) { throw "T24 required count expected 4, got $($req24.Count)" }
    if ($req24[0] -cne 'write-fail-unwritable-target') { throw 'T24 first required subcheck mismatch' }
    if ($req24[-1] -cne 'write-fail-capture-only-no-delivery') { throw 'T24 last required subcheck mismatch' }
    Write-Host 'FrameCapture case=required-list passed=yes'
    $parsed24 = Read-FrameUiLog -Path $stdout
    if (@($parsed24.CaptureDiagnostics).Count -ne 4) { throw "T24 capture diagnostics expected 4, got $(@($parsed24.CaptureDiagnostics).Count)" }
    if (@($parsed24.Subchecks).Count -ne 4 -or @($parsed24.Checks).Count -ne 1) { throw 'T24 parsed-record-counts mismatch' }
    if (!$parsed24.Stats.ContainsKey('T24') -or $parsed24.Stats['T24'].Values['subchecks'] -cne '4') { throw 'T24 parsed stats mismatch' }
    if ($parsed24.Stats.ContainsKey('T22')) { throw 'T24 stats leaked into T22' }
    Write-Host 'FrameCapture case=parse-counts passed=yes'
    $actual = Test-FrameUiCase -CaseId 'T24' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $stdout -Stderr $stderr -RequiredSubchecks @('write-fail-capture-only-no-delivery')
    if ($actual.Code -cne 'Ok') { throw "T24 required override expected Ok, got $($actual.Code) ($($actual.Detail))" }
    Write-Host 'FrameCapture case=required-override passed=yes'

    # Capture diagnostics are required for T24 and rejected for T22.
    Set-Log @($t24 | Where-Object { $_ -notmatch '^Runtime verification capture failed: ' })
    Check-Case 'T24-missing-failure-diagnostic' 'T24' 'MissingCaptureFailureDiagnostic'
    Set-Log @($t24 | Where-Object { $_ -notmatch '^Runtime verification capture written: ' })
    Check-Case 'T24-missing-write-diagnostic' 'T24' 'MissingCaptureWriteDiagnostic'
    Set-Log ($t22 + @('Runtime verification capture written: out/x.ppm'))
    Check-Case 'T22-capture-diagnostic-unexpected' 'T22' 'UnexpectedOutput'
    Set-Log ($t24 + @('Runtime verification capture failed: orphan'))
    Check-Case 'T24-capture-diagnostic-allowed' 'T24' 'Ok'
    Set-Log ($t24 + @('Runtime verification capture failed without colon'))
    Check-Case 'T24-capture-diagnostic-malformed' 'T24' 'UnexpectedOutput'

    # T24 subcheck / check failures.
    Set-Log @($t24 | Where-Object { $_ -notmatch 'sub=write-fail-cancelled-target ' })
    Check-Case 'T24-missing-subcheck' 'T24' 'MissingSubcheck'
    Set-Log @($t24 | ForEach-Object { if ($_ -match 'sub=write-fail-interrupted-write ') { $_ -replace 'passed=yes', 'passed=no' } else { $_ } })
    Check-Case 'T24-failed-subcheck' 'T24' 'FailedSubcheck'
    Set-Log @($t24 | ForEach-Object { if ($_ -match '^FrameCheck ') { $_ -replace 'case=capture/T24', 'case=ui/T24' } else { $_ } })
    Check-Case 'T24-wrong-case' 'T24' 'WrongCase'
    Set-Log @($t24 | ForEach-Object { if ($_ -match '^FrameCheck ') { $_ -replace 'passed=yes', 'passed=no' } else { $_ } })
    Check-Case 'T24-failed-check' 'T24' 'FailedCheck'
    Set-Log ($t24 + @('FrameCaptureSubcheck id=T24 broken'))
    Check-Case 'T24-malformed-subcheck' 'T24' 'MalformedOutput'
    Set-Log ($t24 + @('FrameCaptureStats case=T24 subchecks=4'))
    Check-Case 'T24-malformed-stats' 'T24' 'MalformedOutput'

    Write-Host 'ui evidence self-test passed=yes'
} finally {
    Remove-Item -LiteralPath $fixtureRoot -Recurse -Force -ErrorAction SilentlyContinue
}
