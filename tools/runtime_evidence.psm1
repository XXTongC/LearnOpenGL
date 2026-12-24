# Evidence validator for the M8 T17/T21 frame-runtime verification
# (runtime/lifecycle and runtime/resize; real frame runtime, no queue fakes).
#
# The engine prints, on stdout only:
#   FrameRun runId=<id> execution=single|threaded
#   FrameConfig requested=<single|threaded> effective=<single|threaded> sampling=exact trace=off backend=OpenGL contextOwner=<main|render-thread> fixture=<token>
#   FrameRuntimeSubcheck id=T17|T21 sub=<name> passed=yes|no observed=<single token>
#   FrameRuntimeStats case=T17|T21 subchecks=<n> passed=<n> failed=<n> [key=value ...]
#   FrameCheck id=T17|T21 case=runtime/lifecycle|runtime/resize execution=single|threaded passed=yes|no
#
# T17 (runtime/lifecycle) covers the runtime lifecycle: unbound surface,
# device-start failure, content-prepare failure, closing an empty and a full
# queue, execution failure and the shutdown handshake.
# T21 (runtime/resize) covers resize: repeated resize rounds (including 0x0 and
# 1920x1080), allocation failure with retry, lost-surface handling and the
# capture chain ordering.
#
# All functions are pure validators over files/objects (no engine execution).
# stdout is strictly limited to the five observation line kinds above: blank
# lines are ignored, GL_* / UNKNOWN_ERROR tokens are reported as GraphicsError
# and any other line (including Error:... diagnostics, extra FrameCheck or
# FrameRun lines and GraphicsError prose) is rejected. stderr must be empty,
# matching tools/queue_evidence.psm1 (M7); there are no tolerated diagnostics.
#
# Validation summary (Test-FrameRuntimeCase): exit code 0; exactly one FrameRun
# matching runId/execution; exactly one FrameConfig with
# requested=effective=<execution>, sampling=exact, trace=off, backend=OpenGL,
# contextOwner=<main for single, render-thread for threaded> and a non-empty
# fixture token; exactly one FrameCheck with matching id/case/execution and
# passed=yes; every required subcheck exactly once and passed=yes (T17: 7,
# T21: 4; an explicit -RequiredSubchecks overrides the set for focused runs);
# FrameRuntimeStats for the case present and its subchecks/passed/failed equal
# the subcheck lines actually printed, with passed=subchecks and failed=0; no
# duplicate/unknown/wrong-id subchecks; no malformed or unexpected lines;
# non-empty stderr is rejected.
#
# Result codes (Code field): Ok, UnknownCase, BadExecution, ProcessFailure,
# MissingLog, StaleLog, EmptyLog, UnreadableLog, UnexpectedStderr,
# MalformedOutput, GraphicsError, UnexpectedOutput, MissingRun, DuplicateRun,
# WrongRun, MissingConfig, DuplicateConfig, WrongConfig, MissingCheck,
# DuplicateCheck, MalformedCheck, FailedCheck, WrongCheckId, WrongCase,
# WrongExecution, DuplicateSubcheck, WrongSubcheckId, UnknownSubcheck,
# FailedSubcheck, MissingSubcheck, MissingStats, WrongStatsCase,
# MalformedStats, StatsMismatch.
#
# Export: Get-FrameRuntimeRequiredSubchecks, Read-FrameRuntimeLog,
#         Test-FrameRuntimeSubchecks, Test-FrameRuntimeCheck,
#         Test-FrameRuntimeCase.

$script:RuntimeCases = @{
    T17 = 'runtime/lifecycle'
    T21 = 'runtime/resize'
}

# Required sub-assertions in the order printed by the T17/T21 executor.
$script:RuntimeRequiredSubchecks = @{
    T17 = @(
        'unbound',
        'device-start-failure',
        'content-prepare-failure',
        'empty-queue-close',
        'full-queue-close',
        'execution-failure',
        'shutdown-handshake'
    )
    T21 = @(
        'resize-rounds',
        'allocation-failure',
        'lost-surface',
        'capture-chain'
    )
}

function ConvertFrom-FrameRuntimeKeyValues {
    param([string]$Text)
    $values = @{}
    foreach ($pair in ($Text.Trim() -split ' ')) {
        if ($pair -cmatch '^([A-Za-z][A-Za-z0-9]*)=(\S+)$') {
            $values[$Matches[1]] = $Matches[2]
        }
    }
    return $values
}

function Get-FrameRuntimeRequiredSubchecks {
    [CmdletBinding()]
    param([Parameter(Mandatory, Position = 0)][string]$CaseId)
    if (!$script:RuntimeRequiredSubchecks.ContainsKey($CaseId)) { return @() }
    return @($script:RuntimeRequiredSubchecks[$CaseId])
}

function Read-FrameRuntimeLog {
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
        if (!$source) { throw 'Read-FrameRuntimeLog requires -Path, -Stdout or -Lines.' }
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
                    $values = ConvertFrom-FrameRuntimeKeyValues $rest
                    $configs += [pscustomobject]@{ Line = $index; Text = $text; Values = $values }
                } else {
                    $formatErrors += "line ${index}: malformed FrameConfig"
                }
            }
            'FrameRuntimeSubcheck' {
                if ($text -cmatch '^FrameRuntimeSubcheck id=(T[0-9]{2}) sub=([a-z0-9-]+) passed=(yes|no) observed=(\S+)$') {
                    $subchecks += [pscustomobject]@{
                        Line = $index; Id = $Matches[1]; Sub = $Matches[2]
                        Passed = ($Matches[3] -ceq 'yes'); PassedText = $Matches[3]; Observed = $Matches[4]
                    }
                } else {
                    $formatErrors += "line ${index}: malformed FrameRuntimeSubcheck"
                }
            }
            'FrameRuntimeStats' {
                if ($text -cmatch '^FrameRuntimeStats case=(T[0-9]{2})((?: [A-Za-z][A-Za-z0-9]*=\S+)+)$') {
                    $caseName = $Matches[1]
                    $rest = $Matches[2]
                    if ($stats.ContainsKey($caseName)) {
                        $formatErrors += "line ${index}: duplicate FrameRuntimeStats case=$caseName"
                    } else {
                        $values = ConvertFrom-FrameRuntimeKeyValues $rest
                        $stats[$caseName] = [pscustomobject]@{ Line = $index; Case = $caseName; Raw = $text; Values = $values }
                    }
                } else {
                    $formatErrors += "line ${index}: malformed FrameRuntimeStats"
                }
            }
            'FrameCheck' {
                if ($text -cmatch '^FrameCheck id=(T[0-9]{2}) case=(runtime/[A-Za-z0-9/-]+) execution=(single|threaded) passed=(yes|no)$') {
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

# Internal: normalise a -Subchecks / -Checks argument. It may be a log path, a
# parsed log object (from Read-FrameRuntimeLog) or a bare array of entries.
function Resolve-FrameRuntimeSource {
    param($Value, [string]$ListProperty)
    if ($Value -is [string]) { return (Read-FrameRuntimeLog -Path $Value) }
    if ($null -ne $Value -and $Value.PSObject.Properties.Match($ListProperty).Count -gt 0) { return $Value }
    return [pscustomobject]@{
        Source = $null
        Lines = @()
        Runs = @()
        Configs = @()
        Subchecks = if ($ListProperty -ceq 'Subchecks') { @($Value) } else { @() }
        Checks = if ($ListProperty -ceq 'Checks') { @($Value) } else { @() }
        Stats = @{}
        FormatErrors = @()
        Unexpected = @()
    }
}

function Test-FrameRuntimeSubchecks {
    [CmdletBinding(DefaultParameterSetName = 'Log')]
    param(
        [Parameter(ParameterSetName = 'Log', Position = 0)]$Log,
        [Parameter(ParameterSetName = 'Subchecks', Position = 0)]$Subchecks,
        [Parameter(ParameterSetName = 'Log', Position = 1)]
        [Parameter(ParameterSetName = 'Subchecks', Position = 1)]
        [string]$CaseId,
        [Alias('RequiredSubchecks')][string[]]$Required = @()
    )
    function Result([string]$Code, [string]$Detail = '') {
        [pscustomobject]@{ Code = $Code; Detail = $Detail }
    }
    if ($PSCmdlet.ParameterSetName -eq 'Subchecks') {
        $log = Resolve-FrameRuntimeSource -Value $Subchecks -ListProperty 'Subchecks'
    } else {
        $log = Resolve-FrameRuntimeSource -Value $Log -ListProperty 'Subchecks'
    }
    if (!$script:RuntimeCases.ContainsKey($CaseId)) { return (Result 'UnknownCase' $CaseId) }
    $known = @($script:RuntimeRequiredSubchecks[$CaseId])
    $requiredNames = if ($Required.Count -gt 0) { @($Required) } else { @($known) }
    $unknownRequired = @($requiredNames | Where-Object { $known -cnotcontains $_ })
    if ($unknownRequired.Count -gt 0) { return (Result 'UnknownSubcheck' ($unknownRequired -join ',')) }
    $seen = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
    $present = @()
    $failed = @()
    $wrongId = @()
    $unknown = @()
    foreach ($entry in @($log.Subchecks)) {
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

function Test-FrameRuntimeCheck {
    [CmdletBinding(DefaultParameterSetName = 'Log')]
    param(
        [Parameter(ParameterSetName = 'Log', Position = 0)]$Log,
        [Parameter(ParameterSetName = 'Checks', Position = 0)]$Checks,
        [Parameter(ParameterSetName = 'Log', Position = 1)]
        [Parameter(ParameterSetName = 'Checks', Position = 1)]
        [string]$CaseId,
        [string]$Execution = 'single',
        [string]$ExpectedCase = ''
    )
    function Result([string]$Code, [string]$Detail = '') {
        [pscustomobject]@{ Code = $Code; Detail = $Detail }
    }
    if ($PSCmdlet.ParameterSetName -eq 'Checks') {
        $log = Resolve-FrameRuntimeSource -Value $Checks -ListProperty 'Checks'
    } else {
        $log = Resolve-FrameRuntimeSource -Value $Log -ListProperty 'Checks'
    }
    if (!$script:RuntimeCases.ContainsKey($CaseId)) { return (Result 'UnknownCase' $CaseId) }
    if (!$ExpectedCase) { $ExpectedCase = $script:RuntimeCases[$CaseId] }
    $checks = @($log.Checks)
    if ($checks.Count -eq 0) {
        $bad = @($log.FormatErrors | Where-Object { $_ -match 'FrameCheck' })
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

# Internal: FrameRuntimeStats must exist for the case and describe exactly the
# subcheck lines that were printed (subchecks = total, passed = passed=yes
# count, failed = passed=no count), with passed=subchecks and failed=0. Extra
# statistics fields are allowed. In a complete run (-Full) the declared total
# must also equal the case's fixed subcheck count.
function Test-FrameRuntimeStats {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory, Position = 0)]$Log,
        [Parameter(Mandatory, Position = 1)][string]$CaseId,
        [switch]$Full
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
    if ($expected['passed'] -ne $expected['subchecks'] -or $expected['failed'] -ne 0) {
        return (Result 'StatsMismatch' "stats subchecks=$($expected['subchecks']) passed=$($expected['passed']) failed=$($expected['failed']) expected all passed")
    }
    $entries = @($Log.Subchecks | Where-Object { $_.Id -ceq $CaseId })
    $total = [long]$entries.Count
    $passCount = [long]@($entries | Where-Object { $_.Passed }).Count
    $failCount = [long]@($entries | Where-Object { !$_.Passed }).Count
    if ($Full) {
        $fixed = [long]$script:RuntimeRequiredSubchecks[$CaseId].Count
        if ($expected['subchecks'] -ne $fixed) {
            return (Result 'StatsMismatch' "stats subchecks=$($expected['subchecks']) expected=$fixed")
        }
    }
    if ($expected['subchecks'] -ne $total -or $expected['passed'] -ne $passCount -or $expected['failed'] -ne $failCount) {
        return (Result 'StatsMismatch' "stats subchecks=$($expected['subchecks']) passed=$($expected['passed']) failed=$($expected['failed']) expected subchecks=$total passed=$passCount failed=$failCount")
    }
    return (Result 'Ok' "subchecks=$total passed=$passCount failed=$failCount")
}

function Test-FrameRuntimeCase {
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
    if ($script:RuntimeCases.ContainsKey($CaseId)) { $expectedCase = $script:RuntimeCases[$CaseId] }
    $reasons = @()
    if (!$script:RuntimeCases.ContainsKey($CaseId)) { $reasons += "UnknownCase: $CaseId" }
    if ($Execution -cne 'single' -and $Execution -cne 'threaded') { $reasons += "BadExecution: $Execution" }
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
        try { $log = Read-FrameRuntimeLog -Path $Stdout }
        catch { $reasons += "UnreadableLog: $($_.Exception.Message)" }
    }

    if ($null -ne $log) {
        foreach ($err in @($log.FormatErrors)) { $reasons += "MalformedOutput: $err" }
        $graphics = @($log.Unexpected | Where-Object { $_.Kind -ceq 'GraphicsError' })
        if ($graphics.Count -gt 0) { $reasons += "GraphicsError: $($graphics[0].Text)" }
        $other = @($log.Unexpected | Where-Object { $_.Kind -cne 'GraphicsError' })
        if ($other.Count -gt 0) { $reasons += "UnexpectedOutput: $($other[0].Text)" }
        $runs = @($log.Runs)
        if ($runs.Count -eq 0) {
            $reasons += 'MissingRun: count=0 expected=1'
        } elseif ($runs.Count -gt 1) {
            $reasons += "DuplicateRun: count=$($runs.Count) expected=1"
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
            $badConfig = @()
            if (!$cfg.ContainsKey('requested')) { $badConfig += 'missing requested' }
            elseif ([string]$cfg['requested'] -cne $Execution) { $badConfig += "requested=$($cfg['requested']) expected=$Execution" }
            if (!$cfg.ContainsKey('effective')) { $badConfig += 'missing effective' }
            elseif ([string]$cfg['effective'] -cne $Execution) { $badConfig += "effective=$($cfg['effective']) expected=$Execution" }
            if (!$cfg.ContainsKey('sampling')) { $badConfig += 'missing sampling' }
            elseif ([string]$cfg['sampling'] -cne 'exact') { $badConfig += "sampling=$($cfg['sampling']) expected=exact" }
            if (!$cfg.ContainsKey('trace')) { $badConfig += 'missing trace' }
            elseif ([string]$cfg['trace'] -cne 'off') { $badConfig += "trace=$($cfg['trace']) expected=off" }
            if (!$cfg.ContainsKey('backend')) { $badConfig += 'missing backend' }
            elseif ([string]$cfg['backend'] -cne 'OpenGL') { $badConfig += "backend=$($cfg['backend']) expected=OpenGL" }
            $expectedOwner = if ($Execution -ceq 'threaded') { 'render-thread' } else { 'main' }
            if (!$cfg.ContainsKey('contextOwner')) { $badConfig += 'missing contextOwner' }
            elseif ([string]$cfg['contextOwner'] -cne $expectedOwner) { $badConfig += "contextOwner=$($cfg['contextOwner']) expected=$expectedOwner" }
            if (!$cfg.ContainsKey('fixture')) { $badConfig += 'missing fixture' }
            elseif ([string]$cfg['fixture'] -notmatch '^\S+$') { $badConfig += 'empty fixture' }
            if ($badConfig.Count -gt 0) { $reasons += "WrongConfig: $($badConfig -join ', ')" }
        }

        if ($script:RuntimeCases.ContainsKey($CaseId)) {
            $subResult = Test-FrameRuntimeSubchecks -Log $log -CaseId $CaseId -Required $RequiredSubchecks
            if ($subResult.Code -cne 'Ok') { $reasons += "$($subResult.Code): $($subResult.Detail)" }
            $checkResult = Test-FrameRuntimeCheck -Log $log -CaseId $CaseId -Execution $Execution -ExpectedCase $expectedCase
            if ($checkResult.Code -cne 'Ok') { $reasons += "$($checkResult.Code): $($checkResult.Detail)" }
            $fullRun = (@($RequiredSubchecks).Count -eq 0)
            $statsResult = Test-FrameRuntimeStats -Log $log -CaseId $CaseId -Full:$fullRun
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

Export-ModuleMember -Function Get-FrameRuntimeRequiredSubchecks, Read-FrameRuntimeLog, Test-FrameRuntimeSubchecks, Test-FrameRuntimeCheck, Test-FrameRuntimeCase
