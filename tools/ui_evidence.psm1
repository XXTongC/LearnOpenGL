# Evidence validator for the M6 T22 runtime UI verification (ui/T22).
# M6 also runs the T24 "write-fail" subcase early (capture/T24): the pure-CPU
# capture writer failure tokens and capture schedule policy. Its stdout uses
# FrameCaptureSubcheck / FrameCaptureStats lines of the same shape as the UI
# lines below, plus "Runtime verification capture (failed|written): ..."
# diagnostics, which are expected output for T24.
# The engine prints, on stdout only:
#   FrameRun runId=<id> execution=single
#   FrameConfig requested=single effective=single ... fixture=..
#   FrameUiSubcheck id=T22 sub=<name> passed=yes|no observed=<single token>
#   FrameUiStats case=T22 subchecks=.. passed=.. failed=.. ...   (optional)
#   FrameCheck id=T22 case=ui/T22 execution=single passed=yes|no
#
# T22 covers UI frozen packets: deep copy of ImGui draw data + font atlas,
# owner-side drawing of frozen packets with real GL (blending, clipping,
# font-texture caching/replacement/LRU eviction, state restore that never
# pollutes the next frame), rejection of unsupported callbacks / multi-viewport
# / unknown textures / malformed packets, and wrong-thread rejection before any
# ImGui or GL access.
#
# All functions are pure validators over files/objects (no engine execution).
# Export: Read-FrameUiLog, Test-FrameUiSubchecks, Test-FrameUiCheck,
#         Test-FrameUiCase, Get-FrameUiRequiredSubchecks.

$script:UiCases = @{
    T22 = 'ui/T22'
    T24 = 'capture/T24'
}

# Required sub-assertions in the order printed by RuntimeUiVerification.cpp.
$script:UiRequiredSubchecks = @{
    T22 = @(
        'not-initialized-reject',
        'freeze-basic',
        'freeze-deepcopy-source-mutated',
        'freeze-overwrite-next-frame',
        'freeze-font-included',
        'freeze-known-digest',
        'freeze-unsupported-callback',
        'freeze-unsupported-viewport',
        'freeze-unknown-texture',
        'freeze-reject-malformed',
        'validate-rejects-malformed',
        'pixel-opaque-and-blend',
        'clip-fully-outside-skipped',
        'clip-partial-inside-only',
        'empty-packet-draw-ok',
        'reject-malformed-draw',
        'font-first-upload-and-pixels',
        'font-same-digest-no-reupload',
        'font-new-digest-reupload-old-still-draws',
        'font-lru-evict-and-missing',
        'drawer-state-restore',
        'host-drawfrozen',
        'host-state-restore',
        'wrong-thread-freeze',
        'wrong-thread-draw',
        'wrong-thread-shutdown-safe',
        'render-frame-sync',
        'next-frame-no-pollution',
        'empty-panels-frame',
        'post-shutdown-reject'
    )
    T24 = @(
        'write-fail-unwritable-target',
        'write-fail-interrupted-write',
        'write-fail-cancelled-target',
        'write-fail-capture-only-no-delivery'
    )
}

function Get-FrameUiRequiredSubchecks {
    [CmdletBinding()]
    param([Parameter(Mandatory, Position = 0)][string]$CaseId)
    if (!$script:UiRequiredSubchecks.ContainsKey($CaseId)) { return @() }
    return @($script:UiRequiredSubchecks[$CaseId])
}

function Read-FrameUiLog {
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
        if (!$source) { throw 'Read-FrameUiLog requires -Path, -Stdout or -Lines.' }
        if (!(Test-Path -LiteralPath $source -PathType Leaf)) { throw "Log not found: $source" }
        $raw = @(Get-Content -LiteralPath $source -Encoding UTF8)
    }
    $runs = @()
    $configs = @()
    $subchecks = @()
    $checks = @()
    $stats = @{}
    $captureDiagnostics = @()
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
            'FrameUiSubcheck' {
                if ($text -cmatch '^FrameUiSubcheck id=(T[0-9]{2}) sub=([a-z0-9-]+) passed=(yes|no) observed=(\S+)$') {
                    $subchecks += [pscustomobject]@{
                        Line = $index; Id = $Matches[1]; Sub = $Matches[2]
                        Passed = ($Matches[3] -ceq 'yes'); PassedText = $Matches[3]; Observed = $Matches[4]
                    }
                } else {
                    $formatErrors += "line ${index}: malformed FrameUiSubcheck"
                }
            }
            'FrameCaptureSubcheck' {
                if ($text -cmatch '^FrameCaptureSubcheck id=(T[0-9]{2}) sub=([a-z0-9-]+) passed=(yes|no) observed=(\S+)$') {
                    $subchecks += [pscustomobject]@{
                        Line = $index; Id = $Matches[1]; Sub = $Matches[2]
                        Passed = ($Matches[3] -ceq 'yes'); PassedText = $Matches[3]; Observed = $Matches[4]
                    }
                } else {
                    $formatErrors += "line ${index}: malformed FrameCaptureSubcheck"
                }
            }
            'FrameUiStats' {
                if ($text -cmatch '^FrameUiStats case=(T[0-9]{2})((?: [A-Za-z][A-Za-z0-9]*=\S+)+)$') {
                    $caseName = $Matches[1]
                    if ($stats.ContainsKey($caseName)) {
                        $formatErrors += "line ${index}: duplicate FrameUiStats case=$caseName"
                    } else {
                        $values = @{}
                        foreach ($pair in ($Matches[2].Trim() -split ' ')) {
                            if ($pair -cmatch '^([A-Za-z][A-Za-z0-9]*)=(\S+)$') { $values[$Matches[1]] = $Matches[2] }
                        }
                        $stats[$caseName] = [pscustomobject]@{ Line = $index; Case = $caseName; Raw = $text; Values = $values }
                    }
                } else {
                    $formatErrors += "line ${index}: malformed FrameUiStats"
                }
            }
            'FrameCaptureStats' {
                if ($text -cmatch '^FrameCaptureStats case=(T[0-9]{2})((?: [A-Za-z][A-Za-z0-9]*=\S+)+)$') {
                    $caseName = $Matches[1]
                    if ($stats.ContainsKey($caseName)) {
                        $formatErrors += "line ${index}: duplicate FrameCaptureStats case=$caseName"
                    } else {
                        $values = @{}
                        foreach ($pair in ($Matches[2].Trim() -split ' ')) {
                            if ($pair -cmatch '^([A-Za-z][A-Za-z0-9]*)=(\S+)$') { $values[$Matches[1]] = $Matches[2] }
                        }
                        $stats[$caseName] = [pscustomobject]@{ Line = $index; Case = $caseName; Raw = $text; Values = $values }
                    }
                } else {
                    $formatErrors += "line ${index}: malformed FrameCaptureStats"
                }
            }
            'FrameCheck' {
                if ($text -cmatch '^FrameCheck id=(T[0-9]{2}) case=((?:ui|capture)/[A-Za-z0-9/-]+) execution=(single|threaded) passed=(yes|no)$') {
                    $checks += [pscustomobject]@{
                        Line = $index; Id = $Matches[1]; Case = $Matches[2]
                        Execution = $Matches[3]; Passed = ($Matches[4] -ceq 'yes'); PassedText = $Matches[4]
                    }
                } else {
                    $formatErrors += "line ${index}: malformed FrameCheck"
                }
            }
            default {
                if ($text -cmatch '^Runtime verification capture (failed|written): ') {
                    $captureDiagnostics += [pscustomobject]@{ Line = $index; Text = $text }
                } elseif ($text -match '^(?:GL_INVALID_[A-Z_]+|GL_OUT_OF_MEMORY|UNKNOWN_ERROR)$') {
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
        CaptureDiagnostics = $captureDiagnostics
        FormatErrors = $formatErrors
        Unexpected = $unexpected
    }
}

function Test-FrameUiSubchecks {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory, Position = 0)]$Log,
        [Parameter(Mandatory, Position = 1)][string]$CaseId,
        [string[]]$Required = @()
    )
    function Result([string]$Code, [string]$Detail = '') {
        [pscustomobject]@{ Code = $Code; Detail = $Detail }
    }
    if ($Log -is [string]) { $Log = Read-FrameUiLog -Path $Log }
    if (!$script:UiCases.ContainsKey($CaseId)) { return (Result 'UnknownCase' $CaseId) }
    $requiredNames = if ($Required.Count -gt 0) { @($Required) } else { @($script:UiRequiredSubchecks[$CaseId]) }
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

function Test-FrameUiCheck {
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
    if ($Log -is [string]) { $Log = Read-FrameUiLog -Path $Log }
    if (!$script:UiCases.ContainsKey($CaseId)) { return (Result 'UnknownCase' $CaseId) }
    if (!$ExpectedCase) { $ExpectedCase = $script:UiCases[$CaseId] }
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

function Test-FrameUiCase {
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
    if ($script:UiCases.ContainsKey($CaseId)) { $expectedCase = $script:UiCases[$CaseId] }
    $reasons = @()
    if (!$script:UiCases.ContainsKey($CaseId)) { $reasons += "UnknownCase: $CaseId" }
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
        try { $log = Read-FrameUiLog -Path $Stdout }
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

        if ($script:UiCases.ContainsKey($CaseId)) {
            $subResult = Test-FrameUiSubchecks -Log $log -CaseId $CaseId -Required $RequiredSubchecks
            if ($subResult.Code -cne 'Ok') { $reasons += "$($subResult.Code): $($subResult.Detail)" }
            $checkResult = Test-FrameUiCheck -Log $log -CaseId $CaseId -Execution $Execution -ExpectedCase $expectedCase
            if ($checkResult.Code -cne 'Ok') { $reasons += "$($checkResult.Code): $($checkResult.Detail)" }
        }
        if ($CaseId -ceq 'T24') {
            $captureDiag = @($log.CaptureDiagnostics)
            $failedDiag = @($captureDiag | Where-Object { $_.Text -cmatch '^Runtime verification capture failed: ' })
            $writtenDiag = @($captureDiag | Where-Object { $_.Text -cmatch '^Runtime verification capture written: ' })
            if ($failedDiag.Count -lt 1) { $reasons += 'MissingCaptureFailureDiagnostic: expected at least one' }
            if ($writtenDiag.Count -lt 1) { $reasons += 'MissingCaptureWriteDiagnostic: expected at least one' }
        } elseif (@($log.CaptureDiagnostics).Count -gt 0) {
            # Capture diagnostics are only expected output for T24.
            $reasons += "UnexpectedOutput: $($log.CaptureDiagnostics[0].Text)"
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

Export-ModuleMember -Function Read-FrameUiLog, Test-FrameUiSubchecks, Test-FrameUiCheck, Test-FrameUiCase, Get-FrameUiRequiredSubchecks
