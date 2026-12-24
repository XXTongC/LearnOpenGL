# Self-test for tools/runtime_evidence.psm1 (M8 T17/T21 runtime evidence validator).
# Pure PowerShell 5.1; synthesizes valid T17/T21 logs and many tamper cases,
# counts each assertion, writes a log to audit\run\m8\test_runtime_evidence.log
# and exits 0 only when every check passes.
# Usage: powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\test_runtime_evidence.ps1
#        [-ModulePath <psm1>] [-Repo <repo root>] [-OutDir <log dir>]
param(
    [string]$ModulePath = (Join-Path $PSScriptRoot 'runtime_evidence.psm1'),
    [string]$Repo = '',
    [string]$OutDir = ''
)
$ErrorActionPreference = 'Stop'
if (!$Repo) { $Repo = Split-Path -Parent $PSScriptRoot }
if (!$OutDir) { $OutDir = Join-Path $Repo 'audit\run\m8' }
New-Item -ItemType Directory -Path $OutDir -Force | Out-Null
$logPath = Join-Path $OutDir 'test_runtime_evidence.log'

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
        Say "runtime evidence check=$Name passed=yes"
    } else {
        $script:failures.Add("$Name ($Detail)")
        Say "runtime evidence check=$Name passed=no $Detail"
    }
}

$fixtureRoot = Join-Path ([IO.Path]::GetTempPath()) ('runtime-evidence-' + [guid]::NewGuid())
New-Item -ItemType Directory -Path $fixtureRoot | Out-Null
$exit = 0
try {
    Import-Module $ModulePath -Force
    $identity = 'm8-runtime-selftest'
    $start = [DateTime]::UtcNow.AddSeconds(-2)
    $stdout = Join-Path $fixtureRoot 'stdout.log'
    $stderr = Join-Path $fixtureRoot 'stderr.log'
    [IO.File]::WriteAllText($stderr, '')
    $script:exitCode = 0

    function Get-DefaultCheckCase([string]$CaseId) {
        if ($CaseId -ceq 'T21') { return 'runtime/resize' }
        return 'runtime/lifecycle'
    }
    function New-RuntimeLines {
        param(
            [string]$CaseId,
            [string[]]$Subs = @(),
            [switch]$NoStats,
            [string]$CheckCase = '',
            [string]$CheckPassed = 'yes',
            [string]$Observed = 'ok=1',
            [string]$Execution = 'single',
            [string]$ContextOwner = '',
            [string]$Sampling = 'exact',
            [string]$Trace = 'off',
            [string]$Backend = 'OpenGL',
            [string]$Fixture = 'solar'
        )
        if (!$ContextOwner) {
            if ($Execution -ceq 'threaded') { $ContextOwner = 'render-thread' } else { $ContextOwner = 'main' }
        }
        $lines = @(
            "FrameRun runId=$identity execution=$Execution"
            "FrameConfig requested=$Execution effective=$Execution sampling=$Sampling trace=$Trace backend=$Backend contextOwner=$ContextOwner fixture=$Fixture"
        )
        if ($Subs.Count -eq 0) { $Subs = @(Get-FrameRuntimeRequiredSubchecks -CaseId $CaseId) }
        foreach ($sub in $Subs) {
            $lines += "FrameRuntimeSubcheck id=$CaseId sub=$sub passed=yes observed=$Observed"
        }
        if (!$NoStats) {
            $lines += "FrameRuntimeStats case=$CaseId subchecks=$($Subs.Count) passed=$($Subs.Count) failed=0"
        }
        if (!$CheckCase) { $CheckCase = Get-DefaultCheckCase $CaseId }
        $lines += "FrameCheck id=$CaseId case=$CheckCase execution=$Execution passed=$CheckPassed"
        return $lines
    }
    function Set-Log([string[]]$Lines) {
        [IO.File]::WriteAllText($stdout, (($Lines -join "`n") + "`n"))
    }
    function Check-Case {
        param(
            [string]$Name,
            [string]$CaseId,
            [string]$ExpectedCode,
            [string]$DetailPattern = '',
            [string]$Execution = 'single',
            [string[]]$RequiredSubchecks = @()
        )
        $actual = Test-FrameRuntimeCase -CaseId $CaseId -RunId $identity -StartedUtc $start -ExitCode $script:exitCode -Stdout $stdout -Stderr $stderr -Execution $Execution -RequiredSubchecks $RequiredSubchecks
        Check $Name ($actual.Code -ceq $ExpectedCode) "expected=$ExpectedCode got=$($actual.Code) detail=$($actual.Detail)"
        Check "$Name-passed" ($actual.Passed -eq ($ExpectedCode -ceq 'Ok')) "passed=$($actual.Passed) code=$($actual.Code)"
        if ($DetailPattern) { Check "$Name-detail" ($actual.Detail -match $DetailPattern) "detail=$($actual.Detail)" }
    }
    function Replace-Line([string[]]$Lines, [string]$Match, [string]$Pattern, [string]$Replacement) {
        return @($Lines | ForEach-Object { if ($_ -match $Match) { $_ -replace $Pattern, $Replacement } else { $_ } })
    }

    # ---- 1. Required subcheck lists ----
    $req17 = @(Get-FrameRuntimeRequiredSubchecks -CaseId 'T17')
    $req21 = @(Get-FrameRuntimeRequiredSubchecks -CaseId 'T21')
    Check 'required-T17-count' ($req17.Count -eq 7) "count=$($req17.Count)"
    Check 'required-T17-order' (($req17 -join ',') -ceq 'unbound,device-start-failure,content-prepare-failure,empty-queue-close,full-queue-close,execution-failure,shutdown-handshake') "list=$($req17 -join ',')"
    Check 'required-T21-count' ($req21.Count -eq 4) "count=$($req21.Count)"
    Check 'required-T21-order' (($req21 -join ',') -ceq 'resize-rounds,allocation-failure,lost-surface,capture-chain') "list=$($req21 -join ',')"
    Check 'required-unknown-empty' (@(Get-FrameRuntimeRequiredSubchecks -CaseId 'T99').Count -eq 0) 'expected empty'

    # ---- 2. Valid T17 and T21 logs ----
    $t17 = @(New-RuntimeLines 'T17')
    $t21 = @(New-RuntimeLines 'T21')
    Set-Log $t17
    Check-Case 'complete-T17' 'T17' 'Ok' 'T17/runtime/lifecycle execution=single subchecks=7'
    $okResult = Test-FrameRuntimeCase -CaseId 'T17' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $stdout -Stderr $stderr
    Check 'result-fields' ($okResult.CaseId -ceq 'T17' -and $okResult.ExpectedCase -ceq 'runtime/lifecycle' -and $okResult.Execution -ceq 'single' -and @($okResult.Reasons).Count -eq 0) 'result object mismatch'
    Check 'result-subchecks' (@($okResult.Subchecks).Count -eq 7 -and $okResult.Subchecks[0].Sub -ceq 'unbound' -and $okResult.Subchecks[6].Sub -ceq 'shutdown-handshake') 'result subchecks mismatch'
    Check 'result-stats' ($okResult.Stats.ContainsKey('T17') -and $okResult.Stats['T17'].Values['subchecks'] -ceq '7' -and $okResult.Stats['T17'].Values['passed'] -ceq '7' -and $okResult.Stats['T17'].Values['failed'] -ceq '0') 'result stats mismatch'
    Set-Log $t21
    Check-Case 'complete-T21' 'T21' 'Ok' 'T21/runtime/resize execution=single subchecks=4'

    # ---- 3. Parsing (Path / Stdout / Lines) and direct helpers ----
    Set-Log $t17
    $parsed = Read-FrameRuntimeLog -Path $stdout
    Check 'parse-run' (@($parsed.Runs).Count -eq 1 -and $parsed.Runs[0].RunId -ceq $identity -and $parsed.Runs[0].Execution -ceq 'single') 'run mismatch'
    Check 'parse-config-count' (@($parsed.Configs).Count -eq 1) "count=$(@($parsed.Configs).Count)"
    Check 'parse-config-values' ($parsed.Configs[0].Values['requested'] -ceq 'single' -and $parsed.Configs[0].Values['effective'] -ceq 'single' -and $parsed.Configs[0].Values['sampling'] -ceq 'exact' -and $parsed.Configs[0].Values['trace'] -ceq 'off' -and $parsed.Configs[0].Values['backend'] -ceq 'OpenGL' -and $parsed.Configs[0].Values['contextOwner'] -ceq 'main' -and $parsed.Configs[0].Values['fixture'] -ceq 'solar') 'config values mismatch'
    Check 'parse-subcheck-count' (@($parsed.Subchecks).Count -eq 7) "count=$(@($parsed.Subchecks).Count)"
    Check 'parse-subcheck-first' ($parsed.Subchecks[0].Id -ceq 'T17' -and $parsed.Subchecks[0].Sub -ceq 'unbound' -and $parsed.Subchecks[0].Passed -eq $true -and $parsed.Subchecks[0].Observed -ceq 'ok=1') 'first subcheck mismatch'
    Check 'parse-check-count' (@($parsed.Checks).Count -eq 1 -and $parsed.Checks[0].Id -ceq 'T17' -and $parsed.Checks[0].Case -ceq 'runtime/lifecycle' -and $parsed.Checks[0].Execution -ceq 'single' -and $parsed.Checks[0].Passed -eq $true) 'check mismatch'
    Check 'parse-stats' ($parsed.Stats.ContainsKey('T17') -and $parsed.Stats['T17'].Values['subchecks'] -ceq '7' -and $parsed.Stats['T17'].Values['passed'] -ceq '7' -and $parsed.Stats['T17'].Values['failed'] -ceq '0') 'stats mismatch'
    Check 'parse-clean' (@($parsed.FormatErrors).Count -eq 0 -and @($parsed.Unexpected).Count -eq 0) 'format/unexpected not empty'
    $parsedStdout = Read-FrameRuntimeLog -Stdout $stdout
    Check 'parse-stdout-param' (@($parsedStdout.Subchecks).Count -eq 7 -and @($parsedStdout.Checks).Count -eq 1) 'stdout param mismatch'
    $rawLines = @([IO.File]::ReadAllLines($stdout))
    $parsedLines = Read-FrameRuntimeLog -Lines $rawLines
    Check 'parse-lines-param' (@($parsedLines.Runs).Count -eq 1 -and @($parsedLines.Configs).Count -eq 1 -and @($parsedLines.Subchecks).Count -eq 7 -and @($parsedLines.Stats).Count -eq 1) 'lines param mismatch'
    $subDirectPath = Test-FrameRuntimeSubchecks -Log $stdout -CaseId 'T17'
    Check 'direct-subchecks-path' ($subDirectPath.Code -ceq 'Ok') "got=$($subDirectPath.Code)"
    $subDirectLog = Test-FrameRuntimeSubchecks -Log $parsed -CaseId 'T17'
    Check 'direct-subchecks-log' ($subDirectLog.Code -ceq 'Ok') "got=$($subDirectLog.Code)"
    $subDirectArray = Test-FrameRuntimeSubchecks -CaseId 'T17' -Subchecks $parsed.Subchecks -RequiredSubchecks @('unbound')
    Check 'direct-subchecks-array' ($subDirectArray.Code -ceq 'Ok') "got=$($subDirectArray.Code)"
    $subDirectArrayBad = Test-FrameRuntimeSubchecks -CaseId 'T17' -Subchecks $parsed.Subchecks -RequiredSubchecks @('nope')
    Check 'direct-subchecks-array-unknown-required' ($subDirectArrayBad.Code -ceq 'UnknownSubcheck') "got=$($subDirectArrayBad.Code)"
    $chkDirect = Test-FrameRuntimeCheck -Log $stdout -CaseId 'T17'
    Check 'direct-check' ($chkDirect.Code -ceq 'Ok') "got=$($chkDirect.Code)"
    $chkDirectArray = Test-FrameRuntimeCheck -CaseId 'T17' -Checks $parsed.Checks
    Check 'direct-check-array' ($chkDirectArray.Code -ceq 'Ok') "got=$($chkDirectArray.Code)"
    $chkExplicit = Test-FrameRuntimeCheck -Log $stdout -CaseId 'T17' -ExpectedCase 'runtime/resize'
    Check 'direct-check-expected-case' ($chkExplicit.Code -ceq 'WrongCase') "got=$($chkExplicit.Code)"

    # Observed token is preserved verbatim (single token, punctuation allowed).
    Set-Log @(New-RuntimeLines 'T21' -Observed 'rounds=100,min=0,ok=1')
    $parsedObs = Read-FrameRuntimeLog -Path $stdout
    $obsOk = $true
    foreach ($entry in @($parsedObs.Subchecks)) { if ($entry.Observed -cne 'rounds=100,min=0,ok=1') { $obsOk = $false } }
    Check 'observed-token' ($obsOk -and @($parsedObs.FormatErrors).Count -eq 0) 'observed token not preserved'
    Check-Case 'observed-token-case' 'T21' 'Ok'

    # Empty lines are ignored.
    Set-Log (@('', '') + $t17 + @('', ''))
    Check-Case 'blank-lines-ignored' 'T17' 'Ok'

    # ---- 4. FrameRun failures ----
    Set-Log @(Replace-Line $t17 '^FrameRun ' "runId=$identity" 'runId=other-run')
    Check-Case 'wrong-run' 'T17' 'WrongRun' 'WrongRun'
    Set-Log @(Replace-Line $t17 '^FrameRun ' 'execution=single' 'execution=threaded')
    Check-Case 'wrong-execution-run' 'T17' 'WrongRun' 'threaded expected=m8-runtime-selftest/single'
    Set-Log @($t17 | Where-Object { $_ -notmatch '^FrameRun ' })
    Check-Case 'missing-run' 'T17' 'MissingRun'
    Set-Log ($t17 + @("FrameRun runId=$identity execution=single"))
    Check-Case 'duplicate-run' 'T17' 'DuplicateRun'
    Set-Log ($t17 + @('FrameRun runId=bad run execution=single'))
    Check-Case 'malformed-run' 'T17' 'MalformedOutput'
    Set-Log ($t17 + @('FrameRun runId=other-run execution=single'))
    Check-Case 'extra-other-run' 'T17' 'DuplicateRun'

    # ---- 5. FrameConfig failures ----
    Set-Log @($t17 | Where-Object { $_ -notmatch '^FrameConfig ' })
    Check-Case 'missing-config' 'T17' 'MissingConfig'
    Set-Log ($t17 + @('FrameConfig requested=single effective=single sampling=exact trace=off backend=OpenGL contextOwner=main fixture=solar'))
    Check-Case 'duplicate-config' 'T17' 'DuplicateConfig'
    Set-Log @(Replace-Line $t17 '^FrameConfig ' 'requested=single' 'requested=threaded')
    Check-Case 'wrong-config-requested' 'T17' 'WrongConfig' 'requested=threaded'
    Set-Log @(Replace-Line $t17 '^FrameConfig ' 'effective=single' 'effective=threaded')
    Check-Case 'wrong-config-effective' 'T17' 'WrongConfig' 'effective=threaded'
    Set-Log @(Replace-Line $t17 '^FrameConfig ' 'sampling=exact' 'sampling=nearest')
    Check-Case 'wrong-config-sampling' 'T17' 'WrongConfig' 'sampling=nearest'
    Set-Log @(Replace-Line $t17 '^FrameConfig ' 'trace=off' 'trace=on')
    Check-Case 'wrong-config-trace' 'T17' 'WrongConfig' 'trace=on'
    Set-Log @(Replace-Line $t17 '^FrameConfig ' 'backend=OpenGL' 'backend=Vulkan')
    Check-Case 'wrong-config-backend' 'T17' 'WrongConfig' 'backend=Vulkan'
    Set-Log @(Replace-Line $t17 '^FrameConfig ' 'contextOwner=main' 'contextOwner=render-thread')
    Check-Case 'wrong-config-context-owner' 'T17' 'WrongConfig' 'contextOwner=render-thread'
    Set-Log @(Replace-Line $t17 '^FrameConfig ' 'contextOwner=main' 'contextOwner=render-thread')
    Check-Case 'wrong-config-owner-threaded-expected' 'T17' 'WrongConfig' 'expected=main' -Execution 'single'
    Set-Log @(Replace-Line $t17 '^FrameConfig ' ' fixture=solar' '')
    Check-Case 'wrong-config-missing-fixture' 'T17' 'WrongConfig' 'missing fixture'
    Set-Log @(Replace-Line $t17 '^FrameConfig ' ' sampling=exact' '')
    Check-Case 'wrong-config-missing-sampling' 'T17' 'WrongConfig' 'missing sampling'
    Set-Log @(Replace-Line $t17 '^FrameConfig ' ' trace=off' '')
    Check-Case 'wrong-config-missing-trace' 'T17' 'WrongConfig' 'missing trace'
    Set-Log @(Replace-Line $t17 '^FrameConfig ' ' backend=OpenGL' '')
    Check-Case 'wrong-config-missing-backend' 'T17' 'WrongConfig' 'missing backend'
    Set-Log @(Replace-Line $t17 '^FrameConfig ' ' contextOwner=main' '')
    Check-Case 'wrong-config-missing-owner' 'T17' 'WrongConfig' 'missing contextOwner'
    Set-Log @($t17 | ForEach-Object { if ($_ -cmatch '^FrameConfig ') { 'FrameConfig effective=single sampling=exact trace=off backend=OpenGL contextOwner=main fixture=solar' } else { $_ } })
    Check-Case 'wrong-config-missing-requested' 'T17' 'WrongConfig' 'missing requested'
    Set-Log @($t17 | ForEach-Object { if ($_ -cmatch '^FrameConfig ') { 'FrameConfig requested single effective single' } else { $_ } })
    Check-Case 'malformed-config' 'T17' 'MalformedOutput'
    Set-Log @(Replace-Line $t17 '^FrameConfig ' 'fixture=solar' 'fixture=solar seed=1337 rounds=100')
    Check-Case 'config-extra-fields' 'T17' 'Ok'
    Set-Log @(Replace-Line $t17 '^FrameConfig ' 'fixture=solar' 'fixture=solar-arena')
    Check-Case 'config-fixture-token-any' 'T17' 'Ok'

    # ---- 6. FrameCheck failures ----
    Set-Log @($t17 | Where-Object { $_ -notmatch '^FrameCheck ' })
    Check-Case 'missing-check' 'T17' 'MissingCheck'
    Set-Log ($t17 + @($t17[-1]))
    Check-Case 'duplicate-check' 'T17' 'DuplicateCheck'
    Set-Log @(New-RuntimeLines 'T17' -CheckPassed 'no')
    Check-Case 'failed-check' 'T17' 'FailedCheck' 'FailedCheck'
    Set-Log @(New-RuntimeLines 'T17' -CheckCase 'runtime/resize')
    Check-Case 'wrong-case' 'T17' 'WrongCase' 'runtime/resize'
    Set-Log @(Replace-Line $t17 '^FrameCheck ' 'id=T17' 'id=T21')
    Check-Case 'wrong-check-id' 'T17' 'WrongCheckId'
    Set-Log @(Replace-Line $t17 '^FrameCheck ' 'execution=single' 'execution=threaded')
    Check-Case 'wrong-execution-check' 'T17' 'WrongExecution' 'threaded'
    Set-Log ($t17 + @('FrameCheck id=T17 case=runtime/lifecycle execution=single passed=yes extra=1'))
    Check-Case 'malformed-check' 'T17' 'MalformedOutput'
    Set-Log ($t17 + @('FrameCheck id=T17 case=runtime/lifecycle execution=single passed=yes'))
    Check-Case 'extra-check' 'T17' 'DuplicateCheck'

    # ---- 7. Subcheck failures ----
    Set-Log @($t17 | Where-Object { $_ -notmatch 'sub=unbound ' })
    Check-Case 'missing-subcheck' 'T17' 'MissingSubcheck' 'unbound'
    Set-Log @($t17 | Where-Object { $_ -notmatch 'sub=shutdown-handshake ' })
    Check-Case 'missing-subcheck-last' 'T17' 'MissingSubcheck' 'shutdown-handshake'
    Set-Log @($t17 | ForEach-Object { if ($_ -match 'sub=device-start-failure ') { $_ -replace 'passed=yes', 'passed=no' } else { $_ } })
    Check-Case 'failed-subcheck' 'T17' 'FailedSubcheck' 'device-start-failure'
    Set-Log ($t17 + @('FrameRuntimeSubcheck id=T17 sub=unbound passed=yes observed=ok=1'))
    Check-Case 'duplicate-subcheck' 'T17' 'DuplicateSubcheck' 'unbound'
    Set-Log ($t17 + @('FrameRuntimeSubcheck id=T21 sub=unbound passed=yes observed=ok=1'))
    Check-Case 'wrong-subcheck-id' 'T17' 'WrongSubcheckId' 'T21/unbound'
    Set-Log ($t17 + @('FrameRuntimeSubcheck id=T17 sub=custom-sub passed=yes observed=ok=1'))
    Check-Case 'unknown-subcheck' 'T17' 'UnknownSubcheck' 'custom-sub'
    Set-Log ($t17 + @('FrameRuntimeSubcheck id=T17 sub=resize-rounds passed=yes observed=ok=1'))
    Check-Case 'foreign-subcheck' 'T17' 'UnknownSubcheck' 'resize-rounds'
    Set-Log @($t21 | Where-Object { $_ -notmatch 'sub=capture-chain ' })
    Check-Case 'T21-missing-subcheck' 'T21' 'MissingSubcheck' 'capture-chain'
    Set-Log @($t21 | ForEach-Object { if ($_ -match 'sub=lost-surface ') { $_ -replace 'passed=yes', 'passed=no' } else { $_ } })
    Check-Case 'T21-failed-subcheck' 'T21' 'FailedSubcheck' 'lost-surface'
    Set-Log ($t21 + @('FrameRuntimeSubcheck id=T21 sub=capture-chain passed=yes observed=ok=1'))
    Check-Case 'T21-duplicate-subcheck' 'T21' 'DuplicateSubcheck'
    Set-Log ($t21 + @('FrameRuntimeSubcheck id=T21 sub=unbound passed=yes observed=ok=1'))
    Check-Case 'T21-foreign-subcheck' 'T21' 'UnknownSubcheck' 'unbound'

    # ---- 8. FrameRuntimeStats failures ----
    Set-Log @($t17 | Where-Object { $_ -notmatch '^FrameRuntimeStats ' })
    Check-Case 'missing-stats' 'T17' 'MissingStats'
    Set-Log @(Replace-Line $t17 '^FrameRuntimeStats ' 'subchecks=7' 'subchecks=6')
    Check-Case 'stats-subchecks-mismatch' 'T17' 'StatsMismatch' 'subchecks=6'
    Set-Log @(Replace-Line $t17 '^FrameRuntimeStats ' 'passed=7' 'passed=6')
    Check-Case 'stats-passed-mismatch' 'T17' 'StatsMismatch' 'passed=6'
    Set-Log @(Replace-Line $t17 '^FrameRuntimeStats ' 'failed=0' 'failed=1')
    Check-Case 'stats-failed-mismatch' 'T17' 'StatsMismatch' 'failed=1'
    Set-Log @(Replace-Line $t17 '^FrameRuntimeStats ' ' failed=0' '')
    Check-Case 'stats-missing-failed' 'T17' 'MalformedStats' 'missing failed'
    Set-Log @(Replace-Line $t17 '^FrameRuntimeStats ' 'subchecks=7' 'subchecks=seven')
    Check-Case 'stats-non-numeric' 'T17' 'MalformedStats' 'subchecks=seven'
    Set-Log @($t17 | ForEach-Object { if ($_ -cmatch '^FrameRuntimeStats ') { 'FrameRuntimeStats case=T21 subchecks=7 passed=7 failed=0' } else { $_ } })
    Check-Case 'stats-wrong-case' 'T17' 'WrongStatsCase' 'T21'
    Set-Log ($t17 + @('FrameRuntimeStats case=T21 subchecks=4 passed=4 failed=0'))
    Check-Case 'stats-extra-case' 'T17' 'WrongStatsCase' 'T21'
    Set-Log ($t17 + @('FrameRuntimeStats case=T17 subchecks=7 passed=7 failed=0'))
    Check-Case 'duplicate-stats' 'T17' 'MalformedOutput'
    Set-Log ($t17 + @('FrameRuntimeStats case=T17 subchecks 7'))
    Check-Case 'malformed-stats' 'T17' 'MalformedOutput'
    Set-Log @(Replace-Line $t17 '^FrameRuntimeStats ' 'failed=0' 'failed=0 rounds=100 resizes=101')
    Check-Case 'stats-extra-fields' 'T17' 'Ok'
    # Stats declaring the fixed total cannot hide missing subcheck lines.
    $declaredOnly = @($t17 | Where-Object { $_ -cnotmatch 'sub=' -and $_ -cnotmatch '^FrameRuntimeStats ' })
    $declaredOnly += @('FrameRuntimeStats case=T17 subchecks=7 passed=7 failed=0', 'FrameCheck id=T17 case=runtime/lifecycle execution=single passed=yes')
    Set-Log $declaredOnly
    Check-Case 'stats-declared-total-but-missing-lines' 'T17' 'MissingSubcheck'

    # ---- 9. Process / stream failures ----
    Set-Log $t17
    $script:exitCode = 1
    Check-Case 'nonzero-exit' 'T17' 'ProcessFailure' 'exit=1'
    $script:exitCode = 0
    [IO.File]::WriteAllText($stderr, 'unexpected diagnostic')
    Check-Case 'stderr' 'T17' 'UnexpectedStderr'
    [IO.File]::WriteAllText($stderr, '')
    [IO.File]::SetLastWriteTimeUtc($stderr, $start.AddSeconds(-60))
    Check-Case 'stale-stderr' 'T17' 'StaleLog'
    [IO.File]::WriteAllText($stderr, '')
    [IO.File]::SetLastWriteTimeUtc($stdout, $start.AddSeconds(-60))
    Check-Case 'stale-stdout' 'T17' 'StaleLog'
    Set-Log $t17
    $missingOut = Join-Path $fixtureRoot 'absent.log'
    $actual = Test-FrameRuntimeCase -CaseId 'T17' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $missingOut -Stderr $stderr
    Check 'missing-stdout' ($actual.Code -ceq 'MissingLog') "got=$($actual.Code)"
    $missingErr = Join-Path $fixtureRoot 'absent.err'
    $actual = Test-FrameRuntimeCase -CaseId 'T17' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $stdout -Stderr $missingErr
    Check 'missing-stderr' ($actual.Code -ceq 'MissingLog') "got=$($actual.Code)"
    [IO.File]::WriteAllText($stdout, '')
    $actual = Test-FrameRuntimeCase -CaseId 'T17' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $stdout -Stderr $stderr
    Check 'empty-stdout' ($actual.Code -ceq 'EmptyLog') "got=$($actual.Code)"
    Set-Log $t17

    # ---- 10. Noise / malformed lines ----
    Set-Log ($t17 + @('unexpected chatter line'))
    Check-Case 'unexpected-line' 'T17' 'UnexpectedOutput' 'chatter'
    Set-Log ($t17 + @('GL_INVALID_OPERATION'))
    Check-Case 'gl-error' 'T17' 'GraphicsError'
    Set-Log ($t17 + @('GL_OUT_OF_MEMORY'))
    Check-Case 'gl-error-oom' 'T17' 'GraphicsError'
    Set-Log ($t17 + @('UNKNOWN_ERROR'))
    Check-Case 'gl-error-unknown' 'T17' 'GraphicsError'
    Set-Log ($t17 + @('Error: device lost'))
    Check-Case 'error-line' 'T17' 'UnexpectedOutput' 'device lost'
    Set-Log ($t17 + @('GraphicsError: context lost'))
    Check-Case 'graphics-error-prose' 'T17' 'UnexpectedOutput' 'context lost'
    Set-Log ($t17 + @('FrameRuntimeSubcheck id=T17 sub=unbound passed=yes'))
    Check-Case 'malformed-subcheck-observed-missing' 'T17' 'MalformedOutput'
    Set-Log ($t17 + @('FrameRuntimeSubcheck id=T17 sub=unbound passed=maybe observed=ok=1'))
    Check-Case 'malformed-subcheck-passed' 'T17' 'MalformedOutput'
    Set-Log ($t17 + @('FrameRuntimeSubcheck id=T17 sub=Bad_Name passed=yes observed=ok=1'))
    Check-Case 'malformed-subcheck-name' 'T17' 'MalformedOutput'
    Set-Log ($t17 + @('FrameRuntimeSubcheck id=T17 sub=unbound passed=yes observed=a b'))
    Check-Case 'malformed-subcheck-observed-spaces' 'T17' 'MalformedOutput'
    Set-Log ($t17 + @('FrameRuntimeSubcheck id=T17 sub=unbound passed=yes observed='))
    Check-Case 'malformed-subcheck-observed-empty' 'T17' 'MalformedOutput'
    Set-Log ($t17 + @('FrameRuntimeSubcheck id=T17 sub=unbound passed=yes observed=ok=1 extra=2'))
    Check-Case 'malformed-subcheck-extra-field' 'T17' 'MalformedOutput'

    # ---- 11. Focused run via -RequiredSubchecks ----
    $focused = @(
        "FrameRun runId=$identity execution=single"
        'FrameConfig requested=single effective=single sampling=exact trace=off backend=OpenGL contextOwner=main fixture=solar'
        'FrameRuntimeSubcheck id=T17 sub=unbound passed=yes observed=ok=1'
        'FrameRuntimeStats case=T17 subchecks=1 passed=1 failed=0'
        'FrameCheck id=T17 case=runtime/lifecycle execution=single passed=yes'
    )
    Set-Log $focused
    $actual = Test-FrameRuntimeCase -CaseId 'T17' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $stdout -Stderr $stderr -RequiredSubchecks @('unbound')
    Check 'required-override-ok' ($actual.Code -ceq 'Ok' -and $actual.Passed -eq $true) "got=$($actual.Code) ($($actual.Detail))"
    $actual = Test-FrameRuntimeCase -CaseId 'T17' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $stdout -Stderr $stderr
    Check 'required-override-negative' ($actual.Code -ceq 'MissingSubcheck') "got=$($actual.Code)"
    $actual = Test-FrameRuntimeCase -CaseId 'T17' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $stdout -Stderr $stderr -RequiredSubchecks @('unbound', 'full-queue-close')
    Check 'required-override-partial-missing' ($actual.Code -ceq 'MissingSubcheck' -and $actual.Detail -match 'full-queue-close') "got=$($actual.Code) ($($actual.Detail))"
    $actual = Test-FrameRuntimeCase -CaseId 'T17' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $stdout -Stderr $stderr -RequiredSubchecks @('unbound', 'nope')
    Check 'required-override-unknown' ($actual.Code -ceq 'UnknownSubcheck' -and $actual.Detail -match 'nope') "got=$($actual.Code) ($($actual.Detail))"
    $focused21 = @(
        "FrameRun runId=$identity execution=single"
        'FrameConfig requested=single effective=single sampling=exact trace=off backend=OpenGL contextOwner=main fixture=solar'
        'FrameRuntimeSubcheck id=T21 sub=resize-rounds passed=yes observed=rounds=100'
        'FrameRuntimeStats case=T21 subchecks=1 passed=1 failed=0'
        'FrameCheck id=T21 case=runtime/resize execution=single passed=yes'
    )
    Set-Log $focused21
    $actual = Test-FrameRuntimeCase -CaseId 'T21' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $stdout -Stderr $stderr -RequiredSubchecks @('resize-rounds')
    Check 'T21-required-override-ok' ($actual.Code -ceq 'Ok') "got=$($actual.Code) ($($actual.Detail))"
    # Full log with an explicit full required list (how the driver calls a
    # filtered run) still passes.
    Set-Log $t17
    $actual = Test-FrameRuntimeCase -CaseId 'T17' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $stdout -Stderr $stderr -RequiredSubchecks @(Get-FrameRuntimeRequiredSubchecks -CaseId 'T17')
    Check 'required-full-list-ok' ($actual.Code -ceq 'Ok') "got=$($actual.Code) ($($actual.Detail))"

    # ---- 12. Threaded execution ----
    $t17t = @(New-RuntimeLines 'T17' -Execution 'threaded')
    $t21t = @(New-RuntimeLines 'T21' -Execution 'threaded')
    Set-Log $t17t
    $parsedT = Read-FrameRuntimeLog -Path $stdout
    Check 'threaded-parse-config' ($parsedT.Configs[0].Values['requested'] -ceq 'threaded' -and $parsedT.Configs[0].Values['effective'] -ceq 'threaded' -and $parsedT.Configs[0].Values['contextOwner'] -ceq 'render-thread') 'threaded config mismatch'
    Check 'threaded-parse-run' ($parsedT.Runs[0].Execution -ceq 'threaded' -and $parsedT.Checks[0].Execution -ceq 'threaded') 'threaded run/check mismatch'
    Check-Case 'complete-T17-threaded' 'T17' 'Ok' 'T17/runtime/lifecycle execution=threaded subchecks=7' -Execution 'threaded'
    Set-Log $t21t
    Check-Case 'complete-T21-threaded' 'T21' 'Ok' 'T21/runtime/resize execution=threaded subchecks=4' -Execution 'threaded'
    Set-Log $t17
    Check-Case 'threaded-expected-but-single-log' 'T17' 'WrongRun' 'WrongRun' -Execution 'threaded'
    Set-Log @(New-RuntimeLines 'T17' -Execution 'threaded' -ContextOwner 'main')
    Check-Case 'threaded-wrong-owner' 'T17' 'WrongConfig' 'contextOwner=main' -Execution 'threaded'
    Set-Log $t17
    $actual = Test-FrameRuntimeCase -CaseId 'T17' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $stdout -Stderr $stderr -Execution 'bogus'
    Check 'bad-execution' ($actual.Code -ceq 'BadExecution' -and $actual.Passed -eq $false) "got=$($actual.Code)"
    Check 'bad-execution-reason' (@($actual.Reasons | Where-Object { $_ -match '^BadExecution' }).Count -eq 1) "reasons=$($actual.Reasons -join '; ')"

    # ---- 13. Unknown case ----
    Set-Log $t17
    $actual = Test-FrameRuntimeCase -CaseId 'T99' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $stdout -Stderr $stderr
    Check 'unknown-case' ($actual.Code -ceq 'UnknownCase' -and $actual.Passed -eq $false) "got=$($actual.Code)"
    Check 'unknown-subchecks' ((Test-FrameRuntimeSubchecks -Log $stdout -CaseId 'T99').Code -ceq 'UnknownCase') 'expected UnknownCase'
    Check 'unknown-check' ((Test-FrameRuntimeCheck -Log $stdout -CaseId 'T99').Code -ceq 'UnknownCase') 'expected UnknownCase'

    # ---- Summary ----
    if ($script:failures.Count -gt 0) {
        $exit = 1
        Say "runtime evidence self-test failures=$($script:failures.Count)"
        foreach ($failure in $script:failures) { Say "  failed: $failure" }
        Say "runtime evidence self-test passed=no checks=$($script:checks) failed=$($script:failures.Count)"
    } else {
        Say "runtime evidence self-test passed=yes checks=$($script:checks)"
    }
} catch {
    $exit = 1
    Say "runtime evidence self-test passed=no error=$($_.Exception.Message)"
    Say ("  at: " + ($_.InvocationInfo.PositionMessage -replace "`r?`n", ' '))
} finally {
    try { [IO.File]::WriteAllText($logPath, (($script:logLines -join "`r`n") + "`r`n")) } catch { }
    Remove-Item -LiteralPath $fixtureRoot -Recurse -Force -ErrorAction SilentlyContinue
}
exit $exit
