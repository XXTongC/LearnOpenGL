# Evidence validator for the M7 T15/T16 bounded frame-queue verification
# (queue/capacity and queue/ordering; pure-CPU fake executor, no GL).
#
# The engine prints, on stdout only:
#   FrameRun runId=<id> execution=single
#   FrameConfig requested=single effective=single ... fixture=queue
#   FrameQueueSubcheck id=T15 sub=<name> passed=yes|no observed=<single token>
#   FrameQueueStats case=T15 subchecks=6 passed=6 failed=0 ...
#   FrameCheck id=T15 case=queue/capacity execution=single passed=yes|no
#
# T15 (queue/capacity) covers the bounded exchange: two-slot capacity, third
# acquire times out without advancing the world, a throwing Building stage is
# reclaimed, stop-ready (no new work taken after stop), moved-from leases,
# control-channel full and consumer-throw terminal-state accounting.
# T16 (queue/ordering) covers FIFO/no-reorder/no-duplicate terminal states with
# 10000 tickets for seeds 1337 and 2468, plus receipt-gap (running/cancelled/
# abandoned/unpublished receipts).
#
# All functions are pure validators over files/objects (no engine execution).
# stdout is strictly limited to the five observation line kinds above: blank
# lines are ignored, GL_* / UNKNOWN_ERROR tokens are reported as GraphicsError
# and any other line is UnexpectedOutput. stderr must be empty, matching
# tools/ui_evidence.psm1 (M6); there are no tolerated diagnostics for T15/T16.
#
# Validation summary (Test-FrameQueueCase): exit code 0; exactly one FrameRun
# matching runId/execution; exactly one FrameConfig with requested=single and
# effective=single; exactly one FrameCheck with matching id/case/execution and
# passed=yes; every required subcheck exactly once and passed=yes (T15: 6,
# T16: 2; an explicit -RequiredSubchecks overrides the set for focused runs);
# FrameQueueStats for the case present and its subchecks/passed/failed equal
# the subcheck lines actually printed; no duplicate/unknown/wrong-id subchecks;
# no malformed or unexpected lines; non-empty stderr is rejected.
#
# Result codes (Code field): Ok, UnknownCase, ProcessFailure, MissingLog,
# StaleLog, EmptyLog, UnreadableLog, UnexpectedStderr, MalformedOutput,
# GraphicsError, UnexpectedOutput, WrongRun, MissingConfig, DuplicateConfig,
# WrongConfig, MissingCheck, DuplicateCheck, FailedCheck, WrongCheckId,
# WrongCase, WrongExecution, DuplicateSubcheck, WrongSubcheckId,
# UnknownSubcheck, FailedSubcheck, MissingSubcheck, MissingStats,
# WrongStatsCase, MalformedStats, StatsMismatch.
#
# Export: Get-FrameQueueRequiredSubchecks, Read-FrameQueueLog,
#         Test-FrameQueueSubchecks, Test-FrameQueueCheck, Test-FrameQueueCase.

$script:QueueCases = @{
    T15 = 'queue/capacity'
    T16 = 'queue/ordering'
}

# Required sub-assertions in the order printed by the T15/T16 executor.
$script:QueueRequiredSubchecks = @{
    T15 = @(
        'capacity',
        'building-throw',
        'stop-ready',
        'moved-from',
        'control-full',
        'consumer-throw'
    )
    T16 = @(
        'ordering',
        'receipt-gap'
    )
}

function ConvertFrom-FrameQueueKeyValues {
    param([string]$Text)
    $values = @{}
    foreach ($pair in ($Text.Trim() -split ' ')) {
        if ($pair -cmatch '^([A-Za-z][A-Za-z0-9]*)=(\S+)$') {
            $values[$Matches[1]] = $Matches[2]
        }
    }
    return $values
}

function Get-FrameQueueRequiredSubchecks {
    [CmdletBinding()]
    param([Parameter(Mandatory, Position = 0)][string]$CaseId)
    if (!$script:QueueRequiredSubchecks.ContainsKey($CaseId)) { return @() }
    return @($script:QueueRequiredSubchecks[$CaseId])
}

function Read-FrameQueueLog {
    [CmdletBinding(DefaultParameterSetName = 'Path')]
    param(
        [Parameter(ParameterSetName = 'Path', Position = 0)][string]$Path,
        [Parameter(ParameterSetName = 'Path')][string]$Stdout,
        [Parameter(ParameterSetName = 'Lines')][string[]]$Lines
    )
    $source = $null
    if ($PSCmdlet.ParameterSetName -eq 'Lines') {
        $raw = @($Lines)
    } else {
        $source = if ($Path) { $Path } else { $Stdout }
        if (!$source) { throw 'Read-FrameQueueLog requires -Path, -Stdout or -Lines.' }
        if (!(Test-Path -LiteralPath $source -PathType Leaf)) { throw "Log not found: $source" }
        $raw = @(Get-Content -LiteralPath $source -Encoding UTF8)
    }
    $runs = @()
    $configs = @()
    $subchecks = @()
    $checks = @()
    $stats = @{}
    $formatErrors = @()
    $unexpected = @()
    $index = 0
    foreach ($line in $raw) {
        $index++
        $text = [string]$line
        if ($text.Trim().Length -eq 0) { continue }
        $prefix = ''
        if ($text -cmatch '^(\S+)') { $prefix = $Matches[1] }
        switch -CaseSensitive ($prefix) {
            'FrameRun' {
                if ($text -cmatch '^FrameRun runId=([A-Za-z0-9_-]{1,64}) execution=(single|threaded)$') {
                    $runs += [pscustomobject]@{ Line = $index; RunId = $Matches[1]; Execution = $Matches[2] }
                } else {
                    $formatErrors += "line ${index}: malformed FrameRun"
                }
            }
            'FrameConfig' {
                if ($text -cmatch '^FrameConfig((?: [A-Za-z][A-Za-z0-9]*=\S+)+)$') {
                    $rest = $Matches[1]
                    $values = ConvertFrom-FrameQueueKeyValues $rest
                    $configs += [pscustomobject]@{ Line = $index; Text = $text; Values = $values }
                } else {
                    $formatErrors += "line ${index}: malformed FrameConfig"
                }
            }
            'FrameQueueSubcheck' {
                if ($text -cmatch '^FrameQueueSubcheck id=(T[0-9]{2}) sub=([a-z0-9-]+) passed=(yes|no) observed=(\S+)$') {
                    $subchecks += [pscustomobject]@{
                        Line = $index; Id = $Matches[1]; Sub = $Matches[2]
                        Passed = ($Matches[3] -ceq 'yes'); PassedText = $Matches[3]; Observed = $Matches[4]
                    }
                } else {
                    $formatErrors += "line ${index}: malformed FrameQueueSubcheck"
                }
            }
            'FrameQueueStats' {
                if ($text -cmatch '^FrameQueueStats case=(T[0-9]{2})((?: [A-Za-z][A-Za-z0-9]*=\S+)+)$') {
                    $caseName = $Matches[1]
                    $rest = $Matches[2]
                    if ($stats.ContainsKey($caseName)) {
                        $formatErrors += "line ${index}: duplicate FrameQueueStats case=$caseName"
                    } else {
                        $values = ConvertFrom-FrameQueueKeyValues $rest
                        $stats[$caseName] = [pscustomobject]@{ Line = $index; Case = $caseName; Raw = $text; Values = $values }
                    }
                } else {
                    $formatErrors += "line ${index}: malformed FrameQueueStats"
                }
            }
            'FrameCheck' {
                if ($text -cmatch '^FrameCheck id=(T[0-9]{2}) case=(queue/[A-Za-z0-9/-]+) execution=(single|threaded) passed=(yes|no)$') {
                    $checks += [pscustomobject]@{
                        Line = $index; Id = $Matches[1]; Case = $Matches[2]
                        Execution = $Matches[3]; Passed = ($Matches[4] -ceq 'yes'); PassedText = $Matches[4]
                    }
                } else {
                    $formatErrors += "line ${index}: malformed FrameCheck"
                }
            }
            default {
                if ($text -match '^(?:GL_INVALID_[A-Z_]+|GL_OUT_OF_MEMORY|UNKNOWN_ERROR)$') {
                    $unexpected += [pscustomobject]@{ Line = $index; Kind = 'GraphicsError'; Text = $text }
                } else {
                    $unexpected += [pscustomobject]@{ Line = $index; Kind = 'UnexpectedLine'; Text = $text }
                }
            }
        }
    }
    return [pscustomobject]@{
        Source = $source
        Lines = $raw
        Runs = $runs
        Configs = $configs
        Subchecks = $subchecks
        Checks = $checks
        Stats = $stats
        FormatErrors = $formatErrors
        Unexpected = $unexpected
    }
}

function Test-FrameQueueSubchecks {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory, Position = 0)]$Log,
        [Parameter(Mandatory, Position = 1)][string]$CaseId,
        [string[]]$Required = @()
    )
    function Result([string]$Code, [string]$Detail = '') {
        [pscustomobject]@{ Code = $Code; Detail = $Detail }
    }
    if ($Log -is [string]) { $Log = Read-FrameQueueLog -Path $Log }
    if (!$script:QueueCases.ContainsKey($CaseId)) { return (Result 'UnknownCase' $CaseId) }
    $known = @($script:QueueRequiredSubchecks[$CaseId])
    $requiredNames = if ($Required.Count -gt 0) { @($Required) } else { @($known) }
    $seen = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
    $present = @()
    $failed = @()
    $wrongId = @()
    $unknown = @()
    foreach ($entry in @($Log.Subchecks)) {
        if ($entry.Id -cne $CaseId) { $wrongId += "$($entry.Id)/$($entry.Sub)"; continue }
        if (!$seen.Add($entry.Sub)) { return (Result 'DuplicateSubcheck' "$CaseId/$($entry.Sub)") }
        $present += $entry.Sub
        if ($known -cnotcontains $entry.Sub) { $unknown += $entry.Sub }
        if (!$entry.Passed) { $failed += $entry.Sub }
    }
    if ($wrongId.Count -gt 0) { return (Result 'WrongSubcheckId' ($wrongId -join ',')) }
    if ($unknown.Count -gt 0) { return (Result 'UnknownSubcheck' ($unknown -join ',')) }
    if ($failed.Count -gt 0) { return (Result 'FailedSubcheck' ($failed -join ',')) }
    $missing = @($requiredNames | Where-Object { !$seen.Contains($_) })
    if ($missing.Count -gt 0) { return (Result 'MissingSubcheck' ($missing -join ',')) }
    return (Result 'Ok' "required=$($requiredNames.Count),present=$($present.Count)")
}

function Test-FrameQueueCheck {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory, Position = 0)]$Log,
        [Parameter(Mandatory, Position = 1)][string]$CaseId,
        [string]$Execution = 'single',
        [string]$ExpectedCase = ''
    )
    function Result([string]$Code, [string]$Detail = '') {
        [pscustomobject]@{ Code = $Code; Detail = $Detail }
    }
    if ($Log -is [string]) { $Log = Read-FrameQueueLog -Path $Log }
    if (!$script:QueueCases.ContainsKey($CaseId)) { return (Result 'UnknownCase' $CaseId) }
    if (!$ExpectedCase) { $ExpectedCase = $script:QueueCases[$CaseId] }
    $checks = @($Log.Checks)
    if ($checks.Count -eq 0) {
        $bad = @($Log.FormatErrors | Where-Object { $_ -match 'FrameCheck' })
        if ($bad.Count -gt 0) { return (Result 'MalformedCheck' $bad[0]) }
        return (Result 'MissingCheck' "$CaseId/$ExpectedCase")
    }
    if ($checks.Count -gt 1) { return (Result 'DuplicateCheck' "$($checks.Count) FrameCheck lines") }
    $check = $checks[0]
    if ($check.Id -cne $CaseId) { return (Result 'WrongCheckId' "$($check.Id) expected $CaseId") }
    if ($check.Case -cne $ExpectedCase) { return (Result 'WrongCase' "$($check.Case) expected $ExpectedCase") }
    if ($check.Execution -cne $Execution) { return (Result 'WrongExecution' "$($check.Execution) expected $Execution") }
    if (!$check.Passed) { return (Result 'FailedCheck' "$CaseId/$ExpectedCase") }
    return (Result 'Ok' "$CaseId/$ExpectedCase execution=$Execution")
}

# Internal: FrameQueueStats must exist for the case and describe exactly the
# subcheck lines that were printed (subchecks = total, passed = passed=yes
# count, failed = passed=no count). Extra statistics fields are allowed.
function Test-FrameQueueStats {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory, Position = 0)]$Log,
        [Parameter(Mandatory, Position = 1)][string]$CaseId
    )
    function Result([string]$Code, [string]$Detail = '') {
        [pscustomobject]@{ Code = $Code; Detail = $Detail }
    }
    if ($null -eq $Log.Stats) { return (Result 'MissingStats' "case=$CaseId") }
    $otherCases = @($Log.Stats.Keys | Where-Object { $_ -cne $CaseId } | Sort-Object)
    if ($otherCases.Count -gt 0) { return (Result 'WrongStatsCase' ($otherCases -join ',')) }
    if (!$Log.Stats.ContainsKey($CaseId)) { return (Result 'MissingStats' "case=$CaseId") }
    $values = $Log.Stats[$CaseId].Values
    $expected = @{}
    foreach ($field in @('subchecks', 'passed', 'failed')) {
        if (!$values.ContainsKey($field)) { return (Result 'MalformedStats' "missing $field") }
        $parsed = [long]0
        if (![long]::TryParse([string]$values[$field], [ref]$parsed) -or $parsed -lt 0) {
            return (Result 'MalformedStats' "$field=$($values[$field])")
        }
        $expected[$field] = $parsed
    }
    $entries = @($Log.Subchecks | Where-Object { $_.Id -ceq $CaseId })
    $total = [long]$entries.Count
    $passCount = [long]@($entries | Where-Object { $_.Passed }).Count
    $failCount = [long]@($entries | Where-Object { !$_.Passed }).Count
    if ($expected['subchecks'] -ne $total -or $expected['passed'] -ne $passCount -or $expected['failed'] -ne $failCount) {
        return (Result 'StatsMismatch' "stats subchecks=$($expected['subchecks']) passed=$($expected['passed']) failed=$($expected['failed']) expected subchecks=$total passed=$passCount failed=$failCount")
    }
    return (Result 'Ok' "subchecks=$total passed=$passCount failed=$failCount")
}

function Test-FrameQueueCase {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory)][string]$CaseId,
        [Parameter(Mandatory)][string]$RunId,
        [Parameter(Mandatory)][datetime]$StartedUtc,
        [Parameter(Mandatory)][int]$ExitCode,
        [Parameter(Mandatory)][string]$Stdout,
        [Parameter(Mandatory)][string]$Stderr,
        [string]$Execution = 'single',
        [string[]]$RequiredSubchecks = @()
    )
    $expectedCase = ''
    if ($script:QueueCases.ContainsKey($CaseId)) { $expectedCase = $script:QueueCases[$CaseId] }
    $reasons = @()
    if (!$script:QueueCases.ContainsKey($CaseId)) { $reasons += "UnknownCase: $CaseId" }
    if ($ExitCode -ne 0) { $reasons += "ProcessFailure: exit=$ExitCode" }

    $log = $null
    $stdoutOk = $true
    if (!(Test-Path -LiteralPath $Stdout -PathType Leaf)) {
        $reasons += "MissingLog: $Stdout"
        $stdoutOk = $false
    } else {
        $stdoutItem = Get-Item -LiteralPath $Stdout
        if ($stdoutItem.LastWriteTimeUtc -lt $StartedUtc) { $reasons += "StaleLog: $Stdout" }
        if ($stdoutItem.Length -eq 0) { $reasons += "EmptyLog: $Stdout" }
    }
    if (!(Test-Path -LiteralPath $Stderr -PathType Leaf)) {
        $reasons += "MissingLog: $Stderr"
    } else {
        $stderrItem = Get-Item -LiteralPath $Stderr
        if ($stderrItem.LastWriteTimeUtc -lt $StartedUtc) { $reasons += "StaleLog: $Stderr" }
        if ($stderrItem.Length -ne 0) { $reasons += "UnexpectedStderr: $($stderrItem.Length) bytes" }
    }
    if ($stdoutOk) {
        try { $log = Read-FrameQueueLog -Path $Stdout }
        catch { $reasons += "UnreadableLog: $($_.Exception.Message)" }
    }

    if ($null -ne $log) {
        foreach ($err in @($log.FormatErrors)) { $reasons += "MalformedOutput: $err" }
        $graphics = @($log.Unexpected | Where-Object { $_.Kind -ceq 'GraphicsError' })
        if ($graphics.Count -gt 0) { $reasons += "GraphicsError: $($graphics[0].Text)" }
        $other = @($log.Unexpected | Where-Object { $_.Kind -cne 'GraphicsError' })
        if ($other.Count -gt 0) { $reasons += "UnexpectedOutput: $($other[0].Text)" }
        $runs = @($log.Runs)
        if ($runs.Count -ne 1) {
            $reasons += "WrongRun: count=$($runs.Count) expected=1"
        } elseif ($runs[0].RunId -cne $RunId -or $runs[0].Execution -cne $Execution) {
            $reasons += "WrongRun: $($runs[0].RunId)/$($runs[0].Execution) expected=$RunId/$Execution"
        }
        $configs = @($log.Configs)
        if ($configs.Count -ne 1) {
            if ($configs.Count -eq 0) {
                $reasons += 'MissingConfig: count=0 expected=1'
            } else {
                $reasons += "DuplicateConfig: count=$($configs.Count) expected=1"
            }
        } else {
            $cfg = $configs[0].Values
            $requested = ''
            $effective = ''
            if ($cfg.ContainsKey('requested')) { $requested = [string]$cfg['requested'] }
            if ($cfg.ContainsKey('effective')) { $effective = [string]$cfg['effective'] }
            if ($requested -cne 'single' -or $effective -cne 'single') {
                $reasons += "WrongConfig: requested=$requested effective=$effective expected=single/single"
            }
        }

        if ($script:QueueCases.ContainsKey($CaseId)) {
            $subResult = Test-FrameQueueSubchecks -Log $log -CaseId $CaseId -Required $RequiredSubchecks
            if ($subResult.Code -cne 'Ok') { $reasons += "$($subResult.Code): $($subResult.Detail)" }
            $checkResult = Test-FrameQueueCheck -Log $log -CaseId $CaseId -Execution $Execution -ExpectedCase $expectedCase
            if ($checkResult.Code -cne 'Ok') { $reasons += "$($checkResult.Code): $($checkResult.Detail)" }
            $statsResult = Test-FrameQueueStats -Log $log -CaseId $CaseId
            if ($statsResult.Code -cne 'Ok') { $reasons += "$($statsResult.Code): $($statsResult.Detail)" }
        }
    }

    $code = 'Ok'
    $detail = ''
    if ($reasons.Count -gt 0) {
        $code = ($reasons[0] -split ':', 2)[0]
        $detail = $reasons -join '; '
    } else {
        $detail = "$CaseId/$expectedCase execution=$Execution subchecks=$(@($log.Subchecks).Count)"
    }
    $subchecksOut = $null
    $statsOut = $null
    if ($null -ne $log) {
        $subchecksOut = @($log.Subchecks)
        $statsOut = $log.Stats
    }
    return [pscustomobject]@{
        Code = $code
        Detail = $detail
        CaseId = $CaseId
        ExpectedCase = $expectedCase
        Execution = $Execution
        Passed = ($code -ceq 'Ok')
        Reasons = $reasons
        Subchecks = $subchecksOut
        Stats = $statsOut
    }
}

Export-ModuleMember -Function Get-FrameQueueRequiredSubchecks, Read-FrameQueueLog, Test-FrameQueueSubchecks, Test-FrameQueueCheck, Test-FrameQueueCase
