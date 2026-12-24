# Self-test for tools/editor_evidence.psm1 (M9 T18/T19/T20 editor evidence validator).
# Pure PowerShell 5.1; synthesizes valid T18/T19/T20 logs and many tamper cases,
# counts each assertion, writes a log to audit\run\m9\test_editor_evidence.log
# and exits 0 only when every check passes.
# Usage: powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\test_editor_evidence.ps1
#        [-ModulePath <psm1>] [-Repo <repo root>] [-OutDir <log dir>]
param(
    [string]$ModulePath = (Join-Path $PSScriptRoot 'editor_evidence.psm1'),
    [string]$Repo = '',
    [string]$OutDir = ''
)
$ErrorActionPreference = 'Stop'
if (!$Repo) { $Repo = Split-Path -Parent $PSScriptRoot }
if (!$OutDir) { $OutDir = Join-Path $Repo 'audit\run\m9' }
New-Item -ItemType Directory -Path $OutDir -Force | Out-Null
$logPath = Join-Path $OutDir 'test_editor_evidence.log'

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
        Say "editor evidence check=$Name passed=yes"
    } else {
        $script:failures.Add("$Name ($Detail)")
        Say "editor evidence check=$Name passed=no $Detail"
    }
}

$fixtureRoot = Join-Path ([IO.Path]::GetTempPath()) ('editor-evidence-' + [guid]::NewGuid())
New-Item -ItemType Directory -Path $fixtureRoot | Out-Null
$exit = 0
try {
    Import-Module $ModulePath -Force
    $identity = 'm9-editor-selftest'
    $start = [DateTime]::UtcNow.AddSeconds(-2)
    $stdout = Join-Path $fixtureRoot 'stdout.log'
    $stderr = Join-Path $fixtureRoot 'stderr.log'
    [IO.File]::WriteAllText($stderr, '')
    $script:exitCode = 0

    function Get-DefaultCheckCase([string]$CaseId) {
        switch ($CaseId) {
            'T18' { return 'editor/pick' }
            'T19' { return 'editor/reload' }
            'T20' { return 'editor/preview' }
        }
        return 'editor/pick'
    }
    function New-EditorLines {
        param(
            [string]$CaseId,
            [string[]]$Subs = @(),
            [switch]$NoStats,
            [switch]$StatsOnlySubset,
            [string]$StatsSubchecks = '',
            [string]$StatsPassed = '',
            [string]$StatsFailed = '0',
            [string]$StatsExtra = ' scenarios=3',
            [string]$CheckCase = '',
            [string]$CheckPassed = 'yes',
            [string]$Observed = 'ok=1',
            [string]$Execution = 'single',
            [string]$ContextOwner = '',
            [string]$Sampling = 'exact',
            [string]$Trace = 'off',
            [string]$Backend = 'OpenGL',
            [string]$Fixture = 'editor'
        )
        if (!$ContextOwner) {
            if ($Execution -ceq 'threaded') { $ContextOwner = 'render-thread' } else { $ContextOwner = 'main' }
        }
        $lines = @(
            "FrameRun runId=$identity execution=$Execution"
            "FrameConfig requested=$Execution effective=$Execution sampling=$Sampling trace=$Trace backend=$Backend contextOwner=$ContextOwner fixture=$Fixture"
        )
        if ($Subs.Count -eq 0) { $Subs = @(Get-FrameEditorRequiredSubchecks -CaseId $CaseId) }
        foreach ($sub in $Subs) {
            $lines += "FrameEditorSubcheck id=$CaseId sub=$sub passed=yes observed=$Observed"
        }
        if (!$NoStats) {
            $n = $Subs.Count
            if ($StatsSubchecks) { $n = $StatsSubchecks }
            $p = $n
            if ($StatsPassed) { $p = $StatsPassed }
            $lines += "FrameEditorStats case=$CaseId subchecks=$n passed=$p failed=$StatsFailed$StatsExtra"
        }
        if (!$CheckCase) { $CheckCase = Get-DefaultCheckCase $CaseId }
        $lines += "FrameCheck id=$CaseId case=$CheckCase execution=$Execution passed=$CheckPassed"
        return $lines
    }
    function Set-Log([string[]]$Lines) {
        [IO.File]::WriteAllText($stdout, (($Lines -join "`n") + "`n"))
    }
    function Touch-Log {
        (Get-Item -LiteralPath $stdout).LastWriteTimeUtc = [DateTime]::UtcNow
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
        $actual = Test-FrameEditorCase -CaseId $CaseId -RunId $identity -StartedUtc $start -ExitCode $script:exitCode -Stdout $stdout -Stderr $stderr -Execution $Execution -RequiredSubchecks $RequiredSubchecks
        Check $Name ($actual.Code -ceq $ExpectedCode) "expected=$ExpectedCode got=$($actual.Code) detail=$($actual.Detail)"
        Check "$Name-passed" ($actual.Passed -eq ($ExpectedCode -ceq 'Ok')) "passed=$($actual.Passed) code=$($actual.Code)"
        if ($DetailPattern) { Check "$Name-detail" ($actual.Detail -match $DetailPattern) "detail=$($actual.Detail)" }
    }
    function Replace-Line([string[]]$Lines, [string]$Match, [string]$Pattern, [string]$Replacement) {
        return @($Lines | ForEach-Object { if ($_ -match $Match) { $_ -replace $Pattern, $Replacement } else { $_ } })
    }

    # ---- 1. Required subcheck lists ----
    $req18 = @(Get-FrameEditorRequiredSubchecks -CaseId 'T18')
    $req19 = @(Get-FrameEditorRequiredSubchecks -CaseId 'T19')
    $req20 = @(Get-FrameEditorRequiredSubchecks -CaseId 'T20')
    Check 'required-T18-count' ($req18.Count -eq 7) "count=$($req18.Count)"
    Check 'required-T18-order' (($req18 -join ',') -ceq 'press-pins-ticket,moving-hit,box-hit,stale-projection,same-id-reuse,no-first-frame,miss-clears') "list=$($req18 -join ',')"
    Check 'required-T19-count' ($req19.Count -eq 7) "count=$($req19.Count)"
    Check 'required-T19-order' (($req19 -join ',') -ceq 'prepare-failure,edit-during-prepare,duplicate-submit,late-old-receipt,post-commit-failure,post-swap,first-swap-gate') "list=$($req19 -join ',')"
    Check 'required-T20-count' ($req20.Count -eq 8) "count=$($req20.Count)"
    Check 'required-T20-order' (($req20 -join ',') -ceq 'clock-freeze,param-change,apply,save-reopen,undo-redo,f5-cancel,f5-confirm,switch-100') "list=$($req20 -join ',')"
    Check 'required-unknown-empty' (@(Get-FrameEditorRequiredSubchecks -CaseId 'T99').Count -eq 0) 'expected empty'

    # ---- 2. Valid T18/T19/T20 logs ----
    $t18 = @(New-EditorLines 'T18')
    $t19 = @(New-EditorLines 'T19')
    $t20 = @(New-EditorLines 'T20')
    Set-Log $t18
    Check-Case 'complete-T18' 'T18' 'Ok' 'T18/editor/pick execution=single subchecks=7'
    $okResult = Test-FrameEditorCase -CaseId 'T18' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $stdout -Stderr $stderr
    Check 'result-fields' ($okResult.CaseId -ceq 'T18' -and $okResult.ExpectedCase -ceq 'editor/pick' -and $okResult.Execution -ceq 'single' -and @($okResult.Reasons).Count -eq 0) 'result object mismatch'
    Check 'result-subchecks' (@($okResult.Subchecks).Count -eq 7 -and $okResult.Subchecks[0].Sub -ceq 'press-pins-ticket' -and $okResult.Subchecks[6].Sub -ceq 'miss-clears') 'result subchecks mismatch'
    Check 'result-stats' ($okResult.Stats.ContainsKey('T18') -and $okResult.Stats['T18'].Values['subchecks'] -ceq '7' -and $okResult.Stats['T18'].Values['passed'] -ceq '7' -and $okResult.Stats['T18'].Values['failed'] -ceq '0' -and $okResult.Stats['T18'].Values['scenarios'] -ceq '3') 'result stats mismatch'
    Set-Log $t19
    Check-Case 'complete-T19' 'T19' 'Ok' 'T19/editor/reload execution=single subchecks=7'
    Set-Log $t20
    Check-Case 'complete-T20' 'T20' 'Ok' 'T20/editor/preview execution=single subchecks=8'

    # ---- 3. Parsing (Path / Stdout / Lines) and direct helpers ----
    Set-Log $t18
    $parsed = Read-FrameEditorLog -Path $stdout
    Check 'parse-run' (@($parsed.Runs).Count -eq 1 -and $parsed.Runs[0].RunId -ceq $identity -and $parsed.Runs[0].Execution -ceq 'single') 'run mismatch'
    Check 'parse-config-count' (@($parsed.Configs).Count -eq 1) "count=$(@($parsed.Configs).Count)"
    Check 'parse-config-values' ($parsed.Configs[0].Values['requested'] -ceq 'single' -and $parsed.Configs[0].Values['effective'] -ceq 'single' -and $parsed.Configs[0].Values['sampling'] -ceq 'exact' -and $parsed.Configs[0].Values['trace'] -ceq 'off' -and $parsed.Configs[0].Values['backend'] -ceq 'OpenGL' -and $parsed.Configs[0].Values['contextOwner'] -ceq 'main' -and $parsed.Configs[0].Values['fixture'] -ceq 'editor') 'config values mismatch'
    Check 'parse-subcheck-count' (@($parsed.Subchecks).Count -eq 7) "count=$(@($parsed.Subchecks).Count)"
    Check 'parse-subcheck-first' ($parsed.Subchecks[0].Id -ceq 'T18' -and $parsed.Subchecks[0].Sub -ceq 'press-pins-ticket' -and $parsed.Subchecks[0].Passed -eq $true -and $parsed.Subchecks[0].Observed -ceq 'ok=1') 'first subcheck mismatch'
    Check 'parse-check-count' (@($parsed.Checks).Count -eq 1 -and $parsed.Checks[0].Id -ceq 'T18' -and $parsed.Checks[0].Case -ceq 'editor/pick' -and $parsed.Checks[0].Execution -ceq 'single' -and $parsed.Checks[0].Passed -eq $true) 'check mismatch'
    Check 'parse-stats' ($parsed.Stats.ContainsKey('T18') -and $parsed.Stats['T18'].Values['subchecks'] -ceq '7' -and $parsed.Stats['T18'].Values['passed'] -ceq '7' -and $parsed.Stats['T18'].Values['failed'] -ceq '0') 'stats mismatch'
    Check 'parse-clean' (@($parsed.FormatErrors).Count -eq 0 -and @($parsed.Unexpected).Count -eq 0) 'format/unexpected not empty'
    $parsedStdout = Read-FrameEditorLog -Stdout $stdout
    Check 'parse-stdout-param' (@($parsedStdout.Subchecks).Count -eq 7 -and @($parsedStdout.Checks).Count -eq 1) 'stdout param mismatch'
    $rawLines = @([IO.File]::ReadAllLines($stdout))
    $parsedLines = Read-FrameEditorLog -Lines $rawLines
    Check 'parse-lines-param' (@($parsedLines.Runs).Count -eq 1 -and @($parsedLines.Configs).Count -eq 1 -and @($parsedLines.Subchecks).Count -eq 7 -and @($parsedLines.Stats).Count -eq 1) 'lines param mismatch'
    $subDirectPath = Test-FrameEditorSubchecks -Log $stdout -CaseId 'T18'
    Check 'direct-subchecks-path' ($subDirectPath.Code -ceq 'Ok') "got=$($subDirectPath.Code)"
    $subDirectLog = Test-FrameEditorSubchecks -Log $parsed -CaseId 'T18'
    Check 'direct-subchecks-log' ($subDirectLog.Code -ceq 'Ok') "got=$($subDirectLog.Code)"
    $subDirectArray = Test-FrameEditorSubchecks -CaseId 'T18' -Subchecks $parsed.Subchecks -RequiredSubchecks @('moving-hit')
    Check 'direct-subchecks-array' ($subDirectArray.Code -ceq 'Ok') "got=$($subDirectArray.Code)"
    $subDirectArrayBad = Test-FrameEditorSubchecks -CaseId 'T18' -Subchecks $parsed.Subchecks -RequiredSubchecks @('nope')
    Check 'direct-subchecks-array-unknown-required' ($subDirectArrayBad.Code -ceq 'UnknownSubcheck') "got=$($subDirectArrayBad.Code)"
    $chkDirect = Test-FrameEditorCheck -Log $stdout -CaseId 'T18'
    Check 'direct-check' ($chkDirect.Code -ceq 'Ok') "got=$($chkDirect.Code)"
    $chkDirectArray = Test-FrameEditorCheck -CaseId 'T18' -Checks $parsed.Checks
    Check 'direct-check-array' ($chkDirectArray.Code -ceq 'Ok') "got=$($chkDirectArray.Code)"
    $chkExplicit = Test-FrameEditorCheck -Log $stdout -CaseId 'T18' -ExpectedCase 'editor/reload'
    Check 'direct-check-expected-case' ($chkExplicit.Code -ceq 'WrongCase') "got=$($chkExplicit.Code)"

    # Observed token is preserved verbatim (single token, punctuation allowed).
    Set-Log @(New-EditorLines 'T18' -Observed 'picks=12,hits=9,misses=3')
    $parsedObs = Read-FrameEditorLog -Path $stdout
    $obsOk = $true
    foreach ($entry in @($parsedObs.Subchecks)) { if ($entry.Observed -cne 'picks=12,hits=9,misses=3') { $obsOk = $false } }
    Check 'observed-token' ($obsOk -and @($parsedObs.FormatErrors).Count -eq 0) 'observed token not preserved'
    Check-Case 'observed-token-case' 'T18' 'Ok'

    # Empty lines are ignored.
    Set-Log (@('', '') + $t18 + @('', ''))
    Check-Case 'blank-lines-ignored' 'T18' 'Ok'

    # ---- 4. FrameRun failures ----
    Set-Log @(Replace-Line $t18 '^FrameRun ' "runId=$identity" 'runId=other-run')
    Check-Case 'wrong-run' 'T18' 'WrongRun' 'WrongRun'
    Set-Log @(Replace-Line $t18 '^FrameRun ' 'execution=single' 'execution=threaded')
    Check-Case 'wrong-execution-run' 'T18' 'WrongRun' 'threaded expected=m9-editor-selftest/single'
    Set-Log @($t18 | Where-Object { $_ -notmatch '^FrameRun ' })
    Check-Case 'missing-run' 'T18' 'MissingRun'
    Set-Log ($t18 + @("FrameRun runId=$identity execution=single"))
    Check-Case 'duplicate-run' 'T18' 'DuplicateRun'
    Set-Log ($t18 + @('FrameRun runId=bad run execution=single'))
    Check-Case 'malformed-run' 'T18' 'MalformedOutput'

    # ---- 5. FrameConfig failures ----
    Set-Log @(Replace-Line $t18 '^FrameConfig ' 'requested=single' 'requested=threaded')
    Check-Case 'config-requested' 'T18' 'WrongConfig' 'requested=threaded'
    Set-Log @(Replace-Line $t18 '^FrameConfig ' 'effective=single' 'effective=threaded')
    Check-Case 'config-effective' 'T18' 'WrongConfig' 'effective=threaded'
    Set-Log @(Replace-Line $t18 '^FrameConfig ' 'sampling=exact' 'sampling=coarse')
    Check-Case 'config-sampling' 'T18' 'WrongConfig' 'sampling=coarse'
    Set-Log @(Replace-Line $t18 '^FrameConfig ' 'trace=off' 'trace=on')
    Check-Case 'config-trace' 'T18' 'WrongConfig' 'trace=on'
    Set-Log @(Replace-Line $t18 '^FrameConfig ' 'backend=OpenGL' 'backend=Vulkan')
    Check-Case 'config-backend' 'T18' 'WrongConfig' 'backend=Vulkan'
    Set-Log @(Replace-Line $t18 '^FrameConfig ' 'contextOwner=main' 'contextOwner=render-thread')
    Check-Case 'config-owner' 'T18' 'WrongConfig' 'contextOwner=render-thread'
    Set-Log @(Replace-Line $t18 '^FrameConfig ' ' fixture=editor' '')
    Check-Case 'config-missing-fixture' 'T18' 'WrongConfig' 'missing fixture'
    Set-Log @(Replace-Line $t18 '^FrameConfig ' 'fixture=editor' 'fixture=')
    Check-Case 'config-empty-fixture' 'T18' 'MalformedOutput'
    Set-Log @($t18 | Where-Object { $_ -notmatch '^FrameConfig ' })
    Check-Case 'config-missing' 'T18' 'MissingConfig'
    Set-Log ($t18 + @('FrameConfig requested=single effective=single sampling=exact trace=off backend=OpenGL contextOwner=main fixture=editor'))
    Check-Case 'config-duplicate' 'T18' 'DuplicateConfig'

    # ---- 6. FrameCheck failures ----
    Set-Log @(Replace-Line $t18 '^FrameCheck ' 'case=editor/pick' 'case=editor/reload')
    Check-Case 'check-wrong-case' 'T18' 'WrongCase' 'editor/reload'
    Set-Log @(Replace-Line $t18 '^FrameCheck ' 'id=T18' 'id=T19')
    Check-Case 'check-wrong-id' 'T18' 'WrongCheckId' 'T19 expected T18'
    Set-Log @(Replace-Line $t18 '^FrameCheck ' 'execution=single' 'execution=threaded')
    Check-Case 'check-wrong-execution' 'T18' 'WrongExecution' 'threaded expected single'
    Set-Log @(Replace-Line $t18 '^FrameCheck ' 'passed=yes' 'passed=no')
    Check-Case 'check-failed' 'T18' 'FailedCheck'
    Set-Log @($t18 | Where-Object { $_ -notmatch '^FrameCheck ' })
    Check-Case 'check-missing' 'T18' 'MissingCheck'
    Set-Log ($t18 + @('FrameCheck id=T18 case=editor/pick execution=single passed=yes'))
    Check-Case 'check-duplicate' 'T18' 'DuplicateCheck'
    Set-Log @(Replace-Line $t18 '^FrameCheck ' 'passed=yes' 'passed=maybe')
    Check-Case 'check-malformed' 'T18' 'MalformedOutput'
    $badCheck = Test-FrameEditorCheck -Log (Read-FrameEditorLog -Path $stdout) -CaseId 'T18'
    Check 'check-malformed-helper' ($badCheck.Code -ceq 'MalformedCheck') "got=$($badCheck.Code)"

    # ---- 7. Subcheck failures ----
    Set-Log @(Replace-Line $t18 'sub=moving-hit' 'passed=yes' 'passed=no')
    Check-Case 'subcheck-failed' 'T18' 'FailedSubcheck' 'moving-hit'
    Set-Log @($t18 | Where-Object { $_ -notmatch 'sub=box-hit' })
    Check-Case 'subcheck-missing' 'T18' 'MissingSubcheck' 'box-hit'
    Set-Log ($t18 + @('FrameEditorSubcheck id=T18 sub=moving-hit passed=yes observed=ok=1'))
    Check-Case 'subcheck-duplicate' 'T18' 'DuplicateSubcheck' 'moving-hit'
    Set-Log ($t18 + @('FrameEditorSubcheck id=T18 sub=extra-probe passed=yes observed=ok=1'))
    Check-Case 'subcheck-unknown' 'T18' 'UnknownSubcheck' 'extra-probe'
    Set-Log ($t18 + @('FrameEditorSubcheck id=T19 sub=press-pins-ticket passed=yes observed=ok=1'))
    Check-Case 'subcheck-wrong-id' 'T18' 'WrongSubcheckId' 'T19/press-pins-ticket'
    Set-Log @(Replace-Line $t18 'sub=press-pins-ticket' ' observed=ok=1' '')
    Check-Case 'subcheck-malformed-no-observed' 'T18' 'MalformedOutput'
    Set-Log @(Replace-Line $t18 'sub=press-pins-ticket' 'observed=ok=1' 'observed=ok 1')
    Check-Case 'subcheck-malformed-two-tokens' 'T18' 'MalformedOutput'
    Set-Log @(Replace-Line $t18 'sub=press-pins-ticket' 'observed=ok=1' 'observed=')
    Check-Case 'subcheck-malformed-empty-observed' 'T18' 'MalformedOutput'
    Set-Log @(Replace-Line $t18 'sub=press-pins-ticket' 'passed=yes' 'passed=si')
    Check-Case 'subcheck-malformed-passed' 'T18' 'MalformedOutput'

    # ---- 8. FrameEditorStats validation ----
    Set-Log @($t18 | Where-Object { $_ -notmatch '^FrameEditorStats ' })
    Check-Case 'stats-missing' 'T18' 'MissingStats' 'case=T18'
    Set-Log @(Replace-Line $t18 '^FrameEditorStats ' 'case=T18' 'case=T19')
    Check-Case 'stats-wrong-case' 'T18' 'WrongStatsCase' 'T19'
    Set-Log @(Replace-Line $t18 '^FrameEditorStats ' ' failed=0' '')
    Check-Case 'stats-missing-field' 'T18' 'MalformedStats' 'missing failed'
    Set-Log @(Replace-Line $t18 '^FrameEditorStats ' 'passed=7' 'passed=seven')
    Check-Case 'stats-nonnumeric' 'T18' 'MalformedStats' 'passed=seven'
    Set-Log @(Replace-Line $t18 '^FrameEditorStats ' 'passed=7' 'passed=-1')
    Check-Case 'stats-negative' 'T18' 'MalformedStats' 'passed=-1'
    Set-Log @(Replace-Line $t18 '^FrameEditorStats ' 'passed=7 failed=0' 'passed=6 failed=1')
    Check-Case 'stats-failed-nonzero' 'T18' 'StatsMismatch' 'expected all passed'
    Set-Log @(Replace-Line $t18 '^FrameEditorStats ' 'subchecks=7' 'subchecks=6')
    Check-Case 'stats-subcheck-count' 'T18' 'StatsMismatch' 'subchecks=6'
    Set-Log @(Replace-Line $t18 '^FrameEditorStats ' 'passed=7' 'passed=8')
    Check-Case 'stats-passed-overflow' 'T18' 'StatsMismatch' 'passed=8'
    Set-Log @($t18 + @('FrameEditorStats case=T18 subchecks=7 passed=7 failed=0'))
    Check-Case 'stats-duplicate' 'T18' 'MalformedOutput' 'duplicate FrameEditorStats'
    Set-Log @(Replace-Line $t18 '^FrameEditorStats ' ' scenarios=3' '')
    Check-Case 'stats-no-extra-keys' 'T18' 'Ok'

    # Focused runs (-RequiredSubchecks): the harness may print only the selected
    # subset; any printed subcheck is still validated.
    $focusedLines = @(
        "FrameRun runId=$identity execution=single"
        'FrameConfig requested=single effective=single sampling=exact trace=off backend=OpenGL contextOwner=main fixture=editor'
        'FrameEditorSubcheck id=T18 sub=moving-hit passed=yes observed=hits=4'
        'FrameEditorStats case=T18 subchecks=1 passed=1 failed=0 scenarios=1'
        'FrameCheck id=T18 case=editor/pick execution=single passed=yes'
    )
    Set-Log $focusedLines
    Check-Case 'focused-subset-ok' 'T18' 'Ok' 'T18/editor/pick execution=single subchecks=1' -RequiredSubchecks @('moving-hit')
    Check-Case 'focused-subset-without-required' 'T18' 'MissingSubcheck'
    Set-Log @(Replace-Line $focusedLines '^FrameEditorStats ' 'subchecks=1 passed=1' 'subchecks=7 passed=7')
    Check-Case 'focused-subset-stats-claims-fixed' 'T18' 'StatsMismatch' 'expected subchecks=1' -RequiredSubchecks @('moving-hit')
    Set-Log @(Replace-Line $focusedLines 'sub=moving-hit' 'passed=yes' 'passed=no')
    Check-Case 'focused-subset-failed' 'T18' 'FailedSubcheck' 'moving-hit' -RequiredSubchecks @('moving-hit')
    Set-Log @($focusedLines + @('FrameEditorSubcheck id=T18 sub=box-hit passed=yes observed=ok=1'))
    Check-Case 'focused-subset-extra-printed-fails' 'T18' 'StatsMismatch' 'expected subchecks=2' -RequiredSubchecks @('moving-hit')
    Set-Log $focusedLines
    Check-Case 'focused-required-not-printed' 'T18' 'MissingSubcheck' 'box-hit' -RequiredSubchecks @('moving-hit', 'box-hit')
    # A focused run whose harness still prints all lines passes with the full
    # statistics block; an explicit full required list also accepts the full log.
    Set-Log $t18
    Check-Case 'focused-full-log-ok' 'T18' 'Ok' -RequiredSubchecks @('box-hit')
    Check-Case 'explicit-full-required-list-ok' 'T18' 'Ok' -RequiredSubchecks @(Get-FrameEditorRequiredSubchecks -CaseId 'T18')
    Set-Log $t20
    Check-Case 'focused-T20-switch-ok' 'T20' 'Ok' 'subchecks=8' -RequiredSubchecks @('switch-100')
    $focusedT19 = @(
        "FrameRun runId=$identity execution=single"
        'FrameConfig requested=single effective=single sampling=exact trace=off backend=OpenGL contextOwner=main fixture=editor'
        'FrameEditorSubcheck id=T19 sub=post-swap passed=yes observed=frozen=1'
        'FrameEditorStats case=T19 subchecks=1 passed=1 failed=0'
        'FrameCheck id=T19 case=editor/reload execution=single passed=yes'
    )
    Set-Log $focusedT19
    Check-Case 'focused-T19-ok' 'T19' 'Ok' 'T19/editor/reload execution=single subchecks=1' -RequiredSubchecks @('post-swap')

    # ---- 9. Process, stderr and file conditions ----
    Set-Log $t18
    $script:exitCode = 5
    Check-Case 'nonzero-exit' 'T18' 'ProcessFailure' 'exit=5'
    $script:exitCode = 0
    [IO.File]::WriteAllText($stderr, "boom`n")
    Check-Case 'unexpected-stderr' 'T18' 'UnexpectedStderr' '5 bytes'
    [IO.File]::WriteAllText($stderr, '')
    Set-Log $t18
    (Get-Item -LiteralPath $stdout).LastWriteTimeUtc = $start.AddSeconds(-10)
    Check-Case 'stale-stdout' 'T18' 'StaleLog' 'stale'
    Touch-Log
    (Get-Item -LiteralPath $stderr).LastWriteTimeUtc = $start.AddSeconds(-10)
    Check-Case 'stale-stderr' 'T18' 'StaleLog' 'stale'
    [IO.File]::WriteAllText($stderr, '')
    Touch-Log
    $actual = Test-FrameEditorCase -CaseId 'T18' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout (Join-Path $fixtureRoot 'missing.log') -Stderr $stderr
    Check 'missing-stdout' ($actual.Code -ceq 'MissingLog' -and $actual.Detail -match 'missing\.log') "got=$($actual.Code) ($($actual.Detail))"
    Set-Log $t18
    $actual = Test-FrameEditorCase -CaseId 'T18' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $stdout -Stderr (Join-Path $fixtureRoot 'missing.err')
    Check 'missing-stderr' ($actual.Code -ceq 'MissingLog' -and $actual.Detail -match 'missing\.err') "got=$($actual.Code) ($($actual.Detail))"
    [IO.File]::WriteAllText($stdout, '')
    $actual = Test-FrameEditorCase -CaseId 'T18' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $stdout -Stderr $stderr
    Check 'empty-stdout' ($actual.Code -ceq 'EmptyLog') "got=$($actual.Code)"

    # ---- 10. Noise, graphics errors and unexpected lines ----
    Set-Log ($t18 + @('Error: something failed'))
    Check-Case 'unexpected-error-line' 'T18' 'UnexpectedOutput' 'Error: something failed'
    Set-Log ($t18 + @('GL_INVALID_VALUE'))
    Check-Case 'graphics-error' 'T18' 'GraphicsError' 'GL_INVALID_VALUE'
    Set-Log ($t18 + @('plain noise'))
    Check-Case 'unexpected-plain-line' 'T18' 'UnexpectedOutput' 'plain noise'
    Set-Log ($t18 + @('FrameEditorCase id=T18'))
    Check-Case 'unexpected-editor-line' 'T18' 'UnexpectedOutput' 'FrameEditorCase'
    Set-Log @(Replace-Line $t18 '^FrameEditorStats ' 'case=T18' 'case=T1')
    Check-Case 'malformed-stats-line' 'T18' 'MalformedOutput' 'malformed FrameEditorStats'
    Set-Log @(Replace-Line $t18 '^FrameEditorStats ' '^FrameEditorStats' 'FrameEditorStat')
    Check-Case 'unexpected-stat-prefix' 'T18' 'UnexpectedOutput' 'FrameEditorStat'

    # ---- 11. Threaded execution ----
    $t18t = @(New-EditorLines 'T18' -Execution 'threaded')
    $t19t = @(New-EditorLines 'T19' -Execution 'threaded')
    $t20t = @(New-EditorLines 'T20' -Execution 'threaded')
    Set-Log $t18t
    $parsedT = Read-FrameEditorLog -Path $stdout
    Check 'threaded-parse-config' ($parsedT.Configs[0].Values['requested'] -ceq 'threaded' -and $parsedT.Configs[0].Values['effective'] -ceq 'threaded' -and $parsedT.Configs[0].Values['contextOwner'] -ceq 'render-thread') 'threaded config mismatch'
    Check 'threaded-parse-run' ($parsedT.Runs[0].Execution -ceq 'threaded' -and $parsedT.Checks[0].Execution -ceq 'threaded') 'threaded run/check mismatch'
    Check-Case 'complete-T18-threaded' 'T18' 'Ok' 'T18/editor/pick execution=threaded subchecks=7' -Execution 'threaded'
    Set-Log $t19t
    Check-Case 'complete-T19-threaded' 'T19' 'Ok' 'T19/editor/reload execution=threaded subchecks=7' -Execution 'threaded'
    Set-Log $t20t
    Check-Case 'complete-T20-threaded' 'T20' 'Ok' 'T20/editor/preview execution=threaded subchecks=8' -Execution 'threaded'
    Set-Log $t18
    Check-Case 'threaded-expected-but-single-log' 'T18' 'WrongRun' 'WrongRun' -Execution 'threaded'
    Set-Log @(New-EditorLines 'T18' -Execution 'threaded' -ContextOwner 'main')
    Check-Case 'threaded-wrong-owner' 'T18' 'WrongConfig' 'contextOwner=main' -Execution 'threaded'
    Set-Log $t18
    $actual = Test-FrameEditorCase -CaseId 'T18' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $stdout -Stderr $stderr -Execution 'bogus'
    Check 'bad-execution' ($actual.Code -ceq 'BadExecution' -and $actual.Passed -eq $false) "got=$($actual.Code)"
    Check 'bad-execution-reason' (@($actual.Reasons | Where-Object { $_ -match '^BadExecution' }).Count -eq 1) "reasons=$($actual.Reasons -join '; ')"

    # ---- 12. Unknown case ----
    Set-Log $t18
    $actual = Test-FrameEditorCase -CaseId 'T99' -RunId $identity -StartedUtc $start -ExitCode 0 -Stdout $stdout -Stderr $stderr
    Check 'unknown-case' ($actual.Code -ceq 'UnknownCase' -and $actual.Passed -eq $false) "got=$($actual.Code)"
    Check 'unknown-subchecks' ((Test-FrameEditorSubchecks -Log $stdout -CaseId 'T99').Code -ceq 'UnknownCase') 'expected UnknownCase'
    Check 'unknown-check' ((Test-FrameEditorCheck -Log $stdout -CaseId 'T99').Code -ceq 'UnknownCase') 'expected UnknownCase'

    # ---- Summary ----
    if ($script:failures.Count -gt 0) {
        $exit = 1
        Say "editor evidence self-test failures=$($script:failures.Count)"
        foreach ($failure in $script:failures) { Say "  failed: $failure" }
        Say "editor evidence self-test passed=no checks=$($script:checks) failed=$($script:failures.Count)"
    } else {
        Say "editor evidence self-test passed=yes checks=$($script:checks)"
    }
} catch {
    $exit = 1
    Say "editor evidence self-test passed=no error=$($_.Exception.Message)"
    Say ("  at: " + ($_.InvocationInfo.PositionMessage -replace "`r?`n", ' '))
} finally {
    try { [IO.File]::WriteAllText($logPath, (($script:logLines -join "`r`n") + "`r`n")) } catch { }
    Remove-Item -LiteralPath $fixtureRoot -Recurse -Force -ErrorAction SilentlyContinue
}
exit $exit
