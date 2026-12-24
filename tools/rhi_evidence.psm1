# Evidence validator for the M5 RHI verification cases (T12 rhi/invalid, T13
# rhi/retire, T14 rhi/owner). The engine prints, on stdout only:
#   FrameRun runId=<id> execution=single
#   FrameConfig requested=single effective=single ... fixture=..
#   FrameRhiSubcheck id=Txx sub=<name> passed=yes|no observed=<key=value,...>
#   FrameCheck id=Txx case=<rhi/invalid|rhi/retire|rhi/owner> execution=single passed=yes|no
# All functions are pure validators over files/objects (no engine execution).
# T14 (rhi/owner) is the real OpenGL device-owner replay: owner-thread serial
# execution, wrong-thread rejection before any GL call, failed-submission
# isolation/rollback, release order, static-cache exit and construction
# failures without leaks. T14 also covers the owner-thread gate for every
# legacy GL entry (GlOwnerGate): calls from a non-owner thread are rejected and
# counted before touching GL.
# Export: Read-FrameRhiLog, Test-FrameRhiSubchecks, Test-FrameRhiCheck,
#         Test-FrameRhiCase, Get-FrameRhiRequiredSubchecks.

$script:RhiCases = @{
    T12 = 'rhi/invalid'
    T13 = 'rhi/retire'
    T14 = 'rhi/owner'
}

$script:RhiRequiredSubchecks = @{
    T12 = @(
        'valid-table', 'valid-begin-submission', 'reject-uninitialized-read', 'reject-pending-version',
        'reject-attachment-conflict', 'reject-attachment-mismatch', 'reject-stale-handle',
        'reject-upload-out-of-bounds', 'reject-upload-slice', 'reject-upload-state',
        'reject-index-overflow', 'reject-instance-overflow', 'reject-draw-bindings',
        'reject-pass-rules', 'reject-pass-header', 'reject-top-level-rules', 'reject-capture-source',
        'missing-depth-skip', 'order-present-last', 'ui-state-restore', 'invalid-zero-side-effects',
        'invalid-tail-no-partial'
    )
    T13 = @(
        'upload-pages-busy', 'upload-page-reuse', 'upload-page-capacity', 'upload-page-overflow',
        'uploading-version-blocked', 'retire-delayed', 'retire-double-reclaim', 'generation-growth',
        'old-resource-not-used', 'retire-full'
    )
    T14 = @(
        'context-owner', 'query-device', 'create-resources', 'upload-verify',
        'clear-verify', 'readback-region', 'execute-replay', 'replay-capture',
        'font-atlas', 'wrong-thread-gt-rejected', 'wrong-thread-rt-rejected',
        'rollback-nonowner-rejected', 'rollback-path', 'release-order',
        'static-cache-exit', 'destructor-wrong-thread', 'create-failure-no-context',
        'create-failure-invalid-config', 'owner-gate'
    )
}

function Get-FrameRhiRequiredSubchecks {
    [CmdletBinding()]
    param([Parameter(Mandatory, Position = 0)][string]$CaseId)
    if (!$script:RhiRequiredSubchecks.ContainsKey($CaseId)) { return @() }
    return @($script:RhiRequiredSubchecks[$CaseId])
}

function Read-FrameRhiLog {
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
        if (!$source) { throw 'Read-FrameRhiLog requires -Path, -Stdout or -Lines.' }
        if (!(Test-Path -LiteralPath $source -PathType Leaf)) { throw "Log not found: $source" }
        $raw = @(Get-Content -LiteralPath $source -Encoding UTF8)
    }
    $runs = @()
    $configs = @()
    $subchecks = @()
    $checks = @()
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
            'FrameRhiSubcheck' {
                if ($text -cmatch '^FrameRhiSubcheck id=(T[0-9]{2}) sub=([a-z0-9-]+) passed=(yes|no) observed=(\S.*)$') {
                    $subchecks += [pscustomobject]@{
                        Line = $index; Id = $Matches[1]; Sub = $Matches[2]
                        Passed = ($Matches[3] -ceq 'yes'); PassedText = $Matches[3]; Observed = $Matches[4]
                    }
                } else {
                    $formatErrors += "line ${index}: malformed FrameRhiSubcheck"
                }
            }
            'FrameCheck' {
                if ($text -cmatch '^FrameCheck id=(T[0-9]{2}) case=(rhi/[a-z0-9-]+) execution=(single|threaded) passed=(yes|no)$') {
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
        FormatErrors = $formatErrors
        Unexpected = $unexpected
    }
}

function Test-FrameRhiSubchecks {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory, Position = 0)]$Log,
        [Parameter(Mandatory, Position = 1)][string]$CaseId,
        [string[]]$Required = @()
    )
    function Result([string]$Code, [string]$Detail = '') {
        [pscustomobject]@{ Code = $Code; Detail = $Detail }
    }
    if ($Log -is [string]) { $Log = Read-FrameRhiLog -Path $Log }
    if (!$script:RhiCases.ContainsKey($CaseId)) { return (Result 'UnknownCase' $CaseId) }
    $requiredNames = if ($Required.Count -gt 0) { @($Required) } else { @($script:RhiRequiredSubchecks[$CaseId]) }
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

function Test-FrameRhiCheck {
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
    if ($Log -is [string]) { $Log = Read-FrameRhiLog -Path $Log }
    if (!$script:RhiCases.ContainsKey($CaseId)) { return (Result 'UnknownCase' $CaseId) }
    if (!$ExpectedCase) { $ExpectedCase = $script:RhiCases[$CaseId] }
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

function Test-FrameRhiCase {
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
    if ($script:RhiCases.ContainsKey($CaseId)) { $expectedCase = $script:RhiCases[$CaseId] }
    $reasons = @()
    if (!$script:RhiCases.ContainsKey($CaseId)) { $reasons += "UnknownCase: $CaseId" }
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
        try { $log = Read-FrameRhiLog -Path $Stdout }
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

        if ($script:RhiCases.ContainsKey($CaseId)) {
            $subResult = Test-FrameRhiSubchecks -Log $log -CaseId $CaseId -Required $RequiredSubchecks
            if ($subResult.Code -cne 'Ok') { $reasons += "$($subResult.Code): $($subResult.Detail)" }
            $checkResult = Test-FrameRhiCheck -Log $log -CaseId $CaseId -Execution $Execution -ExpectedCase $expectedCase
            if ($checkResult.Code -cne 'Ok') { $reasons += "$($checkResult.Code): $($checkResult.Detail)" }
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
    if ($null -ne $log) { $subchecksOut = @($log.Subchecks) }
    return [pscustomobject]@{
        Code = $code
        Detail = $detail
        CaseId = $CaseId
        ExpectedCase = $expectedCase
        Execution = $Execution
        Passed = ($code -ceq 'Ok')
        Reasons = $reasons
        Subchecks = $subchecksOut
    }
}

Export-ModuleMember -Function Read-FrameRhiLog, Test-FrameRhiSubchecks, Test-FrameRhiCheck, Test-FrameRhiCase, Get-FrameRhiRequiredSubchecks
