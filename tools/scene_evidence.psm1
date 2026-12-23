# Evidence validator for the M3 scene verification cases (T07 freeze, T08 delta,
# T09 idle). The engine prints, on stdout only:
#   FrameRun runId=<id> execution=single
#   FrameConfig requested=single effective=single ... fixture=solar
#   FrameSubcheck id=Txx sub=<name> passed=yes|no observed=<key=value,...>
#   FrameSceneStats case=<freeze|delta|idle> nodes=.. frames=.. fullApplies=..
#       deltaApplies=.. emptyDeltas=.. creates=.. updates=.. removes=..
#   FrameSceneLegacyCounters worldStage=..,worldPublish=..,worldVersion=..,docFullExport=..
#   FrameCheck id=Txx case=<freeze|delta|idle> execution=single passed=yes|no
# All functions are pure validators over files/objects (no engine execution).
# Export: Read-FrameSceneLog, Test-FrameSceneSubchecks, Test-FrameSceneCheck,
#         Test-FrameSceneCase, Get-FrameSceneRequiredSubchecks.

$script:SceneCases = @{
    T07 = 'freeze'
    T08 = 'delta'
    T09 = 'idle'
}

$script:SceneRequiredSubchecks = @{
    T07 = @('single-field-slice', 'frozen-old-summary', 'aliasing', 'deferred-release', 'new-packet', 'legacy-counters-zero')
    T08 = @('parent-move', 'shared-material', 'delete-recreate', 'stale-version', 'stale-key', 'base-seq-gap', 'invalid-tail', 'changed-after-freeze', 'cancel', 'new-epoch-recovery', 'stale-epoch-ignored', 'empty-delta', 'legacy-counters-zero')
    T09 = @('cold-first-frame-builds-only-what-needed', 'idle-only-one-full', 'idle-empty-299', 'idle-no-changes', 'idle-seq-monotonic', 'idle-content-stable', 'idle-no-archives', 'legacy-counters-zero')
}

# Scenario invariants recorded by FrameSceneStats. Every other numeric field is
# still required and structurally checked (frames == fullApplies + deltaApplies).
$script:SceneStatsExpect = @{
    T07 = @{ nodes = 5; fullApplies = 1; emptyDeltas = 0 }
    T08 = @{ nodes = 6; fullApplies = 2; emptyDeltas = 2 }
    T09 = @{ nodes = 128; frames = 300; fullApplies = 1; deltaApplies = 299; emptyDeltas = 299; creates = 128; updates = 0; removes = 0 }
}

$script:SceneStatFields = @('nodes', 'frames', 'fullApplies', 'deltaApplies', 'emptyDeltas', 'creates', 'updates', 'removes')
$script:SceneLegacyFields = @('worldStage', 'worldPublish', 'worldVersion', 'docFullExport')

function Get-FrameSceneRequiredSubchecks {
    [CmdletBinding()]
    param([Parameter(Mandatory, Position = 0)][string]$CaseId)
    if (!$script:SceneRequiredSubchecks.ContainsKey($CaseId)) { return @() }
    return @($script:SceneRequiredSubchecks[$CaseId])
}

function Read-FrameSceneLog {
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
        if (!$source) { throw 'Read-FrameSceneLog requires -Path, -Stdout or -Lines.' }
        if (!(Test-Path -LiteralPath $source -PathType Leaf)) { throw "Log not found: $source" }
        $raw = @(Get-Content -LiteralPath $source -Encoding UTF8)
    }
    $runs = @()
    $configs = @()
    $subchecks = @()
    $checks = @()
    $stats = @{}
    $legacy = @()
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
                $configs += [pscustomobject]@{ Line = $index; Text = $text }
            }
            'FrameSubcheck' {
                if ($text -cmatch '^FrameSubcheck id=(T[0-9]{2}) sub=([a-z0-9-]+) passed=(yes|no) observed=(.*)$') {
                    $subchecks += [pscustomobject]@{
                        Line = $index; Id = $Matches[1]; Sub = $Matches[2]
                        Passed = ($Matches[3] -ceq 'yes'); PassedText = $Matches[3]; Observed = $Matches[4]
                    }
                } else {
                    $formatErrors += "line ${index}: malformed FrameSubcheck"
                }
            }
            'FrameCheck' {
                if ($text -cmatch '^FrameCheck id=(T[0-9]{2}) case=([a-z0-9/-]+) execution=(single|threaded) passed=(yes|no)$') {
                    $checks += [pscustomobject]@{
                        Line = $index; Id = $Matches[1]; Case = $Matches[2]
                        Execution = $Matches[3]; Passed = ($Matches[4] -ceq 'yes'); PassedText = $Matches[4]
                    }
                } else {
                    $formatErrors += "line ${index}: malformed FrameCheck"
                }
            }
            'FrameSceneStats' {
                $tokens = @($text -split ' ')
                $values = @{}
                $caseName = ''
                $bad = $false
                for ($i = 1; $i -lt $tokens.Count; ++$i) {
                    if ($tokens[$i] -cmatch '^([A-Za-z][A-Za-z0-9]*)=([A-Za-z0-9_.+-]+)$') {
                        if ($Matches[1] -ceq 'case') { $caseName = $Matches[2] } else { $values[$Matches[1]] = $Matches[2] }
                    } else {
                        $bad = $true
                    }
                }
                if ($bad -or !$caseName) {
                    $formatErrors += "line ${index}: malformed FrameSceneStats"
                } elseif ($stats.ContainsKey($caseName)) {
                    $formatErrors += "line ${index}: duplicate FrameSceneStats case=$caseName"
                } else {
                    $stats[$caseName] = [pscustomobject]@{ Line = $index; Case = $caseName; Raw = $text; Values = $values }
                }
            }
            'FrameSceneLegacyCounters' {
                $values = @{}
                $bad = $false
                $body = $text.Substring($prefix.Length).Trim()
                if (!$body) { $bad = $true }
                foreach ($token in @($body -split ',')) {
                    if ($token -cmatch '^([A-Za-z][A-Za-z0-9]*)=(-?[0-9]+)$') {
                        $values[$Matches[1]] = [long]$Matches[2]
                    } else {
                        $bad = $true
                    }
                }
                if ($bad) {
                    $formatErrors += "line ${index}: malformed FrameSceneLegacyCounters"
                } else {
                    $legacy += [pscustomobject]@{ Line = $index; Raw = $text; Values = $values }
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
        Legacy = $legacy
        FormatErrors = $formatErrors
        Unexpected = $unexpected
    }
}

function Test-FrameSceneSubchecks {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory, Position = 0)]$Log,
        [Parameter(Mandatory, Position = 1)][string]$CaseId,
        [string[]]$Required = @()
    )
    function Result([string]$Code, [string]$Detail = '') {
        [pscustomobject]@{ Code = $Code; Detail = $Detail }
    }
    if ($Log -is [string]) { $Log = Read-FrameSceneLog -Path $Log }
    if (!$script:SceneCases.ContainsKey($CaseId)) { return (Result 'UnknownCase' $CaseId) }
    $requiredNames = if ($Required.Count -gt 0) { @($Required) } else { @($script:SceneRequiredSubchecks[$CaseId]) }
    $seen = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
    $present = @()
    $failed = @()
    $wrongId = @()
    foreach ($entry in @($Log.Subchecks)) {
        if ($entry.Id -cne $CaseId) { $wrongId += "$($entry.Id)/$($entry.Sub)"; continue }
        if (!$seen.Add($entry.Sub)) { return (Result 'DuplicateSubcheck' "$CaseId/$($entry.Sub)") }
        $present += $entry.Sub
        if (!$entry.Passed) { $failed += $entry.Sub }
    }
    if ($wrongId.Count -gt 0) { return (Result 'WrongSubcheckId' ($wrongId -join ',')) }
    if ($failed.Count -gt 0) { return (Result 'FailedSubcheck' ($failed -join ',')) }
    $missing = @($requiredNames | Where-Object { !$seen.Contains($_) })
    if ($missing.Count -gt 0) { return (Result 'MissingSubcheck' ($missing -join ',')) }
    return (Result 'Ok' "required=$($requiredNames.Count),present=$($present.Count)")
}

function Test-FrameSceneCheck {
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
    if ($Log -is [string]) { $Log = Read-FrameSceneLog -Path $Log }
    if (!$script:SceneCases.ContainsKey($CaseId)) { return (Result 'UnknownCase' $CaseId) }
    if (!$ExpectedCase) { $ExpectedCase = $script:SceneCases[$CaseId] }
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

function Test-FrameSceneCase {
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
    if ($script:SceneCases.ContainsKey($CaseId)) { $expectedCase = $script:SceneCases[$CaseId] }
    $reasons = @()
    if (!$script:SceneCases.ContainsKey($CaseId)) { $reasons += "UnknownCase: $CaseId" }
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
        try { $log = Read-FrameSceneLog -Path $Stdout }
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
        if (@($log.Configs).Count -ne 1) { $reasons += "WrongRun: FrameConfig count=$(@($log.Configs).Count) expected=1" }

        if ($script:SceneCases.ContainsKey($CaseId)) {
            $subResult = Test-FrameSceneSubchecks -Log $log -CaseId $CaseId -Required $RequiredSubchecks
            if ($subResult.Code -cne 'Ok') { $reasons += "$($subResult.Code): $($subResult.Detail)" }
            $checkResult = Test-FrameSceneCheck -Log $log -CaseId $CaseId -Execution $Execution -ExpectedCase $expectedCase
            if ($checkResult.Code -cne 'Ok') { $reasons += "$($checkResult.Code): $($checkResult.Detail)" }

            if (!$log.Stats.ContainsKey($expectedCase)) {
                $reasons += "MissingStats: case=$expectedCase"
            } else {
                $st = $log.Stats[$expectedCase]
                $statsOk = $true
                foreach ($field in $script:SceneStatFields) {
                    if (!$st.Values.ContainsKey($field) -or $st.Values[$field] -cnotmatch '^-?[0-9]+$') {
                        $reasons += "MalformedStats: missing or non-numeric $field"
                        $statsOk = $false
                    }
                }
                if ($statsOk) {
                    $num = @{}
                    foreach ($field in $script:SceneStatFields) { $num[$field] = [long]$st.Values[$field] }
                    if ($num.nodes -le 0 -or $num.frames -le 0 -or $num.fullApplies -lt 1 -or $num.deltaApplies -lt 0 -or
                        $num.emptyDeltas -lt 0 -or $num.creates -lt 0 -or $num.updates -lt 0 -or $num.removes -lt 0) {
                        $reasons += "StatsRange: nodes=$($num.nodes),frames=$($num.frames),fullApplies=$($num.fullApplies),deltaApplies=$($num.deltaApplies),emptyDeltas=$($num.emptyDeltas)"
                    }
                    if ($num.frames -ne ($num.fullApplies + $num.deltaApplies)) {
                        $reasons += "StatsMismatch: frames=$($num.frames) != fullApplies($($num.fullApplies))+deltaApplies($($num.deltaApplies))"
                    }
                    if ($num.emptyDeltas -gt $num.deltaApplies) {
                        $reasons += "StatsMismatch: emptyDeltas=$($num.emptyDeltas) > deltaApplies=$($num.deltaApplies)"
                    }
                    if ($script:SceneStatsExpect.ContainsKey($CaseId)) {
                        $expect = $script:SceneStatsExpect[$CaseId]
                        foreach ($field in @($expect.Keys | Sort-Object)) {
                            if ($num[$field] -ne [long]$expect[$field]) {
                                $reasons += "StatsMismatch: $field=$($num[$field]) expected=$($expect[$field])"
                            }
                        }
                    }
                }
            }

            $legacyRows = @($log.Legacy)
            if ($legacyRows.Count -ne 1) {
                $reasons += "LegacyCounters: count=$($legacyRows.Count) expected=1"
            } else {
                foreach ($field in $script:SceneLegacyFields) {
                    if (!$legacyRows[0].Values.ContainsKey($field)) {
                        $reasons += "LegacyCounters: missing $field"
                    } elseif ($legacyRows[0].Values[$field] -ne 0) {
                        $reasons += "LegacyCounters: $field=$($legacyRows[0].Values[$field]) expected=0"
                    }
                }
            }
        }
    }

    $code = 'Ok'
    $detail = ''
    if ($reasons.Count -gt 0) {
        $code = ($reasons[0] -split ':', 2)[0]
        $detail = $reasons -join '; '
    } else {
        $detail = "$CaseId/$expectedCase execution=$Execution subchecks=$(@($log.Subchecks).Count) stats=$expectedCase legacy=zero"
    }
    $subchecksOut = $null
    $statsOut = $null
    $legacyOut = $null
    if ($null -ne $log) {
        $subchecksOut = @($log.Subchecks)
        if ($log.Stats.ContainsKey($expectedCase)) {
            $rawStats = $log.Stats[$expectedCase].Values
            $statsOut = [ordered]@{}
            foreach ($field in $script:SceneStatFields) {
                if ($rawStats.ContainsKey($field)) { $statsOut[$field] = [long]$rawStats[$field] }
            }
        }
        if (@($log.Legacy).Count -gt 0) {
            $rawLegacy = @($log.Legacy)[0].Values
            $legacyOut = [ordered]@{}
            foreach ($field in $script:SceneLegacyFields) {
                if ($rawLegacy.ContainsKey($field)) { $legacyOut[$field] = [long]$rawLegacy[$field] }
            }
        }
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
        Legacy = $legacyOut
    }
}

Export-ModuleMember -Function Read-FrameSceneLog, Test-FrameSceneSubchecks, Test-FrameSceneCheck, Test-FrameSceneCase, Get-FrameSceneRequiredSubchecks
