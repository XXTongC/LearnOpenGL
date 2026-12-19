param(
    [ValidateSet('Debug', 'Release')]
    [string]$Configuration = 'Debug',
    [switch]$SkipBuild,
    [string]$Modes = 'core,render,solar,editor,perf',
    [string]$RepoRoot = ''
)

# VFX effect system phase 1 — unified verification driver (docs/vfx-system,
# docs/06-verification.md). Each mode runs in its own process under
# audit\run with --project=../.., writes to an isolated directory
# audit\run\vfx\verify\<Configuration>\<mode>\ and prints one
# `VFX check id=Vxx case=... passed=yes|no` line per case.
#
# A mode passes only when:
#   * the process exits 0 and stderr is empty (no assertion / GL error),
#   * a fresh screenshot out\vfx_<mode>_verification.ppm was written,
#   * every expected id has at least one passed=yes case and no passed=no,
#   * the required case names listed in $expectedCases are all present.
# Missing expected case, resource or screenshot is a failure.

$ErrorActionPreference = 'Stop'
if ([string]::IsNullOrEmpty($RepoRoot)) {
    $RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
}
$exe = Join-Path $RepoRoot "x64\$Configuration\text2.exe"
$workDir = Join-Path $RepoRoot 'audit\run'
if (-not (Test-Path (Join-Path $workDir 'shaders'))) { $workDir = $RepoRoot }
$projectArg = '"--project={0}"' -f $RepoRoot
$outRoot = Join-Path $workDir "vfx\verify\$Configuration"

if (-not $SkipBuild) {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
    $msbuild = if (Test-Path $vswhere) {
        & $vswhere -latest -products * -requires Microsoft.Component.MSBuild -find 'MSBuild\**\Bin\MSBuild.exe' | Select-Object -First 1
    }
    if (-not $msbuild) { throw 'MSBuild not found. Install Visual Studio C++ build tools.' }
    & $msbuild (Join-Path $RepoRoot 'text2.vcxproj') "/p:Configuration=$Configuration" '/p:Platform=x64' /m /v:minimal /nologo
    if ($LASTEXITCODE -ne 0) {
        Write-Host "VFX verify: build failed ($Configuration)"
        exit 1
    }
}
if (-not (Test-Path $exe)) {
    Write-Host "VFX verify: missing executable $exe"
    exit 1
}

# Expected acceptance ids per mode (06-verification.md matrix, one phase).
# V06 has a CPU part in core and a render part in render; V11 is listed under
# editor. Ids are the contract; cases are the individual checks inside.
$expectedIds = @{
    core   = @('V01', 'V02', 'V06', 'V11')
    render = @('V05', 'V06', 'V07', 'V08')
    solar  = @('V03', 'V04')
    editor = @('V04', 'V09', 'V10', 'V11')
    perf   = @('V12', 'V14')
}

# Named cases that must exist for an id to count as covered. Filled from the
# implemented fixtures; an id may add cases freely, missing listed ones fail.
$expectedCases = @{
    core   = @{
        V01 = @('arc_length', 'out_of_range', 'duplicate_point', 'conflict_tick', 'backwards_tick', 'teleport', 'invalid_number')
        V02 = @('hz', 'pause', 'repeat_tick', 'drain', 'immediate', 'slot_reuse', 'pool_full', 'events_once', 'session', 'seek')
        V06 = @('core', 'capacity')
        V11 = @('recipe_valid', 'missing_recipe', 'invalid_path', 'unsupported_version', 'duplicate_key', 'nan_value', 'failed_load_keeps_old')
    }
    render = @{
        V05 = @('v05_tangential_ring', 'v05_facing_ring', 'v05_zero_length', 'v05_teleport', 'v05_near_clip', 'v05_fast_turn')
        V06 = @('v06_sparks_billboard_camera', 'v06_sparks_billboard_roll_swap')
        V07 = @('v07_ribbon_soft_ends', 'v07_direct_missing_depth', 'v07_direct_debug_override', 'v07_direct_depth_and_state', 'v07_forward_msaa_depth_valid', 'v07_occluder_no_leak', 'v07_visible_trail', 'v07_bloom_after_post', 'v07_global_material_override_skip', 'v07_full_occluder_no_leak', 'v07_deferred_plan_no_depth_skip')
        V08 = @('v08_core_offscreen_trail_visible', 'v08_view_independence_order', 'v08_zero_viewport', 'v08_wrong_frame_packet')
    }
    solar  = @{
        V03 = @('rng_protocol_order', 'same_key_reproducible', 'seed_changes_period', 'periods_1024_cover', 'belt_unchanged', 'invalid_belt_rejected', 'forced_probabilities', 'epoch_offsets_period')
        V04 = @('fixture_impact_radius', 'fixture_escape_radius', 'endpoints_and_out_of_range', 'out_of_plane_height', 'radius_monotonic_full_orbit', 'arc_length_monotonic', 'state_ticks_and_terminal_scales', 'state_ticks_trail_residue', 'replay_steps_bound', 'replay_budget_exceeded')
    }
    editor = @{
        V04 = @('production_rock_mesh_lifecycle', 'meteor_follow', 'meteor_retire_preview', 'meteor_next_flight', 'meteor_tail_framing', 'meteor_shadow_toggle')
        V09 = @('settings_canonical_roundtrip', 'settings_text_roundtrip', 'binary_roundtrip', 'far_future_tick', 'bare_bool_compat', 'old_file_stays_disabled', 'reopen_advance_equivalence', 'production_saved_tick', 'production_far_tick')
        V10 = @('preview_impact_isolation', 'preview_escape_isolation', 'preview_close_restores', 'drag_cancel_no_record', 'drag_commit_single_record', 'stale_token_rejected')
        # Core covers the seven recipe cases; the editor mode adds the preview
        # prepare-failure case (invalid draft keeps the official state).
        V11 = @('preview_prepare_failure_keeps_official', 'production_failed_open_atomic')
    }
    perf   = @{
        V12 = @('no_effect_zero', 'stats_valid', 'gpu_not_zero', 'interleaved', 'paused_camera', 'peak_pool', 'stress_closeup', 'artifacts', 'budget')
        V14 = @('lifecycle100', 'scene_switches20', 'stale_handles', 'capacity_stable', 'resources_released')
    }
}

$modeList = @($Modes.Split(',') | ForEach-Object { $_.Trim() } | Where-Object { $_ -ne '' })
if ($modeList.Count -eq 0) {
    Write-Host 'VFX verify: no modes selected'
    exit 2
}

$failed = $false
$summaryLines = New-Object System.Collections.Generic.List[string]
foreach ($mode in $modeList) {
    if (-not $expectedIds.ContainsKey($mode)) {
        Write-Host "VFX verify: unknown mode '$mode'"
        $failed = $true
        continue
    }
    $dir = Join-Path $outRoot $mode
    if (Test-Path $dir) { Remove-Item -Recurse -Force $dir }
    New-Item -ItemType Directory -Force -Path $dir | Out-Null
    $stdoutPath = Join-Path $dir 'stdout.log'
    $stderrPath = Join-Path $dir 'stderr.log'
    $capturePath = Join-Path $workDir "out\vfx_${mode}_verification.ppm"
    $startUtc = [DateTime]::UtcNow
    $exitCode = -1
    try {
        if ($mode -eq 'perf') {
            # V12/V14 acceptance shape: 120 warmup frames + 600 measured ticks,
            # 3 interleaved rounds, CSV artifacts and the stress/budget cases.
            $env:DSH_VFX_PERF_FULL = '1'
            if ([string]::IsNullOrEmpty($env:DSH_VFX_PERF_RUN_ID)) {
                $env:DSH_VFX_PERF_RUN_ID = "verify_${Configuration}_$(Get-Date -Format 'yyyyMMdd-HHmmss')"
            }
        }
        $process = Start-Process -FilePath $exe -ArgumentList @("--verify-vfx-$mode", $projectArg) -WorkingDirectory $workDir -PassThru -Wait -WindowStyle Hidden -RedirectStandardOutput $stdoutPath -RedirectStandardError $stderrPath
        $exitCode = $process.ExitCode
    } catch {
        Write-Host "VFX verify: failed to start $exe : $_"
        $exitCode = -1
    } finally {
        if ($mode -eq 'perf') {
            Remove-Item Env:DSH_VFX_PERF_FULL -ErrorAction SilentlyContinue
        }
    }
    $stdoutText = if (Test-Path $stdoutPath) { Get-Content -Raw -Encoding UTF8 $stdoutPath } else { '' }
    $stderrLen = if (Test-Path $stderrPath) { (Get-Item $stderrPath).Length } else { 0 }
    $checks = @()
    foreach ($line in ($stdoutText -split "`r?`n")) {
        if ($line -match '^VFX check id=(\S+) case=(\S+) passed=(yes|no)(?:\s+.*)?$') {
            $checks += [pscustomobject]@{ id = $Matches[1]; case = $Matches[2]; passed = ($Matches[3] -eq 'yes') }
        }
    }
    $problems = New-Object System.Collections.Generic.List[string]
    if ($exitCode -ne 0) { $problems.Add("exit=$exitCode") }
    if ($stderrLen -gt 0) { $problems.Add("stderr=$stderrLen bytes") }
    $captureFresh = $false
    if (Test-Path $capturePath) {
        $captureFresh = (Get-Item $capturePath).LastWriteTimeUtc -ge $startUtc.AddSeconds(-2)
    }
    if (-not $captureFresh) { $problems.Add("no fresh screenshot $capturePath") }

    foreach ($id in $expectedIds[$mode]) {
        $idChecks = @($checks | Where-Object { $_.id -eq $id })
        if ($idChecks.Count -eq 0) {
            $problems.Add("missing id $id")
            continue
        }
        if (@($idChecks | Where-Object { -not $_.passed }).Count -gt 0) {
            $problems.Add("failed id $id")
        }
        if ($expectedCases[$mode].ContainsKey($id)) {
            foreach ($caseName in $expectedCases[$mode][$id]) {
                if (@($idChecks | Where-Object { $_.case -eq $caseName }).Count -eq 0) {
                    $problems.Add("missing case $id/$caseName")
                }
            }
        }
    }
    foreach ($bad in @($checks | Where-Object { -not $_.passed })) {
        $msg = "failed check $($bad.id)/$($bad.case)"
        if ($problems -notcontains $msg) { $problems.Add($msg) }
    }
    $passedCount = @($checks | Where-Object { $_.passed }).Count
    $failedCount = @($checks | Where-Object { -not $_.passed }).Count
    $modeLine = "VFX verify mode=$mode config=$Configuration checks=$($checks.Count) passed=$passedCount failed=$failedCount exit=$exitCode log=$stdoutPath"
    if ($problems.Count -gt 0) {
        $failed = $true
        Write-Host "VFX verify: FAIL $modeLine"
        foreach ($p in $problems) { Write-Host "  - $p" }
        foreach ($bad in @($checks | Where-Object { -not $_.passed })) {
            Write-Host "  VFX check id=$($bad.id) case=$($bad.case) passed=no"
        }
    } else {
        Write-Host "VFX verify: PASS $modeLine"
    }
    $summaryLines.Add("$mode`t$(if($problems.Count -gt 0){'FAIL'}else{'PASS'})`t$($checks.Count)`t$passedCount`t$failedCount`t$exitCode")
}
$summaryPath = Join-Path $outRoot 'verify_vfx_summary.tsv'
New-Item -ItemType Directory -Force -Path $outRoot | Out-Null
$summaryLines | Set-Content -Encoding UTF8 $summaryPath
Write-Host "VFX verify summary: $summaryPath"
if ($failed) {
    Write-Host "VFX verify: FAILED ($Configuration)"
    exit 1
}
Write-Host "VFX verify: PASSED ($Configuration)"
exit 0
