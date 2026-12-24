# Self-test for tools/queue_evidence.psm1 (M7 T15/T16 queue evidence validator).
# Pure PowerShell 5.1; synthesizes valid T15/T16 logs and many tamper cases,
# counts each assertion, writes a log to audit\run\m7\test_queue_evidence.log
# and exits 0 only when every check passes.
# Usage: powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\test_queue_evidence.ps1
#        [-ModulePath <psm1>] [-Repo <repo root>] [-OutDir <log dir>]
param(
    [string]$ModulePath = (Join-Path $PSScriptRoot 'queue_evidence.psm1'),
    [string]$Repo = '',
    [string]$OutDir = ''
)
$ErrorActionPreference = 'Stop'
if (!$Repo) { $Repo = Split-Path -Parent $PSScriptRoot }
if (!$OutDir) { $OutDir = Join-Path $Repo 'audit\run\m7' }
New-Item -ItemType Directory -Path $OutDir -Force | Out-Null
$logPath = Join-Path $OutDir 'test_queue_evidence.log'

$script:logLines = New-Object System.Collections.Generic.List[string]
$script:checks = 0
$script:failures = New-Object System.Collections.Generic.List[string]

function Say([string]$Text) {
    Write-Host $Text
    $script:logLines.Add($Text)
}
function Check([string]$Name, [bool]$Condition, [string]$Detail = '') {
    $script:checks++
    if ($Condition) {
        Say "queue evidence check=$Name passed=yes"
    } else {
        $script:failures.Add("$Name ($Detail)")
        Say "queue evidence check=$Name passed=no $Detail"
    }
}

$fixtureRoot = Join-Path ([IO.Path]::GetTempPath()) ('queue-evidence-' + [guid]::NewGuid())
New-Item -ItemType Directory -Path $fixtureRoot | Out-Null
$exit = 0
try {
    Import-Module $ModulePath -Force
    $identity = 'm7-queue-selftest'
    $start = [DateTime]::UtcNow.AddSeconds(-2)
    $stdout = Join-Path $fixtureRoot 'stdout.log'
    $stderr = Join-Path $fixtureRoot 'stderr.log'
    [IO.File]::WriteAllText($stderr, '')
    $script:exitCode = 0

    function Get-DefaultCheckCase([string]$CaseId) {
        if ($CaseId -ceq 'T16') { return 'queue/ordering' }
        return 'queue/capacity'
    }
    function New-QueueLines {
        param(
            [string]$CaseId,
            [string[]]$Subs = @(),
            [switch]$NoStats,
            [string]$CheckCase = '',
            [string]$CheckPassed = 'yes',
            [string]$Observed = 'ok=1'
        )
        $lines = @(
            "FrameRun runId=$identity execution=single"
            'FrameConfig requested=single effective=single fixture=queue'
        )
        if ($Subs.Count -eq 0) { $Subs = @(Get-FrameQueueRequiredSubchecks -CaseId $CaseId) }
        foreach ($sub in $Subs) {
            $lines += "FrameQueueSubcheck id=$CaseId sub=$sub passed=yes observed=$Observed"
        }
        if (!$NoStats) {
            $lines += "FrameQueueStats case=$CaseId subchecks=$($Subs.Count) passed=$($Subs.Count) failed=0"
        }
        if (!$CheckCase) { $CheckCase = Get-DefaultCheckCase $CaseId }
        $lines += "FrameCheck id=$CaseId case=$CheckCase execution=single passed=$CheckPassed"
        return $lines
    }
    function Set-Log([string[]]$Lines) {
        [IO.File]::WriteAllText($stdout, (($Lines -join "`n") + "`n"))
    }
    function Check-Case([string]$Name, [string]$CaseId, [string]$ExpectedCode, [string]$DetailPattern = '') {
        $actual = Test-FrameQueueCase -CaseId $CaseId -RunId $identity -StartedUtc $start -ExitCode $script:exitCode -Stdout $stdout -Stderr $stderr -Execution 'single'
        Check $Name ($actual.Code -ceq $ExpectedCode) "expected=$ExpectedCode got=$($actual.Code) detail=$($actual.Detail)"
        Check "$Name-passed" ($actual.Passed -eq ($ExpectedCode -ceq 'Ok')) "passed=$($actual.Passed) code=$($actual.Code)"
        if ($DetailPattern) { Check "$Name-detail" ($actual.Detail -match $DetailPattern) "detail=$($actual.Detail)" }
    }
    function Replace-Line([string[]]$Lines, [string]$Match, [string]$Pattern, [string]$Replacement) {
        return @($Lines | ForEach-Object { if ($_ -match $Match) { $_ -replace $Pattern, $Replacement } else { $_ } })
    }

    # ---- 1. Required subcheck lists ----
    $req15 = @(Get-FrameQueueRequiredSubchecks -CaseId 'T15')
    $req16 = @(Get-FrameQueueRequiredSubchecks -CaseId 'T16')
    Check 'required-T15-count' ($req15.Count -eq 6) "count=$($req15.Count)"
    Check 'required-T15-order' (($req15 -join ',') -ceq 'capacity,building-throw,stop-ready,moved-from,control-full,consumer-throw') "list=$($req15 -join ',')"
    Check 'required-T16-count' ($req16.Count -eq 2) "count=$($req16.Count)"
    Check 'required-T16-order' (($req16 -join ',') -ceq 'ordering,receipt-gap') "list=$($req16 -join ',')"
    Check 'required-unknown-empty' (@(Get-FrameQueueRequiredSubchecks -CaseId 'T99').Count -eq 0) 'expected empty'

    # ---- 2. Valid T15 and T16 logs ----
    $t15 = @(New-QueueLines 'T15')
    $t16 = @(New-QueueLines 'T16')
    Set-Log $t15
    Check-Case 'complete-T15' 'T15' 'Ok' 'T15/queue/capacity execution=single subchecks=6'
    Set-Log $t16
    Check-Case 'complete-T16' 'T16' 'Ok' 'T16/queue/ordering execution=single subchecks=2'

    # ---- 3. Parsing (Path / Stdout / Lines) ----
    Set-Log $t15
    $parsed = Read-FrameQueueLog -Path $stdout
    Check 'parse-run' (@($parsed.Runs).Count -eq 1 -and $parsed.Runs[0].RunId -ceq $identity -and $parsed.Runs[0].Execution -ceq 'single') 'run mismatch'
    Check 'parse-config-count' (@($parsed.Configs).Count -eq 1) "count=$(@($parsed.Configs).Count)"
    Check 'parse-config-values' ($parsed.Configs[0].Values['requested'] -ceq 'single' -and $parsed.Configs[0].Values['effective'] -ceq 'single') 'config values mismatch'
    Check 'parse-subcheck-count' (@($parsed.Subchecks).Count -eq 6) "count=$(@($parsed.Subchecks).Count)"
    Check 'parse-subcheck-first' ($parsed.Subchecks[0].Id -ceq 'T15' -and $parsed.Subchecks[0].Sub -ceq 'capacity' -and $parsed.Subchecks[0].Passed -eq $true -and $parsed.Subchecks[0].Observed -ceq 'ok=1') 'first subcheck mismatch'
    Check 'parse-check-count' (@($parsed.Checks).Count -eq 1 -and $parsed.Checks[0].Case -ceq 'queue/capacity' -and $parsed.Checks[0].Passed -eq $true) 'check mismatch'
    Check 'parse-stats' ($parsed.Stats.ContainsKey('T15') -and $parsed.Stats['T15'].Values['subchecks'] -ceq '6' -and $parsed.Stats['T15'].Values['passed'] -ceq '6' -and $parsed.Stats['T15'].Values['failed'] -ceq '0') 'stats mismatch'
    Check 'parse-clean' (@($parsed.FormatErrors).Count -eq 0 -and @($parsed.Unexpected).Count -eq 0) 'format/unexpected not empty'
    $parsedStdout = Read-FrameQueueLog -Stdout $stdout
    Check 'parse-stdout-param' (@($parsedStdout.Subchecks).Count -eq 6 -and @($parsedStdout.Checks).Count -eq 1) 'stdout param mismatch'
    $rawLines = @([IO.File]::ReadAllLines($stdout))
    $parsedLines = Read-FrameQueueLog -Lines $rawLines
    Check 'parse-lines-param' (@($parsedLines.Runs).Count -eq 1 -and @($parsedLines.Configs).Count -eq 1 -and @($parsedLines.Subchecks).Count -eq 6 -and @($parsedLines.Stats).Count -eq 1) 'lines param mismatch'
    $subDirectPath = Test-FrameQueueSubchecks -Log $stdout -CaseId 'T15'
    Check 'direct-subchecks-path' ($subDirectPath.Code -ceq 'Ok') "got=$($subDirectPath.Code)"
    $subDirectLog = Test-FrameQueueSubchecks -Log $parsed -CaseId 'T15'
    Check 'direct-subchecks-log' ($subDirectLog.Code -ceq 'Ok') "got=$($subDirectLog.Code)"
    $chkDirect = Test-FrameQueueCheck -Log $stdout -CaseId 'T15'
    Check 'direct-check' ($chkDirect.Code -ceq 'Ok') "got=$($chkDirect.Code)"
    $chkExplicit = Test-FrameQueueCheck -Log $stdout -CaseId 'T15' -ExpectedCase 'queue/ordering'
    Check 'direct-check-expected-case' ($chkExplicit.Code -ceq 'WrongCase') "got=$($chkExplicit.Code)"

    # Observed token is preserved verbatim (single token, punctuation allowed).
    Set-Log @(New-QueueLines 'T16' -Observed 'seed=1337,tickets=10000')
    $parsedObs = Read-FrameQueueLog -Path $stdout
    $obsOk = $true
    foreach ($entry in @($parsedObs.Subchecks)) { if ($entry.Observed -cne 'seed=1337,tickets=10000') { $obsOk = $false } }
    Check 'observed-token' ($obsOk -and @($parsedObs.FormatErrors).Count -eq 0) 'observed token not preserved'
    Check-Case 'observed-token-case' 'T16' 'Ok'

    # Empty lines are ignored.
    Set-Log (@('', '') + $t15 + @('', ''))
    Check-Case 'blank-lines-ignored' 'T15' 'Ok'

    # ---- 4. FrameRun failures ----
    Set-Log @(Replace-Line $t15 '^FrameRun ' "runId=$identity" 'runId=other-run')
    Check-Case 'wrong-run' 'T15' 'WrongRun' 'WrongRun'
    Set-Log @(Replace-Line $t15 '^FrameRun ' 'execution=single' 'execution=threaded')
    Check-Case 'wrong-execution-run' 'T15' 'WrongRun'
    Set-Log @($t15 | Where-Object { $_ -notmatch '^FrameRun ' })
    Check-Case 'missing-run' 'T15' 'WrongRun'
    Set-Log ($t15 + @("FrameRun runId=$identity execution=single"))
    Check-Case 'duplicate-run' 'T15' 'WrongRun'
    Set-Log ($t15 + @('FrameRun runId=bad run execution=single'))
    Check-Case 'malformed-run' 'T15' 'MalformedOutput'

    # ---- 5. FrameConfig failures ----
    Set-Log @($t15 | Where-Object { $_ -notmatch '^FrameConfig ' })
    Check-Case 'missing-config' 'T15' 'MissingConfig'
    Set-Log ($t15 + @('FrameConfig requested=single effective=single fixture=queue'))
    Check-Case 'duplicate-config' 'T15' 'DuplicateConfig'
    Set-Log @(Replace-Line $t15 '^FrameConfig ' 'requested=single' 'requested=threaded')
    Check-Case 'wrong-config-requested' 'T15' 'WrongConfig' 'requested=threaded'
    Set-Log @(Replace-Line $t15 '^FrameConfig ' 'effective=single' 'effective=threaded')
    Check-Case 'wrong-config-effective' 'T15' 'WrongConfig' 'effective=threaded'
    Set-Log @($t15 | ForEach-Object { if ($_ -cmatch '^FrameConfig ') { 'FrameConfig effective=single fixture=queue' } else { $_ } })
    Check-Case 'wrong-config-missing-requested' 'T15' 'WrongConfig'
    Set-Log @($t15 | ForEach-Object { if ($_ -cmatch '^FrameConfig ') { 'FrameConfig requested single effective single' } else { $_ } })
    Check-Case 'malformed-config' 'T15' 'MalformedOutput'
    Set-Log @(Replace-Line $t15 '^FrameConfig ' 'fixture=queue' 'fixture=queue seed=1337 tickets=10000')
    Check-Case 'config-extra-fields' 'T15' 'Ok'

    # ---- 6. FrameCheck failures ----
    Set-Log @($t15 | Where-Object { $_ -notmatch '^FrameCheck ' })
    Check-Case 'missing-check' 'T15' 'MissingCheck'
    Set-Log ($t15 + @($t15[-1]))
    Check-Case 'duplicate-check' 'T15' 'DuplicateCheck'
    Set-Log @(New-QueueLines 'T15' -CheckPassed 'no')
    Check-Case 'failed-check' 'T15' 'FailedCheck' 'FailedCheck'
    Set-Log @(New-QueueLines 'T15' -CheckCase 'queue/ordering')
    Check-Case 'wrong-case' 'T15' 'WrongCase' 'queue/ordering'
    Set-Log @(Replace-Line $t15 '^FrameCheck ' 'id=T15' 'id=T16')
    Check-Case 'wrong-check-id' 'T15' 'WrongCheckId'
    Set-Log @(Replace-Line $t15 '^FrameCheck ' 'execution=single' 'execution=threaded')
    Set-Log @(Replace-Line $t15 '^FrameCheck ' 'execution=single' 'execution=threaded')
    Check-Case 'wrong-execution-check' 'T15' 'WrongExecution' 'threaded'
    Set-Log ($t15 + @('FrameCheck id=T15 case=queue/capacity execution=single passed=yes extra=1'))
    Check-Case 'malformed-check' 'T15' 'MalformedOutput'

    # ---- 7. Subcheck failures ----
    Set-Log @($t15 | Where-Object { $_ -notmatch 'sub=capacity ' })
    Check-Case 'missing-subcheck' 'T15' 'MissingSubcheck' 'capacity'
    Set-Log @($t15 | Where-Object { $_ -notmatch 'sub=consumer-throw ' })
    Check-Case 'missing-subcheck-last' 'T15' 'MissingSubcheck' 'consumer-throw'
    Set-Log @($t15 | ForEach-Object { if ($_ -match 'sub=building-throw ') { $_ -replace 'passed=yes', 'passed=no' } else { $_ } })
    Check-Case 'failed-subcheck' 'T15' 'FailedSubcheck' 'building-throw'
    Set-Log ($t15 + @('FrameQueueSubcheck id=T15 sub=capacity passed=yes observed=ok=1'))
    Check-Case 'duplicate-subcheck' 'T15' 'DuplicateSubcheck' 'capacity'
    Set-Log ($t15 + @('FrameQueueSubcheck id=T16 sub=capacity passed=yes observed=ok=1'))
    Check-Case 'wrong-subcheck-id' 'T15' 'WrongSubcheckId' 'T16/capacity'
    Set-Log ($t15 + @('FrameQueueSubcheck id=T15 sub=custom-sub passed=yes observed=ok=1'))
    Check-Case 'unknown-subcheck' 'T15' 'UnknownSubcheck' 'custom-sub'
    Set-Log ($t15 + @('FrameQueueSubcheck id=T15 sub=ordering passed=yes observed=ok=1'))
    Check-Case 'foreign-subcheck' 'T15' 'UnknownSubcheck' 'ordering'
    Set-Log @($t16 | Where-Object { $_ -notmatch 'sub=receipt-gap ' })
    Check-Case 'T16-missing-subcheck' 'T16' 'MissingSubcheck' 'receipt-gap'
    Set-Log @($t16 | ForEach-Object { if ($_ -match 'sub=receipt-gap ') { $_ -replace 'passed=yes', 'passed=no' } else { $_ } })
    Check-Case 'T16-failed-subcheck' 'T16' 'FailedSubcheck' 'receipt-gap'
    Set-Log ($t16 + @('FrameQueueSubcheck id=T16 sub=receipt-gap passed=yes observed=ok=1'))
    Check-Case 'T16-duplicate-subcheck' 'T16' 'DuplicateSubcheck'

    # ---- 8. FrameQueueStats failures ----
    Set-Log @($t15 | Where-Object { $_ -notmatch '^FrameQueueStats ' })
    Check-Case 'missing-stats' 'T15' 'MissingStats'
    Set-Log @(Replace-Line $t15 '^FrameQueueStats ' 'subchecks=6' 'subchecks=5')
    Check-Case 'stats-subchecks-mismatch' 'T15' 'StatsMismatch' 'subchecks=5'
    Set-Log @(Replace-Line $t15 '^FrameQueueStats ' 'passed=6' 'passed=5')
    Check-Case 'stats-passed-mismatch' 'T15' 'StatsMismatch' 'passed=5'
    Set-Log @(Replace-Line $t15 '^FrameQueueStats ' 'failed=0' 'failed=1')
    Check-Case 'stats-failed-mismatch' 'T15' 'StatsMismatch' 'failed=1'
    Set-Log @(Replace-Line $t15 '^FrameQueueStats ' ' failed=0' '')
    Check-Case 'stats-missing-failed' 'T15' 'MalformedStats' 'missing failed'
    Set-Log @(Replace-Line $t15 '^FrameQueueStats ' 'subchecks=6' 'subchecks=six')
    Check-Case 'stats-non-numeric' 'T15' 'MalformedStats' 'subchecks=six'
    Set-Log @($t15 | ForEach-Object { if ($_ -cmatch '^FrameQueueStats ') { 'FrameQueueStats case=T16 subchecks=6 passed=6 failed=0' } else { $_ } })
    Check-Case 'stats-wrong-case' 'T15' 'WrongStatsCase' 'T16'
    Set-Log ($t15 + @('FrameQueueStats case=T16 subchecks=2 passed=2 failed=0'))
    Check-Case 'stats-extra-case' 'T15' 'WrongStatsCase' 'T16'
    Set-Log ($t15 + @('FrameQueueStats case=T15 subchecks=6 passed=6 failed=0'))
    Check-Case 'duplicate-stats' 'T15' 'MalformedOutput'
    Set-Log ($t15 + @('FrameQueueStats case=T15 subchecks 6'))
    Check-Case 'malformed-stats' 'T15' 'MalformedOutput'
    Set-Log @(Replace-Line $t15 '^FrameQueueStats ' 'failed=0' 'failed=0 accepted=2 terminal=2')
    Check-Case 'stats-extra-fields' 'T15' 'Ok'

    # ---- 9. Process / stream failures ----
    Set-Log $t15
    $script:exitCode = 1
    Check-Case 'nonzero-exit' 'T15' 'ProcessFailure' 'exit=1'
    $script:exitCode = 0
    [IO.File]::WriteAllText($stderr, 'unexpected diagnostic')
    Check-Case 'stderr' 'T15' 'UnexpectedStderr'
    [IO.File]::WriteAllText($stderr, '')
    [IO.File]::SetLastWriteTimeUtc($stderr, $start.AddSeconds(-60))
    Check-Case 'stale-stderr' 'T15' 'StaleLog'
    [IO.File]::WriteAllText($stderr, '')
    [IO.File]::SetLastWriteTimeUtc($stdout, $start.AddSeconds(-60))
    Check-Case 'stale-stdout' 'T15' 'StaleLog'
    Set-Log $t15
    $missingOut = Join-Path $fixtureRoot 'absent.log'
    $actual = Test-FrameQueueCase -CaseId 'T15' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $missingOut -Stderr $stderr
    Check 'missing-stdout' ($actual.Code -ceq 'MissingLog') "got=$($actual.Code)"
    $missingErr = Join-Path $fixtureRoot 'absent.err'
    $actual = Test-FrameQueueCase -CaseId 'T15' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $stdout -Stderr $missingErr
    Check 'missing-stderr' ($actual.Code -ceq 'MissingLog') "got=$($actual.Code)"
    [IO.File]::WriteAllText($stdout, '')
    $actual = Test-FrameQueueCase -CaseId 'T15' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $stdout -Stderr $stderr
    Check 'empty-stdout' ($actual.Code -ceq 'EmptyLog') "got=$($actual.Code)"
    Set-Log $t15

    # ---- 10. Noise / malformed subcheck lines ----
    Set-Log ($t15 + @('unexpected chatter line'))
    Check-Case 'unexpected-line' 'T15' 'UnexpectedOutput' 'chatter'
    Set-Log ($t15 + @('GL_INVALID_OPERATION'))
    Check-Case 'gl-error' 'T15' 'GraphicsError'
    Set-Log ($t15 + @('GL_OUT_OF_MEMORY'))
    Set-Log ($t15 + @('GL_OUT_OF_MEMORY'))
    Check-Case 'gl-error-oom' 'T15' 'GraphicsError'
    Set-Log ($t15 + @('FrameQueueSubcheck id=T15 sub=capacity passed=yes'))
    Check-Case 'malformed-subcheck-observed-missing' 'T15' 'MalformedOutput'
    Set-Log ($t15 + @('FrameQueueSubcheck id=T15 sub=capacity passed=maybe observed=ok=1'))
    Check-Case 'malformed-subcheck-passed' 'T15' 'MalformedOutput'
    Set-Log ($t15 + @('FrameQueueSubcheck id=T15 sub=Bad_Name passed=yes observed=ok=1'))
    Check-Case 'malformed-subcheck-name' 'T15' 'MalformedOutput'
    Set-Log ($t15 + @('FrameQueueSubcheck id=T15 sub=capacity passed=yes observed=a b'))
    Check-Case 'malformed-subcheck-observed-spaces' 'T15' 'MalformedOutput'

    # ---- 11. Focused run via -RequiredSubchecks ----
    $focused = @(
        "FrameRun runId=$identity execution=single"
        'FrameConfig requested=single effective=single fixture=queue'
        'FrameQueueSubcheck id=T15 sub=capacity passed=yes observed=ok=1'
        'FrameQueueStats case=T15 subchecks=1 passed=1 failed=0'
        'FrameCheck id=T15 case=queue/capacity execution=single passed=yes'
    )
    Set-Log $focused
    $actual = Test-FrameQueueCase -CaseId 'T15' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $stdout -Stderr $stderr -RequiredSubchecks @('capacity')
    Check 'required-override-ok' ($actual.Code -ceq 'Ok' -and $actual.Passed -eq $true) "got=$($actual.Code) ($($actual.Detail))"
    $actual = Test-FrameQueueCase -CaseId 'T15' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $stdout -Stderr $stderr
    Check 'required-override-negative' ($actual.Code -ceq 'MissingSubcheck') "got=$($actual.Code)"
    $actual = Test-FrameQueueCase -CaseId 'T15' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $stdout -Stderr $stderr -RequiredSubchecks @('capacity', 'stop-ready')
    Check 'required-override-partial-missing' ($actual.Code -ceq 'MissingSubcheck' -and $actual.Detail -match 'stop-ready') "got=$($actual.Code) ($($actual.Detail))"
    $focused16 = @(
        "FrameRun runId=$identity execution=single"
        'FrameConfig requested=single effective=single fixture=queue'
        'FrameQueueSubcheck id=T16 sub=ordering passed=yes observed=seed=1337,tickets=10000'
        'FrameQueueStats case=T16 subchecks=1 passed=1 failed=0'
        'FrameCheck id=T16 case=queue/ordering execution=single passed=yes'
    )
    Set-Log $focused16
    $actual = Test-FrameQueueCase -CaseId 'T16' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $stdout -Stderr $stderr -RequiredSubchecks @('ordering')
    Check 'T16-required-override-ok' ($actual.Code -ceq 'Ok') "got=$($actual.Code) ($($actual.Detail))"
    Set-Log $focused16

    # ---- 12. Unknown case ----
    $actual = Test-FrameQueueCase -CaseId 'T99' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $stdout -Stderr $stderr
    Check 'unknown-case' ($actual.Code -ceq 'UnknownCase' -and $actual.Passed -eq $false) "got=$($actual.Code)"
    Check 'unknown-subchecks' ((Test-FrameQueueSubchecks -Log $stdout -CaseId 'T99').Code -ceq 'UnknownCase') 'expected UnknownCase'
    Check 'unknown-check' ((Test-FrameQueueCheck -Log $stdout -CaseId 'T99').Code -ceq 'UnknownCase') 'expected UnknownCase'

    # ---- Summary ----
    if ($script:failures.Count -gt 0) {
        $exit = 1
        Say "queue evidence self-test failures=$($script:failures.Count)"
        foreach ($failure in $script:failures) { Say "  failed: $failure" }
        Say "queue evidence self-test passed=no checks=$($script:checks) failed=$($script:failures.Count)"
    } else {
        Say "queue evidence self-test passed=yes checks=$($script:checks)"
    }
} catch {
    $exit = 1
    Say "queue evidence self-test passed=no error=$($_.Exception.Message)"
    Say ("  at: " + ($_.InvocationInfo.PositionMessage -replace "`r?`n", ' '))
} finally {
    try { [IO.File]::WriteAllText($logPath, (($script:logLines -join "`r`n") + "`r`n")) } catch { }
    Remove-Item -LiteralPath $fixtureRoot -Recurse -Force -ErrorAction SilentlyContinue
}
exit $exit

