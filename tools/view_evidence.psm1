# Evidence validator for the M4 view verification cases (T10 view/prepare,
# T11 view/instances). The engine prints, on stdout only:
#   FrameRun runId=<id> execution=single
#   FrameConfig requested=single effective=single ... fixture=..
#   FrameViewSubcheck id=Txx sub=<name> passed=yes|no observed=<key=value,...>
#   FrameViewStats case=<prepare|instances> proxies=.. views=.. instanceBatches=..
#       visibleInstances=.. baselineVisibleInstances=.. uploadAttempts=..
#       legacySyncViolations=..
#   FrameViewLegacyCounters uploadAttempts=..,legacySyncViolations=..,glContextCreated=..
#   FrameCheck id=Txx case=<view/prepare|view/instances> execution=single passed=yes|no
# All functions are pure validators over files/objects (no engine execution).
# Export: Read-FrameViewLog, Test-FrameViewSubchecks, Test-FrameViewCheck,
#         Test-FrameViewCase, Get-FrameViewRequiredSubchecks.

$script:ViewCases = @{
    T10 = 'view/prepare'
    T11 = 'view/instances'
}

$script:ViewStatsCases = @{
    T10 = 'prepare'
    T11 = 'instances'
}

$script:ViewRequiredSubchecks = @{
    T10 = @(
        'fixed-packet-applied', 'view-a-lists', 'view-b-lists', 'view-a-stats', 'view-b-stats',
        'view-a-instances', 'view-b-instances', 'empty-batch-explicit-zero', 'transparent-tie-stable',
        'offscreen-caster-shadow', 'unbounded-kept', 'extras-not-shadow', 'order-invariance',
        'repeat-prepare-stable', 'inputs-immutable', 'negative-view-not-found', 'negative-invalid-camera',
        'negative-instance-source-missing', 'negative-instance-source-malformed', 'probe-wiring',
        'upload-probe-zero', 'legacy-sync-violations-zero'
    )
    T11 = @(
        'instance-compacted-order', 'instance-matrix-parity', 'instance-culled-subset',
        'instance-full-stream', 'instance-no-camera-full', 'instance-empty-explicit-zero',
        'instance-malformed-rejected', 'upload-plan-tail-clear', 'upload-plan-empty', 'upload-plan-grow',
        'upload-plan-cube', 'view-compacted-belt', 'view-full-stream-belt', 'view-no-camera-belt',
        'view-empty-batch-belt', 'view-malformed-belt', 'end-to-end-baseline', 'end-to-end-projection-off',
        'end-to-end-zero-visible', 'end-to-end-restore', 'end-to-end-shadow-projection-off',
        'baseline-visible-instances-948', 'upload-probe-zero', 'legacy-sync-violations-zero'
    )
}

# Scenario invariants recorded by FrameViewStats. Every other numeric field is
# still required and structurally checked (proxies/views/instanceBatches > 0).
$script:ViewStatsExpect = @{
    T10 = @{ proxies = 17; views = 2; instanceBatches = 10; visibleInstances = 20; baselineVisibleInstances = 0; uploadAttempts = 0; legacySyncViolations = 0 }
    T11 = @{ proxies = 5; views = 5; instanceBatches = 4; visibleInstances = 3000; baselineVisibleInstances = 948; uploadAttempts = 0; legacySyncViolations = 0 }
}

$script:ViewStatFields = @('proxies', 'views', 'instanceBatches', 'visibleInstances', 'baselineVisibleInstances', 'uploadAttempts', 'legacySyncViolations')
$script:ViewLegacyFields = @('uploadAttempts', 'legacySyncViolations', 'glContextCreated')

function Get-FrameViewRequiredSubchecks {
    [CmdletBinding()]
    param([Parameter(Mandatory, Position = 0)][string]$CaseId)
    if (!$script:ViewRequiredSubchecks.ContainsKey($CaseId)) { return @() }
    return @($script:ViewRequiredSubchecks[$CaseId])
}

function Read-FrameViewLog {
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
        if (!$source) { throw 'Read-FrameViewLog requires -Path, -Stdout or -Lines.' }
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
            'FrameViewSubcheck' {
                if ($text -cmatch '^FrameViewSubcheck id=(T[0-9]{2}) sub=([a-z0-9-]+) passed=(yes|no) observed=(.*)$') {
                    $subchecks += [pscustomobject]@{
                        Line = $index; Id = $Matches[1]; Sub = $Matches[2]
                        Passed = ($Matches[3] -ceq 'yes'); PassedText = $Matches[3]; Observed = $Matches[4]
                    }
                } else {
                    $formatErrors += "line ${index}: malformed FrameViewSubcheck"
                }
            }
            'FrameCheck' {
                if ($text -cmatch '^FrameCheck id=(T[0-9]{2}) case=(view/[a-z0-9-]+) execution=(single|threaded) passed=(yes|no)$') {
                    $checks += [pscustomobject]@{
                        Line = $index; Id = $Matches[1]; Case = $Matches[2]
                        Execution = $Matches[3]; Passed = ($Matches[4] -ceq 'yes'); PassedText = $Matches[4]
                    }
                } else {
                    $formatErrors += "line ${index}: malformed FrameCheck"
                }
            }
            'FrameViewStats' {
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
                    $formatErrors += "line ${index}: malformed FrameViewStats"
                } elseif ($stats.ContainsKey($caseName)) {
                    $formatErrors += "line ${index}: duplicate FrameViewStats case=$caseName"
                } else {
                    $stats[$caseName] = [pscustomobject]@{ Line = $index; Case = $caseName; Raw = $text; Values = $values }
                }
            }
            'FrameViewLegacyCounters' {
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
                    $formatErrors += "line ${index}: malformed FrameViewLegacyCounters"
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

function Test-FrameViewSubchecks {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory, Position = 0)]$Log,
        [Parameter(Mandatory, Position = 1)][string]$CaseId,
        [string[]]$Required = @()
    )
    function Result([string]$Code, [string]$Detail = '') {
        [pscustomobject]@{ Code = $Code; Detail = $Detail }
    }
    if ($Log -is [string]) { $Log = Read-FrameViewLog -Path $Log }
    if (!$script:ViewCases.ContainsKey($CaseId)) { return (Result 'UnknownCase' $CaseId) }
    $requiredNames = if ($Required.Count -gt 0) { @($Required) } else { @($script:ViewRequiredSubchecks[$CaseId]) }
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

function Test-FrameViewCheck {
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
    if ($Log -is [string]) { $Log = Read-FrameViewLog -Path $Log }
    if (!$script:ViewCases.ContainsKey($CaseId)) { return (Result 'UnknownCase' $CaseId) }
    if (!$ExpectedCase) { $ExpectedCase = $script:ViewCases[$CaseId] }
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

function Test-FrameViewCase {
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
    $expectedStatsCase = ''
    if ($script:ViewCases.ContainsKey($CaseId)) {
        $expectedCase = $script:ViewCases[$CaseId]
        $expectedStatsCase = $script:ViewStatsCases[$CaseId]
    }
    $reasons = @()
    if (!$script:ViewCases.ContainsKey($CaseId)) { $reasons += "UnknownCase: $CaseId" }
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
        try { $log = Read-FrameViewLog -Path $Stdout }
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

        if ($script:ViewCases.ContainsKey($CaseId)) {
            $subResult = Test-FrameViewSubchecks -Log $log -CaseId $CaseId -Required $RequiredSubchecks
            if ($subResult.Code -cne 'Ok') { $reasons += "$($subResult.Code): $($subResult.Detail)" }
            $checkResult = Test-FrameViewCheck -Log $log -CaseId $CaseId -Execution $Execution -ExpectedCase $expectedCase
            if ($checkResult.Code -cne 'Ok') { $reasons += "$($checkResult.Code): $($checkResult.Detail)" }

            if (!$log.Stats.ContainsKey($expectedStatsCase)) {
                $reasons += "MissingStats: case=$expectedStatsCase"
            } else {
                $st = $log.Stats[$expectedStatsCase]
                $statsOk = $true
                foreach ($field in $script:ViewStatFields) {
                    if (!$st.Values.ContainsKey($field) -or $st.Values[$field] -cnotmatch '^-?[0-9]+$') {
                        $reasons += "MalformedStats: missing or non-numeric $field"
                        $statsOk = $false
                    }
                }
                if ($statsOk) {
                    $num = @{}
                    foreach ($field in $script:ViewStatFields) { $num[$field] = [long]$st.Values[$field] }
                    if ($num.proxies -le 0 -or $num.views -le 0 -or $num.instanceBatches -lt 0 -or
                        $num.visibleInstances -lt 0 -or $num.baselineVisibleInstances -lt 0 -or
                        $num.uploadAttempts -lt 0 -or $num.legacySyncViolations -lt 0) {
                        $reasons += "StatsRange: proxies=$($num.proxies),views=$($num.views),instanceBatches=$($num.instanceBatches),visibleInstances=$($num.visibleInstances)"
                    }
                    if ($num.views -gt $num.proxies) {
                        $reasons += "StatsMismatch: views=$($num.views) > proxies=$($num.proxies)"
                    }
                    if ($num.uploadAttempts -ne 0) {
                        $reasons += "StatsMismatch: uploadAttempts=$($num.uploadAttempts) expected=0"
                    }
                    if ($num.legacySyncViolations -ne 0) {
                        $reasons += "StatsMismatch: legacySyncViolations=$($num.legacySyncViolations) expected=0"
                    }
                    $expect = $script:ViewStatsExpect[$CaseId]
                    foreach ($field in @($expect.Keys | Sort-Object)) {
                        if ($num[$field] -ne [long]$expect[$field]) {
                            $reasons += "StatsMismatch: $field=$($num[$field]) expected=$($expect[$field])"
                        }
                    }
                }
            }

            $legacyRows = @($log.Legacy)
            if ($legacyRows.Count -ne 1) {
                $reasons += "LegacyCounters: count=$($legacyRows.Count) expected=1"
            } else {
                foreach ($field in $script:ViewLegacyFields) {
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
        $detail = "$CaseId/$expectedCase execution=$Execution subchecks=$(@($log.Subchecks).Count) stats=$expectedStatsCase legacy=zero"
    }
    $subchecksOut = $null
    $statsOut = $null
    $legacyOut = $null
    if ($null -ne $log) {
        $subchecksOut = @($log.Subchecks)
        if ($log.Stats.ContainsKey($expectedStatsCase)) {
            $rawStats = $log.Stats[$expectedStatsCase].Values
            $statsOut = [ordered]@{}
            foreach ($field in $script:ViewStatFields) {
                if ($rawStats.ContainsKey($field)) { $statsOut[$field] = [long]$rawStats[$field] }
            }
        }
        if (@($log.Legacy).Count -gt 0) {
            $rawLegacy = @($log.Legacy)[0].Values
            $legacyOut = [ordered]@{}
            foreach ($field in $script:ViewLegacyFields) {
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

Export-ModuleMember -Function Read-FrameViewLog, Test-FrameViewSubchecks, Test-FrameViewCheck, Test-FrameViewCase, Get-FrameViewRequiredSubchecks
